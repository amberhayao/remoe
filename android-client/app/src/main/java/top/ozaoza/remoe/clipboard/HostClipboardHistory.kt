package top.ozaoza.remoe.clipboard

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.CharacterCodingException
import top.ozaoza.remoe.protocol.Protocol

/** An opt-in snapshot from the Host, separate from the current-session CLIP messages. */
internal class HostClipboardHistory {
    enum class State { OFF, WAITING, AVAILABLE, HOST_DISABLED, FAILED }
    data class Entry(val text: String, val timestampMs: Long)
    data class Snapshot(val state: State = State.OFF, val entries: List<Entry> = emptyList())

    private var nextId = 0
    private var subscription: Int? = null
    private var payload: ByteArray? = null
    private var received = 0
    private var current = Snapshot()

    @Synchronized
    fun subscribe(send: (ByteArray) -> Boolean): Boolean {
        if (subscription != null) return true
        if (++nextId == 0) ++nextId
        subscription = nextId
        current = Snapshot(State.WAITING)
        if (send(request(nextId, true))) return true
        clear()
        return false
    }

    @Synchronized
    fun clear(): Int? {
        val id = subscription
        subscription = null
        payload = null
        received = 0
        current = Snapshot()
        return id
    }

    @Synchronized
    fun snapshot(): Snapshot = current

    @Synchronized
    fun isCurrent(entry: Entry): Boolean = current.entries.any { it === entry }

    @Synchronized
    fun receive(message: ByteArray): Boolean {
        val id = subscription ?: return false
        if (message.size < 8) return false
        val source = ByteBuffer.wrap(message).order(ByteOrder.LITTLE_ENDIAN)
        if (source.int != CHUNK_MAGIC || source.int != id) return false
        try {
            require(message.size in (CHUNK_HEADER + 1)..MAX_MESSAGE)
            val size = source.int
            val offset = source.int
            require(size in PAYLOAD_HEADER..MAX_PAYLOAD && offset in 0 until size &&
                source.remaining() <= size - offset)
            if (offset == 0) {
                payload = ByteArray(size)
                received = 0
            }
            val target = requireNotNull(payload)
            require(size == target.size && offset == received)
            val length = source.remaining()
            source.get(target, offset, length)
            received += length
            if (received != size) return false
            payload = null
            received = 0
            current = decodePayload(target)
        } catch (_: IllegalArgumentException) {
            payload = null
            received = 0
            current = Snapshot(State.FAILED)
        }
        return true
    }

    companion object {
        private const val REQUEST_MAGIC = 0x51484c43 // CLHQ
        const val CHUNK_MAGIC = 0x48504c43 // CLPH
        private const val CHUNK_HEADER = 16
        private const val MAX_MESSAGE = 16 * 1024
        private const val PAYLOAD_HEADER = 8
        private const val ENTRY_HEADER = 12
        private const val MAX_ENTRIES = 50
        private const val MAX_TEXT = 10 * 1024 * 1024
        private const val MAX_PAYLOAD = PAYLOAD_HEADER + MAX_ENTRIES * ENTRY_HEADER + MAX_TEXT

        fun request(id: Int, subscribe: Boolean): ByteArray = ByteBuffer.allocate(12)
            .order(ByteOrder.LITTLE_ENDIAN).putInt(REQUEST_MAGIC).putInt(id)
            .putInt(if (subscribe) 1 else 0).array()

        private fun decodePayload(bytes: ByteArray): Snapshot {
            val source = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val status = source.int
            val count = source.int
            if (status == 1) {
                require(count == 0 && !source.hasRemaining())
                return Snapshot(State.HOST_DISABLED)
            }
            require(status == 0 && count in 0..MAX_ENTRIES && count <= source.remaining() / ENTRY_HEADER)
            val entries = ArrayList<Entry>(count)
            val seen = HashSet<String>(count)
            var textBytes = 0
            repeat(count) {
                require(source.remaining() >= ENTRY_HEADER)
                val length = source.int
                val timestamp = source.long
                require(length in 1..Protocol.MAX_CLIPBOARD_TEXT_SIZE &&
                    length <= source.remaining() && length <= MAX_TEXT - textBytes && timestamp >= 0)
                val start = source.position()
                val text = try {
                    bytes.decodeToString(start, start + length, throwOnInvalidSequence = true)
                } catch (_: CharacterCodingException) {
                    throw IllegalArgumentException("Invalid clipboard history text")
                }
                require('\u0000' !in text && seen.add(text))
                source.position(start + length)
                textBytes += length
                entries += Entry(text, timestamp)
            }
            require(!source.hasRemaining())
            return Snapshot(State.AVAILABLE, entries)
        }
    }
}
