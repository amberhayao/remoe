package top.ozaoza.remoe.input

import android.app.Activity
import android.app.Application
import android.view.KeyEvent
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteKeyboardViewTest {
    private val activityController = Robolectric.buildActivity(Activity::class.java)
    private val sent = mutableListOf<String>()
    private val keys = mutableListOf<Int>()
    private val events = mutableListOf<String>()
    private lateinit var view: RemoteKeyboardView
    private lateinit var connection: InputConnection

    @Before
    fun setUp() {
        val activity = activityController.setup().visible().get()
        view = RemoteKeyboardView(activity).apply {
            sendText = { sent += it; events.add("text:$it") }
            tapKey = { keys += it; events.add("tap:$it") }
            sendKey = { keys += it.keyCode; events.add("key:${it.keyCode}:${it.action}") }
        }
        activity.setContentView(view)
        assertTrue(view.requestFocus())
        connection = requireNotNull(view.onCreateInputConnection(EditorInfo()))
    }

    @After
    fun tearDown() { activityController.pause().stop().destroy() }

    @Test
    fun chineseCompositionAndEmojiAreCommittedExactlyOnce() {
        connection.setComposingText("n", 1)
        connection.setComposingText("ni", 1)
        assertTrue(sent.isEmpty())
        assertTrue(connection.commitText("你🚀", 1))
        connection.finishComposingText()
        assertEquals(listOf("你🚀"), sent)
        assertEquals("", connection.getTextBeforeCursor(20, 0).toString())
    }

    @Test
    fun finishingCompositionCommitsAndLocalBackspaceDoesNotDeleteRemoteText() {
        connection.setComposingText("你好🚀", 1)
        connection.deleteSurroundingTextInCodePoints(1, 0)
        connection.finishComposingText()
        assertEquals(listOf("你好"), sent)
        assertTrue(keys.isEmpty())
        connection.deleteSurroundingText(2, 1)
        assertEquals(listOf(KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_FORWARD_DEL), keys)
    }

    @Test
    fun editorEnterCommitsCompositionBeforeSendingEnter() {
        connection.setComposingText("hello", 1)
        assertTrue(connection.performEditorAction(EditorInfo.IME_ACTION_DONE))
        assertEquals(listOf("hello"), sent)
        assertEquals(listOf(KeyEvent.KEYCODE_ENTER), keys)
    }

    @Test
    fun utf16BackspaceAlsoPreservesEmojiBoundaries() {
        connection.setComposingText("a🚀", 1)
        connection.deleteSurroundingText(1, 0)
        connection.finishComposingText()
        assertEquals(listOf("a"), sent)
        assertTrue(keys.isEmpty())
    }

    @Test
    fun hardwareKeysCanBypassLocalIme() {
        val event = KeyEvent(1, 1, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_A, 0, 0, 2, 30)
        assertTrue(view.dispatchKeyEventPreIme(event))
        assertEquals(listOf(KeyEvent.KEYCODE_A), keys)
        assertTrue(sent.isEmpty())
    }

    @Test
    fun replacedOrCancelledConnectionsCannotTypeStaleText() {
        connection.setComposingText("stale", 1)
        val replacement = requireNotNull(view.onCreateInputConnection(EditorInfo()))
        assertFalse(connection.commitText("old", 1))
        replacement.commitText("new", 1)
        replacement.setComposingText("discard", 1)
        view.discardComposition()
        assertFalse(replacement.finishComposingText())
        assertFalse(replacement.sendKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ENTER)))
        assertEquals(listOf("new"), sent)
        assertTrue(keys.isEmpty())
    }

    @Test
    fun nestedBatchOnlySendsTheFinalRevisionOnce() {
        assertTrue(connection.beginBatchEdit())
        assertTrue(connection.commitText("a🚀", 1))
        assertTrue(connection.beginBatchEdit())
        assertTrue(connection.deleteSurroundingText(1, 0))
        assertTrue(connection.commitText("好", 1))
        assertTrue(connection.finishComposingText())
        assertTrue(connection.endBatchEdit())
        assertTrue(events.isEmpty())
        assertFalse(connection.endBatchEdit())
        assertTrue(connection.finishComposingText())
        assertEquals(listOf("text:a好"), events)
    }

    @Test
    fun committedPrefixIsSentButUnfinishedCompositionStaysLocal() {
        connection.beginBatchEdit()
        connection.commitText("a", 1)
        connection.setComposingText("n", 1)
        connection.endBatchEdit()
        assertEquals(listOf("text:a"), events)
        assertEquals("n", connection.getTextBeforeCursor(10, 0).toString())
        connection.commitText("你", 1)
        assertEquals(listOf("text:a", "text:你"), events)
    }

    @Test
    fun explicitDeleteAfterSendStillPrecedesReplacement() {
        assertTrue(connection.commitText("cat", 1))
        assertEquals("", connection.getTextBeforeCursor(10, 0).toString())
        connection.beginBatchEdit()
        assertTrue(connection.deleteSurroundingText(1, 0))
        assertTrue(connection.commitText("r", 1))
        connection.endBatchEdit()
        assertEquals(listOf("text:cat", "tap:${KeyEvent.KEYCODE_DEL}", "text:r"), events)
    }

    @Test
    fun localDeleteNeverSpillsAcrossAnUnknownRemoteBoundary() {
        connection.beginBatchEdit()
        connection.commitText("👩‍💻", 1)
        assertTrue(connection.deleteSurroundingTextInCodePoints(4, 1))
        assertTrue(connection.deleteSurroundingText(1, 0))
        connection.commitText("x", 1)
        connection.endBatchEdit()
        assertEquals(listOf("text:x"), events)
    }

    @Test
    fun localDeleteKeyAlsoConsumesRepeatsAndMatchingUpAfterBufferEmpties() {
        val del = KeyEvent.KEYCODE_DEL
        connection.setComposingText("🚀", 1)
        assertTrue(connection.sendKeyEvent(KeyEvent(1, 1, KeyEvent.ACTION_DOWN, del, 0)))
        assertTrue(connection.sendKeyEvent(KeyEvent(1, 2, KeyEvent.ACTION_DOWN, del, 1)))
        assertTrue(connection.sendKeyEvent(KeyEvent(1, 3, KeyEvent.ACTION_UP, del, 0)))
        assertTrue(events.isEmpty())
        assertTrue(connection.sendKeyEvent(KeyEvent(4, 4, KeyEvent.ACTION_DOWN, del, 0)))
        assertTrue(connection.sendKeyEvent(KeyEvent(4, 5, KeyEvent.ACTION_UP, del, 0)))
        assertEquals(listOf("key:$del:${KeyEvent.ACTION_DOWN}", "key:$del:${KeyEvent.ACTION_UP}"), events)
    }

    @Test
    fun remoteHeldDeleteKeepsItsKeyUpWithoutFlushingNewLocalComposition() {
        val del = KeyEvent.KEYCODE_DEL
        connection.sendKeyEvent(KeyEvent(1, 1, KeyEvent.ACTION_DOWN, del, 0))
        connection.setComposingText("local", 1)
        connection.sendKeyEvent(KeyEvent(1, 2, KeyEvent.ACTION_DOWN, del, 1))
        connection.sendKeyEvent(KeyEvent(1, 3, KeyEvent.ACTION_UP, del, 0))
        assertEquals("local", connection.getTextBeforeCursor(10, 0).toString())
        assertEquals(listOf(
            "key:$del:${KeyEvent.ACTION_DOWN}",
            "key:$del:${KeyEvent.ACTION_DOWN}",
            "key:$del:${KeyEvent.ACTION_UP}",
        ), events)
    }

    @Test
    fun explicitRangeReplacementOnlyAddressesUnsentLocalText() {
        connection.beginBatchEdit()
        connection.commitText("a🚀", 1)
        assertFalse(connection.replaceText(1, 2, "?", 1, null))
        assertTrue(connection.replaceText(1, 3, "好", 1, null))
        connection.endBatchEdit()
        assertFalse(connection.replaceText(1, 2, "?", 1, null))
        assertEquals(listOf("text:a好"), events)
    }

    @Test
    fun transportFailureIsConsumedAndNotRetriedByFinish() {
        view.sendText = { events.add("failed:$it"); false }
        assertTrue(connection.commitText("sent-or-partially-sent", 1))
        assertTrue(connection.finishComposingText())
        view.sendText = { events.add("text:$it") }
        assertTrue(connection.commitText("new", 1))
        assertEquals(listOf("failed:sent-or-partially-sent", "text:new"), events)
    }

    @Test
    fun failedExplicitDeleteStopsTheSequenceAndItsDependentBatchCommit() {
        var attempts = 0
        view.tapKey = { key -> events.add("tap:$key"); ++attempts < 2 }
        connection.beginBatchEdit()
        assertTrue(connection.deleteSurroundingText(3, 1))
        assertTrue(connection.commitText("skip", 1))
        connection.endBatchEdit()
        assertTrue(connection.finishComposingText())
        assertTrue(connection.commitText("new", 1))
        val tap = "tap:${KeyEvent.KEYCODE_DEL}"
        assertEquals(listOf(tap, tap, "text:new"), events)
    }

    @Test
    fun editorActionCannotOvertakePendingTextOrFollowAFailedSend() {
        connection.beginBatchEdit()
        connection.commitText("ready", 1)
        assertTrue(connection.performEditorAction(EditorInfo.IME_ACTION_DONE))
        connection.endBatchEdit()
        assertEquals(listOf("text:ready", "tap:${KeyEvent.KEYCODE_ENTER}"), events)
        view.sendText = { events.add("failed:$it"); false }
        connection.beginBatchEdit()
        connection.commitText("unsafe", 1)
        assertTrue(connection.performEditorAction(EditorInfo.IME_ACTION_DONE))
        assertTrue(connection.performEditorAction(EditorInfo.IME_ACTION_DONE))
        connection.endBatchEdit()
        assertEquals(listOf("text:ready", "tap:${KeyEvent.KEYCODE_ENTER}", "failed:unsafe"), events)
    }

    @Test
    fun oldBatchCannotFlushAfterFocusLossOrConnectionReplacement() {
        connection.beginBatchEdit()
        connection.commitText("old", 1)
        view.clearFocus()
        assertTrue(view.requestFocus())
        assertFalse(connection.endBatchEdit())
        assertFalse(connection.commitText("stale", 1))
        val replacement = requireNotNull(view.onCreateInputConnection(EditorInfo()))
        replacement.beginBatchEdit()
        replacement.commitText("new", 1)
        connection.closeConnection()
        assertFalse(connection.replaceText(0, 0, "old", 1, null))
        replacement.endBatchEdit()
        assertEquals(listOf("text:new"), events)
    }

    private fun enableMirror() {
        var sequence = 0u
        view.mirrorEnabled = { true }
        view.sendTextEdit = { deletes, text, base ->
            events += "edit:$base:$deletes:$text"
            ++sequence
        }
    }

    @Test
    fun mirrorRetainsImeTextAndRewritesTheTailOncePerOuterBatch() {
        enableMirror()
        assertTrue(connection.setComposingText("n", 1))
        assertTrue(connection.beginBatchEdit())
        assertTrue(connection.setComposingText("ni", 1))
        assertTrue(connection.setComposingText("nin", 1))
        assertFalse(connection.endBatchEdit())
        assertTrue(connection.commitText("您🚀", 1))
        assertTrue(connection.finishComposingText())
        assertEquals("您🚀", connection.getTextBeforeCursor(10, 0).toString())
        assertTrue(connection.replaceText(1, 3, "🌍", 1, null))
        assertEquals(listOf("edit:0:0:n", "edit:1:0:in", "edit:2:3:您🚀", "edit:3:1:🌍"), events)
    }

    @Test
    fun mirrorTrimsOnlySentHistoryAndAnEmptyEditorCanStillBackspace() {
        enableMirror()
        val long = "你".repeat(3000) + "🚀"
        connection.commitText(long, 1)
        assertEquals(listOf("edit:0:0:$long"), events)
        val retained = connection.getTextBeforeCursor(3005, 0).toString()
        assertEquals(2048, retained.length)
        assertTrue(retained.endsWith("🚀"))
        assertTrue(connection.replaceText(0, retained.length, "", 1, null))
        assertTrue(connection.deleteSurroundingText(1, 0))
        assertEquals(listOf("edit:0:0:$long", "edit:1:2047:", "tap:${KeyEvent.KEYCODE_DEL}"), events)
    }

    @Test
    fun mirrorHandlesWholeGraphemesInsteadOfDeletingUtf16Units() {
        assertEquals(TextMirrorDelta.Edit(1, "e" + 0x0301.toChar()),
            TextMirrorDelta.between("请e", "请e" + 0x0301.toChar()))
        assertEquals(TextMirrorDelta.Edit(1, "👩‍🔬"), TextMirrorDelta.between("请👩‍💻", "请👩‍🔬"))
        assertEquals(TextMirrorDelta.Edit(1, "🌍"), TextMirrorDelta.between("请🚀", "请🌍"))
    }

    @Test
    fun mirrorFailureRetiresOldImeAndNeverReplaysItsComposition() {
        enableMirror()
        connection.setComposingText("already-queued", 1)
        view.sendTextEdit = { deletes, text, base -> events.add("failed:$base:$deletes:$text"); null }
        assertTrue(connection.commitText("失败", 1))
        assertFalse(connection.finishComposingText())
        assertFalse(connection.deleteSurroundingText(1, 0))
        val next = requireNotNull(view.onCreateInputConnection(EditorInfo()))
        view.sendTextEdit = { deletes, text, base -> events += "fresh:$base:$deletes:$text"; 8u }
        assertTrue(next.commitText("新", 1))
        assertEquals(listOf("edit:0:0:already-queued", "failed:1:14:失败", "fresh:0:0:新"), events)
    }

    @Test
    fun remoteActionClearsMirrorAndModeCanReturnToBatch() {
        enableMirror()
        connection.commitText("中", 1)
        view.breakTextMirror()
        connection.commitText("文", 1)
        view.mirrorEnabled = { false }
        view.discardComposition()
        assertFalse(connection.commitText("stale", 1))
        val next = requireNotNull(view.onCreateInputConnection(EditorInfo()))
        next.setComposingText("n", 1)
        next.commitText("你", 1)
        assertEquals(listOf("edit:0:0:中", "edit:0:0:文", "text:你"), events)
    }

    @Test
    fun changingRemoteTargetRetiresPendingImeCallbacks() {
        enableMirror()
        assertTrue(connection.setComposingText("old", 1))
        view.breakTextMirror()
        assertFalse(connection.commitText("old", 1))
        assertFalse(connection.finishComposingText())
        val replacement = requireNotNull(view.onCreateInputConnection(EditorInfo()))
        assertTrue(replacement.commitText("新", 1))
        assertEquals(listOf("edit:0:0:old", "edit:0:0:新"), events)
    }

    @Test
    fun newlineAndTabEndTheMirrorInsteadOfAllowingBackspacesAcrossFields() {
        enableMirror()
        val text = "中" + 13.toChar() + 10.toChar() + 9.toChar()
        connection.commitText(text, 1)
        assertEquals("", connection.getTextBeforeCursor(20, 0).toString())
        connection.commitText("文", 1)
        assertEquals(listOf("edit:0:0:$text", "edit:0:0:文"), events)
    }
}
