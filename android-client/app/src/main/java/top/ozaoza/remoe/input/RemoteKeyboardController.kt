package top.ozaoza.remoe.input

import top.ozaoza.remoe.protocol.RemoteInputEvent

/** Tracks physical keys accepted by the remote session, independently of the screen keyboard. */
class RemoteKeyboardController(send: (RemoteInputEvent) -> Boolean) {
    private val sender = RemoteKeySender(send)
    private val pressed = linkedMapOf<Int, AndroidKeyMapper.WindowsKey>()

    fun keyDown(keyCode: Int, repeatCount: Int = 0): Boolean {
        val key = AndroidKeyMapper.fromKeyCode(keyCode) ?: return false
        if (keyCode !in pressed || repeatCount > 0) {
            if (sender.keyDown(key)) pressed[keyCode] = key
        }
        return true
    }

    fun keyUp(keyCode: Int): Boolean {
        if (AndroidKeyMapper.fromKeyCode(keyCode) == null) return false
        val key = pressed[keyCode] ?: return true
        if (sender.keyUp(key)) pressed.remove(keyCode)
        return true
    }

    fun releaseAll() {
        // Unwind chords in reverse press order; session/focus loss ends this batch.
        pressed.values.toList().asReversed().forEach { sender.keyUp(it) }
        pressed.clear()
    }
}
