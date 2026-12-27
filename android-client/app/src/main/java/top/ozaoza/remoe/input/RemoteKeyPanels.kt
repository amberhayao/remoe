package top.ozaoza.remoe.input

import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.graphics.Rect
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.os.Handler
import android.os.Looper
import android.text.InputFilter
import android.text.TextUtils
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Spinner
import android.widget.TextView
import top.ozaoza.remoe.settings.KeyPanelSettings
import top.ozaoza.remoe.settings.KeyPanelShortcutCodec
import top.ozaoza.remoe.settings.KeyPanelSize
import top.ozaoza.remoe.settings.KeyPanelSizing
import kotlin.math.roundToInt

/** Bottom overlay for physical remote keys. It does not own the system IME or physical keyboard. */
class RemoteKeyPanels(
    context: Context,
    keyboard: RemoteKeyboardController,
    private val onClose: () -> Unit,
) : FrameLayout(context) {
    private enum class Panel { KEYBOARD, SHORTCUTS }

    private data class Tile(val view: View, val units: Float? = null)

    private val store = KeyPanelSettings(context)
    private val handler = Handler(Looper.getMainLooper())
    private val input = RemotePanelKeyInput(keyboard, { step, delay -> handler.postDelayed(step, delay) }, handler::removeCallbacks)
    private var panel: Panel? = null
    private var size = KeyPanelSize()
    private var shortcuts = emptyList<RemotePanelShortcut>()
    private var dialog: AlertDialog? = null
    private val modifierButtons = linkedMapOf<Int, Button>()
    private val tiles = mutableListOf<Tile>()
    private var appliedScale = -1
    private var title: TextView? = null

    val active: Boolean get() = panel != null && visibility == VISIBLE

    init {
        visibility = GONE
        isClickable = true // Touches in the panel must not fall through to the remote desktop.
        setBackgroundColor(Color.rgb(22, 28, 37))
    }

    fun showKeyboard() = show(Panel.KEYBOARD)

    fun showShortcuts() = show(Panel.SHORTCUTS)

    fun hidePanels() {
        cancelInput()
        panel = null
        visibility = GONE
        dialog?.dismiss()
    }

    override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
        super.onWindowFocusChanged(hasWindowFocus)
        if (!hasWindowFocus) cancelInput()
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (visibility != VISIBLE) cancelInput()
    }

    override fun onDetachedFromWindow() {
        hidePanels()
        super.onDetachedFromWindow()
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_CANCEL) cancelInput()
        return super.dispatchTouchEvent(event)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val current = panel
        if (current == null) {
            super.onMeasure(widthMeasureSpec, heightMeasureSpec)
            return
        }
        val window = windowHeight()
        val cap = KeyPanelSizing.cap(window, size.height ?: defaultHeight(current, window))
        val constrained = if (MeasureSpec.getMode(heightMeasureSpec) == MeasureSpec.UNSPECIFIED) cap
            else minOf(cap, MeasureSpec.getSize(heightMeasureSpec))
        applyScale(size.scale ?: suggestedScale(current, MeasureSpec.getSize(widthMeasureSpec), constrained))
        super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(constrained, MeasureSpec.AT_MOST))
    }

    private fun show(next: Panel) {
        if (panel == next && active) return
        cancelInput()
        dialog?.dismiss()
        panel = next
        size = store.loadSize(next == Panel.KEYBOARD)
        if (next == Panel.SHORTCUTS) shortcuts = store.loadShortcuts()
        rebuild(next)
        visibility = VISIBLE
    }

    private fun cancelInput() {
        input.cancel()
        refreshModifiers()
    }

    private fun refreshModifiers() {
        modifierButtons.forEach { (code, button) -> button.isSelected = input.held(code) }
        if (panel == Panel.KEYBOARD) {
            val held = modifierButtons.keys.filter(input::held).mapNotNull(RemotePanelKeys.modifiers::get)
            title?.text = if (held.isEmpty()) "屏幕键盘" else "已按住 ${held.joinToString("+")}"
        }
    }

    private fun rebuild(current: Panel) {
        removeAllViews()
        modifierButtons.clear()
        tiles.clear()
        appliedScale = -1
        val column = vertical().apply { setPadding(dp(4), 0, dp(4), dp(4)) }
        val header = horizontal().apply { gravity = Gravity.CENTER_VERTICAL }
        title = TextView(context).apply {
            text = if (current == Panel.KEYBOARD) "屏幕键盘" else "快捷键"
            setTextColor(Color.WHITE)
            textSize = 15f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(dp(4), 0, dp(4), 0)
        }.also { header.addView(it, LinearLayout.LayoutParams(0, WRAP, 1f)) }
        if (current == Panel.SHORTCUTS) header.addView(button("添加") { editShortcut(null) }.apply {
            isEnabled = shortcuts.size < KeyPanelShortcutCodec.MAX_SHORTCUTS
        }, headerParams())
        header.addView(button("尺寸") { editSize(current) }, headerParams())
        header.addView(button("关闭") { cancelInput(); onClose() }, headerParams())
        column.addView(header, LinearLayout.LayoutParams(MATCH, dp(HEADER_DP)))
        column.addView(ScrollView(context).apply {
            addView(if (current == Panel.KEYBOARD) keyboardBody() else shortcutBody(), LayoutParams(MATCH, WRAP))
        }, LinearLayout.LayoutParams(MATCH, WRAP))
        addView(column, LayoutParams(MATCH, WRAP))
        refreshModifiers()
    }

    private fun keyboardBody(): View = HorizontalScrollView(context).apply {
        contentDescription = "键区可横向滚动，修饰键点按再点松开"
        val groups = horizontal()
        listOf(RemotePanelKeys.main, RemotePanelKeys.navigation, RemotePanelKeys.numpad).forEachIndexed { index, block ->
            val column = vertical()
            block.forEach { keys ->
                val row = horizontal()
                for (key in keys) {
                    val code = key.code
                    val view = if (code == null) View(context) else button(key.label) {
                        input.pressKey(code)
                        refreshModifiers()
                    }.apply {
                        if (code in RemotePanelKeys.modifiers) {
                            contentDescription = RemotePanelKeys.modifiers[code]
                            modifierButtons[code] = this
                        } else if (index == 2 || key.label == "⌫") {
                            contentDescription = RemotePanelKeys.picker[code]
                        }
                    }
                    tiles.add(Tile(view, key.units))
                    row.addView(view, LinearLayout.LayoutParams(dp(KEY_WIDTH_DP), dp(KEY_HEIGHT_DP)).apply {
                        rightMargin = dp(GAP_DP)
                        bottomMargin = dp(GAP_DP)
                    })
                }
                column.addView(row, LinearLayout.LayoutParams(WRAP, WRAP))
            }
            groups.addView(column, LinearLayout.LayoutParams(WRAP, WRAP).apply {
                if (index > 0) leftMargin = dp(10)
            })
        }
        addView(groups, LayoutParams(WRAP, WRAP))
    }

    private fun shortcutBody(): View = vertical().apply {
        addView(TextView(context).apply {
            text = if (shortcuts.isEmpty()) "还没有快捷键，点添加创建。" else "点按发送，长按编辑或删除。"
            setTextColor(Color.LTGRAY)
            setPadding(dp(4), dp(2), dp(4), dp(4))
        }, LinearLayout.LayoutParams(MATCH, WRAP))
        shortcuts.withIndex().chunked(3).forEach { rowItems ->
            val row = horizontal()
            for ((index, shortcut) in rowItems) {
                val tile = button(shortcut.label) { input.play(shortcut.codes) }.apply {
                    maxLines = 2
                    contentDescription = "${shortcut.label}：${RemotePanelKeys.describe(shortcut.codes)}"
                    setOnLongClickListener {
                        if (active && isShown) editShortcut(index)
                        true
                    }
                }
                tiles.add(Tile(tile))
                row.addView(tile, LinearLayout.LayoutParams(0, dp(SHORTCUT_HEIGHT_DP), 1f).apply {
                    rightMargin = dp(GAP_DP)
                    bottomMargin = dp(GAP_DP)
                })
            }
            repeat(3 - rowItems.size) { row.addView(View(context), LinearLayout.LayoutParams(0, 1, 1f)) }
            addView(row, LinearLayout.LayoutParams(MATCH, WRAP))
        }
        addView(button("恢复默认快捷键") {
            showDialog(AlertDialog.Builder(context).setTitle("恢复默认快捷键")
                .setMessage("这会替换现有快捷键。")
                .setNegativeButton("取消", null)
                .setPositiveButton("恢复") { _, _ ->
                    store.resetShortcuts()
                    shortcuts = store.loadShortcuts()
                    rebuild(Panel.SHORTCUTS)
                })
        }, LinearLayout.LayoutParams(MATCH, dp(38)))
    }

    private fun editShortcut(index: Int?) {
        cancelInput()
        val previous = index?.let(shortcuts::getOrNull)
        val form = dialogForm()
        val name = EditText(context).apply {
            hint = "名称（选填）"
            setSingleLine(true)
            filters = arrayOf(InputFilter.LengthFilter(KeyPanelShortcutCodec.MAX_LABEL))
            setText(previous?.label.orEmpty())
        }
        form.addView(name)
        form.addView(TextView(context).apply { text = "修饰键（可多选）" })
        val boxes = linkedMapOf<Int, CheckBox>()
        RemotePanelKeys.modifiers.entries.chunked(2).forEach { options ->
            val row = horizontal()
            for ((code, label) in options) {
                val box = CheckBox(context).apply {
                    text = label
                    isChecked = previous?.codes?.contains(code) == true
                }
                boxes[code] = box
                row.addView(box, LinearLayout.LayoutParams(0, WRAP, 1f))
            }
            form.addView(row, LinearLayout.LayoutParams(MATCH, WRAP))
        }
        val keys = listOf(0) + RemotePanelKeys.picker.keys
        val keyNames = listOf("无（仅修饰键）") + RemotePanelKeys.picker.values
        val picker = Spinner(context).apply {
            contentDescription = "主键"
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item, keyNames)
            val selected = previous?.codes?.lastOrNull()?.let(keys::indexOf) ?: 0
            setSelection(selected.coerceAtLeast(0))
        }
        form.addView(TextView(context).apply { text = "主键" })
        form.addView(picker, LinearLayout.LayoutParams(MATCH, WRAP))
        val message = TextView(context).apply {
            visibility = GONE
            setTextColor(Color.rgb(196, 55, 45))
        }
        form.addView(message)
        val builder = AlertDialog.Builder(context)
            .setTitle(if (index == null) "添加快捷键" else "编辑快捷键")
            .setView(dialogScroll(form))
            .setNegativeButton("取消", null)
            .setPositiveButton("保存", null)
        if (index != null) builder.setNeutralButton("删除") { _, _ -> confirmDelete(index) }
        val editor = showDialog(builder)
        editor.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val order = (previous?.codes.orEmpty() + boxes.keys).distinct()
            val codes = order.filter { boxes[it]?.isChecked == true } +
                listOfNotNull(keys.getOrNull(picker.selectedItemPosition)?.takeUnless { it == 0 })
            if (!RemotePanelKeys.validChord(codes)) {
                message.text = "请选择修饰键或主键。"
                message.visibility = VISIBLE
                return@setOnClickListener
            }
            val label = KeyPanelShortcutCodec.label(name.text.toString()).ifEmpty { RemotePanelKeys.describe(codes) }
            val item = RemotePanelShortcut(label, codes)
            val updated = shortcuts.toMutableList().apply { if (index == null) add(item) else set(index, item) }
            editor.dismiss()
            saveShortcuts(updated)
        }
    }

    private fun confirmDelete(index: Int) {
        val shortcut = shortcuts.getOrNull(index) ?: return
        showDialog(AlertDialog.Builder(context).setTitle("删除快捷键")
            .setMessage("删除「${shortcut.label}」？")
            .setNegativeButton("取消", null)
            .setPositiveButton("删除") { _, _ ->
                saveShortcuts(shortcuts.toMutableList().apply { removeAt(index) })
            })
    }

    private fun saveShortcuts(items: List<RemotePanelShortcut>) {
        store.saveShortcuts(items)
        shortcuts = items
        rebuild(Panel.SHORTCUTS)
    }

    private fun editSize(current: Panel) {
        cancelInput()
        val form = dialogForm()
        val isKeyboard = current == Panel.KEYBOARD
        val window = windowHeight()
        val defaultHeight = defaultHeight(current, window)
        var scale = size.scale
        var height = size.height
        addSlider(form, "按键大小", KeyPanelSizing.MIN_SCALE, KeyPanelSizing.MAX_SCALE,
            scale, appliedScale.coerceAtLeast(KeyPanelSizing.MIN_SCALE)) { scale = it }
        addSlider(form, "面板高度上限", KeyPanelSizing.MIN_HEIGHT, KeyPanelSizing.MAX_HEIGHT,
            height, defaultHeight) { height = it }
        fun save(value: KeyPanelSize) {
            store.saveSize(isKeyboard, value)
            size = value
            requestLayout()
        }
        showDialog(AlertDialog.Builder(context).setTitle("面板尺寸").setView(dialogScroll(form))
            .setNeutralButton("恢复自动") { _, _ -> save(KeyPanelSize()) }
            .setNegativeButton("取消", null)
            .setPositiveButton("保存") { _, _ -> save(KeyPanelSize(scale, height)) })
    }

    private fun addSlider(
        form: LinearLayout, name: String, minimum: Int, maximum: Int,
        chosen: Int?, automatic: Int, change: (Int) -> Unit,
    ) {
        val caption = TextView(context).apply { text = "$name：${chosen?.let { "$it%" } ?: "自动"}" }
        form.addView(caption)
        form.addView(SeekBar(context).apply {
            contentDescription = name
            max = maximum - minimum
            progress = (chosen ?: automatic).coerceIn(minimum, maximum) - minimum
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                    if (fromUser) {
                        val percent = minimum + progress
                        caption.text = "$name：$percent%"
                        change(percent)
                    }
                }
                override fun onStartTrackingTouch(bar: SeekBar) = Unit
                override fun onStopTrackingTouch(bar: SeekBar) = Unit
            })
        }, LinearLayout.LayoutParams(MATCH, WRAP))
    }

    private fun suggestedScale(current: Panel, width: Int, cap: Int): Int {
        val availableHeight = cap - dp(HEADER_DP + 4)
        return if (current == Panel.KEYBOARD) {
            val widestMainRow = RemotePanelKeys.main.maxOf { row ->
                row.sumOf { (dp(KEY_WIDTH_DP) * it.units).roundToInt() + dp(GAP_DP) }
            }
            minOf(KeyPanelSizing.fit(availableHeight, RemotePanelKeys.main.size * dp(KEY_HEIGHT_DP + GAP_DP)),
                KeyPanelSizing.fit(width - dp(8), widestMainRow))
        } else {
            val rows = (shortcuts.size + 2) / 3
            KeyPanelSizing.fit(availableHeight - dp(24 + 38), rows * dp(SHORTCUT_HEIGHT_DP + GAP_DP))
        }
    }

    private fun applyScale(percent: Int) {
        if (percent == appliedScale) return
        appliedScale = percent
        tiles.forEach { (view, units) ->
            val params = view.layoutParams as LinearLayout.LayoutParams
            val baseHeight = if (units == null) SHORTCUT_HEIGHT_DP else KEY_HEIGHT_DP
            params.height = (dp(baseHeight) * percent / 100).coerceAtLeast(1)
            if (units != null) params.width = (dp(KEY_WIDTH_DP) * units * percent / 100).roundToInt().coerceAtLeast(1)
            if (view is Button) view.textSize = (13f * percent / 100).coerceIn(10f, 22f)
            // The parent is already in onMeasure; remeasure the tile and its row in this pass.
            view.forceLayout()
            var parent = view.parent as? View
            while (parent != null && parent !== this) {
                parent.forceLayout()
                parent = parent.parent as? View
            }
        }
    }

    private fun windowHeight(): Int {
        val frame = Rect()
        if (isAttachedToWindow) getWindowVisibleDisplayFrame(frame)
        return frame.height().takeIf { it > 0 } ?: resources.displayMetrics.heightPixels
    }

    private fun defaultHeight(current: Panel, window: Int): Int = when {
        current == Panel.SHORTCUTS -> 45
        resources.configuration.screenWidthDp > resources.configuration.screenHeightDp && window > 0 ->
            (dp(206) * 100 / window).coerceIn(KeyPanelSizing.MIN_HEIGHT, 45)
        else -> 40
    }

    private fun showDialog(builder: AlertDialog.Builder): AlertDialog {
        dialog?.dismiss()
        return builder.create().also { next ->
            dialog = next
            next.setOnDismissListener { if (dialog === next) dialog = null }
            next.show()
        }
    }

    private fun dialogForm() = vertical().apply { setPadding(dp(20), dp(6), dp(20), dp(6)) }
    private fun dialogScroll(form: LinearLayout) = ScrollView(context).apply { addView(form) }
    private fun vertical() = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    private fun horizontal() = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
    private fun headerParams() = LinearLayout.LayoutParams(dp(48), dp(38)).apply { marginStart = dp(4) }

    private fun button(label: String, action: () -> Unit) = Button(context).apply {
        text = label
        setTextColor(Color.WHITE)
        textSize = 13f
        isAllCaps = false
        isFocusable = false
        minWidth = 0
        minimumWidth = 0
        minHeight = 0
        minimumHeight = 0
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
        setPadding(dp(3), 0, dp(3), 0)
        background = StateListDrawable().apply {
            addState(intArrayOf(-android.R.attr.state_enabled), buttonFill(Color.rgb(54, 56, 61)))
            addState(intArrayOf(android.R.attr.state_selected), buttonFill(Color.rgb(22, 107, 85)))
            addState(intArrayOf(android.R.attr.state_pressed), buttonFill(Color.rgb(52, 93, 128)))
            addState(intArrayOf(), buttonFill(Color.rgb(37, 48, 62)))
        }
        setOnClickListener { if (active && isShown) action() }
    }

    private fun buttonFill(color: Int) = GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(5).toFloat()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).roundToInt()

    private companion object {
        const val MATCH = LayoutParams.MATCH_PARENT
        const val WRAP = LayoutParams.WRAP_CONTENT
        const val HEADER_DP = 42
        const val KEY_WIDTH_DP = 36
        const val KEY_HEIGHT_DP = 40
        const val SHORTCUT_HEIGHT_DP = 46
        const val GAP_DP = 3
    }
}
