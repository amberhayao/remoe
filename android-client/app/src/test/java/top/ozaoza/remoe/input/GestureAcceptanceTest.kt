package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Regression tests for the round-9 reports:
 *
 *  1. "two-finger zoom and drag are locked, I can only view the whole screen" — a gesture that starts
 *     on the letterbox must still be accepted, because in portrait viewing most of the screen *is*
 *     letterbox and pinch/pan live there.
 *  2. The zoom must survive the layout passes that a re-apply of the geometry provokes.
 *
 * These exercise [ViewportTransform] directly: it is the single source of the geometry, and the
 * controller is a thin adapter over it, so the rules that broke are all testable here without an
 * Android runtime.
 */
class GestureAcceptanceTest {

    /**
     * Mirrors `RemoteViewportController.fitsWithinGestureMargin` for the case that regressed: a point
     * outside the picture but inside the surface must be accepted, and anything genuinely off-screen
     * must not.
     */
    private fun acceptsGesture(
        naturalWidth: Int,
        naturalHeight: Int,
        surfaceWidth: Int,
        surfaceHeight: Int,
        edgePaddingPx: Float,
        pointX: Float,
        pointY: Float,
    ): Boolean {
        val transform = ViewportTransform()
        transform.configure(naturalWidth, naturalHeight, surfaceWidth, surfaceHeight)
        val mapped = transform.mapToContent(
            ViewportTransform.Point(pointX, pointY),
            transform.surfaceWidth(),
            transform.surfaceHeight(),
        )
        if (mapped == null) {
            if (transform.surfaceWidth() <= 1 || transform.surfaceHeight() <= 1) return true
            return pointX >= -edgePaddingPx && pointY >= -edgePaddingPx &&
                pointX <= transform.surfaceWidth() + edgePaddingPx &&
                pointY <= transform.surfaceHeight() + edgePaddingPx
        }
        val slack = edgePaddingPx
        return mapped.x >= -slack && mapped.x <= naturalWidth - 1f + slack &&
            mapped.y >= -slack && mapped.y <= naturalHeight - 1f + slack
    }

    @Test
    fun aGestureStartingOnTheLetterboxIsStillAccepted() {
        // 1920x1080 desktop on an upright 1080x2400 phone letterboxes a lot of black. Starting a
        // pinch there is the normal way to zoom, so the DOWN must not be dropped.
        val padding = 24f

        assertTrue(
            "a DOWN in the top letterbox must start the gesture",
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = 540f, pointY = 100f),
        )
        assertTrue(
            "a DOWN in the bottom letterbox must start the gesture",
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = 540f, pointY = 2300f),
        )
        assertTrue(
            "a DOWN on the picture is obviously accepted",
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = 540f, pointY = 1200f),
        )
    }

    @Test
    fun aGestureStartingOffTheScreenEntirelyIsRejected() {
        val padding = 24f

        assertFalse(
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = -500f, pointY = 1200f),
        )
        assertFalse(
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = 540f, pointY = -500f),
        )
        assertFalse(
            acceptsGesture(1920, 1080, 1080, 2400, padding, pointX = 5000f, pointY = 1200f),
        )
    }

    @Test
    fun pinchRaisesTheZoomOnAPortraitBox() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)

        val focus = ViewportTransform.Point(540f, 1200f)
        repeat(6) {
            transform.zoomBy(1.3f, focus, ViewportTransform.Point(0f, 0f), 1080, 2400)
        }

        assertTrue("pinch out must raise scale above 1x, got ${transform.scale}", transform.scale > 1f)
        // The picture is now wider than the screen, which is what "zoom in to a region" means.
        assertTrue(
            "zoom must overflow the screen width",
            transform.displayedWidth() > 1080f,
        )
    }

    @Test
    fun panMovesThePictureOnAPortraitBox() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)
        val focus = ViewportTransform.Point(540f, 1200f)
        repeat(6) {
            transform.zoomBy(1.3f, focus, ViewportTransform.Point(0f, 0f), 1080, 2400)
        }

        assertTrue("a two-finger drag must move the picture", transform.panBy(80f, -60f))
        assertEquals(80f, transform.translationX, 0.01f)
        assertEquals(-60f, transform.translationY, 0.01f)
    }

    @Test
    fun zoomSurvivesARepeatedGeometryReApply() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)
        val focus = ViewportTransform.Point(540f, 1200f)
        repeat(6) {
            transform.zoomBy(1.3f, focus, ViewportTransform.Point(0f, 0f), 1080, 2400)
        }
        val zoomed = transform.scale
        assertTrue(zoomed > 1f)

        // Re-configuring with the same shape/size is what a benign layout pass does; it must keep the
        // zoom, otherwise the picture snaps back to "fit" the moment a layout runs (the "zoom is
        // locked" report).
        repeat(5) { transform.configure(1920, 1080, 1080, 2400) }

        assertEquals("a layout refresh must keep the user's zoom", zoomed, transform.scale, 0.001f)
    }

    @Test
    fun sameShapeResizeKeepsZoomAndAFlipIsReFitByTheCaller() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 2400, 1080)
        transform.setScaleAnchored(2.4f)

        // Same shape, new size: the zoom the user chose is preserved.
        transform.configure(1920, 1080, 2200, 1000)
        assertEquals(2.4f, transform.scale, 0.001f)

        // Shape flip: the caller re-fits (reset -> scale 1), which is the only case where the old
        // zoom has no meaningful carry-over.
        transform.configure(1920, 1080, 1080, 2400)
        transform.reset()
        assertEquals(1f, transform.scale, 0.001f)
    }
}
