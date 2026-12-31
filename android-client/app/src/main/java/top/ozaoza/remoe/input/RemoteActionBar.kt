package top.ozaoza.remoe.input

import android.content.ClipData
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.TypedValue
import android.view.DragEvent
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import top.ozaoza.remoe.settings.ActionBarSettings
import kotlin.math.hypot
import kotlin.math.min

/**
 * 一行按钮在**两个轴**上各自的边距：`(marginStart, topMargin)`。
 *
 * ## 为什么必须一次给出两个轴
 *
 * 这两个值会被直接写回 `LayoutParams`。过去只写"当前方向需要的那个轴"：
 *
 * ```kotlin
 * if (horizontal) params.marginStart = gap else params.topMargin = gap
 * ```
 *
 * 换方向时**另一个轴的值没人清**，于是竖排留下的 `topMargin` 在横排里**依然生效**，
 * 把按钮整体往下推。用户报的"按钮上下错位"就是这个机制 —— 实测（2026-09-30，平板横排）：
 *
 * ```
 * 菜单键   y 306~399  中心 352.5
 * 性能键   y 298~391  中心 344.5   ← 偏上 8px
 * 其余五个 y 315~408  中心 361.5   ← 偏下 9px
 * ```
 *
 * 三者高度**都是 93px**（`rowHeight`）⇒ 差的是**位置**，不是尺寸。
 *
 * ★ 纯函数，可穷举单测：它同时管"加间隔"和"清另一个轴"，两件事都错不得 ——
 *   只清不设会让按钮粘在一起，只设不清就会留下这次的错位。
 *
 * @param withLeadGap 该行是否需要在**生长方向**前面留出间隔（第一行不留）。
 * @param horizontal 横排（按钮往右长、限宽）还是竖排（往下长、限高）。
 * @param gapPx 间隔的像素值；负值按 0 处理。
 * @return `(marginStart, topMargin)` —— **当前是用不到的那个轴恒为 0**。
 */
fun rowGapMargins(withLeadGap: Boolean, horizontal: Boolean, gapPx: Int): Pair<Int, Int> {
    val gap = if (withLeadGap) gapPx.coerceAtLeast(0) else 0
    return if (horizontal) gap to 0 else 0 to gap
}

/**
 * The remote session's action bar: one small icon button that opens a column of icon buttons.
 *
 * ## The three problems this replaces
 *
 * 1. **The whole right edge used to swallow touches.** The action list was a plain [ScrollView]
 *    stretched to nearly the full screen height, and `ScrollView` consumes a touch whenever it has a
 *    child — including when that child is `GONE` and the area is visibly empty. So every tap on the
 *    right strip did nothing on the desktop, which is worst in portrait where that strip is a large
 *    share of a narrow screen. [PassThroughScrollView] fixes it by only consuming touches that land
 *    on a button.
 * 2. **Text-only buttons were wide and unclear.** Every action is now a glyph on a uniform
 *    rounded-square outline, with the label appearing when the menu opens and hiding again after a
 *    few seconds.
 * 3. **A full-height column never collapsed.** It now folds away by itself after the configured
 *    idle time.
 *
 * ## The numbers are the user's now (2026-09-29)
 *
 * Row size, label width and both timeouts come from [ActionBarSettings] rather than from constants
 * here. They were one compromise for one phone; a tablet wanted a bigger column, a small phone a
 * smaller one, and the fixed 64dp label slot left a gap on every button.
 *
 * ## Reordering (2026-09-29, second round)
 *
 * A long press on a button picks it up and the user drops it where they want it; the order sticks.
 * See [startReorder] for why this uses the platform drag-and-drop framework rather than tracking
 * motion events by hand.
 */
class RemoteActionBar(context: Context) : LinearLayout(context) {

    private val handler = Handler(Looper.getMainLooper())
    private val hideLabelsTask = Runnable { setLabelsVisible(false) }
    private val collapseTask = Runnable { setExpanded(false) }

