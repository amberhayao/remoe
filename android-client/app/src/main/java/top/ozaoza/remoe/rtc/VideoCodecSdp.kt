package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.ProtocolException
import top.ozaoza.remoe.protocol.VideoCodec
import top.ozaoza.remoe.protocol.VideoRateControl

enum class VideoCodecPreference(private val preferred: VideoCodec? = null) {
    AUTOMATIC,
    AV1(VideoCodec.AV1),
    H265(VideoCodec.H265),
    H264(VideoCodec.H264),
    LEGACY,
    ;

    internal val codecOrder: List<VideoCodec>
        get() = when (this) {
            AUTOMATIC -> listOf(VideoCodec.AV1, VideoCodec.H265, VideoCodec.H264)
            LEGACY -> listOf(VideoCodec.AV1, VideoCodec.H264)
            else -> (listOfNotNull(preferred) + LEGACY.codecOrder).distinct()
        }

    internal fun offerPolicy(rateControl: VideoRateControl): VideoCodecOfferPolicy = when {
        // The fixed-quality sender is AV1-only and uses the original media path.
        rateControl == VideoRateControl.FIXED_QUALITY -> VideoCodecOfferPolicy(listOf(VideoCodec.AV1), false)
        this == LEGACY -> VideoCodecOfferPolicy(null, false)
        else -> VideoCodecOfferPolicy(codecOrder, true)
    }

    internal companion object {
        fun fromStored(value: String?): VideoCodecPreference =
            entries.firstOrNull { it.name == value } ?: AUTOMATIC
    }
}

internal data class VideoCodecOfferPolicy(val order: List<VideoCodec>?, val modern: Boolean)

/** Native video selection uses RTP payloads, not an in-band codec mask. */
internal object VideoCodecSdp {
    private const val OFFER_ATTRIBUTE = "a=x-remoe-video-codecs:1"
    private val mediaLine = Regex("(?m)^m=[^\r\n]+(?:\r\n|\n|$)")
    private val whitespace = Regex("[ \t]+")

    data class Payload(val type: Int, val codec: VideoCodec)

    data class Offer(
        val signaledSdp: String,
        val mid: String?,
        val payloads: List<Payload>,
        val modern: Boolean,
    )

    fun rtpCodec(name: String): VideoCodec? = VideoCodec.entries.firstOrNull {
        it.name.equals(name, ignoreCase = true)
    }

    fun supportsParameters(codec: VideoCodec, parameters: Map<String, String>): Boolean = when (codec) {
        VideoCodec.AV1 -> (parameters["profile"] ?: "0") == "0"
        VideoCodec.H265 -> (parameters["profile-id"] ?: "1") == "1" &&
            (parameters["sprop-max-don-diff"] ?: "0") == "0"
        VideoCodec.H264 -> parameters["packetization-mode"] == "1"
    }

    fun prepareOffer(sdp: String, policy: VideoCodecOfferPolicy): Offer {
        val media = videoMedia(sdp, policy.modern)
        val payloads = if (policy.order == null) {
            media.payloads.filter { it.codec != VideoCodec.H265 }
        } else {
            media.payloads
        }
        require(payloads.isNotEmpty()) { "SDP has no usable video payload" }
        policy.order?.let { requested ->
            val offered = payloads.map { it.codec }.distinct()
            require(offered == requested.filter { it in offered }.distinct()) {
                "SDP video payload order does not match codec preferences"
            }
        }
        if (!policy.modern) return Offer(sdp, media.mid, payloads, false)
        val before = sdp.substring(0, media.insertAt)
        val separator = if (before.endsWith('\n')) "" else media.lineEnding
        val signaledSdp = before + separator + OFFER_ATTRIBUTE + media.lineEnding + sdp.substring(media.insertAt)
        return Offer(signaledSdp, media.mid, payloads, true)
    }

