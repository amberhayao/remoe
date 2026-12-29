package top.ozaoza.remoe.rtc

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class RtcPerformanceStatsCalculatorTest {
    @Test
    fun derivesTheSameMetricsAsTheWebClient() {
        val calculator = RtcPerformanceStatsCalculator()
        assertNull(calculator.update(1_000_000_000, 1_000_000, 100, 2))

        val stats = calculator.update(3_000_000_000, 6_000_000, 220, 5)!!
        assertEquals(60.0, stats.fps, 0.001)
        assertEquals(20.0, stats.bitrateMbps, 0.001)
        assertEquals(2_500.0, stats.dataRateKBps, 0.001)
        assertEquals(3, stats.lossEvents)
    }

    @Test
    fun averageDecodeTimeUsesTheCounterDeltaForThisVideoStream() {
        val calculator = RtcPerformanceStatsCalculator()
        calculator.update(1_000_000_000, 100, 10, 0, totalDecodeTime = 0.1, inboundId = "video")
        val measured = calculator.update(
            2_000_000_000, 200, 15, 0, totalDecodeTime = 0.15, inboundId = "video",
        )!!
        assertEquals(10.0, measured.decodeMs!!, 0.001)
        assertNull(calculator.update(3_000_000_000, 300, 15, 0, 0.15, "video")!!.decodeMs)
        assertNull(calculator.update(4_000_000_000, 400, 18, 0, 0.01, "video")!!.decodeMs)
        assertNull(calculator.update(5_000_000_000, 500, 40, 0, 0.5, "other")!!.decodeMs)
        assertNull(calculator.update(6_000_000_000, 600, 50, 0, null, "other")!!.decodeMs)
        assertNull(calculator.update(7_000_000_000, 700, 60, 0, 0.7, "other")!!.decodeMs)
    }

    @Test
    fun resetRequiresAnotherBaselineSample() {
        val calculator = RtcPerformanceStatsCalculator()
        calculator.update(1, 1, 1, 1)
        calculator.reset()

        assertNull(calculator.update(2, 2, 2, 2))
    }

    @Test
    fun counterResetsDoNotProduceNegativeMetrics() {
        val calculator = RtcPerformanceStatsCalculator()
        calculator.update(1_000_000_000, 100, 100, 100)

        val stats = calculator.update(2_000_000_000, 10, 10, 10)!!
        assertEquals(0.0, stats.fps, 0.0)
        assertEquals(0.0, stats.bitrateMbps, 0.0)
        assertEquals(0.0, stats.dataRateKBps, 0.0)
        assertEquals(0, stats.lossEvents)
    }
}
