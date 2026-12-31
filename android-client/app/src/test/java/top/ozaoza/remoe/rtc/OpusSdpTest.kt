package top.ozaoza.remoe.rtc

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class OpusSdpTest {
    private val head = "v=0\r\na=group:BUNDLE 0 1 2\r\n"
    private val video = "m=video 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:0\r\n" +
        "a=recvonly\r\na=rtpmap:111 H264/90000\r\na=fmtp:111 profile-level-id=42e01f\r\n"
    private val data = "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\na=mid:2\r\n"
    private val audio = "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:1\r\na=recvonly\r\n" +
        "a=rtpmap:111 opus/48000/2\r\n"

    @Test fun replacesOnlyTheOpusParameterAndKeepsTheRestOfTheOfferByteForByte() {
        val otherParams = "minptime=10;useinbandfec=1;stereo=1"
        val offer = head + video + audio + "a=fmtp:111 $otherParams;MAXAVERAGEBITRATE = 64000\r\n" + data
        val expected = head + video + audio + "a=fmtp:111 $otherParams;maxaveragebitrate=96000\r\n" + data
        assertEquals(expected, OpusSdp.withReceiveBitrate(offer))
        assertEquals(expected, OpusSdp.withReceiveBitrate(expected))
    }

    @Test fun insertsFmtpForTheDynamicPayloadWithoutChangingOtherLineEndings() {
        val lfOnlyAudio = audio.replace("111", "120").replace("\r\n", "\n")
        assertEquals(
            head + video + lfOnlyAudio + "a=fmtp:120 maxaveragebitrate=96000\n" + data,
            OpusSdp.withReceiveBitrate(head + video + lfOnlyAudio + data),
        )
        assertEquals(
            audio.trimEnd() + "\r\na=fmtp:111 maxaveragebitrate=96000",
            OpusSdp.withReceiveBitrate(audio.trimEnd()),
        )
    }

    @Test fun doesNotInventAudioOrTouchInactiveOrUnlistedPayloads() {
        assertNull(OpusSdp.withReceiveBitrate(head + video + data))
        assertNull(OpusSdp.withReceiveBitrate(audio.replace("a=recvonly", "a=inactive")))
        assertNull(OpusSdp.withReceiveBitrate(audio.replace("m=audio 9", "m=audio 0")))
        assertNull(OpusSdp.withReceiveBitrate(audio.replace("a=rtpmap:111", "a=rtpmap:112")))
        assertNull(OpusSdp.withReceiveBitrate(audio.replace("opus/48000/2", "opus/48000/1")))
        assertNull(OpusSdp.withReceiveBitrate(audio + audio))
    }

    @Test fun acceptsOnlyAnActiveSendingOpusAnswerWithAnInRangeCap() {
        val sending = audio.replace("a=recvonly", "a=sendonly")
        assertEquals(96_000, OpusSdp.answerBitrateForPlayback(sending + "a=fmtp:111 maxaveragebitrate=96000\r\n"))
        assertEquals(6_000, OpusSdp.answerBitrateForPlayback(sending + "a=fmtp:111 MAXAVERAGEBITRATE = 6000\r\n"))
        val cap = "a=fmtp:111 stereo=1;maxaveragebitrate=96000\r\n"
        assertNull(OpusSdp.answerBitrateForPlayback(video + data))
        assertNull(OpusSdp.answerBitrateForPlayback(sending.replace("m=audio 9", "m=audio 0") + cap))
        assertNull(OpusSdp.answerBitrateForPlayback(sending.replace("a=sendonly", "a=inactive") + cap))
        assertNull(OpusSdp.answerBitrateForPlayback(audio + cap))
        assertNull(OpusSdp.answerBitrateForPlayback(sending.replace("opus/48000/2", "PCMU/8000") + cap))
    }

    @Test fun appliesTheSelectedCapIncludingBothOpusLimits() {
        val sending = audio.replace("a=recvonly", "a=sendonly")
        for (kbps in listOf(6, 96, 128, 510)) {
            val fmtp = "a=fmtp:111 maxaveragebitrate=${kbps * 1000}\r\n"
            assertEquals(head + video + audio + fmtp + data, OpusSdp.withReceiveBitrate(head + video + audio + data, kbps))
            assertEquals(kbps * 1000, OpusSdp.answerBitrateForPlayback(sending + fmtp, kbps))
        }
        assertNull(OpusSdp.answerBitrateForPlayback(sending + "a=fmtp:111 maxaveragebitrate=96000\r\n", 32))
    }

    @Test fun mutesRatherThanThrowingForMissingMalformedDuplicateOrExcessiveCaps() {
        val sending = audio.replace("a=recvonly", "a=sendonly")
        assertNull(OpusSdp.answerBitrateForPlayback(sending))
        for (value in listOf("oops", "", "5999", "96001", "99999999999", "+96000", "96000;maxaveragebitrate=90000")) {
            assertNull(OpusSdp.answerBitrateForPlayback(sending + "a=fmtp:111 maxaveragebitrate=$value\r\n"))
        }
        val cap = "a=fmtp:111 maxaveragebitrate=96000\r\n"
        assertNull(OpusSdp.answerBitrateForPlayback(sending + cap + cap))
        assertNull(OpusSdp.answerBitrateForPlayback(sending + cap.replace("fmtp:111", "fmtp:107")))
    }
}
