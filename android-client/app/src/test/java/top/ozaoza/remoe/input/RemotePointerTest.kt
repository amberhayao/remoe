package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import top.ozaoza.remoe.input.RemotePointer.Mode
import top.ozaoza.remoe.input.RemotePointer.Point
import top.ozaoza.remoe.protocol.CursorState

class RemotePointerTest {
    private val local = Point(700, 800)
    private val remote = Point(100, 200)

    @Test fun `without a report both virtual modes keep legacy local pointer`() {
        val pointer = RemotePointer().apply { local = this@RemotePointerTest.local }
        assertEquals(local, pointer.drawnPoint(Mode.TOUCH, 0))
        assertEquals(local, pointer.drawnPoint(Mode.FOLLOW_HOST, 0))
        assertNull(pointer.drawnPoint(Mode.HOST_ONLY, 0))
    }

    @Test fun `switch modes live, respecting hidden off-output and already embedded cursors`() {
        val pointer = RemotePointer().apply { local = this@RemotePointerTest.local }
        pointer.receive(report(1u))
        assertEquals(local, pointer.drawnPoint(Mode.TOUCH, 0))
        assertEquals(remote, pointer.drawnPoint(Mode.FOLLOW_HOST, 0))
        assertEquals(remote, pointer.drawnPoint(Mode.HOST_ONLY, 0))
        pointer.receive(report(2u, visible = false).copy(x = 1000))
        assertNull(pointer.drawnPoint(Mode.HOST_ONLY, 0))
        assertEquals(remote, pointer.drawnPoint(Mode.FOLLOW_HOST, 0))
        pointer.receive(report(3u, inside = false).copy(y = 1000))
        assertNull(pointer.drawnPoint(Mode.HOST_ONLY, 0))
        assertEquals(remote, pointer.drawnPoint(Mode.FOLLOW_HOST, 0))
        pointer.receive(report(4u, embedded = true))
        for (mode in Mode.entries) assertNull(pointer.drawnPoint(mode, 0))
        pointer.receive(report(5u))
        assertEquals(local, pointer.drawnPoint(Mode.TOUCH, 0))
    }

    @Test fun `latest report catches up only after gesture and grace period`() {
        val pointer = RemotePointer().apply { local = this@RemotePointerTest.local }
        pointer.receive(report(1u))
        assertEquals(remote, pointer.touchStarted(Mode.FOLLOW_HOST, 1))
        pointer.receive(report(2u).copy(x = 300))
        assertEquals(local, pointer.drawnPoint(Mode.FOLLOW_HOST, 500))
        pointer.touchEnded(500)
        assertEquals(local, pointer.drawnPoint(Mode.FOLLOW_HOST, 699))
        assertEquals(Point(300, 200), pointer.drawnPoint(Mode.FOLLOW_HOST, 700))
    }

    @Test fun `report predating a local move cannot pull the overlay back after release`() {
        val pointer = RemotePointer().apply { local = remote }
        pointer.receive(report(1u))
        pointer.touchStarted(Mode.FOLLOW_HOST, 100)
        pointer.local = local
        pointer.touchEnded(200)
        assertEquals(local, pointer.drawnPoint(Mode.FOLLOW_HOST, 400))
        assertEquals(remote, pointer.drawnPoint(Mode.HOST_ONLY, 400))
        pointer.receive(report(2u))
        assertEquals(remote, pointer.drawnPoint(Mode.FOLLOW_HOST, 500))
    }

    @Test fun `old reports and duplicate reports do not replace latest even across wrap or display switch`() {
        val pointer = RemotePointer()
        pointer.receive(report(UInt.MAX_VALUE))
        pointer.receive(report(0u).copy(y = 20))
        pointer.receive(report(UInt.MAX_VALUE))
        pointer.receive(report(0u))
        assertEquals(Point(100, 20), pointer.drawnPoint(Mode.HOST_ONLY, 0))
        pointer.clearDisplay()
        pointer.receive(report(UInt.MAX_VALUE))
        assertNull(pointer.drawnPoint(Mode.HOST_ONLY, 0))
        pointer.receive(report(1u))
        assertEquals(remote, pointer.drawnPoint(Mode.HOST_ONLY, 0))
        assertNull(RemotePointer().drawnPoint(Mode.HOST_ONLY, 0))
    }

    private fun report(sequence: UInt, visible: Boolean = true, inside: Boolean = true,
                       embedded: Boolean = false) = CursorState(remote.x, remote.y, visible, embedded, inside, sequence)
}
