package top.ozaoza.remoe.input

import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

/**
 * Turns physical key presses, typed characters and shortcut chords into protocol v11 KEYBOARD
 * InputEvents.
 *
 * Wire format notes (see `InputEventCodec.validate`):
 *  - `value1` carries the 7-bit Set-1 scancode and must stay within 1..0x1ff.
 *  - Extended keys (arrows, right Ctrl/Alt, numpad Enter, Win, ...) set [Protocol.INPUT_FLAG_EXTENDED_KEY]
 *    instead of embedding the 0xE0 prefix in `value1`.
 */
class RemoteKeySender(private val send: (RemoteInputEvent) -> Boolean) {

    fun keyDown(key: AndroidKeyMapper.WindowsKey): Boolean = emit(key, release = false)

    fun keyUp(key: AndroidKeyMapper.WindowsKey): Boolean = emit(key, release = true)

    fun tap(key: AndroidKeyMapper.WindowsKey): Boolean = keyDown(key) && keyUp(key)

    /**
     * Presses a stored shortcut: every key down in order, then released in reverse.
     *
     * ★★ THE GAPS ARE LOAD-BEARING. The first version sent all downs and all ups back to back with
     * no delay, and on 2026-10-25 that made 锁屏 Win+L type a bare "L" instead of locking the PC.
     * Measured in the host's capture log: the chord arrived as
     *
     *     Win down ... L down ... L up (11 ms after L down) ... Win up (3.2 s later)
     *
     * Windows needs to see the modifier and the key held TOGETHER for a moment; an 11 ms tap of the
     * non-modifier, combined with the modifier's arrival being delayed by the network, is not a
     * chord as far as win32k is concerned - it is "L" typed while Windows happened to be pressed.
     *
     * So each event is spaced, and the whole chord is held a little before releasing. These durations
     * are what a person pressing the keys produces; they are not tuned to any particular machine.
     */
    fun sendShortcut(shortcut: KeyShortcut): Boolean {
        val keys = shortcut.keys.map { AndroidKeyMapper.WindowsKey(it.scanCode, it.extended) }
        if (keys.isEmpty()) return false
        var ok = true

        // Press modifiers first, with a gap so the modifier is definitely down before the key.
        for (key in keys) {
            ok = keyDown(key) && ok
            Thread.sleep(kHoldAfterEachEventMs)
        }
        // Hold the whole chord, like a hand does.
        if (keys.size > 1) Thread.sleep(kChordHoldMs)
        // Release in reverse, again spaced, so the non-modifier is definitely up before the modifier.
        for (key in keys.asReversed()) {
            ok = keyUp(key) && ok
            Thread.sleep(kHoldAfterEachEventMs)
        }
        return ok
    }

    private companion object {
        /**
         * Gap between events in a chord. 40 ms is longer than any plausible network jitter on a
         * direct link and far shorter than the ~150 ms a person takes to release keys, so the chord
         * still feels instant while win32k sees an unambiguous sequence.
         */
        const val kHoldAfterEachEventMs = 40L

        /** How long all keys of a multi-key chord stay down together. */
        const val kChordHoldMs = 80L
    }

    /** Types one ASCII character by pressing Shift when the US layout requires it. */    fun typeCharacter(character: Char): Boolean {
        val mapped = AndroidKeyMapper.fromCharacter(character) ?: return false
        var ok = true
        if (mapped.shift) ok = keyDown(AndroidKeyMapper.LEFT_SHIFT) && ok
        ok = keyDown(mapped.key) && ok
        ok = keyUp(mapped.key) && ok
        if (mapped.shift) ok = keyUp(AndroidKeyMapper.LEFT_SHIFT) && ok
        return ok
    }

    /** Types plain ASCII text, skipping characters the scan-code protocol cannot represent. */
    fun typeText(text: String): Boolean {
        var ok = true
        for (character in text) {
            if (AndroidKeyMapper.fromCharacter(character) == null) continue
            ok = typeCharacter(character) && ok
        }
        return ok
    }

    private fun emit(key: AndroidKeyMapper.WindowsKey, release: Boolean): Boolean {
        var flags = 0
        if (release) flags = flags or Protocol.INPUT_FLAG_RELEASE
        if (key.extended) flags = flags or Protocol.INPUT_FLAG_EXTENDED_KEY
        return send(RemoteInputEvent(InputType.KEYBOARD, flags = flags, value1 = key.scanCode))
    }
}
