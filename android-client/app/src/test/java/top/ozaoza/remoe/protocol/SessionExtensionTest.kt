package top.ozaoza.remoe.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class SessionExtensionTest {
    private val video = "m=video 9 UDP/TLS/RTP/SAVPF 96"
    private val text = SessionExtension.TEXT_EDITS
    private val history = SessionExtension.CLIPBOARD_HISTORY
    private val displays = SessionExtension.DISPLAYS

    @Test fun offerIsIdempotentAndDoesNotTouchMediaOrStatus() {
        for (eol in listOf("\r\n", "\n")) {
            val session = "v=0${eol}a=x-remoe-stream-status:12$eol"
            val media = "$video${eol}a=x-remoe-clipboard-history:1$eol"
            val enabled = setOf(text, displays)
            val offer = SessionExtension.offer(session + media, enabled)
            assertEquals(session + "a=x-remoe-text-edits:1${eol}a=x-remoe-displays:1$eol" + media, offer)
            assertEquals(offer, SessionExtension.offer(offer, enabled))
            assertEquals(enabled, SessionExtension.advertised(offer))
            assertTrue(StreamStatusCodec.isAdvertised(offer))
        }
    }

    @Test fun duplicateAndWrongVersionsAreNotAgreement() {
        val answer = listOf("v=0", "a=x-remoe-text-edits:1", "a=x-remoe-text-edits:2",
            "a=x-remoe-displays:1", "a=x-remoe-displays:1", "a=x-remoe-clipboard-history:1", video)
        assertEquals(setOf(history), SessionExtension.advertised(answer.joinToString("\n")))
        assertTrue(SessionExtension.advertised("a=x-remoe-clipboard-history:10\n$video").isEmpty())
    }

    @Test fun fileFlagRequiresIndependentAgreementAndSessionOptIn() {
        val file = SessionExtension.FILE_CLIPBOARD
        val base = "v=0\n$video\n"
        val confirm = "v=0\na=x-remoe-file-clipboard:1\n$video\n"
        val offer = SessionExtension.offer(base, setOf(file))
        assertEquals(confirm, offer)
        assertEquals(setOf(file), SessionExtension.advertised(offer))
        val flags = Protocol.CLIENT_FLAG_CLIPBOARD_TEXT or Protocol.CLIENT_FLAG_TEXT_INPUT
        val config = ClientConfig(flags = flags or 32) // Clear even a preexisting file bit on fallback.
        for ((answer, allowed, expected) in listOf(
            Triple(base, true, flags),
            Triple(confirm, false, flags),
            Triple(confirm, true, flags or 32),
            Triple("$base" + "a=x-remoe-file-clipboard:1\n", true, flags),
            Triple(confirm.replace(":1", ":2"), true, flags),
        )) {
            val agreed = SessionExtension.advertised(offer).intersect(SessionExtension.advertised(answer))
            val encoded = ClientConfigCodec.encode(config.withFileClipboard(allowed, file in agreed))
            assertEquals(expected, ClientConfigCodec.decode(encoded).flags)
        }
    }

    @Test fun legacyAndUnsolicitedFlagsDoNotEnableExtensions() {
        val legacy = "v=0\na=x-remoe-stream-status:12\na=x-remoe-paired:12\n$video"
        assertTrue(SessionExtension.advertised(legacy).isEmpty())
        assertEquals(legacy, SessionExtension.offer(legacy, emptySet()))
        val offered = SessionExtension.advertised(SessionExtension.offer(legacy, setOf(history, text)))
        val answer = SessionExtension.advertised(SessionExtension.offer(legacy, setOf(history, displays)))
        assertEquals(setOf(history), offered.intersect(answer))
        assertEquals("v=0\n", SessionExtension.offer("v=0\n", setOf(displays)))
    }
}
