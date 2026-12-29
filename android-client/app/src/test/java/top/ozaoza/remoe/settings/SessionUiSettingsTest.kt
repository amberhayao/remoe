package top.ozaoza.remoe.settings

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The action column's settings are validated in `init`, and two of the fields carry the `-1`
 * "always" sentinel on top of their normal range. Both are worth pinning: the validation is what
 * keeps a stale stored value from crashing startup, and the sentinel is what the settings panel
 * branches on, so a typo there would silently turn "always" into "a negative timeout".
 */
class ActionBarSettingsTest {

    @Test
    fun defaultsReproduceTheBehaviourFromBeforeTheSettingsExisted() {
        val settings = ActionBarSettings()
        assertEquals(4_000L, settings.labelVisibleMillis)
        assertEquals(30_000L, settings.collapseMillis)
        assertEquals(100, settings.scalePercent)
        assertFalse(settings.labelsNeverShown)
        assertFalse(settings.labelsNeverHide)
        assertFalse(settings.barNeverCollapses)
    }

    @Test
    fun zeroMeansTheLabelsAreNeverShown() {
        val settings = ActionBarSettings(labelVisibleMillis = ActionBarSettings.LABEL_HIDDEN)
        assertTrue(settings.labelsNeverShown)
        assertFalse(settings.labelsNeverHide)
    }

    @Test
    fun minusOneDisablesEitherTimeout() {
        val settings = ActionBarSettings(
            labelVisibleMillis = ActionBarSettings.LABEL_ALWAYS,
            collapseMillis = ActionBarSettings.LABEL_ALWAYS,
        )
        assertTrue(settings.labelsNeverHide)
        assertTrue(settings.barNeverCollapses)
    }

    @Test
    fun theLabelCeilingIsTenSeconds() {
        assertEquals(
            ActionBarSettings.MAX_LABEL_VISIBLE_MILLIS,
            ActionBarSettings(labelVisibleMillis = 10_000L).labelVisibleMillis,
        )
    }

    @Test(expected = IllegalArgumentException::class)
    fun anElevenSecondLabelTimeoutIsRejected() {
        ActionBarSettings(labelVisibleMillis = 11_000L)
    }

    @Test(expected = IllegalArgumentException::class)
    fun aCollapseTimeoutBelowTenSecondsIsRejected() {
        ActionBarSettings(collapseMillis = 9_000L)
    }

    @Test(expected = IllegalArgumentException::class)
    fun aCollapseTimeoutAboveThreeMinutesIsRejected() {
        ActionBarSettings(collapseMillis = 181_000L)
    }

    @Test(expected = IllegalArgumentException::class)
    fun aScaleOutsideTheSliderRangeIsRejected() {
        ActionBarSettings(scalePercent = ActionBarSettings.MAX_SCALE_PERCENT + 1)
    }

    @Test(expected = IllegalArgumentException::class)
    fun aLabelWidthOutsideTheSliderRangeIsRejected() {
        ActionBarSettings(labelWidthDp = ActionBarSettings.MIN_LABEL_WIDTH_DP - 1)
    }

    @Test
    fun theDefaultLabelSlotIsNarrowerThanTheOldFixedSixtyFour() {
        // The user's complaint was a gap on the right of every label at 64dp; the default has to
        // actually be narrower, or the fix is a no-op.
        assertTrue(ActionBarSettings.DEFAULT_LABEL_WIDTH_DP < 64)
        assertTrue(
            ActionBarSettings.DEFAULT_LABEL_WIDTH_DP >= ActionBarSettings.MIN_LABEL_WIDTH_DP,
        )
    }

    @Test
    fun anEmptyOrderMeansTheBuiltInOrder() {
        assertTrue(ActionBarSettings().order.isEmpty())
    }

    @Test
    fun aStoredOrderIsCarriedVerbatim() {
        val order = listOf("performance", "codec", "disconnect")
        assertEquals(order, ActionBarSettings(order = order).order)
    }

    /**
     * ★ The regression guard for the reported crash and the clipped label.
     *
     * Both came from the auto-shrink range collapsing to a single value: a fixed 7sp floor meant
     * every scale from 60% to 66% produced `min == max` (7sp), so the text could not shrink (hence
     * clipping) and the degenerate configuration sat right on Android's validation boundary (hence
     * the crash). The range must be real at every scale the slider can produce.
     */
    @Test
    fun theShrinkRangeIsRealAtEverySupportedScale() {
        for (percent in ActionBarSettings.MIN_SCALE_PERCENT..ActionBarSettings.MAX_SCALE_PERCENT) {
            val maxSp = ActionBarSettings.BASE_LABEL_SP * (percent / 100f)
            val range = ActionBarSettings.labelShrinkRange(maxSp)
            assertTrue("scale $percent% gave the degenerate range $range", range.last > range.first)
            assertTrue("range $range must stay positive", range.first >= 1)
        }
    }

    @Test
    fun theSmallestSupportedScaleStillLeavesRoomToShrink() {
        // 60% ⇒ 7.2sp design size: the exact case that used to collapse.
        val range = ActionBarSettings.labelShrinkRange(ActionBarSettings.BASE_LABEL_SP * 0.60f)
        assertEquals(7, range.last)
        assertTrue(range.first < range.last)
    }
}

class PerformancePanelSettingsTest {

    @Test
    fun everyLineIsOnToBeginWith() {
        val settings = PerformancePanelSettings()
        assertTrue(settings.items.all { it.enabled })
        assertFalse(settings.showsNoReadouts)
    }

    @Test
    fun everyLineCanBeSwitchedOffIndependently() {
        var settings = PerformancePanelSettings()
        for (item in settings.items) {
            settings = settings.with(item.key, false)
        }
        assertTrue(settings.showsNoReadouts)
    }