    private val menuButton = RemoteActionButton(context, RemoteActionIcon.MORE, "远程操作")
    private val panel = LinearLayout(context).apply {
        orientation = VERTICAL
        isClickable = false
    }
    /**
     * The two scroll hosts. Only one holds [panel] at a time — a view can have just one parent — and
     * which one is current follows the orientation (see [applyOrientation]).
     *
     * ★ Two concrete hosts rather than one generic one: `ScrollView` and `HorizontalScrollView` share
     *   no usable superclass, and the "only take touches aimed at a button" logic is a dozen lines —
     *   an abstraction layer would cost more than the copy.
     */
    private val verticalScroll = PassThroughScrollView(context).apply {
        isVerticalScrollBarEnabled = true
        addView(
            panel,
            // ★ FrameLayout.LayoutParams, not LinearLayout's: the parent is a ScrollView, and
            // ViewGroup.addView rejects a LayoutParams class it did not generate.
            FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT),
        )
    }
    private val horizontalScroll = PassThroughHorizontalScrollView(context).apply {
        isHorizontalScrollBarEnabled = true
    }

    /** The scroll host in use, so everything else can stay orientation-agnostic. */
    private var scroll: ViewGroup = verticalScroll

    /** True while laid out as a horizontal bar (menu on the left, buttons running right). */
    private var horizontal = false

    /** Buttons by key, in insertion order — which is the built-in order before any reordering. */
    private val buttons = LinkedHashMap<String, RemoteActionButton>()

    /** The key being dragged right now, or null. */
    private var draggedKey: String? = null

    private var expanded = false

    /** The user's sizes and timeouts. Defaults match the historical fixed behaviour exactly. */
    private var settings = ActionBarSettings()

    /**
     * Called with the new order after a drop.
     *
     * A callback rather than writing the store directly, so the bar stays free of persistence and
     * MainActivity keeps one place that saves settings.
     */
    var onOrderChanged: ((List<String>) -> Unit)? = null

    /**
     * Reports a failure while applying appearance. Never let a sizing preference take down the app.
     *
     * A user dragging a slider must not be able to crash the session, and if something inside the
     * layout is genuinely unhappy we want it in the diagnostic log rather than in a tombstone.
     */
    var problemSink: ((String) -> Unit)? = null

    private val scale: Float get() = settings.scalePercent / 100f

    /** Layout height of one row, at the current scale. */
    private val rowHeight: Int get() = dp(ActionBarSettings.BASE_ROW_DP * scale)

    init {
        orientation = VERTICAL
        gravity = Gravity.END
        isClickable = false
        scroll.setOnScrollChangeListener { _, _, _, _, _ -> noteInteraction() }
        setHitTestRoot(scroll)
        menuButton.contentDescription = "展开远程操作"
        menuButton.setOnClickListener { setExpanded(!expanded) }
        addView(menuButton, LayoutParams(rowHeight, rowHeight).apply { gravity = Gravity.END })
        addView(
            scroll,
            LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT).apply {
                topMargin = dp(6f)
            },
        )
        menuButton.applyAppearance(settings.scalePercent, settings.labelWidthDp)
        panel.setOnDragListener { _, event -> handleDrag(event) }
        setExpanded(false)
    }

    /**
     * Applies the user's sizes, timeouts and order.
     *
     * Called on creation and again whenever the settings panel is edited, so the change is visible
     * without reconnecting. Existing buttons are re-measured rather than rebuilt: rebuilding would
     * drop the [RemoteActionButton.active] highlight that carries each mode button's state.
     */
    fun applySettings(value: ActionBarSettings) {
        settings = value
        // Orientation first: it decides which scroll host holds the panel and how the rows gap, and
        // everything below measures against that.
        applyOrientation(value.barHorizontal)
        val height = rowHeight
        menuButton.applyAppearance(value.scalePercent, value.labelWidthDp)
        (menuButton.layoutParams as? LayoutParams)?.let {
            it.width = height
            it.height = height
            menuButton.layoutParams = it
        }
        for ((_, button) in buttons) {
            // One bad button must not stop the rest from being re-sized.
            runCatching { button.applyAppearance(value.scalePercent, value.labelWidthDp) }
                .onFailure { problemSink?.invoke("按钮外观应用失败：${it.javaClass.simpleName}: ${it.message}") }
            (button.layoutParams as? LayoutParams)?.let {
                if (it.height != height) {
                    it.height = height
                    button.layoutParams = it
                }
            }
        }
        applyOrder(value.order)
        // Re-arm both timeouts with the new numbers. setExpanded also re-lays the labels out at the
        // new width, which is what makes an edited label width take effect immediately.
        // ★ 对齐自证由 setExpanded 负责（它一定会在这里跑到）—— 不重复挂，免得同一处报两遍。
        setExpanded(expanded)
    }

    /**
     * 量一下各按钮的实际位置，发现不齐就报一行。
     *
     * ★ 用户报"性能按钮与菜单按钮相对其它按钮上下错位"，而**所有按钮的 `height` 都是 `rowHeight`**
     *   —— 静态读代码看不出任何问题。既然看不出来，就让它自己报数。
     * ★ 只在不一致时上报（走 [problemSink]，不刷屏），而且报的是**具体数值**，
     *   下一次就能直接对着数字修，不用再猜。
     * ★ 轴要跟着朝向选：竖排是右对齐（比 `right`），横排是垂直居中（比中心 y）。
     */
    private fun verifyRowAlignment() {
        post {
            // ★ 菜单按钮**必须一起比**：它挂在 RemoteActionBar 上，其余按钮在 `panel` 里 ——
            //   是两个不同的父容器。而用户看到的那类错位（菜单居中、其余偏下）恰好横跨这个
            //   边界，只遍历 `panel` 的话**天生看不见**（0.7.21 加的这个自证因此一次都没报过）。
            val children = ArrayList<View>(panel.childCount + 1)
            children.add(menuButton)
            for (index in 0 until panel.childCount) children.add(panel.getChildAt(index))
            children.removeAll { it.width <= 0 || it.height <= 0 }
            if (children.size < 2) return@post
            // ★ 用**窗口坐标**比较：两个父容器各自的 top/right 不同，直接比会把这层"容器的位置差"
            //   算成"按钮错位"，或反过来把真错位抵消掉。
            val location = IntArray(2)
            val offsets = children.map { child ->
                child.getLocationInWindow(location)
                if (horizontal) location[1] + child.height / 2 else location[0] + child.width
            }
            val first = offsets.first()
            val deltas = offsets.map { it - first }
            if (deltas.any { it != 0 }) {
                problemSink?.invoke(
                    "按钮未对齐：offsets=$deltas rowHeight=$rowHeight horizontal=$horizontal " +
                        "count=${children.size}",
                )
            }
        }
    }

    /**
     * Switches between the vertical strip and the horizontal bar.
     *
     * ★ Moves [panel] between the two scroll hosts instead of rebuilding the buttons: a view has one
     *   parent, and `removeView`/`addView` preserves every button's identity — including the `active`
     *   highlight that carries each mode button's state, which a rebuild would silently drop.
     *
     * ★ The gap direction is part of the layout, not a detail: a `topMargin` on a horizontal row does
     *   nothing, so a bar that kept setting one would come out with its buttons touching.
     */
    private fun applyOrientation(value: Boolean) {
        if (horizontal == value) return
        horizontal = value
        val from = if (value) verticalScroll else horizontalScroll
        val to = if (value) horizontalScroll else verticalScroll
        from.removeView(panel)
        to.addView(
            panel,
            FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT),
        )
        to.setOnScrollChangeListener { _, _, _, _, _ -> noteInteraction() }
        setHitTestRoot(to)
        scroll = to
        panel.orientation = if (value) HORIZONTAL else VERTICAL

        // Rebuild just the two children, in the order and with the gap the orientation asks for.
        removeAllViews()
        orientation = if (value) HORIZONTAL else VERTICAL
        gravity = if (value) Gravity.CENTER_VERTICAL else Gravity.END
        addView(
            menuButton,
            LayoutParams(rowHeight, rowHeight).apply {
                if (value) {
                    marginEnd = dp(6f)
                } else {
                    gravity = Gravity.END
                    bottomMargin = dp(6f)
                }
            },
        )
        addView(scroll, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT))
        normalizeGaps()
        // ★ 换方向是最容易出现错位的一刻（旧轴的 margin 刚被清掉），在这里量一次才有数字。
        verifyRowAlignment()
    }

    /** The scrollable area, so the caller can cap its size per orientation. */
    val list: View get() = scroll

    /**
     * The handle the caller uses to drag the whole column around.
     *
     * ★ Deliberately the menu button, not the column itself: a long press **on a button** is already
     * "reorder me" (via the drag-and-drop framework), and the gaps between buttons are a few dp —
     * far too small to hold. The menu button is the column's head, so holding it to move the column
     * is the one gesture that is both unambiguous and always reachable.
     */
    val dragHandle: View get() = menuButton

    /**
     * Height of everything above the list: the menu button plus the gap under it.
     *
     * Exposed so the caller subtracts the real value instead of a hardcoded 48dp — the row height is
     * the user's now, and a stale constant would clip a scaled-up column.
     */
    /**
     * The menu button plus the gap under/after it — i.e. everything the list does **not** get.
     *
     * ★ "extent" rather than "height": it is the height in a vertical column and the **width** in a
     *   horizontal one. The caller subtracts it from the matching screen dimension, which is what
     *   keeps the cap correct in both orientations.
     */
    val headerExtent: Int get() = rowHeight + dp(6f)

    /**
     * Adds one action. [key] is its stable identity — it is what the stored order records and what a
     * drag carries, so it must not change when the label does.
     */
    fun add(
        key: String,
        icon: RemoteActionIcon,
        label: String,
        onClick: () -> Unit,
    ): RemoteActionButton {
        val button = RemoteActionButton(context, icon, label)
            .apply { applyAppearance(settings.scalePercent, settings.labelWidthDp) }
        button.setOnClickListener {
            noteInteraction()
            onClick()
        }
        button.setOnLongClickListener {
            startReorder(key, button)
            true
        }
        buttons[key] = button
        panel.addView(button, rowParams(panel.childCount > 0))
        // Same reason as in applyOrder: `rowParams` does not carry the label width.
        button.refreshWidth()
        // A stored order may already exist (this runs before the caller's own applySettings in some
        // paths), so re-apply it as buttons arrive rather than assuming the built-in order is right.
        applyOrder(settings.order)
        return button
    }

    // ── Order ────────────────────────────────────────────────────────────────────────────────

    /**
     * Rearranges the column to match [order].
     *
     * Unknown keys are dropped and buttons the list does not mention keep their relative order at the
     * end, so an order stored by a different build can never make a button vanish.
     */
    private fun applyOrder(order: List<String>) {
        if (order.isEmpty() || buttons.isEmpty()) return
        val ordered = LinkedHashSet<RemoteActionButton>()
        for (key in order) buttons[key]?.let { ordered += it }
        for ((_, button) in buttons) ordered += button
        if (ordered.size != panel.childCount) return
        val current = (0 until panel.childCount).map { panel.getChildAt(it) }
        if (current == ordered.toList()) return
        panel.removeAllViews()
        ordered.forEachIndexed { index, button ->
            panel.addView(button, rowParams(index > 0))
            // ★ `rowParams` is (WRAP_CONTENT, rowHeight) and deliberately knows nothing about
            //   labels. Re-apply the width the button already worked out, or every button becomes
            //   content-sized: "隐藏性能" ends up wider than "性能", and with the column right-aligned
            //   the odd one out shows up as a button that is out of line.
            button.refreshWidth()
        }
        // ★ 重排是错位的第二个高发点（`addView` 会把 `refreshWidth()` 算好的宽度丢掉 ——
        //   0.7.20 修的就是这个）。重排完立刻量一次，有偏差就能落进日志。
        verifyRowAlignment()
    }

    /**
     * Drop position as a child index, from a coordinate in `panel` space.
     *
     * ★ Which axis is read follows the orientation — the panel grows along it, so that is the axis a
     *   drop can be "before" or "after" something on.
     */
    private fun indexForDrop(coordinate: Float): Int {
        for (index in 0 until panel.childCount) {
            val child = panel.getChildAt(index)
            val edge = if (horizontal) child.right.toFloat() else child.bottom.toFloat()
            if (coordinate < edge) return index
        }
        return (panel.childCount - 1).coerceAtLeast(0)
    }

    /** Keeps exactly the rows after the first carrying a gap, in the current direction. */
    private fun normalizeGaps() {
        val gap = dp(ROW_GAP_DP)
        for (index in 0 until panel.childCount) {
            val child = panel.getChildAt(index)
            val params = child.layoutParams as? LayoutParams ?: continue
            val (lead, cross) = rowGapMargins(index > 0, horizontal, gap)
            // ★ 两个轴都要写：换方向时**旧轴那个 margin 必须被清掉**。只改新轴的话，竖排留下的
            //   `topMargin` 在横排里依然生效 —— 那正是用户报的"按钮上下错位"。
            if (params.marginStart != lead || params.topMargin != cross) {
                params.marginStart = lead
                params.topMargin = cross
                child.layoutParams = params
            }
        }
    }

    /**
     * Picks a button up for reordering.
     *
     * ★ Uses the platform drag-and-drop framework rather than tracking `ACTION_MOVE`, because after a
     * long press the button **no longer receives motion events at all** — the long press consumed the
     * gesture. `startDragAndDrop` is what turns subsequent movement into [DragEvent]s delivered to a
     * container that registered [View.OnDragListener]; hand-rolling this would mean intercepting the
     * event loop, which is exactly what the class-level comment warns about.
     */
    private fun startReorder(key: String, button: RemoteActionButton) {
        draggedKey = key
        button.alpha = 0.45f
        val clip = ClipData.newPlainText(DRAG_LABEL_KEY, key)
        button.startDragAndDrop(clip, View.DragShadowBuilder(button), key, 0)
    }

    private fun handleDrag(event: DragEvent): Boolean {
        when (event.action) {
            DragEvent.ACTION_DRAG_STARTED -> return draggedKey != null
            DragEvent.ACTION_DRAG_LOCATION,
            DragEvent.ACTION_DRAG_ENTERED,
            -> {
                // The panel grows along one axis; that is the axis a drop position is measured on.
                val coordinate = if (horizontal) event.x else event.y
                moveDraggedTo(coordinate)
                autoScrollForDrag(coordinate)
                return true
            }
            DragEvent.ACTION_DROP, DragEvent.ACTION_DRAG_ENDED -> {
                finishReorder()
                return true
            }
        }
        return false
    }

    /** Moves the dragged button to the slot the finger is over. */
    private fun moveDraggedTo(coordinate: Float) {
        val dragged = draggedKey?.let { buttons[it] } ?: return
        val current = (0 until panel.childCount).indexOfFirst { panel.getChildAt(it) === dragged }
        if (current < 0) return
        val target = indexForDrop(coordinate).coerceIn(0, panel.childCount - 1)
        if (current == target) return
        panel.removeViewAt(current)
        panel.addView(dragged, target, rowParams(false))
        normalizeGaps()
        if (!expanded) setExpanded(true)
    }

    /**
     * Scrolls the list when the finger drags near an edge.
     *
     * Without this the rows outside the visible area are simply unreachable — the drag framework does
     * not scroll for you, and the column is taller than a phone's right edge once the buttons are
     * scaled up.
     */
    private fun autoScrollForDrag(panelCoordinate: Float) {
        val margin = dp(DRAG_EDGE_DP)
        val step = dp(DRAG_SCROLL_STEP_DP)
        if (horizontal) {
            val viewportX = panelCoordinate - scroll.scrollX
            when {
                viewportX < margin -> scroll.scrollBy(-step, 0)
                viewportX > scroll.width - margin -> scroll.scrollBy(step, 0)
            }
        } else {
            val viewportY = panelCoordinate - scroll.scrollY
            when {
                viewportY < margin -> scroll.scrollBy(0, -step)
                viewportY > scroll.height - margin -> scroll.scrollBy(0, step)
            }
        }
    }

    /** Ends a drag: restore the button, tidy the gaps, and publish the new order. */
    private fun finishReorder() {
        val key = draggedKey ?: return
        draggedKey = null
        buttons[key]?.alpha = 1f
        normalizeGaps()
        val order = (0 until panel.childCount).mapNotNull { index ->
            val child = panel.getChildAt(index) as? RemoteActionButton
            buttons.entries.firstOrNull { it.value === child }?.key
        }
        if (order.size == buttons.size) onOrderChanged?.invoke(order)
    }

    // ── Expansion and labels ─────────────────────────────────────────────────────────────────

    fun setExpanded(value: Boolean) {
        expanded = value
        scroll.visibility = if (value) VISIBLE else GONE
        menuButton.setIcon(if (value) RemoteActionIcon.CLOSE else RemoteActionIcon.MORE)
        menuButton.contentDescription = if (value) "收起远程操作" else "展开远程操作"
        handler.removeCallbacks(hideLabelsTask)
        handler.removeCallbacks(collapseTask)
        // Labels always come back with the menu: the reason they are hidden is idle time, and
        // opening the menu is the opposite of being idle. Unless the user turned labels off, in
        // which case the column is icons only and opening it must not resurrect them.
        setLabelsVisible(!settings.labelsNeverShown)
        if (value) armIdleTasks()
        // ★ 展开/收起正是用户怀疑"位置算错"的那一刻（标签显示/隐藏会改宽度、进而改重排结果），
        //   必须在这里量一次 —— 只在 [applySettings] 里量的话，开机那一刻是对的，之后就再没人看。
        verifyRowAlignment()
    }

    /**
     * Restarts both idle timers.
     *
     * Called on open, on scroll and on every action, so "idle" means what the user would call idle:
     * nothing has happened for a while.
     */
    fun noteInteraction() {
        if (!expanded) return
        setLabelsVisible(!settings.labelsNeverShown)
        handler.removeCallbacks(hideLabelsTask)
        handler.removeCallbacks(collapseTask)
        armIdleTasks()
    }

    /**
     * Hides the labels **now**, keeping the column open — called when the user starts operating the
     * remote screen, so the text stops covering the picture.
     *
     * ★ **Does nothing when the user set the label timeout to "always".** "Always" has to mean
     * always: a setting the app overrides whenever it feels like it is indistinguishable from a
     * setting that does not work. A user who wants the text to get out of the way still can — by
     * picking a finite timeout, which is the control that exists for it.
     *
     * Deliberately not [noteInteraction] either: that would *restart* the label timer, i.e. keep the
     * text up for another full interval, the exact opposite of what is wanted here.
     *
     * The column's own timeout is untouched: this only retracts the text.
     */
    fun collapseLabelsNow() {
        if (!expanded || settings.labelsNeverHide) return
        handler.removeCallbacks(hideLabelsTask)
        setLabelsVisible(false)
    }

    /**
     * Arms the two idle timers, honouring both "always" sentinels.
     *
     * The label timer is skipped when the user asked for labels to stay forever, and the collapse
     * timer when they asked for the column to stay open. Either sentinel means "do not schedule
     * that one", which is why they are checked here rather than at the call sites.
     */
    private fun armIdleTasks() {
        if (!settings.labelsNeverHide && !settings.labelsNeverShown) {
            handler.postDelayed(hideLabelsTask, settings.labelVisibleMillis)
        }
        if (!settings.barNeverCollapses) {
            handler.postDelayed(collapseTask, settings.collapseMillis)
        }
    }

    private fun setLabelsVisible(visible: Boolean) {
        for (index in 0 until panel.childCount) {
            (panel.getChildAt(index) as? RemoteActionButton)?.setLabelsVisible(visible)
        }
    }

    override fun onDetachedFromWindow() {
        handler.removeCallbacks(hideLabelsTask)
        handler.removeCallbacks(collapseTask)
        super.onDetachedFromWindow()
    }

    /**
     * One row's params, with the gap in the direction the column actually grows.
     *
     * ★ The direction has to follow the orientation: a `topMargin` on a horizontal row does nothing,
     *   so a bar that kept setting one would come out with its buttons touching.
     * ★★ **And the *other* axis has to be actively cleared.** Writing only "the gap the current
     *   orientation wants" leaves whatever the previous orientation wrote in place — a `topMargin`
     *   left over from the vertical strip keeps pushing buttons down in the horizontal bar, which is
     *   exactly the "buttons are misaligned up/down" the user reported. See [rowGapMargins].
     */
    private fun rowParams(withLeadGap: Boolean): LayoutParams =
        LayoutParams(LayoutParams.WRAP_CONTENT, rowHeight).apply {
            val (lead, cross) = rowGapMargins(withLeadGap, horizontal, dp(ROW_GAP_DP))
            marginStart = lead
            topMargin = cross
        }

    /**
     * Hands the "which children count as buttons" root to the current scroll host.
     *
     * ★ Dispatched by type because the two hosts each carry their own `hitTestRoot`: they share no
     *   usable superclass to declare it on, and inventing one for a single property would cost more
     *   than this `when` — while typing `scroll` as that interface instead would lose `ViewGroup`,
     *   which `addView` and the scroll maths both need.
     */
    private fun setHitTestRoot(host: ViewGroup) {
        when (host) {
            is PassThroughScrollView -> host.hitTestRoot = panel
            is PassThroughHorizontalScrollView -> host.hitTestRoot = panel
        }
    }

    private fun dp(value: Float): Int = (value * resources.displayMetrics.density).toInt()

    private companion object {
        /** Gap between rows. */
        const val ROW_GAP_DP = 5f

        /** How close to an edge a dragged row has to be before the list starts scrolling. */
        const val DRAG_EDGE_DP = 56f

        /** How far one auto-scroll step moves. */
        const val DRAG_SCROLL_STEP_DP = 12f

        /** Label for the drag payload; the actual key travels as the local state. */
        const val DRAG_LABEL_KEY = "remoe.action.key"
    }
}

