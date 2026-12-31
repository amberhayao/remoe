package top.ozaoza.remoe.input

import android.app.AlertDialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.text.InputType
import android.view.Gravity
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Spinner
import android.widget.TextView
import top.ozaoza.remoe.settings.ShortcutSettings
import top.ozaoza.remoe.settings.ShortcutStore

/**
 * Toolbar panel of user-defined shortcut buttons (Ctrl+C, Alt+Tab, Win+Shift+S, ...).
 *
 * Tap sends the chord; long-press offers deletion; the trailing "＋ 添加" button opens an editor for
 * label + modifiers + main key. Everything is persisted through [ShortcutStore].
 *
 * ## Sizing (2026-09-29) — the keyboard's two answers, reused
 *
 * The panel used to be drawn at one fixed size inside a fixed share of the screen (62% wide, 45%
 * tall). On a short landscape screen the last row was clipped; on a tall one the panel kept a 45%
 * band with the bottom empty. Both are the problems the on-screen keyboard had already solved, so
 * the same two knobs are used here rather than a second invention:
 *
 *  * **scale** — the header slider, or an automatic fit that shrinks rows just enough that all of
 *    them fit under the ceiling ([ShortcutScale.fitPercent]);
 *  * **area** — a *ceiling* on how much screen height the panel may claim. [ShortcutScale.overlayHeight]
 *    takes the smaller of that and the content, so three shortcuts hug three rows.
 *
 * All the arithmetic lives in [ShortcutScale] (pure, unit-tested); this class only applies it.
 */
class ShortcutPanelView(context: Context) : LinearLayout(context) {

    /** Invoked when the user taps a shortcut; wire this to [RemoteKeySender.sendShortcut]. */
    var onSend: ((KeyShortcut) -> Unit)? = null

    /** Called when the user taps the header's close button. */
    var onDismiss: (() -> Unit)? = null

    /**
     * Called after the user moves one of the size sliders.
     *
     * A callback rather than writing the store directly, so this view stays free of persistence and
     * MainActivity keeps one place that saves settings and re-applies the overlay geometry.
     */
    var onSettingsChanged: ((ShortcutSettings) -> Unit)? = null

    private val store = ShortcutStore(context)
    private var shortcuts: List<KeyShortcut> = store.load()

    /** The user's sizes. Defaults = "fit yourself inside 45% of the screen". */
    private var settings = ShortcutSettings()

    private val body = LinearLayout(context).apply { orientation = VERTICAL }
    private val scroll = ScrollView(context).apply {
        isVerticalScrollBarEnabled = true
        overScrollMode = OVER_SCROLL_IF_CONTENT_SCROLLS
        addView(body)
    }
    private lateinit var scaleSlider: SeekBar
    private lateinit var scaleValue: TextView
    private lateinit var overlaySlider: SeekBar
    private lateinit var overlayValue: TextView

