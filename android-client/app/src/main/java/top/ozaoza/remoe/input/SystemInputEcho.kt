package top.ozaoza.remoe.input

/**
 * Keeps the type-in field's IME alive after its visible text is gone.
 *
 * ## The problem this solves
 *
 * The field is a mirror: [TextMirrorDelta] turns each edit into "delete N characters, then type X".
 * That works for every edit that changes the field's text — but an IME gives up on Backspace when the
 * editor is empty. It has nothing to delete, so it delivers no edit at all, and the desktop's focused
 * control keeps its text even though the phone's box is empty. The user then cannot keep deleting on
 * the PC after clearing the local echo, which is exactly what switching to another PC input box needs.
 *
 * ## The fix: an invisible keep-alive character
 *
 * The field is never empty: when its visible text reaches "", an invisible zero-width space
 * ([SENTINEL]) is put in. Every IME now has a character to delete, so Backspace produces a real text
 * change, and the normal diff turns "sentinel -> empty" into one backspace for the desktop.
 * [reconcile] also reports that edit so the caller can put the sentinel back.
 *
 * The sentinel is stripped from every edit before it becomes a wire delta ([visibleText]). Otherwise
 * it would leak into the text typed on the PC, and the first character after an empty box would be
 * preceded by a spurious delete.
 *
 * Kept as a pure object (like [TextMirrorDelta]) so the edge cases are unit-testable without an
 * Android runtime.
 */
object SystemInputEcho {

    /** The invisible character that keeps an otherwise-empty field non-empty. */
    const val SENTINEL = "\u200B"

    private const val SENTINEL_CHAR = '\u200B'

    /** The text the user can see, i.e. what the desktop is supposed to hold. */
    fun visibleText(fieldText: String): String = fieldText.replace(SENTINEL, "")

    /** True when [fieldText] consists only of the sentinel — the box looks empty. */
    fun isKeepAlive(fieldText: String): Boolean =
        fieldText.isNotEmpty() && fieldText.all { it == SENTINEL_CHAR }

    /** What one field edit means for the desktop. */
    data class Edit(
        /** Visible text after this edit; becomes the next call's mirror. */
        val text: String,
        /** What still has to be sent to the desktop. */
        val delta: TextMirrorDelta.Delta,
        /** True when this edit was the IME deleting the keep-alive sentinel. */
        val backspacePastEmpty: Boolean,
    )

    /**
     * Turns one field change into the edit owed to the desktop.
     *
     * [previousWasKeepAlive] is the field state *before* this change. When the sentinel disappears
     * from an otherwise empty field, the only thing the user can have done is press Backspace once:
     * the visible text did not change, so a plain diff would report nothing. That case is turned into
     * one explicit backspace, which is what lets the user keep deleting in a PC field they switched
     * to after the local echo was already empty.
     */
    fun reconcile(
        previousVisibleText: String,
        previousWasKeepAlive: Boolean,
        fieldText: String,
    ): Edit {
        val visible = visibleText(fieldText)
        val diff = TextMirrorDelta.diff(previousVisibleText, visible)
        val backspacePastEmpty = diff.isEmpty && previousWasKeepAlive && fieldText.isEmpty()
        return Edit(
            text = visible,
            delta = if (backspacePastEmpty) TextMirrorDelta.Delta(1, "") else diff,
            backspacePastEmpty = backspacePastEmpty,
        )
    }

    /**
     * The field contents for [visibleText]: the sentinel when there would be nothing else.
     *
     * Used when the panel opens and whenever the IME clears the last visible character.
     */
    fun fieldText(visibleText: String): String = visibleText.ifEmpty { SENTINEL }
}