/**
 * One action: a glyph on a uniform rounded-square outline, with an optional label.
 *
 * [active] is not decoration — three of these buttons switch a mode (性能 overlay, 触屏 input, 旋转
 * viewing) and the label used to spell the state out ("隐藏性能" / "横屏观看"). Once labels hide
 * themselves that text is gone, so the state has to be visible some other way or the user loses the
 * only feedback they had.
 */
class RemoteActionButton(
    context: Context,
    icon: RemoteActionIcon,
    private val labelText: String,
) : LinearLayout(context) {

    private val iconView = GlyphView(context, icon)
    private val label = TextView(context).apply {
        text = labelText
        isAllCaps = false
        maxLines = 1
        gravity = Gravity.CENTER_VERTICAL
        setTextColor(LABEL_COLOR)
        setPadding(dp(2f), 0, dp(6f), 0)
    }

    /** Whether the label is currently shown — kept so [applyAppearance] can re-measure correctly. */
    private var labelsVisible = false

    /** Current appearance, replaced by [applyAppearance]. Defaults match the historical sizes. */
    private var scale = 1f
    private var labelWidthDp = ActionBarSettings.DEFAULT_LABEL_WIDTH_DP

    var active = false
        set(value) {
            if (field == value) return
            field = value
            applyBackground()
        }

    init {
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        isClickable = true
        isFocusable = true
        contentDescription = labelText
        addView(iconView, LayoutParams(iconSize(), iconSize()))
        addView(label, LayoutParams(labelWidth(), LayoutParams.MATCH_PARENT))
        applyBackground()
        setLabelsVisible(false)
    }

    /**
     * Applies the user's overall scale and label width.
     *
     * The label is given a **fixed** width and the text auto-shrinks inside it (API 26
     * `setAutoSizeTextTypeUniformWithConfiguration`). That is the combination the user asked for:
     * every button stays the same width — the uniform outline the bar is supposed to have — and a
     * slot the user narrowed on purpose still shows the whole label instead of clipping it.
     *
     * A fixed width also matters because auto-sizing needs a bound to shrink against; a
     * `WRAP_CONTENT` label has none and would simply grow.
     *
     * ★ **The shrink range must be a real range.** Passing min == max makes auto-sizing a no-op with
     * a single preset: the text never shrinks (so a narrow slot clips it) *and* the boundary maths is
     * where Android's own validation lives. Both of the user's reports ("67 以下闪退" and "拖到很小
     * 文字被截断") came from that state. See [shrinkRange].
     */
    fun applyAppearance(scalePercent: Int, labelWidthDp: Int) {
        scale = scalePercent / 100f
        this.labelWidthDp = labelWidthDp

        (iconView.layoutParams as? LayoutParams)?.let {
            it.width = iconSize()
            it.height = iconSize()
            iconView.layoutParams = it
        }

        val maxSp = ActionBarSettings.BASE_LABEL_SP * scale
        // ★ The range comes from a pure function so it can be unit-tested across every supported
        //   scale — a degenerate range here is what produced both "flash crash below 67" and "text
        //   clipped at the smallest size". See [ActionBarSettings.labelShrinkRange].
        val range = ActionBarSettings.labelShrinkRange(maxSp)
        label.setTextSize(TypedValue.COMPLEX_UNIT_SP, maxSp)
        if (range.first < range.last) {
            label.setAutoSizeTextTypeUniformWithConfiguration(
                range.first,
                range.last,
                1,
                TypedValue.COMPLEX_UNIT_SP,
            )
        } else {
            // No usable range at all: auto-sizing would be meaningless, so leave it off rather than
            // hand Android a degenerate configuration.
            label.setAutoSizeTextTypeWithDefaults(TextView.AUTO_SIZE_TEXT_TYPE_NONE)
        }

        (label.layoutParams as? LayoutParams)?.let {
            it.width = labelWidth()
            label.layoutParams = it
        }
        refreshWidth()
    }

    /** Icon slot size at the current scale. */
    private fun iconSize(): Int = dp(ActionBarSettings.BASE_ICON_DP * scale)

    /** Label slot width at the current scale. */
    private fun labelWidth(): Int = dp(labelWidthDp * scale)

    /**
     * Re-applies the row width for the current label visibility and appearance.
     *
     * ★ Not private: the bar re-adds buttons when reordering, and `addView` with fresh
     *   `LayoutParams(WRAP_CONTENT, …)` throws this width away — leaving it to the content, which
     *   makes "隐藏性能" wider than "性能" and the column ragged. The bar calls this right after.
     */
    internal fun refreshWidth() {
        val params = layoutParams as? LayoutParams ?: return
        val wanted = if (labelsVisible) iconSize() + labelWidth() else iconSize()
        if (params.width != wanted) {
            params.width = wanted
            layoutParams = params
        }
    }

    fun setIcon(icon: RemoteActionIcon) {
        iconView.setIcon(icon)
    }

    fun setLabel(text: String) {
        if (label.text.toString() == text) return
        label.text = text
        contentDescription = text
    }

    /**
     * Shows or hides the text, shrinking the button to the icon alone.
     *
     * Width is rewritten rather than left to `WRAP_CONTENT` so that all buttons are the same width in
     * each state — the "uniform outline" the bar is supposed to have.
     */
    fun setLabelsVisible(visible: Boolean) {
        labelsVisible = visible
        label.visibility = if (visible) VISIBLE else GONE
        refreshWidth()
    }

    private fun applyBackground() {
        background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = dp(11f).toFloat()
            setColor(if (active) ACTIVE_FILL else IDLE_FILL)
            setStroke(dp(1f), if (active) ACTIVE_STROKE else IDLE_STROKE)
        }
        iconView.setColors(
            if (active) ACTIVE_STROKE else Color.WHITE,
            if (active) ACTIVE_FILL else IDLE_FILL,
        )
        label.setTextColor(if (active) ACTIVE_STROKE else LABEL_COLOR)
    }

    private fun dp(value: Float): Int = (value * resources.displayMetrics.density).toInt()

    private companion object {
        const val IDLE_FILL = 0xE01A212A.toInt()
        const val IDLE_STROKE = 0xFF4E5968.toInt()
        const val ACTIVE_FILL = 0xEB20405C.toInt()
        const val ACTIVE_STROKE = 0xFF78BEFF.toInt()
        const val LABEL_COLOR = 0xFFE1E9F0.toInt()
    }
}

