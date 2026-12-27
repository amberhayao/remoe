package top.ozaoza.remoe.clipboard

import android.content.ContentResolver
import android.content.Context
import android.database.Cursor
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/** Session-scoped SAF bridge. A peer can stage at most one file; only Save opens a document. */
internal class SessionFileClipboard(
    context: Context,
    private val send: (ByteArray, () -> Boolean) -> FilePacketResult,
    private val changed: () -> Unit,
) {
    enum class Result { SENT, PUBLISHED, REJECTED, FAILED, SAVED }
    class Source(val uri: Uri, val name: String, val size: Long)
    private class Outgoing(val id: Int, val size: Long, val cancelled: AtomicBoolean = AtomicBoolean()) {
        var receipt: Result? = null
    }

    private val app = context.applicationContext
    private val resolver = app.contentResolver
    private val main = Handler(Looper.getMainLooper())
    private val sendWorker = Executors.newSingleThreadExecutor()
    private val receiveWorker = Executors.newSingleThreadExecutor()
    private val lock = Any()
    private val packets = ArrayDeque<ByteArray>()
    private val inbox = FileClipboardInbox { PrivateStage(app.cacheDir) }
    private val notificationPending = AtomicBoolean()
    private var nextId = 0
    private var drainScheduled = false
    private var dropped = false
    @Volatile private var closed = false
    @Volatile private var outgoing: Outgoing? = null
    @Volatile var selecting = false
        private set
    @Volatile var selected: Source? = null
        private set
    @Volatile private var lastOutgoing: Outgoing? = null
    @Volatile var ready = false
        private set
    @Volatile var saving = false
        private set
    @Volatile var sendResult: Result? = null
        private set
    @Volatile var saveResult: Result? = null
        private set

    val sending get() = outgoing != null
    val pending get() = inbox.pending.takeIf { ready }

    fun markReady() = synchronized(lock) {
        if (!closed) {
            ready = true
            notifyChanged()
        }
    }

    fun receive(bytes: ByteArray) = synchronized(lock) {
        if (!ready) return@synchronized
        // Never wait for disk on the DataChannel thread. An overflow invalidates the partial file.
        if (packets.size == MAX_PENDING_PACKETS || bytes.size > FileClipboardCodec.MAX_PACKET) {
            packets.clear()
            dropped = true
        } else {
            packets.addLast(bytes)
        }
        if (!drainScheduled) {
            drainScheduled = true
            receiveWorker.execute(::drain)
        }
    }

    private fun drain() {
        repeat(32) {
            val bytes = synchronized(lock) {
                if (dropped) {
                    dropped = false
                    null
                } else if (packets.isEmpty() || closed) {
                    drainScheduled = false
                    return
                } else packets.removeFirst()
            }
            val previous = inbox.pending
            val frame = bytes?.let(FileClipboardCodec::decode)
            if (frame == null) inbox.dropPartial() else with(FileClipboardCodec) {
                if (frame.kind == ACCEPTED || frame.kind == REJECTED) {
                    synchronized(lock) {
                        lastOutgoing?.takeIf { it.id == frame.id && it.size == frame.size }?.let { job ->
                            if (job.receipt == null) {
                                job.receipt = if (frame.kind == ACCEPTED) Result.PUBLISHED else Result.REJECTED
                                if (sendResult == Result.SENT) sendResult = job.receipt
                                notifyChanged()
                            }
                        }
                    }
                } else {
                    inbox.receive(frame)
                }
            }
            if (previous !== inbox.pending) notifyChanged()
        }
        synchronized(lock) {
            if (!closed) receiveWorker.execute(::drain) else drainScheduled = false
        }
    }

    fun select(uri: Uri): Boolean = synchronized(lock) {
        if (!ready || selecting || outgoing != null) return@synchronized false
        selected = null
        selecting = true
        sendResult = null
        sendWorker.execute {
            val source = runCatching { if (ready) readSource(uri) else null }.getOrNull()
            synchronized(lock) {
                if (ready) {
                    selected = source
                    if (source == null) sendResult = Result.FAILED
                }
                selecting = false
            }
            notifyChanged()
        }
        notifyChanged()
        true
    }

    private fun readSource(uri: Uri): Source? {
        if (!isDocument(app, uri)) return null
        return resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
            ?.use { cursor ->
                if (!cursor.moveToFirst()) return@use null
                val nameColumn = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                val sizeColumn = cursor.getColumnIndex(OpenableColumns.SIZE)
                if (nameColumn == -1 || sizeColumn == -1 || cursor.getType(sizeColumn) != Cursor.FIELD_TYPE_INTEGER) {
                    return@use null
                }
                val name = cursor.getString(nameColumn) ?: return@use null
                val size = cursor.getLong(sizeColumn)
                if (size !in 0..FileClipboardCodec.MAX_FILE || FileClipboardCodec.encodeName(name) == null) null
                else Source(uri, name, size)
            }
    }

    fun sendSelected(source: Source): Boolean = synchronized(lock) {
        if (!ready || outgoing != null || selected !== source) return@synchronized false
        selected = null
        if (++nextId == 0) ++nextId
        val job = Outgoing(nextId, source.size)
        outgoing = job
        lastOutgoing = job
        sendResult = null
        sendWorker.execute {
            val active = { !closed && !job.cancelled.get() }
            var sent = false
            try {
                sent = sendClipboardFile(job.id, source.name, source.size, {
                    resolver.openInputStream(source.uri) ?: throw IOException()
                }, active, send)
            } catch (_: Exception) {
                // Provider errors may include document URIs; do not log them.
            } finally {
                synchronized(lock) {
                    outgoing = null
                    sendResult = if (sent) job.receipt ?: Result.SENT else if (active()) Result.FAILED else null
                }
                notifyChanged()
            }
        }
        notifyChanged()
        true
    }

    fun clearSelection(source: Source) = synchronized(lock) {
        if (selected === source) {
            selected = null
            notifyChanged()
        }
    }

    fun cancelSend() {
        outgoing?.cancelled?.set(true)
    }

    fun save(offer: FileClipboardInbox.Offer, uri: Uri): Boolean = synchronized(lock) {
        if (!ready || saving || inbox.pending !== offer) return@synchronized false
        saving = true
        saveResult = null
        receiveWorker.execute {
            var saved = false
            try {
                inbox.take(offer)?.use { staged ->
                    if (closed || !isDocument(app, uri)) throw IOException()
                    (resolver.openOutputStream(uri, "wt") ?: throw IOException()).use { output ->
                        staged.open().use { input ->
                            val buffer = ByteArray(FileClipboardCodec.MAX_CHUNK)
                            var remaining = offer.size
                            while (!closed && remaining > 0) {
                                val count = input.read(buffer, 0, minOf(remaining, buffer.size.toLong()).toInt())
                                if (count <= 0) throw IOException()
                                if (closed) break
                                output.write(buffer, 0, count)
                                remaining -= count
                            }
                            if (remaining != 0L || closed || input.read() != -1) throw IOException()
                        }
                    }
                    saved = !closed
                }
            } catch (_: Exception) {
                // A canceled/failed copy must not leave a partial document.
            } finally {
                if (!saved) deleteDocument(app, uri)
                reply(offer, saved)
                saveResult = if (saved) Result.SAVED else Result.FAILED
                saving = false
                notifyChanged()
            }
        }
        notifyChanged()
        true
    }

    fun discard(offer: FileClipboardInbox.Offer) = synchronized(lock) {
        if (!ready || saving || inbox.pending !== offer) return@synchronized
        saving = true // Only one user decision for the pending file may be queued.
        receiveWorker.execute {
            inbox.take(offer)?.let {
                runCatching { it.close() }
                reply(offer, saved = false)
            }
            saving = false
            notifyChanged()
        }
        notifyChanged()
    }

    private fun reply(offer: FileClipboardInbox.Offer, saved: Boolean) {
        with(FileClipboardCodec) {
            val kind = if (saved) ACCEPTED else REJECTED
            send(encode(FileClipboardCodec.Frame(kind, offer.id, offer.size, offer.size))) { !closed }
        }
    }

    fun close() = synchronized(lock) {
        if (closed) return@synchronized
        closed = true
        ready = false
        selected = null
        packets.clear()
        outgoing?.cancelled?.set(true)
        sendWorker.shutdownNow()
        receiveWorker.execute(inbox::clear)
        receiveWorker.shutdown()
        notifyChanged()
    }

    private fun notifyChanged() {
        if (!notificationPending.compareAndSet(false, true)) return
        main.post {
            notificationPending.set(false)
            changed()
        }
    }

    private class PrivateStage(cacheDir: File) : FileClipboardInbox.Stage {
        private val input: FileInputStream
        private val output: FileOutputStream

        init {
            val temp = File.createTempFile("remoe-file-", ".part", cacheDir)
            try {
                output = FileOutputStream(temp)
                try {
                    input = FileInputStream(temp)
                    // Android keeps open descriptors valid after unlink, without persistent cache entries.
                    if (!temp.delete()) {
                        input.close()
                        throw IOException()
                    }
                } catch (error: Exception) {
                    output.close()
                    throw error
                }
            } finally {
                temp.delete()
            }
        }

        override fun append(bytes: ByteArray) = output.write(bytes)
        override fun finish() = output.close()
        override fun open() = input
        override fun close() {
            runCatching { output.close() }
            input.close()
        }
    }

    companion object {
        private const val MAX_PENDING_PACKETS = 64
        private val cleanup = Executors.newSingleThreadExecutor()

        // Only for a CreateDocument result, never an OpenDocument result.
        fun discardDestination(context: Context, uri: Uri) {
            val app = context.applicationContext
            cleanup.execute { deleteDocument(app, uri) }
        }

        private fun isDocument(context: Context, uri: Uri): Boolean =
            uri.scheme == ContentResolver.SCHEME_CONTENT && DocumentsContract.isDocumentUri(context, uri)

        private fun deleteDocument(context: Context, uri: Uri) {
            runCatching {
                if (isDocument(context, uri)) DocumentsContract.deleteDocument(context.contentResolver, uri)
            }
        }
    }
}
