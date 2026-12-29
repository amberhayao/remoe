package top.ozaoza.remoe.input

/**
 * Turns an edit to a local text field into the pair the wire protocol wants:
 * *how many characters to delete* and *what to type*.
 *
 * ## Why a prefix diff is the right model here
 *
 * The host applies a text message as "press Backspace [backspaces] times, then inject [text] with
 * `KEYEVENTF_UNICODE`", so the client only ever has to answer one question per edit: *given what the
 * desktop's field holds, what is the shortest way to make it match mine?* Comparing against a mirror
 * of the last state and cutting at the common prefix answers that exactly, and — this is the part
 * that matters — **it converges from any intermediate state**, because it never assumes the edit was
 * a simple append.
 *
 * That robustness is what makes it survive an IME. A pinyin session walks the field through
 * `n` → `ni` → `nin`, and then commits 您, collapsing the composing region so the field jumps from
 * `nin` to `您`. A prefix diff reads that as "delete 3, type 您" — the final state is right. An
 * append-only diff (report just the new tail) reads it as "nothing new", which is how a previous
 * revision managed to swallow commits entirely. And clearing the field after each edit (an even
 * earlier revision) cancels the composing region outright.
 *
 * Kept as a pure object so the tricky cases are unit-testable without an Android runtime.
 */
object TextMirrorDelta {

    /** What to send: delete [backspaces] characters, then type [text]. */
    data class Delta(val backspaces: Int, val text: String) {
        val isEmpty: Boolean get() = backspaces == 0 && text.isEmpty()
    }

    /**
     * The number of leading characters [previous] and [current] have in common.
     *
     * Iterating the shorter length keeps this safe for any inputs, and comparing `Char` directly is
     * correct here: the protocol is UTF-8 and both sides encode the same way, so a shared prefix in
     * UTF-16 terms is a shared prefix in bytes too. (Astral characters survive because they are two
     * surrogate `Char`s on both sides — the cut never lands between them unless it did for the other
     * string as well.)
     */
    fun commonPrefixLength(previous: String, current: String): Int {
        val limit = minOf(previous.length, current.length)
        var index = 0
        while (index < limit && previous[index] == current[index]) index++
        return index
    }

    /**
     * The edit that transforms [previous] into [current].
     *
     * Anything before the common prefix is assumed unchanged, so the mirror only ever needs to
     * describe the tail. Equal strings produce an empty delta, which callers can skip entirely.
     */
    fun diff(previous: String, current: String): Delta {
        if (previous == current) return Delta(0, "")
        val common = commonPrefixLength(previous, current)
        return Delta(
            backspaces = previous.length - common,
            text = current.substring(common),
        )
    }
}
