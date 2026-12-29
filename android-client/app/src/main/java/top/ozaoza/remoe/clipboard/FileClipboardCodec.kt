package top.ozaoza.remoe.clipboard

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.CharBuffer
import java.nio.charset.CharacterCodingException
import java.util.Locale

/** The packed little-endian FileClipboardHeader in src/file_clipboard.h. */
internal object FileClipboardCodec {
    const val MAGIC = 0x504c4346
    const val HEADER_SIZE = 36
    const val MAX_FILE = 64L * 1024 * 1024
    const val MAX_CHUNK = 16 * 1024
    const val MAX_PACKET = HEADER_SIZE + MAX_CHUNK
    const val QUEUE_LIMIT = 256 * 1024
    private const val MAX_NAME = 240

    const val BEGIN = 1
    const val DATA = 2
    const val END = 3
    const val CANCEL = 4
    const val ACCEPTED = 5
    const val REJECTED = 6

    data class Frame(
        val kind: Int, val id: Int, val size: Long, val offset: Long, val payload: ByteArray = byteArrayOf(),
    )

    fun encode(frame: Frame): ByteArray {
        require(valid(frame))
        return ByteBuffer.allocate(HEADER_SIZE + frame.payload.size).order(ByteOrder.LITTLE_ENDIAN).apply {
            putInt(MAGIC)
            putShort(1)
            putShort(HEADER_SIZE.toShort())
            putInt(frame.kind)
            putInt(frame.id)
            putLong(frame.size)
            putLong(frame.offset)
            putInt(frame.payload.size)
            put(frame.payload)
        }.array()
    }

    fun decode(bytes: ByteArray): Frame? {
        if (bytes.size !in HEADER_SIZE..MAX_PACKET) return null
        val buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        if (buffer.int != MAGIC || buffer.short.toInt() != 1 || buffer.short.toInt() != HEADER_SIZE) return null
        val kind = buffer.int
        val id = buffer.int
        val size = buffer.long
        val offset = buffer.long
        if (buffer.int != buffer.remaining()) return null
        return Frame(kind, id, size, offset, bytes.copyOfRange(HEADER_SIZE, bytes.size)).takeIf(::valid)
    }

    fun encodeName(name: String): ByteArray? {
        if (name.length !in 1..MAX_NAME || !safeName(name)) return null
        return try {
            val encoded = Charsets.UTF_8.newEncoder().encode(CharBuffer.wrap(name))
            if (encoded.remaining() > MAX_NAME) null else ByteArray(encoded.remaining()).also { encoded.get(it) }
        } catch (_: CharacterCodingException) {
            null
        }
    }

    fun decodeName(bytes: ByteArray): String? {
        if (bytes.size !in 1..MAX_NAME) return null
        return try {
            Charsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(bytes)).toString().takeIf(::safeName)
        } catch (_: CharacterCodingException) {
            null
        }
    }

    private fun valid(frame: Frame): Boolean {
        if (frame.id == 0 || frame.size !in 0..MAX_FILE || frame.offset !in 0..frame.size) return false
        return when (frame.kind) {
            BEGIN -> frame.offset == 0L && decodeName(frame.payload) != null
            DATA -> frame.payload.size in 1..MAX_CHUNK && frame.payload.size <= frame.size - frame.offset
            END, ACCEPTED, REJECTED -> frame.offset == frame.size && frame.payload.isEmpty()
            CANCEL -> frame.payload.isEmpty()
            else -> false
        }
    }

    private fun safeName(name: String): Boolean {
        if (name.isEmpty() || name.endsWith('.') || name.endsWith(' ') ||
            name.any { it < ' ' || it == '\u007f' || it in "<>:\"/\\|?*" }
        ) return false
        val stem = name.substringBefore('.').trimEnd(' ').uppercase(Locale.ROOT)
        if (stem in setOf("CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$")) return false
        return !(stem.length == 4 && (stem.startsWith("COM") || stem.startsWith("LPT")) &&
            stem.last() in "0123456789¹²³")
    }
}
