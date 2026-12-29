package top.ozaoza.remoe.input

import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import androidx.core.view.OneShotPreDrawListener
import top.ozaoza.remoe.protocol.RemoteInputEvent
import kotlin.math.roundToInt

class RemoteTouchController(
    private val view: View,
    private val contentView: View,
    send: (RemoteInputEvent) -> Boolean,
    onPointerMoved: (Float, Float) -> Unit = { _, _ -> },
) : View.OnTouchListener {
    internal var onTouchDown: () -> Unit = {}
    internal var onGestureStart: () -> Pair<Int, Int>? = { null }
    internal var onGestureEnd: () -> Unit = {}
    internal var onRemotePointerMoved: ((Int, Int) -> Unit)? = null

    private val viewport = RemoteViewportController(view, contentView)
    private val engine = TouchGestureEngine(
        touchSlopPx = ViewConfiguration.get(view.context).scaledTouchSlop.toFloat(),
        emit = send,
        relativeCoordinates = viewport::moveRemotePointer,
        absoluteCoordinates = viewport::remoteCoordinates,
        onPointerMoved = { x, y ->
            // A host-aware overlay needs the original position so it can reproject on viewport changes.
            onRemotePointerMoved?.invoke(x, y) ?: viewport.viewCoordinates(x, y, onPointerMoved)
        },
        panViewport = ::panViewport,
        zoomViewport = ::zoomViewport,
        tapDistancePx = 18f * view.resources.displayMetrics.density,
        doubleTapDistancePx = 28f * view.resources.displayMetrics.density,
        onDirectTap = { view.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY) },
        onHoldOrScroll = { view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS) },
    ).apply { configureGestures(scrollStep = 3, classicTrackpad = false) }
    private var gestureAccepted = false
    private var panBeforeTouch: ViewportTransform.Point? = null
    private var pendingLayout: OneShotPreDrawListener? = null
    private var pendingViewport: ViewportTransform.Snapshot? = null
    private val layoutChangeListener = View.OnLayoutChangeListener { _, l, t, r, b, oldL, oldT, oldR, oldB ->
        if (engine.inDirectMode && (l != oldL || t != oldT || r != oldR || b != oldB)) {
            // Do not turn a press from the previous geometry into a click on a different target.
            cancel()
        }
        // The other layer may still have its previous size in this callback.
        scheduleLayoutRefresh()
    }

    private fun scheduleLayoutRefresh() {
        pendingLayout?.removeListener()
        pendingLayout = OneShotPreDrawListener.add(view) {
            pendingLayout = null
            viewport.onLayoutChanged()
            if (viewport.hasLayout()) {
                pendingViewport?.let(viewport::restore)
                pendingViewport = null
            }
            engine.refreshPointer()
        }
    }

    init {
        view.isClickable = true
        view.setOnTouchListener(this)
        view.addOnLayoutChangeListener(layoutChangeListener)
        contentView.addOnLayoutChangeListener(layoutChangeListener)
    }

    override fun onTouch(touchedView: View, event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val index = event.actionIndex
                val pointerId = event.getPointerId(index)
                val point = event.point(index)
                // A relative trackpad can pinch or scroll from the letterbox; direct touch cannot
                // target pixels outside the desktop.
                val acceptsDown = if (engine.usesCustomTrackpad) viewport.hasLayout()
                    else viewport.remoteCoordinates(point) != null
                if (!acceptsDown) {
                    finishGesture()
                    return false
                }
                gestureAccepted = true
                onTouchDown()
                onGestureStart()?.let { (x, y) ->
                    if (!engine.inDirectMode) engine.movePointerLocally(x, y)
                }
                panBeforeTouch = if (engine.inDirectMode) viewport.panOffset() else null
                engine.down(pointerId, point)
            }
            else -> if (!gestureAccepted) return false
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_POINTER_DOWN -> {
                // The first finger can briefly pan before a second one joins a pinch.
                panBeforeTouch?.let { if (viewport.restorePan(it)) engine.refreshPointer() }
                panBeforeTouch = null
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
                    event.point(index),
                )
                panBeforeTouch = null
                touchedView.performClick()
                finishGesture()
            }
            MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_OUTSIDE -> cancel()
            else -> Unit
        }
        return true
    }

    fun setDirectInput(enabled: Boolean, freePan: Boolean = false) {
        val modeChanged = engine.inDirectMode != enabled
        if (modeChanged) {
            finishGesture()
            panBeforeTouch = null
            engine.setDirectInput(enabled)
        }
        // Keep trackpad pan/scroll routing unchanged, even if direct-touch free pan is saved.
        if (viewport.setFreePan(enabled && freePan)) {
            if (!modeChanged) cancel()
            engine.refreshPointer()
        }
    }

    fun cancel() {
        engine.cancel()
        panBeforeTouch = null
        finishGesture()
    }

    private fun finishGesture() {
        if (!gestureAccepted) return
        gestureAccepted = false
        onGestureEnd()
    }

    fun configureGestures(scrollStep: Int, classicTrackpad: Boolean) {
        if (engine.configureGestures(scrollStep, classicTrackpad)) {
            finishGesture()
            panBeforeTouch = null
        }
    }

    fun resetViewport() {
        pendingViewport = null
        viewport.reset()
        engine.resetPointer()
    }

    /** Fit the desktop without sending a remote move or changing the current pointer. */
    fun fitViewport() {
        pendingViewport = null
        viewport.reset()
        engine.refreshPointer()
    }

    fun refreshPointerPosition() = engine.refreshPointer()

    fun syncPointerPosition() = engine.syncPointer()

    internal fun snapshotViewport() = viewport.snapshot()

    internal data class PointerSnapshot(val x: Int, val y: Int, val windowX: Int, val windowY: Int)

    internal fun snapshotPointer(): PointerSnapshot? {
        val (x, y) = engine.pointerPosition()
        var snapshot: PointerSnapshot? = null
        viewport.viewCoordinates(x, y) { windowX, windowY ->
            snapshot = PointerSnapshot(x, y, windowX.roundToInt(), windowY.roundToInt())
        }
        return snapshot
    }

    internal fun restoreViewportAfterLayout(snapshot: ViewportTransform.Snapshot) {
        pendingViewport = snapshot
        scheduleLayoutRefresh()
    }

    fun dispose() {
        cancel()
        pendingLayout?.removeListener()
        pendingLayout = null
        pendingViewport = null
        view.setOnTouchListener(null)
        view.removeOnLayoutChangeListener(layoutChangeListener)
        contentView.removeOnLayoutChangeListener(layoutChangeListener)
    }

    internal fun projectPointer(x: Int, y: Int, draw: (Float, Float) -> Unit) =
        viewport.viewCoordinates(x, y, draw)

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

    private fun pointerDown(event: MotionEvent) {
        val secondIndex = if (event.pointerCount > 1) 1 else -1
        engine.pointerDown(
            event.getPointerId(0),
            event.getX(0),
            event.getY(0),
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            if (secondIndex >= 0) event.getX(secondIndex) else 0f,
            if (secondIndex >= 0) event.getY(secondIndex) else 0f,
            event.pointerCount,
        )
    }

    private fun move(event: MotionEvent) {
        val secondIndex = if (event.pointerCount > 1) 1 else -1
        engine.move(
            event.getPointerId(0),
            event.getX(0),
            event.getY(0),
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            if (secondIndex >= 0) event.getX(secondIndex) else 0f,
            if (secondIndex >= 0) event.getY(secondIndex) else 0f,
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
        engine.pointerUp(
            event.getPointerId(removedIndex),
            if (firstIndex >= 0) event.getPointerId(firstIndex) else -1,
            if (firstIndex >= 0) event.getX(firstIndex) else 0f,
            if (firstIndex >= 0) event.getY(firstIndex) else 0f,
            if (secondIndex >= 0) event.getPointerId(secondIndex) else -1,
            if (secondIndex >= 0) event.getX(secondIndex) else 0f,
            if (secondIndex >= 0) event.getY(secondIndex) else 0f,
            remainingCount,
        )
    }
}
