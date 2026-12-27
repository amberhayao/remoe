package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.rtc.SessionFrameHealth.Failure

class SessionFrameHealthTest {
    @Test fun firstFrameWatchStartsAtHeaderAndOnlyRenderingDisarmsIt() {
        val health = SessionFrameHealth()
        assertNull(health.firstFrameDelay(20_000))
        assertNull(health.failure(20_000, false, 1_000, false))
        health.streamHeader(20_000)
        health.streamHeader(23_000)
        health.surfaceChanged(true)
        health.decoded(27_999)
        assertEquals(1L, health.firstFrameDelay(27_999))
        assertNull(health.failure(27_999, false, 1_000, false))
        assertEquals(Failure.NO_FIRST_FRAME, health.failure(28_000, false, 1_000, false))
        health.rendered(28_000)
        assertNull(health.firstFrameDelay(28_000))
        assertNull(health.failure(28_000, false, 1_000, false))
    }

    @Test fun foregroundReturnCanRecognizeMissingHeaderOnlyAfterRequestAndGracePeriod() {
        val health = SessionFrameHealth()
        assertNull(health.failure(50_000, true, null, false))
        assertNull(health.failure(8_999, true, 1_000, false))
        assertEquals(Failure.NO_FIRST_FRAME, health.failure(9_000, true, 1_000, false))
        assertNull(health.failure(9_000, false, 1_000, false))
    }

    @Test fun staticDesktopAndRecentDrawDoNotLookStalled() {
        val health = SessionFrameHealth().apply {
            surfaceChanged(true)
            rendered(1_000)
        }
        assertNull(health.failure(40_000, true, 0, false))
        assertNull(health.failure(4_000, true, 0, true))
        assertNull(health.failure(4_001, false, 0, true))
        assertEquals(Failure.STALLED, health.failure(4_001, true, 0, true))
        assertNull(health.failure(4_002, true, 0, false))
    }

    @Test fun sustainedDecodeWithoutEglSwapsCanCorroborateStallButASingleFrameCannot() {
        val health = SessionFrameHealth().apply {
            surfaceChanged(true)
            rendered(1_000)
            decoded(20_000)
        }
        assertNull(health.failure(20_001, true, 0, false))
        health.decoded(21_000)
        health.decoded(23_000)
        assertNull(health.failure(23_000, true, 0, false))
        health.decoded(23_001)
        assertEquals(Failure.STALLED, health.failure(23_001, true, 0, false))
        assertNull(health.failure(30_000, true, 0, false))
        health.rendered(30_000)
        assertNull(health.failure(30_001, true, 0, false))
    }

    @Test fun framesDecodedWhileSurfaceWasDestroyedDoNotProvideStallEvidence() {
        val health = SessionFrameHealth().apply {
            surfaceChanged(true)
            rendered(1_000)
            decoded(2_000)
            surfaceChanged(false)
            decoded(4_000)
            decoded(5_100)
        }
        assertNull(health.failure(5_100, true, 0, false))
        health.surfaceChanged(true)
        health.decoded(5_200)
        assertNull(health.failure(5_200, true, 0, false))
    }
}
