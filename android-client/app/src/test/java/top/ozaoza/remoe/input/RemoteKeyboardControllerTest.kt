package top.ozaoza.remoe.input

import android.view.KeyEvent
import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

class RemoteKeyboardControllerTest {
    private val events = mutableListOf<RemoteInputEvent>()
    private val keyboard = RemoteKeyboardController { events.add(it) }

    @Test
    fun distinguishesExtendedKeysFromNumpadAndLeftModifiers() {
        listOf(KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_CTRL_RIGHT,
            KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_NUMPAD_4).forEach {
            assertTrue(keyboard.keyDown(it))
            assertTrue(keyboard.keyUp(it))
        }
        assertFalse(keyboard.keyDown(KeyEvent.KEYCODE_BACK))
        assertFalse(keyboard.keyUp(KeyEvent.KEYCODE_VOLUME_UP))
        assertEquals(listOf(0x1d, 0x1d, 0x1d, 0x1d, 0x4b, 0x4b, 0x4b, 0x4b), events.map { it.value1 })
        assertEquals(listOf(0, 1, 2, 3, 2, 3, 0, 1), events.map { it.flags })
        assertEquals(List(8) { InputType.KEYBOARD }, events.map { it.type })
    }

    @Test
    fun windowsLetterAndFunctionScansAreNotAndroidOrRowOrder() {
        val keys = listOf(
            KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_Z,
            KeyEvent.KEYCODE_F1, KeyEvent.KEYCODE_F4, KeyEvent.KEYCODE_F5, KeyEvent.KEYCODE_F6,
            KeyEvent.KEYCODE_F10, KeyEvent.KEYCODE_F11, KeyEvent.KEYCODE_F12,
        )
        keys.forEach { assertTrue(keyboard.keyDown(it)) }
        assertEquals(listOf(0x1e, 0x10, 0x2c, 0x3b, 0x3e, 0x3f, 0x40, 0x44, 0x57, 0x58),
            events.map { it.value1 })
    }

    @Test
    fun shortcutsAndAutoRepeatKeepBalancedPresses() {
        keyboard.keyDown(KeyEvent.KEYCODE_CTRL_RIGHT)
        keyboard.keyDown(KeyEvent.KEYCODE_C)
        keyboard.keyDown(KeyEvent.KEYCODE_C) // Duplicate, not a repeat.
        keyboard.keyDown(KeyEvent.KEYCODE_C, repeatCount = 1)
        keyboard.keyUp(KeyEvent.KEYCODE_C)
        keyboard.keyUp(KeyEvent.KEYCODE_C)
        keyboard.keyUp(KeyEvent.KEYCODE_CTRL_RIGHT)
        assertEquals(listOf(0x1d, 0x2e, 0x2e, 0x2e, 0x1d), events.map { it.value1 })
        assertEquals(listOf(2, 0, 0, 1, 3), events.map { it.flags })
    }

    @Test
    fun cancelReleasesAllKeysOnceInReverseOrder() {
        keyboard.keyDown(KeyEvent.KEYCODE_SHIFT_LEFT)
        keyboard.keyDown(KeyEvent.KEYCODE_DPAD_LEFT)
        keyboard.releaseAll()
        keyboard.releaseAll()
        keyboard.keyUp(KeyEvent.KEYCODE_SHIFT_LEFT) // A late key-up after focus returns.
        assertEquals(listOf(0x2a, 0x4b, 0x4b, 0x2a), events.map { it.value1 })
        assertEquals(listOf(0, 2, 3, 1), events.map { it.flags })
    }

    @Test
    fun rejectedDownIsNotReleased() {
        val controller = RemoteKeyboardController {
            events += it
            false
        }
        assertTrue(controller.keyDown(KeyEvent.KEYCODE_ENTER))
        assertTrue(controller.keyUp(KeyEvent.KEYCODE_ENTER))
        controller.releaseAll()
        assertEquals(listOf(0), events.map { it.flags })
    }

    @Test
    fun failedKeyUpIsRetriedOnFocusLoss() {
        val release = Protocol.INPUT_FLAG_RELEASE
        val controller = RemoteKeyboardController {
            events += it
            events.size != 2
        }
        assertTrue(controller.keyDown(KeyEvent.KEYCODE_ENTER))
        assertTrue(controller.keyUp(KeyEvent.KEYCODE_ENTER))
        controller.releaseAll()
        controller.releaseAll()
        assertEquals(listOf(0, release, release), events.map { it.flags })
    }
}
