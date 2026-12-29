package top.ozaoza.remoe.settings

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SessionConnectionSettingsTest {
    @Test fun defaultsPreserveFixedDelayAndBothRecoveryPaths() {
        val settings = SessionConnectionSettings()
        assertEquals(45_000L, settings.suspendDelayMillis)
        assertTrue(settings.permitsRecovery(SessionRecoveryReason.SMART_SUSPEND))
        assertTrue(settings.permitsRecovery(SessionRecoveryReason.UNEXPECTED_LOSS))
    }

    @Test fun retainingTheSessionDoesNotDisableUnexpectedRecovery() {
        val settings = SessionConnectionSettings(smartSuspend = false, suspendSeconds = 120)
        assertNull(settings.suspendDelayMillis)
        assertFalse(settings.permitsRecovery(SessionRecoveryReason.SMART_SUSPEND))
        assertTrue(settings.permitsRecovery(SessionRecoveryReason.UNEXPECTED_LOSS))
        assertEquals(120_000L, settings.copy(smartSuspend = true).suspendDelayMillis)
    }

    @Test fun disablingUnexpectedRecoveryDoesNotPreventResumingIntentionalSuspend() {
        val settings = SessionConnectionSettings(recoverUnexpectedLoss = false)
        assertTrue(settings.permitsRecovery(SessionRecoveryReason.SMART_SUSPEND))
        assertFalse(settings.permitsRecovery(SessionRecoveryReason.UNEXPECTED_LOSS))
    }

    @Test fun suspendDelayIsBoundedEvenIfSavedValueHasDrifted() {
        assertEquals(5_000L, SessionConnectionSettings(suspendSeconds = 1).suspendDelayMillis)
        assertEquals(600_000L, SessionConnectionSettings(suspendSeconds = 800).suspendDelayMillis)
    }
}