    init {
        orientation = VERTICAL
        setBackgroundColor(Color.argb(238, 10, 13, 18))
        setPadding(dp(8), dp(6), dp(8), dp(8))
        addView(buildHeader(), wrap())
        addView(buildSizeRow(), wrap(top = 2))
        addView(
            scroll,
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f).apply { topMargin = dp(4) },
        )
        rebuild()
        renderSizeLabels()
    }

    /** Re-reads shortcuts from storage (e.g. after an external reset). */
    fun reloadStored() {
        shortcuts = store.load()
        rebuild()
    }

    /** Applies the user's sizes and re-lays the rows out at the new scale. */
    fun applySettings(value: ShortcutSettings) {
        settings = value
        rebuild()
        renderSizeLabels()
    }

    /**
     * The height this panel wants: exactly its content, capped by the area ceiling.
     *
     * The caller sets this as the view's height. Note it is the **content** height, not the ceiling —
     * a panel with three shortcuts is three rows tall, not 45% of the screen.
     */
    fun preferredOverlayHeightPx(): Int {
        val percent = effectivePercent()
        return ShortcutScale.overlayHeight(
            resources.displayMetrics.heightPixels,
            ceilingPercent(),
            contentHeightPx(percent),
        )
    }

    // ── Sizing ───────────────────────────────────────────────────────────────────────────────

    private fun ceilingPercent(): Int =
        settings.overlayPercent ?: ShortcutSettings.DEFAULT_OVERLAY_PERCENT

    private fun ceilingPx(): Int =
        (resources.displayMetrics.heightPixels.toLong() * ceilingPercent() / 100L).toInt()

    /**
     * The scale actually used: the user's slider if they have ever moved it, otherwise the largest
     * one at which every row still fits under the ceiling.
     *
     * ★ Computed from the **ceiling**, never from the panel's current height — the current height is
     * derived from this, so feeding it back would oscillate between two values.
     */
    private fun effectivePercent(): Int =
        settings.scalePercent
            ?: ShortcutScale.fitPercent(
                ceilingPx(),
                contentHeightPx(ShortcutSettings.DEFAULT_PERCENT),
            )

    /**
     * Height of everything that does **not** scale (padding, the two header rows) plus the body at
     * [percent].
     *
     * The header is deliberately outside the scale: shrinking the sliders that control the size would
     * make them hard to grab exactly when the user wants them most.
     */
    private fun contentHeightPx(percent: Int): Int {
        val fixed = dp(PANEL_PADDING_TOP_DP) + dp(PANEL_PADDING_BOTTOM_DP) +
            dp(HEADER_ROW_DP) + dp(SIZE_ROW_DP) + dp(HEADER_GAP_DP) * 2 + dp(BODY_GAP_DP)
        val rows = ShortcutScale.rows(shortcuts.size, COLUMNS)
        return fixed + ShortcutScale.contentHeight(dp(ROW_HEIGHT_DP), dp(ROW_GAP_DP), rows, percent)
    }

    /** A body dimension at the effective scale. */
    private fun rowPx(valueDp: Int): Int = ShortcutScale.scalePx(dp(valueDp), effectivePercent())

    private fun renderSizeLabels() {
        scaleValue.text = settings.scalePercent?.let { "$it%" } ?: "自动"
        overlayValue.text = "${ceilingPercent()}%"
    }

    // ── Header ───────────────────────────────────────────────────────────────────────────────

    private fun buildHeader(): LinearLayout {
        val header = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        header.addView(
            label("快捷键（点按发送 · 长按删除）", 12f, Color.rgb(150, 160, 176)),
            LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        header.addView(
            smallButton("收起") { onDismiss?.invoke() },
            LayoutParams(dp(64), dp(28)),
        )
        return header
    }

    /**
     * The two sliders, on their own row.
     *
     * ★ Applied on release, not while dragging: each change re-lays the whole panel out and asks the
     * caller to re-measure the overlay, and the user is looking at the panel while dragging — so the
     * live path would do the expensive thing dozens of times a second for no visible benefit.
     */
    private fun buildSizeRow(): LinearLayout {
        val row = LinearLayout(context).apply {
            orientation = HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        scaleValue = label("", 11f, Color.rgb(205, 214, 228))
        overlayValue = label("", 11f, Color.rgb(205, 214, 228))
        scaleSlider = SeekBar(context).apply {
            max = ShortcutSettings.SLIDER_SPAN
            progress = ShortcutSettings.progressForPercent(
                settings.scalePercent ?: ShortcutSettings.DEFAULT_PERCENT,
            )
            setOnSeekBarChangeListener(
                sliderListener { progress ->
                    val value = settings.copy(
                        scalePercent = ShortcutSettings.percentForProgress(progress),
                    )
                    applySettings(value)
                    onSettingsChanged?.invoke(value)
                },
            )
        }
        overlaySlider = SeekBar(context).apply {
            max = ShortcutSettings.MAX_OVERLAY_PERCENT - ShortcutSettings.MIN_OVERLAY_PERCENT
            progress = ShortcutSettings.overlayProgressForPercent(ceilingPercent())
            setOnSeekBarChangeListener(
                sliderListener { progress ->
                    val value = settings.copy(
                        overlayPercent = ShortcutSettings.overlayPercentForProgress(progress),
                    )
                    applySettings(value)
                    onSettingsChanged?.invoke(value)
                },
            )
        }
        row.addView(label("缩放", 11f, Color.rgb(150, 160, 176)), LayoutParams(dp(30), WRAP))
        row.addView(scaleSlider, LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(scaleValue, LayoutParams(dp(40), WRAP))
        row.addView(
            label("区域", 11f, Color.rgb(150, 160, 176)),
            LayoutParams(dp(30), WRAP).apply { marginStart = dp(6) },
        )
        row.addView(overlaySlider, LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(overlayValue, LayoutParams(dp(38), WRAP))
        return row
    }

    /** A listener that only reports the *final* value (see [buildSizeRow]). */
    private fun sliderListener(onCommit: (Int) -> Unit) =
        object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) = Unit

            override fun onStartTrackingTouch(bar: SeekBar?) = Unit

            override fun onStopTrackingTouch(bar: SeekBar?) {
                bar ?: return
                onCommit(bar.progress)
            }
        }

    // ── Body ─────────────────────────────────────────────────────────────────────────────────

    private fun rebuild() {
        body.removeAllViews()
        val percent = effectivePercent()
        val rowHeight = rowPx(ROW_HEIGHT_DP)
        val gap = rowPx(ROW_GAP_DP)
        var row: LinearLayout? = null
        shortcuts.forEachIndexed { index, shortcut ->
            if (index % COLUMNS == 0) {
                row = LinearLayout(context).apply { orientation = HORIZONTAL }
                body.addView(row, wrap(top = if (index == 0) 0 else gap))
            }
            val button = shortcutButton(shortcut, percent)
            row?.addView(
                button,
                LayoutParams(0, rowHeight, 1f).apply {
                    if (row!!.childCount > 0) marginStart = gap
                },
            )
        }
        body.addView(
            Button(context).apply {
                text = "＋ 添加"
                textSize = 13f * percent / 100f
                isAllCaps = false
                setTextColor(Color.rgb(6, 16, 13))
                backgroundTintList = ColorStateList.valueOf(Color.rgb(73, 220, 175))
                minWidth = 0
                minimumWidth = 0
                minHeight = 0
                minimumHeight = 0
                setOnClickListener { showAddDialog() }
            },
            wrap(top = if (shortcuts.isEmpty()) 0 else gap),
        )
    }

    private fun shortcutButton(shortcut: KeyShortcut, percent: Int): Button =
        Button(context).apply {
            text = shortcut.label
            textSize = 12f * percent / 100f
            isAllCaps = false
            setTextColor(Color.rgb(226, 234, 242))
            background = panelButtonBackground()
            minWidth = 0
            minimumWidth = 0
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(4), 0, dp(4), 0)
            setOnClickListener { onSend?.invoke(shortcut) }
            setOnLongClickListener {
                confirmDelete(shortcut)
                true
            }
        }

    private fun confirmDelete(shortcut: KeyShortcut) {
        AlertDialog.Builder(context)
            .setTitle("删除快捷键")
            .setMessage("删除「${shortcut.label}」？")
            .setPositiveButton("删除") { _, _ ->
                shortcuts = shortcuts.filterNot { it === shortcut }
                store.save(shortcuts)
                rebuild()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun showAddDialog() {
        val labelInput = EditText(context).apply {
            hint = "按钮名称，如 复制"
            inputType = InputType.TYPE_CLASS_TEXT
            setTextColor(Color.WHITE)
            setHintTextColor(Color.rgb(140, 150, 165))
        }
        val modifierBoxes = KeyShortcut.PICKABLE_MODIFIERS.map { (name, _) ->
            name to CheckBox(context).apply {
                text = name
                setTextColor(Color.rgb(226, 234, 242))
            }
        }
        val keyLabels = KeyShortcut.PICKABLE_KEYS.map { it.label }
        val keySpinner = Spinner(context).apply {
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item, keyLabels)
        }

        val content = LinearLayout(context).apply {
            orientation = VERTICAL
            setPadding(dp(18), dp(8), dp(18), dp(8))
            addView(label("名称", 12f, Color.rgb(150, 160, 176)))
            addView(labelInput, wrap(top = 4))
            addView(label("修饰键（可多选）", 12f, Color.rgb(150, 160, 176)), wrap(top = 10))
            val boxes = LinearLayout(context).apply { orientation = HORIZONTAL }
            modifierBoxes.forEach { (_, box) ->
                boxes.addView(box, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
            }
            addView(boxes, wrap(top = 2))
            addView(label("主键", 12f, Color.rgb(150, 160, 176)), wrap(top = 10))
            addView(keySpinner, wrap(top = 4))
        }

        AlertDialog.Builder(context)
            .setTitle("添加快捷键")
            .setView(content)
            .setPositiveButton("添加") { _, _ ->
                val picked = KeyShortcut.PICKABLE_KEYS.getOrNull(keySpinner.selectedItemPosition)
                    ?: return@setPositiveButton
                val modifiers = modifierBoxes
                    .filter { (_, box) -> box.isChecked }
                    .mapNotNull { (name, _) ->
                        KeyShortcut.PICKABLE_MODIFIERS.firstOrNull { it.first == name }?.second
                    }
                val autoLabel = buildString {
                    for (modifier in modifiers) {
                        val name = KeyShortcut.PICKABLE_MODIFIERS
                            .firstOrNull { it.second == modifier }
                            ?.first
                        if (name != null) append(name).append('+')
                    }
                    append(picked.label)
                }
                val label = labelInput.text.toString().trim().ifEmpty { autoLabel }
                shortcuts = shortcuts + KeyShortcut(label, modifiers + picked.key)
                store.save(shortcuts)
                rebuild()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    // ── Small helpers ────────────────────────────────────────────────────────────────────────

    private fun smallButton(text: String, onClick: () -> Unit): Button = Button(context).apply {
        this.text = text
        textSize = 12f
        isAllCaps = false
        setTextColor(Color.rgb(226, 234, 242))
        background = panelButtonBackground()
        minWidth = 0
        minimumWidth = 0
        minHeight = 0
        minimumHeight = 0
        setPadding(dp(10), 0, dp(10), 0)
        setOnClickListener { onClick() }
    }

    private fun panelButtonBackground(): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(6).toFloat()
        setColor(Color.rgb(32, 39, 49))
        setStroke(dp(1), Color.rgb(66, 76, 90))
    }

    private fun label(text: String, size: Float, color: Int): TextView = TextView(context).apply {
        this.text = text
        textSize = size
        setTextColor(color)
    }

    private fun wrap(top: Int = 0): LayoutParams = LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT,
        ViewGroup.LayoutParams.WRAP_CONTENT,
    ).apply { topMargin = dp(top) }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private companion object {
        /** Shortcuts per row. */
        const val COLUMNS = 3

        const val ROW_HEIGHT_DP = 42
        const val ROW_GAP_DP = 5
        const val BODY_GAP_DP = 4

        /** Header rows are fixed (not scaled) — see [contentHeightPx]. */
        const val PANEL_PADDING_TOP_DP = 6
        const val PANEL_PADDING_BOTTOM_DP = 8
        const val HEADER_ROW_DP = 30
        const val SIZE_ROW_DP = 34
        const val HEADER_GAP_DP = 2

        val WRAP = ViewGroup.LayoutParams.WRAP_CONTENT
    }
}
