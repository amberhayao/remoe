package top.ozaoza.remoe.rtc

/** Receiver bandwidth preference (RFC 7587); never changes video or payload IDs. */
object OpusSdp {
    private val opusMapping = Regex("""^a=rtpmap:(\d+) opus/48000/2$""", RegexOption.IGNORE_CASE)
    private fun sections(sdp: String): List<MutableList<String>> {
        val result = mutableListOf<MutableList<String>>()
        for (line in sdp.trimEnd().lines()) {
            if (line.startsWith("m=") || result.isEmpty()) result.add(mutableListOf())
            result.last().add(line)
        }
        return result
    }
    fun withBitrate(sdp: String, kbps: Int): String {
        require(kbps in 6..510) { "Opus bitrate must be 6..510 kbps" }
        var found = false
        val result = sections(sdp)
        for (lines in result) {
            if (!lines.first().startsWith("m=audio ") || lines.first().startsWith("m=audio 0 ")) continue
            for (mapping in lines.toList()) {
                val match = opusMapping.matchEntire(mapping) ?: continue
                found = true
                val prefix = "a=fmtp:" + match.groupValues[1] + " "
                val index = lines.indexOfFirst { it.startsWith(prefix) }
                val params = if (index < 0) mutableListOf() else lines[index].removePrefix(prefix)
                    .split(';').map { it.trim() }.filter {
                        it.isNotEmpty() && !it.substringBefore('=').trim().equals("maxaveragebitrate", true)
                    }.toMutableList()
                params.add("maxaveragebitrate=" + kbps * 1000)
                val value = prefix + params.joinToString(";")
                if (index < 0) lines.add(value) else lines[index] = value
            }
        }
        require(found) { "No Opus audio track offered" }
        return result.flatten().joinToString("\r\n", postfix = "\r\n")
    }
    fun offerMid(sdp: String): String? = sections(sdp).singleOrNull { lines ->
        activeAudio(lines) && "a=recvonly" in lines && lines.any { opusMapping.matches(it) }
    }?.singleOrNull { it.startsWith("a=mid:") }?.removePrefix("a=mid:")?.takeIf { it.isNotBlank() }

    fun playbackBitrate(sdp: String, mid: String?, kbps: Int): Int? {
        if (mid == null) return null
        val audio = sections(sdp).singleOrNull { lines ->
            activeAudio(lines) && "a=mid:$mid" in lines && "a=sendonly" in lines &&
                lines.none { it == "a=inactive" || it == "a=recvonly" || it == "a=sendrecv" }
        } ?: return null
        val payloads = audio.first().split(Regex("\\s+")).drop(3)
        val mapping = audio.mapNotNull(opusMapping::matchEntire)
            .singleOrNull { it.groupValues[1] in payloads } ?: return null
        val prefix = "a=fmtp:${mapping.groupValues[1]} "
        val parameters = audio.singleOrNull { it.startsWith(prefix) }?.removePrefix(prefix) ?: return null
        val cap = parameters.split(';').map { it.trim() }.singleOrNull {
            it.substringBefore('=').trim().equals("maxaveragebitrate", true)
        } ?: return null
        val text = cap.substringAfter('=', "").trim()
        if (text.isEmpty() || text.any { it !in '0'..'9' }) return null
        return text.toIntOrNull()?.takeIf { it in 6000..510000 && it <= kbps * 1000 }
    }

    private fun activeAudio(lines: List<String>): Boolean {
        val fields = lines.first().split(Regex("\\s+"))
        return fields.size >= 4 && fields[0] == "m=audio" &&
            (fields[1].substringBefore('/').toIntOrNull() ?: 0) > 0
    }

    fun bitrateFromAnswer(sdp: String): Int? {
        for (lines in sections(sdp)) {
            if (!lines.first().startsWith("m=audio ") || lines.first().startsWith("m=audio 0 ")) continue
            for (mapping in lines) {
                val match = opusMapping.matchEntire(mapping) ?: continue
                val prefix = "a=fmtp:" + match.groupValues[1] + " "
                val params = lines.firstOrNull { it.startsWith(prefix) }?.removePrefix(prefix) ?: return null
                val value = params.split(';').firstOrNull {
                    it.substringBefore('=').trim() == "maxaveragebitrate"
                }?.substringAfter('=', "")?.trim()?.toIntOrNull() ?: return null
                return value.takeIf { it in 6000..510000 }
            }
        }
        return null
    }
}
