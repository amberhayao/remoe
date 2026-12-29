package top.ozaoza.remoe.input

import android.content.Context
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.text.TextUtils
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.ViewGroup.MarginLayoutParams
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.max
import top.ozaoza.remoe.input.AndroidKeyMapper.WindowsKey
import top.ozaoza.remoe.settings.KeyboardSettings
import top.ozaoza.remoe.settings.KeyboardSettingsStore

/**
 * Full US-layout on-screen keyboard.
 *
 * Three independent blocks sit side by side so every key is reachable:
 *
 *  1. the main typing block (Esc, F1..F12, digits, QWERTY, punctuation, space, modifiers),
 *  2. the editing / navigation cluster — Ins/Del/Home/End/PgUp/PgDn/PrintScreen **plus the arrow
 *     keys**, arranged the way a real keyboard arranges them (arrows under Del/End/PgDn, sharing
 *     that cluster's three columns) and therefore sitting next to the numeric keypad,
 *  3. a numeric keypad.
 *
 * ## Fitting a short screen
 *
 * The keyboard is wider and taller than a landscape phone, and the old revision dealt with that by
 * **clipping**: it drew at the design size and let the container cut off whatever did not fit — on
 * a short screen that was the bottom row, so Ctrl / Win / Alt / Space were simply not on screen.
 *
 * Now it adapts, in two independent ways:
 *
 *  * **scale** — on first use the keyboard picks the largest scale at which the whole thing fits
 *    ([KeyboardScale.fitPercent]), and the slider in the header lets the user override it; the choice
 *    is remembered (see [KeyboardSettingsStore]). Scale applies to key width, key height and the
 *    gaps between them, so the block grows and shrinks as one piece;
 *  * **pan** — the [PanContainer] below the header scrolls **both axes**, so even at 130% every key
 *    can be dragged into view.
 *
 * ★ Modifiers behave like *real modifier keys*, not like a chord builder. Tapping Ctrl/Shift/Alt/Win
 * sends a key-**down** straight away and the Host holds it down; tapping it again sends the key-up.
 * Ctrl → C → Ctrl is then exactly what it is on a desktop keyboard, and Ctrl+Shift, a lone Shift
 * that stays in effect for a later mouse drag, and Win+R all work — because the desktop genuinely is
 * in that modifier state while the rest of the combination is tapped.
 *
 * Why it is written this way: an earlier revision armed modifiers locally and shipped the whole
 * chord in one burst when the next key was tapped. A burst cannot produce a modifier *state*, so
 * nothing was ever held on the desktop; the two-modifier case depended on tapping both modifiers
 * and then the main key with no press ever visible in between; and a modifier on its own had no
 * effect at all ("tap Shift" did nothing). Those three symptoms are one design mistake, and the fix
 * is to press the key when the user presses it.
 */
class OnScreenKeyboardView(context: Context) : LinearLayout(context) {

    /**
     * Called for a normal key tap.
     *
     * Anything currently held on the Host (see [onModifierDown]) is still held, so a plain tap *is*
     * the combination — no separate chord callback is needed.
     */
    var onKey: ((WindowsKey) -> Unit)? = null

    /** Called when a modifier must go **down and stay down** on the Host. */
    var onModifierDown: ((WindowsKey) -> Unit)? = null

    /** Called when a modifier the Host is holding must be released. */
    var onModifierUp: ((WindowsKey) -> Unit)? = null

    /** Called when the user taps the header's close button. */
    var onDismiss: (() -> Unit)? = null

    /**
     * Called when the keyboard needs the host of this view to re-measure the space it is given.
     *
     * Two size controls live in the header, and both can change how tall the keyboard wants to be:
     * the scale changes the content, the area slider changes the ceiling. The owner re-runs
     * [preferredOverlayHeightPx] and resizes this view — which is what makes the change take effect
     * while the user is dragging, instead of on the next unrelated layout pass.
     */
    var onHeightRequest: (() -> Unit)? = null

    private class KeyDef(
        val label: String,
        val key: WindowsKey,
        val units: Float = 1f,
        val modifier: Boolean = false,
        val textSize: Float = 10.5f,
        /** A real-keyboard gap: participates in layout, but is not a key and cannot be tapped. */
        val spacer: Boolean = false,
    )

    private class KeyboardBlock(val columns: List<List<KeyDef>>) {
        val widthUnits: Float = columns.firstOrNull()?.sumOf { it.units.toDouble() }?.toFloat() ?: 0f
        val rowCount: Int get() = columns.size
    }

