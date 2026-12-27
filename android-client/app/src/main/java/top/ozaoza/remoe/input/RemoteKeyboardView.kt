package top.ozaoza.remoe.input

import android.content.Context
import android.graphics.Rect
import android.text.Editable
import android.text.InputType
import android.text.Selection
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import android.view.inputmethod.TextAttribute

// Only unsent text belongs to this editor. A batch may revise it before it goes
// to the host; sent text is never treated as a local mirror of the remote editor.
class RemoteKeyboardView(context: Context) : View(context) {
    var sendText: (String) -> Boolean = { false }
    var sendKey: (KeyEvent) -> Boolean = { false }
    var tapKey: (Int) -> Boolean = { false }
    private var connection: RemoteConnection? = null
    private var generation = 0

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        importantForAutofill = IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
        contentDescription = "远程键盘输入"
    }

    override fun onCheckIsTextEditor(): Boolean = isFocusable

    override fun dispatchKeyEventPreIme(event: KeyEvent): Boolean {
        if (event.deviceId != KeyCharacterMap.VIRTUAL_KEYBOARD &&
            event.flags and KeyEvent.FLAG_SOFT_KEYBOARD == 0 && sendKey(event)
        ) return true
        return super.dispatchKeyEventPreIme(event)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        sendKey(event) || super.onKeyDown(keyCode, event)

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        sendKey(event) || super.onKeyUp(keyCode, event)

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection? {
        if (!isFocusable) return null
        discardComposition()
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING or EditorInfo.IME_ACTION_NONE
        outAttrs.initialSelStart = 0
        outAttrs.initialSelEnd = 0
        return RemoteConnection(generation).also { connection = it }
    }

    fun discardComposition() {
        generation++
        connection?.discard()
        connection = null
    }

    fun finishComposition(): Boolean = connection?.finishForRemoteAction() ?: true

    override fun onFocusChanged(gainFocus: Boolean, direction: Int, previouslyFocusedRect: Rect?) {
        if (!gainFocus) discardComposition()
        super.onFocusChanged(gainFocus, direction, previouslyFocusedRect)
    }

    override fun onDetachedFromWindow() {
        discardComposition()
        super.onDetachedFromWindow()
    }

    private inner class RemoteConnection(private val id: Int) : BaseInputConnection(this@RemoteKeyboardView, true) {
        private val active: Boolean get() = id == generation && isFocused && isAttachedToWindow
        private var batchDepth = 0
        private var batchEditedLocally = false
        private var batchSendFailed = false
        private var editingBuffer = false
        private var selectionDirty = false
        private val keyDownHandledLocally = mutableMapOf<Pair<Int, Int>, Boolean>()

        override fun getEditable(): Editable = requireNotNull(super.getEditable())

        init {
            Selection.setSelection(editable, 0)
        }

        override fun beginBatchEdit(): Boolean {
            if (!active) return false
            if (editingBuffer) return true
            batchDepth++
            return true
        }

        override fun endBatchEdit(): Boolean {
            if (!active || editingBuffer || batchDepth == 0) return false
            batchDepth--
            if (batchDepth > 0) return true
            if (!batchSendFailed) flushCommittedPrefix()
            batchEditedLocally = false
            batchSendFailed = false
            publishSelection()
            return false
        }

        override fun setComposingText(text: CharSequence?, newCursorPosition: Int): Boolean {
            if (!active || text == null) return false
            return editLocally { super.setComposingText(text, newCursorPosition) }.also { publishSelection() }
        }

        override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
            if (!active || text == null) return false
            return afterCommit(editLocally { super.commitText(text, newCursorPosition) })
        }

        override fun finishComposingText(): Boolean {
            if (!active) return false
            return afterCommit(editLocally { super.finishComposingText() })
        }

        private fun afterCommit(accepted: Boolean): Boolean {
            if (accepted && batchDepth == 0) flushCommittedPrefix()
            publishSelection()
            return accepted
        }

        override fun setComposingRegion(start: Int, end: Int): Boolean {
            if (!active || !isLocalBoundary(start) || !isLocalBoundary(end)) return false
            return editLocally { super.setComposingRegion(start, end) }.also { publishSelection() }
        }

        override fun setSelection(start: Int, end: Int): Boolean {
            if (!active || !isLocalBoundary(start) || !isLocalBoundary(end)) return false
            return editLocally { super.setSelection(start, end) }.also { publishSelection() }
        }

        override fun replaceText(
            start: Int,
            end: Int,
            text: CharSequence,
            newCursorPosition: Int,
            textAttribute: TextAttribute?,
        ): Boolean {
            if (!active || !isLocalBoundary(start) || !isLocalBoundary(end)) return false
            if (batchSendFailed) return true
            removeComposingSpans(editable)
            Selection.setSelection(editable, start, end)
            return commitText(text, newCursorPosition)
        }

        private inline fun editLocally(edit: () -> Boolean): Boolean {
            if (batchSendFailed) return true
            val hadLocalText = editable.isNotEmpty()
            // BaseInputConnection opens its own batches around buffer edits. Only
            // batches requested by the IME decide when the text can leave here.
            editingBuffer = true
            val accepted = try { edit() } finally { editingBuffer = false }
            if (accepted) {
                if (batchDepth > 0 && (hadLocalText || editable.isNotEmpty())) batchEditedLocally = true
                selectionDirty = true
            }
            return accepted
        }

        override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean =
            deleteText(beforeLength, afterLength, codePoints = false)

        override fun deleteSurroundingTextInCodePoints(beforeLength: Int, afterLength: Int): Boolean =
            deleteText(beforeLength, afterLength, codePoints = true)

        private fun deleteText(before: Int, after: Int, codePoints: Boolean): Boolean {
            if (!active || before !in 0..256 || after !in 0..256) return false
            if (batchSendFailed || before == 0 && after == 0) return true
            val text = editable
            if (text.isEmpty()) {
                if (batchEditedLocally) return true
                // The empty editor preserves upstream explicit deletion requests.
                // There is no assumed remote text and no synthesized replacement.
                repeat(before) { if (!tapKey(KeyEvent.KEYCODE_DEL)) return consumeFailedSend() }
                repeat(after) { if (!tapKey(KeyEvent.KEYCODE_FORWARD_DEL)) return consumeFailedSend() }
                return true
            }
            val start = minOf(Selection.getSelectionStart(text), Selection.getSelectionEnd(text)).coerceAtLeast(0)
            val end = maxOf(Selection.getSelectionStart(text), Selection.getSelectionEnd(text)).coerceAtLeast(start)
            if (!isLocalBoundary(start) || !isLocalBoundary(end)) return false
            val localBefore = if (codePoints) Character.codePointCount(text, 0, start) else start
            val localAfter = if (codePoints) Character.codePointCount(text, end, text.length) else text.length - end
            var deleteStart = if (codePoints) {
                Character.offsetByCodePoints(text, start, -minOf(before, localBefore))
            } else (start - before).coerceAtLeast(0)
            var deleteEnd = if (codePoints) {
                Character.offsetByCodePoints(text, end, minOf(after, localAfter))
            } else minOf(end + after, text.length)
            // Even old IMEs that request UTF-16 units must not leave half an Emoji.
            if (splitsSurrogate(deleteStart)) deleteStart--
            if (splitsSurrogate(deleteEnd)) deleteEnd++
            text.delete(end, deleteEnd)
            text.delete(deleteStart, start)
            Selection.setSelection(text, deleteStart, end - (start - deleteStart))
            if (batchDepth > 0) batchEditedLocally = true
            updateSelection()
            // A local revision that crosses the buffer boundary cannot tell us
            // whether anything on the host should be deleted.
            return true
        }

        override fun sendKeyEvent(event: KeyEvent): Boolean {
            if (!active) return false
            val code = event.keyCode
            val key = event.deviceId to code
            if (event.action == KeyEvent.ACTION_UP && keyDownHandledLocally.remove(key) == true) return true
            if (event.action == KeyEvent.ACTION_DOWN) {
                if (event.repeatCount == 0) keyDownHandledLocally.remove(key)
                val previousRoute = keyDownHandledLocally[key]
                // A held delete key must not switch routes when the buffer empties
                // or refills; the corresponding key-up must reach the same side.
                if (previousRoute == false) return batchSendFailed || sendKey(event)
                val deleting = code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_FORWARD_DEL
                if (deleting && (previousRoute == true || editable.isNotEmpty() || batchEditedLocally || batchSendFailed)) {
                    keyDownHandledLocally[key] = true
                    if (editable.isEmpty()) return true
                    return if (code == KeyEvent.KEYCODE_DEL) deleteText(1, 0, codePoints = true)
                    else deleteText(0, 1, codePoints = true)
                }
                if (previousRoute == true || !finishForRemoteAction()) {
                    keyDownHandledLocally[key] = true
                    return true
                }
                if (deleting) keyDownHandledLocally[key] = false
            }
            return sendKey(event)
        }

        override fun performEditorAction(actionCode: Int): Boolean {
            if (!active) return false
            if (finishForRemoteAction() && !tapKey(KeyEvent.KEYCODE_ENTER)) consumeFailedSend()
            return true
        }

        fun finishForRemoteAction(): Boolean =
            (active && !batchSendFailed && editLocally { super.finishComposingText() } && flushCommittedPrefix())
                .also { publishSelection() }

        override fun closeConnection() {
            // Closing or replacing an IME connection must not commit stale text.
            if (id == generation) discardComposition() else discard()
            super.closeConnection()
        }

        private fun flushCommittedPrefix(): Boolean {
            val text = editable
            val composingStart = getComposingSpanStart(text)
            val end = if (composingStart >= 0) composingStart else text.length
            if (end == 0 || splitsSurrogate(end)) return true
            val committed = text.subSequence(0, end).toString()
            text.delete(0, end)
            selectionDirty = true
            // A failed send may already have queued some TEXT chunks. Never
            // replay this buffer or keep a dependent edit for the next batch.
            if (sendText(committed)) return true
            consumeFailedSend()
            return false
        }

        private fun consumeFailedSend(): Boolean {
            batchSendFailed = batchDepth > 0
            clearBuffer()
            updateSelection()
            // The editor consumed the command even if transmission failed.
            return true
        }

        fun discard() {
            clearBuffer()
            batchDepth = 0
            batchEditedLocally = false
            batchSendFailed = false
            selectionDirty = false
            keyDownHandledLocally.clear()
        }

        private fun clearBuffer() {
            removeComposingSpans(editable)
            editable.clear()
            Selection.setSelection(editable, 0)
        }

        private fun isLocalBoundary(position: Int): Boolean =
            position in 0..editable.length && !splitsSurrogate(position)

        private fun splitsSurrogate(position: Int): Boolean =
            position in 1 until editable.length &&
                Character.isHighSurrogate(editable[position - 1]) && Character.isLowSurrogate(editable[position])

        private fun updateSelection() {
            selectionDirty = true
            publishSelection()
        }

        private fun publishSelection() {
            if (selectionDirty && batchDepth == 0 && active) {
                selectionDirty = false
                context.getSystemService(InputMethodManager::class.java)
                    .updateSelection(
                        this@RemoteKeyboardView,
                        Selection.getSelectionStart(editable), Selection.getSelectionEnd(editable),
                        getComposingSpanStart(editable), getComposingSpanEnd(editable),
                    )
            }
        }
    }
}
