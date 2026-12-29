package top.ozaoza.remoe.rtc

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.SessionExtension
import top.ozaoza.remoe.protocol.VideoRateControl

class VideoAdaptationTest {
    private val weak = SessionExtension.WEAK_NETWORK
    private val resize = SessionExtension.ADAPTIVE_RESOLUTION
    private val cbr = VideoRateControl.CBR
    private val legacySdp = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"

    @Test fun offersOnlySelectedOptionsInCbr() {
        assertTrue(videoAdaptationExtensions(cbr, false, false, true).isEmpty())
        assertEquals(setOf(weak), videoAdaptationExtensions(cbr, true, false, true))
        assertEquals(setOf(resize), videoAdaptationExtensions(cbr, false, true, true))
        assertEquals(setOf(weak, resize), videoAdaptationExtensions(cbr, true, true, true))
        assertEquals(setOf(weak), videoAdaptationExtensions(cbr, true, true, false))
        assertTrue(videoAdaptationExtensions(VideoRateControl.FIXED_QUALITY, true, true, true).isEmpty())
    }

    @Test fun echoIsIndependentAndLegacyHostEnablesNeither() {
        val offered = SessionExtension.advertised(SessionExtension.offer(legacySdp, setOf(weak, resize)))
        assertEquals(setOf(weak, resize), offered)
        assertTrue(offered.intersect(SessionExtension.advertised(legacySdp)).isEmpty())
        val answer = SessionExtension.offer(legacySdp, setOf(resize))
        assertEquals(setOf(resize), offered.intersect(SessionExtension.advertised(answer)))
        val conflicting = answer.replace("v=0\r\n", "v=0\r\na=x-remoe-adaptive-resolution:2\r\n")
        assertTrue(offered.intersect(SessionExtension.advertised(conflicting)).isEmpty())
    }
}
