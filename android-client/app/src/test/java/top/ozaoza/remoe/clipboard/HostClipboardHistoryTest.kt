package top.ozaoza.remoe.clipboard

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class HostClipboardHistoryTest {
    private fun unhex(value: String) = value.chunked(2).map { it.toInt(16).toByte() }.toByteArray()

    // The C++ test checks its encoder against this same sample.
    private val golden = unhex("434c5048010000002f0000000000000000000000020000000a0000000807060504030201e4b8ade69687f09f98800500000001000000000000006669727374")

    @Test fun matchingOptInIsRequiredBeforeAcceptingTheCrossLanguageSample() {
        val history = HostClipboardHistory()
        assertFalse(history.receive(golden))
        assertTrue(history.subscribe {
            assertArrayEquals(unhex("434c48510100000001000000"), it)
            true
        })
        assertTrue(history.receive(golden))
        assertEquals(HostClipboardHistory.State.AVAILABLE, history.snapshot().state)
        assertEquals(listOf("中文😀", "first"), history.snapshot().entries.map { it.text })
        assertEquals(0x0102030405060708L, history.snapshot().entries.first().timestampMs)
        val oldEntry = history.snapshot().entries.first()
        assertEquals(1, history.clear())
        assertFalse(history.isCurrent(oldEntry))
        assertTrue(history.snapshot().entries.isEmpty())
        assertTrue(history.subscribe { true })
        assertFalse(history.receive(golden))
        assertEquals(HostClipboardHistory.State.WAITING, history.snapshot().state)
        assertArrayEquals(unhex("434c48510100000000000000"), HostClipboardHistory.request(1, false))
    }

    @Test fun fragmentedSnapshotsAreCommittedOnlyAfterCompletion() {
        val history = HostClipboardHistory()
        assertTrue(history.subscribe { true })
        val payload = golden.copyOfRange(16, golden.size)
        val first = chunk(payload, 0, 17)
        val last = chunk(payload, 17, payload.size)
        assertFalse(history.receive(first))
        assertTrue(history.snapshot().entries.isEmpty())
        assertTrue(history.receive(last))
        assertEquals("中文😀", history.snapshot().entries.first().text)
        assertFalse(history.receive(first))
        history.clear()
        assertFalse(history.receive(last))
        assertTrue(history.snapshot().entries.isEmpty())
    }

    @Test fun malformedMessagesCannotPublishHistory() {
        val replacements = listOf(8 to 0, 12 to 1, 20 to 51, 24 to 0, 36 to 0xff)
        for ((offset, value) in replacements) {
            val history = HostClipboardHistory()
            assertTrue(history.subscribe { true })
            val invalid = golden.copyOf().apply { this[offset] = value.toByte() }
            assertTrue(history.receive(invalid))
            assertEquals("offset $offset", HostClipboardHistory.State.FAILED, history.snapshot().state)
            assertTrue(history.snapshot().entries.isEmpty())
        }
        val history = HostClipboardHistory()
        assertFalse(history.subscribe { false })
        assertFalse(history.receive(golden))
        assertTrue(history.subscribe { true })
        assertTrue(history.receive(golden.copyOf().apply { this[4] = 2 }))
        assertEquals(HostClipboardHistory.State.AVAILABLE, history.snapshot().state)
    }

    private fun chunk(payload: ByteArray, from: Int, to: Int): ByteArray = ByteBuffer
        .allocate(16 + to - from).order(ByteOrder.LITTLE_ENDIAN)
        .putInt(HostClipboardHistory.CHUNK_MAGIC).putInt(1).putInt(payload.size).putInt(from)
        .put(payload, from, to - from).array()
}