    /** Modifiers currently held down on the Host, in the order the user pressed them. */
    private val heldModifiers = LinkedHashSet<WindowsKey>()
    private val modifierButtons = LinkedHashMap<WindowsKey, Button>()

    private val settingsStore = KeyboardSettingsStore(context)

    private val stored = settingsStore.load()

    /** The user's chosen key size, or `null` while the keyboard is still sizing itself. */
    private var userPercent: Int? = stored.scalePercent

    /** The user's chosen ceiling on the keyboard area, or `null` for the built-in default. */
    private var userOverlayPercent: Int? = stored.overlayPercent

    private lateinit var headerRow: LinearLayout
    private lateinit var hintView: TextView
    private lateinit var scaleLabel: TextView
    private lateinit var scaleSlider: SeekBar
    private lateinit var overlayLabel: TextView
    private lateinit var overlaySlider: SeekBar
    private lateinit var pan: PanContainer

    /** Height the keyboard asked its owner for on the last layout pass. */
    private var lastContentHeightPx = 0

    /**
     * One entry per laid-out row.
     *
     * [childUnits] has exactly one entry per child view of [row], so it is always safe to index it
     * with a child index. A negative value marks the trailing padding spacer of that row (no key
     * chrome, and — unlike a real key — no start margin).
     */
    private class RowHandle(
        val row: LinearLayout,
        val childUnits: FloatArray,
        val isFirstRow: Boolean,
    )

    private val rowHandles = mutableListOf<RowHandle>()
    private var lastAppliedKeyUnit = -1
    private var lastAppliedPercent = -1

