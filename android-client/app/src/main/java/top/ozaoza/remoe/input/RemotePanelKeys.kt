package top.ozaoza.remoe.input

import android.view.KeyEvent.*

internal data class RemotePanelKey(val label: String, val code: Int?, val units: Float = 1f)

internal data class RemotePanelShortcut(val label: String, val codes: List<Int>)

internal object RemotePanelKeys {
    val modifiers = linkedMapOf(
        KEYCODE_CTRL_LEFT to "Ctrl", KEYCODE_CTRL_RIGHT to "右 Ctrl",
        KEYCODE_SHIFT_LEFT to "Shift", KEYCODE_SHIFT_RIGHT to "右 Shift",
        KEYCODE_ALT_LEFT to "Alt", KEYCODE_ALT_RIGHT to "右 Alt",
        KEYCODE_META_LEFT to "Win", KEYCODE_META_RIGHT to "右 Win",
    )

    private fun key(label: String, code: Int, units: Float = 1f) = RemotePanelKey(label, code, units)
    private fun letters(row: String) = row.map { key(it.toString(), KEYCODE_A + (it - 'A')) }
    private fun digits(row: String, zero: Int) = row.map { key(it.toString(), zero + (it - '0')) }

    val main = listOf(
        listOf(key("Esc", KEYCODE_ESCAPE, 1.5f)) + (0..11).map { key("F${it + 1}", KEYCODE_F1 + it) },
        listOf(key("`", KEYCODE_GRAVE)) + digits("1234567890", KEYCODE_0) + listOf(
            key("-", KEYCODE_MINUS), key("=", KEYCODE_EQUALS), key("⌫", KEYCODE_DEL, 1.5f),
        ),
        listOf(key("Tab", KEYCODE_TAB, 1.5f)) + letters("QWERTYUIOP") + listOf(
            key("[", KEYCODE_LEFT_BRACKET), key("]", KEYCODE_RIGHT_BRACKET), key("\\", KEYCODE_BACKSLASH),
        ),
        listOf(key("Caps", KEYCODE_CAPS_LOCK, 1.75f)) + letters("ASDFGHJKL") + listOf(
            key(";", KEYCODE_SEMICOLON), key("'", KEYCODE_APOSTROPHE), key("Enter", KEYCODE_ENTER, 2.75f),
        ),
        listOf(key("Shift", KEYCODE_SHIFT_LEFT, 2.25f)) + letters("ZXCVBNM") + listOf(
            key(",", KEYCODE_COMMA), key(".", KEYCODE_PERIOD), key("/", KEYCODE_SLASH),
            key("Shift", KEYCODE_SHIFT_RIGHT, 2.25f),
        ),
        listOf(
            key("Ctrl", KEYCODE_CTRL_LEFT, 1.5f), key("Win", KEYCODE_META_LEFT),
            key("Alt", KEYCODE_ALT_LEFT, 1.25f), key("空格", KEYCODE_SPACE, 5.5f),
            key("Alt", KEYCODE_ALT_RIGHT, 1.25f), key("Win", KEYCODE_META_RIGHT),
            key("菜单", KEYCODE_MENU, 1.5f), key("Ctrl", KEYCODE_CTRL_RIGHT, 1.5f),
        ),
    )
    val navigation = listOf(
        listOf(key("PrtSc", KEYCODE_SYSRQ), key("ScrLk", KEYCODE_SCROLL_LOCK)),
        listOf(key("Ins", KEYCODE_INSERT), key("Home", KEYCODE_MOVE_HOME), key("PgUp", KEYCODE_PAGE_UP)),
        listOf(key("Del", KEYCODE_FORWARD_DEL), key("End", KEYCODE_MOVE_END), key("PgDn", KEYCODE_PAGE_DOWN)),
        listOf(RemotePanelKey("", null), key("↑", KEYCODE_DPAD_UP)),
        listOf(key("←", KEYCODE_DPAD_LEFT), key("↓", KEYCODE_DPAD_DOWN), key("→", KEYCODE_DPAD_RIGHT)),
    )
    val numpad = listOf(
        listOf(key("Num", KEYCODE_NUM_LOCK), key("/", KEYCODE_NUMPAD_DIVIDE),
            key("*", KEYCODE_NUMPAD_MULTIPLY), key("-", KEYCODE_NUMPAD_SUBTRACT)),
        digits("789", KEYCODE_NUMPAD_0) + key("+", KEYCODE_NUMPAD_ADD),
        digits("456", KEYCODE_NUMPAD_0),
        digits("123", KEYCODE_NUMPAD_0) + key("Ent", KEYCODE_NUMPAD_ENTER),
        listOf(key("0", KEYCODE_NUMPAD_0, 2f), key(".", KEYCODE_NUMPAD_DOT)),
    )

    val picker = buildMap {
        for (key in main.flatten() + navigation.flatten()) {
            val code = key.code ?: continue
            if (code !in modifiers) put(code, if (code == KEYCODE_DEL) "退格" else key.label)
        }
        for (key in numpad.flatten()) key.code?.let { put(it, "数字键盘 ${key.label}") }
    }
    val byWindows = (picker.keys + modifiers.keys).mapNotNull { code ->
        AndroidKeyMap.windowsKey(code)?.let { it to code }
    }.toMap()

    fun validChord(codes: List<Int>): Boolean = codes.isNotEmpty() &&
        codes.size <= modifiers.size + 1 && codes.toSet().size == codes.size &&
        codes.dropLast(1).all { it in modifiers } &&
        (codes.last() in picker || codes.last() in modifiers)

    fun describe(codes: List<Int>): String =
        codes.joinToString("+") { modifiers[it] ?: picker.getValue(it) }

    private fun shortcut(label: String, vararg codes: Int) = RemotePanelShortcut(label, codes.toList())

    val defaults = listOf(
        shortcut("复制 Ctrl+C", KEYCODE_CTRL_LEFT, KEYCODE_C),
        shortcut("粘贴 Ctrl+V", KEYCODE_CTRL_LEFT, KEYCODE_V),
        shortcut("剪切 Ctrl+X", KEYCODE_CTRL_LEFT, KEYCODE_X),
        shortcut("全选 Ctrl+A", KEYCODE_CTRL_LEFT, KEYCODE_A),
        shortcut("撤销 Ctrl+Z", KEYCODE_CTRL_LEFT, KEYCODE_Z),
        shortcut("保存 Ctrl+S", KEYCODE_CTRL_LEFT, KEYCODE_S),
        shortcut("Alt+Tab", KEYCODE_ALT_LEFT, KEYCODE_TAB),
        shortcut("Win", KEYCODE_META_LEFT),
        shortcut("截图 Win+Shift+S", KEYCODE_META_LEFT, KEYCODE_SHIFT_LEFT, KEYCODE_S),
        shortcut("锁屏 Win+L", KEYCODE_META_LEFT, KEYCODE_L),
        shortcut("Esc", KEYCODE_ESCAPE), shortcut("Enter", KEYCODE_ENTER), shortcut("Tab", KEYCODE_TAB),
        shortcut("Backspace", KEYCODE_DEL), shortcut("Del", KEYCODE_FORWARD_DEL),
        shortcut("↑", KEYCODE_DPAD_UP), shortcut("↓", KEYCODE_DPAD_DOWN),
        shortcut("←", KEYCODE_DPAD_LEFT), shortcut("→", KEYCODE_DPAD_RIGHT),
    )
}
