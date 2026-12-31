package top.ozaoza.remoe.input

import android.app.Activity
import android.app.Application
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.inputmethod.EditorInfo
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import top.ozaoza.remoe.protocol.RemoteInputEvent

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteKeyboardViewTest {
    @Test fun onlyPhysicalKeyboardEventsCanBypassLocalIme() {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().visible()
        try {
            val keys = mutableListOf<KeyEvent>()
            val view = RemoteKeyboardView(activity.get()).apply {
                isFocusableInTouchMode = true
                sendKey = { keys.add(it) }
            }
            activity.get().setContentView(view)
            assertTrue(view.requestFocus())
            assertFalse(view.onCheckIsTextEditor())
            assertNull(view.onCreateInputConnection(EditorInfo()))

            assertTrue(view.dispatchKeyEventPreIme(keyEvent(KeyEvent.ACTION_DOWN)))
            // Normal dispatch is the fallback when Android does not dispatch through pre-IME.
            assertTrue(view.dispatchKeyEvent(keyEvent(KeyEvent.ACTION_DOWN, repeatCount = 2)))
            assertTrue(view.dispatchKeyEvent(keyEvent(KeyEvent.ACTION_UP)))
            view.dispatchKeyEventPreIme(keyEvent(KeyEvent.ACTION_DOWN, flags = KeyEvent.FLAG_SOFT_KEYBOARD))
            view.dispatchKeyEventPreIme(keyEvent(KeyEvent.ACTION_DOWN, deviceId = KeyCharacterMap.VIRTUAL_KEYBOARD))
            view.dispatchKeyEvent(keyEvent(KeyEvent.ACTION_DOWN, source = InputDevice.SOURCE_GAMEPAD))

            assertEquals(listOf(KeyEvent.ACTION_DOWN, KeyEvent.ACTION_DOWN, KeyEvent.ACTION_UP), keys.map { it.action })
            assertEquals(listOf(0, 2, 0), keys.map { it.repeatCount })
            assertEquals(List(3) { KeyEvent.KEYCODE_A }, keys.map { it.keyCode })
        } finally {
            activity.pause().stop().destroy()
        }
    }

    @Test fun losingInputFocusReleasesHeldKeysThroughController() {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().visible()
        try {
            val events = mutableListOf<RemoteInputEvent>()
            val keyboard = RemoteKeyboardController { events.add(it) }
            val view = RemoteKeyboardView(activity.get()).apply {
                isFocusableInTouchMode = true
                sendKey = { keyboard.keyDown(it.keyCode, it.repeatCount) }
                onInputFocusLost = keyboard::releaseAll
            }
            activity.get().setContentView(view)
            assertTrue(view.requestFocus())
            assertTrue(view.dispatchKeyEventPreIme(keyEvent(KeyEvent.ACTION_DOWN)))
            view.clearFocus()

            assertEquals(listOf(0x1e, 0x1e), events.map { it.value1 })
            assertEquals(listOf(0, 1), events.map { it.flags })
        } finally {
            activity.pause().stop().destroy()
        }
    }

    private fun keyEvent(
        action: Int,
        repeatCount: Int = 0,
        flags: Int = 0,
        deviceId: Int = 2,
        source: Int = InputDevice.SOURCE_KEYBOARD,
    ) = KeyEvent(1, 1, action, KeyEvent.KEYCODE_A, repeatCount, 0, deviceId, 30, flags, source)
}
