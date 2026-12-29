package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.DisplayMode
import top.ozaoza.remoe.protocol.SessionDisplayCodec
import java.nio.ByteBuffer
import java.nio.ByteOrder

class SessionDisplayTest {
    private fun catalog(token: Int = 7, generation: Int = 2, result: Int = 0) =
        ByteBuffer.allocate(64).order(ByteOrder.LITTLE_ENDIAN).apply {
            intArrayOf(0x50534452, 0x00068001, token, 9, generation, result, 1920, 1080,
                1, 1, 9, 1920, 1080, 1, 1280, 720).forEach { putInt(it) }
        }.array()

    @Test fun viewportFollowsTheActiveTargetNotItsSizeOrListPosition() {
        val first = SessionDisplayCodec.catalog(catalog())!!
        val saved = first.currentTarget!!
        val other = saved.copy(id = saved.id + 1)
        val refreshed = first.copy(token = 8, targets = listOf(other, saved))
        assertEquals(saved, refreshed.currentTarget)
        assertNotEquals(saved, refreshed.copy(active = other.id).currentTarget)
        assertNull(refreshed.copy(active = 0).currentTarget)
        assertNotEquals(saved, first.copy(targets = listOf(saved.copy(virtual = false))).currentTarget)
    }

    @Test fun catalogMatchesHostFixtureAndChecksLengths() {
        val wire = catalog()
        val decoded = SessionDisplayCodec.catalog(wire)!!
        assertEquals(9, decoded.active)
        assertTrue(decoded.canOpenVirtual)
        assertTrue(decoded.targets.single().virtual)
        val resumed = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN).apply {
            intArrayOf(0x50534452, 0x8101, 7, 2, 0, 0).forEach { putInt(it) }
        }.array()
        assertEquals(7 to 2, SessionDisplayCodec.resumed(resumed))
        assertNull(SessionDisplayCodec.catalog(resumed))
        assertEquals(listOf(DisplayMode(1280, 720)), decoded.modes)
        assertNull(SessionDisplayCodec.catalog(wire.copyOf(63)))
        assertNull(SessionDisplayCodec.catalog(wire.copyOf(65)))
        wire[36] = 65
        assertNull(SessionDisplayCodec.catalog(wire))
        assertArrayEquals(byteArrayOf(82, 68, 83, 80, 1, 4, 0, 0, 7, 0, 0, 0, -128, 7, 0, 0, 56, 4, 0, 0, 0, 0, 0, 0),
            SessionDisplayCodec.request(SessionDisplayCodec.RESIZE_VIRTUAL, 7, 1920, 1080))
    }

    @Test fun staleResponsesCannotReleaseInputAndNewGeometryMustBePresented() {
        val state = SessionDisplayState()
        assertTrue(state.receive(SessionDisplayCodec.catalog(catalog(0, 0))!!))
        state.requested(7, SessionDisplayCodec.SELECT)
        assertTrue(state.pointerPaused)
        assertFalse(state.receive(SessionDisplayCodec.catalog(catalog(8))!!))
        assertTrue(state.receive(SessionDisplayCodec.catalog(catalog())!!))
        assertNull(state.decoded(DisplayMode(1280, 720)))
        assertEquals(2, state.decoded(DisplayMode(1920, 1080)))
        state.presented(1)
        assertTrue(state.pointerPaused)
        state.presented(2)
        assertFalse(state.pointerPaused)
        assertNull(SessionDisplayState().catalog)
    }

    @Test fun rejectedRequestReopensUnchangedInput() {
        val state = SessionDisplayState()
        state.requested(7, SessionDisplayCodec.SELECT)
        assertTrue(state.receive(SessionDisplayCodec.catalog(catalog(generation = 0, result = 2))!!))
        assertFalse(state.pointerPaused)
    }
}
