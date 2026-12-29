package top.ozaoza.remoe.input

import android.view.KeyEvent

/**
 * Maps Android key events and typed characters onto Windows Set-1 scancodes, which is what the
 * remoe control protocol carries for [top.ozaoza.remoe.protocol.InputType.KEYBOARD].
 *
 * The mapping is intentionally layout-independent: it translates *physical* keys (and, for the
 * system-IME text path, US-layout ASCII characters) into the scancode the Host would see from a
 * real keyboard, so modifier combinations such as Ctrl+C arrive as if typed locally.
 */
object AndroidKeyMapper {

    /** A Windows Set-1 key: 7-bit make scancode plus whether the 0xE0 prefix is required. */
    data class WindowsKey(val scanCode: Int, val extended: Boolean = false)

    /** A character plus the modifier state needed to produce it on a US keyboard. */
    data class CharacterKey(val key: WindowsKey, val shift: Boolean = false, val altGr: Boolean = false)

    /** Modifier scancodes used to build shortcut combinations. */
    val LEFT_CTRL = WindowsKey(0x1D)
    val LEFT_SHIFT = WindowsKey(0x2A)
    val LEFT_ALT = WindowsKey(0x38)
    val LEFT_WIN = WindowsKey(0x5B, extended = true)

    /**
     * Right-hand counterparts.
     *
     * They are *distinct* Windows keys, not aliases: the right Ctrl/Alt/Win carry the 0xE0 prefix and
     * the right Shift is scancode 0x36. The on-screen keyboard uses them so its left and right
     * buttons of a pair can be held independently — with both mapping to one key, releasing the left
     * one would silently release the right one too, and the highlight could only ever describe one
     * of them.
     */
    val RIGHT_SHIFT = WindowsKey(0x36)
    val RIGHT_CTRL = WindowsKey(0x1D, extended = true)
    val RIGHT_ALT = WindowsKey(0x38, extended = true)
    val RIGHT_WIN = WindowsKey(0x5C, extended = true)

