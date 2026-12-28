package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class RemoteToolbarGeometryTest {
    @Test
    fun openingNearBottomKeepsTheGripInPlaceAndUsesAvailableSpaceAbove() {
        val area = ToolbarArea(260, 140, 48, 48, rtl = false)
        val position = ToolbarPosition(0.5f, 1f)
        val closed = area.place(position, panelWidth = 0, desiredPanelHeight = 0, gap = 6)
        val opened = area.place(position, panelWidth = 120, desiredPanelHeight = 210, gap = 6)

        assertEquals(92, closed.handleY)
        assertEquals(closed.handleY, opened.handleY)
        assertEquals(closed.handleX, opened.handleX)
        assertEquals(86, opened.panelHeight)
        assertEquals(0, opened.top)
        assertEquals(140, opened.height)
        assertTrue(opened.left >= 0)
        assertTrue(opened.left + opened.width <= 260)
    }

    @Test
    fun defaultPositionMatchesTopEndInBothLayoutDirections() {
        for ((rtl, handleX, panelX) in listOf(Triple(false, 152, 80), Triple(true, 0, 0))) {
            val result = ToolbarArea(200, 300, 48, 48, rtl).place(null, 120, 96, 6)
            assertEquals(handleX, result.handleX)
            assertEquals(panelX, result.panelX)
            assertEquals(0, result.handleY)
            assertEquals(54, result.panelY)
        }
    }

    @Test
    fun clampedPositionSurvivesRotationAndPreservesTemporarilyUnavailableAxis() {
        val portrait = ToolbarArea(280, 520, 48, 48, rtl = false)
        val saved = portrait.positionAt(-35f, 354f, null)
        assertEquals(ToolbarPosition(0f, 0.75f), saved)

        val landscape = ToolbarArea(520, 100, 48, 48, rtl = false)
        val restored = landscape.place(saved, 120, 240, 6)
        assertEquals(0, restored.handleX)
        assertEquals(39, restored.handleY)
        assertTrue(restored.panelHeight > 0)
        assertEquals(saved, ToolbarArea(520, 48, 48, 48, rtl = false).positionAt(0f, 8f, saved))
    }

    @Test
    fun orderDropsInvalidAndDuplicateIndicesAndAppendsNewActions() {
        assertEquals(listOf(2, 0, 1, 3), toolbarActionOrder("2,0,7,broken,2,-1", 4))
        assertEquals(listOf(0, 1), toolbarActionOrder(null, 2))
        assertEquals(emptyList<Int>(), toolbarActionOrder("0,2", 0))
    }
}
