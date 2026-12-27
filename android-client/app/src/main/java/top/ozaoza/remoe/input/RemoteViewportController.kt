package top.ozaoza.remoe.input

import android.view.View

class RemoteViewportController(
    private val inputView: View,
    private val contentView: View,
) {
    private val transform = ViewportTransform(maximumScale = 12f, minimumScale = 0.35f)

    // FrameLayout rounds the centered child position down when the size difference is odd.
    private val offsetX get() = contentView.left - inputView.left + (contentView.width - inputView.width) / 2f
    private val offsetY get() = contentView.top - inputView.top + (contentView.height - inputView.height) / 2f

    fun hasLayout(): Boolean = contentView.width > 1 && contentView.height > 1 &&
        inputView.width > 1 && inputView.height > 1

    private fun geometry() = ViewportTransform.Geometry(
        contentView.width, contentView.height, inputView.width, inputView.height,
    )

    internal fun snapshot() = transform.snapshot(geometry())

    internal fun restore(snapshot: ViewportTransform.Snapshot) {
        if (transform.restore(snapshot, geometry())) applyTransform()
    }

    fun panOffset() = ViewportTransform.Point(transform.translationX, transform.translationY)

    internal fun setFreePan(enabled: Boolean): Boolean {
        val margin = if (enabled) 48f * inputView.resources.displayMetrics.density else null
        if (transform.freePanMarginPx == margin) return false
        transform.freePanMarginPx = margin
        onLayoutChanged()
        return true
    }

    fun restorePan(offset: ViewportTransform.Point): Boolean =
        panBy(offset.x - transform.translationX, offset.y - transform.translationY)

    fun zoomBy(
        scaleFactor: Float,
        focusX: Float,
        focusY: Float,
        focusDeltaX: Float,
        focusDeltaY: Float,
    ) {
        transform.zoomBy(
            scaleFactor,
            ViewportTransform.Point(focusX - offsetX, focusY - offsetY),
            ViewportTransform.Point(focusDeltaX, focusDeltaY),
            contentView.width,
            contentView.height,
            inputView.width,
            inputView.height,
        )
        applyTransform()
    }

    fun panBy(deltaX: Float, deltaY: Float): Boolean {
        val consumed = transform.panBy(
            deltaX,
            deltaY,
            contentView.width,
            contentView.height,
            inputView.width,
            inputView.height,
        )
        if (consumed) applyTransform()
        return consumed
    }

    fun remoteCoordinates(point: TouchGestureEngine.Point): Pair<Int, Int>? {
        val mapped = transform.mapToContent(
            ViewportTransform.Point(point.x - offsetX, point.y - offsetY),
            contentView.width,
            contentView.height,
            inputView.width,
            inputView.height,
        ) ?: return null
        return normalize(mapped.x, contentView.width) to normalize(mapped.y, contentView.height)
    }

    fun moveRemotePointer(
        deltaX: Float,
        deltaY: Float,
        currentX: Int,
        currentY: Int,
        result: IntArray,
    ): Boolean {
        val displayedWidth = contentView.width * transform.scale
        val displayedHeight = contentView.height * transform.scale
        if (displayedWidth <= 1f || displayedHeight <= 1f) return false
        result[0] = (currentX + deltaX * 65_535f / displayedWidth)
            .toInt().coerceIn(0, 65_535)
        result[1] = (currentY + deltaY * 65_535f / displayedHeight)
            .toInt().coerceIn(0, 65_535)
        return true
    }

    fun viewCoordinates(
        remoteX: Int,
        remoteY: Int,
        onCoordinates: (Float, Float) -> Unit,
    ): Boolean {
        if (!hasLayout()) return false
        val contentX = remoteX.coerceIn(0, 65_535) * (contentView.width - 1f) / 65_535f
        val contentY = remoteY.coerceIn(0, 65_535) * (contentView.height - 1f) / 65_535f
        val point = transform.mapFromContent(
            ViewportTransform.Point(contentX, contentY),
            contentView.width,
            contentView.height,
            inputView.width,
            inputView.height,
        )
        onCoordinates(point.x + offsetX, point.y + offsetY)
        return true
    }

    fun onLayoutChanged() {
        transform.clamp(contentView.width, contentView.height, inputView.width, inputView.height)
        applyTransform()
    }

    fun reset() {
        transform.reset()
        applyTransform()
    }

    private fun applyTransform() {
        contentView.scaleX = transform.scale
        contentView.scaleY = transform.scale
        contentView.translationX = transform.translationX
        contentView.translationY = transform.translationY
    }

    private fun normalize(value: Float, size: Int): Int =
        (value.coerceIn(0f, (size - 1).toFloat()) * 65_535f / (size - 1)).toInt()
}
