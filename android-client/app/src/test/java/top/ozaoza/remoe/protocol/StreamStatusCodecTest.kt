package top.ozaoza.remoe.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class StreamStatusCodecTest {
    @Test
    fun acceptsLegacyAndNegotiatedWireFormats() {
        val legacy = bytes("524d53540b001400040302010807060504030201")
        val expected = StreamStatus(0x01020304u, 0x0102030405060708uL, null)
        assertEquals(expected, StreamStatusCodec.decodeOrNull(legacy, false))
        val historical = bytes("524d53540b001800040302010807060504030201d2040000")
        assertEquals(expected.copy(encodeTimeUs = 1234u), StreamStatusCodec.decodeOrNull(historical, false))
        val upgraded = historical.copyOf().apply { this[4] = 12 }
        assertNull(StreamStatusCodec.decodeOrNull(upgraded, false))
        assertEquals(expected.copy(encodeTimeUs = 1234u), StreamStatusCodec.decodeOrNull(upgraded, true))
        assertEquals(expected, StreamStatusCodec.decodeOrNull(upgraded.copyOf().apply { this[20] = 0; this[21] = 0 }, true))
    }

    @Test
    fun rejectsWrongMagicAndLengths() {
        val valid = bytes("524d53540c001800040302010807060504030201d2040000")
        assertNull(StreamStatusCodec.decodeOrNull(valid.copyOf(23), true))
        assertNull(StreamStatusCodec.decodeOrNull(valid.copyOf(25), true))
        assertNull(StreamStatusCodec.decodeOrNull(valid.copyOf().apply { this[6] = 20 }, true))
        assertNull(StreamStatusCodec.decodeOrNull(valid.copyOf().apply { this[0] = 0 }, true))
        assertNull(StreamStatusCodec.decodeOrNull(valid.copyOf(20).apply { this[6] = 20 }, true))
    }

    @Test
    fun preservesMediaSdpAndMatchesOnlyTheExactSessionAttribute() {
        for (eol in listOf("\r\n", "\n")) {
            val session = "v=0${eol}a=x-remoe-repair:1$eol"
            val media = "m=audio 9 UDP/TLS/RTP/SAVPF 111${eol}a=fmtp:111 maxaveragebitrate=96000$eol"
            val marker = "a=x-remoe-stream-status:12$eol"
            val advertised = StreamStatusCodec.advertiseInSdp(session + media)
            assertEquals(session + marker + media, advertised)
            assertEquals(advertised, StreamStatusCodec.advertiseInSdp(advertised))
            assertTrue(StreamStatusCodec.isAdvertised(advertised))
            assertFalse(StreamStatusCodec.isAdvertised(session + media + marker))
            assertFalse(StreamStatusCodec.isAdvertised(session + "a=x-remoe-stream-status:120$eol" + media))
        }
    }

    private fun bytes(hex: String) = hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
}