    @Test
    fun switchingOneLineDoesNotTouchTheOthers() {
        val settings = PerformancePanelSettings().with("codec", false)
        assertFalse(settings.showCodec)
        assertTrue(settings.showDecodeMs)
        assertTrue(settings.showFps)
        assertTrue(settings.showGeometryPointer)
    }

    /** The pointer/geometry block is three independent switches now, not one. */
    @Test
    fun theThreeGeometryLinesAreIndependent() {
        val settings = PerformancePanelSettings().with("geometryPointer", false)
        assertFalse(settings.showGeometryPointer)
        assertTrue(settings.showGeometrySize)
        assertTrue(settings.showGeometryView)
    }

    /** The background switch is not content: leaving only it on still means "nothing to show". */
    @Test
    fun theBackgroundSwitchAloneDoesNotCountAsContent() {
        var settings = PerformancePanelSettings()
        for (item in settings.items) {
            if (item.key != "background") settings = settings.with(item.key, false)
        }
        assertTrue(settings.showBackground)
        assertTrue(settings.showsNoReadouts)
    }

    @Test
    fun anUnknownKeyIsIgnored() {
        val settings = PerformancePanelSettings()
        assertEquals(settings, settings.with("no-such-line", false))
    }

    @Test
    fun theKeysAreUniqueAndStable() {
        // The keys are what the store persists, so duplicates would make two checkboxes fight over
        // one preference.
        val keys = PerformancePanelSettings().items.map { it.key }
        assertEquals(keys.size, keys.toSet().size)
    }

    @Test
    fun theFontScaleDefaultsToOne() {
        assertEquals(1f, PerformancePanelSettings().fontScale, 0.0001f)
        assertEquals(1.5f, PerformancePanelSettings(fontScalePercent = 150).fontScale, 0.0001f)
        assertEquals(0.7f, PerformancePanelSettings(fontScalePercent = 70).fontScale, 0.0001f)
    }

    @Test(expected = IllegalArgumentException::class)
    fun aFontScaleBelowTheMinimumIsRejected() {
        PerformancePanelSettings(
            fontScalePercent = PerformancePanelSettings.MIN_FONT_SCALE_PERCENT - 1,
        )
    }

    @Test(expected = IllegalArgumentException::class)
    fun aFontScaleAboveTheMaximumIsRejected() {
        PerformancePanelSettings(
            fontScalePercent = PerformancePanelSettings.MAX_FONT_SCALE_PERCENT + 1,
        )
    }
}

/**
 * 面板高度的封顶。
 *
 * ★ 这几个边界就是 0.7.20 那个 bug 的现场：当时写成"超限就把 `layoutParams.height` 设为上限"，
 *   而**恰好相等**这一档没有和"内容真的很高"区分开 —— 真机日志里的 `1680` 正好等于
 *   `2800 × 0.6`。封顶函数必须做到"内容矮就矮、超了才截"，一次都不能把面板钉死。
 */
class CappedPanelHeightTest {

    @Test
    fun contentShorterThanTheCapIsLeftAlone() {
        assertEquals(430, cappedPanelHeight(naturalHeightPx = 430, screenHeightPx = 2800, maxFraction = 0.6f))
    }

    @Test
    fun contentExactlyAtTheCapIsLeftAlone() {
        // 1680 == 2800 × 0.6 —— 真机日志里出现的正是这个数字。
        assertEquals(
            1680,
            cappedPanelHeight(naturalHeightPx = 1680, screenHeightPx = 2800, maxFraction = 0.6f),
        )
    }

    @Test
    fun contentTallerThanTheCapIsTruncatedToTheCap() {
        assertEquals(
            1680,
            cappedPanelHeight(naturalHeightPx = 1681, screenHeightPx = 2800, maxFraction = 0.6f),
        )
        assertEquals(
            1680,
            cappedPanelHeight(naturalHeightPx = 4000, screenHeightPx = 2800, maxFraction = 0.6f),
        )
    }

    @Test
    fun anUnknownScreenHeightMeansNoCap() {
        assertEquals(
            430,
            cappedPanelHeight(naturalHeightPx = 430, screenHeightPx = 0, maxFraction = 0.6f),
        )
        assertEquals(
            430,
            cappedPanelHeight(naturalHeightPx = 430, screenHeightPx = -1, maxFraction = 0.6f),
        )
    }

    @Test
    fun aNonPositiveNaturalHeightIsPassedThrough() {
        assertEquals(
            0,
            cappedPanelHeight(naturalHeightPx = 0, screenHeightPx = 2800, maxFraction = 0.6f),
        )
        assertEquals(
            -5,
            cappedPanelHeight(naturalHeightPx = -5, screenHeightPx = 2800, maxFraction = 0.6f),
        )
    }

    @Test
    fun anOutOfRangeFractionMeansNoCapInsteadOfZero() {
        // ★ 逐个排除 NaN 会漏：`NaN <= 0f` 与 `NaN >= 1f` 同时为 false ⇒ 必须整体判断区间。
        for (fraction in floatArrayOf(Float.NaN, 0f, -0.5f, 1f, 1.5f)) {
            assertEquals(
                4000,
                cappedPanelHeight(naturalHeightPx = 4000, screenHeightPx = 2800, maxFraction = fraction),
            )
        }
    }

    @Test
    fun theCapNeverExceedsTheNaturalHeight() {
        val natural = 430
        for (screen in intArrayOf(1, 800, 2800, 100_000)) {
            for (fraction in floatArrayOf(0.1f, 0.3f, 0.6f, 0.99f)) {
                val height = cappedPanelHeight(natural, screen, fraction)
                assertTrue("cap produced $height for screen=$screen fraction=$fraction",
                    height in 0..natural)
            }
        }
    }
}
