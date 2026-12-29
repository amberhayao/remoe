package top.ozaoza.remoe.settings

import android.content.Context

/**
 * The on-screen keyboard's two user-adjustable sizes.
 *
 * Both are `null` while the user has never touched the control, which is what lets the keyboard size
 * itself until told otherwise:
 *
 *  * [scalePercent] — how big one key is, relative to the design size. When unset, the keyboard picks
 *    the largest scale at which it still fits the room it has (see `KeyboardScale.fitPercent`).
 *  * [overlayPercent] — **the most of the screen height the keyboard area may take**. When unset the
 *    keyboard keeps the historical default (206dp in landscape, 40% in the portrait viewing mode), so
 *    nothing changes for anyone who never touches the control.
 *
 * As soon as a slider is moved the choice sticks, and it is remembered across sessions — this
 * keyboard is used on phones, tablets and foldables, and a size that suits one is wrong on another.
 */
data class KeyboardSettings(
    val scalePercent: Int? = null,
    val overlayPercent: Int? = null,
) {

    init {
        require(scalePercent == null || scalePercent in MIN_PERCENT..MAX_PERCENT) {
            "keyboard scale out of range: $scalePercent"
        }
        require(
            overlayPercent == null || overlayPercent in MIN_OVERLAY_PERCENT..MAX_OVERLAY_PERCENT,
        ) {
            "keyboard overlay out of range: $overlayPercent"
        }
    }

    companion object {
        const val MIN_PERCENT = 50

        /**
         * 200% is roughly a 64dp-tall key — near the ceiling of what is comfortable to hit. The reason
         * to go past 100% at all is a tablet with room to spare: the slider used to stop at 130%, so a
         * large screen could not be filled however much space it had.
         */
        const val MAX_PERCENT = 200
        const val DEFAULT_PERCENT = 100

        /** The scale slider's `max`: progress 0 maps to [MIN_PERCENT]. */
        const val SLIDER_SPAN = MAX_PERCENT - MIN_PERCENT

        /** Below this the area shows barely two rows; above it the keyboard owns the screen. */
        const val MIN_OVERLAY_PERCENT = 20
        const val MAX_OVERLAY_PERCENT = 50

        /**
         * Landscape stops earlier than portrait: there the keyboard sits on top of the desktop, while
         * in the portrait viewing mode it only eats into the black letterbox band.
         */
        const val MAX_OVERLAY_PERCENT_LANDSCAPE = 45

        /** The long-standing landscape height, kept as the default so nothing changes by itself. */
        const val DEFAULT_OVERLAY_HEIGHT_DP_LANDSCAPE = 206
        const val DEFAULT_OVERLAY_PERCENT_PORTRAIT = 40

        fun percentForProgress(progress: Int): Int =
            (MIN_PERCENT + progress).coerceIn(MIN_PERCENT, MAX_PERCENT)

        fun progressForPercent(percent: Int): Int =
            percent.coerceIn(MIN_PERCENT, MAX_PERCENT) - MIN_PERCENT

        fun overlayPercentForProgress(progress: Int, maxPercent: Int): Int =
            (MIN_OVERLAY_PERCENT + progress).coerceIn(MIN_OVERLAY_PERCENT, maxPercent)

        /** Progress span of the overlay slider for the current orientation's ceiling. */
        fun overlaySpan(maxPercent: Int): Int = (maxPercent - MIN_OVERLAY_PERCENT).coerceAtLeast(1)

        fun overlayProgressForPercent(percent: Int, maxPercent: Int): Int =
            percent.coerceIn(MIN_OVERLAY_PERCENT, maxPercent) - MIN_OVERLAY_PERCENT
    }
}

/**
 * Persists [KeyboardSettings].
 *
 * Absence of a key is meaningful (`null` = "let the keyboard decide"), so [save] removes it rather
 * than writing a sentinel value — with a sentinel, "back to automatic" would be indistinguishable
 * from "the user picked 100%".
 */
class KeyboardSettingsStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    fun load(): KeyboardSettings = KeyboardSettings(
        scalePercent = readPercent(KEY_SCALE_PERCENT)?.coerceIn(
            KeyboardSettings.MIN_PERCENT,
            KeyboardSettings.MAX_PERCENT,
        ),
        overlayPercent = readPercent(KEY_OVERLAY_PERCENT)?.coerceIn(
            KeyboardSettings.MIN_OVERLAY_PERCENT,
            KeyboardSettings.MAX_OVERLAY_PERCENT,
        ),
    )

    fun save(settings: KeyboardSettings) {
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
        const val PREFERENCES_NAME = "keyboard_settings"
        const val KEY_SCALE_PERCENT = "scale_percent"
        const val KEY_OVERLAY_PERCENT = "overlay_percent"
    }
}
