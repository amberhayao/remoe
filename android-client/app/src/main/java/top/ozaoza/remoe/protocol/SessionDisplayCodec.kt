package top.ozaoza.remoe.protocol

import java.nio.ByteBuffer
import java.nio.ByteOrder

data class DisplayMode(val width: Int, val height: Int)
data class DisplayTarget(val id: Int, val mode: DisplayMode, val virtual: Boolean)
data class DisplayCatalog(
    val token: Int,
    val active: Int,
    val generation: Int,
    val result: Int,
    val locked: Boolean,
    val canOpenVirtual: Boolean,
    val encoded: DisplayMode,
    val targets: List<DisplayTarget>,
    val modes: List<DisplayMode>,
) {
    internal val currentTarget get() = targets.singleOrNull { it.id == active }
}

/** RDSP: optional display controls, independent of StreamHeader and client flags. */
internal object SessionDisplayCodec {
    const val MAGIC = 0x50534452
    const val LIST = 1
    const val SELECT = 2
    const val OPEN_VIRTUAL = 3
    const val RESIZE_VIRTUAL = 4
    const val RESUME = 5
    const val ARM = 6
    private const val CATALOG = 128
    private const val MAX_ROWS = 64

    fun request(op: Int, token: Int, a: Int = 0, b: Int = 0): ByteArray =
        ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(MAGIC).putInt(1 or (op shl 8)).putInt(token).putInt(a).putInt(b).putInt(0).array()

    fun resumed(bytes: ByteArray): Pair<Int, Int>? {
        if (bytes.size != 24) return null
        val buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        if (buffer.int != MAGIC || buffer.int != 0x8101) return null
        val token = buffer.int
        val generation = buffer.int
        return if (token > 0 && generation > 0 && buffer.int == 0 && buffer.int == 0) token to generation else null
    }

    fun catalog(bytes: ByteArray): DisplayCatalog? {
        if (bytes.size !in 40..(40 + MAX_ROWS * 24)) return null
        val buffer = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        if (buffer.int != MAGIC || buffer.get().toInt() != 1 || buffer.get().toInt() and 255 != CATALOG) return null
        val flags = buffer.short.toInt()
        if (flags and 7 != flags || (flags and 1 != 0 && flags and 6 != 0)) return null
        val token = buffer.int
        val active = buffer.int
        val generation = buffer.int
        val result = buffer.int
        if (token < 0 || active < 0 || generation < 0 || result !in 0..2) return null
        fun mode(): DisplayMode? {
            val width = buffer.int
            val height = buffer.int
            return if (width in 1..16_384 && height in 1..16_384) DisplayMode(width, height) else null
        }
        val encoded = mode() ?: return null
        val targetsCount = buffer.int
        val modesCount = buffer.int
        if (targetsCount !in 0..MAX_ROWS || modesCount !in 0..MAX_ROWS ||
            buffer.remaining() != targetsCount * 16 + modesCount * 8
        ) return null
        val ids = hashSetOf<Int>()
        val targets = List(targetsCount) {
            val id = buffer.int
            val size = mode() ?: return null
            val kind = buffer.int
            if (id <= 0 || !ids.add(id) || kind !in 0..1) return null
            DisplayTarget(id, size, virtual = kind == 1)
        }
        val modes = List(modesCount) { mode() ?: return null }
        if (active != 0 && active !in ids) return null
        if (modes.isNotEmpty() && (flags and 4 == 0 || targets.none { it.id == active && it.virtual })) return null
        return DisplayCatalog(token, active, generation, result, flags and 1 != 0, flags and 2 != 0, encoded, targets, modes)
    }
}
