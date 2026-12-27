package top.ozaoza.remoe.rtc

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.ProtocolException
import top.ozaoza.remoe.protocol.SessionExtension
import top.ozaoza.remoe.protocol.StreamStatusCodec
import top.ozaoza.remoe.protocol.VideoCodec
import top.ozaoza.remoe.protocol.VideoRateControl

class VideoCodecSdpTest {
    @Test
    fun preferenceOrderAndStoredDefaults() {
        assertEquals(listOf(VideoCodec.AV1, VideoCodec.H265, VideoCodec.H264), VideoCodecPreference.AUTOMATIC.codecOrder)
        assertEquals(listOf(VideoCodec.H265, VideoCodec.AV1, VideoCodec.H264), VideoCodecPreference.H265.codecOrder)
        assertEquals(listOf(VideoCodec.H264, VideoCodec.AV1), VideoCodecPreference.H264.codecOrder)
        assertEquals(listOf(VideoCodec.AV1, VideoCodec.H264), VideoCodecPreference.AV1.codecOrder)
        assertEquals(VideoCodecPreference.AUTOMATIC, VideoCodecPreference.fromStored(null))
        assertEquals(VideoCodecPreference.AUTOMATIC, VideoCodecPreference.fromStored("unknown"))
        assertEquals(VideoCodecPreference.LEGACY, VideoCodecPreference.fromStored("LEGACY"))
    }

    @Test
    fun offerMarkerIsVideoLocalAndPreservesOtherAttributes() {
        val opus = OpusSdp.withBitrate(sdp("104 105 102"), 96)
        val original = StreamStatusCodec.advertiseInSdp(opus)
        val marker = "a=x-remoe-video-codecs:1\r\n"
        val marked = offer(original, VideoCodecPreference.H265).signaledSdp
        assertEquals(original, marked.replace(marker, ""))
        assertTrue(marked.contains("a=fmtp:102 packetization-mode=1\r\n${marker}m=application"))
        assertTrue(StreamStatusCodec.isAdvertised(marked))
        assertEquals(96000, OpusSdp.bitrateFromAnswer(marked))
    }

    @Test
    fun allEnabledExtensionsCoexistWithOpusTelemetryAndVideoNegotiation() {
        val video = offer(OpusSdp.withBitrate(sdp("104 105 102"), 96), VideoCodecPreference.H265)
        val enabled = SessionExtension.entries.toSet()
        val signaled = SessionExtension.offer(StreamStatusCodec.advertiseInSdp(video.signaledSdp), enabled)
        assertEquals(enabled, SessionExtension.advertised(signaled))
        assertTrue(StreamStatusCodec.isAdvertised(signaled))
        assertEquals(96000, OpusSdp.bitrateFromAnswer(signaled))
        assertEquals(video.signaledSdp.substringAfter("m="), signaled.substringAfter("m="))
        val answer = SessionExtension.offer(sdp("104"), enabled)
        assertEquals(VideoCodec.H265, VideoCodecSdp.answerCodec(answer, video))
        assertEquals(enabled, SessionExtension.advertised(answer))
    }

    @Test
    fun newerAndOlderHostsCanSelectAnyOfferedCompatibleVideoPayload() {
        val offer = offer(sdp("104 105 102"), VideoCodecPreference.H265)
        assertEquals(VideoCodec.H265, VideoCodecSdp.answerCodec(sdp("104"), offer))
        assertEquals(VideoCodec.AV1, VideoCodecSdp.answerCodec(sdp("105"), offer))
        assertEquals(VideoCodec.H264, VideoCodecSdp.answerCodec(sdp("102"), offer))
    }

