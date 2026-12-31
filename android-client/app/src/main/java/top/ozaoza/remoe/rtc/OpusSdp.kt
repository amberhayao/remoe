package top.ozaoza.remoe.rtc

/** RFC 7587 receiver preference; never rewrites another m-line or changes a payload type. */
internal object OpusSdp {
    const val DEFAULT_BITRATE_KBPS = 96
    private const val MIN_BITRATE_KBPS = 6
    private const val MAX_BITRATE_KBPS = 510

    fun isValidBitrateKbps(kbps: Int): Boolean = kbps in MIN_BITRATE_KBPS..MAX_BITRATE_KBPS

    fun bitrateBps(kbps: Int): Int {
        require(isValidBitrateKbps(kbps)) { "Opus bitrate must be 6..510 kbps" }
        return kbps * 1_000
    }

    private val mediaStart = Regex("(?m)^m=")
    private val opusMapping = Regex("(?im)^a=rtpmap:([0-9]{1,3})[ \t]+opus/48000/2[ \t]*$")
    private val lineEnding = Regex("\r\n|\n|\r")
    private val whitespace = Regex("[ \t]+")
    private val directions = setOf("a=sendonly", "a=recvonly", "a=sendrecv", "a=inactive")
    private const val BITRATE_PARAMETER = "maxaveragebitrate"

    // null means no usable audio offer. The caller can still send the original native SDP.
    fun withReceiveBitrate(sdp: String, kbps: Int = DEFAULT_BITRATE_KBPS): String? {
        val cap = bitrateBps(kbps)
        val audio = section(sdp, "a=recvonly") ?: return null
        val fmtp = audio.fmtp.singleOrNull()
        if (audio.fmtp.size > 1) return null
        val params = parameters(fmtp).filterNot { isBitrate(it) } +
            "$BITRATE_PARAMETER=$cap"
        val line = "a=fmtp:${audio.payload} ${params.joinToString(";")}"
        fun absolute(range: IntRange) = (audio.start + range.first)..(audio.start + range.last)
        return if (fmtp != null) {
            sdp.replaceRange(absolute(fmtp.range), line)
        } else {
            val end = audio.start + audio.mapping.range.last + 1
            val separator = lineEnding.find(audio.text, audio.mapping.range.last + 1)?.value
                ?: lineEnding.find(audio.text)?.value ?: return null
            sdp.replaceRange(end, end, separator + line)
        }
    }

    // Audio is optional. Reject audio playout, not the SDP or the video session.
    fun answerBitrateForPlayback(sdp: String, requestedKbps: Int = DEFAULT_BITRATE_KBPS): Int? {
        val limit = bitrateBps(requestedKbps)
        val audio = section(sdp, "a=sendonly") ?: return null
        val fmtp = audio.fmtp.singleOrNull() ?: return null
        val cap = parameters(fmtp).filter(::isBitrate).singleOrNull()
            ?.substringAfter('=', "")?.trim() ?: return null
        if (cap.isEmpty() || cap.any { it !in '0'..'9' }) return null
        return cap.toIntOrNull()?.takeIf { it in MIN_BITRATE_KBPS * 1_000..limit }
    }

    private data class AudioSection(
        val start: Int,
        val text: String,
        val payload: String,
        val mapping: MatchResult,
        val fmtp: List<MatchResult>,
    )

    private fun section(sdp: String, direction: String): AudioSection? {
        val starts = mediaStart.findAll(sdp).map { it.range.first }.toList()
        val audio = starts.mapIndexedNotNull { index, start ->
            val end = starts.getOrNull(index + 1) ?: sdp.length
            val media = sdp.substring(start, end)
            val lines = media.lineSequence().iterator()
            val header = lines.next().trimEnd().split(whitespace)
            if (header.size < 4 || header[0] != "m=audio") return@mapIndexedNotNull null
            val port = header[1].substringBefore('/').toIntOrNull()
            if (port == null || port !in 1..65535) return@mapIndexedNotNull null
            val mediaDirections = lines.asSequence().map { it.trimEnd() }.filter { it in directions }.toList()
            if (mediaDirections.singleOrNull() != direction) return@mapIndexedNotNull null
            val offeredPayloads = header.drop(3)
            val mapping = opusMapping.findAll(media).filter { it.groupValues[1] in offeredPayloads }.singleOrNull()
                ?: return@mapIndexedNotNull null
            val payload = mapping.groupValues[1]
            val fmtp = Regex("(?im)^a=fmtp:$payload(?:[ \t]+([^\r\n]*))?$").findAll(media).toList()
            AudioSection(start, media, payload, mapping, fmtp)
        }
        return audio.singleOrNull()
    }

    private fun parameters(fmtp: MatchResult?): List<String> = fmtp?.groupValues?.get(1).orEmpty()
        .split(';').map { it.trim() }.filter { it.isNotEmpty() }

    private fun isBitrate(parameter: String): Boolean =
        parameter.substringBefore('=').trim().equals(BITRATE_PARAMETER, ignoreCase = true)
}
