package top.ozaoza.remoe.input

import kotlin.math.roundToInt

internal data class ToolbarPosition(val x: Float, val y: Float) {
    fun isValid(): Boolean = x in 0f..1f && y in 0f..1f
}

internal fun toolbarActionOrder(stored: String?, actionCount: Int): List<Int> {
    val indices = 0 until actionCount
    val order = stored.orEmpty().split(',').mapNotNull { it.toIntOrNull() }
        .filter { it in indices }
    return (order + indices).distinct()
}

internal class ToolbarArea(
    private val width: Int,
    private val height: Int,
    private val handleWidth: Int,
    private val handleHeight: Int,
    private val rtl: Boolean,
    private val horizontalGap: Int? = null,
) {
    // Keep the menu to the left of at least one icon, including after a drag or rotation.
    private val travelX = if (horizontalGap == null) width - handleWidth
        else (width - 2 * handleWidth - horizontalGap).coerceAtLeast(0)
    private val travelY = height - handleHeight

    fun positionAt(x: Float, y: Float, previous: ToolbarPosition?): ToolbarPosition = ToolbarPosition(
        x = if (travelX > 0) (x / travelX).coerceIn(0f, 1f) else previous?.x ?: defaultX,
        y = if (travelY > 0) (y / travelY).coerceIn(0f, 1f) else previous?.y ?: 0f,
    )

    fun place(position: ToolbarPosition?, panelWidth: Int, desiredPanelHeight: Int, gap: Int): Placement {
        val handleX = ((position?.x ?: defaultX) * travelX).roundToInt()
        val handleY = ((position?.y ?: 0f) * travelY).roundToInt()
        val below = travelY - handleY
        val above = handleY
        val openBelow = below >= desiredPanelHeight + gap || below >= above
        val space = if (openBelow) below else above
        val actualGap = minOf(gap, space / 4)
        val panelHeight = minOf(desiredPanelHeight, space - actualGap)
        if (panelHeight == 0 || panelWidth == 0) {
            return Placement(handleX, handleY, handleWidth, handleHeight, handleX, handleY, 0, 0, 0)
        }

        val panelX = (if (rtl) handleX else handleX + handleWidth - panelWidth).coerceIn(0, width - panelWidth)
        val panelY = if (openBelow) handleY + handleHeight + actualGap else handleY - actualGap - panelHeight
        val left = minOf(handleX, panelX)
        val top = minOf(handleY, panelY)
        val right = maxOf(handleX + handleWidth, panelX + panelWidth)
        val bottom = maxOf(handleY + handleHeight, panelY + panelHeight)
        return Placement(left, top, right - left, bottom - top, handleX, handleY, panelX, panelY, panelHeight, panelWidth)
    }

    fun placeHorizontal(position: ToolbarPosition?, desiredWidth: Int, gap: Int): Placement {
        val handleX = ((position?.x ?: 0f) * travelX).roundToInt()
        val handleY = ((position?.y ?: 0f) * travelY).roundToInt()
        val room = width - handleX - handleWidth
        val actualGap = minOf(gap, room / 4)
        val panelWidth = minOf(desiredWidth, room - actualGap)
        if (panelWidth == 0) {
            return Placement(handleX, handleY, handleWidth, handleHeight, handleX, handleY, 0, 0, 0)
        }
        val panelX = handleX + handleWidth + actualGap
        return Placement(handleX, handleY, panelX + panelWidth - handleX, handleHeight,
            handleX, handleY, panelX, handleY, handleHeight, panelWidth)
    }

    private val defaultX: Float get() = if (horizontalGap != null || rtl) 0f else 1f

    data class Placement(
        val left: Int, val top: Int, val width: Int, val height: Int,
        val handleX: Int, val handleY: Int, val panelX: Int, val panelY: Int, val panelHeight: Int,
        val panelWidth: Int = 0,
    )
}
