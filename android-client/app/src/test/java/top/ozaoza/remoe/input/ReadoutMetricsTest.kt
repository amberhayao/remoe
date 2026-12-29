package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 量列宽用的"样本值"。
 *
 * ★ 这就是"列数随数字长度抖动"的现场：真实数值每帧都在变（`2.0` → `11.5` → `124.4`），
 *   拿它量列宽 ⇒ 列宽变 ⇒ 列数变 ⇒ 面板宽度与行数一起跳。
 *   用户要的是"**提前预留好位置**"⇒ 数字部分固定长度、单位保留。
 */
class ReadoutWidthSampleTest {

    @Test
    fun aPlainNumberBecomesTheFixedWidthSample() {
        assertEquals("000.0", readoutWidthSample("2.0"))
        assertEquals("000.0", readoutWidthSample("0.0"))
    }

    @Test
    fun theUnitIsKeptBecauseUnitsDifferInLength() {
        // Mbps / KB/s / ms 长度不同 —— 去掉单位会让列宽偏小、数值被压到缩字号
        assertEquals("000.0 Mbps", readoutWidthSample("0.4 Mbps"))
        assertEquals("000.0 KB/s", readoutWidthSample("124.4 KB/s"))
        assertEquals("000.0 ms", readoutWidthSample("11.5 ms"))
    }

    @Test
    fun aLongNumberCollapsesToTheSameSampleAsAShortOne() {
        // ★ 核心：长度不同、样本相同 ⇒ 列宽不随数值变化
        assertEquals(readoutWidthSample("2.0"), readoutWidthSample("124.4"))
        assertEquals(readoutWidthSample("0.4 Mbps"), readoutWidthSample("1234.5 Mbps"))
    }

    @Test
    fun aValueWithoutDigitsIsLeftAlone() {
        // 没有数字的值本身长度就是稳定的
        assertEquals("—", readoutWidthSample("—"))
        assertEquals("AV1", readoutWidthSample("AV1"))
        assertEquals("", readoutWidthSample(""))
    }

    @Test
    fun aNegativeOrSignedNumberIsStillReplacedAsAWhole() {
        assertEquals("000.0", readoutWidthSample("-3.5"))
        assertEquals("000.0 ms", readoutWidthSample("-3.5 ms"))
    }

    @Test
    fun onlyTheFirstNumberRunIsReplaced() {
        // 形如 "1.49x"（缩放）这种：数字换掉、尾巴留下
        assertEquals("000.0x", readoutWidthSample("1.49x"))
    }

    @Test
    fun theSampleIsNeverLongerThanWhatTheRealValueCouldBe() {
        // 样本长度稳定：无论输入怎么变，同一类值的样本总长一致
        val samples = listOf("1.0", "99.9", "999.9", "9999.9").map { readoutWidthSample(it) }
        assertTrue(samples.all { it == "000.0" })
    }
}
