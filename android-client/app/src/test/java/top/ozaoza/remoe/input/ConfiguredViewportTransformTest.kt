package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ConfiguredViewportTransformTest {
    private val transform = ViewportTransform(maximumScale = 12f, minimumScale = 0.35f)

    @Test fun restoresExactZoomAndPanOnlyAgainstTheSameLaidOutGeometry() {
        val geometry = ViewportTransform.Geometry(240, 180, 301, 241)
        transform.zoomBy(2f, point(150.5f, 120.5f), point(0f, 0f), 240, 180, 301, 241)
        transform.panBy(40f, -25f, 240, 180, 301, 241)
        val saved = transform.snapshot(geometry)!!
        val reconnect = ViewportTransform(maximumScale = 12f, minimumScale = 0.35f)
        assertNull(reconnect.snapshot(geometry.copy(contentWidth = 0)))
        assertFalse(reconnect.restore(saved, geometry.copy(contentWidth = 241)))
        assertFalse(reconnect.restore(saved, geometry.copy(width = 241, height = 301)))
        assertEquals(1f, reconnect.scale, 0f)
        assertEquals(0f, reconnect.translationX, 0f)
        assertTrue(reconnect.restore(saved, geometry))
        assertEquals(2f, reconnect.scale, 0f)
        assertEquals(40f, reconnect.translationX, 0f)
        assertEquals(-25f, reconnect.translationY, 0f)
    }

    @Test
    fun zoomOutKeepsBothDrawnPixelEndpointsButRejectsTheLetterbox() {
        transform.zoomBy(0.01f, point(80f, 70f), point(15f, 10f), 240, 180, 301, 241)

        assertEquals(0.35f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertFalse(transform.panBy(5f, 7f, 240, 180, 301, 241))
        val topLeft = transform.mapFromContent(point(0f, 0f), 240, 180, 301, 241)
        val bottomRight = transform.mapFromContent(point(239f, 179f), 240, 180, 301, 241)
        assertEquals(point(0f, 0f), transform.mapToContent(topLeft, 240, 180, 301, 241))
        assertEquals(point(239f, 179f), transform.mapToContent(bottomRight, 240, 180, 301, 241))
        assertNull(transform.mapToContent(point(topLeft.x - 0.1f, topLeft.y), 240, 180, 301, 241))
        assertNull(transform.mapToContent(point(bottomRight.x + 0.1f, bottomRight.y), 240, 180, 301, 241))
    }

    @Test
    fun zoomInClampsPanAndResetReturnsToCenteredFit() {
        val center = point(150.5f, 120.5f)
        transform.zoomBy(100f, center, point(0f, 0f), 240, 180, 301, 241)
        transform.panBy(1e5f, -1e5f, 240, 180, 301, 241)

        assertEquals(12f, transform.scale, 0f)
        assertEquals((240f * 12f - 301f) / 2f, transform.translationX, 0f)
        assertEquals(-(180f * 12f - 241f) / 2f, transform.translationY, 0f)
        transform.reset()

        assertEquals(1f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertEquals(point(120f, 90f), transform.mapToContent(center, 240, 180, 301, 241))
    }

    @Test
    fun freePanKeepsAMarginAtFitAndBelowFitThenReturnsToCenteredBounds() {
        transform.freePanMarginPx = 48f
        assertTrue(transform.panBy(1e5f, -1e5f, 240, 180, 301, 241))
        assertEquals(222.5f, transform.translationX, 0.001f)
        assertEquals(-162.5f, transform.translationY, 0.001f)

        transform.zoomBy(0.01f, point(150.5f, 120.5f), point(0f, 0f), 240, 180, 301, 241)
        assertEquals(0.35f, transform.scale, 0f)
        assertTrue(transform.panBy(-1e5f, 1e5f, 240, 180, 301, 241))
        assertEquals(-144.5f, transform.translationX, 0.001f)
        assertEquals(104f, transform.translationY, 0.001f)

        transform.freePanMarginPx = null
        transform.clamp(240, 180, 301, 241)
        assertEquals(0.35f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertFalse(transform.panBy(5f, 7f, 240, 180, 301, 241))
    }

    @Test
    fun disablingFreePanAtHighZoomRestoresEdgeAlignmentWithoutResettingZoom() {
        transform.freePanMarginPx = 48f
        transform.zoomBy(2f, point(150.5f, 120.5f), point(0f, 0f), 240, 180, 301, 241)
        assertTrue(transform.panBy(1e5f, -1e5f, 240, 180, 301, 241))
        assertEquals(342.5f, transform.translationX, 0.001f)
        assertEquals(-252.5f, transform.translationY, 0.001f)

        transform.freePanMarginPx = null
        transform.clamp(240, 180, 301, 241)
        assertEquals(2f, transform.scale, 0f)
        assertEquals(89.5f, transform.translationX, 0.001f)
        assertEquals(-59.5f, transform.translationY, 0.001f)
    }

    private fun point(x: Float, y: Float) = ViewportTransform.Point(x, y)
}
