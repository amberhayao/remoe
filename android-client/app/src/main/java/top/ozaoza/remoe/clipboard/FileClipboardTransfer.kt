package top.ozaoza.remoe.clipboard

import java.io.Closeable
import java.io.IOException
import java.io.InputStream

internal enum class FilePacketResult { SENT, FULL, CLOSED }

/** Runs on a file worker. The send callback rechecks the gate at the actual write. */
internal fun sendClipboardFile(
    id: Int,
    name: String,
    size: Long,
    open: () -> InputStream,
    active: () -> Boolean,
    send: (ByteArray, () -> Boolean) -> FilePacketResult,
): Boolean {
    with(FileClipboardCodec) {
        val filename = encodeName(name) ?: return false
        if (!active() || size !in 0..MAX_FILE) return false
        var offset = 0L
        var began = false
        fun write(kind: Int, payload: ByteArray = byteArrayOf(), gate: () -> Boolean = active): Boolean {
            val bytes = encode(FileClipboardCodec.Frame(kind, id, size, offset, payload))
            val waitMs = if (kind == CANCEL) 250 else 10_000
            val start = System.nanoTime()
            while (gate()) {
                when (send(bytes, gate)) {
                    FilePacketResult.SENT -> return true
                    FilePacketResult.CLOSED -> return false
                    FilePacketResult.FULL -> {
                        if (System.nanoTime() - start >= waitMs * 1_000_000L) return false
                        Thread.sleep(2)
                    }
                }
            }
            return false
        }
        var complete = false
        try {
            open().use { input ->
                if (!write(BEGIN, filename)) return false
                began = true
                while (offset < size) {
                    val chunk = ByteArray(minOf(MAX_CHUNK.toLong(), size - offset).toInt())
                    var read = 0
                    while (read < chunk.size && active()) {
                        val count = input.read(chunk, read, chunk.size - read)
                        if (count <= 0) return false
                        read += count
                    }
                    if (read != chunk.size || !write(DATA, chunk)) return false
                    offset += read
                }
                if (!active() || input.read() != -1) return false
            }
            complete = write(END)
            return complete
        } catch (_: IOException) {
            return false
        } catch (_: SecurityException) {
            return false
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            return false
        } finally {
            if (began && !complete && !Thread.currentThread().isInterrupted) {
                try {
                    // Outgoing cancel applies to our send only, even if peer IDs overlap.
                    write(CANCEL, gate = { true })
                } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                }
            }
        }
    }
}

/** One private staging file; callers serialize the receiver and never use a wire name as a path. */
internal class FileClipboardInbox(private val createStage: () -> Stage) {
    class Offer(val id: Int, val name: String, val size: Long)

    interface Stage : Closeable {
        fun append(bytes: ByteArray)
        fun finish()
        fun open(): InputStream
    }

    private var stage: Stage? = null
    private var receiving: Offer? = null
    private var offset = 0L
    private var count = 0
    private var bytes = 0L
    @Volatile var pending: Offer? = null
        private set

    fun receive(frame: FileClipboardCodec.Frame): Unit = with(FileClipboardCodec) {
        try {
            when (frame.kind) {
                BEGIN -> {
                    dropPartial()
                    if (count >= 256 || bytes + frame.size > 256L * 1024 * 1024) return@with
                    val name = decodeName(frame.payload) ?: return@with
                    clear()
                    stage = createStage()
                    receiving = Offer(frame.id, name, frame.size)
                    offset = 0
                    count++
                    bytes += frame.size
                }
                CANCEL -> {
                    if (receiving?.let { it.id == frame.id && it.size == frame.size } == true) clear()
                }
                DATA, END -> {
                    val offer = receiving ?: return@with
                    if (offer.id != frame.id) return@with
                    if (offer.size != frame.size || offset != frame.offset) {
                        clear()
                        return@with
                    }
                    if (frame.kind == DATA) {
                        checkNotNull(stage).append(frame.payload)
                        offset += frame.payload.size
                    } else {
                        checkNotNull(stage).finish()
                        receiving = null
                        pending = offer
                    }
                }
                else -> Unit
            }
        } catch (_: IOException) {
            clear()
        }
    }

    fun take(offer: Offer): Stage? {
        if (pending !== offer) return null
        pending = null
        return stage.also { stage = null }
    }

    fun dropPartial() {
        if (receiving != null) clear()
    }

    fun clear() {
        pending = null
        receiving = null
        runCatching { stage?.close() }
        stage = null
    }
}
