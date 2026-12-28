package top.ozaoza.remoe.protocol

data class CursorState(
    val x: Int,
    val y: Int,
    val visible: Boolean,
    val embeddedInVideo: Boolean,
    val insideOutput: Boolean,
    val sequence: UInt,
)

internal object CursorStateCodec {
    private const val SIZE = 24
    private const val VISIBLE = 1
    private const val EMBEDDED_IN_VIDEO = 1 shl 1
    private const val INSIDE_OUTPUT = 1 shl 2

    fun decodeOrNull(bytes: ByteArray): CursorState? {
        if (bytes.size != SIZE) return null
        val buffer = bytes.littleEndianView()
        if (buffer.int != Protocol.CURSOR_STATE_MAGIC ||
            buffer.getUnsignedShortValue() != Protocol.VERSION || buffer.getUnsignedShortValue() != SIZE
        ) return null
        val flags = buffer.int
        val x = buffer.int
        val y = buffer.int
        if (flags and (VISIBLE or EMBEDDED_IN_VIDEO or INSIDE_OUTPUT).inv() != 0 ||
            x !in 0..65_535 || y !in 0..65_535
        ) return null
        return CursorState(x, y, flags and VISIBLE != 0, flags and EMBEDDED_IN_VIDEO != 0,
            flags and INSIDE_OUTPUT != 0, buffer.getUnsignedIntValue())
    }
}
