package top.ozaoza.remoe.input

import top.ozaoza.remoe.settings.ShortcutSettings

/**
 * Pure sizing rules for the shortcut panel — the same shape as [KeyboardScale], for the same two
 * reasons the keyboard needed them:
 *
 *  1. the panel used to be drawn at one fixed size inside a fixed share of the screen, so on a short
 *     landscape screen the last row was simply **cut away** (not mis-drawn, not scrolled off), and
 *     on a tall one the panel kept a fixed 45% height with the bottom empty;
 *  2. the same arithmetic has to be shared with the view and with the JVM unit tests, which is only
 *     possible if it is a pure function of numbers.
 *
 * The two answers, in the order they apply:
 *
 *  * **scale** — [fitPercent] shrinks every row proportionally until all of them fit under the
 *    ceiling, so opening the panel always shows all of it. It never returns more than
 *    [ShortcutSettings.DEFAULT_PERCENT]: fitting is about not clipping, not about blowing rows up
 *    past the size they were designed at.
 *  * **pan** — whatever is still outside the viewport can be scrolled into view (the body is a
 *    [android.widget.ScrollView]).
 */
object ShortcutScale {

    /**
     * The largest percent of the design size at which [contentHeightAtFullPx] fits inside
     * [availableHeightPx], clamped to the slider's range.
     *
     * Degenerate inputs (`<= 0`) fall back to [ShortcutSettings.DEFAULT_PERCENT] rather than
     * guessing: at that point the view has not been laid out yet, and the next pass calls back with
     * real numbers.
     */
    fun fitPercent(availableHeightPx: Int, contentHeightAtFullPx: Int): Int {
        if (availableHeightPx <= 0 || contentHeightAtFullPx <= 0) {
            return ShortcutSettings.DEFAULT_PERCENT
        }
        val percent =
            availableHeightPx * ShortcutSettings.DEFAULT_PERCENT / contentHeightAtFullPx
        return percent.coerceIn(ShortcutSettings.MIN_PERCENT, ShortcutSettings.DEFAULT_PERCENT)
    }

    /**
     * Height of [rows] rows at [percent] of the design size.
     *
     * The gaps scale with the rows, so the whole block grows and shrinks as one piece — which is
     * also what keeps [fitPercent] honest: at 100% this returns exactly the height `fitPercent`
     * assumed.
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
     * Height of the panel's area on screen.
     *
     * ★ **Never larger than the content needs** — [overlayPercent] is a ceiling, not a size to fill.
     * A panel with three shortcuts hugs three rows instead of keeping a fixed 45% band with the rest
     * empty (the user's complaint about the old fixed-height panel, and the same fix the keyboard
     * got).
     *
     * ★ The caller must derive the scale from the *ceiling*, never from this return value: this value
     * depends on the scale, so feeding it back would oscillate.
     */
    fun overlayHeight(screenHeightPx: Int, overlayPercent: Int, contentHeightPx: Int): Int {
        if (screenHeightPx <= 0 || overlayPercent <= 0) return contentHeightPx
        val ceiling = (screenHeightPx.toLong() * overlayPercent / 100L).toInt()
        return minOf(contentHeightPx, ceiling).coerceAtLeast(0)
    }

    /**
     * How many rows the body has: [count] shortcuts packed [columns] per row, plus the "＋ 添加" row.
     *
     * Always at least one row, so an empty panel still reserves the add button's height.
     */
    fun rows(count: Int, columns: Int): Int {
        if (columns <= 0) return 1
        if (count <= 0) return 1
        return (count + columns - 1) / columns + 1
    }
}
