package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.input.RemoteStreamGeometry.HeaderChange

class RemoteStreamGeometryTest {
    @Test
    fun bit8FrameDownshiftAndUpshiftLeaveTheZoomPanAndMappingAlone() {
        val stream = RemoteStreamGeometry()
        val viewport = ViewportTransform()
        assertFalse(stream.acceptsDecodedViewportSize) // unknown until the first header
        assertEquals(HeaderChange.FIRST, stream.onHeader(3440, 1440, independent = true))
        viewport.configure(3440, 1440, 2400, 1080)
        viewport.setScaleAnchored(2f)
        viewport.panBy(50f, -30f)
        val original = viewport.snapshot()
        val touch = ViewportTransform.Point(800f, 450f)
        val originalPoint = viewport.mapToContent(touch, 2400, 1080)
        assertNotNull(originalPoint)
        for ((width, height) in listOf(1720 to 720, 1280 to 536, 3440 to 1440)) {
            if (stream.acceptsDecodedViewportSize) viewport.configure(width, height, 2400, 1080)
            assertEquals(original, viewport.snapshot())
            assertEquals(originalPoint, viewport.mapToContent(touch, 2400, 1080))
        }
    }

    @Test
    fun bit8HeadersOnlyRefitWhenAtLeastOneDesktopDimensionChanges() {
        val stream = RemoteStreamGeometry()
        assertEquals(HeaderChange.FIRST, stream.onHeader(3440, 1440, independent = true))
        assertEquals(HeaderChange.REPEATED, stream.onHeader(3440, 1440, independent = true))
        assertEquals(HeaderChange.DESKTOP_CHANGED, stream.onHeader(2560, 1440, independent = true))
        assertEquals(HeaderChange.DESKTOP_CHANGED, stream.onHeader(2560, 1080, independent = true))
        assertEquals(HeaderChange.REPEATED, stream.onHeader(2560, 1080, independent = true))
        assertEquals(HeaderChange.DESKTOP_CHANGED, stream.onHeader(3440, 1440, independent = true))
    }

    @Test
    fun legacyOrNoBit8UsesDecodedFrameSizeAndDoesNotSwitchAuthorityMidSession() {
        val stream = RemoteStreamGeometry()
        assertEquals(HeaderChange.FIRST, stream.onHeader(3440, 1440, independent = false))
        assertTrue(stream.acceptsDecodedViewportSize)
        assertEquals(HeaderChange.LEGACY_UPDATE, stream.onHeader(2560, 1440, independent = true))
        assertTrue(stream.acceptsDecodedViewportSize)
        assertEquals(HeaderChange.FIRST, RemoteStreamGeometry().onHeader(3440, 1440, independent = true))
    }

    @Test
    fun reconnectWaitsOnlyForAnUnknownBoxAndThenRequiresBothSizesToMatchExactly() {
        val saved = ViewportTransform.ViewportState(2f, 20f, -30f, 3440, 1440, 2400, 1080)
        assertEquals(ViewportReplay.WAIT_FOR_LAYOUT, classifyViewportReplay(saved, 3440, 1440, 0, 0))
        assertEquals(ViewportReplay.RESTORE, classifyViewportReplay(saved, 3440, 1440, 2400, 1080))
        assertEquals(ViewportReplay.REFIT, classifyViewportReplay(saved, 3440, 1440, 1080, 2400))
        assertEquals(ViewportReplay.REFIT, classifyViewportReplay(saved, 3440, 1440, 2400, 1079))
        assertEquals(ViewportReplay.REFIT, classifyViewportReplay(saved, 3440, 1439, 0, 0))
        assertEquals(ViewportReplay.REFIT, classifyViewportReplay(saved, 3439, 1440, 2400, 1080))
    }
}