    @Test
    fun unavailableH265IsNotInventedAndLegacyDoesNotAdvertiseMarker() {
        val original = sdp("105 102")
        val modern = offer(original, VideoCodecPreference.H265)
        assertEquals(listOf(VideoCodec.AV1, VideoCodec.H264), modern.payloads.map { it.codec })
        assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.answerCodec(sdp("104"), modern) }
        val legacy = offer(original, VideoCodecPreference.LEGACY)
        assertEquals(original, legacy.signaledSdp)
        assertEquals(VideoCodec.H264, VideoCodecSdp.answerCodec(sdp("102"), legacy))
        assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.answerCodec(sdp("104"), legacy) }
    }

    @Test
    fun fixedQualityUsesUnmarkedAv1WithoutChangingTheCbrPreference() {
        for (preference in VideoCodecPreference.entries) {
            val policy = preference.offerPolicy(VideoRateControl.FIXED_QUALITY)
            assertEquals(listOf(VideoCodec.AV1), policy.order)
            val original = sdp("105")
            val offer = VideoCodecSdp.prepareOffer(original, policy)
            assertEquals(original, offer.signaledSdp)
            assertEquals(VideoCodec.AV1, VideoCodecSdp.answerCodec(original, offer))
            assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.answerCodec(sdp("102"), offer) }
            assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.prepareOffer(sdp("105 102"), policy) }
            assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.prepareOffer(sdp("105 104"), policy) }
        }
        assertEquals(
            listOf(VideoCodec.H265, VideoCodec.AV1, VideoCodec.H264),
            VideoCodecPreference.H265.offerPolicy(VideoRateControl.CBR).order,
        )
    }

    @Test
    fun payloadOrderAndAnswerVideoIdentityAreChecked() {
        assertThrows(IllegalArgumentException::class.java) { offer(sdp("102 105 104"), VideoCodecPreference.AUTOMATIC) }
        val offer = offer(sdp("105 104 102"), VideoCodecPreference.AUTOMATIC)
        for (badAnswer in listOf(
            sdp("105 102"),
            sdp("105").replace("AV1/90000", "H265/90000"),
            sdp("104").replace("H265/90000", "H265/48000"),
            sdp("104").replace("m=video 9", "m=video 0"),
            sdp("105").replace("a=mid:1", "a=mid:4"),
            sdp("105").replace("a=sendonly", "a=recvonly"),
            sdp("104").replace("profile-id=1", "profile-id=2"),
            sdp("104").replace("profile-id=1", "profile-id=1;sprop-max-don-diff=1"),
            sdp("102").replace("packetization-mode=1", "packetization-mode=0"),
            sdp("105").replace("a=rtpmap:105", "a=rtpmap:108"),
        )) assertThrows(IllegalArgumentException::class.java) { VideoCodecSdp.answerCodec(badAnswer, offer) }
    }

    @Test
    fun streamHeaderMustMatchAcceptedAnswer() {
        val offer = offer(sdp("104 105 102"), VideoCodecPreference.H265)
        val codec = VideoCodecSdp.answerCodec(sdp("105"), offer)
        VideoCodecSdp.requireStreamCodec(codec, VideoCodec.AV1)
        assertThrows(ProtocolException::class.java) { VideoCodecSdp.requireStreamCodec(codec, VideoCodec.H265) }
        assertThrows(ProtocolException::class.java) { VideoCodecSdp.requireStreamCodec(null, VideoCodec.AV1) }
    }

    private fun offer(sdp: String, preference: VideoCodecPreference) =
        VideoCodecSdp.prepareOffer(sdp, preference.offerPolicy(VideoRateControl.CBR))

    private fun sdp(types: String): String = listOf(
        "v=0",
        "o=- 0 0 IN IP4 127.0.0.1",
        "s=-",
        "t=0 0",
        "a=group:BUNDLE 0 1 2",
        "a=x-remoe-other-feature:1",
        "m=audio 9 UDP/TLS/RTP/SAVPF 111",
        "a=mid:0",
        "a=rtpmap:111 opus/48000/2",
        "m=video 9 UDP/TLS/RTP/SAVPF $types",
        "c=IN IP4 0.0.0.0",
        "a=mid:1",
        "a=sendonly",
        "a=rtpmap:105 AV1/90000",
        "a=rtpmap:104 H265/90000",
        "a=fmtp:104 profile-id=1",
        "a=rtpmap:102 H264/90000",
        "a=fmtp:102 packetization-mode=1",
        "m=application 9 UDP/DTLS/SCTP webrtc-datachannel",
        "a=mid:2",
    ).joinToString("\r\n", postfix = "\r\n")
}