    private val BY_KEYCODE: Map<Int, WindowsKey> = buildMap {
        // Letters A..Z map to a contiguous run of scancodes starting at 0x10 Q.
        val letters = intArrayOf(
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, // Q W E R T Y U I O P
            0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,       // A S D F G H J K L
            0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32,                   // Z X C V B N M
        )
        for (index in letters.indices) {
            put(KeyEvent.KEYCODE_A + index, WindowsKey(letters[index]))
        }

        // Digits: KEYCODE_0 is physically the '0' key, whose scancode is 0x0B (after 9 = 0x0A).
        val digits = intArrayOf(0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A)
        for (index in digits.indices) {
            put(KeyEvent.KEYCODE_0 + index, WindowsKey(digits[index]))
        }

        put(KeyEvent.KEYCODE_ESCAPE, WindowsKey(0x01))
        put(KeyEvent.KEYCODE_TAB, WindowsKey(0x0F))
        put(KeyEvent.KEYCODE_ENTER, WindowsKey(0x1C))
        put(KeyEvent.KEYCODE_DEL, WindowsKey(0x0E))            // Backspace
        put(KeyEvent.KEYCODE_FORWARD_DEL, WindowsKey(0x53, extended = true))
        put(KeyEvent.KEYCODE_SPACE, WindowsKey(0x39))
        put(KeyEvent.KEYCODE_CAPS_LOCK, WindowsKey(0x3A))
        put(KeyEvent.KEYCODE_SCROLL_LOCK, WindowsKey(0x46))
        put(KeyEvent.KEYCODE_NUM_LOCK, WindowsKey(0x45))
        put(KeyEvent.KEYCODE_MENU, WindowsKey(0x5D, extended = true))

        // Punctuation (US layout positions).
        put(KeyEvent.KEYCODE_MINUS, WindowsKey(0x0C))
        put(KeyEvent.KEYCODE_EQUALS, WindowsKey(0x0D))
        put(KeyEvent.KEYCODE_LEFT_BRACKET, WindowsKey(0x1A))
        put(KeyEvent.KEYCODE_RIGHT_BRACKET, WindowsKey(0x1B))
        put(KeyEvent.KEYCODE_BACKSLASH, WindowsKey(0x2B))
        put(KeyEvent.KEYCODE_SEMICOLON, WindowsKey(0x27))
        put(KeyEvent.KEYCODE_APOSTROPHE, WindowsKey(0x28))
        put(KeyEvent.KEYCODE_GRAVE, WindowsKey(0x29))
        put(KeyEvent.KEYCODE_COMMA, WindowsKey(0x33))
        put(KeyEvent.KEYCODE_PERIOD, WindowsKey(0x34))
        put(KeyEvent.KEYCODE_SLASH, WindowsKey(0x35))

        // Modifiers.
        put(KeyEvent.KEYCODE_SHIFT_LEFT, LEFT_SHIFT)
        put(KeyEvent.KEYCODE_SHIFT_RIGHT, WindowsKey(0x36))
        put(KeyEvent.KEYCODE_CTRL_LEFT, LEFT_CTRL)
        put(KeyEvent.KEYCODE_CTRL_RIGHT, WindowsKey(0x1D, extended = true))
        put(KeyEvent.KEYCODE_ALT_LEFT, LEFT_ALT)
        put(KeyEvent.KEYCODE_ALT_RIGHT, WindowsKey(0x38, extended = true))
        put(KeyEvent.KEYCODE_META_LEFT, LEFT_WIN)
        put(KeyEvent.KEYCODE_META_RIGHT, WindowsKey(0x5C, extended = true))

        // Navigation. The cluster Ins/Del/Home/End/PgUp/PgDn/arrows is extended on Windows.
        put(KeyEvent.KEYCODE_DPAD_UP, WindowsKey(0x48, extended = true))
        put(KeyEvent.KEYCODE_DPAD_DOWN, WindowsKey(0x50, extended = true))
        put(KeyEvent.KEYCODE_DPAD_LEFT, WindowsKey(0x4B, extended = true))
        put(KeyEvent.KEYCODE_DPAD_RIGHT, WindowsKey(0x4D, extended = true))
        put(KeyEvent.KEYCODE_MOVE_HOME, WindowsKey(0x47, extended = true))
        put(KeyEvent.KEYCODE_MOVE_END, WindowsKey(0x4F, extended = true))
        put(KeyEvent.KEYCODE_PAGE_UP, WindowsKey(0x49, extended = true))
        put(KeyEvent.KEYCODE_PAGE_DOWN, WindowsKey(0x51, extended = true))
        put(KeyEvent.KEYCODE_INSERT, WindowsKey(0x52, extended = true))
        put(KeyEvent.KEYCODE_SYSRQ, WindowsKey(0x37, extended = true))   // PrintScreen

        // Function keys F1..F12.
        val functionKeys = intArrayOf(0x3B, 0x3C, 0x3D, 0x3E, 0x44, 0x57, 0x58, 0x64, 0x65, 0x66, 0x67, 0x68)
        for (index in functionKeys.indices) {
            put(KeyEvent.KEYCODE_F1 + index, WindowsKey(functionKeys[index]))
        }

        // Numeric keypad.
        val numpad = intArrayOf(0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49)
        for (index in numpad.indices) {
            put(KeyEvent.KEYCODE_NUMPAD_0 + index, WindowsKey(numpad[index]))
        }
        put(KeyEvent.KEYCODE_NUMPAD_DOT, WindowsKey(0x53))
        put(KeyEvent.KEYCODE_NUMPAD_ADD, WindowsKey(0x4E))
        put(KeyEvent.KEYCODE_NUMPAD_SUBTRACT, WindowsKey(0x4A))
        put(KeyEvent.KEYCODE_NUMPAD_MULTIPLY, WindowsKey(0x37))
        put(KeyEvent.KEYCODE_NUMPAD_DIVIDE, WindowsKey(0x35, extended = true))
        put(KeyEvent.KEYCODE_NUMPAD_ENTER, WindowsKey(0x1C, extended = true))
    }

    /** Translates an Android [KeyEvent] key code, returning null when the Host has no equivalent. */
    fun fromKeyCode(keyCode: Int): WindowsKey? = BY_KEYCODE[keyCode]