/** Draws one [RemoteActionIcon], centred and smaller than its bounds. */
private class GlyphView(context: Context, icon: RemoteActionIcon) : View(context) {

    private var icon = icon
    private var glyphColor = Color.WHITE
    private var occluderColor = Color.TRANSPARENT

    /** The glyph is deliberately smaller than the touch target: 22dp of drawing in a 38dp slot. */
    private val glyphSize = 22f * resources.displayMetrics.density

    fun setIcon(value: RemoteActionIcon) {
        icon = value
        invalidate()
    }

    fun setColors(color: Int, occluder: Int) {
        glyphColor = color
        occluderColor = occluder
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val size = min(glyphSize, min(width.toFloat(), height.toFloat()))
        if (size <= 0f) return
        canvas.save()
        canvas.translate((width - size) / 2f, (height - size) / 2f)
        icon.draw(canvas, size, glyphColor, occluderColor)
        canvas.restore()
    }
}

/**
 * A [ScrollView] that only takes touches aimed at its buttons.
 *
 * `ScrollView` returns true from `onTouchEvent` as soon as it has **any** child, so a tall, mostly
 * empty action column silently ate every touch on that side of the screen. Here the down event is
 * hit-tested against the buttons first; when it misses, this view reports `false` all the way up,
 * and `ViewGroup` then offers the event to the **next sibling** — the remote touch surface that sits
 * below the toolbar. That is what makes the gaps between buttons, and everything under them, operate
 * the remote desktop again.
 *
 * Only the down event is hit-tested: once a gesture starts on a button, the whole gesture belongs to
 * this view, otherwise a scroll would be aborted halfway as the finger left the button's bounds.
 */
