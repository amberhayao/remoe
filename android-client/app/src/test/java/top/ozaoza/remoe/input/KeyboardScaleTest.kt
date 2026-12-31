package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.settings.KeyboardSettings

/**
 * Guards the sizing rules that decide how much of the keyboard is on screen.
 *
 * These exist because the failure they prevent is invisible in a unit test of the view itself:
 * drawing at the design size on a short screen **clips** the bottom row, so Ctrl / Win / Alt / Space
 * were simply absent — the layout was "correct", the visible result was not. The rule that matters is
 * the one asserted in [aShortScreenShrinksToFit]: **after fitting, the content really does fit.**
 */
class KeyboardScaleTest {

    /** The design-size numbers the view uses: 6 rows of 32px keys separated by 3px gaps. */
    private val rowHeight = 32
    private val rowGap = 3
    private val rows = 6
    private val contentAtFull = 6 * 32 + 5 * 3

    @Test
    fun contentHeightAtFullSizeIsTheDesignHeight() {
        assertEquals(contentAtFull, KeyboardScale.contentHeight(rowHeight, rowGap, rows, 100))
    }

    @Test
    fun contentHeightScalesKeysAndGapsTogether() {
        // 50%: six 16px rows and five 1px gaps.
        assertEquals(101, KeyboardScale.contentHeight(rowHeight, rowGap, rows, 50))
    }

    @Test
    fun contentHeightOfNoRowsIsZero() {
        assertEquals(0, KeyboardScale.contentHeight(rowHeight, rowGap, 0, 100))
    }

    @Test
    fun aScreenTallEnoughKeepsTheDesignSize() {
        assertEquals(100, KeyboardScale.fitPercent(contentAtFull + 40, contentAtFull))
    }

    @Test
    fun fittingNeverEnlargesPastTheDesignSize() {
        // Plenty of room is not a reason to blow the keys up beyond the size they were designed at.
        assertEquals(100, KeyboardScale.fitPercent(contentAtFull * 4, contentAtFull))
    }

    @Test
    fun aShortScreenShrinksToFit() {
        // The landscape case that started this: 160px of room for a 207px keyboard.
        val percent = KeyboardScale.fitPercent(160, contentAtFull)
        assertEquals(77, percent)
        assertTrue(
            "the fitted content must actually fit, or the bottom row is clipped again",
            KeyboardScale.contentHeight(rowHeight, rowGap, rows, percent) <= 160,
        )
    }

    @Test
    fun fittingStopsAtTheSmallestUsableSize() {
        // Room for almost nothing: clamp at the slider minimum and let panning reveal the rest.
        // Shrinking further would produce keys too small to hit.
        assertEquals(KeyboardSettings.MIN_PERCENT, KeyboardScale.fitPercent(1, contentAtFull))
        assertEquals(KeyboardSettings.MIN_PERCENT, KeyboardScale.fitPercent(10, contentAtFull))
    }

    @Test
    fun fittingFallsBackToTheDesignSizeBeforeTheFirstLayout() {
        // Degenerate inputs mean "not measured yet" — answer with the design size, not with a guess
        // that would visibly jump on the next layout pass.
        assertEquals(KeyboardSettings.DEFAULT_PERCENT, KeyboardScale.fitPercent(0, contentAtFull))
        assertEquals(KeyboardSettings.DEFAULT_PERCENT, KeyboardScale.fitPercent(-5, contentAtFull))
        assertEquals(KeyboardSettings.DEFAULT_PERCENT, KeyboardScale.fitPercent(200, 0))
    }

    @Test
    fun scalePxNeverCollapsesToNothing() {
        assertEquals(1, KeyboardScale.scalePx(0, 100))
        assertEquals(1, KeyboardScale.scalePx(1, 50))
        assertEquals(16, KeyboardScale.scalePx(32, 50))
    }

