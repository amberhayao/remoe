package top.ozaoza.remoe.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder

internal data class StreamStatus(
    val mediaBitrateBps: UInt,
    val pacingBitrateBps: ULong,
    val encodeTimeUs: UInt?,
)

internal object StreamStatusCodec {
    private const val LEGACY_SIZE = 20
    private const val EXTENDED_SIZE = 24
    private const val EXTENDED_VERSION = 12
    private const val SDP_ATTRIBUTE = "a=x-remoe-stream-status:$EXTENDED_VERSION"
    private val mediaLine = Regex("(?m)^m=")

    fun advertiseInSdp(sdp: String): String {
        val mediaStart = mediaLine.find(sdp)?.range?.first ?: return sdp
        if (isAdvertised(sdp)) return sdp
        val eol = if (sdp.contains("\r\n")) "\r\n" else "\n"
        return sdp.substring(0, mediaStart) + SDP_ATTRIBUTE + eol + sdp.substring(mediaStart)
    }

    fun isAdvertised(sdp: String): Boolean = sdp.lineSequence()
        .takeWhile { !it.startsWith("m=") }
        .any { it == SDP_ATTRIBUTE }

    fun decodeOrNull(data: ByteArray, v12Agreed: Boolean): StreamStatus? {
        val extended = data.size == EXTENDED_SIZE
        if (!extended && data.size != LEGACY_SIZE) return null
        val buffer = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        if (buffer.int != Protocol.STREAM_STATUS_MAGIC) return null
        val version = buffer.short.toInt()
        val headerSize = buffer.short.toInt()
        if (headerSize != data.size || (version != Protocol.VERSION &&
                !(extended && v12Agreed && version == EXTENDED_VERSION))
        ) return null
        // A historical custom host used this same tail with a v11 header.
        return StreamStatus(
            mediaBitrateBps = buffer.int.toUInt(),
            pacingBitrateBps = buffer.long.toULong(),
            encodeTimeUs = if (extended) buffer.int.toUInt().takeIf { it != 0u } else null,
        )
    }
}