class PassThroughScrollView(context: Context) : ScrollView(context) {
    /** Whose children define the "really a button" area. Defaults to the direct content child. */
    var hitTestRoot: ViewGroup? = null

    override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN && !hitsContent(ev.x, ev.y)) return false
        return super.onInterceptTouchEvent(ev)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN && !hitsContent(ev.x, ev.y)) return false
        return super.onTouchEvent(ev)
    }

    private fun hitsContent(x: Float, y: Float): Boolean {
        if (getChildCount() == 0) return false
        val content = getChildAt(0)
        if (content.visibility != VISIBLE) return false
        // Screen coordinates -> coordinates inside the scrolled content.
        val localX = x + scrollX - content.left
        val localY = y + scrollY - content.top
        if (localX < 0f || localY < 0f ||
            localX >= content.width.toFloat() || localY >= content.height.toFloat()
        ) {
            return false
        }
        val root = hitTestRoot ?: return true
        for (index in 0 until root.childCount) {
            val child = root.getChildAt(index)
            if (child.visibility != VISIBLE) continue
            if (localX >= child.left && localX < child.right &&
                localY >= child.top && localY < child.bottom
            ) {
                return true
            }
        }
        return false
    }
}

/**
 * 根容器：让「**长按才认领**」的面板拖动成为可能。
 *
 * ## 为什么这件事必须由父容器做
 *
 * 性能面板浮在画面上。如果**它自己**在 `ACTION_DOWN` 就消费触摸（想拿 `MOVE` 只有这一条路），
 * 那么它覆盖到的一切都按不到了 —— 按钮栏、远程桌面全失效（用户报的正是这个：
 * "性能面板覆盖按钮栏时，按不到按钮栏"）。
 *
 * 而"按住面板拖动"又不允许完全不收事件。**唯一能同时满足两者的机制是
 * [ViewGroup.onInterceptTouchEvent]**：它可以把手势先**放行**给子 view，等"长按成立"之后再
 * **中途接管**。子 view 自己做不到 —— 一旦它不认领 `DOWN`，后续 `MOVE` 再也不会送到它那里。
 *
 * ## 行为
 *
 * * `DOWN` 落在 [dragTarget] 上 ⇒ 只是**记下来**，返回 `false`（继续透传给下面的按钮/桌面）；
 * * 手势中途若"按住够久**且**移动超过 slop" ⇒ 返回 `true`，**从这里开始接管**，之后就是拖动；
 * * 若用户只是轻点或直接滑动 ⇒ 全程不接管，手势完整地归下面的 view。
 *
 * ★ 判定同样用**时钟懒判定**（在 `MOVE` 里看已经过去多久），不设定时器 —— 与手势引擎和
 *   [RemoteActionBar] 的拖动是同一套路。
 */
