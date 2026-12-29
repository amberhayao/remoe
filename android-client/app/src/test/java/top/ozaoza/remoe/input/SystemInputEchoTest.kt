package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Tests for the invisible keep-alive character that makes the IME's Backspace work past empty.
 *
 * ## Why this needs pinning down
 *
 * The failure is subtle: an empty [android.widget.EditText] produces no text edit, and the mirror
 * diff therefore has nothing to send. The desktop then appears to ignore Backspace even though its
 * own field is full of text. The fix is a sentinel character, but it must never reach the wire, and
 * deleting it must produce exactly **one** backspace — not zero (the reported bug) and not two (which
 * would eat one extra character on the PC for every press).
 */
class SystemInputEchoTest {

    private fun reconcile(
        previousVisibleText: String,
        previousWasKeepAlive: Boolean,
        fieldText: String,
    ) = SystemInputEcho.reconcile(previousVisibleText, previousWasKeepAlive, fieldText)

    @Test
    fun sentinelIsInvisibleAndNeverPartOfTheWireText() {
        val edit = reconcile("", true, SystemInputEcho.SENTINEL + "a")
        assertEquals("a", edit.text)
        assertEquals(0, edit.delta.backspaces)
        assertEquals("a", edit.delta.text)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun backspaceOnAnEmptyBoxBecomesExactlyOneDelete() {
        val edit = reconcile("", true, "")
        assertEquals(1, edit.delta.backspaces)
        assertEquals("", edit.delta.text)
        assertTrue(edit.backspacePastEmpty)
    }

    @Test
    fun everyFurtherBackspaceOnAnEmptyBoxStillDeletes() {
        // The caller restores the sentinel after each press, so the next press starts from the same
        // state. Three presses must be three deletes, not one and then silence.
        repeat(3) {
            val edit = reconcile("", true, "")
            assertEquals(1, edit.delta.backspaces)
            assertTrue(edit.backspacePastEmpty)
        }
    }

    @Test
    fun deletingTheLastVisibleCharacterIsNotADeletePastEmpty() {
        // "a" -> sentinel is still an ordinary one-character deletion; it must not be counted twice.
        val edit = reconcile("a", false, SystemInputEcho.SENTINEL)
        assertEquals("", edit.text)
        assertEquals(1, edit.delta.backspaces)
        assertEquals("", edit.delta.text)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun typingAfterAnEmptyBoxSendsOnlyTheNewText() {
        for (typed in listOf("n", "你", "a b")) {
            val edit = reconcile("", true, SystemInputEcho.SENTINEL + typed)
            assertEquals(typed, edit.text)
            assertEquals(0, edit.delta.backspaces)
            assertEquals(typed, edit.delta.text)
        }
    }

    @Test
    fun anImeThatReplacesTheSentinelDoesNotProduceADelete() {
        // Some IMEs replace the whole editor contents instead of inserting at the cursor. Deleting an
        // implementation detail must not reach the desktop as a real Backspace.
        val edit = reconcile("", true, "你")
        assertEquals("你", edit.text)
        assertEquals(0, edit.delta.backspaces)
        assertEquals("你", edit.delta.text)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun unchangedSentinelIsNoOp() {
        val edit = reconcile("", true, SystemInputEcho.SENTINEL)
        assertTrue(edit.delta.isEmpty)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun emptyFieldWithoutSentinelIsNoOp() {
        // Before the panel is opened there is no sentinel; clearing an already-empty field must not
        // invent a backspace.
        val edit = reconcile("", false, "")
        assertTrue(edit.delta.isEmpty)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun clearingVisibleTextDeletesEveryVisibleCharacter() {
        val edit = reconcile("hello", false, SystemInputEcho.SENTINEL)
        assertEquals(5, edit.delta.backspaces)
        assertEquals("", edit.delta.text)
        assertFalse(edit.backspacePastEmpty)
    }

    @Test
    fun onlyASentinelOnlyFieldCountsAsKeepAlive() {
        assertTrue(SystemInputEcho.isKeepAlive(SystemInputEcho.SENTINEL))
        assertFalse(SystemInputEcho.isKeepAlive(""))
        assertFalse(SystemInputEcho.isKeepAlive(SystemInputEcho.SENTINEL + "a"))
        assertFalse(SystemInputEcho.isKeepAlive("a"))
    }

    @Test
    fun fieldTextAddsTheSentinelOnlyWhenThereIsNoVisibleText() {
        assertEquals(SystemInputEcho.SENTINEL, SystemInputEcho.fieldText(""))
        assertEquals("hello", SystemInputEcho.fieldText("hello"))
    }
}
