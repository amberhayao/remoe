package top.ozaoza.remoe.rtc
import org.junit.Assert.*
import org.junit.Test
class OpusSdpTest {
    private val video = "m=video 9 UDP/TLS/RTP/SAVPF 109\r\na=rtpmap:109 H264/90000\r\na=fmtp:109 profile-level-id=42e01f\r\n"
    private val audio = "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=rtpmap:111 opus/48000/2\r\na=fmtp:111 minptime=10;useinbandfec=1;maxaveragebitrate=96000\r\n"
    @Test fun preservesVideoAndUsesExistingOpusPayload() {
        val changed = OpusSdp.withBitrate("v=0\r\n" + video + audio, 32)
        assertTrue(changed.contains(video))
        assertTrue(changed.contains("a=fmtp:111 minptime=10;useinbandfec=1;maxaveragebitrate=32000"))
        assertEquals(32000, OpusSdp.bitrateFromAnswer(changed))
        assertEquals(192000, OpusSdp.bitrateFromAnswer(OpusSdp.withBitrate(changed, 192)))
    }
    @Test fun addsMissingFmtpAndSupportsBoundaries() {
        for (rate in listOf(6, 96, 510)) {
            val changed = OpusSdp.withBitrate("m=audio 9 UDP/TLS/RTP/SAVPF 109\na=rtpmap:109 opus/48000/2\n", rate)
            assertEquals(rate * 1000, OpusSdp.bitrateFromAnswer(changed))
            assertTrue(changed.endsWith("\r\n"))
        }
    }
    @Test fun rejectsInvalidRatesAndRemovedOrMissingAudio() {
        for (rate in listOf(-1, 0, 5, 511, Int.MAX_VALUE))
            assertThrows(IllegalArgumentException::class.java) { OpusSdp.withBitrate(audio, rate) }
        assertThrows(IllegalArgumentException::class.java) { OpusSdp.withBitrate(video, 96) }
        assertThrows(IllegalArgumentException::class.java) { OpusSdp.withBitrate(audio.replace("m=audio 9 ", "m=audio 0 "), 96) }
        assertNull(OpusSdp.bitrateFromAnswer(video))
    }
}