class LongPressDragRoot(context: Context) : FrameLayout(context) {

    /** 长按后要拖动的那个 view；null = 这个根不做任何拦截。 */
    var dragTarget: View? = null

    /** 拖动结束（松手）时回调，用来吸附并记住位置。 */
    var onDragFinished: (() -> Unit)? = null

    /**
     * 拖动**开始**时回调。
     *
     * ★ 存在的理由：外层要在拖动期间暂停"归位"逻辑（`restoreXxxPosition()` 每帧会把浮层
     *   拉回上次保存的位置，拖动就会被按回去 —— 用户报的"第一次跟手、之后都跳"正是它）。
     *   没有这个回调，外层只能等到松手才知道"刚才在拖"。
     */
    var onDragStarted: (() -> Unit)? = null

    private val slop = ViewConfiguration.get(context).scaledTouchSlop.toFloat()

    /**
     * 长按成立：接管手势 + 震动。
     *
     * ★ 这里**必须用定时器**，不能像别处那样"在 `MOVE` 里懒判定" —— 用户按住不动时**根本不会
     *   有 `MOVE` 进来**，懒判定永远不会触发。用户报的"可拖动状态比较难触发"正是这个：
     *   以前要求"按住够久**并且**移动超过 slop"，而按住不动的用户永远等不到那一步。
     * ★ 震动是这个容器唯一能给用户的反馈 —— 它盖在面板上，自己没有任何视觉变化。
     */
    private val longPress = Runnable {
        if (!watching || dragStarted) return@Runnable
        dragStarted = true
        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
        // ★ 通知外层"现在开始拖了" —— 它要借此暂停每帧的"归位"（见 [onDragStarted]）。
        onDragStarted?.invoke()
    }

