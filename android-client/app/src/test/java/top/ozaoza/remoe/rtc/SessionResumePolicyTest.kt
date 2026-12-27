package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.settings.SessionConnectionSettings

class SessionResumePolicyTest {
    private val settings = SessionConnectionSettings()

    private fun active(): Pair<SessionResumePolicy, Long> {
        val policy = SessionResumePolicy()
        policy.foregroundChanged(true)
        val generation = policy.start("host")!!
        assertTrue(policy.acceptManagedInvite(generation, "owner-1", "invite-1"))
        policy.established(generation)
        return policy to generation
    }

    @Test fun backgroundSuspensionWaitsForForegroundEvenWhenUnexpectedRecoveryIsDisabled() {
        val (policy, generation) = active()
        val options = settings.copy(recoverUnexpectedLoss = false)
        policy.foregroundChanged(false)
        assertTrue(policy.end(generation, SessionEnd.BACKGROUND_SUSPEND, options))
        assertNull(policy.takeResume(options))
        policy.foregroundChanged(true)
        val next = policy.takeResume(options)!!
        assertEquals(SessionResumePolicy.Owner("host", "owner-1", "invite-1"), next.owner)
        assertFalse(policy.isCurrent(generation))
        assertNull(policy.takeResume(options))
    }

    @Test fun continuousModeOnlyPreventsScheduledSuspensionNotUnexpectedRecovery() {
        val (continuous, first) = active()
        val options = settings.copy(smartSuspend = false)
        assertFalse(continuous.end(first, SessionEnd.BACKGROUND_SUSPEND, options))
        assertNull(continuous.takeResume(options))
        val (lost, second) = active()
        assertTrue(lost.end(second, SessionEnd.TRANSPORT_LOST, options))
        assertNotNull(lost.takeResume(options))
    }

    @Test fun disabledUnexpectedRecoveryDoesNotScheduleAndCanCancelExistingPending() {
        val disabled = settings.copy(recoverUnexpectedLoss = false)
        val (policy, generation) = active()
        assertFalse(policy.end(generation, SessionEnd.TRANSPORT_LOST, disabled))
        assertNull(policy.takeResume(disabled))
        val (pending, other) = active()
        assertTrue(pending.end(other, SessionEnd.TRANSPORT_LOST, settings))
        assertNull(pending.takeResume(disabled))
        assertNull(pending.takeResume(settings))
    }

    @Test fun oldCallbacksManualCancelAndDestroyCannotRestoreIntent() {
        val (policy, first) = active()
        assertTrue(policy.end(first, SessionEnd.TRANSPORT_LOST, settings))
        policy.cancel()
        assertNull(policy.takeResume(settings))
        val next = policy.start("other")!!
        assertFalse(policy.isCurrent(first))
        assertFalse(policy.acceptManagedInvite(first, "owner-2", "invite-2"))
        assertFalse(policy.end(first, SessionEnd.TRANSPORT_LOST, settings))
        assertTrue(policy.isCurrent(next))
        assertTrue(policy.acceptManagedInvite(next, "owner-3", "invite-3"))
        policy.established(next)
        assertTrue(policy.end(next, SessionEnd.TRANSPORT_LOST, settings))
        policy.destroy()
        policy.foregroundChanged(true)
        assertFalse(policy.foreground)
        assertNull(policy.takeResume(settings))
        assertNull(policy.start("host"))
    }

    @Test fun directLegacyAndUnestablishedConnectionsDoNotRecoverAutomatically() {
        for ((host, id) in listOf(null to null, "host" to null, "host" to "invite-1")) {
            val policy = SessionResumePolicy().apply { foregroundChanged(true) }
            val generation = policy.start(host)!!
            if (host != null) assertTrue(policy.acceptManagedInvite(generation, id, "invite-1"))
            policy.established(generation)
            assertFalse(policy.end(generation, SessionEnd.TRANSPORT_LOST, settings))
            assertNull(policy.takeResume(settings))
        }
        val unestablished = SessionResumePolicy().apply { foregroundChanged(true) }
        val generation = unestablished.start("host")!!
        assertTrue(unestablished.acceptManagedInvite(generation, "owner-1", "invite-1"))
        assertFalse(unestablished.end(generation, SessionEnd.TRANSPORT_LOST, settings))
    }

    @Test fun takeoverRevocationAndUnknownTerminationNeverScheduleRecovery() {
        for (cause in listOf(SessionEnd.REPLACED, SessionEnd.REVOKED, SessionEnd.UNKNOWN)) {
            val (policy, generation) = active()
            assertFalse(policy.end(generation, cause, settings))
            assertNull(policy.takeResume(settings))
        }
        assertEquals(SessionEnd.REPLACED, signalSessionEnd(4001, "Replaced by a newer connection"))
        assertEquals(SessionEnd.TRANSPORT_LOST, signalSessionEnd(4001, "Host disconnected"))
        assertEquals(SessionEnd.REVOKED, signalSessionEnd(4003, "Host revoked"))
        assertEquals(SessionEnd.UNKNOWN, signalSessionEnd(4001, "Invite expired"))
        assertEquals(SessionEnd.UNKNOWN, signalSessionEnd(4001, "Client disconnected"))
    }

    @Test fun resumeRequiresFreshInviteAndNewOwnershipAndDoesNotLoopOnFailure() {
        val (policy, generation) = active()
        assertTrue(policy.end(generation, SessionEnd.TRANSPORT_LOST, settings))
        val resume = policy.takeResume(settings)!!
        assertFalse(policy.acceptManagedInvite(resume.generation, "owner-2", "invite-1"))
        assertFalse(policy.acceptManagedInvite(resume.generation, "owner-1", "invite-2"))
        assertFalse(policy.acceptManagedInvite(resume.generation, null, "invite-2"))
        assertTrue(policy.acceptManagedInvite(resume.generation, "owner-2", "invite-2"))
        assertFalse(policy.end(resume.generation, SessionEnd.TRANSPORT_LOST, settings))
        assertNull(policy.takeResume(settings))
    }

    @Test fun successfullyRestoredSessionUsesTheNewOwnerForTheNextSeparateOutage() {
        val (policy, generation) = active()
        policy.end(generation, SessionEnd.TRANSPORT_LOST, settings)
        val resume = policy.takeResume(settings)!!
        assertTrue(policy.acceptManagedInvite(resume.generation, "owner-2", "invite-2"))
        policy.established(resume.generation)
        assertTrue(policy.end(resume.generation, SessionEnd.TRANSPORT_LOST, settings))
        assertEquals("owner-2", policy.takeResume(settings)!!.owner.connectionId)
    }

    @Test fun backgroundTimeoutDefaultsTo45SecondsAndSupportsBoundedCustomDelay() {
        assertTrue(settings.smartSuspend)
        assertEquals(45_000L, settings.suspendMillis)
        assertEquals(125_000L, settings.copy(suspendSeconds = 125).suspendMillis)
        assertEquals(5_000L, settings.copy(suspendSeconds = -1).suspendMillis)
        assertEquals(600_000L, settings.copy(suspendSeconds = Int.MAX_VALUE).suspendMillis)
    }
}
