package top.ozaoza.remoe.settings

import android.content.Context
import top.ozaoza.remoe.input.AndroidKeyMap
import top.ozaoza.remoe.input.RemotePanelKeys
import top.ozaoza.remoe.input.RemotePanelShortcut
import top.ozaoza.remoe.input.WindowsKey

internal data class KeyPanelSize(val scale: Int? = null, val height: Int? = null)

internal object KeyPanelSizing {
    const val MIN_SCALE = 50
    const val MAX_SCALE = 200
    const val MIN_HEIGHT = 20
    const val MAX_HEIGHT = 50

    fun cap(windowHeight: Int, percent: Int): Int =
        (windowHeight.coerceAtLeast(0).toLong() * percent.coerceIn(MIN_HEIGHT, MAX_HEIGHT) / 100).toInt()

    fun fit(availablePixels: Int, designPixels: Int): Int =
        if (designPixels <= 0) 100 else (availablePixels.toLong() * 100 / designPixels)
            .coerceIn(MIN_SCALE.toLong(), 100L).toInt()
}

internal object KeyPanelShortcutCodec {
    const val MAX_LABEL = 48
    const val MAX_SHORTCUTS = 64

    fun label(text: String): String = text.replace('|', '｜').map {
        if (it.isISOControl() || it == '\u2028' || it == '\u2029') ' ' else it
    }.joinToString("").trim().take(MAX_LABEL)

    // Keep the existing custom client format: label|Set-1[:e],Set-1[:e].
    fun encode(shortcuts: List<RemotePanelShortcut>): String = shortcuts.take(MAX_SHORTCUTS)
        .filter { RemotePanelKeys.validChord(it.codes) }.joinToString("\n") { shortcut ->
            val keys = shortcut.codes.joinToString(",") { code ->
                val key = requireNotNull(AndroidKeyMap.windowsKey(code))
                key.scanCode.toString() + if (key.extended) ":e" else ""
            }
            "${label(shortcut.label).ifEmpty { RemotePanelKeys.describe(shortcut.codes) }}|$keys"
        }

    fun decode(stored: String): List<RemotePanelShortcut> = stored.lineSequence().mapNotNull(::decodeLine)
        .take(MAX_SHORTCUTS).toList()

    private fun decodeLine(line: String): RemotePanelShortcut? {
        val separator = line.indexOf('|')
        if (separator <= 0) return null
        val tokens = line.substring(separator + 1).split(',', limit = RemotePanelKeys.modifiers.size + 2)
        val codes = tokens.map { raw ->
            val token = raw.trim()
            val scan = token.removeSuffix(":e").toIntOrNull() ?: return null
            RemotePanelKeys.byWindows[WindowsKey(scan, token.endsWith(":e"))] ?: return null
        }
        if (!RemotePanelKeys.validChord(codes)) return null
        return RemotePanelShortcut(label(line.substring(0, separator)).ifEmpty { RemotePanelKeys.describe(codes) }, codes)
    }
}

internal class KeyPanelSettings(context: Context) {
    private val shortcuts = context.getSharedPreferences("remoe_shortcuts", Context.MODE_PRIVATE)
    private val keyboardSize = context.getSharedPreferences("keyboard_settings", Context.MODE_PRIVATE)
    private val shortcutSize = context.getSharedPreferences("shortcut_panel_settings", Context.MODE_PRIVATE)

    fun loadSize(keyboard: Boolean): KeyPanelSize {
        val values = (if (keyboard) keyboardSize else shortcutSize).all
        return KeyPanelSize(
            scale = (values[SCALE] as? Int)?.coerceIn(KeyPanelSizing.MIN_SCALE, KeyPanelSizing.MAX_SCALE),
            height = (values[HEIGHT] as? Int)?.coerceIn(KeyPanelSizing.MIN_HEIGHT, KeyPanelSizing.MAX_HEIGHT),
        )
    }

    fun saveSize(keyboard: Boolean, size: KeyPanelSize) {
        (if (keyboard) keyboardSize else shortcutSize).edit().apply {
            size.scale?.let { putInt(SCALE, it) } ?: remove(SCALE)
            size.height?.let { putInt(HEIGHT, it) } ?: remove(HEIGHT)
        }.apply()
    }

    fun loadShortcuts(): List<RemotePanelShortcut> {
        val serialized = shortcuts.all[SHORTCUTS] as? String ?: return RemotePanelKeys.defaults
        if (serialized.isEmpty()) return emptyList()
        return KeyPanelShortcutCodec.decode(serialized).ifEmpty { RemotePanelKeys.defaults }
    }

    fun saveShortcuts(items: List<RemotePanelShortcut>) {
        shortcuts.edit().putString(SHORTCUTS, KeyPanelShortcutCodec.encode(items)).apply()
    }

    fun resetShortcuts() {
        shortcuts.edit().remove(SHORTCUTS).apply()
    }

    private companion object {
        const val SCALE = "scale_percent"
        const val HEIGHT = "overlay_percent"
        const val SHORTCUTS = "shortcuts_v1"
    }
}