    private var downRawX = 0f
    private var downRawY = 0f
    private var startX = 0f
    private var startY = 0f
    private var pressedAt = 0L
    private var dragStarted = false
    private var watching = false

    override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
        val target = dragTarget ?: return super.onInterceptTouchEvent(ev)
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                watching = isInside(target, ev.rawX, ev.rawY)
                dragStarted = false
                downRawX = ev.rawX
                downRawY = ev.rawY
                startX = target.x
                startY = target.y
                pressedAt = SystemClock.uptimeMillis()
                // ★ 起一个定时器来判定长按 —— 理由见 [longPress]。
                postDelayed(longPress, HOLD_MILLIS)
                // ★ 先放行。认领 DOWN 就等于把面板盖住的一切都锁死了。
                return false
            }
            MotionEvent.ACTION_MOVE -> {
                if (!watching) return false
                // 长按成立过 ⇒ 从这里开始接管，接下来的移动就是拖动。
                if (dragStarted) return true
                // 还没到长按就明显滑走了 ⇒ 那是用户在滑屏幕，取消等待、彻底不接管。
                val moved = hypot(ev.rawX - downRawX, ev.rawY - downRawY)
                if (moved > slop * 3) {
                    removeCallbacks(longPress)
                    watching = false
                }
                return false
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                removeCallbacks(longPress)
                watching = false
                return false
            }
        }
        return false
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        val target = dragTarget ?: return super.onTouchEvent(ev)
        if (!dragStarted) return super.onTouchEvent(ev)
        when (ev.actionMasked) {
            MotionEvent.ACTION_MOVE -> {
                val maxX = (width - target.width).coerceAtLeast(0).toFloat()
                val maxY = (height - target.height).coerceAtLeast(0).toFloat()
                target.x = (startX + ev.rawX - downRawX).coerceIn(0f, maxX)
                target.y = (startY + ev.rawY - downRawY).coerceIn(0f, maxY)
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                dragStarted = false
                watching = false
                onDragFinished?.invoke()
                return true
            }
        }
        return true
    }

    /** 命中测试：这个屏幕坐标落在 [target] 当前占据的矩形里吗。 */
    private fun isInside(target: View, rawX: Float, rawY: Float): Boolean {
        if (target.visibility != VISIBLE || target.width <= 0 || target.height <= 0) return false
        val location = IntArray(2)
        target.getLocationOnScreen(location)
        return rawX >= location[0] && rawX < location[0] + target.width &&
            rawY >= location[1] && rawY < location[1] + target.height
    }

    private companion object {
        /** 长按多久才接管。与 `RemoteActionBar` 的拖动阈值一致，手感才统一。 */
        const val HOLD_MILLIS = 350L
    }
}