    fun answerCodec(sdp: String, offer: Offer): VideoCodec {
        val media = videoMedia(sdp, offer.modern)
        val selected = media.payloads.singleOrNull()
        require(media.hostCanSend && media.mid == offer.mid && media.payloadCount == 1 &&
            selected != null && selected in offer.payloads
        ) {
            "SDP answer must select one offered video payload"
        }
        return selected.codec
    }

    fun requireStreamCodec(expected: VideoCodec?, actual: VideoCodec) {
        if (expected != actual) throw ProtocolException("StreamHeader codec $actual does not match SDP ($expected)")
    }

    private data class VideoMedia(
        val insertAt: Int,
        val lineEnding: String,
        val mid: String?,
        val hostCanSend: Boolean,
        val payloadCount: Int,
        val payloads: List<Payload>,
    )

    private fun videoMedia(sdp: String, modern: Boolean): VideoMedia {
        val sections = mediaLine.findAll(sdp).toList()
        val header = sections.filter { it.value.startsWith("m=video ") }.singleOrNull()
            ?: throw ProtocolException("SDP must have one video m-line")
        val parts = header.value.trimEnd().split(whitespace)
        val port = parts.getOrNull(1)?.substringBefore('/')?.toIntOrNull() ?: 0
        require(parts.size >= 4 && port in 1..65535) {
            "SDP video m-line is rejected or malformed"
        }
        val payloadTypes = parts.drop(3).map {
            it.toIntOrNull() ?: throw ProtocolException("Invalid SDP video payload type")
        }
        require(payloadTypes.all { it in 0..127 } && payloadTypes.distinct().size == payloadTypes.size) {
            "Invalid SDP video payload types"
        }
        val start = header.range.last + 1
        val end = sections.firstOrNull { it.range.first >= start }?.range?.first ?: sdp.length
        val attributes = sdp.substring(start, end).lineSequence().toList()
        val mids = attributes.filter { it.startsWith("a=mid:") }
        require(mids.size <= 1) { "SDP video has multiple mids" }
        val payloads = payloadTypes.mapNotNull { type ->
            val mapping = attributeValue(attributes, "a=rtpmap:$type") ?: return@mapNotNull null
            val encoding = mapping.split('/')
            if (encoding.size != 2 || encoding[1] != "90000") return@mapNotNull null
            val codec = rtpCodec(encoding[0]) ?: return@mapNotNull null
            if (!modern) return@mapNotNull Payload(type, codec)
            val fmtp = attributeValue(attributes, "a=fmtp:$type")
            val parameters = linkedMapOf<String, String>()
            for (field in fmtp.orEmpty().split(';').filter { it.isNotBlank() }) {
                val pair = field.split('=', limit = 2)
                if (pair.size != 2) return@mapNotNull null
                if (parameters.put(pair[0].trim().lowercase(), pair[1].trim()) != null) return@mapNotNull null
            }
            if (!supportsParameters(codec, parameters)) return@mapNotNull null
            Payload(type, codec)
        }
        val lineEnding = if (header.value.endsWith("\r\n")) "\r\n" else "\n"
        val direction = setOf("a=sendonly", "a=sendrecv", "a=recvonly", "a=inactive")
        val videoDirections = attributes.filter { it in direction }
        require(videoDirections.size <= 1) { "SDP video has multiple directions" }
        val effectiveDirection = videoDirections.singleOrNull() ?:
            sdp.substring(0, sections.first().range.first).lineSequence().firstOrNull { it in direction }
        return VideoMedia(
            end, lineEnding, mids.singleOrNull()?.removePrefix("a=mid:"),
            effectiveDirection != "a=recvonly" && effectiveDirection != "a=inactive",
            payloadTypes.size, payloads,
        )
    }

    private fun attributeValue(attributes: List<String>, prefix: String): String? {
        val matching = attributes.filter {
            it.startsWith(prefix) && (it.getOrNull(prefix.length) == ' ' || it.getOrNull(prefix.length) == '\t')
        }
        require(matching.size <= 1) { "Duplicate SDP video attribute: $prefix" }
        return matching.singleOrNull()?.substring(prefix.length)?.trim()
    }
}
