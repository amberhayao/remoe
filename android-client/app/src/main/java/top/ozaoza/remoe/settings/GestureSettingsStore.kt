package top.ozaoza.remoe.settings

import android.content.Context

/**
 * Tunables for the touch gestures and for the input mode itself.
 *
 * The wheel step is a matter of taste (a trackpad-feel is a small number, a mouse-wheel-feel is a
 * large one), so it is exposed to the user instead of being baked in.
 *
 * ## Why [directInput] is a *stored* setting
 *
 * Direct touch is what the user reaches for first — the finger goes where it points, no virtual
 * mouse in between — so it is the default. But "default" and "always" are different promises: a
 * user who deliberately switched to trackpad mode because they are driving a menu with a
 * thumb-anchor would be thrown back into direct touch on every relaunch, and would reasonably
 * conclude the button does not work. So the *first* launch is direct touch, and every launch after
 * that is whatever the user last chose. The default lives in the default value, not in a reset.
 */
data class GestureSettings(
    /**
     * Multiplier from finger drag distance (px) to wheel units.
     *
     * A Windows wheel notch is 120 units, so 3 means a 40 px drag is one notch — close to the feel
     * of a laptop trackpad. Bounded to keep a mis-tuned value from making the wheel unusable.
     */
    val scrollStep: Int = DEFAULT_SCROLL_STEP,
    /**
     * True = direct touch (finger points at the desktop), false = trackpad (finger drives a cursor).
     *
     * ★ [DEFAULT_DIRECT_INPUT] is true — see the class comment for why that is a default and not a
     *   hard-coded mode.
     */
    val directInput: Boolean = DEFAULT_DIRECT_INPUT,
    /** True = use second-tap hold to drag; false = the existing long-press trackpad profile. */
    val classicTrackpad: Boolean = false,
    /** True = keep viewport panning bounded; false = the existing free-panning policy. */
    val boundedPan: Boolean = false,
) {
    init {
        require(scrollStep in MIN_SCROLL_STEP..MAX_SCROLL_STEP)
    }

    /** The value the engines actually want: a float multiplier. */
    val scrollScale: Float get() = scrollStep.toFloat()

    companion object {
        const val DEFAULT_SCROLL_STEP = 3
        const val MIN_SCROLL_STEP = 1
        const val MAX_SCROLL_STEP = 12

        /**
         * A fresh install is in **direct touch** mode.
         *
         * ★ This is the user's explicit ask (2026-10-05). It is only the *first* launch: the store
         *   remembers the choice from then on, so switching to trackpad mode is not silently undone
         *   by restarting the app.
         */
        const val DEFAULT_DIRECT_INPUT = true

        /** Labelled steps offered in the settings panel, from gentlest to fastest. */
        val SCROLL_STEPS = intArrayOf(1, 2, 3, 4, 6, 8, 12)

        fun label(step: Int): String = when (step) {
            1 -> "1 · 很慢"
            2 -> "2 · 慢"
            3 -> "3 · 标准"
            4 -> "4 · 稍快"
            6 -> "6 · 快"
            8 -> "8 · 很快"
            12 -> "12 · 最快"
            else -> step.toString()
        }
    }
}

class GestureSettingsStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    fun load(): GestureSettings = runCatching {
        GestureSettings(
            scrollStep = preferences
                .getInt(KEY_SCROLL_STEP, GestureSettings.DEFAULT_SCROLL_STEP)
                .coerceIn(GestureSettings.MIN_SCROLL_STEP, GestureSettings.MAX_SCROLL_STEP),
            // ★ `getBoolean` with a default is also what makes "never chosen" and "chosen false" the
            //   same read when the explicit choice equals the default.
            directInput = preferences.getBoolean(
                KEY_DIRECT_INPUT,
                GestureSettings.DEFAULT_DIRECT_INPUT,
            ),
            classicTrackpad = preferences.getBoolean(KEY_CLASSIC_TRACKPAD, false),
            boundedPan = preferences.getBoolean(KEY_BOUNDED_PAN, false),
        )
    }.getOrDefault(GestureSettings())

    fun save(settings: GestureSettings) {
        preferences.edit()
            .putInt(KEY_SCROLL_STEP, settings.scrollStep)
            .putBoolean(KEY_DIRECT_INPUT, settings.directInput)
            .putBoolean(KEY_CLASSIC_TRACKPAD, settings.classicTrackpad)
            .putBoolean(KEY_BOUNDED_PAN, settings.boundedPan)
            .apply()
    }

    private companion object {
        const val PREFERENCES_NAME = "gesture_settings"
        const val KEY_SCROLL_STEP = "scroll_step"
        const val KEY_DIRECT_INPUT = "direct_input"
        const val KEY_CLASSIC_TRACKPAD = "classic_trackpad"
        const val KEY_BOUNDED_PAN = "bounded_pan"
    }
}
