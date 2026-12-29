package top.ozaoza.remoe.input

import top.ozaoza.remoe.settings.KeyboardSettings

/**
 * Pure sizing rules for the on-screen keyboard, shared by the view and the JVM unit tests.
 *
 * The keyboard has two ways to cope with a screen too short to show it whole, and they are used in
 * this order:
 *
 *  1. **scale** — the user's slider, or the automatic fit described below, shrinks every key
 *     proportionally;
 *  2. **pan** — whatever is still outside the viewport can be dragged into view (both axes).
 *
 * [fitPercent] is the automatic half. The old behaviour was to always draw at the design size and
 * clip: on a short landscape screen the **bottom row (Ctrl / Win / Alt / Space) was simply not
 * there** — not mis-drawn, not scrolled off, just cut away by the container. Fitting first means
 * opening the keyboard always shows all of it, and the slider only exists for taste.
 *
 * It never returns more than [KeyboardSettings.DEFAULT_PERCENT]: fitting is about not clipping, not
 * about blowing keys up past the size they were designed at.
 */
object KeyboardScale {

    /**
     * The largest percent of the design size at which [contentHeightAtFullPx] fits inside
     * [availableHeightPx], clamped to the slider's range.
     *
     * Degenerate inputs (`<= 0`) fall back to [KeyboardSettings.DEFAULT_PERCENT] rather than
     * guessing: at that point the view has not been laid out yet, and the next layout pass calls
     * back with real numbers.
     */
    fun fitPercent(availableHeightPx: Int, contentHeightAtFullPx: Int): Int {
        if (availableHeightPx <= 0 || contentHeightAtFullPx <= 0) {
            return KeyboardSettings.DEFAULT_PERCENT
        }
        val percent = availableHeightPx * KeyboardSettings.DEFAULT_PERCENT / contentHeightAtFullPx
        return percent.coerceIn(KeyboardSettings.MIN_PERCENT, KeyboardSettings.DEFAULT_PERCENT)
    }

    /**
     * Height of [rows] rows at [percent] of the design size.
     *
     * The gaps scale with the keys, so the whole block grows and shrinks as one piece — which is
     * also what keeps [fitPercent] honest: at 100% this returns exactly the height that
     * `fitPercent` assumed, and at any other percent it is that height times the scale.
     */
    fun contentHeight(rowHeightPx: Int, rowGapPx: Int, rows: Int, percent: Int): Int {
        if (rows <= 0) return 0
        val scaledRow = rowHeightPx * percent / 100
        val scaledGap = (rowGapPx * percent / 100).coerceAtLeast(1)
        return rows * scaledRow + (rows - 1) * scaledGap
    }

    /** Scales a pixel value, keeping at least one pixel so nothing collapses to nothing. */
    fun scalePx(valuePx: Int, percent: Int): Int =
        (valuePx * percent / 100).coerceAtLeast(1)

    /**
     * Height of the keyboard's area on screen.
     *
     * ★ **Never larger than the keyboard needs.** The area used to be a fixed share of the screen, so
     * on a tall tablet in the portrait viewing mode a 237px keyboard sat inside a 480px panel and the
     * rest was empty — the user's complaint. Taking the minimum means the panel hugs its content:
     * [overlayPercent] acts as a *ceiling* (how much of the screen the keyboard may ever claim), not
     * as a size to grow into.
     *
     * ★ The ceiling is what makes "big keyboard" possible again: raising it is what lets 200% keys fit
     * on a tablet. It is also why the caller must compute the scale from the *ceiling*, never from
     * this return value — this value depends on the scale, so feeding it back would oscillate.
     */
    fun overlayHeight(screenHeightPx: Int, overlayPercent: Int, contentHeightPx: Int): Int {
        if (screenHeightPx <= 0 || overlayPercent <= 0) return contentHeightPx
        val ceiling = (screenHeightPx.toLong() * overlayPercent / 100L).toInt()
        return minOf(contentHeightPx, ceiling).coerceAtLeast(0)
    }
}
