package top.ozaoza.remoe.clipboard

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.ClipboardCodec
import top.ozaoza.remoe.protocol.ClipboardText
import top.ozaoza.remoe.protocol.Protocol

class SessionClipboardTest {
    @Test
    fun historyIsOptInAndDoesNotBackfillTheLatestText() {
        val session = SessionClipboard()
        assertFalse(session.receive("before handshake"))
        session.setHistoryEnabled(true)
        session.markStreamReady()
        assertFalse(session.snapshot().historyEnabled)
        assertTrue(session.receive("first"))
        val discardedId = session.snapshot().items.single().id
        assertTrue(session.receive("second"))
        assertEquals(listOf("second"), session.values())
        assertNull(session.textForCopy(discardedId))

        session.setHistoryEnabled(true)
        assertTrue(session.snapshot().historyEnabled)
        assertEquals(emptyList<String>(), session.values())
        session.receive("third")
        session.receive("fourth")
        assertEquals(listOf("fourth", "third"), session.values())
        val savedId = session.snapshot().items.first().id
        session.setHistoryEnabled(false)
        assertFalse(session.snapshot().historyEnabled)
        assertEquals(emptyList<String>(), session.values())
        assertNull(session.textForCopy(savedId))
        session.receive("new latest")
        assertEquals(listOf("new latest"), session.values())
    }

    @Test
    fun historyLimitsUseUtf8BytesAndCountWithoutDuplicatingEntries() {
        val session = SessionClipboard(maxEntries = 2, maxBytes = 8).apply {
            markStreamReady()
            setHistoryEnabled(true)
        }
        session.receive("中") // 3 bytes
        session.receive("🌱") // 4 bytes
        session.receive("ab") // The three items total 9 bytes.
        assertEquals(listOf("ab", "🌱"), session.values())
        session.receive("🌱")
        assertEquals(listOf("🌱", "ab"), session.values())
        session.receive("c") // Still within 8 bytes, but over the count cap.
        assertEquals(listOf("c", "🌱"), session.values())
        assertFalse(session.receive("🌱🌱中"))
        assertEquals(listOf("c", "🌱"), session.values())
        assertFalse(session.receive(""))
        assertEquals(listOf("c", "🌱"), session.values())
    }

    @Test
    fun interruptAndCloseRevokeConsentAndInvalidateOldCopyTargets() {
        val session = SessionClipboard().apply {
            markStreamReady()
            setHistoryEnabled(true)
            receive("old host text")
        }
        val oldId = session.snapshot().items.single().id
        assertTrue(session.setTransportConnected(false))
        assertFalse(session.isAvailable())
        assertFalse(session.snapshot().historyEnabled)
        assertFalse(session.receive("late host text"))
        assertNull(session.textForCopy(oldId))
        assertTrue(session.setTransportConnected(true))
        assertTrue(session.isAvailable())
        assertTrue(session.values().isEmpty())
        assertTrue(session.receive("after recovery"))
        val recoveredId = session.snapshot().items.single().id
        assertNull(session.textForCopy(oldId))
        session.close()
        assertNull(session.textForCopy(recoveredId))
        assertFalse(session.setTransportConnected(true))
        assertFalse(session.receive("after close"))
    }

    @Test
    fun clipboardWireRoundTripPreservesTextAndRejectsUnrepresentablePhoneText() {
        val value = "  中文\r\n🌱  "
        val wire = ClipboardCodec.encode(ClipboardText(value, 13u))
        val session = SessionClipboard().apply { markStreamReady() }
        assertTrue(session.receive(ClipboardCodec.decode(wire).text))
        assertEquals(listOf(value), session.values())
        assertNotNull(clipboardUtf8Size(value))
        assertNull(clipboardUtf8Size("first\u0000second"))
        assertNull(clipboardUtf8Size("\uD800"))
        assertNull(clipboardUtf8Size("\uDC00"))
        assertNull(clipboardUtf8Size("\uD800a"))
        assertNull(clipboardUtf8Size(""))
        assertEquals(1 + 2 + 3 + 4, clipboardUtf8Size("\u007F\u07FF\u0800🌱"))
        assertEquals(Protocol.MAX_CLIPBOARD_TEXT_SIZE, clipboardUtf8Size("🌱".repeat(262_144)))
        assertNull(clipboardUtf8Size("🌱".repeat(262_145)))
        assertTrue(session.receive(ClipboardCodec.decode(ClipboardCodec.encode(ClipboardText("", 14u))).text))
        assertTrue(session.values().isEmpty())
    }

    private fun SessionClipboard.values() = snapshot().items.map { textForCopy(it.id) }
}
