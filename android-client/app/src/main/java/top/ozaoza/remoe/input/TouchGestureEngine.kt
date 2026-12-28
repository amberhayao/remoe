package top.ozaoza.remoe.input

import kotlin.math.abs
import kotlin.math.hypot
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

/** Trackpad by default; direct touch reuses the same remote pointer and button state. */
class TouchGestureEngine(
    private val touchSlopPx: Float,
    private val emit: (RemoteInputEvent) -> Boolean,
    private val relativeCoordinates: (
        deltaX: Float,
        deltaY: Float,
        currentX: Int,
        currentY: Int,
        result: IntArray,
    ) -> Boolean,
    private val onPointerMoved: (x: Int, y: Int) -> Unit = { _, _ -> },
    private val panViewport: (deltaX: Float, deltaY: Float) -> Boolean = { _, _ -> false },
    private val zoomViewport: (
        scaleFactor: Float,
        focusX: Float,
        focusY: Float,
        deltaX: Float,
        deltaY: Float,
    ) -> Unit = { _, _, _, _, _ -> },
    scrollScale: Float = 3f,
    private val tapDistancePx: Float = 18f,
    private val doubleTapDistancePx: Float = 28f,
    private val clockMs: () -> Long = { System.nanoTime() / 1_000_000L },
    private val absoluteCoordinates: (Point) -> Pair<Int, Int>? = { null },
    private val onDirectTap: () -> Unit = {},
    private val onHoldOrScroll: () -> Unit = {},
) {
    data class Point(val x: Float, val y: Float)

    private data class Tap(val timeMs: Long, val point: Point)
    private data class PointerValues(
        val firstId: Int,
        val firstX: Float,
        val firstY: Float,
        val secondId: Int,
        val secondX: Float,
        val secondY: Float,
    )
    private enum class Mode { IDLE, SINGLE, HOLD, DRAG, PAN, MULTI }
    private enum class MultiMode { PAN, PINCH, SCROLL }

    private var pointerCount = 0
    private var firstPointerId = -1
    private var firstPointerX = 0f
    private var firstPointerY = 0f
    private var secondPointerId = -1
    private var secondPointerX = 0f
    private var secondPointerY = 0f
    private var directInput = false
    val inDirectMode get() = directInput
    private var classicTrackpad = true
    val usesCustomTrackpad get() = !directInput && !classicTrackpad
    private var wheelScale = scrollScale
    private var pinchCandidateAt: Long? = null
    private var mode = Mode.IDLE
    private var primaryPointerId = -1
    private var startedAtMs = 0L
    private var start = Point(0f, 0f)
    private var holdAnchor = start
    private var gestureDistance = 0f
    private var maximumPointers = 0
    private var lastTap: Tap? = null
    private var pressedButton: InputType? = null
    private var multiMode: MultiMode? = null
    private var multiStartedAtMs = 0L
    private var trackpadWheelSent = false
    private var multiStartCenterX = 0f
    private var multiStartCenterY = 0f
    private var lastCenterX = 0f
    private var lastCenterY = 0f
    private var startSpread = 0f
    private var lastSpread = 0f
    private var verticalWheelRemainder = 0f
    private var horizontalWheelRemainder = 0f
    private var mouseX = 32_768
    private var mouseY = 32_768
    private val coordinateResult = IntArray(2)

    init {
        require(touchSlopPx >= 0f)
        require(scrollScale > 0f)
        require(tapDistancePx > 0f)
        require(doubleTapDistancePx > 0f)
    }

    /** Returns whether the gesture profile changed and the active touch must be discarded. */
    internal fun configureGestures(scrollStep: Int, classicTrackpad: Boolean): Boolean {
        wheelScale = scrollStep.coerceIn(1, 12).toFloat()
        if (this.classicTrackpad == classicTrackpad) return false
        this.classicTrackpad = classicTrackpad
        if (directInput) return false
        cancel()
        return true
    }

    fun setDirectInput(enabled: Boolean) {
        if (directInput == enabled) return
        cancel()
        directInput = enabled
    }

    fun down(pointerId: Int, point: Point) {
        resetGesture()
        if (!releaseButton()) return
        setPointers(pointerId, point.x, point.y)
        primaryPointerId = pointerId
        startedAtMs = clockMs()
        start = point
        maximumPointers = 1
        val previousTap = lastTap
        if (!directInput && classicTrackpad && previousTap != null &&
            startedAtMs - previousTap.timeMs in 0 until DOUBLE_TAP_TIMEOUT_MS &&
            distance(previousTap.point, point) < doubleTapDistancePx
        ) {
            if (!press(InputType.MOUSE_LEFT)) return cancel()
            mode = Mode.DRAG
            lastTap = null
        } else {
            mode = Mode.SINGLE
        }
    }

    fun pointerDown(activePointers: Map<Int, Point>) {
        val values = firstTwo(activePointers)
        pointerDown(
            values.firstId,
            values.firstX,
            values.firstY,
            values.secondId,
            values.secondX,
            values.secondY,
            activePointers.size,
        )
    }

    fun pointerDown(
        firstId: Int,
        firstX: Float,
        firstY: Float,
        secondId: Int,
        secondX: Float,
        secondY: Float,
        activeCount: Int,
    ) {
        setPointers(firstId, firstX, firstY, secondId, secondX, secondY, activeCount)
        if (pointerCount < 2) return
        if (mode == Mode.IDLE || (directInput && pointerCount > 2)) {
            cancel()
            return
        }
        if (!releaseButton()) return cancel()
        lastTap = null
        mode = Mode.MULTI
        maximumPointers = maxOf(maximumPointers, activeCount)
        multiMode = null
        multiStartedAtMs = clockMs()
        trackpadWheelSent = false
        pinchCandidateAt = null
        multiStartCenterX = centerX()
        multiStartCenterY = centerY()
        lastCenterX = multiStartCenterX
        lastCenterY = multiStartCenterY
        startSpread = spread()
        lastSpread = startSpread
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
    }

    fun move(activePointers: Map<Int, Point>) {
        val values = firstTwo(activePointers)
        move(
            values.firstId,
            values.firstX,
            values.firstY,
            values.secondId,
            values.secondX,
            values.secondY,
            activePointers.size,
        )
    }

    fun move(
        firstId: Int,
        firstX: Float,
        firstY: Float,
        secondId: Int = -1,
        secondX: Float = 0f,
        secondY: Float = 0f,
        activeCount: Int = 1,
    ) {
        if (mode == Mode.IDLE) return
        val previousFirstId = firstPointerId
        val previousFirstX = firstPointerX
        val previousFirstY = firstPointerY
        val previousSecondId = secondPointerId
        val previousSecondX = secondPointerX
        val previousSecondY = secondPointerY
        val distanceBeforeMove = gestureDistance
        gestureDistance += movementDistance(
            firstId, firstX, firstY,
            previousFirstId, previousFirstX, previousFirstY,
            previousSecondId, previousSecondX, previousSecondY,
        )
        if (activeCount > 1) {
            gestureDistance += movementDistance(
                secondId, secondX, secondY,
                previousFirstId, previousFirstX, previousFirstY,
                previousSecondId, previousSecondX, previousSecondY,
            )
        }
        setPointers(firstId, firstX, firstY, secondId, secondX, secondY, activeCount)

        if (mode == Mode.MULTI) {
            if (pointerCount < 2) return
            val centerX = centerX()
            val centerY = centerY()
            val spread = spread()
            if (directInput) return moveDirectPair(centerX, centerY, spread)
            var deltaX = centerX - lastCenterX
            var deltaY = centerY - lastCenterY
            var scaleFactor = if (lastSpread > 0f) spread / lastSpread else 1f
            if (multiMode == null && restingTrackpadPair(clockMs())) multiMode = MultiMode.SCROLL
            // A clear pinch may still start after resting; once scrolling sends a tick,
            // incidental spread changes cannot turn that scroll into a zoom.
            if (multiMode == MultiMode.SCROLL && !trackpadWheelSent &&
                abs(spread - lastSpread) > touchSlopPx && hypot(deltaX, deltaY) < touchSlopPx
            ) {
                multiMode = MultiMode.PINCH
            }
            if (multiMode == null) {
                val panDistance = hypot(centerX - multiStartCenterX, centerY - multiStartCenterY)
                val pinchDistance = abs(spread - startSpread)
                if (maxOf(panDistance, pinchDistance) >= touchSlopPx) {
                    multiMode = if (pinchDistance > panDistance) MultiMode.PINCH else MultiMode.PAN
                    deltaX = centerX - multiStartCenterX
                    deltaY = centerY - multiStartCenterY
                    scaleFactor = if (startSpread > 0f) spread / startSpread else 1f
                }
            }
            when (multiMode) {
                MultiMode.PINCH -> zoomViewport(scaleFactor, centerX, centerY, deltaX, deltaY)
                MultiMode.PAN -> if (!panViewport(deltaX, deltaY)) scroll(deltaX, deltaY)
                MultiMode.SCROLL -> scroll(deltaX, deltaY)
                null -> Unit
            }
            lastCenterX = centerX
            lastCenterY = centerY
            lastSpread = spread
            return
        }

        val currentX: Float
        val currentY: Float
        when (primaryPointerId) {
            firstPointerId -> {
                currentX = firstPointerX
                currentY = firstPointerY
            }
            secondPointerId -> {
                currentX = secondPointerX
                currentY = secondPointerY
            }
            else -> return
        }
        val previousX: Float
        val previousY: Float
        when (primaryPointerId) {
            previousFirstId -> {
                previousX = previousFirstX
                previousY = previousFirstY
            }
            previousSecondId -> {
                previousX = previousSecondX
                previousY = previousSecondY
            }
            else -> {
                previousX = currentX
                previousY = currentY
            }
        }
        if (directInput) {
            moveDirect(Point(currentX, currentY), Point(previousX, previousY))
        } else {
            if (mode == Mode.SINGLE && usesCustomTrackpad &&
                clockMs() - startedAtMs >= LONG_PRESS_MS && distanceBeforeMove <= touchSlopPx
            ) {
                holdAnchor = Point(previousX, previousY)
                mode = Mode.HOLD
                onHoldOrScroll()
            }
            if (mode == Mode.HOLD) {
                val dx = currentX - holdAnchor.x
                val dy = currentY - holdAnchor.y
                if (hypot(dx, dy) <= touchSlopPx) return
                if (!press(InputType.MOUSE_LEFT)) return cancel()
                mode = Mode.DRAG
                moveRelative(dx, dy)
                return
            }
            moveRelative(currentX - previousX, currentY - previousY)
        }
    }

    fun pointerUp(pointerId: Int, remainingPointers: Map<Int, Point>) {
        val values = firstTwo(remainingPointers)
        pointerUp(
            pointerId,
            values.firstId,
            values.firstX,
            values.firstY,
            values.secondId,
            values.secondX,
            values.secondY,
            remainingPointers.size,
        )
    }

    fun pointerUp(
        pointerId: Int,
        firstId: Int,
        firstX: Float,
        firstY: Float,
        secondId: Int = -1,
        secondX: Float = 0f,
        secondY: Float = 0f,
        activeCount: Int = 1,
    ) {
        if (mode == Mode.MULTI && multiMode == null && restingTrackpadPair(clockMs())) {
            // A stationary held pair is not a two-finger tap, even if it never moved.
            multiMode = MultiMode.SCROLL
        }
        setPointers(firstId, firstX, firstY, secondId, secondX, secondY, activeCount)
        if (mode == Mode.MULTI && pointerCount > 0) {
            lastCenterX = if (pointerCount > 1) centerX() else firstPointerX
            lastCenterY = if (pointerCount > 1) centerY() else firstPointerY
        }
    }

    fun up(pointerId: Int, point: Point) {
        if (pointerId != primaryPointerId && mode != Mode.MULTI) return
        val now = clockMs()
        val isTap = now - startedAtMs in 0 until TAP_TIMEOUT_MS &&
            gestureDistance < tapDistancePx
        when (mode) {
            Mode.SINGLE -> if (directInput) {
                finishDirectTap(point, now)
            } else if (!classicTrackpad && now - startedAtMs >= LONG_PRESS_MS) {
                if (gestureDistance <= touchSlopPx && distance(start, point) <= touchSlopPx &&
                    click(InputType.MOUSE_RIGHT)
                ) onHoldOrScroll()
                lastTap = null
            } else if (isTap && (classicTrackpad || distance(start, point) < tapDistancePx)) {
                click(InputType.MOUSE_LEFT)
                lastTap = if (classicTrackpad) Tap(now, start) else null
            } else {
                lastTap = null
            }
            Mode.HOLD -> {
                if (distance(holdAnchor, point) <= touchSlopPx) click(InputType.MOUSE_RIGHT)
                lastTap = null
            }
            Mode.DRAG -> {
                if (directInput && (point.x != firstPointerX || point.y != firstPointerY)) moveTo(point)
                if (usesCustomTrackpad) moveRelative(point.x - firstPointerX, point.y - firstPointerY)
                releaseButton()
                lastTap = null
            }
            Mode.MULTI -> {
                if (!directInput && isTap && maximumPointers == 2 && multiMode == null &&
                    !restingTrackpadPair(now)
                ) {
                    click(InputType.MOUSE_RIGHT)
                }
                lastTap = null
            }
            Mode.IDLE, Mode.PAN -> Unit
        }
        resetGesture()
    }

    private fun restingTrackpadPair(now: Long): Boolean =
        usesCustomTrackpad && pointerCount == 2 && maximumPointers == 2 &&
            now - multiStartedAtMs >= WHEEL_HOLD_MS

    private fun moveDirectPair(x: Float, y: Float, spread: Float) {
        val dx = x - lastCenterX
        val dy = y - lastCenterY
        val previousSpread = lastSpread
        lastCenterX = x
        lastCenterY = y
        lastSpread = spread

        val deciding = multiMode == null
        if (deciding) {
            val travel = hypot(x - multiStartCenterX, y - multiStartCenterY)
            val change = abs(spread - startSpread)
            if (maxOf(travel, change) < touchSlopPx) return
            // Staggered finger movement can briefly make a scroll look like a pinch.
            val candidate = pinchCandidateAt
            if (candidate == null && change > travel && change <= 2f * travel) {
                pinchCandidateAt = clockMs()
                return
            }
            if (candidate != null && maxOf(change, travel) <= 2f * minOf(change, travel) &&
                clockMs() - candidate < PINCH_PROBE_MS
            ) return
            if (change <= travel) {
                multiMode = MultiMode.PAN
                onHoldOrScroll()
                return // Start accumulating wheel deltas here, not at finger landing.
            }
            multiMode = MultiMode.PINCH
        }
        if (multiMode == MultiMode.PINCH) {
            val base = if (deciding) startSpread else previousSpread
            if (base > 0f) zoomViewport(spread / base, multiStartCenterX, multiStartCenterY, 0f, 0f)
        } else if (moveTo(Point(x, y))) {
            scroll(dx, dy)
        }
    }

    private fun scroll(dx: Float, dy: Float) {
        horizontalWheelRemainder = sendWheel(
            InputType.MOUSE_HORIZONTAL_WHEEL, horizontalWheelRemainder + dx * wheelScale,
        )
        verticalWheelRemainder = sendWheel(
            InputType.MOUSE_WHEEL, verticalWheelRemainder + dy * wheelScale,
        )
    }

    private fun moveDirect(point: Point, previous: Point) {
        if (mode == Mode.SINGLE) {
            if (distance(start, point) <= touchSlopPx) return
            lastTap = null
            if (clockMs() - startedAtMs < LONG_PRESS_MS) {
                // A normal swipe only moves the picture, even when it is already at an edge.
                mode = Mode.PAN
                panViewport(point.x - start.x, point.y - start.y)
                return
            }
            // Start dragging the item under the initial press, not the one under the moved finger.
            if (!moveTo(start)) return cancel()
            if (!press(InputType.MOUSE_LEFT)) return cancel()
            mode = Mode.DRAG
            onHoldOrScroll()
        }
        if (mode == Mode.DRAG) moveTo(point)
        if (mode == Mode.PAN) panViewport(point.x - previous.x, point.y - previous.y)
    }

    private fun finishDirectTap(point: Point, now: Long) {
        val previous = lastTap
        lastTap = null
        if (distance(start, point) > touchSlopPx) return
        val held = now - startedAtMs >= LONG_PRESS_MS
        // Reuse the first tap location so finger jitter does not turn a double-click into two singles.
        val repeat = previous?.takeIf {
            !held && now - it.timeMs in 0 until DOUBLE_TAP_TIMEOUT_MS &&
                distance(it.point, start) <= touchSlopPx
        }
        if (!moveTo(repeat?.point ?: start)) return
        if (click(if (held) InputType.MOUSE_RIGHT else InputType.MOUSE_LEFT)) {
            if (held) onHoldOrScroll() else onDirectTap()
        }
        if (!held && repeat == null) lastTap = Tap(now, start)
    }

    private fun moveTo(point: Point): Boolean {
        val (x, y) = absoluteCoordinates(point) ?: return false
        if (!emit(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x, value2 = y))) return false
        mouseX = x
        mouseY = y
        onPointerMoved(x, y)
        return true
    }

    fun cancel() {
        releaseButton()
        lastTap = null
        resetGesture()
    }

    fun resetPointer() {
        mouseX = 32_768
        mouseY = 32_768
        onPointerMoved(mouseX, mouseY)
    }

    internal fun pointerPosition() = mouseX to mouseY

    internal fun movePointerLocally(x: Int, y: Int) {
        mouseX = x
        mouseY = y
        refreshPointer()
    }

    fun refreshPointer() = onPointerMoved(mouseX, mouseY)

    fun syncPointer() {
        emit(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = mouseX, value2 = mouseY))
        onPointerMoved(mouseX, mouseY)
    }

    private fun press(type: InputType): Boolean {
        if (pressedButton != null || !emit(RemoteInputEvent(type))) return false
        pressedButton = type
        return true
    }

    private fun releaseButton(): Boolean {
        val type = pressedButton ?: return true
        val release = RemoteInputEvent(type, flags = Protocol.INPUT_FLAG_RELEASE)
        // A failed flush of the final pointer move can reject the release itself. Retry once,
        // then keep it pending for cancellation or the next gesture in this session.
        if (!emit(release) && !emit(release)) return false
        pressedButton = null
        return true
    }

    private fun click(type: InputType): Boolean = press(type) && releaseButton()

    private fun moveRelative(deltaX: Float, deltaY: Float) {
        if (deltaX == 0f && deltaY == 0f) return
        if (!relativeCoordinates(deltaX, deltaY, mouseX, mouseY, coordinateResult)) return
        val x = coordinateResult[0]
        val y = coordinateResult[1]
        if (x == mouseX && y == mouseY) return
        mouseX = x
        mouseY = y
        emit(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x, value2 = y))
        onPointerMoved(x, y)
    }

    private fun sendWheel(type: InputType, accumulated: Float): Float {
        // Direct touch sends whole Windows wheel detents, retaining sub-detent motion.
        val step = if (directInput) WHEEL_DELTA else 1
        val amount = accumulated.toInt().coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt()) / step * step
        if (amount == 0) return accumulated
        if (emit(RemoteInputEvent(type, value1 = amount)) && multiMode == MultiMode.SCROLL && !trackpadWheelSent) {
            trackpadWheelSent = true
            onHoldOrScroll()
        }
        return accumulated - amount
    }

    private fun resetGesture() {
        setPointers(-1, 0f, 0f, activeCount = 0)
        mode = Mode.IDLE
        primaryPointerId = -1
        startedAtMs = 0L
        gestureDistance = 0f
        maximumPointers = 0
        multiMode = null
        multiStartedAtMs = 0L
        trackpadWheelSent = false
        pinchCandidateAt = null
        multiStartCenterX = 0f
        multiStartCenterY = 0f
        lastCenterX = 0f
        lastCenterY = 0f
        startSpread = 0f
        lastSpread = 0f
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
    }

    private fun distance(left: Point, right: Point): Float = hypot(right.x - left.x, right.y - left.y)

    private fun setPointers(
        firstId: Int,
        firstX: Float,
        firstY: Float,
        secondId: Int = -1,
        secondX: Float = 0f,
        secondY: Float = 0f,
        activeCount: Int = 1,
    ) {
        pointerCount = activeCount
        firstPointerId = firstId
        firstPointerX = firstX
        firstPointerY = firstY
        secondPointerId = if (activeCount > 1) secondId else -1
        secondPointerX = if (activeCount > 1) secondX else 0f
        secondPointerY = if (activeCount > 1) secondY else 0f
    }

    private fun firstTwo(pointers: Map<Int, Point>): PointerValues {
        var firstId = -1
        var firstX = 0f
        var firstY = 0f
        var secondId = -1
        var secondX = 0f
        var secondY = 0f
        for ((id, point) in pointers) {
            if (firstId < 0) {
                firstId = id
                firstX = point.x
                firstY = point.y
            } else if (secondId < 0) {
                secondId = id
                secondX = point.x
                secondY = point.y
                break
            }
        }
        return PointerValues(firstId, firstX, firstY, secondId, secondX, secondY)
    }

    private fun movementDistance(
        id: Int,
        x: Float,
        y: Float,
        previousFirstId: Int,
        previousFirstX: Float,
        previousFirstY: Float,
        previousSecondId: Int,
        previousSecondX: Float,
        previousSecondY: Float,
    ): Float = when (id) {
        previousFirstId -> hypot(x - previousFirstX, y - previousFirstY)
        previousSecondId -> hypot(x - previousSecondX, y - previousSecondY)
        else -> 0f
    }

    private fun centerX(): Float = (firstPointerX + secondPointerX) / 2f

    private fun centerY(): Float = (firstPointerY + secondPointerY) / 2f

    private fun spread(): Float = if (pointerCount < 2) 0f else
        hypot(secondPointerX - firstPointerX, secondPointerY - firstPointerY)

    private companion object {
        const val LONG_PRESS_MS = 480L
        const val WHEEL_HOLD_MS = 300L
        const val PINCH_PROBE_MS = 50L
        const val WHEEL_DELTA = 120
        const val TAP_TIMEOUT_MS = 500L
        const val DOUBLE_TAP_TIMEOUT_MS = 350L
    }
}
