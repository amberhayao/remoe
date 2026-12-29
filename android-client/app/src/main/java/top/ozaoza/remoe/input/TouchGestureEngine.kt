package top.ozaoza.remoe.input

import kotlin.math.abs
import kotlin.math.hypot
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

/** Converts Android touch gestures into the Web client's trackpad-style pointer controls. */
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
    initialScrollScale: Float = 3f,
    private val tapDistancePx: Float = 18f,
    private val doubleTapDistancePx: Float = 28f,
    /** Fired the moment a long press is recognised, so the caller can buzz the phone. */
    private val onLongPress: () -> Unit = {},
    /**
     * Structured gesture trace, for diagnosing "the wheel will not trigger" on a real device.
     *
     * Only called at *decision points* (finger down/up, hold promoted/rejected, first wheel tick),
     * never per frame: a per-frame trace would drown the signal and slow the hot path. Wired to
     * `DiagnosticLog` in production and to a collector in tests.
     */
    private val trace: (String) -> Unit = {},
    /**
     * Arms/disarms the long-press timer.
     *
     * Only the *feedback* depends on this: the gesture itself is decided lazily from [clockMs] when
     * the next event arrives, so behaviour is identical with or without a timer (and stays testable
     * on a virtual clock).
     */
    private val scheduleLongPress: (Runnable, Long) -> Unit = { _, _ -> },
    private val cancelLongPress: (Runnable) -> Unit = {},
    private val clockMs: () -> Long = { System.nanoTime() / 1_000_000L },
) {
    data class Point(val x: Float, val y: Float)

    /**
     * Multiplier from finger drag distance (px) to wheel units.
     *
     * A val at construction would be wrong: the user can retune the wheel step while a session is
     * live, and the two-finger hold gesture must pick the new value up immediately. Settable, and
     * guarded, so the engines can never run with a nonsensical step.
     */
    var scrollScale: Float = initialScrollScale
        set(value) {
            require(value > 0f)
            field = value
        }

    private data class Tap(val timeMs: Long, val point: Point)
    private data class PointerValues(
        val firstId: Int,
        val firstX: Float,
        val firstY: Float,
        val secondId: Int,
        val secondX: Float,
        val secondY: Float,
    )
    /**
     * What the single finger currently down is doing.
     *
     *  * [SINGLE] — undecided yet: a tap (left click), a long press, or a pointer move.
     *  * [HOLD]   — the long press already fired (and buzzed): the pointer moves, and a release right
     *    clicks. Mirrors `RemoteDirectTouchController`'s HOLD phase exactly.
     *  * [LEFT_DRAG] — the left button is held after a long press and movement (custom profile),
     *    or from the second touch of a double tap (classic profile).
     */
    private enum class Mode { IDLE, SINGLE, HOLD, LEFT_DRAG, MULTI }

    /**
     * What a two-finger gesture is doing.
     *
     *  * [SCROLL] — in the custom profile, the fingers rested long enough to buzz, so from now on
     *    their drag turns the wheel. It is decided *before* [PAN]/[PINCH] and takes priority over both.
     *  * [PAN]    — the centre travelled: pan the local picture (or scroll, if the viewport refuses
     *    to pan because nothing overflows).
     *  * [PINCH]  — the spread changed: zoom the local picture.
     */
    private enum class MultiMode { SCROLL, PAN, PINCH }

    private var pointerCount = 0
    private var firstPointerId = -1
    private var firstPointerX = 0f
    private var firstPointerY = 0f
    private var secondPointerId = -1
    private var secondPointerX = 0f
    private var secondPointerY = 0f
    private var mode = Mode.IDLE
    private var primaryPointerId = -1
    private var startedAtMs = 0L
    private var start = Point(0f, 0f)
    private var gestureDistance = 0f
    private var maximumPointers = 0
    private var classicTrackpad = false
    private var lastTap: Tap? = null
    private var pressedButton: InputType? = null
    private var longPressFired = false

    /** Where the long press landed; the drag only starts once the finger leaves this by the slop. */
    private var holdAnchorX = 0f
    private var holdAnchorY = 0f

    /**
     * Fires [LONG_PRESS_MS] after a finger lands, if it has not moved.
     *
     * Only produces the *buzz* — the state it sets is also reachable lazily (see [move]/[up]), so a
     * missing or late timer can never lose the gesture, only delay its feedback. While two fingers are
     * down it has the same job for the wheel gesture: each of the two fingers gets its own runnable so
     * that a hold recognised by *either* one buzzes exactly once.
     */
    private val longPressRunnable = Runnable {
        if (!classicTrackpad && mode == Mode.SINGLE && gestureDistance < touchSlopPx) {
            longPressFired = true
            mode = Mode.HOLD
            holdAnchorX = firstPointerX
            holdAnchorY = firstPointerY
            onLongPress()
        }
    }

    /**
     * The two-finger equivalent of [longPressRunnable]: buzz when the fingers have rested long enough
     * without travelling, which promotes the gesture to [MultiMode.SCROLL].
     *
     * As with the single-finger hold, this only supplies the *feedback*; [promoteMultiHold] is the
     * authoritative, clock-driven decision so the gesture works with or without a timer.
     */
    private var multiHoldRunnable: Runnable? = null

    private var multiMode: MultiMode? = null
    private var multiStartCenterX = 0f
    private var multiStartCenterY = 0f
    private var lastCenterX = 0f
    private var lastCenterY = 0f
    private var startSpread = 0f
    private var lastSpread = 0f

    /**
     * How far the two-finger *centre* has drifted since the fingers landed.
     *
     * ★★ This is the "are the fingers resting?" measure, and it must be the **centre**, not the sum
     * of the two fingers' own travel. Measured on a real hand: holding two fingers still for the
     * 480 ms threshold accumulates **90-100 px** of individual finger travel (each finger wobbles on
     * its own) while the *centre* moves only **2-4 px**. So a threshold on the accumulated travel
     * can never be satisfied by a human hand — which is exactly why the wheel "never triggered",
     * and why the gesture kept resolving into a pan or a pinch instead.
     *
     * The centre is the right measure because it is what distinguishes the two gestures:
     *  * scrolling  — both fingers travel the *same way*, so the centre moves a lot;
     *  * holding    — the fingers wobble in place, so the centre barely moves.
     *
     * Frozen once the hold fires (by then the pair really is travelling — that is the scroll).
     */
    private var centreDrift = 0f

    /**
     * When the two fingers landed, and how far the wheel's own drag has travelled.
     *
     * [scrollDistance] answers "has the wheel's drag actually started?" and is counted only from the
     * moment the hold fired — a separate question from [centreDrift], which only ever asks whether
     * the pair was resting.
     */
    private var multiStartedAtMs = 0L
    private var scrollDistance = 0f
    private var multiLongPressFired = false

    /**
     * Set when a long press that had already fired turns out to be a pinch after all.
     *
     * Without it the promotion would simply repeat on the next frame — the clock is still past the
     * threshold and [centreDrift] never grows while the gesture is promoted — so the engine would
     * loop "promote -> demote" forever and the gesture would neither zoom nor scroll. That was the
     * real cause of "two-finger pinch no longer zooms": the picture froze instead of scaling.
     */
    private var multiScrollRejected = false

    /**
     * Set once the wheel gesture actually produced a wheel event.
     *
     * The move that crosses the slop is swallowed so scrolling starts cleanly from that point instead
     * of jumping by the slop distance — the same treatment the old double-tap scroll had.
     */
    private var multiScrollEmitted = false

    private var lastMultiX = 0f
    private var lastMultiY = 0f
    /** One rejection trace per gesture, so a failing hold does not flood the log every frame. */
    private var multiHoldRejectionLogged = false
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

    /** Returns true when the active touch stream was discarded for a different profile. */
    internal fun setClassicTrackpad(enabled: Boolean): Boolean {
        if (classicTrackpad == enabled) return false
        cancel()
        classicTrackpad = enabled
        return true
    }

    fun down(pointerId: Int, point: Point) {
        cancelMultiHold()
        resetGesture()
        val previousTap = lastTap
        lastTap = null
        if (!releaseButton()) return
        setPointers(pointerId, point.x, point.y)
        primaryPointerId = pointerId
        startedAtMs = clockMs()
        start = point
        maximumPointers = 1
        if (classicTrackpad && previousTap != null &&
            startedAtMs - previousTap.timeMs in 0 until DOUBLE_TAP_TIMEOUT_MS &&
            distance(previousTap.point, point) < doubleTapDistancePx
        ) {
            if (!pressButton(InputType.MOUSE_LEFT)) return cancel()
            mode = Mode.LEFT_DRAG
        } else {
            mode = Mode.SINGLE
            if (!classicTrackpad) scheduleLongPress(longPressRunnable, LONG_PRESS_MS)
        }
        trace("down id=$pointerId at=(${point.x.toInt()},${point.y.toInt()}) -> $mode")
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
        if (mode == Mode.IDLE) return
        setPointers(firstId, firstX, firstY, secondId, secondX, secondY, activeCount)
        if (pointerCount < 2) return
        if (!releaseButton()) return discardGesture()
        lastTap = null
        mode = Mode.MULTI
        maximumPointers = maxOf(maximumPointers, activeCount)
        multiMode = null
        multiStartCenterX = centerX()
        multiStartCenterY = centerY()
        lastCenterX = multiStartCenterX
        lastCenterY = multiStartCenterY
        startSpread = spread()
        lastSpread = startSpread
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
        // Arm the wheel gesture: two fingers resting here for WHEEL_HOLD_MS without travelling means
        // "hold to scroll", not "pan" or "pinch". The buzz is the only thing the timer provides — the
        // decision itself is taken from the clock in move()/up(), so losing the timer never loses the
        // gesture, only its feedback.
        multiStartedAtMs = clockMs()
        centreDrift = 0f
        scrollDistance = 0f
        multiLongPressFired = false
        multiScrollRejected = false
        multiScrollEmitted = false
        multiHoldRejectionLogged = false
        // Anchor the incremental distance counter on the real landing centre. Using 0f here would make
        // the first move measure its step from the screen origin instead of from where the fingers
        // actually are — a phantom jump that instantly blows past the slop and kills the hold.
        lastMultiX = multiStartCenterX
        lastMultiY = multiStartCenterY
        if (!classicTrackpad) armMultiHold()
        trace(
            "pointerDown n=$activeCount ids=($firstId,$secondId) " +
                "centre=(${multiStartCenterX.toInt()},${multiStartCenterY.toInt()}) " +
                "spread=${startSpread.toInt()} -> MULTI",
        )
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
            var deltaX = centerX - lastCenterX
            var deltaY = centerY - lastCenterY
            var scaleFactor = if (lastSpread > 0f) spread / lastSpread else 1f
            // ★★ 「手指是不是在休息」的判据 —— 必须用**中心漂移**，不能用两指各自位移的累加。
            //
            //   真机实测（每 16ms 一帧、按住整 480ms）：
            //     · 两指各自位移的累加 —— 93~101px（每根手指都在自己抖）
            //     · 中心的最大漂移     —— 2~4px
            //   于是「累加 < slop(24px)」这条永不可能被真人满足 → 长按永远不成立 → 滚轮推不起来，
            //   手势全被解析成平移/缩放。这就是「双指长按有震动但滚不动」的真因。
            //
            //   用中心才是对的，因为它正是两种手势的分界：
            //     · 滚动 —— 两指**同向**走，中心大幅移动；
            //     · 按住 —— 两指原地抖，中心几乎不动。
            val drift = hypot(centerX - multiStartCenterX, centerY - multiStartCenterY)
            // 本帧的中心步长，供滚轮「够不够格开始滚」使用（相对长按点，不是相对上一帧）。
            val centreStepFromHold = hypot(centerX - lastMultiX, centerY - lastMultiY)
            // ★ 本帧相对「上一帧」的形态变化，用来区分「捏合」与「长按后滚动」。
            //
            //   ⚠️ 这里**必须用逐帧增量**，不能用「相对落下那一刻」的累计量：
            //   真机双指按住不动时，两指间距本来就会自然漂移（手指不平行、轻微滑动），
            //   长按阈值过期时 startSpread 早已和当前间距差出十几像素 —— 用累计量会让**每一次**
            //   长按滚动在第一帧就被误判成捏合、当场撤销（现象：震动了但死活不滚）。
            //
            //   而且捏合必须**同时**满足两条：
            //     ① 本帧的两指间距变化超过 slop（确实在张合）；
            //     ② 中心**几乎没动**（捏合时两指反向走，中心是支点）。
            //   只看 ① 会被"两指平行拖动时的间距抖动"误伤；加 ② 才稳 ——
            //   只要用户在滚动（中心在明显移动），间距怎么抖都不会被误判成捏合。
            val spreadStep = abs(spread - lastSpread)
            val centerStep = hypot(centerX - lastCenterX, centerY - lastCenterY)
            val pinchLike = spreadStep >= touchSlopPx && centerStep < touchSlopPx
            // 仍然保留「相对落点」的口径，供下面的 PAN/PINCH 判定使用 —— 那里判的是
            // 「这对指头是否已经明显变形」，本来就该用全量而非单帧增量。
            val spreadChange = abs(spread - startSpread)
            val driftBeforeThisMove = centreDrift
            lastMultiX = centerX
            lastMultiY = centerY

            // Lazy promotion to the wheel gesture, mirroring the single-finger hold. The decision uses
            // the drift accumulated *before* this move, so a pair that really was resting is promoted
            // even if this very move carries the first big drag — that drag is the scroll itself, not
            // evidence of a pan.
            promoteMultiHold(centerX, centerY, driftBeforeThisMove)
            if (multiLongPressFired) {
                // 长按已成立：这一帧相对长按点的位移就是滚动的第一段，交给 SCROLL 分支决定
                // 「够不够格开始滚」。
                scrollDistance = centreStepFromHold
            }
            if (multiLongPressFired && pinchLike && !multiScrollEmitted) {
                // 这一帧确实是捏合（间距在张合、且中心几乎没动）—— 撤销晋升，交给下面的 PINCH。
                //
                // ★ 但**一旦滚轮已经真的出过事件，就绝不撤销**（`!multiScrollEmitted`）：
                //   真机上两指滚到一半时手型难免变化，间距偶发抽动一下，若此时撤销，用户正在
                //   滚的动作会莫名其妙断掉。滚动开弓没有回头箭，要停只能抬手。
                demoteMultiHold()
            }
            if (multiMode == null && !multiLongPressFired) {
                // Keep the drift counter current only while the gesture is still undecided: once the
                // wheel is running the pair *is* travelling, and counting it would be meaningless.
                centreDrift = drift
                val panDistance = hypot(centerX - multiStartCenterX, centerY - multiStartCenterY)
                val pinchDistance = spreadChange
                if (maxOf(panDistance, pinchDistance) >= touchSlopPx) {
                    multiMode = if (pinchDistance > panDistance) MultiMode.PINCH else MultiMode.PAN
                    trace(
                        "resolved -> $multiMode (pan=${panDistance.toInt()} " +
                            "pinch=${pinchDistance.toInt()} after ${clockMs() - multiStartedAtMs}ms)",
                    )
                    deltaX = centerX - multiStartCenterX
                    deltaY = centerY - multiStartCenterY
                    scaleFactor = if (startSpread > 0f) spread / startSpread else 1f
                    // The pair moved before the hold could settle: it is a pan/pinch, so the wheel is
                    // off the table (and the buzz should not fire for a gesture already resolved).
                    cancelMultiHold()
                }
            }
            when (multiMode) {
                // The wheel gesture: the fingers are held, so their drag scrolls and nothing else.
                // Unlike PAN this never touches the viewport — a held pair has asked for the wheel.
                MultiMode.SCROLL -> {
                    // ★ 这里的两条 return 都必须先推进 lastCenter/lastSpread 再返回。
                    //   否则被跳过的那一帧的位移会在下一帧被**重复计入** —— 滚轮会莫名多跳一格。
                    if (!multiScrollEmitted) {
                        // ★★ 震动即滚（0.6.11）：这里原先还有一道 `scrollDistance <= touchSlopPx`
                        //   门槛，要求长按成立后再累计 24px 的中心位移才发第一格。真机反馈是
                        //   「有震动但比较难触发」：真人按住后只轻推一下就抬手，永远凑不够这 24px，
                        //   于是永远走不到下面那行 trace，滚轮从不出现。
                        //
                        //   长按本身（300ms + 中心漂移 < slop）已经足够说明「这是要滚，不是要拖」，
                        //   起步再加一道位移门槛纯属多余。现在震动那一下就把手势钉成滚轮，第一格
                        //   由紧随其后的真实位移发出。
                        //
                        //   这一帧的位移仍要吞掉（推进 lastCenter/lastSpread 后 return）：它跨越了
                        //   长按阈值，是「确认」而非「滚动意图」，算进去会让滚轮凭空多跳一格。
                        multiScrollEmitted = true
                        trace("scroll started (first tick) after ${scrollDistance.toInt()}px")
                        lastCenterX = centerX
                        lastCenterY = centerY
                        lastSpread = spread
                        return
                    }
                    horizontalWheelRemainder = sendWheel(
                        InputType.MOUSE_HORIZONTAL_WHEEL,
                        horizontalWheelRemainder + deltaX * scrollScale,
                    )
                    verticalWheelRemainder = sendWheel(
                        InputType.MOUSE_WHEEL,
                        verticalWheelRemainder + deltaY * scrollScale,
                    )
                }
                MultiMode.PINCH -> zoomViewport(scaleFactor, centerX, centerY, deltaX, deltaY)
                MultiMode.PAN -> if (!panViewport(deltaX, deltaY)) {
                    horizontalWheelRemainder = sendWheel(
                        InputType.MOUSE_HORIZONTAL_WHEEL,
                        horizontalWheelRemainder + deltaX * scrollScale,
                    )
                    verticalWheelRemainder = sendWheel(
                        InputType.MOUSE_WHEEL,
                        verticalWheelRemainder + deltaY * scrollScale,
                    )
                }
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
        val deltaX = currentX - previousX
        val deltaY = currentY - previousY

        // Lazy long-press promotion. The timer only supplies the buzz, so the state is decided here as
        // well: a finger held long enough without travelling is a hold even if no timer ever fired.
        if (!classicTrackpad && mode == Mode.SINGLE && !longPressFired &&
            clockMs() - startedAtMs >= LONG_PRESS_MS && gestureDistance < touchSlopPx
        ) {
            longPressFired = true
            mode = Mode.HOLD
            holdAnchorX = firstPointerX
            holdAnchorY = firstPointerY
            onLongPress()
        }

        if (mode == Mode.HOLD &&
            hypot(currentX - holdAnchorX, currentY - holdAnchorY) > touchSlopPx
        ) {
            // Past the slop from the anchor: this is the touch mode's "long press then drag" gesture.
            if (!pressButton(InputType.MOUSE_LEFT)) return cancel()
            mode = Mode.LEFT_DRAG
        }
        moveRelative(deltaX, deltaY)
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
        // A press held past the threshold without travelling is a hold even if no timer ran, so the
        // gesture never depends on the feedback timer firing.
        if (!classicTrackpad && mode == Mode.SINGLE && !longPressFired &&
            now - startedAtMs >= LONG_PRESS_MS && gestureDistance < tapDistancePx
        ) {
            longPressFired = true
            mode = Mode.HOLD
            onLongPress()
        }
        when (mode) {
            Mode.SINGLE -> if (isTap) {
                val clicked = click(InputType.MOUSE_LEFT)
                lastTap = if (classicTrackpad && clicked) Tap(now, start) else null
            } else {
                lastTap = null
            }
            // Long press released without dragging: right click, exactly like the touch mode.
            Mode.HOLD -> {
                click(InputType.MOUSE_RIGHT)
                lastTap = null
            }
            Mode.LEFT_DRAG -> {
                releaseButton()
                lastTap = null
            }
            Mode.MULTI -> {
                // A two-finger hold that never produced a wheel and never resolved into a pan/pinch is
                // still a plain two-finger tap -> right click. But a hold that scrolled (or that the
                // long press promoted) must NOT right click: the user asked for the wheel, and firing a
                // context menu on release is exactly the accident this guard prevents.
                promoteMultiHold(centerX(), centerY(), centreDrift)
                trace(
                    "up MULTI isTap=$isTap maxPtr=$maximumPointers mode=$multiMode " +
                        "holdFired=$multiLongPressFired scrolled=$multiScrollEmitted",
                )
                if (isTap && maximumPointers == 2 && multiMode == null && !multiLongPressFired) {
                    click(InputType.MOUSE_RIGHT)
                }
                lastTap = null
            }
            Mode.IDLE -> Unit
        }
        cancelMultiHold()
        resetGesture()
    }

    fun cancel() {
        releaseButton()
        discardGesture()
    }

    private fun discardGesture() {
        cancelMultiHold()
        lastTap = null
        resetGesture()
    }

    fun resetPointer() {
        mouseX = 32_768
        mouseY = 32_768
        onPointerMoved(mouseX, mouseY)
    }

    fun refreshPointer() = onPointerMoved(mouseX, mouseY)

    fun syncPointer() {
        emit(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = mouseX, value2 = mouseY))
        onPointerMoved(mouseX, mouseY)
    }

    private fun pressButton(type: InputType): Boolean {
        if (pressedButton != null || !emit(RemoteInputEvent(type))) return false
        pressedButton = type
        return true
    }

    private fun releaseButton(): Boolean {
        val type = pressedButton ?: return true
        val release = RemoteInputEvent(type, flags = Protocol.INPUT_FLAG_RELEASE)
        // Sending can fail while flushing a pending pointer move. Retry once, then keep the
        // button pending so cancellation or the next DOWN can release it before any new press.
        if (!emit(release) && !emit(release)) return false
        pressedButton = null
        return true
    }

    private fun click(type: InputType): Boolean = pressButton(type) && releaseButton()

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
        val integral = accumulated.toInt()
        if (integral == 0) return accumulated
        val amount = integral.coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
        emit(RemoteInputEvent(type, value1 = amount))
        return accumulated - amount
    }

    private fun resetGesture() {
        cancelLongPress(longPressRunnable)
        setPointers(-1, 0f, 0f, activeCount = 0)
        mode = Mode.IDLE
        primaryPointerId = -1
        startedAtMs = 0L
        gestureDistance = 0f
        maximumPointers = 0
        longPressFired = false
        holdAnchorX = 0f
        holdAnchorY = 0f
        multiMode = null
        multiStartCenterX = 0f
        multiStartCenterY = 0f
        lastCenterX = 0f
        lastCenterY = 0f
        startSpread = 0f
        lastSpread = 0f
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
        multiStartedAtMs = 0L
        centreDrift = 0f
        scrollDistance = 0f
        multiLongPressFired = false
        multiScrollRejected = false
        multiScrollEmitted = false
        multiHoldRejectionLogged = false
        lastMultiX = 0f
        lastMultiY = 0f
    }

    /**
     * Promotes a resting two-finger gesture to the wheel, and buzzes once.
     *
     * Called from [move] and [up] so the decision is taken from [clockMs] rather than from the timer:
     * the timer only supplies the buzz, and a missing or late one can never lose the gesture.
     *
     * Deliberately a no-op once the pair has resolved into a pan/pinch — moving is not holding.
     */
    private fun promoteMultiHold(centerX: Float, centerY: Float, drift: Float = centreDrift) {
        if (classicTrackpad || mode != Mode.MULTI || multiLongPressFired || multiMode != null) return
        if (multiScrollRejected) return
        if (pointerCount < 2) return
        if (clockMs() - multiStartedAtMs < WHEEL_HOLD_MS) return
        if (drift >= touchSlopPx) {
            // ★ 最可疑的失败点：中心在阈值内就漂够了 slop，长按永不成立。
            if (!multiHoldRejectionLogged) {
                multiHoldRejectionLogged = true
                trace(
                    "HOLD REJECTED: centre drifted ${drift.toInt()}px >= slop ${touchSlopPx.toInt()}px " +
                        "after ${clockMs() - multiStartedAtMs}ms",
                )
            }
            return
        }
        multiLongPressFired = true
        multiMode = MultiMode.SCROLL
        // The wheel's own drag distance starts counting from here.
        scrollDistance = 0f
        // Scroll from the position the fingers were holding at, so the swallowed move does not offset
        // the wheel by whatever drift accumulated inside the slop.
        lastCenterX = centerX
        lastCenterY = centerY
        trace(
            "HOLD OK after ${clockMs() - multiStartedAtMs}ms (>= ${WHEEL_HOLD_MS}ms, " +
                "centre drift ${drift.toInt()}px) -> SCROLL (buzz)",
        )
        onLongPress()
    }

    /**
     * Undoes a promotion when the same move that triggered it also shows the pair has travelled.
     *
     * The clock can cross the hold threshold on the very first event after a slow drag started; if
     * that event carries real movement then the gesture was never a hold, and treating it as one
     * would swallow the user's pan and buzz for nothing. Reverting leaves the normal pan path below
     * to deal with it.
     */
    private fun demoteMultiHold() {
        if (!multiLongPressFired) return
        trace("HOLD REVOKED: this frame is a pinch, not a scroll")
        multiLongPressFired = false
        multiMode = null
        scrollDistance = 0f
        multiScrollEmitted = false
        // ★ 关键：标记「这个手势已经否决过滚轮」，否则下一帧会立刻重新晋升（时钟早过了阈值、
        //   centreDrift 在被晋升期间根本不增长），陷入「晋升→撤销」死循环 ——
        //   表现为「双指捏合既不放缩也不滚动，画面完全不动」。
        multiScrollRejected = true
    }

    /** Arms the wheel-hold feedback timer, replacing any pending one. */
    private fun armMultiHold() {
        cancelMultiHold()
        // The timer only supplies the buzz; the decision itself (and its centre/base) is taken in
        // move(). Passing the current centre keeps the two consistent if the timer happens to win.
        val runnable = Runnable { promoteMultiHold(centerX(), centerY(), centreDrift) }
        multiHoldRunnable = runnable
        scheduleLongPress(runnable, WHEEL_HOLD_MS)
    }

    /** Disarms the wheel-hold feedback timer. */
    private fun cancelMultiHold() {
        multiHoldRunnable?.let { cancelLongPress(it) }
        multiHoldRunnable = null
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

    companion object {
        const val TAP_TIMEOUT_MS = 500L
        const val DOUBLE_TAP_TIMEOUT_MS = 350L

        /**
         * Hold this long without travelling and a **single-finger** press becomes a right click.
         *
         * Public so the controller can arm its feedback timer with the very same threshold the engine
         * uses to recognise the hold — one number, not two that can drift apart.
         */
        const val LONG_PRESS_MS = 480L

        /**
         * ★ 双指「按住滚轮」的时长，**故意比单指右键短**。
         *
         * 为什么拆成两个数：0.6.10 装机后用户反馈「双指长按有震动但比较难触发滚轮」。除了震动后
         * 那道 24px 起步门槛（已去掉），480ms 的等待本身也偏长 —— 用户等不及就抬了手。把双指
         * 阈值降到 300ms，触发明显跟手。
         *
         * 单指右键**必须保持 480ms**：300ms 对单指太短，用户想按住拖东西时手指稍一停顿就会被
         * 判成右键。两个手势的手感诉求不同，不能共用一个常量。
         *
         * Public for the same reason as [LONG_PRESS_MS] — the controller arms its multi-finger
         * feedback timer with this exact value.
         */
        const val WHEEL_HOLD_MS = 300L
    }
}