    /**
     * Translates a raw [KeyEvent] into the key that should be sent to the Host, honouring Shift.
     *
     * Used by the type-in panel for the non-printing keys an IME delivers as key events (Enter, Tab,
     * Escape, the arrows, Backspace). When a shifted *character* is discoverable from the event it is
     * sent as its printable US key with Shift held, so `Shift+1` reaches the desktop as `!` rather
     * than as a bare `1`.
     */
    fun fromKeyEvent(event: KeyEvent): WindowsKey? {
        val keyCode = event.keyCode
        if (keyCode == KeyEvent.KEYCODE_UNKNOWN) return null
        val shifted = event.isShiftPressed
        if (shifted) {
            val unicode = event.unicodeChar
            if (unicode != 0) {
                val character = unicode.toChar()
                // Only use the shift-aware character path when it yields a *different* key than the
                // unshifted mapping; otherwise a plain Shift+A would lose the letter.
                val mapped = fromCharacter(character)
                if (mapped != null && mapped.shift) return mapped.key
            }
        }
        return BY_KEYCODE[keyCode]
    }

    /**
     * Translates a character produced by an IME into the US-layout key that types it. Returns null
     * for non-ASCII input (CJK, emoji, ...), which cannot be represented as a scancode.
     */
    fun fromCharacter(character: Char): CharacterKey? {
        if (character.code > 0x7F) return null
        return when (character) {
            in 'a'..'z' -> CharacterKey(WindowsKey(LETTER_BASE[character - 'a']))
            in 'A'..'Z' -> CharacterKey(WindowsKey(LETTER_BASE[character - 'A']), shift = true)
            in '0'..'9' -> CharacterKey(WindowsKey(DIGIT_BASE[if (character == '0') 9 else character - '1']))
            ' ' -> CharacterKey(WindowsKey(0x39))
            '\n', '\r' -> CharacterKey(WindowsKey(0x1C))
            '\t' -> CharacterKey(WindowsKey(0x0F))
            '\b' -> CharacterKey(WindowsKey(0x0E))
            '-' -> CharacterKey(WindowsKey(0x0C))
            '_' -> CharacterKey(WindowsKey(0x0C), shift = true)
            '=' -> CharacterKey(WindowsKey(0x0D))
            '+' -> CharacterKey(WindowsKey(0x0D), shift = true)
            '[' -> CharacterKey(WindowsKey(0x1A))
            '{' -> CharacterKey(WindowsKey(0x1A), shift = true)
            ']' -> CharacterKey(WindowsKey(0x1B))
            '}' -> CharacterKey(WindowsKey(0x1B), shift = true)
            '\\' -> CharacterKey(WindowsKey(0x2B))
            '|' -> CharacterKey(WindowsKey(0x2B), shift = true)
            ';' -> CharacterKey(WindowsKey(0x27))
            ':' -> CharacterKey(WindowsKey(0x27), shift = true)
            '\'' -> CharacterKey(WindowsKey(0x28))
            '"' -> CharacterKey(WindowsKey(0x28), shift = true)
            '`' -> CharacterKey(WindowsKey(0x29))
            '~' -> CharacterKey(WindowsKey(0x29), shift = true)
            ',' -> CharacterKey(WindowsKey(0x33))
            '<' -> CharacterKey(WindowsKey(0x33), shift = true)
            '.' -> CharacterKey(WindowsKey(0x34))
            '>' -> CharacterKey(WindowsKey(0x34), shift = true)
            '/' -> CharacterKey(WindowsKey(0x35))
            '?' -> CharacterKey(WindowsKey(0x35), shift = true)
            '!' -> CharacterKey(WindowsKey(0x02), shift = true)
            '@' -> CharacterKey(WindowsKey(0x03), shift = true)
            '#' -> CharacterKey(WindowsKey(0x04), shift = true)
            '$' -> CharacterKey(WindowsKey(0x05), shift = true)
            '%' -> CharacterKey(WindowsKey(0x06), shift = true)
            '^' -> CharacterKey(WindowsKey(0x07), shift = true)
            '&' -> CharacterKey(WindowsKey(0x08), shift = true)
            '*' -> CharacterKey(WindowsKey(0x09), shift = true)
            '(' -> CharacterKey(WindowsKey(0x0A), shift = true)
            ')' -> CharacterKey(WindowsKey(0x0B), shift = true)
            else -> null
        }
    }

    private val LETTER_BASE = intArrayOf(
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    )

    // Index 0..9 corresponds to '1'..'9','0' (the '0' key sits after '9' at 0x0B).
    private val DIGIT_BASE = intArrayOf(0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B)
}