    @Test
    fun sliderProgressMapsOntoTheWholeRange() {
        assertEquals(0, KeyboardSettings.progressForPercent(KeyboardSettings.MIN_PERCENT))
        assertEquals(
            KeyboardSettings.SLIDER_SPAN,
            KeyboardSettings.progressForPercent(KeyboardSettings.MAX_PERCENT),
        )
        assertEquals(50, KeyboardSettings.progressForPercent(100))

        assertEquals(KeyboardSettings.MIN_PERCENT, KeyboardSettings.percentForProgress(0))
        assertEquals(
            KeyboardSettings.MAX_PERCENT,
            KeyboardSettings.percentForProgress(KeyboardSettings.SLIDER_SPAN),
        )
        assertEquals(100, KeyboardSettings.percentForProgress(50))
    }

    @Test
    fun sliderMappingClampsOutOfRangeValues() {
        assertEquals(KeyboardSettings.MIN_PERCENT, KeyboardSettings.percentForProgress(-20))
        assertEquals(KeyboardSettings.MAX_PERCENT, KeyboardSettings.percentForProgress(999))
        assertEquals(0, KeyboardSettings.progressForPercent(10))
        assertEquals(KeyboardSettings.SLIDER_SPAN, KeyboardSettings.progressForPercent(500))
    }

    @Test
    fun theAreaHugsItsContentInsteadOfFillingItsCeiling() {
        // The reported case: a tall tablet in the portrait viewing mode. 40% of 1200px is 480px of
        // allowance, but the keyboard only needs 237px — the old fixed share left ~240px of empty
        // panel below the keys, which is what the user saw.
        assertEquals(237, KeyboardScale.overlayHeight(1200, 40, 237))
    }

    @Test
    fun theAreaNeverGrowsPastTheCeiling() {
        // 200% keys on the same screen: 487px of content, but only 40% of 1200 = 480px is allowed.
        assertEquals(480, KeyboardScale.overlayHeight(1200, 40, 487))
    }

    @Test
    fun aBiggerCeilingLetsABiggerKeyboardIn() {
        val content = 487
        assertTrue(KeyboardScale.overlayHeight(1200, 40, content) < content)
        assertEquals(content, KeyboardScale.overlayHeight(1200, 50, content))
    }

    @Test
    fun theAreaIsTheContentWhenTheScreenIsNotMeasuredYet() {
        // Degenerate input must not collapse the keyboard to nothing.
        assertEquals(237, KeyboardScale.overlayHeight(0, 40, 237))
    }

    @Test
    fun overlaySliderSpansTheOrientationCeiling() {
        assertEquals(25, KeyboardSettings.overlaySpan(KeyboardSettings.MAX_OVERLAY_PERCENT_LANDSCAPE))
        assertEquals(30, KeyboardSettings.overlaySpan(KeyboardSettings.MAX_OVERLAY_PERCENT))

        assertEquals(
            KeyboardSettings.MIN_OVERLAY_PERCENT,
            KeyboardSettings.overlayPercentForProgress(0, 45),
        )
        assertEquals(45, KeyboardSettings.overlayPercentForProgress(25, 45))
        assertEquals(
            0,
            KeyboardSettings.overlayProgressForPercent(KeyboardSettings.MIN_OVERLAY_PERCENT, 45),
        )
        assertEquals(25, KeyboardSettings.overlayProgressForPercent(45, 45))
    }

    @Test
    fun aStoredOverlayFromTheOtherOrientationIsClamped() {
        // 50% stored in portrait, then the phone is turned: landscape only allows 45% ⇒ the slider
        // sits at its top rather than past it. A value below the floor lands at progress 0.
        assertEquals(25, KeyboardSettings.overlayProgressForPercent(50, 45))
        assertEquals(0, KeyboardSettings.overlayProgressForPercent(5, 45))
        assertEquals(45, KeyboardSettings.overlayPercentForProgress(25, 45))
    }
}
