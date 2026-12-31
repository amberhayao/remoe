package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Tests for the mirror diff that decides what a keystroke sends to the desktop.
 *
 * ## Why this is the piece worth testing
 *
 * Typing failed three rounds in a row, and each time the fault was in *what the client decided to
 * send*, not in the protocol — the wire format was verifiably correct throughout. The decision is
 * made entirely by [TextMirrorDelta.diff], and it has to hold for edits that are not simple appends:
 * an IME walks the field through its own intermediate states, and the diff has to converge on the
 * right final text anyway.
 *
 * These cases are the specification. The most important one is [pinyinCommitReplacesItsBuffer]:
 * that is exactly the edit a CJK keyboard produces, and the case an append-only diff silently
 * swallows.
 */
class TextMirrorDeltaTest {

    private fun delta(previous: String, current: String) = TextMirrorDelta.diff(previous, current)

    @Test
    fun typingACharacterInsertsItAndDeletesNothing() {
        val d = delta("", "a")
        assertEquals(0, d.backspaces)
        assertEquals("a", d.text)
        assertFalse(d.isEmpty)
    }

    @Test
    fun typingSeveralCharactersSendsOnlyTheNewTail() {
        // The prefix must not be re-sent, or the desktop would duplicate text the user never touched.
        val d = delta("hell", "hello")
        assertEquals(0, d.backspaces)
        assertEquals("o", d.text)
    }

    @Test
    fun backspaceBecomesADeleteAndTypesNothing() {
        // This is what makes the IME's own delete key work against the desktop.
        val d = delta("hello", "hell")
        assertEquals(1, d.backspaces)
        assertEquals("", d.text)
    }

    @Test
    fun clearingTheFieldDeletesEverything() {
        val d = delta("hello", "")
        assertEquals(5, d.backspaces)
        assertEquals("", d.text)
    }

    @Test
    fun anEqualStringProducesNothingToDo() {
        // Must be a no-op, or every layout pass would re-send the whole field.
        val d = delta("hello", "hello")
        assertTrue(d.isEmpty)
        assertEquals(0, d.backspaces)
        assertEquals("", d.text)
    }

    @Test
    fun editingInTheMiddleRewritesOnlyTheTail() {
        // "abc" -> "axc": the desktop is brought to "a", then given "xc". Net result is the same text
        // as an in-place edit, which is all the user can observe.
        val d = delta("abc", "axc")
        assertEquals(2, d.backspaces)
        assertEquals("xc", d.text)
    }

    @Test
    fun pastingOverASelectionRewritesOnlyTheTail() {
        // "hello world" -> "hello there": the shared prefix is "hello ", so the desktop drops the five
        // characters after it and receives "there".
        val d = delta("hello world", "hello there")
        assertEquals(5, d.backspaces)
        assertEquals("there", d.text)
    }

    /**
     * The case that matters most: a pinyin session leaves its romanisation in the field and then
     * commits, collapsing `nin` into 您. The diff has to read that as "delete 3, type 您".
     *
     * An append-only diff (report just the new tail) sees no new tail and sends nothing at all — the
     * exact failure that made CJK typing look dead while the protocol was provably fine.
     */
    @Test
    fun pinyinCommitReplacesItsBuffer() {
        val d = delta("nin", "您")
        assertEquals(3, d.backspaces)
        assertEquals("您", d.text)
    }

    @Test
    fun anAsciiCommitReplacesItsBufferToo() {
        // Some IMEs replace the whole composing region with a very different string (autocorrect,
        // emoji substitution); the same rule has to hold.
        val d = delta("teh", "the")
        assertEquals(2, d.backspaces)
        assertEquals("he", d.text)
    }

    @Test
    fun multiCharacterCjkCommitArrivesIntact() {
        val d = delta("", "你好")
        assertEquals(0, d.backspaces)
        assertEquals("你好", d.text)
    }

    /**
     * Astral characters are two UTF-16 code units on both sides, so the cut never lands inside a
     * surrogate pair unless it did so for the other string as well.
     */
    @Test
    fun astralCharactersSurviveTheCut() {
        val d = delta("a😀", "a😀b")
        assertEquals(0, d.backspaces)
        assertEquals("b", d.text)

        val back = delta("a😀b", "a😀")
        assertEquals(1, back.backspaces)
        assertEquals("", back.text)
    }

    /**
     * A sequence of edits must converge: applying each delta to a simulated desktop field has to end
     * up with exactly the text the user sees, for the whole pinyin walk.
     */
    @Test
    fun aPinyinWalkConvergesOnTheDesktopSide() {
        var remote = ""
        var previous = ""
        // The field as the IME walks it: composing "n" -> "ni" -> "nin", then committing 您.
        for (next in listOf("n", "ni", "nin", "您")) {
            val d = TextMirrorDelta.diff(previous, next)
            remote = remote.dropLast(d.backspaces) + d.text
            previous = next
        }
        assertEquals("您", remote)
    }

    @Test
    fun aWholeSentenceConvergesCharacterByCharacter() {
        var remote = ""
        var previous = ""
        for (next in listOf("h", "he", "hel", "hell", "hello", "hell", "hello world")) {
            val d = TextMirrorDelta.diff(previous, next)
            remote = remote.dropLast(d.backspaces) + d.text
            previous = next
        }
        assertEquals("hello world", remote)
    }
}
