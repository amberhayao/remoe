package top.ozaoza.remoe.binding

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * The rule both scan paths share: from a list of decoded codes, which one is the invite?
 *
 * Camera and picture scans must agree here. If they drift apart, the symptom is the worst kind —
 * "the same QR works one way and not the other" — so the rule is pinned down by tests instead of
 * living in two copies inside the activity.
 */
class QrPayloadTest {

    private val isInvite = { raw: String -> raw.startsWith("remoe://") }

    @Test
    fun takesTheFirstUsableCode() {
        assertEquals("remoe://a", QrPayload.firstUsable(listOf("remoe://a", "remoe://b"), isInvite))
    }

    @Test
    fun skipsUnrelatedCodesAndKeepsLooking() {
        // A screenshot often contains more than the QR: a URL in a browser bar decodes too.
        assertEquals(
            "remoe://invite",
            QrPayload.firstUsable(listOf("https://example.com", "remoe://invite"), isInvite),
        )
    }

    @Test
    fun skipsCodesWithoutText() {
        assertEquals("remoe://invite", QrPayload.firstUsable(listOf(null, "  ", "remoe://invite"), isInvite))
    }

    @Test
    fun returnsNullWhenNothingIsUsable() {
        assertNull(QrPayload.firstUsable(listOf("https://example.com", "hello"), isInvite))
        assertNull(QrPayload.firstUsable(emptyList(), isInvite))
    }
}
