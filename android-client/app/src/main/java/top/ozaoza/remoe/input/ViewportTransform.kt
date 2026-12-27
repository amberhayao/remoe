package top.ozaoza.remoe.input

import kotlin.math.max

/** Pure viewport transform used by the Android view adapter and JVM tests. */
class ViewportTransform(
    private val maximumScale: Float = 4f,
    private val minimumScale: Float = 1f,
) {
    data class Point(val x: Float, val y: Float)
    internal data class Geometry(
        val contentWidth: Int, val contentHeight: Int, val width: Int, val height: Int,
    ) {
        val known: Boolean get() = contentWidth > 1 && contentHeight > 1 && width > 1 && height > 1
    }
    internal data class Snapshot(
        val geometry: Geometry, val scale: Float, val translationX: Float, val translationY: Float,
    )

    var scale: Float = 1f
        private set
    var translationX: Float = 0f
        private set
    var translationY: Float = 0f
        private set
    internal var freePanMarginPx: Float? = null

    init {
        require(maximumScale.isFinite() && maximumScale > 1f)
        require(minimumScale > 0f && minimumScale <= 1f)
    }

    fun zoomBy(
        scaleFactor: Float,
        focus: Point,
        focusDelta: Point,
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ) {
        if (!scaleFactor.isFinite() || scaleFactor <= 0f || !validSizes(
                contentWidth, contentHeight, viewportWidth, viewportHeight,
            )
        ) return
        val oldScale = scale
        val newScale = (oldScale * scaleFactor).coerceIn(minimumScale, maximumScale)
        val ratio = newScale / oldScale
        val centerX = viewportWidth / 2f
        val centerY = viewportHeight / 2f
        val previousFocusX = focus.x - focusDelta.x
        val previousFocusY = focus.y - focusDelta.y
        translationX = focus.x - centerX -
            (previousFocusX - centerX - translationX) * ratio
        translationY = focus.y - centerY -
            (previousFocusY - centerY - translationY) * ratio
        scale = newScale
        clamp(contentWidth, contentHeight, viewportWidth, viewportHeight)
    }

    fun panBy(
        deltaX: Float,
        deltaY: Float,
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ): Boolean {
        if ((freePanMarginPx == null && scale <= 1f) ||
            !validSizes(contentWidth, contentHeight, viewportWidth, viewportHeight)
        ) {
            return false
        }
        translationX += deltaX
        translationY += deltaY
        clamp(contentWidth, contentHeight, viewportWidth, viewportHeight)
        return true
    }

    fun mapToContent(
        point: Point,
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ): Point? {
        if (!validSizes(contentWidth, contentHeight, viewportWidth, viewportHeight)) return null
        val contentX = toContent(point.x, contentWidth, viewportWidth, translationX) ?: return null
        val contentY = toContent(point.y, contentHeight, viewportHeight, translationY) ?: return null
        return Point(contentX, contentY)
    }

    internal fun mapFromContent(
        point: Point,
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ) = Point(
        toViewport(point.x, contentWidth, viewportWidth, translationX),
        toViewport(point.y, contentHeight, viewportHeight, translationY),
    )

    private fun toViewport(value: Float, contentSize: Int, viewportSize: Int, translation: Float): Float =
        viewportSize / 2f + (value - contentSize / 2f) * scale + translation

    private fun toContent(value: Float, contentSize: Int, viewportSize: Int, translation: Float): Float? {
        // Check the actual drawn endpoints before inverting; a fractional scale can round an
        // endpoint a few ulps outside the original content if the inverse is computed first.
        val first = toViewport(0f, contentSize, viewportSize, translation)
        val last = toViewport(contentSize - 1f, contentSize, viewportSize, translation)
        if (value < first || value > last || !value.isFinite()) return null
        if (value == first) return 0f
        if (value == last) return contentSize - 1f
        return (contentSize / 2f + (value - viewportSize / 2f - translation) / scale)
            .coerceIn(0f, contentSize - 1f)
    }

    fun reset() {
        scale = 1f
        translationX = 0f
        translationY = 0f
    }

    internal fun snapshot(geometry: Geometry): Snapshot? =
        if (geometry.known) Snapshot(geometry, scale, translationX, translationY) else null

    internal fun restore(snapshot: Snapshot, geometry: Geometry): Boolean {
        if (!geometry.known || snapshot.geometry != geometry) return false
        scale = snapshot.scale.coerceIn(minimumScale, maximumScale)
        translationX = snapshot.translationX
        translationY = snapshot.translationY
        clamp(geometry.contentWidth, geometry.contentHeight, geometry.width, geometry.height)
        return true
    }

    fun clamp(
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ) {
        if (!validSizes(contentWidth, contentHeight, viewportWidth, viewportHeight)) return
        val margin = freePanMarginPx
        if (margin == null && scale <= 1f) {
            translationX = 0f
            translationY = 0f
            return
        }
        val maxX = panLimit(contentWidth * scale, viewportWidth.toFloat(), margin)
        val maxY = panLimit(contentHeight * scale, viewportHeight.toFloat(), margin)
        translationX = translationX.coerceIn(-maxX, maxX)
        translationY = translationY.coerceIn(-maxY, maxY)
    }

    private fun panLimit(drawn: Float, frame: Float, margin: Float?): Float {
        if (margin == null) return max(0f, (drawn - frame) / 2f)
        // Clamp by visible overlap, not by edge alignment. A very thin picture stays visible.
        return (drawn + frame) / 2f - minOf(margin, drawn, frame)
    }

    private fun validSizes(
        contentWidth: Int,
        contentHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ) = contentWidth > 1 && contentHeight > 1 && viewportWidth > 1 && viewportHeight > 1
}
