package top.ozaoza.remoe.input

import android.icu.text.BreakIterator
import java.util.Locale

// Host backspaces operate on displayed characters, not UTF-16 code units.
internal object TextMirrorDelta {
    private const val RETAINED_UTF16 = 2048

    data class Edit(val backspaces: Int, val text: String)

    fun between(previous: String, current: String): Edit? {
        if (previous == current) return null
        val shared = previous.commonPrefixWith(current).length
        if (previous.isEmpty()) return Edit(0, current)
        val before = boundaries(previous)
        val after = boundaries(current)
        var prefix = shared
        // The shared code-point prefix can end inside a changed grapheme (e.g.
        // when an IME adds a combining mark or extends an emoji with a joiner).
        while (!before.isBoundary(prefix) || !after.isBoundary(prefix)) {
            prefix = before.preceding(prefix)
        }
        before.isBoundary(prefix) // isBoundary also positions the iterator at the boundary.
        var backspaces = 0
        while (before.next() != BreakIterator.DONE) backspaces++
        return Edit(backspaces, current.substring(prefix))
    }

    fun recentStart(text: String): Int {
        val earliest = text.length - RETAINED_UTF16
        if (earliest <= 0) return 0
        val breaks = boundaries(text)
        return if (breaks.isBoundary(earliest)) earliest else breaks.following(earliest)
    }

    fun crossesCursorBoundary(text: String): Boolean = text.any { it.code == 9 || it.code == 10 || it.code == 13 }

    private fun boundaries(text: String): BreakIterator =
        BreakIterator.getCharacterInstance(Locale.ROOT).apply { setText(text) }
}
