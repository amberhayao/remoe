package top.ozaoza.remoe.input

import android.app.AlertDialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.math.roundToInt

/** A wrap-content overlay hosted directly by the session FrameLayout. */
class RemoteToolbar(
    context: Context,
    private val menuButton: Button,
    actions: List<Button>,
    private val onToggle: (Boolean) -> Unit,
) : FrameLayout(context) {
    // The caller owns each button and its action. Use the original index as its persisted identity.
    private val actions = actions.toList()
    private val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    private var sizeDp = prefs.getInt(KEY_SIZE, DEFAULT_SIZE).takeIf { it in SIZES } ?: DEFAULT_SIZE
    private var collapseSeconds = prefs.getInt(KEY_COLLAPSE, DEFAULT_COLLAPSE)
        .takeIf { it in COLLAPSE_SECONDS } ?: DEFAULT_COLLAPSE
    private var order = toolbarActionOrder(prefs.getString(KEY_ORDER, null), actions.size)
    private var position = ToolbarPosition(prefs.getFloat(KEY_X, -1f), prefs.getFloat(KEY_Y, -1f))
        .takeIf { it.isValid() }
    private var expanded = false
    private var settingsDialog: AlertDialog? = null
    private var touchInProgress = false
    private val autoCollapse = Runnable { if (expanded && settingsDialog == null && isShown) onToggle(false) }

    private val actionRows = column()
    private val settingsRows = column().apply {
        setPadding(dp(8), dp(6), dp(8), dp(6))
        background = GradientDrawable().apply {
            setColor(Color.rgb(28, 34, 43))
            cornerRadius = dp(10).toFloat()
        }
    }
    private val scroll = object : ScrollView(context) {
        override fun dispatchTouchEvent(event: MotionEvent): Boolean {
            // Do not eat a remote gesture that starts in a gap between action buttons.
            if (event.actionMasked == MotionEvent.ACTION_DOWN) {
                val x = event.x + scrollX - actionRows.left
                val y = event.y + scrollY - actionRows.top
                if (this@RemoteToolbar.actions.none { button ->
                    button.visibility == View.VISIBLE && x >= button.left && x < button.right &&
                        y >= button.top && y < button.bottom
                }) return false
            }
            return super.dispatchTouchEvent(event)
        }
    }.apply {
        isFocusable = false
        descendantFocusability = FOCUS_BLOCK_DESCENDANTS
        addView(actionRows, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
    }

    private val touchSlop = ViewConfiguration.get(context).scaledTouchSlop
    private var area: ToolbarArea? = null
    private var placement: ToolbarArea.Placement? = null
    private var drag: HandleGesture? = null

    init {
        isFocusable = false
        descendantFocusability = FOCUS_BLOCK_DESCENDANTS
        addView(scroll)
        addView(menuButton)
        menuButton.isFocusable = false
        menuButton.setOnClickListener { onToggle(!expanded) }
        menuButton.setOnTouchListener { _, event -> handleTouch(event) }
        applyActionOrder()
        updatePanels()
    }

    /** The caller owns the expanded state; applying it never calls onToggle. */
    fun setExpanded(expanded: Boolean) {
        this.expanded = expanded
        updatePanels()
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

    private fun scheduleCollapse() {
        removeCallbacks(autoCollapse)
        if (expanded && settingsDialog == null && !touchInProgress && collapseSeconds > 0 && isAttachedToWindow && isShown) {
            postDelayed(autoCollapse, collapseSeconds * 1_000L)
        }
    }

    override fun onVisibilityAggregated(isVisible: Boolean) {
        super.onVisibilityAggregated(isVisible)
        if (isVisible) scheduleCollapse() else {
            touchInProgress = false
            drag = null
            removeCallbacks(autoCollapse)
        }
    }

    override fun onDetachedFromWindow() {
        settingsDialog?.dismiss()
        removeCallbacks(autoCollapse)
        touchInProgress = false
        drag = null
        super.onDetachedFromWindow()
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        val handled = super.dispatchTouchEvent(event)
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> if (handled) {
                touchInProgress = true
                removeCallbacks(autoCollapse)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> if (touchInProgress) {
                touchInProgress = false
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
        val handleWidth = minOf(dp(sizeDp), availableWidth)
        val handleHeight = minOf(dp(sizeDp), availableHeight)
        menuButton.measure(exact(handleWidth), exact(handleHeight))
        val newArea = ToolbarArea(availableWidth, availableHeight, handleWidth, handleHeight,
            layoutDirection == View.LAYOUT_DIRECTION_RTL)
        area = newArea
        val panelWidth = if (scroll.visibility == VISIBLE) {
            minOf(availableWidth, dp(120 * sizeDp / DEFAULT_SIZE))
        } else 0
        val desiredHeight = if (panelWidth > 0) {
            scroll.measure(exact(panelWidth), MeasureSpec.makeMeasureSpec(availableHeight, MeasureSpec.AT_MOST))
            scroll.measuredHeight
        } else 0
        val result = newArea.place(drag?.position ?: position, panelWidth, desiredHeight, dp(GAP))
        placement = result
        scroll.measure(exact(if (result.panelHeight > 0) panelWidth else 0), exact(result.panelHeight))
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
                    prefs.edit().putFloat(KEY_X, draggedTo.x).putFloat(KEY_Y, draggedTo.y).apply()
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
                if (rank > 0) topMargin = dp(GAP)
            })
        }
    }

    private fun renderSettings() {
        settingsRows.removeAllViews()
        addOption("按钮大小：${sizeDp} dp", SIZES, sizeDp) {
            sizeDp = it
            prefs.edit().putInt(KEY_SIZE, it).apply()
            applyActionOrder()
            requestLayout()
        }
        val seconds = if (collapseSeconds == 0) "关闭" else "$collapseSeconds 秒"
        addOption("自动收起：$seconds", COLLAPSE_SECONDS, collapseSeconds) {
            collapseSeconds = it
            prefs.edit().putInt(KEY_COLLAPSE, it).apply()
        }
        order.forEachIndexed { rank, index ->
            val button = actions[index]
            val label = button.text.takeIf { it.isNotBlank() }
                ?: button.contentDescription?.takeIf { it.isNotBlank() } ?: "操作 ${index + 1}"
            addSettingRow(label, stepButton("↑", "上移 $label", rank > 0) { moveAction(rank, -1) },
                stepButton("↓", "下移 $label", rank < order.lastIndex) { moveAction(rank, 1) })
        }
        settingsRows.addView(settingsButton("恢复默认") {
            sizeDp = DEFAULT_SIZE
            collapseSeconds = DEFAULT_COLLAPSE
            order = toolbarActionOrder(null, actions.size)
            position = null
            prefs.edit().remove(KEY_SIZE).remove(KEY_COLLAPSE).remove(KEY_ORDER).remove(KEY_X).remove(KEY_Y).apply()
            applyActionOrder()
            requestLayout()
            renderSettings()
        }, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, dp(48)))
    }

    private fun moveAction(rank: Int, offset: Int) {
        val next = rank + offset
        if (rank !in order.indices || next !in order.indices) return
        order = order.toMutableList().apply { add(next, removeAt(rank)) }
        prefs.edit().putString(KEY_ORDER, order.joinToString(",")).apply()
        applyActionOrder()
        renderSettings()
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

    private data class HandleGesture(
        val rawX: Float, val rawY: Float, val x: Int, val y: Int,
        var position: ToolbarPosition? = null,
        var cancelled: Boolean = false,
    )

    private companion object {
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
