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

    /**
     * `totalDecodeTime` is cumulative, so it must be differenced — the trap is to divide the lifetime
     * total by the lifetime frame count, which shows an average that stops moving as the session gets
     * long. Here 60 frames take 0.6s inside the interval ⇒ 10ms each, regardless of history.
     */
    @Test
    fun decodeTimeIsDifferencedAndReportedPerFrame() {
        val calculator = RtcPerformanceStatsCalculator()
        assertNull(calculator.update(1_000_000_000, 0, 0, 0, totalDecodeTimeSeconds = 0.0))

        val stats = calculator.update(
            timestampNanos = 2_000_000_000,
            bytesReceived = 0,
            framesDecoded = 60,
            packetsLost = 0,
            totalDecodeTimeSeconds = 0.6,
            codec = "AV1",
        )!!
        assertEquals(10.0, stats.decodeMs, 0.001)
        assertEquals("AV1", stats.codec)
    }

    @Test
    fun aQuietIntervalReportsNoDecodeCostRatherThanZeroPerFrame() {
        val calculator = RtcPerformanceStatsCalculator()
        calculator.update(1_000_000_000, 0, 0, 0, totalDecodeTimeSeconds = 5.0)

        // No new frames decoded: the per-frame cost is unknown, and 0.0 is the honest answer (it is
        // never shown as "NaN" or a stale value from the previous interval).
        val stats = calculator.update(
            timestampNanos = 2_000_000_000,
            bytesReceived = 0,
            framesDecoded = 0,
            packetsLost = 0,
            totalDecodeTimeSeconds = 5.0,
            codec = "H265",
        )!!
        assertEquals(0.0, stats.decodeMs, 0.0)
        assertEquals("H265", stats.codec)
    }
}
