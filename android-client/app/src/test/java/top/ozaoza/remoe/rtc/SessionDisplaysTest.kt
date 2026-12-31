package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.DisplayModes
import top.ozaoza.remoe.protocol.DisplayTarget
import top.ozaoza.remoe.protocol.DisplayTargets

class SessionDisplaysTest {
    private val ordinary = DisplayModes(false, 1920, 1080, emptyList(), physicalPresent = true)
    private val managed = ordinary.copy(virtualRequestable = true)
    private val screens = DisplayTargets(listOf(DisplayTarget("screen-A", "A", 1920, 1080, true)))

    @Test fun physicalSwitchingDoesNotRequireVirtualManagement() {
        val session = SessionDisplays()
        session.modes = ordinary
        session.targets = screens
        assertFalse(session.canOpenVirtual)
        assertFalse(session.takeAutoRequest(true))
        assertEquals(screens, session.targets)
    }

    @Test fun automaticAndManualUseTheSameHostReportAndOnlyAutoIsOncePerConnection() {
        val session = SessionDisplays()
        for (report in listOf(null, ordinary, managed.copy(physicalPresent = false), managed.copy(adjustable = true))) {
            session.modes = report
            assertFalse(session.canOpenVirtual)
            assertFalse(session.takeAutoRequest(true))
        }
        session.modes = managed
        assertFalse(session.takeAutoRequest(false))
        assertTrue(session.canOpenVirtual)
        assertTrue(session.takeAutoRequest(true))
        session.modes = managed.copy()
        assertFalse(session.takeAutoRequest(true))
        assertTrue(session.canOpenVirtual)
    }

    @Test fun newConnectionDoesNotInheritTargetsCapabilitiesOrAutoRequest() {
        val previous = SessionDisplays().apply { targets = screens; modes = managed }
        assertTrue(previous.takeAutoRequest(true))
        val current = SessionDisplays()
        previous.targets = screens // late message for the previous connection
        assertNull(current.targets)
        assertNull(current.modes)
        assertFalse(current.takeAutoRequest(true))
        current.modes = managed
        assertTrue(current.takeAutoRequest(true))
    }
}
