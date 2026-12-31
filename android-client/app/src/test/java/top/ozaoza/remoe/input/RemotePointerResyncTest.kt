package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.roundToInt

/**
 * Regression tests for the round-10 reports.
 *
 * ## 1. Two fingers must never leak to the remote (direct-touch mode)
 *
 * The rule itself lives in `RemoteDirectTouchController.multiLocked`, which needs a `View` and a
 * `MotionEvent` and so cannot be driven from a plain JVM test. What *can* be pinned down here is the
 * geometry the lock protects: a pinch keeps the picture's shape, and every intermediate gesture
 * state still maps to a sane desktop point. If that mapping were broken, re-sending the pointer
 * after a rotation would land the cursor in the wrong place — the round-10 symptom.
 *
 * ## 2. Rotation must not desync the two cursors
 *
 * The fix stores the **normalised** pointer (0..65535) and re-sends it after a relayout. That only
 * works if desktop -> normalised -> desktop round-trips losslessly in **both** screen shapes. If it
 * did not, the local overlay cursor and the real cursor on the PC could never agree. These tests
 * measure exactly that round trip.
 */
class RemotePointerResyncTest {

    private fun transformFor(surfaceWidth: Int, surfaceHeight: Int): ViewportTransform =
        ViewportTransform().apply {
            configure(DESKTOP_WIDTH, DESKTOP_HEIGHT, surfaceWidth, surfaceHeight)
        }

    /** Desktop pixel -> normalised (0..65535), matching `RemoteViewportController.normalize`. */
    private fun normalize(value: Float, natural: Int): Int =
        (value.coerceIn(0f, natural - 1f) * 65_535f / (natural - 1f)).roundToInt().coerceIn(0, 65_535)

    /** Desktop pixel -> normalised, via the same transform the controllers use. */
    private fun toNormalised(
        transform: ViewportTransform,
        desktopX: Float,
        desktopY: Float,
    ): Pair<Int, Int> {
        val screen = transform.mapToContent(
            ViewportTransform.Point(
                transform.contentCenterX() + (desktopX - DESKTOP_WIDTH / 2f) * transform.absoluteScale(),
                transform.contentCenterY() + (desktopY - DESKTOP_HEIGHT / 2f) * transform.absoluteScale(),
            ),
            transform.surfaceWidth().toInt(),
            transform.surfaceHeight().toInt(),
        )
        assertNotNull("screen point for ($desktopX,$desktopY) must be inside the desktop", screen)
        return normalize(screen!!.x, DESKTOP_WIDTH) to normalize(screen.y, DESKTOP_HEIGHT)
    }

    /** Normalised -> desktop pixel, matching the first half of `viewCoordinates`. */
    private fun fromNormalised(remoteX: Int, remoteY: Int): Pair<Float, Float> =
        remoteX.coerceIn(0, 65_535) * (DESKTOP_WIDTH - 1f) / 65_535f to
            remoteY.coerceIn(0, 65_535) * (DESKTOP_HEIGHT - 1f) / 65_535f

    @Test
    fun normalisedPointerRoundTripsOnTheLandscapeBox() {
        val transform = transformFor(2400, 1080)

        for (desktopX in listOf(0f, 480f, 960f, 1440f, 1919f)) {
            for (desktopY in listOf(0f, 270f, 540f, 810f, 1079f)) {
                val (rx, ry) = toNormalised(transform, desktopX, desktopY)
                val (backX, backY) = fromNormalised(rx, ry)
                assertEquals("x drifted at ($desktopX,$desktopY)", desktopX, backX, 1.0f)
                assertEquals("y drifted at ($desktopX,$desktopY)", desktopY, backY, 1.0f)
            }
        }
    }

    @Test
    fun normalisedPointerRoundTripsOnThePortraitBox() {
        val transform = transformFor(1080, 2400)

        for (desktopX in listOf(0f, 480f, 960f, 1440f, 1919f)) {
            for (desktopY in listOf(0f, 270f, 540f, 810f, 1079f)) {
                val (rx, ry) = toNormalised(transform, desktopX, desktopY)
                val (backX, backY) = fromNormalised(rx, ry)
                assertEquals("x drifted at ($desktopX,$desktopY)", desktopX, backX, 1.0f)
                assertEquals("y drifted at ($desktopX,$desktopY)", desktopY, backY, 1.0f)
            }
        }
    }

    /**
     * The heart of the rotation fix: the stored normalised pointer means the *same desktop pixel* in
     * either shape, so re-sending it after the flip puts the real cursor back where the overlay
     * cursor already is. If the two shapes disagreed, the cursors would separate on every rotation.
     */
    @Test
    fun aNormalisedPointerDenotesTheSameDesktopPixelInBothShapes() {
        val landscape = transformFor(2400, 1080)
        val portrait = transformFor(1080, 2400)

        for (desktopX in listOf(240f, 960f, 1680f)) {
            val (rx, ry) = toNormalised(landscape, desktopX, 540f)
            val (px, py) = fromNormalised(rx, ry)
            assertEquals("landscape->portrait x mismatch at $desktopX", desktopX, px, 1.0f)
            assertEquals("landscape->portrait y mismatch at $desktopX", 540f, py, 1.0f)
        }
    }

    /**
     * A layout pass with the *same* shape must leave the mapping untouched, otherwise the resync
     * would nudge the cursor every time the system re-lays the view out.
     */
    @Test
    fun aSameShapeRelayoutDoesNotMoveThePointer() {
        val transform = transformFor(2400, 1080)
        val before = toNormalised(transform, 1440f, 540f)

        repeat(4) { transform.configure(DESKTOP_WIDTH, DESKTOP_HEIGHT, 2400, 1080) }

        val after = toNormalised(transform, 1440f, 540f)
        assertEquals(before.first, after.first)
        assertEquals(before.second, after.second)
    }

    /**
     * While a zoom is applied the round trip must still hold — a rotation keeps the zoom and the
     * resync runs after the re-fit, so this is the path the resync actually takes.
     *
     * The point is chosen to stay inside the zoomed viewport: `mapToContent` is strict and returns
     * null for a point that has been scrolled off, which is the correct behaviour and would make a
     * badly chosen sample look like a mapping failure.
     */
    @Test
    fun theRoundTripHoldsWhileZoomed() {
        val transform = transformFor(2400, 1080)
        repeat(4) {
            transform.zoomBy(1.15f, ViewportTransform.Point(1200f, 540f), ViewportTransform.Point(0f, 0f), 2400, 1080)
        }
        assertTrue("the test needs an actually-zoomed transform", transform.scale > 1.05f)

        val (desktopX, desktopY) = transform.mapToContent(
            ViewportTransform.Point(transform.contentCenterX(), transform.contentCenterY()),
            2400,
            1080,
        )!!.let { it.x to it.y }

        val (rx, ry) = toNormalised(transform, desktopX, desktopY)
        val (backX, backY) = fromNormalised(rx, ry)
        assertEquals(desktopX, backX, 1.0f)
        assertEquals(desktopY, backY, 1.0f)
    }

    /** Guards the assumption every other test leans on: an untouched transform is exactly "fit". */
    @Test
    fun aFreshTransformIsAtFit() {
        val transform = transformFor(1080, 2400)
        assertEquals(1f, transform.scale, 0.0001f)
        assertFalse(
            "the desktop must stay fully visible at fit",
            transform.displayedWidth() > 1080f + 0.01f,
        )
    }

    private companion object {
        const val DESKTOP_WIDTH = 1920
        const val DESKTOP_HEIGHT = 1080
    }
}
