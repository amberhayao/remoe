package top.ozaoza.remoe.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.CharBuffer
import java.nio.charset.CharacterCodingException

// RTXE keeps the old RTXT edit fields but has its own magic and a required base for deletions.
internal object TextEditCodec {
    const val MAGIC = 0x45585452
    const val HEADER_SIZE = 24
    const val MAX_BYTES = 16 * 1024
    const val MAX_BACKSPACES = 4096

    fun encode(backspaces: Int, text: String, sequence: UInt, base: UInt): ByteArray? {
        if (sequence == 0u || backspaces !in 0..MAX_BACKSPACES || text.length > MAX_BYTES ||
            (backspaces == 0 && text.isEmpty()) || (backspaces > 0 && base == 0u) ||
            (base != 0u && sequence - base !in 1u..0x7fffffffu) || text.any { it.code == 0 }
        ) return null
        val payload = try {
            Charsets.UTF_8.newEncoder().encode(CharBuffer.wrap(text))
        } catch (_: CharacterCodingException) {
            return null
        }
        val size = payload.remaining()
        if (size > MAX_BYTES) return null
        return ByteBuffer.allocate(HEADER_SIZE + size).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(MAGIC)
            .putShort(Protocol.VERSION.toShort())
            .putShort(HEADER_SIZE.toShort())
            .putInt(backspaces)
            .putInt(size)
            .putInt(sequence.toInt())
            .putInt(base.toInt())
            .put(payload)
            .array()
    }
}
