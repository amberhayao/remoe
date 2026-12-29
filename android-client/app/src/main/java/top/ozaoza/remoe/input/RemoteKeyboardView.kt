package top.ozaoza.remoe.input

import android.content.Context
import android.graphics.Rect
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.View

/** Routes physical keys only. The existing type-in field owns the soft IME. */
class RemoteKeyboardView(context: Context) : View(context) {
    var sendKey: (KeyEvent) -> Boolean = { false }
    var onInputFocusLost: () -> Unit = {}

    private fun fromKeyboard(event: KeyEvent): Boolean =
        (event.action == KeyEvent.ACTION_DOWN || event.action == KeyEvent.ACTION_UP) &&
            event.isFromSource(InputDevice.SOURCE_KEYBOARD) &&
            event.deviceId != KeyCharacterMap.VIRTUAL_KEYBOARD &&
            event.flags and KeyEvent.FLAG_SOFT_KEYBOARD == 0 && sendKey(event)

    override fun dispatchKeyEventPreIme(event: KeyEvent): Boolean =
        fromKeyboard(event) || super.dispatchKeyEventPreIme(event)

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        fromKeyboard(event) || super.onKeyDown(keyCode, event)

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        fromKeyboard(event) || super.onKeyUp(keyCode, event)

    override fun onFocusChanged(gainFocus: Boolean, direction: Int, previouslyFocusedRect: Rect?) {
        super.onFocusChanged(gainFocus, direction, previouslyFocusedRect)
        if (!gainFocus) onInputFocusLost()
    }
}