/**
 * The horizontal twin of [PassThroughScrollView], for the horizontal bar layout.
 *
 * Exactly the same rule and the same reason: `HorizontalScrollView` also returns `true` from
 * `onTouchEvent` as soon as it has any child, so a mostly empty bar would eat every touch along that
 * edge. Only a `DOWN` that lands on a button is claimed; anything else is reported `false` all the
 * way up, so the touch reaches the remote desktop underneath.
 *
 * ★ Note the hit test uses `scrollX` here too — [PassThroughScrollView] already did, because the
 *   content is offset along the scroll axis whichever axis that is.
 */
class PassThroughHorizontalScrollView(context: Context) : HorizontalScrollView(context) {

    /** Whose children define the "really a button" area. Defaults to the direct content child. */
    var hitTestRoot: ViewGroup? = null

    override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN && !hitsContent(ev.x, ev.y)) return false
        return super.onInterceptTouchEvent(ev)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN && !hitsContent(ev.x, ev.y)) return false
        return super.onTouchEvent(ev)
    }

    private fun hitsContent(x: Float, y: Float): Boolean {
        if (getChildCount() == 0) return false
        val content = getChildAt(0)
        if (content.visibility != VISIBLE) return false
        // Screen coordinates -> coordinates inside the scrolled content.
        val localX = x + scrollX - content.left
        val localY = y + scrollY - content.top
        if (localX < 0f || localY < 0f ||
            localX >= content.width.toFloat() || localY >= content.height.toFloat()
        ) {
            return false
        }
        val root = hitTestRoot ?: return true
        for (index in 0 until root.childCount) {
            val child = root.getChildAt(index)
            if (child.visibility != VISIBLE) continue
            if (localX >= child.left && localX < child.right &&
                localY >= child.top && localY < child.bottom
            ) {
                return true
            }
        }
        return false
    }
}
