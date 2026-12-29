package top.ozaoza.remoe.settings

import android.content.Context
import top.ozaoza.remoe.input.KeyShortcut

/** Persists the user's remote shortcut buttons as newline-separated compact records. */
class ShortcutStore(context: Context) {
    private val preferences =
        context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    /** Returns the saved shortcuts, or [KeyShortcut.DEFAULTS] the first time. */
    fun load(): List<KeyShortcut> {
        val stored = preferences.getString(KEY_SHORTCUTS, null) ?: return KeyShortcut.DEFAULTS
        return decode(stored)
    }

    fun save(shortcuts: List<KeyShortcut>) {
        preferences.edit().putString(KEY_SHORTCUTS, encode(shortcuts)).apply()
    }

    fun resetToDefaults(): List<KeyShortcut> {
        preferences.edit().remove(KEY_SHORTCUTS).apply()
        return KeyShortcut.DEFAULTS
    }

    private fun encode(shortcuts: List<KeyShortcut>): String =
        shortcuts.joinToString("\n") { it.encode() }

    private fun decode(text: String): List<KeyShortcut> =
        text.split('\n').mapNotNull { line -> KeyShortcut.decode(line) }

    private companion object {
        const val PREFERENCES_NAME = "remoe_shortcuts"
        const val KEY_SHORTCUTS = "shortcuts_v1"
    }
}
