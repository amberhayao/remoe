package top.ozaoza.remoe.input

import android.app.Activity
import android.app.Application
import android.view.KeyEvent
import android.view.inputmethod.EditorInfo
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteKeyboardViewTest {
    @Test fun hardwareKeysCanBypassLocalImeWithoutBecomingATextEditor() {
        val controller = Robolectric.buildActivity(Activity::class.java).setup().visible()
        try {
            val keys = mutableListOf<Int>()
            var releases = 0
            val view = RemoteKeyboardView(controller.get()).apply {
                isFocusableInTouchMode = true
                sendKey = { keys.add(it.keyCode) }
                onInputFocusLost = { releases++ }
            }
            controller.get().setContentView(view)
            assertTrue(view.requestFocus())
            assertFalse(view.onCheckIsTextEditor())
            assertNull(view.onCreateInputConnection(EditorInfo()))
            val event = KeyEvent(1, 1, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_A, 0, 0, 2, 30)
            assertTrue(view.dispatchKeyEventPreIme(event))
            view.dispatchKeyEventPreIme(KeyEvent.changeFlags(event, KeyEvent.FLAG_SOFT_KEYBOARD))
            assertEquals(listOf(KeyEvent.KEYCODE_A), keys)
            view.clearFocus()
            assertTrue(releases > 0)
        } finally {
            controller.pause().stop().destroy()
        }
    }
}
