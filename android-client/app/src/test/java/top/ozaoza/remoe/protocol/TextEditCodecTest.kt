package top.ozaoza.remoe.protocol

import org.junit.Assert.*
import org.junit.Test

class TextEditCodecTest {
    @Test
    fun replacementMatchesHostGoldenBytes() {
        val golden = "525458450b00180002000000070000000200000001000000e4b8adf09f9a80"
            .chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        assertArrayEquals(golden, TextEditCodec.encode(2, "中🚀", 2u, 1u))
        assertNotNull(TextEditCodec.encode(2, "", 1u, UInt.MAX_VALUE))
        assertThrows(ProtocolException::class.java) { TextInputCodec.decode(golden) }
    }

    @Test
    fun rejectsUnanchoredDeletesInvalidUnicodeAndInvalidSequences() {
        assertNull(TextEditCodec.encode(1, "a", 2u, 0u))
        assertNull(TextEditCodec.encode(0, "", 2u, 0u))
        assertNull(TextEditCodec.encode(0, "a", 0u, 0u))
        assertNull(TextEditCodec.encode(0, "a", 1u, 1u))
        assertNull(TextEditCodec.encode(0, "a", 1u, 2u))
        assertNull(TextEditCodec.encode(-1, "a", 2u, 1u))
        assertNull(TextEditCodec.encode(4097, "a", 2u, 1u))
        for (invalid in listOf(0, 0xd83d, 0xde80)) {
            assertNull(TextEditCodec.encode(0, invalid.toChar().toString(), 1u, 0u))
        }
    }

    @Test
    fun checksUtf8ByteCountNotJustUtf16Length() {
        val maximum = "中".repeat(5460) + "🚀"
        assertEquals(16408, TextEditCodec.encode(0, maximum, 1u, 0u)?.size)
        assertNull(TextEditCodec.encode(0, maximum + "a", 1u, 0u))
    }
}