    init {
        orientation = VERTICAL
        setBackgroundColor(Color.argb(244, 10, 13, 18))
        setPadding(dp(6), dp(4), dp(6), dp(6))

        addHeader()
        pan = PanContainer(context).apply { addView(buildKeyboardRow()) }
        addView(
            pan,
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                .apply { topMargin = dp(KEY_GAP_DP) },
        )
        addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> applyKeySize() }
    }

    /**
     * Releases every modifier the Host is holding.
     *
     * ★ Must be called whenever the keyboard stops being usable — hidden, replaced by another panel,
     * or the session torn down. Now that a modifier really is held on the desktop, skipping this
     * leaves Ctrl/Shift/Alt/Win stuck down with nothing on screen explaining why every later
     * keystroke acts as a shortcut.
     */
    fun releaseModifiers() {
        if (heldModifiers.isEmpty()) return
        val releasing = heldModifiers.toList()
        heldModifiers.clear()
        refreshModifierButtons()
        releasing.forEach { onModifierUp?.invoke(it) }
    }

    /**
     * Sizes every key from the space actually available, at the current scale.
     *
     * The scale comes from the user's slider, or — until they touch it — from the largest value at
     * which the whole keyboard still fits. Only the *content* height is used for that decision
     * (viewport height minus header and padding), never the [PanContainer]'s own height: the
     * container's height depends on the content, so using it would make the calculation feed back
     * into itself and oscillate between two scales.
     */
    private fun applyKeySize() {
        val available = width - paddingLeft - paddingRight
        if (available <= 0) return
        val allBlocks = blocks()
        val totalUnits = allBlocks.sumOf { it.widthUnits.toDouble() }.toFloat()
        if (totalUnits <= 0f) return

        val density = resources.displayMetrics.density
        val rowHeightFull = dp(KEY_HEIGHT_DP)
        val gapFull = dp(KEY_GAP_DP)
        val rows = allBlocks.maxOf { it.rowCount }
        val contentAtFull = KeyboardScale.contentHeight(rowHeightFull, gapFull, rows, 100)

        val headerHeight = if (headerRow.height > 0) headerRow.height else dp(HEADER_HEIGHT_DP)
        val screenHeight = screenHeightPx()
        val overlayPercent = effectiveOverlayPercent(screenHeight)

        // ★ The scale is fitted against the *ceiling* — the most of the screen the user allows — and
        //   never against this view's own height. The height is derived from the content, so using it
        //   here would feed the result back into its own input and make the scale oscillate.
        val ceiling = if (screenHeight > 0) screenHeight * overlayPercent / 100 else height
        val availableForContent = ceiling - paddingTop - paddingBottom - headerHeight - gapFull
        val percent = userPercent
            ?: KeyboardScale.fitPercent(availableForContent, contentAtFull)

        val blockGaps = dp(BLOCK_GAP_DP) * (allBlocks.size - 1)
        val rowGaps = gapFull * (MAX_ROW_KEYS - 1)
        val fullUnit = max(
            MIN_KEY_UNIT_DP * density,
            (available - blockGaps - rowGaps) / totalUnits,
        )
        val keyUnit = KeyboardScale.scalePx(fullUnit.toInt(), percent)
        val rowHeight = KeyboardScale.scalePx(rowHeightFull, percent)
        val gap = KeyboardScale.scalePx(gapFull, percent)

        // Keep both sliders in step with what is actually in use — including the automatic values, so
        // the user can read the current numbers before deciding to change them. The overlay slider's
        // range depends on the orientation, so its span is refreshed here as well.
        val maxOverlay = maxOverlayPercent()
        val overlaySpan = KeyboardSettings.overlaySpan(maxOverlay)
        val overlayProgress = KeyboardSettings.overlayProgressForPercent(overlayPercent, maxOverlay)
        if (overlaySlider.max != overlaySpan) overlaySlider.max = overlaySpan
        if (overlaySlider.progress != overlayProgress) overlaySlider.progress = overlayProgress
        val overlayText = "$overlayPercent%"
        if (overlayLabel.text.toString() != overlayText) overlayLabel.text = overlayText

        val scaleText = "$percent%"
        if (scaleLabel.text.toString() != scaleText) scaleLabel.text = scaleText
        val progress = KeyboardSettings.progressForPercent(percent)
        if (scaleSlider.progress != progress) scaleSlider.progress = progress

        if (keyUnit == lastAppliedKeyUnit && percent == lastAppliedPercent) return
        lastAppliedKeyUnit = keyUnit
        lastAppliedPercent = percent

        rowHandles.forEach { handle ->
            // ★ `getLayoutParams()` is typed as ViewGroup.LayoutParams, which has no margin — the
            //   row spacing can only be set once the cast to MarginLayoutParams is explicit.
            handle.row.layoutParams = handle.row.layoutParams.apply {
                height = rowHeight
                if (!handle.isFirstRow && this is MarginLayoutParams) topMargin = gap
            }
            // childUnits is built with exactly one entry per child, so this never indexes past the end.
            for (index in 0 until handle.row.childCount) {
                val units = handle.childUnits.getOrElse(index) { -1f }
                val isTrailingSpacer = units < 0f
                val child = handle.row.getChildAt(index)
                val params = child.layoutParams
                params.width = (keyUnit * abs(units)).toInt()
                params.height = if (isTrailingSpacer) 1 else rowHeight
                if (params is MarginLayoutParams) {
                    // The trailing spacer glues to the row's right edge (it only exists to keep the
                    // scroll extent stable); every real key or gap keeps the scaled separation.
                    params.marginStart = if (isTrailingSpacer || index == 0) 0 else gap
                }
                child.layoutParams = params
            }
            handle.row.requestLayout()
        }

        // Tell the owner how tall the keyboard now wants to be. Only on a real change: this triggers
        // a re-measure that comes straight back here, and an unconditional call would loop.
        val wanted = paddingTop + paddingBottom + headerHeight + gapFull +
            KeyboardScale.contentHeight(rowHeightFull, gapFull, rows, percent)
        if (wanted != lastContentHeightPx) {
            lastContentHeightPx = wanted
            onHeightRequest?.invoke()
        }
    }

    /** Applies a key size the user picked: it becomes their choice and is remembered. */
    private fun choosePercent(percent: Int) {
        val clamped = percent.coerceIn(KeyboardSettings.MIN_PERCENT, KeyboardSettings.MAX_PERCENT)
        userPercent = clamped
        persist()
        applyKeySize()
    }

    /**
     * Applies an area ceiling the user picked.
     *
     * [applyKeySize] is re-run because the automatic fit is derived from the ceiling. The height
     * request goes out separately because dragging *this* slider does not change the key size — so
     * the early return in [applyKeySize] can fire, and without the extra call nothing would ask the
     * owner to re-measure.
     */
    private fun chooseOverlayPercent(percent: Int) {
        val clamped = percent.coerceIn(KeyboardSettings.MIN_OVERLAY_PERCENT, maxOverlayPercent())
        userOverlayPercent = clamped
        persist()
        applyKeySize()
        onHeightRequest?.invoke()
    }

    private fun persist() {
        settingsStore.save(KeyboardSettings(userPercent, userOverlayPercent))
    }

    /**
     * How tall the keyboard wants its area to be.
     *
     * The owner calls this when it re-measures; the value is `min(content, ceiling)` — see
     * [KeyboardScale.overlayHeight] for why the area must never be larger than the content.
     */
    fun preferredOverlayHeightPx(): Int = KeyboardScale.overlayHeight(
        screenHeightPx(),
        effectiveOverlayPercent(screenHeightPx()),
        lastContentHeightPx.takeIf { it > 0 } ?: dp(FALLBACK_CONTENT_HEIGHT_DP),
    )

    /** The screen (actually: the parent) height the keyboard is being laid out in. */
    private fun screenHeightPx(): Int =
        (parent as? View)?.height?.takeIf { it > 0 }
            ?: resources.displayMetrics.heightPixels

    /**
     * The portrait *viewing* mode — the Activity is pinned to landscape for a remote session, so a
     * portrait configuration means the user asked for the rotated view.
     */
    private fun isPortraitViewing(): Boolean =
        resources.configuration.orientation == Configuration.ORIENTATION_PORTRAIT

    /** Portrait may claim more of the screen: it only eats into the letterbox band, not the desktop. */
    private fun maxOverlayPercent(): Int = if (isPortraitViewing()) {
        KeyboardSettings.MAX_OVERLAY_PERCENT
    } else {
        KeyboardSettings.MAX_OVERLAY_PERCENT_LANDSCAPE
    }

    /**
     * The ceiling in use: the user's, or the historical default.
     *
     * The default reproduces exactly what the keyboard did before this control existed — a fixed
     * 206dp in landscape — expressed as a share of *this* screen so the two orientations can share
     * one code path.
     */
    private fun effectiveOverlayPercent(screenHeightPx: Int): Int =
        (userOverlayPercent ?: defaultOverlayPercent(screenHeightPx))
            .coerceIn(KeyboardSettings.MIN_OVERLAY_PERCENT, maxOverlayPercent())

    private fun defaultOverlayPercent(screenHeightPx: Int): Int {
        if (isPortraitViewing() || screenHeightPx <= 0) {
            return KeyboardSettings.DEFAULT_OVERLAY_PERCENT_PORTRAIT
        }
        return (dp(KeyboardSettings.DEFAULT_OVERLAY_HEIGHT_DP_LANDSCAPE) * 100 / screenHeightPx)
            .coerceIn(KeyboardSettings.MIN_OVERLAY_PERCENT, maxOverlayPercent())
    }

    private fun addHeader() {
        headerRow = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        hintView = TextView(context).apply {
            text = IDLE_HINT
            textSize = 11f
            setTextColor(HINT_COLOR)
            maxLines = 1
            // The slider now shares this row, so the hint must yield rather than push it off.
            ellipsize = TextUtils.TruncateAt.END
        }
        headerRow.addView(hintView, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))

        scaleSlider = SeekBar(context).apply {
            max = KeyboardSettings.SLIDER_SPAN
            progress = KeyboardSettings.progressForPercent(
                userPercent ?: KeyboardSettings.DEFAULT_PERCENT,
            )
            progressTintList = ColorStateList.valueOf(ACCENT_COLOR)
            thumbTintList = ColorStateList.valueOf(ACCENT_COLOR)
            setPadding(0, 0, 0, 0)
            // ProgressBar's drawable minimum has a public setter only on Android 10+.
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) minHeight = 0
            minimumHeight = 0
            contentDescription = "键盘缩放"
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar?, value: Int, fromUser: Boolean) {
                    // fromUser keeps the programmatic setProgress in applyKeySize() from being read
                    // back as a choice — otherwise automatic fitting would immediately freeze itself
                    // into a stored value.
                    if (!fromUser) return
                    choosePercent(KeyboardSettings.percentForProgress(value))
                }

                override fun onStartTrackingTouch(bar: SeekBar?) = Unit
                override fun onStopTrackingTouch(bar: SeekBar?) = Unit
            })
        }
        headerRow.addView(sliderCaption("缩放"))
        headerRow.addView(
            scaleSlider,
            LayoutParams(dp(SLIDER_WIDTH_DP), dp(SLIDER_ROW_HEIGHT_DP)),
        )
        scaleLabel = sliderValueLabel()
        headerRow.addView(
            scaleLabel,
            LayoutParams(dp(SLIDER_VALUE_WIDTH_DP), LayoutParams.WRAP_CONTENT),
        )

        overlaySlider = SeekBar(context).apply {
            max = KeyboardSettings.overlaySpan(maxOverlayPercent())
            progress = KeyboardSettings.overlayProgressForPercent(
                effectiveOverlayPercent(screenHeightPx()),
                maxOverlayPercent(),
            )
            progressTintList = ColorStateList.valueOf(ACCENT_COLOR)
            thumbTintList = ColorStateList.valueOf(ACCENT_COLOR)
            setPadding(0, 0, 0, 0)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) minHeight = 0
            minimumHeight = 0
            contentDescription = "键盘区域占比上限"
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar?, value: Int, fromUser: Boolean) {
                    // Same rule as the scale slider: only a finger-driven change is a choice.
                    if (!fromUser) return
                    chooseOverlayPercent(
                        KeyboardSettings.overlayPercentForProgress(value, maxOverlayPercent()),
                    )
                }

                override fun onStartTrackingTouch(bar: SeekBar?) = Unit
                override fun onStopTrackingTouch(bar: SeekBar?) = Unit
            })
        }
        headerRow.addView(sliderCaption("区域"))
        headerRow.addView(
            overlaySlider,
            LayoutParams(dp(SLIDER_WIDTH_DP), dp(SLIDER_ROW_HEIGHT_DP)),
        )
        overlayLabel = sliderValueLabel()
        headerRow.addView(
            overlayLabel,
            LayoutParams(dp(SLIDER_VALUE_WIDTH_DP), LayoutParams.WRAP_CONTENT),
        )

        headerRow.addView(
            Button(context).apply {
                text = "收起"
                textSize = 12f
                isAllCaps = false
                setTextColor(Color.rgb(226, 234, 242))
                background = keyBackground(held = false)
                minWidth = 0
                minimumWidth = 0
                minHeight = 0
                minimumHeight = 0
                setPadding(dp(8), 0, dp(8), 0)
                setOnClickListener {
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
                    onDismiss?.invoke()
                }
            },
            LayoutParams(dp(CLOSE_BUTTON_WIDTH_DP), dp(28)),
        )
        addView(
            headerRow,
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT),
        )
    }

    /** Small caption in front of a slider, so two sliders sharing one row stay tellable apart. */
    private fun sliderCaption(text: String): TextView = TextView(context).apply {
        this.text = text
        textSize = 10f
        setTextColor(HINT_COLOR)
        gravity = Gravity.CENTER
        maxLines = 1
    }

    private fun sliderValueLabel(): TextView = TextView(context).apply {
        textSize = 10f
        setTextColor(HINT_COLOR)
        gravity = Gravity.CENTER
        maxLines = 1
    }

    private fun buildKeyboardRow(): LinearLayout {
        val root = LinearLayout(context).apply { orientation = HORIZONTAL }
        blocks().forEachIndexed { index, block ->
            if (index > 0) {
                root.addView(View(context), LayoutParams(dp(BLOCK_GAP_DP), dp(1)))
            }
            root.addView(buildBlock(block))
        }
        return root
    }

    private fun buildBlock(block: KeyboardBlock): LinearLayout {
        val column = LinearLayout(context).apply { orientation = VERTICAL }
        // Pad shorter rows with invisible spacers so every row in the block is the same width; this
        // keeps the pan extent stable regardless of which row is widest.
        val widest = block.columns.maxOfOrNull { it.sumOf { key -> key.units.toDouble() } }
            ?.toFloat() ?: 0f
        block.columns.forEach { keys ->
            val units = ArrayList<Float>(keys.size + 1)
            val row = LinearLayout(context).apply { orientation = HORIZONTAL }
            keys.forEachIndexed { keyIndex, definition ->
                units += definition.units
                row.addView(
                    createKey(definition),
                    LayoutParams(dp(MIN_KEY_UNIT_DP), dp(KEY_HEIGHT_DP)).apply {
                        if (keyIndex > 0) marginStart = dp(KEY_GAP_DP)
                    },
                )
            }
            val rowUnits = keys.sumOf { it.units.toDouble() }.toFloat()
            if (rowUnits < widest) {
                // Trailing spacer: recorded as a negative unit width so applyKeySize() treats it as
                // padding only (no key chrome, no start margin).
                units += -(widest - rowUnits)
                row.addView(View(context), LayoutParams(dp(MIN_KEY_UNIT_DP), dp(1)))
            }
            rowHandles += RowHandle(row, units.toFloatArray(), isFirstRow = column.childCount == 0)
            column.addView(
                row,
                LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(KEY_HEIGHT_DP)).apply {
                    if (column.childCount > 0) topMargin = dp(KEY_GAP_DP)
                },
            )
        }
        return column
    }

    private fun createKey(definition: KeyDef): View {
        if (definition.spacer) return View(context)
        val button = Button(context)
        button.text = definition.label
        button.textSize = definition.textSize
        button.isAllCaps = false
        button.setTextColor(Color.rgb(226, 234, 242))
        button.minWidth = 0
        button.minimumWidth = 0
        button.minHeight = 0
        button.minimumHeight = 0
        button.setPadding(0, 0, 0, 0)
        button.background = keyBackground(held = false)
        if (definition.modifier) modifierButtons[definition.key] = button
        button.setOnClickListener {
            performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
            if (definition.modifier) toggleModifier(definition.key) else press(definition.key)
        }
        return button
    }

    /**
     * Presses or releases a modifier on the Host.
     *
     * Tap to hold, tap again to release — the on-screen equivalent of pressing and releasing the real
     * key, which is what makes a modifier *state* exist on the desktop at all.
     */
    private fun toggleModifier(key: WindowsKey) {
        if (heldModifiers.remove(key)) {
            refreshModifierButtons()
            onModifierUp?.invoke(key)
        } else {
            heldModifiers.add(key)
            refreshModifierButtons()
            onModifierDown?.invoke(key)
        }
    }

    private fun press(key: WindowsKey) {
        // ★ Held modifiers are already down on the Host, so a plain tap *is* the combination. They
        //   are deliberately not cleared afterwards: a held modifier stays held until the user
        //   releases it, exactly like the physical key. Auto-clearing here would break "hold Shift,
        //   then drag to select" and "hold Shift, tap several letters".
        onKey?.invoke(key)
    }

    private fun refreshModifierButtons() {
        modifierButtons.forEach { (key, button) ->
            button.background = keyBackground(held = heldModifiers.contains(key))
        }
        // The state lives on the desktop now, so it has to be visible here: a held Ctrl the user has
        // forgotten about turns every later tap into a shortcut.
        val labels = heldModifiers.mapNotNull { key -> modifierButtons[key]?.text?.toString() }
        if (labels.isEmpty()) {
            hintView.text = IDLE_HINT
            hintView.setTextColor(HINT_COLOR)
        } else {
            hintView.text = "已按住 ${labels.joinToString(" + ")}（再点松开）"
            hintView.setTextColor(HELD_HINT_COLOR)
        }
    }

    private fun keyBackground(held: Boolean): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(5).toFloat()
        setColor(if (held) ACCENT_COLOR else Color.rgb(32, 39, 49))
        setStroke(dp(1), if (held) ACCENT_STROKE_COLOR else Color.rgb(66, 76, 90))
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private companion object {
        const val KEY_HEIGHT_DP = 32
        const val KEY_GAP_DP = 3
        const val BLOCK_GAP_DP = 14
        const val MIN_KEY_UNIT_DP = 20
        const val MAX_ROW_KEYS = 14

        /** Header height used for the fit calculation before the header has been laid out. */
        const val HEADER_HEIGHT_DP = 30
        const val SLIDER_WIDTH_DP = 76
        const val SLIDER_VALUE_WIDTH_DP = 30
        const val SLIDER_ROW_HEIGHT_DP = 26
        const val CLOSE_BUTTON_WIDTH_DP = 56

        /**
         * How tall the keyboard is assumed to want to be before the first layout has run. Only ever
         * used for the very first height request, so erring large is safe — the next pass replaces it.
         */
        const val FALLBACK_CONTENT_HEIGHT_DP = 250

        /** Kept short: two sliders now share this row, so the hint has to yield rather than push. */
        const val IDLE_HINT = "修饰键：点 = 按住"
        val HINT_COLOR: Int = Color.rgb(150, 160, 176)
        val HELD_HINT_COLOR: Int = Color.rgb(140, 240, 205)
        val ACCENT_COLOR: Int = Color.rgb(73, 220, 175)
        val ACCENT_STROKE_COLOR: Int = Color.rgb(140, 240, 205)

        // ★ Left and right are separate keys, so each button tracks its own hold state. Sharing one
        //   WindowsKey made the two buttons report the same state and release each other.
        private val CTRL_L = KeyDef("Ctrl", AndroidKeyMapper.LEFT_CTRL, 1.5f, modifier = true)
        private val CTRL_R = KeyDef("Ctrl", AndroidKeyMapper.RIGHT_CTRL, 1.5f, modifier = true)
        private val SHIFT_L = KeyDef("Shift", AndroidKeyMapper.LEFT_SHIFT, 2.25f, modifier = true)
        private val SHIFT_R = KeyDef("Shift", AndroidKeyMapper.RIGHT_SHIFT, 2.75f, modifier = true)
        private val ALT_L = KeyDef("Alt", AndroidKeyMapper.LEFT_ALT, 1.25f, modifier = true)
        private val ALT_R = KeyDef("Alt", AndroidKeyMapper.RIGHT_ALT, 1.25f, modifier = true)
        private val WIN_L = KeyDef("Win", AndroidKeyMapper.LEFT_WIN, 1.25f, modifier = true)
        private val WIN_R = KeyDef("Win", AndroidKeyMapper.RIGHT_WIN, 1.25f, modifier = true)

        private fun plain(label: String, scanCode: Int, extended: Boolean = false, units: Float = 1f) =
            KeyDef(label, WindowsKey(scanCode, extended), units)

        /** A gap where a real keyboard has no key — used to place ↑ above ↓. */
        private fun spacer(units: Float = 1f) = KeyDef("", WindowsKey(0), units, spacer = true)

        private fun row(vararg keys: KeyDef): List<KeyDef> = keys.toList()

        private val MAIN = KeyboardBlock(
            listOf(
                row(
                    plain("Esc", 0x01, units = 1.4f),
                    plain("F1", 0x3B), plain("F2", 0x3C), plain("F3", 0x3D), plain("F4", 0x3E),
                    plain("F5", 0x3F), plain("F6", 0x40), plain("F7", 0x41), plain("F8", 0x42),
                    plain("F9", 0x43), plain("F10", 0x44), plain("F11", 0x57), plain("F12", 0x58),
                ),
                row(
                    plain("`", 0x29), plain("1", 0x02), plain("2", 0x03), plain("3", 0x04),
                    plain("4", 0x05), plain("5", 0x06), plain("6", 0x07), plain("7", 0x08),
                    plain("8", 0x09), plain("9", 0x0A), plain("0", 0x0B), plain("-", 0x0C),
                    plain("=", 0x0D), plain("⌫", 0x0E, units = 1.6f),
                ),
                row(
                    plain("Tab", 0x0F, units = 1.5f),
                    plain("Q", 0x10), plain("W", 0x11), plain("E", 0x12), plain("R", 0x13),
                    plain("T", 0x14), plain("Y", 0x15), plain("U", 0x16), plain("I", 0x17),
                    plain("O", 0x18), plain("P", 0x19), plain("[", 0x1A), plain("]", 0x1B),
                    plain("\\", 0x2B, units = 1.1f),
                ),
                row(
                    plain("Caps", 0x3A, units = 1.75f),
                    plain("A", 0x1E), plain("S", 0x1F), plain("D", 0x20), plain("F", 0x21),
                    plain("G", 0x22), plain("H", 0x23), plain("J", 0x24), plain("K", 0x25),
                    plain("L", 0x26), plain(";", 0x27), plain("'", 0x28),
                    plain("Enter", 0x1C, units = 1.85f),
                ),
                row(
                    SHIFT_L,
                    plain("Z", 0x2C), plain("X", 0x2D), plain("C", 0x2E), plain("V", 0x2F),
                    plain("B", 0x30), plain("N", 0x31), plain("M", 0x32), plain(",", 0x33),
                    plain(".", 0x34), plain("/", 0x35),
                    SHIFT_R,
                ),
                row(
                    CTRL_L, WIN_L, ALT_L,
                    plain("空格", 0x39, units = 6.5f),
                    ALT_R, WIN_R,
                    plain("菜单", 0x5D, extended = true, units = 1.25f),
                    CTRL_R,
                ),
            ),
        )

        /**
         * The editing cluster, laid out like the real one: print-screen row, the six edit keys, then
         * the arrow cluster sharing the same three columns — ↑ in the middle directly above ↓, and
         * ← ↓ → underneath. Living here (rather than on a stray row of the main block) it lands
         * exactly where a real keyboard puts it: beside the edit keys and the numeric keypad.
         */
        private val EDIT_NAV = KeyboardBlock(
            listOf(
                row(plain("PrtSc", 0x37, extended = true), plain("ScrLk", 0x46), plain("Pause", 0x45)),
                row(plain("Ins", 0x52, extended = true), plain("Home", 0x47, extended = true),
                    plain("PgUp", 0x49, extended = true)),
                row(plain("Del", 0x53, extended = true), plain("End", 0x4F, extended = true),
                    plain("PgDn", 0x51, extended = true)),
                row(spacer(), plain("↑", 0x48, extended = true), spacer()),
                row(plain("←", 0x4B, extended = true), plain("↓", 0x50, extended = true),
                    plain("→", 0x4D, extended = true)),
            ),
        )

        private val NUMPAD = KeyboardBlock(
            listOf(
                row(plain("Num", 0x45), plain("/", 0x35, extended = true), plain("*", 0x37),
                    plain("-", 0x4A)),
                row(plain("7", 0x47), plain("8", 0x48), plain("9", 0x49), plain("+", 0x4E)),
                row(plain("4", 0x4B), plain("5", 0x4C), plain("6", 0x4D)),
                row(plain("1", 0x4F), plain("2", 0x50), plain("3", 0x51),
                    plain("Ent", 0x1C, extended = true)),
                row(plain("0", 0x52, units = 2f), plain(".", 0x53)),
            ),
        )

        private val ALL_BLOCKS = listOf(MAIN, EDIT_NAV, NUMPAD)

        fun blocks(): List<KeyboardBlock> = ALL_BLOCKS
    }
}

