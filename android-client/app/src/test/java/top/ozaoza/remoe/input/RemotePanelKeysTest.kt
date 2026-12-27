package top.ozaoza.remoe.input

import android.view.KeyEvent.*
import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.settings.KeyPanelShortcutCodec
import top.ozaoza.remoe.settings.KeyPanelSizing

class RemotePanelKeysTest {
    @Test
    fun allOfferedKeysAreMappedAndDefaultsAreValid() {
        val offeredKeys = (RemotePanelKeys.main + RemotePanelKeys.navigation + RemotePanelKeys.numpad)
            .flatten().mapNotNull(RemotePanelKey::code)
        assertTrue(offeredKeys.all { AndroidKeyMap.windowsKey(it) != null })
        assertEquals(offeredKeys.toSet(), RemotePanelKeys.picker.keys + RemotePanelKeys.modifiers.keys)
        assertEquals(offeredKeys.toSet(), RemotePanelKeys.byWindows.values.toSet())
        assertTrue(RemotePanelKeys.defaults.all { RemotePanelKeys.validChord(it.codes) })
        assertEquals(WindowsKey(0x3f), AndroidKeyMap.windowsKey(KEYCODE_F5))
        assertEquals(WindowsKey(0x58), AndroidKeyMap.windowsKey(KEYCODE_F12))
    }

    @Test
    fun legacyStoragePreservesExtendedKeysAndSkipsInvalidChordsAsAWhole() {
        val decoded = KeyPanelShortcutCodec.decode(listOf(
            "右 Ctrl＋方向键|29:e,75:e", "数字键|75", "空 token|29,,46", "重复|29,29,46",
            "未知|29,999", "普通键必须末尾|46,29",
        ).joinToString("\n"))
        assertEquals(listOf(
            RemotePanelShortcut("右 Ctrl＋方向键", listOf(KEYCODE_CTRL_RIGHT, KEYCODE_DPAD_LEFT)),
            RemotePanelShortcut("数字键", listOf(KEYCODE_NUMPAD_4)),
        ), decoded)
        assertEquals(decoded, KeyPanelShortcutCodec.decode(KeyPanelShortcutCodec.encode(decoded)))
    }

    @Test
    fun customLabelsCannotInjectAdditionalRecordsAndEmptyListsStayEmpty() {
        val custom = RemotePanelShortcut("个人快捷,键|第二行\n结束", listOf(KEYCODE_CTRL_LEFT, KEYCODE_TAB))
        val restored = KeyPanelShortcutCodec.decode(KeyPanelShortcutCodec.encode(listOf(custom)))
        assertEquals(listOf(RemotePanelShortcut("个人快捷,键｜第二行 结束", custom.codes)), restored)
        assertEquals(emptyList<RemotePanelShortcut>(), KeyPanelShortcutCodec.decode(""))
    }

    @Test
    fun sizingFitsOrScrollsWithoutExceedingTheWindowCap() {
        assertEquals(531, KeyPanelSizing.cap(1063, 85))
        assertEquals(212, KeyPanelSizing.cap(1063, 10))
        assertEquals(75, KeyPanelSizing.fit(150, 200))
        assertEquals(50, KeyPanelSizing.fit(60, 200))
        assertEquals(100, KeyPanelSizing.fit(300, 200))
    }

    @Test
    fun chordPressesWithSpacingAndReleasesInReverseWithoutReleasingPhysicalKeys() {
        val fixture = Fixture()
        fixture.keyboard.keyDown(KEYCODE_CTRL_LEFT)
        assertTrue(fixture.input.play(listOf(KEYCODE_CTRL_LEFT, KEYCODE_SHIFT_RIGHT, KEYCODE_DPAD_UP)))
        assertFalse(fixture.input.play(listOf(KEYCODE_DPAD_LEFT)))
        fixture.runAll()
        assertEquals(listOf(40L, 40L, 80L, 40L), fixture.delays)
        assertEquals(listOf(0x1d, 0x36, 0x48, 0x48, 0x36), fixture.events.map { it.value1 })
        assertEquals(listOf(0, 0, 2, 3, 1), fixture.events.map { it.flags })
        fixture.input.cancel()
        assertTrue(fixture.keyboard.isPressed(KEYCODE_CTRL_LEFT))
    }

    @Test
    fun cancelInvalidatesScheduledStepsAndReleasesAllPanelOwnedKeysExactlyOnce() {
        val fixture = Fixture()
        fixture.input.pressKey(KEYCODE_ALT_LEFT)
        fixture.input.play(listOf(KEYCODE_CTRL_LEFT, KEYCODE_DPAD_RIGHT))
        fixture.runNext()
        val stale = fixture.queue.first()
        fixture.input.cancel()
        fixture.input.cancel()
        stale.run()
        assertTrue(fixture.queue.isEmpty())
        assertFalse(fixture.input.held(KEYCODE_ALT_LEFT))
        assertEquals(listOf(0x38, 0x1d, 0x4d, 0x4d, 0x1d, 0x38), fixture.events.map { it.value1 })
        assertEquals(listOf(0, 0, 2, 3, 1, 1), fixture.events.map { it.flags })
    }

    @Test
    fun rejectedDownAbortsTheChordAndRetryReleasesAnInitiallyRejectedUp() {
        val fixture = Fixture()
        var reject = true
        fixture.accept = { it.value1 != 0x2e && !(reject && it.flags == 1) }
        fixture.input.play(listOf(KEYCODE_CTRL_LEFT, KEYCODE_C))
        fixture.runAll()
        assertTrue(fixture.keyboard.isPressed(KEYCODE_CTRL_LEFT))
        reject = false
        fixture.input.cancel()
        assertFalse(fixture.keyboard.isPressed(KEYCODE_CTRL_LEFT))
        assertEquals(listOf(0x1d, 0x2e, 0x1d, 0x1d), fixture.events.map { it.value1 })
        assertEquals(listOf(0, 0, 1, 1), fixture.events.map { it.flags })
    }

    @Test
    fun latchedModifierSurvivesOrdinaryKeysAndCanBeReleasedByTheSameButton() {
        val fixture = Fixture()
        fixture.input.pressKey(KEYCODE_SHIFT_LEFT)
        fixture.input.pressKey(KEYCODE_SHIFT_RIGHT)
        fixture.input.pressKey(KEYCODE_A)
        fixture.input.pressKey(KEYCODE_SHIFT_LEFT)
        assertFalse(fixture.input.held(KEYCODE_SHIFT_LEFT))
        assertTrue(fixture.input.held(KEYCODE_SHIFT_RIGHT))
        assertEquals(listOf(0x2a, 0x36, 0x1e, 0x1e, 0x2a), fixture.events.map { it.value1 })
        assertEquals(listOf(0, 0, 0, 1, 1), fixture.events.map { it.flags })
    }

    private class Fixture {
        val events = mutableListOf<RemoteInputEvent>()
        val queue = ArrayDeque<Runnable>()
        val delays = mutableListOf<Long>()
        var accept: (RemoteInputEvent) -> Boolean = { true }
        val keyboard = RemoteKeyboardController { events.add(it); accept(it) }
        val input = RemotePanelKeyInput(keyboard, { step, delay -> queue.add(step); delays.add(delay) }, { queue.remove(it) })

        fun runNext() = queue.removeFirst().run()
        fun runAll() { while (queue.isNotEmpty()) runNext() }
    }
}
