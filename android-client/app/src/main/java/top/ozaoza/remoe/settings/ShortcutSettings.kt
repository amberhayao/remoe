package top.ozaoza.remoe.settings

import android.content.Context

/**
 * The shortcut panel's two user-adjustable sizes.
 *
 * Mirrors [KeyboardSettings] **on purpose**. The keyboard solved these same two problems first — a
 * block that got clipped on a short screen, and an area that stayed a fixed share of the screen even
 * when its content was tiny — and the answer there was the same two knobs, so the two panels now
 * behave alike instead of each inventing its own.
 *
 * Both are `null` while the user has never touched the control, which is what lets the panel size
 * itself until told otherwise:
 *
 *  * [scalePercent] — how big one shortcut row is. When unset the panel takes the largest scale at
 *    which every row still fits under the ceiling.
 *  * [overlayPercent] — **the most of the screen height the panel may take**. A ceiling, not a size
 *    to grow into: a panel with three shortcuts hugs three rows instead of leaving the rest empty.
 */
data class ShortcutSettings(
    val scalePercent: Int? = null,
    val overlayPercent: Int? = null,
) {

    init {
        require(scalePercent == null || scalePercent in MIN_PERCENT..MAX_PERCENT) {
            "shortcut scale out of range: $scalePercent"
        }
        require(
            overlayPercent == null || overlayPercent in MIN_OVERLAY_PERCENT..MAX_OVERLAY_PERCENT,
        ) {
            "shortcut overlay out of range: $overlayPercent"
        }
    }

    companion object {
        const val MIN_PERCENT = 60

        /**
         * Up to 180%: on a tablet there is room for rows twice the design size, and the panel is the
         * only thing on screen while it is open.
         */
        const val MAX_PERCENT = 180
        const val DEFAULT_PERCENT = 100

        /** The scale slider's `max`: progress 0 maps to [MIN_PERCENT]. */
        const val SLIDER_SPAN = MAX_PERCENT - MIN_PERCENT

        /** Below this the panel shows barely one row; above it, it owns the screen. */
        const val MIN_OVERLAY_PERCENT = 20
        const val MAX_OVERLAY_PERCENT = 60

        /** The long-standing 45% of the screen height, kept as the default so nothing changes alone. */
        const val DEFAULT_OVERLAY_PERCENT = 45

        fun percentForProgress(progress: Int): Int =
            (MIN_PERCENT + progress).coerceIn(MIN_PERCENT, MAX_PERCENT)

        fun progressForPercent(percent: Int): Int =
            percent.coerceIn(MIN_PERCENT, MAX_PERCENT) - MIN_PERCENT

        fun overlayPercentForProgress(progress: Int): Int =
            (MIN_OVERLAY_PERCENT + progress).coerceIn(MIN_OVERLAY_PERCENT, MAX_OVERLAY_PERCENT)

        fun overlayProgressForPercent(percent: Int): Int =
            percent.coerceIn(MIN_OVERLAY_PERCENT, MAX_OVERLAY_PERCENT) - MIN_OVERLAY_PERCENT
    }
}

/**
 * Persists [ShortcutSettings].
 *
 * Absence of a key is meaningful (`null` = "let the panel decide"), so [save] removes it rather than
 * writing a sentinel — with a sentinel, "back to automatic" would be indistinguishable from "the
 * user picked 100%".
 */
class ShortcutSettingsStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    fun load(): ShortcutSettings = runCatching {
        ShortcutSettings(
            scalePercent = readPercent(KEY_SCALE_PERCENT),
            overlayPercent = readPercent(KEY_OVERLAY_PERCENT),
        )
    }.getOrDefault(ShortcutSettings())

    fun save(settings: ShortcutSettings) {
        val editor = preferences.edit()
        writePercent(editor, KEY_SCALE_PERCENT, settings.scalePercent)
        writePercent(editor, KEY_OVERLAY_PERCENT, settings.overlayPercent)
        editor.apply()
    }

    /** `null` means "never stored", not "stored as zero" — hence [contains] rather than a default. */
    private fun readPercent(key: String): Int? =
        if (preferences.contains(key)) preferences.getInt(key, 0) else null

    private fun writePercent(
        editor: android.content.SharedPreferences.Editor,
        key: String,
        value: Int?,
    ) {
        if (value == null) editor.remove(key) else editor.putInt(key, value)
    }

    private companion object {
        const val PREFERENCES_NAME = "shortcut_panel_settings"
        const val KEY_SCALE_PERCENT = "scale_percent"
        const val KEY_OVERLAY_PERCENT = "overlay_percent"
    }
}
