package top.ozaoza.remoe.clipboard

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ClipboardPanelTest {
    @Test
    fun readingAndCopyingRequireExplicitActionsAndPrivateTextNeverSends() {
        val phone = FakePhoneClipboard()
        val sent = mutableListOf<String>()
        val session = SessionClipboard().apply { markStreamReady() }
        val actions = ClipboardPanelActions(session, phone) { sent += it; true }
        assertFalse(actions.snapshot().historyEnabled)
        session.receive("previous remote text")
        val staleId = actions.snapshot().items.single().id
        session.receive("latest remote text")
        val item = actions.snapshot().items.single()
        assertEquals("latest remote text", item.preview)
        assertEquals(0, phone.descriptionReads)
        assertEquals(0, phone.contentReads)
        assertTrue(phone.copied.isEmpty())
        assertTrue(sent.isEmpty())

        phone.primary = PhoneClipboard.PrimaryClip(false, "phone text")
        actions.sendPhoneText()
        assertEquals(listOf("phone text"), sent)

        phone.descriptionSensitive = true
        actions.sendPhoneText()
        assertEquals(1, phone.contentReads)
        phone.descriptionSensitive = false
        phone.primary = PhoneClipboard.PrimaryClip(true, "changed to private")
        actions.sendPhoneText()
        phone.primary = PhoneClipboard.PrimaryClip(false, null)
        actions.sendPhoneText()
        phone.primary = PhoneClipboard.PrimaryClip(false, "")
        actions.sendPhoneText()
        assertEquals(4, phone.contentReads)
        assertEquals(listOf("phone text"), sent)

        actions.copyToPhone(staleId)
        assertTrue(phone.copied.isEmpty())
        actions.copyToPhone(item.id)
        assertEquals(listOf("latest remote text"), phone.copied)
        assertEquals(listOf("phone text"), sent)
    }

    @Test
    fun historyOptInAndDisconnectDoNotReadOrCopyPhoneClipboard() {
        val phone = FakePhoneClipboard()
        val session = SessionClipboard().apply { markStreamReady() }
        val actions = ClipboardPanelActions(session, phone) { error("Unexpected outbound clipboard text") }
        session.receive("not retained")
        actions.toggleHistory()
        assertTrue(actions.snapshot().historyEnabled)
        assertTrue(actions.snapshot().items.isEmpty())
        session.receive("older")
        session.receive("newer")
        val items = actions.snapshot().items
        assertEquals(listOf("newer", "older"), items.map { it.preview })
        actions.toggleHistory()
        assertFalse(actions.snapshot().historyEnabled)
        assertTrue(actions.snapshot().items.isEmpty())
        actions.copyToPhone(items.last().id)

        session.receive("before disconnect")
        val lastId = actions.snapshot().items.single().id
        session.close()
        assertFalse(actions.snapshot().available)
        actions.copyToPhone(lastId)
        actions.sendPhoneText()
        assertEquals(0, phone.descriptionReads)
        assertEquals(0, phone.contentReads)
        assertTrue(phone.copied.isEmpty())
    }

    private class FakePhoneClipboard : PhoneClipboard {
        var descriptionSensitive = false
        var primary: PhoneClipboard.PrimaryClip? = null
        var descriptionReads = 0
        var contentReads = 0
        val copied = mutableListOf<String>()

        override fun isPrimarySensitive(): Boolean {
            descriptionReads++
            return descriptionSensitive
        }

        override fun readPrimary(): PhoneClipboard.PrimaryClip? {
            contentReads++
            return primary
        }

        override fun copySensitiveText(text: String): Boolean {
            copied += text
            return true
        }
    }
}