/**
 * Drag-to-pan surface for the keyboard: **both axes**, unlike the [android.widget.HorizontalScrollView]
 * it replaces. The horizontal-only version could never reveal the rows that did not fit vertically,
 * which is why Ctrl / Win / Alt / Space were unreachable on a short screen.
 *
 * Two details carry the behaviour:
 *
 *  * the child is measured with `UNSPECIFIED`, so it may be wider *and* taller than the viewport. A
 *    normal `AT_MOST` measure would clamp it to the parent's size and silently clip the overflow —
 *    that clamp is exactly how the bottom row used to disappear;
 *  * a press that never travels past the touch slop is left alone, so taps still reach the keys and
 *    only a deliberate drag starts panning. Interception happens on the first move past the slop,
 *    which also delivers a CANCEL to the key under the finger — no key is left "pressed".
 */
private class PanContainer(context: Context) : FrameLayout(context) {

    private val touchSlop = ViewConfiguration.get(context).scaledTouchSlop
    private var lastX = 0f
    private var lastY = 0f
    private var panning = false

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        if (childCount == 0) {
            super.onMeasure(widthMeasureSpec, heightMeasureSpec)
            return
        }
        val child = getChildAt(0)
        child.measure(
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED),
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED),
        )
        val width = MeasureSpec.getSize(widthMeasureSpec)
        val height = when (MeasureSpec.getMode(heightMeasureSpec)) {
            MeasureSpec.EXACTLY -> MeasureSpec.getSize(heightMeasureSpec)
            MeasureSpec.AT_MOST ->
                minOf(child.measuredHeight, MeasureSpec.getSize(heightMeasureSpec))
            else -> child.measuredHeight
        }
        setMeasuredDimension(width, height)
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        if (childCount == 0) return
        val child = getChildAt(0)
        child.layout(0, 0, child.measuredWidth, child.measuredHeight)
    }

    override fun scrollTo(x: Int, y: Int) {
        if (childCount == 0) {
            super.scrollTo(0, 0)
            return
        }
        val child = getChildAt(0)
        val maxX = (child.measuredWidth - width).coerceAtLeast(0)
        val maxY = (child.measuredHeight - height).coerceAtLeast(0)
        super.scrollTo(x.coerceIn(0, maxX), y.coerceIn(0, maxY))
    }

    override fun onInterceptTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastX = event.x
                lastY = event.y
                panning = false
            }
            MotionEvent.ACTION_MOVE -> {
                if (!panning &&
                    (abs(event.x - lastX) > touchSlop || abs(event.y - lastY) > touchSlop)
                ) {
                    panning = true
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> panning = false
        }
        return panning
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                lastX = event.x
                lastY = event.y
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                scrollBy((lastX - event.x).toInt(), (lastY - event.y).toInt())
                lastX = event.x
                lastY = event.y
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                panning = false
                return true
            }
        }
        return super.onTouchEvent(event)
    }
}
