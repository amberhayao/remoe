package top.ozaoza.remoe.protocol

/** Session attributes, not ClientConfig flags. Each extension is negotiated independently. */
internal enum class SessionExtension(private val key: String) {
    TEXT_EDITS("x-remoe-text-edits"),
    CLIPBOARD_HISTORY("x-remoe-clipboard-history"),
    DISPLAYS("x-remoe-displays"),
    FILE_CLIPBOARD("x-remoe-file-clipboard"),
    WEAK_NETWORK("x-remoe-weak-network"),
    ADAPTIVE_RESOLUTION("x-remoe-adaptive-resolution");

    private val prefix = "a=$key:"
    private val attribute = "${prefix}1"

    companion object {
        private val mediaLine = Regex("(?m)^m=")

        fun advertised(sdp: String): Set<SessionExtension> {
            val session = sdp.lineSequence().takeWhile { !it.startsWith("m=") }.toList()
            return entries.filterTo(mutableSetOf()) { extension ->
                session.singleOrNull { it.startsWith(extension.prefix) } == extension.attribute
            }
        }

        fun offer(sdp: String, enabled: Set<SessionExtension>): String {
            val index = mediaLine.find(sdp)?.range?.first ?: return sdp
            val eol = if (sdp.contains("\r\n")) "\r\n" else "\n"
            val session = sdp.substring(0, index)
            return buildString {
                append(session)
                for (extension in enabled) {
                    if (session.lineSequence().none { it.startsWith(extension.prefix) }) {
                        append(extension.attribute).append(eol)
                    }
                }
                append(sdp, index, sdp.length)
            }
        }
    }
}
