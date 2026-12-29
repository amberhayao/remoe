package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 按钮行间距的两个轴。
 *
 * ★ 这就是"按钮上下错位"的现场：老写法只写**当前方向**需要的那个轴，
 *   于是换方向时另一个轴的值没人清 —— 竖排留下的 `topMargin` 在横排里继续生效，把按钮推下去。
 *   实测（2026-09-30，平板横排）：三者高度都是 93px，但中心 y 分成 344.5 / 352.5 / 361.5 三档。
 *
 * ★ 所以这个函数有**两个**不能错的责任：加对间隔，**并且清掉另一个轴**。
 *   只清不设 ⇒ 按钮粘在一起；只设不清 ⇒ 就是这次的错位。两边都穷举。
 */
class RowGapMarginsTest {

    private companion object {
        const val GAP = 18
    }

    @Test
    fun horizontalPutsTheGapOnTheLeadingEdgeAndLeavesTheCrossAxisAtZero() {
        assertEquals(GAP to 0, rowGapMargins(withLeadGap = true, horizontal = true, gapPx = GAP))
    }

    @Test
    fun verticalPutsTheGapOnTopAndLeavesTheCrossAxisAtZero() {
        assertEquals(0 to GAP, rowGapMargins(withLeadGap = true, horizontal = false, gapPx = GAP))
    }

    @Test
    fun theFirstRowNeverCarriesAGap() {
        assertEquals(0 to 0, rowGapMargins(withLeadGap = false, horizontal = true, gapPx = GAP))
        assertEquals(0 to 0, rowGapMargins(withLeadGap = false, horizontal = false, gapPx = GAP))
    }

    /**
     * ★ 核心断言：**不管怎么调用，两个轴里必有一个是 0。**
     *
     * 这正是老写法缺的那一半 —— 它可能返回一个"两个轴都留着值"的结果，
     * 而那在换方向之后就是把按钮推歪的原因。
     */
    @Test
    fun exactlyOneAxisIsEverNonZero() {
        for (horizontal in booleanArrayOf(true, false)) {
            for (withLeadGap in booleanArrayOf(true, false)) {
                for (gap in intArrayOf(0, 1, 18, 200)) {
                    val (lead, cross) = rowGapMargins(withLeadGap, horizontal, gap)
                    val nonZero = (if (lead != 0) 1 else 0) + (if (cross != 0) 1 else 0)
                    assertEquals(
                        "horizontal=$horizontal withLeadGap=$withLeadGap gap=$gap -> ($lead,$cross)",
                        if (withLeadGap && gap > 0) 1 else 0,
                        nonZero,
                    )
                }
            }
        }
    }

    @Test
    fun aNegativeGapIsTreatedAsNoGap() {
        assertEquals(0 to 0, rowGapMargins(withLeadGap = true, horizontal = true, gapPx = -5))
        assertEquals(0 to 0, rowGapMargins(withLeadGap = true, horizontal = false, gapPx = -5))
    }
}
