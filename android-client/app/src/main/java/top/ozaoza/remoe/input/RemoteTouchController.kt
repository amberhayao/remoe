package top.ozaoza.remoe.input

import android.os.Handler
import android.os.Looper
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import top.ozaoza.remoe.protocol.RemoteInputEvent

class RemoteTouchController(
    private val view: View,
    private val contentView: View,
    send: (RemoteInputEvent) -> Boolean,
    private val onPointerMoved: (Float, Float) -> Unit = { _, _ -> },
    /**
     * Reports every remote pointer position the trackpad resolves, as a normalised (0..65535) pair,
     * so the caller can re-send it after a relayout and keep the overlay cursor in step with the
     * cursor on the PC.
     */
    private val onRemotePointer: (Int, Int) -> Unit = { _, _ -> },
    private val rootSizeProvider: () -> Pair<Int, Int>? = { null },
    /** Wheel step multiplier; the caller re-applies it whenever the user changes the setting. */
    private val initialScrollScale: Float = 3f,
    /** Gesture trace sink, for diagnosing wheel-trigger problems on a real device. */
    private val trace: (String) -> Unit = {},
    /**
     * Called on every ACTION_DOWN that reaches the touch surface.
     *
     * The action column uses this to retract its labels the moment a finger lands on the desktop:
     * the user asked for the text to get out of the way as soon as they start operating the screen,
     * and this is the one place that reliably sees "the user is now using the picture". It fires
     * before the letterbox check on purpose — a touch the viewport rejects is still the user
     * reaching for the screen.
     */
    private val onTouchDown: () -> Unit = {},
    private val onDirectViewportChanged: () -> Unit = {},
) : View.OnTouchListener {
    // Exposed so the direct-touch mode can share the same viewport transform when the user
    // switches input modes mid-session.
    val viewport = RemoteViewportController(view, contentView)

    /**
     * Drives the engine's long-press feedback.
     *
     * The engine decides the gesture from its clock, so this timer only decides *when the phone
     * buzzes*; losing it would delay the feedback, never the right click itself.
     */
    private val handler = Handler(Looper.getMainLooper())

    private val engine = TouchGestureEngine(
        touchSlopPx = ViewConfiguration.get(view.context).scaledTouchSlop.toFloat(),
        emit = send,
        relativeCoordinates = viewport::moveRemotePointer,
        onPointerMoved = ::positionPointer,
        panViewport = ::panViewport,
        zoomViewport = ::zoomViewport,
        initialScrollScale = initialScrollScale,
        tapDistancePx = 18f * view.resources.displayMetrics.density,
        doubleTapDistancePx = 28f * view.resources.displayMetrics.density,
        onLongPress = { view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS) },
        trace = trace,
        scheduleLongPress = { runnable, delayMs ->
            handler.postDelayed(runnable, delayMs)
        },
        cancelLongPress = { runnable -> handler.removeCallbacks(runnable) },
    )
    private var gestureAccepted = false

    /**
     * The direct-touch controller currently borrowing the touch surface, if any.
     *
     * The two controllers cannot coexist on one view — [View.setOnTouchListener] keeps a single
     * listener, so whoever installs last wins. That made direct-touch flaky: any code path that
     * re-initialised the trackpad silently took the surface back, which the user saw as "the virtual
     * mouse kept stealing control". Holding the override here means the trackpad re-installs
     * **itself** only while it is genuinely the active controller.
     */
    private var overrideListener: View.OnTouchListener? = null

    private val layoutChangeListener = View.OnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
        // A layout change (rotation toggle, keyboard overlay, window resize) moves the picture, so
        // the transform has to be re-applied before the cursor is repositioned.
        //
        // The screen box comes from the provider, not from `view`: when rotated the view is
        // deliberately laid out at the transposed size, so its own bounds no longer describe the
        // screen the picture has to fill.
        rootSizeProvider()?.let { (width, height) -> viewport.setRootSize(width, height) }
        viewport.refresh()
        refreshPointerPosition()
    }

    init {
        view.isClickable = true
        installSelf()
        view.addOnLayoutChangeListener(layoutChangeListener)
        contentView.addOnLayoutChangeListener(layoutChangeListener)
    }

    /**
     * Points the touch surface at the trackpad again.
     *
     * A no-op while a direct-touch controller holds the surface, so the layout listener and the
     * post-orientation refresh can call this freely without stealing input back mid-gesture.
     */
    private fun installSelf() {
        if (overrideListener == null) view.setOnTouchListener(this)
    }

    /**
     * Hands the touch surface to [listener], or takes it back when [listener] is null.
     *
     * This is the only supported way to switch input modes: it keeps the override in one place so
     * the trackpad cannot reclaim the surface behind the caller's back.
     */
    fun setOverrideListener(listener: View.OnTouchListener?) {
        overrideListener = listener
        if (listener != null) {
            cancel()
            view.setOnTouchListener(listener)
        } else {
            installSelf()
        }
    }

    /** True while a direct-touch controller is borrowing the surface. */
    val hasOverride: Boolean get() = overrideListener != null

    override fun onTouch(touchedView: View, event: MotionEvent): Boolean {
        // ★ 分发层日志：这是引擎看不到的一层。真机上「双指长按难触发」很可能就出在这里
        //   （例如 ACTION_DOWN 被黑边拒掉、POINTER_DOWN 到达时机、或事件序列本身就不完整）。
        //   只记与多指有关的关键节点，不记每帧 MOVE。
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN,
            MotionEvent.ACTION_POINTER_DOWN,
            MotionEvent.ACTION_POINTER_UP,
            MotionEvent.ACTION_UP,
            MotionEvent.ACTION_CANCEL,
            -> trace(
                "touch ${actionName(event.actionMasked)} ptrs=${event.pointerCount} " +
                    "idx=${event.actionIndex} accepted=$gestureAccepted",
            )
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                onTouchDown()
                val index = event.actionIndex
                val pointerId = event.getPointerId(index)
                val point = viewport.toTransformFrame(event.point(index))
                // A gesture starting on the letterbox must still count: two-finger pinch/pan are the
                // only way to move the picture, and dropping the DOWN would drop the whole gesture.
                // The pointer is resolved point-by-point through the strict mapping, so nothing
                // outside the desktop can be clicked by accident.
                if (!viewport.acceptsRemoteCoordinates(point)) {
                    gestureAccepted = false
                    return false
                }
                gestureAccepted = true
                engine.down(pointerId, point)
            }
            else -> if (!gestureAccepted) return false
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_POINTER_DOWN -> {
                pointerDown(event)
            }
            MotionEvent.ACTION_MOVE -> move(event)
            MotionEvent.ACTION_POINTER_UP -> {
                pointerUp(event)
            }
            MotionEvent.ACTION_UP -> {
                val index = event.actionIndex
                engine.up(
                    event.getPointerId(index),
                    viewport.toTransformFrame(event.point(index)),
                )
                touchedView.performClick()
                gestureAccepted = false
            }
            MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_OUTSIDE -> cancel()
            else -> Unit
        }
        return true
    }

    fun cancel() {
        engine.cancel()
        gestureAccepted = false
    }

    /** Switches only the trackpad profile; direct touch keeps its own listener and gesture state. */
    fun setClassicTrackpad(enabled: Boolean) {
        if (engine.setClassicTrackpad(enabled)) gestureAccepted = false
    }

    /** Applies a new wheel step; takes effect on the very next scroll. */
    fun setScrollScale(scale: Float) {
        engine.scrollScale = scale
    }

    fun resetViewport() {
        viewport.reset()
        engine.resetPointer()
    }

    fun refreshPointerPosition() {
        // A pinch also resizes the video View. Never let a passive trackpad replace
        // the direct-touch anchor with its last relative pointer (initially the centre).
        if (hasOverride) onDirectViewportChanged() else engine.refreshPointer()
    }

    fun syncPointerPosition() = engine.syncPointer()

    fun dispose() {
        cancel()
        handler.removeCallbacksAndMessages(null)
        overrideListener = null
        view.setOnTouchListener(null)
        view.removeOnLayoutChangeListener(layoutChangeListener)
        contentView.removeOnLayoutChangeListener(layoutChangeListener)
    }

    private fun positionPointer(remoteX: Int, remoteY: Int) {
        onRemotePointer(remoteX, remoteY)
        viewport.viewCoordinates(remoteX, remoteY) { x, y ->
            onPointerMoved(x, y)
        }
    }

    private fun panViewport(deltaX: Float, deltaY: Float): Boolean =
        viewport.panBy(deltaX, deltaY).also { consumed ->
            if (consumed) engine.refreshPointer()
        }

    private fun zoomViewport(
        scale: Float,
        focusX: Float,
        focusY: Float,
        deltaX: Float,
        deltaY: Float,
    ) {
        viewport.zoomBy(scale, focusX, focusY, deltaX, deltaY)
        engine.refreshPointer()
    }

    private fun MotionEvent.point(index: Int) = TouchGestureEngine.Point(getX(index), getY(index))

    private fun actionName(action: Int): String = when (action) {
        MotionEvent.ACTION_DOWN -> "DOWN"
        MotionEvent.ACTION_POINTER_DOWN -> "PTR_DOWN"
        MotionEvent.ACTION_POINTER_UP -> "PTR_UP"
        MotionEvent.ACTION_UP -> "UP"
        MotionEvent.ACTION_CANCEL -> "CANCEL"
        MotionEvent.ACTION_MOVE -> "MOVE"
        else -> "?$action"
    }

    private fun pointerDown(event: MotionEvent) {
        val secondIndex = if (event.pointerCount > 1) 1 else -1
        val first = viewport.toTransformFrame(event.point(0))
        val second = if (secondIndex >= 0) viewport.toTransformFrame(event.point(secondIndex)) else null
        engine.pointerDown(
            event.getPointerId(0),
            first.x,
            first.y,
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            second?.x ?: 0f,
            second?.y ?: 0f,
            event.pointerCount,
        )
    }

    private fun move(event: MotionEvent) {
        val secondIndex = if (event.pointerCount > 1) 1 else -1
        val first = viewport.toTransformFrame(event.point(0))
        val second = if (secondIndex >= 0) viewport.toTransformFrame(event.point(secondIndex)) else null
        engine.move(
            event.getPointerId(0),
            first.x,
            first.y,
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            second?.x ?: 0f,
            second?.y ?: 0f,
            event.pointerCount,
        )
    }

    private fun pointerUp(event: MotionEvent) {
        val removedIndex = event.actionIndex
        var firstIndex = -1
        var secondIndex = -1
        for (index in 0 until event.pointerCount) {
            if (index == removedIndex) continue
            if (firstIndex < 0) {
                firstIndex = index
            } else if (secondIndex < 0) {
                secondIndex = index
                break
            }
        }
        val remainingCount = event.pointerCount - 1
        val first = if (firstIndex >= 0) viewport.toTransformFrame(event.point(firstIndex)) else null
        val second = if (secondIndex >= 0) viewport.toTransformFrame(event.point(secondIndex)) else null
        engine.pointerUp(
            event.getPointerId(removedIndex),
            if (firstIndex >= 0) event.getPointerId(firstIndex) else -1,
            first?.x ?: 0f,
            first?.y ?: 0f,
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            second?.x ?: 0f,
            second?.y ?: 0f,
            remainingCount,
        )
    }
}
