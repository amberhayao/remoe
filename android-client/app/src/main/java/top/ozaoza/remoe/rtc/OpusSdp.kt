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
