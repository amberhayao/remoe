package top.ozaoza.remoe.input

import android.app.AlertDialog
import android.content.ClipData
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.DragEvent
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import kotlin.math.roundToInt

/** A wrap-content overlay hosted directly by the session FrameLayout. */
class RemoteToolbar(
    context: Context,
    private val menuButton: Button,
    actions: List<Action>,
    private val onToggle: (Boolean) -> Unit,
) : FrameLayout(context) {
    data class Action(val button: Button, val icon: ToolbarIcon)

    private enum class Style(val label: String) {
        VERTICAL("竖向图标"), HORIZONTAL("横向图标（菜单在左）"), TEXT("原工具栏（文字）"),
    }

    // Retain the caller’s buttons and callbacks, as well as the text toolbar’s stored indices.
    private val actions = actions.map { it.button }
    private val icons = actions.map { it.icon }
    private val labels = this.actions.map { it.text }.toMutableList()
    private val appearances = this.actions.map(::TextAppearance)
    private val activeActions = BooleanArray(this.actions.size)
    private val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    private var style = Style.entries.firstOrNull { it.name == prefs.getString(KEY_STYLE, null) } ?: Style.VERTICAL
    private val compact: Boolean get() = style != Style.TEXT
    private val horizontal: Boolean get() = style == Style.HORIZONTAL
    private var scalePercent = prefInt(KEY_SCALE, SCALE_RANGE, 100)
    private var labelWidthDp = prefInt(KEY_LABEL_WIDTH, LABEL_WIDTH_RANGE, 56)
    private var lengthPercent = prefInt(KEY_LENGTH, LENGTH_RANGE, 100)
    private var labelSeconds = prefInt(KEY_LABEL_SECONDS, ALWAYS..10, 4)
    private var textSizeDp = 0
    private val sizeDp: Int get() = if (compact) (38 * scalePercent / 100f).roundToInt() else textSizeDp
    private var collapseSeconds = DEFAULT_COLLAPSE
    private var order = emptyList<Int>()
    private var position: ToolbarPosition? = null
    private var labelsVisible = false
    private var reordering = false
    private var expanded = false
    val isExpanded: Boolean get() = expanded
    private var settingsDialog: AlertDialog? = null
    private var touchInProgress = false
    private val autoCollapse = Runnable { if (timersActive()) onToggle(false) }
    private val hideLabels = Runnable { setLabelsVisible(false) }

    private fun prefInt(key: String, values: IntRange, default: Int) =
        prefs.getInt(key, default).takeIf { it in values } ?: default

    private fun styleKey(key: String) = if (compact) "compact_$key" else key

    private fun loadStyleSettings() {
        textSizeDp = prefs.getInt(KEY_SIZE, DEFAULT_SIZE).takeIf { it in SIZES } ?: DEFAULT_SIZE
        collapseSeconds = if (compact) {
            prefs.getInt(styleKey(KEY_COLLAPSE), DEFAULT_COLLAPSE)
                .takeIf { it == ALWAYS || it in BUTTON_SECONDS } ?: DEFAULT_COLLAPSE
        } else {
            prefs.getInt(KEY_COLLAPSE, DEFAULT_COLLAPSE).takeIf { it in COLLAPSE_SECONDS } ?: DEFAULT_COLLAPSE
        }
        val stored = prefs.getString(styleKey(KEY_ORDER), null)
        order = if (compact) {
            val builtIn = icons.indices.sortedBy { icons[it].ordinal }
            val byName = icons.withIndex().associate { it.value.name to it.index }
            (stored.orEmpty().split(',').mapNotNull(byName::get) + builtIn).distinct()
        } else toolbarActionOrder(stored, actions.size)
        position = ToolbarPosition(prefs.getFloat(styleKey(KEY_X), -1f), prefs.getFloat(styleKey(KEY_Y), -1f))
            .takeIf { it.isValid() }
    }

    private val actionRows = column()
    private val settingsRows = column().apply {
        setPadding(dp(8), dp(6), dp(8), dp(6))
        background = GradientDrawable().apply {
            setColor(Color.rgb(28, 34, 43))
            cornerRadius = dp(10).toFloat()
        }
    }
    private val verticalScroll = object : ScrollView(context) {
        override fun dispatchTouchEvent(event: MotionEvent): Boolean =
            hitsAction(this, event) && super.dispatchTouchEvent(event)
    }
    private val horizontalScroll = object : HorizontalScrollView(context) {
        override fun dispatchTouchEvent(event: MotionEvent): Boolean =
            hitsAction(this, event) && super.dispatchTouchEvent(event)
    }
    private var scroll: ViewGroup = if (horizontal) horizontalScroll else verticalScroll

    // Do not eat a remote gesture that starts in a gap between action buttons.
    private fun hitsAction(host: ViewGroup, event: MotionEvent): Boolean {
        if (event.actionMasked != MotionEvent.ACTION_DOWN) return true
        val x = event.x + host.scrollX - actionRows.left
        val y = event.y + host.scrollY - actionRows.top
        return actions.any { it.visibility == VISIBLE && x >= it.left && x < it.right && y >= it.top && y < it.bottom }
    }

    private fun attachPanel() {
        removeView(scroll)
        scroll.removeAllViews()
        scroll = if (horizontal) horizontalScroll else verticalScroll
        scroll.layoutDirection = if (horizontal) LAYOUT_DIRECTION_LTR else LAYOUT_DIRECTION_INHERIT
        actionRows.orientation = if (horizontal) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        scroll.addView(actionRows, LayoutParams(
            if (horizontal) LayoutParams.WRAP_CONTENT else LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT,
        ))
        addView(scroll, 0)
    }

    private val touchSlop = ViewConfiguration.get(context).scaledTouchSlop
    private var area: ToolbarArea? = null
    private var placement: ToolbarArea.Placement? = null
    private var drag: HandleGesture? = null

    init {
        isFocusable = false
        descendantFocusability = FOCUS_BLOCK_DESCENDANTS
        for (host in listOf(verticalScroll, horizontalScroll)) {
            host.isFocusable = false
            host.descendantFocusability = FOCUS_BLOCK_DESCENDANTS
        }
        attachPanel()
        addView(menuButton)
        menuButton.isFocusable = false
        menuButton.setOnClickListener { onToggle(!expanded) }
        menuButton.setOnTouchListener { _, event -> handleTouch(event) }
        actionRows.setOnDragListener { _, event -> reorder(event) }
        loadStyleSettings()
        applyActionOrder()
        updatePanels()
    }

    /** The caller owns the expanded state; applying it never calls onToggle. */
    fun setExpanded(expanded: Boolean) {
        this.expanded = expanded
        setLabelsVisible(expanded && labelSeconds != 0)
        updatePanels()
    }

    /** A remote gesture hides only finite-time labels and does not restart either timer. */
    fun collapseLabelsNow() {
        if (!compact || labelSeconds == ALWAYS) return
        removeCallbacks(hideLabels)
        setLabelsVisible(false)
    }

    fun setActionLabel(button: Button, label: CharSequence, active: Boolean = false) {
        val index = actions.indexOf(button)
        if (index < 0) return
        labels[index] = label
        activeActions[index] = active
        applyLabel(index)
    }

    fun collapseAfterAction() {
        if (!compact) onToggle(false)
    }

    /** Works from the home screen even while the toolbar is hidden. */
    fun showSettings() {
        if (settingsDialog != null) return
        renderSettings()
        val settingsScroll = ScrollView(context).apply {
            isFocusable = false
            descendantFocusability = FOCUS_BLOCK_DESCENDANTS
            addView(settingsRows, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle("浮动工具栏设置")
            .setView(settingsScroll)
            .setNegativeButton("关闭", null)
            .create()
        dialog.setCanceledOnTouchOutside(false)
        dialog.setOnDismissListener {
            settingsScroll.removeView(settingsRows)
            settingsDialog = null
            scheduleCollapse()
        }
        dialog.show()
        settingsDialog = dialog
        scheduleCollapse()
    }

    private fun updatePanels() {
        val hasPanel = expanded && actions.isNotEmpty()
        scroll.visibility = if (hasPanel) VISIBLE else GONE
        if (!hasPanel) scroll.scrollTo(0, 0)
        scheduleCollapse()
    }

    private fun timersActive() =
        expanded && settingsDialog == null && !touchInProgress && !reordering && isAttachedToWindow && isShown

    private fun clearTimers() {
        removeCallbacks(autoCollapse)
        removeCallbacks(hideLabels)
    }

    private fun scheduleCollapse() {
        clearTimers()
        if (!timersActive()) return
        if (collapseSeconds > 0) postDelayed(autoCollapse, collapseSeconds * 1_000L)
        if (compact && labelsVisible && labelSeconds > 0) postDelayed(hideLabels, labelSeconds * 1_000L)
    }

    override fun onVisibilityAggregated(isVisible: Boolean) {
        super.onVisibilityAggregated(isVisible)
        if (isVisible) scheduleCollapse() else {
            touchInProgress = false
            reordering = false
            drag = null
            clearTimers()
        }
    }

    override fun onDetachedFromWindow() {
        settingsDialog?.dismiss()
        clearTimers()
        touchInProgress = false
        reordering = false
        drag = null
        super.onDetachedFromWindow()
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        val handled = super.dispatchTouchEvent(event)
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> if (handled) {
                touchInProgress = true
                clearTimers()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> if (touchInProgress) {
                touchInProgress = false
                if (compact && expanded && !reordering && event.actionMasked == MotionEvent.ACTION_UP) {
                    setLabelsVisible(labelSeconds != 0)
                }
                scheduleCollapse()
            }
        }
        return handled
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // FrameLayout has already subtracted its padding and this view's margins, including the
        // keyboard reservation. Use those actual constraints rather than the display metrics.
        val availableWidth = MeasureSpec.getSize(widthMeasureSpec)
        val availableHeight = MeasureSpec.getSize(heightMeasureSpec)
        val handleHeight = minOf(dp(sizeDp), availableHeight)
        val handleWidth = if (horizontal) minOf(handleHeight, availableWidth / 2)
            else minOf(dp(sizeDp), availableWidth)
        menuButton.measure(exact(handleWidth), exact(handleHeight))
        val gap = dp(GAP)
        val newArea = ToolbarArea(availableWidth, availableHeight, handleWidth, handleHeight,
            layoutDirection == View.LAYOUT_DIRECTION_RTL, gap.takeIf { horizontal })
        area = newArea
        val currentPosition = drag?.position ?: position
        val result = if (horizontal) {
            val desiredWidth = if (scroll.visibility == VISIBLE) {
                scroll.measure(atMost(availableWidth), exact(handleHeight))
                minOf(scroll.measuredWidth, ((availableWidth - handleWidth - gap) * lengthPercent / 100)
                    .coerceAtLeast(dp(80)))
            } else 0
            newArea.placeHorizontal(currentPosition, desiredWidth, gap)
        } else {
            val panelWidth = if (scroll.visibility != VISIBLE) 0 else minOf(availableWidth,
                if (compact) compactButtonWidth() else dp(120 * sizeDp / DEFAULT_SIZE))
            val budget = if (availableWidth <= availableHeight) availableHeight / 2 else availableHeight - handleHeight - gap
            val heightCap = if (compact) minOf(availableHeight,
                (budget * lengthPercent / 100).coerceAtLeast(dp(80))) else availableHeight
            val desiredHeight = if (panelWidth > 0) {
                scroll.measure(exact(panelWidth), atMost(heightCap))
                scroll.measuredHeight
            } else 0
            newArea.place(currentPosition, panelWidth, desiredHeight, gap)
        }
        placement = result
        scroll.measure(exact(result.panelWidth), exact(result.panelHeight))
        setMeasuredDimension(result.width, result.height)
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        val result = placement ?: return
        val holder = parent as? FrameLayout
        val margins = layoutParams as? MarginLayoutParams
        if (holder != null) {
            translationX = (holder.paddingLeft + (margins?.leftMargin ?: 0) + result.left - left).toFloat()
            translationY = (holder.paddingTop + (margins?.topMargin ?: 0) + result.top - top).toFloat()
        }
        placeChild(menuButton, result.handleX - result.left, result.handleY - result.top)
        placeChild(scroll, result.panelX - result.left, result.panelY - result.top)
    }

    private fun placeChild(view: View, x: Int, y: Int) {
        view.layout(x, y, x + view.measuredWidth, y + view.measuredHeight)
    }

    private fun handleTouch(event: MotionEvent): Boolean = when (event.actionMasked) {
        MotionEvent.ACTION_DOWN -> {
            drag = placement?.let { HandleGesture(event.rawX, event.rawY, it.handleX, it.handleY) }
            false // Keep Button pressed state, click and accessibility behavior for taps.
        }
        MotionEvent.ACTION_MOVE -> {
            val gesture = drag
            if (gesture == null || gesture.cancelled) {
                gesture?.cancelled == true
            } else {
                val dx = event.rawX - gesture.rawX
                val dy = event.rawY - gesture.rawY
                val beyondSlop = dx * dx + dy * dy > touchSlop.toFloat() * touchSlop
                if (gesture.position == null && beyondSlop) {
                    cancelMenuPress(event)
                    parent?.requestDisallowInterceptTouchEvent(true)
                }
                if (gesture.position != null || beyondSlop) {
                    gesture.position = area?.positionAt(gesture.x + dx, gesture.y + dy, position)
                    requestLayout()
                }
                gesture.position != null
            }
        }
        MotionEvent.ACTION_POINTER_DOWN -> {
            val gesture = drag
            if (gesture != null && !gesture.cancelled) {
                cancelMenuPress(event)
                gesture.cancelled = true
                gesture.position = null
                requestLayout()
            }
            gesture != null
        }
        MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
            val gesture = drag
            val draggedTo = gesture?.position
            val consumed = draggedTo != null || gesture?.cancelled == true
            drag = null
            if (consumed) {
                if (draggedTo != null && event.actionMasked == MotionEvent.ACTION_UP) {
                    position = draggedTo
                    prefs.edit().putFloat(styleKey(KEY_X), draggedTo.x).putFloat(styleKey(KEY_Y), draggedTo.y).apply()
                }
                parent?.requestDisallowInterceptTouchEvent(false)
                requestLayout()
            }
            consumed
        }
        else -> drag?.cancelled == true || drag?.position != null
    }

    private fun cancelMenuPress(event: MotionEvent) {
        val cancel = MotionEvent.obtain(event)
        cancel.action = MotionEvent.ACTION_CANCEL
        menuButton.onTouchEvent(cancel)
        cancel.recycle()
    }

    private fun applyActionOrder() {
        actionRows.removeAllViews()
        order.forEachIndexed { rank, index ->
            val button = actions[index]
            button.isFocusable = false
            actionRows.addView(button, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, dp(sizeDp)).apply {
                if (rank > 0) {
                    if (horizontal) leftMargin = dp(GAP) else topMargin = dp(GAP)
                }
            })
            if (compact) {
                button.setOnLongClickListener {
                    it.startDragAndDrop(ClipData.newPlainText("", ""), DragShadowBuilder(it), it, 0)
                }
            } else {
                button.setOnLongClickListener(null)
                button.isLongClickable = false
            }
        }
        applyActionAppearance()
    }

    private fun compactButtonWidth() = dp(sizeDp) +
        if (labelsVisible) dp((labelWidthDp * scalePercent / 100f).roundToInt()) else 0

    private fun setLabelsVisible(visible: Boolean) {
        if (labelsVisible == visible) return
        labelsVisible = visible
        if (compact) applyActionAppearance()
    }

    private fun applyLabel(index: Int) {
        val button = actions[index]
        button.text = if (compact && !labelsVisible) "" else labels[index]
        button.contentDescription = if (compact) labels[index] else appearances[index].description
        button.backgroundTintList = if (compact && activeActions[index]) ACTIVE_TINT else appearances[index].backgroundTint
    }

    private fun applyActionAppearance() {
        actions.forEachIndexed { index, button ->
            val original = appearances[index]
            applyLabel(index)
            if (compact) {
                val side = dp((20 * scalePercent / 100f).roundToInt())
                val left = ((dp(sizeDp) - side) / 2).coerceAtLeast(0)
                button.gravity = Gravity.LEFT or Gravity.CENTER_VERTICAL
                button.setPadding(left, 0, if (labelsVisible) dp(4) else 0, 0)
                button.compoundDrawablePadding = left
                button.maxLines = 1
                button.ellipsize = TextUtils.TruncateAt.END
                val maxSp = (12 * scalePercent / 100f).roundToInt()
                button.setAutoSizeTextTypeUniformWithConfiguration(maxSp / 2, maxSp, 1, TypedValue.COMPLEX_UNIT_SP)
                val glyph = RemoteToolbarIcon(icons[index], button.currentTextColor).apply { setBounds(0, 0, side, side) }
                button.setCompoundDrawables(glyph, null, null, null)
                button.layoutParams = (button.layoutParams as LinearLayout.LayoutParams).apply {
                    width = if (horizontal) compactButtonWidth() else LayoutParams.MATCH_PARENT
                }
            } else {
                original.restore(button)
            }
        }
        requestLayout()
    }

    private fun reorder(event: DragEvent): Boolean {
        val button = event.localState as? Button ?: return false
        val index = actions.indexOf(button)
        if (!compact || index < 0) return false
        val coordinate = if (horizontal) event.x else event.y
        when (event.action) {
            DragEvent.ACTION_DRAG_STARTED -> {
                reordering = true
                clearTimers()
            }
            DragEvent.ACTION_DRAG_LOCATION -> {
                val offset = if (horizontal) scroll.scrollX else scroll.scrollY
                val viewport = if (horizontal) scroll.width else scroll.height
                val edge = minOf(dp(24), viewport / 4)
                val delta = when {
                    coordinate - offset < edge -> -dp(12)
                    coordinate - offset > viewport - edge -> dp(12)
                    else -> 0
                }
                if (horizontal) scroll.scrollBy(delta, 0) else scroll.scrollBy(0, delta)
            }
            DragEvent.ACTION_DROP -> {
                val visible = order.filter { actions[it].visibility == VISIBLE }
                val target = visible.firstOrNull {
                    coordinate < (if (horizontal) actions[it].right else actions[it].bottom)
                } ?: visible.lastOrNull() ?: return false
                val rank = order.indexOf(index)
                moveAction(rank, order.indexOf(target) - rank)
            }
            DragEvent.ACTION_DRAG_ENDED -> {
                reordering = false
                setLabelsVisible(expanded && labelSeconds != 0)
                scheduleCollapse()
            }
        }
        return true
    }

    private fun renderSettings() {
        settingsRows.removeAllViews()
        val modes = RadioGroup(context)
        for (candidate in Style.entries) {
            modes.addView(RadioButton(context).apply {
                id = View.generateViewId()
                text = candidate.label
                setTextColor(Color.WHITE)
                isChecked = candidate == style
                setOnClickListener {
                    if (style != candidate) {
                        style = candidate
                        prefs.edit().putString(KEY_STYLE, style.name).apply()
                        loadStyleSettings()
                        attachPanel()
                        scroll.scrollTo(0, 0)
                        setExpanded(expanded)
                        applyActionOrder()
                        renderSettings()
                    }
                }
            })
        }
        settingsRows.addView(modes)
        if (compact) {
            addSlider("文字显示时间", 0..10, labelSeconds, " 秒", allowAlways = true) {
                labelSeconds = it
                prefs.edit().putInt(KEY_LABEL_SECONDS, it).apply()
                setLabelsVisible(expanded && it != 0)
            }
            addSlider("按钮显示时间", BUTTON_SECONDS, collapseSeconds, " 秒", allowAlways = true) {
                collapseSeconds = it
                prefs.edit().putInt(styleKey(KEY_COLLAPSE), it).apply()
            }
            addSlider("按钮大小", SCALE_RANGE, scalePercent, "%") {
                scalePercent = it
                prefs.edit().putInt(KEY_SCALE, it).apply()
                applyActionOrder()
            }
            addSlider("文字区宽度", LABEL_WIDTH_RANGE, labelWidthDp, " dp") {
                labelWidthDp = it
                prefs.edit().putInt(KEY_LABEL_WIDTH, it).apply()
                applyActionAppearance()
            }
            addSlider("按钮栏长度", LENGTH_RANGE, lengthPercent, "%") {
                lengthPercent = it
                prefs.edit().putInt(KEY_LENGTH, it).apply()
                requestLayout()
            }
        } else {
            addOption("按钮大小：${sizeDp} dp", SIZES, sizeDp) {
                textSizeDp = it
                prefs.edit().putInt(KEY_SIZE, it).apply()
                applyActionOrder()
            }
            val seconds = if (collapseSeconds == 0) "关闭" else "$collapseSeconds 秒"
            addOption("自动收起：$seconds", COLLAPSE_SECONDS, collapseSeconds) {
                collapseSeconds = it
                prefs.edit().putInt(KEY_COLLAPSE, it).apply()
            }
        }
        order.forEachIndexed { rank, index ->
            val label = labels[index].takeIf { it.isNotBlank() }
                ?: appearances[index].description?.takeIf { it.isNotBlank() } ?: "操作 ${index + 1}"
            addSettingRow(label, stepButton("↑", "上移 $label", rank > 0) { moveAction(rank, -1) },
                stepButton("↓", "下移 $label", rank < order.lastIndex) { moveAction(rank, 1) })
        }
        settingsRows.addView(settingsButton("恢复默认") {
            val editor = prefs.edit()
            for (key in listOf(KEY_SIZE, KEY_COLLAPSE, KEY_ORDER, KEY_X, KEY_Y)) editor.remove(styleKey(key))
            if (compact) {
                for (key in listOf(KEY_STYLE, KEY_SCALE, KEY_LABEL_WIDTH, KEY_LENGTH, KEY_LABEL_SECONDS)) editor.remove(key)
                style = Style.VERTICAL
                scalePercent = 100
                labelWidthDp = 56
                lengthPercent = 100
                labelSeconds = 4
            }
            editor.apply()
            loadStyleSettings()
            attachPanel()
            scroll.scrollTo(0, 0)
            setExpanded(expanded)
            applyActionOrder()
            renderSettings()
        }, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, dp(48)))
    }

    private fun moveAction(rank: Int, offset: Int) {
        val next = rank + offset
        if (rank == next || rank !in order.indices || next !in order.indices) return
        order = order.toMutableList().apply { add(next, removeAt(rank)) }
        val stored = if (compact) order.joinToString(",") { icons[it].name } else order.joinToString(",")
        prefs.edit().putString(styleKey(KEY_ORDER), stored).apply()
        applyActionOrder()
        if (settingsDialog != null) renderSettings()
    }

    private fun addSlider(
        label: String, range: IntRange, current: Int, unit: String, allowAlways: Boolean = false, apply: (Int) -> Unit,
    ) {
        val caption = TextView(context).apply { setTextColor(Color.WHITE) }
        val slider = SeekBar(context).apply {
            max = range.last - range.first
            progress = (current - range.first).coerceAtLeast(0)
            contentDescription = label
        }
        fun render(value: Int) {
            caption.text = "$label：" + when (value) {
                ALWAYS -> "一直显示"
                0 -> "不显示"
                else -> "$value$unit"
            }
            slider.isEnabled = value != ALWAYS
        }
        render(current)
        slider.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            private var tracking = false
            override fun onProgressChanged(bar: SeekBar, progress: Int, fromUser: Boolean) {
                if (!fromUser) return
                val value = range.first + progress
                render(value)
                if (!tracking) apply(value)
            }
            override fun onStartTrackingTouch(bar: SeekBar) { tracking = true }
            override fun onStopTrackingTouch(bar: SeekBar) {
                tracking = false
                apply(range.first + bar.progress)
            }
        })
        settingsRows.addView(caption)
        settingsRows.addView(slider)
        if (allowAlways) settingsRows.addView(android.widget.CheckBox(context).apply {
            text = "$label：一直显示"
            setTextColor(Color.WHITE)
            isChecked = current == ALWAYS
            setOnCheckedChangeListener { _, checked ->
                val value = if (checked) ALWAYS else range.first + slider.progress
                render(value)
                apply(value)
            }
        })
    }

    private fun addOption(label: String, values: List<Int>, current: Int, apply: (Int) -> Unit) {
        val index = values.indexOf(current)
        fun change(offset: Int) {
            values.getOrNull(index + offset)?.let {
                apply(it)
                renderSettings()
            }
        }
        addSettingRow(label, stepButton("−", "减小 $label", index > 0) { change(-1) },
            stepButton("+", "增大 $label", index < values.lastIndex) { change(1) })
    }

    private fun addSettingRow(label: CharSequence, vararg buttons: Button) {
        val row = LinearLayout(context).apply { gravity = Gravity.CENTER_VERTICAL }
        row.addView(TextView(context).apply {
            text = label
            textSize = 14f
            setTextColor(Color.WHITE)
        }, LinearLayout.LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
        buttons.forEach { button ->
            row.addView(button, LinearLayout.LayoutParams(dp(48), dp(48)))
        }
        settingsRows.addView(row, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
    }

    private fun stepButton(text: String, description: String, enabled: Boolean, onClick: () -> Unit): Button =
        settingsButton(text, onClick).apply {
            contentDescription = description
            isEnabled = enabled
            alpha = if (enabled) 1f else 0.45f
        }

    private fun settingsButton(label: String, onClick: () -> Unit): Button = Button(context).apply {
        text = label
        textSize = 14f
        isAllCaps = false
        isFocusable = false
        minWidth = 0
        minHeight = 0
        setPadding(0, 0, 0, 0)
        backgroundTintList = ColorStateList.valueOf(Color.rgb(57, 70, 84))
        setTextColor(Color.WHITE)
        setOnClickListener { onClick() }
    }

    private fun column() = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).roundToInt()
    private fun exact(value: Int): Int = MeasureSpec.makeMeasureSpec(value, MeasureSpec.EXACTLY)

    private fun atMost(value: Int) = MeasureSpec.makeMeasureSpec(value, MeasureSpec.AT_MOST)

    private data class HandleGesture(
        val rawX: Float, val rawY: Float, val x: Int, val y: Int,
        var position: ToolbarPosition? = null,
        var cancelled: Boolean = false,
    )

    private class TextAppearance(button: Button) {
        val description: CharSequence? = button.contentDescription
        val backgroundTint = button.backgroundTintList
        private val textSize = button.textSize
        private val gravity = button.gravity
        private val ellipsize = button.ellipsize
        private val maxLines = button.maxLines
        private val padding = intArrayOf(button.paddingLeft, button.paddingTop, button.paddingRight, button.paddingBottom)
        private val drawablePadding = button.compoundDrawablePadding
        private val drawables = button.compoundDrawables

        fun restore(button: Button) {
            button.setAutoSizeTextTypeWithDefaults(TextView.AUTO_SIZE_TEXT_TYPE_NONE)
            button.setTextSize(TypedValue.COMPLEX_UNIT_PX, textSize)
            button.gravity = gravity
            button.ellipsize = ellipsize
            button.maxLines = maxLines
            button.setPadding(padding[0], padding[1], padding[2], padding[3])
            button.compoundDrawablePadding = drawablePadding
            button.setCompoundDrawables(drawables[0], drawables[1], drawables[2], drawables[3])
        }
    }

    private companion object {
        const val ALWAYS = -1
        const val KEY_STYLE = "style"
        const val KEY_SCALE = "compact_scale_percent"
        const val KEY_LABEL_WIDTH = "compact_label_width_dp"
        const val KEY_LENGTH = "compact_length_percent"
        const val KEY_LABEL_SECONDS = "compact_label_seconds"
        val BUTTON_SECONDS = 10..180
        val SCALE_RANGE = 60..160
        val LABEL_WIDTH_RANGE = 34..120
        val LENGTH_RANGE = 30..100
        val ACTIVE_TINT = ColorStateList.valueOf(Color.rgb(42, 88, 131))
        const val PREFS = "remote_toolbar"
        const val KEY_SIZE = "button_size_dp"
        const val KEY_COLLAPSE = "collapse_seconds"
        const val KEY_ORDER = "action_order"
        const val KEY_X = "position_x"
        const val KEY_Y = "position_y"
        const val DEFAULT_SIZE = 48
        const val DEFAULT_COLLAPSE = 30
        const val GAP = 6
        val SIZES = listOf(40, 48, 56, 64)
        val COLLAPSE_SECONDS = listOf(0, 5, 10, 30, 60)
    }
}
