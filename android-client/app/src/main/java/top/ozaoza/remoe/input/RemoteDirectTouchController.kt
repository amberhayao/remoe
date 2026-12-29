package top.ozaoza.remoe.input

import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent
import kotlin.math.abs
import kotlin.math.hypot

/**
 * Direct-touch input mode, as opposed to the trackpad mode in [TouchGestureEngine].
 *
 * ## The gesture table (2026-10-05, user's own words)
 *
 * One finger:
 *  - quick tap                     -> move the remote pointer there and left-click
 *  - quick tap, twice in a row     -> **double-click** (see [resolveTap] for why this is ours to do)
 *  - long press, released          -> right-click at that spot
 *  - long press + drag             -> hold the left button and drag
 *  - plain drag                    -> **move the picture**, i.e. pan the local viewport
 * Two fingers (classified on the **first** movement, by how the distance between them changes):
 *  - fingers separating / closing clearly -> pinch: zoom the local viewport
 *  - otherwise (they travel together)     -> **the wheel**, with one buzz, **and the pointer
 *                                            follows the centre between the fingers** (2026-10-05)
 *
 * ★★ The two-finger test is **how far the fingers moved relative to each other** (`spread` change)
 *   compared with **how far the pair travelled** (centre change): more relative than whole ⇒ zoom,
 *   otherwise ⇒ scroll. See [moveMulti] for why two earlier rules — centre-vs-spread, and the cosine
 *   of the fingers' directions — both had to be abandoned.
 *
 * ★ A zoom **never moves the picture** (2026-10-05: "双指缩放只管缩放不许拖动画面"), and a pinch is
 *   only a *candidate* for its first [MULTI_PINCH_PROBE_MS]: if the probe sees the pair travelling
 *   while the shape barely changes, the gesture is handed to the wheel and nothing was zoomed at all.
 *
 * ★★ **"two-finger drag is the wheel"** is the second change that matters. It used to be *pan the
 *   picture*, which made "scroll" and "pan" the same gesture as far as the hand was concerned: the
 *   user never knew which one they were about to get. The picture is the one-finger drag's job; two
 *   fingers now do the wheel, and the buzz fires the moment the gesture is recognised rather than
 *   after a hold, which is when the user expects to feel it.
 *
 * ★★ **"plain drag moves the picture"** is the change that matters most. It used to move the remote
 *   pointer, which made the phone feel like a trackpad wearing a touchscreen's clothes: to reach
 *   another part of the desktop you had to drag the *cursor* there, and the picture never moved. A
 *   finger drags the picture — that is what every other app on the glass does, and it is what the
 *   user asked for.
 *
 *   The cost of it is that a drag no longer reports anything to the remote at all, which is
 *   precisely what we want: the host implements a pointer move as `SendInput(MOUSEEVENTF_ABSOLUTE)`,
 *   so a "helpful" move while the user is merely rearranging the view would physically drive the
 *   cursor around on the PC. See [panViewport].
 *
 * ★ The one drag that still moves the pointer is **long-press + drag**, and that is the *only* way to
 *   drag a file on the desktop. It is unchanged: the long press has to settle first (480 ms, with a
 *   buzz), and only a movement past the slop from that anchor turns it into a held left button.
 *
 * ## Two fingers must never leak to the remote
 *
 * A pinch starts with a first finger landing, which by itself looks like the beginning of a tap or
 * a picture drag. If that first-finger tracking keeps running once the second finger arrives, every
 * MOVE of the pinch also moves the remote pointer (and a short pinch can even fire a click) — the
 * user sees "the touch mouse grabbed the zoom and it only zooms a little". So as soon as a second
 * pointer appears, single-finger tracking is abandoned for the rest of the gesture: [multiLocked]
 * stays true until every finger is up, and while it is set **no click is ever synthesized** from the
 * gesture.
 *
 * The wheel is the one deliberate exception to "the lock silences the remote": a two-finger *drag*
 * is unambiguous — the centre moved while the shape did not, which is not a pinch — so it is allowed
 * to emit wheel events. Still never a click.
 */
class RemoteDirectTouchController(
    private val view: View,
    private val viewport: RemoteViewportController,
    private val send: (RemoteInputEvent) -> Boolean,
    private val onPointerMoved: (Float, Float) -> Unit = { _, _ -> },
    /**
     * Reports every remote pointer position the controller resolves, as a normalised (0..65535)
     * pair. The caller keeps the last value so it can re-send it after a relayout — the overlay
     * cursor and the real cursor otherwise drift apart once the picture is re-fitted.
     */
    private val onRemotePointer: (Int, Int) -> Unit = { _, _ -> },
    /**
     * Called after the **local** viewport moved (a one-finger drag or a two-finger pan/pinch).
     *
     * ★ Purely a repaint request. The overlay pointer is drawn in the same frame as the picture, so
     *   moving the picture moves where that pointer belongs on screen — but the remote pointer has
     *   not gone anywhere, and the host must not be told it has (see [panViewport]).
     */
    private val onViewportChanged: () -> Unit = {},
    /** 滚轮步进倍率，与触控板共用同一个数值，保证两种模式手感一致。 */
    initialScrollScale: Float = 3f,
    /** Gesture trace sink, for diagnosing wheel-trigger problems on a real device. */
    private val trace: (String) -> Unit = {},
    private val clockMs: () -> Long = { SystemClock.uptimeMillis() },
    /**
     * Called on every ACTION_DOWN that reaches the touch surface, so the action column can retract
     * its labels the moment the user starts operating the desktop. See the trackpad counterpart in
     * [RemoteTouchController] for why it fires before the letterbox check.
     */
    private val onTouchDown: () -> Unit = {},
) : View.OnTouchListener {

    /**
     * 滚轮步进倍率：手指拖动 1px 对应多少个滚轮单位。
     *
     * 必须是可写属性而不是构造参数 —— 用户可以在会话进行中调整步进，双指长按滚轮要立刻用上新值。
     * 带 `require` 守卫，避免被塞进非法值导致滚轮失效。
     */
    var scrollScale: Float = initialScrollScale
        set(value) {
            require(value > 0f)
            field = value
        }


    private enum class Phase { NONE, TAP, HOLD, LEFT_DRAG, MULTI }

    /**
     * Set while a multi-finger gesture owns the screen, and cleared only when the last finger lifts.
     *
     * While true the controller emits no *clicks* to the remote, so a two-finger pinch/pan can never
     * be contaminated by (or interrupted for) pointer movement, and no stray click is produced. The
     * wheel is the deliberate exception — see the class comment.
     */
    private var multiLocked = false

    private val handler = Handler(Looper.getMainLooper())
    private val touchSlop = ViewConfiguration.get(view.context).scaledTouchSlop.toFloat()

    private var phase = Phase.NONE
    private var pendingPointerId = -1
    private var startX = 0f
    private var startY = 0f
    private var lastX = 0f
    private var lastY = 0f
    private var startedAtMs = 0L
    private var movedBeyondSlop = false

    // Recorded when the long press fires so jitter cannot be mistaken for a drag.
    private var holdAnchorX = 0f
    private var holdAnchorY = 0f

    /**
     * ★★★ The two-finger gesture is decided **immediately**, from the two fingers' own directions.
     *
     * 2026-10-05, the user's words:
     *
     *  * "双指触摸瞬间就可以进入判定" — decide on the very first movement; do not make the hand travel
     *    a distance first;
     *  * "双指互相远离或者靠近就是缩放" — fingers moving **apart or together** is a pinch;
     *  * "如果双指朝着近似同一个方向移动则马上进入滚轮" — fingers moving **the same way** is the wheel;
     *  * "而且基于双指间的中心位置移动光标" — and while scrolling, drive the pointer from the
     *    **centre between the two fingers**;
     *  * "无论双指是平行同时朝一个方向移动，还是并拢并列朝同一个方向移动" — both the parallel case and
     *    the converging case count as "the same way".
     *
     * ## Why each finger's own direction, and not "centre vs spread"
     *
     * The previous rule compared *how far the centre moved* against *how much the spread changed*.
     * That reads well on paper and badly in a hand, because the two measures are not independent —
     * two fingers closing while both slide the same way (which the user explicitly calls a drag)
     * move the centre **and** change the spread, and the comparison then picks whichever happened to
     * be larger on that one frame. That is exactly the "it grabbed my double-finger scroll and
     * treated it as something else" report.
     *
     * The two fingers' own displacement vectors answer the question directly and without a race:
     *
     *  * roughly **opposite** directions ⇒ pulling apart / squeezing together ⇒ **pinch** (zoom);
     *  * roughly the **same** direction ⇒ the pair is travelling ⇒ **drag** (wheel).
     *
     * "Parallel" and "converging" then fall out as the same case for free, which is what the user
     * asked for. And because only the *directions* are compared, a fast scroll by two fingers that
     * happen to be drifting together is not mistaken for a zoom.
     */
    private var multiStartFirstX = 0f
    private var multiStartFirstY = 0f
    private var multiStartSecondX = 0f
    private var multiStartSecondY = 0f
    private var multiStartCenterX = 0f
    private var multiStartCenterY = 0f
    private var lastCenterX = 0f
    private var lastCenterY = 0f

    /**
     * The two-finger spread (distance between the fingers) when they landed.
     *
     * ★ Needed for the one-finger-moving case: when only one finger is travelling, its direction says
     *   nothing on its own (there is no second vector to compare against), so the classification has
     *   to fall back on **whether the shape changed** — see [moveMulti].
     */
    private var startSpread = 0f
    private var lastSpread = 0f

    /** True once the pair has travelled past the slop and been classified. */
    private var multiResolved = false

    /** True = pinch (zoom); false = drag (wheel). Only meaningful once [multiResolved]. */
    private var multiIsPinch = false

    /**
     * When the current pinch candidate's probation ends; `0` when no pinch is on probation.
     *
     * ★★ A pinch does not zoom on the frame it is recognised — it serves [MULTI_PINCH_PROBE_MS] of
     *    re-checking first, because that single frame is one noisy sample. See [moveMulti].
     */
    private var multiPinchProbeUntilMs = 0L

    private var verticalWheelRemainder = 0f
    private var horizontalWheelRemainder = 0f

    /**
     * The first half of a possible double click, in **desktop** pixels plus the time it landed.
     *
     * ★ Why desktop pixels and not view pixels: the judgement that actually matters is Windows'
     *   own — it decides "is this a double click" from the two positions **on the desktop**, and its
     *   threshold (`SM_CXDOUBLECLICK`) is 4 physical pixels. A finger lands twice with a few
     *   millimetres of difference, which is 1-3 view pixels on the phone but can easily be 8-15
     *   *desktop* pixels once it is mapped through a 3440x1440 desktop shown on a phone — so a
     *   view-space threshold would be measuring the wrong quantity entirely.
     *
     * ★ Why we judge it at all: [resolveTap] re-sends the second click **at the first click's
     *   position**, which collapses the pair to zero distance and lets Windows see a real double
     *   click. Without that, the two taps arrive a few desktop pixels apart and Windows delivers two
     *   separate clicks — the reported "双击很难触发".
     */
    private data class FirstTap(val desktopX: Float, val desktopY: Float, val atMs: Long)

    private var pendingFirstTap: FirstTap? = null

    /**
     * One-finger drag state, distinct from [Phase.TAP].
     *
     * ★ Needed because "the finger travelled" and "the user is holding for a right click / a left
     *   drag" are two different questions, and only one of them is about moving the *picture*. A
     *   separate phase is what lets [moveSingle] answer them without the slop test firing twice or
     *   the long press landing on a finger that is already dragging the view around.
     */
    private var picturePanActive = false

    /**
     * The viewport as it stood when the current single-finger gesture began.
     *
     * ★★ Why this exists (2026-10-05, the user's second report): two fingers do **not** always land
     *    on the glass together — there is routinely 30-150 ms between them, and during that window
     *    the first finger is on its own, so if it moves, [moveSingle] classifies it as a picture drag
     *    and the picture starts sliding. When the second finger finally lands the gesture becomes the
     *    wheel, but the picture has already been shoved. The user experiences "双指拖动滚轮如果操作
     *    过频繁（可能双指没有同时到达屏幕）会被抢夺判定为单指拖动".
     *
     *    The fix is to hand back what the misfire took: [beginMulti] restores this snapshot, so the
     *    picture returns to where it was and the gesture continues as the wheel it was meant to be.
     *    The correction is invisible in practice because the window is short (usually well under
     *    50 px of travel), whereas the alternative — a picture that lurches every time the user
     *    scrolls quickly — is very visible.
     */
    private var panStartState: ViewportTransform.ViewportState? = null

    private val longPress = Runnable {
        if (phase == Phase.TAP && !movedBeyondSlop) {
            phase = Phase.HOLD
            holdAnchorX = lastX
            holdAnchorY = lastY
            view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
        }
    }

    override fun onTouch(touchedView: View, event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN,
            MotionEvent.ACTION_POINTER_DOWN,
            MotionEvent.ACTION_POINTER_UP,
            MotionEvent.ACTION_UP,
            MotionEvent.ACTION_CANCEL,
            -> trace(
                "touch-direct ${actionName(event.actionMasked)} ptrs=${event.pointerCount} " +
                    "idx=${event.actionIndex} phase=$phase locked=$multiLocked",
            )
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                onTouchDown()
                val point = viewport.toTransformFrame(
                    TouchGestureEngine.Point(event.getX(0), event.getY(0)),
                )
                // Accept a gesture that starts on the letterbox: the two-finger gestures resolve
                // themselves later, and a tap out there simply maps to no desktop coordinate.
                if (!viewport.acceptsRemoteCoordinates(point)) return false
                beginSingle(event.getPointerId(0), point)
            }
            MotionEvent.ACTION_POINTER_DOWN -> beginMulti(event)
            MotionEvent.ACTION_MOVE -> if (event.pointerCount > 1) moveMulti(event) else moveSingle(event)
            MotionEvent.ACTION_POINTER_UP -> {
                // One finger lifted but others remain: the gesture is still multi-touch, so keep the
                // lock — otherwise the remaining finger would suddenly start dragging the remote
                // pointer halfway through a pinch.
                if (event.pointerCount - 1 < 2) endMulti()
            }
            MotionEvent.ACTION_UP -> {
                endSingle(event)
                touchedView.performClick()
            }
            MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_OUTSIDE -> cancel()
            else -> Unit
        }
        return true
    }

    fun cancel() {
        handler.removeCallbacks(longPress)
        releaseLeft()
        phase = Phase.NONE
        pendingPointerId = -1
        movedBeyondSlop = false
        picturePanActive = false
        panStartState = null
        // ★ The tap candidate dies with the gesture. A cancel means something took the touch away
        //   (a dialog, a call, the window losing focus) — pairing the next tap with a tap from
        //   before that interruption would produce a double click the user never made.
        pendingFirstTap = null
        multiLocked = false
        multiResolved = false
        multiIsPinch = false
        multiPinchProbeUntilMs = 0L
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
    }

    private fun beginSingle(pointerId: Int, point: TouchGestureEngine.Point) {
        handler.removeCallbacks(longPress)
        releaseLeft()
        phase = Phase.TAP
        pendingPointerId = pointerId
        startX = point.x
        startY = point.y
        lastX = point.x
        lastY = point.y
        startedAtMs = clockMs()
        movedBeyondSlop = false
        picturePanActive = false
        // Snapshot for the "a second finger arrived late" undo — see [panStartState].
        panStartState = viewport.snapshotState()
        // ★ Deliberately NOT sending a MOUSE_MOVE here.
        //
        // A finger landing is not yet an instruction to point anywhere: it may be the first half of a
        // pinch, a scroll, a picture drag, or a tap on a toolbar that never reaches the desktop. The
        // host implements a pointer move as `SendInput(MOUSEEVENTF_ABSOLUTE)`, which physically moves
        // the real cursor on the PC, so an eager move on every DOWN made a light two-finger tap yank
        // the user's own mouse across the screen ("it grabs the zoom / it fights my real mouse"). A
        // tap still resolves its position at ACTION_UP, so clicking stays accurate.
        handler.postDelayed(longPress, LONG_PRESS_MS)
    }

    /**
     * One finger moving.
     *
     * ## The two outcomes, and how they are told apart
     *
     *  * **past the slop, still in [Phase.TAP]** → the picture is being dragged ([panViewport]).
     *  * **[Phase.HOLD] then past the slop** → the left button is down and the remote pointer follows
     *    ([pressLeft] → [Phase.LEFT_DRAG]).
     *
     * The discriminator is [Phase.HOLD], and that is the whole reason the long press exists here:
     * the user has to *settle* for [LONG_PRESS_MS] and get a buzz before a drag means "drag on the
     * desktop". A drag that starts immediately is unambiguously "I am moving the picture", so it never
     * waits for the hold — which is why the long-press timer is cancelled the moment the picture pan
     * starts, and why the buzz can never arrive in the middle of a drag.
     */
    private fun moveSingle(event: MotionEvent) {
        // A multi-touch gesture owns the screen: report nothing to the remote, not even a pointer
        // move, so the pinch/scroll cannot be disturbed by (or produce) click/drag input.
        if (multiLocked) return
        if (phase == Phase.NONE || phase == Phase.MULTI) return
        val index = event.findPointerIndex(pendingPointerId).takeIf { it >= 0 } ?: 0
        val point = viewport.toTransformFrame(
            TouchGestureEngine.Point(event.getX(index), event.getY(index)),
        )
        val x = point.x
        val y = point.y
        if (!movedBeyondSlop && hypot(x - startX, y - startY) > touchSlop) {
            movedBeyondSlop = true
            if (phase == Phase.TAP) {
                // The finger left the slop before the long press settled ⇒ it is dragging the
                // *picture*. Retire the pending right click: buzzing now would be a lie, and letting
                // it fire would turn a picture drag into a stray right click.
                handler.removeCallbacks(longPress)
                picturePanActive = true
            }
        }
        when (phase) {
            Phase.HOLD -> {
                // Only a movement past the touch slop from the long-press anchor starts the drag;
                // sub-slop jitter must not turn a long-press right-click into a left drag.
                if (hypot(x - holdAnchorX, y - holdAnchorY) > touchSlop) {
                    pressLeft()
                    phase = Phase.LEFT_DRAG
                }
                movePointerTo(point)
            }
            Phase.LEFT_DRAG -> movePointerTo(point)
            // ★ Now the picture, not the pointer — see the class comment. Nothing is sent to the
            //   host: this is a purely local operation and a MOUSE_MOVE here would seize the real
            //   Windows cursor.
            Phase.TAP -> if (picturePanActive) panViewport(x - lastX, y - lastY)
            else -> Unit
        }
        lastX = x
        lastY = y
    }

    /**
     * Moves the local picture by a finger delta, in view pixels.
     *
     * ★ Sign: the picture follows the finger, so the delta is applied as-is. [RemoteViewportController.panBy]
     *   adds it to the translation, which is what "the content moves with my finger" means — the
     *   delta must not be negated, or the picture would run away from the touch.
     *
     * ★ And nothing goes to the host. The remote pointer has not moved, the user is not pointing at
     *   anything, and the host turns a pointer move into a real cursor movement. [onViewportChanged]
     *   is a local repaint of the overlay pointer, because the picture moving *does* change where
     *   that pointer belongs on screen.
     */
    private fun panViewport(deltaX: Float, deltaY: Float) {
        // Sub-slop residue: the first frame that crosses the slop is a step, not a drag, and feeding
        // it in whole would make the picture jump by the slop the instant the finger starts moving.
        if (hypot(deltaX, deltaY) < 1f) return
        viewport.panBy(deltaX, deltaY)
        onViewportChanged()
    }

    private fun endSingle(event: MotionEvent) {
        handler.removeCallbacks(longPress)
        val now = clockMs()
        if (multiLocked) {
            // The gesture was (or became) a two-finger one: never synthesize a click from it.
            multiLocked = false
            phase = Phase.NONE
            pendingPointerId = -1
            movedBeyondSlop = false
            picturePanActive = false
            return
        }
        if (phase != Phase.MULTI) {
            val point = viewport.toTransformFrame(
                TouchGestureEngine.Point(event.getX(0), event.getY(0)),
            )
            when (phase) {
                Phase.HOLD -> {
                    movePointerTo(point)
                    rightClick()
                    // A right click is a whole gesture: it must not become the first half of a
                    // double click.
                    pendingFirstTap = null
                }
                Phase.LEFT_DRAG -> {
                    releaseLeft()
                    pendingFirstTap = null
                }
                // ★ A drag that moved the picture ends here with nothing sent. Falling through to
                //   the tap branch would click wherever the finger happened to lift.
                Phase.TAP -> if (!movedBeyondSlop && now - startedAtMs < TAP_TIMEOUT_MS) {
                    resolveTap(point, now)
                } else {
                    pendingFirstTap = null
                }
                else -> Unit
            }
        } else {
            endMulti()
        }
        phase = Phase.NONE
        pendingPointerId = -1
        movedBeyondSlop = false
        picturePanActive = false
        // A gesture that has ended can no longer be undone into a two-finger one.
        panStartState = null
    }

    /**
     * Turns a completed tap into a click, or into the second half of a double click.
     *
     * ## Why the client owns this
     *
     * Windows decides "double click" from two things: the time between them and **how far apart they
     * are on the desktop** (`SM_CXDOUBLECLICK`, 4 px by default). A human finger does not land twice
     * on the same desktop pixel — the two taps are a few millimetres apart, which is a handful of
     * phone pixels but, mapped onto a 3440x1440 desktop, routinely 8-15 desktop pixels. So the pair
     * fails Windows' own distance test and arrives as two plain clicks. No amount of client-side
     * cleverness about *timing* fixes that; the distance is the problem.
     *
     * The fix is to make the distance zero. If this tap qualifies as the second half, it is sent at
     * **the first tap's desktop position**, not this finger's: the two clicks then land on one pixel,
     * Windows sees an unambiguous double click, and the user gets what they meant. The cost is that
     * the second click is a few pixels off the finger — invisible at double-click range, and the
     * price of the feature working at all.
     *
     * ★ Both thresholds are [DOUBLE_TAP_TIMEOUT_MS] and [DOUBLE_TAP_DISTANCE_PX], and **both are
     *   provisional** — the first real-device numbers come from the trace below, which logs the
     *   measured gap and distance for every tap (paired or not) so the constants can be set from
     *   measurements instead of guesses.
     */
    private fun resolveTap(point: TouchGestureEngine.Point, now: Long) {
        val target = viewport.remoteCoordinates(point)
        if (target == null) {
            // Off the desktop: no coordinate to click, and nothing sensible to remember.
            pendingFirstTap = null
            return
        }
        val (remoteX, remoteY) = target
        val desktopX = remoteX / 65_535f * (viewport.contentWidth - 1).coerceAtLeast(1)
        val desktopY = remoteY / 65_535f * (viewport.contentHeight - 1).coerceAtLeast(1)
        val previous = pendingFirstTap
        val gapMs = previous?.let { now - it.atMs } ?: -1L
        val distancePx = previous?.let { hypot(desktopX - it.desktopX, desktopY - it.desktopY) } ?: -1f
        val isDouble = previous != null &&
            gapMs in 0 until DOUBLE_TAP_TIMEOUT_MS &&
            distancePx <= DOUBLE_TAP_DISTANCE_PX
        if (isDouble) {
            // ★ Consume the pair: a third tap must not be able to pair with the second one, or a
            //   fast triple tap would fire two double clicks.
            pendingFirstTap = null
            trace(
                "direct DOUBLE-TAP: gap=${gapMs}ms distance=${distancePx.toInt()}px " +
                    "(<= ${DOUBLE_TAP_DISTANCE_PX}px) -> re-click at the first spot",
            )
            // The position is the FIRST tap's, which is what makes the pair a double click.
            clickAt(previous.desktopX, previous.desktopY)
        } else {
            // Not a pair. Remember this one as the candidate for the next tap — including when the
            // gap or the distance was too large, so the log shows the measurement that was rejected.
            pendingFirstTap = FirstTap(desktopX, desktopY, now)
            trace(
                "direct TAP: gap=${gapMs}ms distance=${distancePx.toInt()}px " +
                    if (previous == null) "(first tap)"
                    else "-> too far/slow for a double tap",
            )
            clickAt(desktopX, desktopY)
        }
    }

    /**
     * Moves the remote pointer to a **desktop** position and clicks there.
     *
     * The input is in desktop pixels (that is what [resolveTap] measured) while [movePointerTo]
     * speaks view pixels, so this converts through the same normalisation the protocol uses and
     * then reuses the ordinary move path — the cursor overlay and the real cursor are placed by the
     * same code either way.
     */
    private fun clickAt(desktopX: Float, desktopY: Float) {
        val width = (viewport.contentWidth - 1).coerceAtLeast(1)
        val height = (viewport.contentHeight - 1).coerceAtLeast(1)
        val remoteX = (desktopX / width * 65_535f).toInt().coerceIn(0, 65_535)
        val remoteY = (desktopY / height * 65_535f).toInt().coerceIn(0, 65_535)
        onRemotePointer(remoteX, remoteY)
        send(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = remoteX, value2 = remoteY))
        viewport.viewCoordinates(remoteX, remoteY, onPointerMoved)
        leftClick()
    }

    private fun beginMulti(event: MotionEvent) {
        handler.removeCallbacks(longPress)
        releaseLeft()
        // ★★ Undo a picture drag the first finger started while it was on its own.
        //
        // Two fingers rarely land together, and the earlier one is briefly treated as a one-finger
        // drag. Left alone, every quick two-finger scroll would also shove the picture sideways —
        // the reported "被抢夺判定为单指拖动". See [panStartState].
        if (picturePanActive) {
            panStartState?.let { viewport.restoreState(it) }
            trace(
                "direct MULTI: undid a one-finger picture drag taken while the second finger " +
                    "was still in the air",
            )
            picturePanActive = false
            onViewportChanged()
        }
        panStartState = null
        // From here until the last finger lifts, the viewport owns the gesture outright.
        multiLocked = true
        phase = Phase.MULTI
        multiResolved = false
        multiIsPinch = false
        multiPinchProbeUntilMs = 0L
        val first = viewport.toTransformFrame(
            TouchGestureEngine.Point(event.getX(0), event.getY(0)),
        )
        val second = viewport.toTransformFrame(
            TouchGestureEngine.Point(event.getX(1), event.getY(1)),
        )
        // ★ Both fingers' own landing points are recorded: the classification compares their
        //   displacement *directions*, so it needs each one separately, not just their centre.
        multiStartFirstX = first.x
        multiStartFirstY = first.y
        multiStartSecondX = second.x
        multiStartSecondY = second.y
        multiStartCenterX = (first.x + second.x) / 2f
        multiStartCenterY = (first.y + second.y) / 2f
        lastCenterX = multiStartCenterX
        lastCenterY = multiStartCenterY
        startSpread = hypot(second.x - first.x, second.y - first.y)
        lastSpread = startSpread
        verticalWheelRemainder = 0f
        horizontalWheelRemainder = 0f
        trace(
            "direct MULTI begin centre=(${multiStartCenterX.toInt()},${multiStartCenterY.toInt()}) " +
                "spread=${startSpread.toInt()}",
        )
    }

    /**
     * Two fingers moving: classify once, then act.
     *
     * ## The classification, and why it is a single decision
     *
     * On the first frame where either the centre has moved or the spread has changed by more than the
     * slop, the gesture is one of two things and stays that thing:
     *
     *  * **spread changed more** ⇒ a pinch ⇒ zoom the picture.
     *  * **centre moved more** ⇒ a drag ⇒ the wheel, **plus one buzz right here**.
     *
     * ★★ The buzz is on the **drag** branch only. It marks "from here on you are scrolling", which is
     *    the feedback the user asked for; a pinch must not buzz, or the two gestures would be
     *    indistinguishable by feel.
     *
     * ★★ The frame that decides produces **no effect** — it only sets the anchor the next frame
     *    measures from. Applying it would make the wheel jump by the slop the instant the gesture
     *    was recognised, which reads as a phantom scroll of a dozen lines.
     *
     * ★ There is deliberately no "hold" any more; see the field comment above [multiStartCenterX].
     *   In particular there is no promote/demote pair to keep in step, which is what used to let the
     *   gesture stall when a pinch crossed the hold threshold on its last frame.
     */
    private fun moveMulti(event: MotionEvent) {
        if (phase != Phase.MULTI) return
        val first = viewport.toTransformFrame(
            TouchGestureEngine.Point(event.getX(0), event.getY(0)),
        )
        val second = viewport.toTransformFrame(
            TouchGestureEngine.Point(event.getX(1), event.getY(1)),
        )
        val centerX = (first.x + second.x) / 2f
        val centerY = (first.y + second.y) / 2f
        val spread = hypot(second.x - first.x, second.y - first.y)
        val deltaX = centerX - lastCenterX
        val deltaY = centerY - lastCenterY
        val scaleFactor = if (lastSpread > 0f) spread / lastSpread else 1f
        // The factor actually handed to `zoomBy`. It differs from [scaleFactor] only on the frame a
        // pinch is confirmed, when the whole probe period's accumulated change is applied in one go.
        var confirmedZoomFactor = scaleFactor

        if (!multiResolved) {
            // ★★★ The classification: **how far the two fingers moved relative to each other**,
            // compared with how far the pair travelled as a whole.
            //
            // 2026-10-05, the user's own words:
            //   "缩放一般双指之间的远离或者靠近的倾向会很明显，而滚轮同向移动时双指的相对位移
            //    一般会比较小" — a zoom shows a clear tendency of the fingers to separate or close,
            //   while a scroll moves both fingers the same way, so their relative displacement stays
            //   small.
            //
            // That is exactly the ratio below. The **spread** is the distance between the two
            // fingers, so a change in it *is* their relative displacement; the centre's travel is the
            // movement the pair shares.
            //
            //     spreadChange > centreTravel  ⇒ the fingers separate/close faster than the pair
            //                                    travels ⇒ pinch / zoom
            //     otherwise                    ⇒ the pair is travelling together ⇒ wheel
            //
            // ★★ Two earlier attempts are worth recording, because both were wrong in instructive
            //    ways:
            //
            //      * first, "centre travel vs spread change" as a comparison of two independent
            //        quantities — it is not a comparison of independent things at all, and two fingers
            //        closing while both slide the same way move both numbers at once;
            //      * then, "the cosine of the two fingers' direction vectors" — a real two-finger
            //        scroll is never perfectly parallel, and any disagreement between the fingers (one
            //        lagging, one leading — completely normal when scrolling quickly) drags the cosine
            //        down and reads as a pinch. That is the reported "双指滚轮会被误判为缩放".
            //
            //    The ratio above has neither problem: it uses **magnitudes**, which is what the hand
            //    actually feels, and it does not care that the two fingers are out of step.
            //
            // ★ Comparing against the whole travel (rather than a fixed number) makes it scale with
            //   the gesture: a slow careful scroll and a fast flick are each judged by their own
            //   proportions.
            //
            // ★ No special case for "only one finger is moving" is needed — with one finger moving
            //   and the other still, the spread changes and the centre travels only half as far, so
            //   the ratio lands on the pinch side by itself. That case used to need its own branch.
            val spreadChange = abs(spread - startSpread)
            val centreTravel = hypot(centerX - multiStartCenterX, centerY - multiStartCenterY)
            val decideSlop = touchSlop * MULTI_DECIDE_SLOP_FRACTION
            if (maxOf(spreadChange, centreTravel) < decideSlop) {
                // Not enough movement to tell yet. Nothing is sent, but the per-frame anchors stay
                // current so the deciding frame's delta is a step and not a jump from the landing pose.
                lastCenterX = centerX
                lastCenterY = centerY
                lastSpread = spread
                return
            }
            multiResolved = true
            multiIsPinch = spreadChange > centreTravel * MULTI_PINCH_RELATIVE_RATIO
            val detail = "shape=${spreadChange.toInt()}px travel=${centreTravel.toInt()}px " +
                "fingers=" +
                "${hypot(first.x - multiStartFirstX, first.y - multiStartFirstY).toInt()}/" +
                "${hypot(second.x - multiStartSecondX, second.y - multiStartSecondY).toInt()}px"
            if (multiIsPinch) {
                // ★★ A pinch is only a **candidate** here — see the probe below.
                multiPinchProbeUntilMs = clockMs() + MULTI_PINCH_PROBE_MS
                trace("direct two-finger PINCH candidate -> probing ${MULTI_PINCH_PROBE_MS}ms ($detail)")
            } else {
                trace("direct two-finger DRAG -> WHEEL ($detail)")
                // The one buzz of a scroll gesture, at the moment it is recognised as one.
                view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
            }
            lastCenterX = centerX
            lastCenterY = centerY
            lastSpread = spread
            return
        }

        // ★★ Re-checking the evidence while a pinch is still only a candidate.
        //
        // 2026-10-05, the user's words: "进入缩放状态也要有短暂的检测，如果相对靠近或者远离的幅度很小
        // 但是同方向移动的幅度很明显，也要修正为滚轮状态".
        //
        // The deciding frame is a **single sample**, and one sample of a two-finger gesture is noisy:
        // a scroll that starts with the fingers slightly out of step easily shows more shape change
        // than travel on that one frame, which is the residual "小概率被误判为缩放". So a pinch does
        // not take effect immediately — it serves a short probation while every frame re-checks the
        // evidence. If the picture turns out to be "the pair is travelling and the shape is not
        // changing", the gesture is handed to the wheel and **the picture is never zoomed at all** —
        // which is the whole point of probing rather than correcting after the fact.
        //
        // ★ The wheel is deliberately **not** symmetric: it acts at once, because a scroll that starts
        //   a tenth of a second late feels broken, and a wheel that turns out to be a pinch has only
        //   scrolled a notch or two by then.
        if (multiIsPinch && multiPinchProbeUntilMs != 0L) {
            val spreadChangeNow = abs(spread - startSpread)
            val centreTravelNow = hypot(centerX - multiStartCenterX, centerY - multiStartCenterY)
            val evidenceFlipped = centreTravelNow >
                spreadChangeNow * MULTI_RECLASSIFY_TRAVEL_RATIO
            // ★★ Strong enough evidence to stop waiting. A deliberate pinch pulls the fingers apart
            //    far faster than it moves them, so waiting out the probe for *every* pinch would turn
            //    the probe into a flat delay — exactly what the user felt as "缩放有比较可感的延迟".
            //    Confirming on the spot keeps the protection for the ambiguous cases (where the two
            //    measures are close, and a single frame is genuinely not enough to tell) while a
            //    clear pinch starts zooming on the first frame it is seen.
            //
            //    The two tests cannot both hold: one needs shape ≫ travel, the other travel ≫ shape.
            val evidenceSettled = spreadChangeNow >
                centreTravelNow * MULTI_PINCH_CONFIRM_RATIO
            when {
                evidenceFlipped -> {
                    multiIsPinch = false
                    multiPinchProbeUntilMs = 0L
                    trace(
                        "direct PINCH candidate -> WHEEL (evidence flipped: " +
                            "shape=${spreadChangeNow.toInt()}px travel=${centreTravelNow.toInt()}px)",
                    )
                    view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
                }
                evidenceSettled || clockMs() >= multiPinchProbeUntilMs -> {
                    multiPinchProbeUntilMs = 0L
                    val how = if (evidenceSettled) {
                        "early (evidence settled)"
                    } else {
                        "after the ${MULTI_PINCH_PROBE_MS}ms probe"
                    }
                    trace(
                        "direct PINCH confirmed $how: " +
                            "shape=${spreadChangeNow.toInt()}px travel=${centreTravelNow.toInt()}px",
                    )
                    // ★ The zoom starts from the **landing** spread, so the separation that built up
                    //   while waiting is applied rather than silently dropped.
                    confirmedZoomFactor = if (startSpread > 0f) spread / startSpread else 1f
                }
                else -> {
                    // Still on probation: report nothing yet, but keep the per-frame anchor current so
                    // a later confirmation starts from a sane reference.
                    lastCenterX = centerX
                    lastCenterY = centerY
                    lastSpread = spread
                    return
                }
            }
        }

        if (multiIsPinch) {
            // ★★ Zoom only — **never pan** (2026-10-05, user's request: "双指缩放只管缩放不许拖动画面").
            //    `zoomBy`'s focus-delta argument is what used to slide the picture whenever the pinch
            //    also travelled. Passing zero keeps the picture anchored at the focus point and lets
            //    the fingers drift without the view wandering off.
            viewport.zoomBy(confirmedZoomFactor, centerX, centerY, 0f, 0f)
            // The picture moved, so the overlay pointer's screen position moved with it. A local
            // repaint, never a message to the host.
            onViewportChanged()
        } else {
            // ★★ The wheel first, then the pointer — the user's own order (2026-10-05):
            //    "要先触发滚轮瞬间再同步移动光标". The scroll is the action, the pointer follows it.
            //    Both go out in the same frame (the session coalesces movement), so this is about
            //    which one *leads*, not about adding a delay.
            horizontalWheelRemainder = sendWheel(
                InputType.MOUSE_HORIZONTAL_WHEEL,
                horizontalWheelRemainder + deltaX * scrollScale,
            )
            verticalWheelRemainder = sendWheel(
                InputType.MOUSE_WHEEL,
                verticalWheelRemainder + deltaY * scrollScale,
            )
            // The pointer rides the **centre between the fingers**, so the user can aim what they are
            // scrolling. The centre rather than either finger: it is the point the hand is holding.
            movePointerTo(TouchGestureEngine.Point(centerX, centerY))
        }
        lastCenterX = centerX
        lastCenterY = centerY
        lastSpread = spread
    }

    /**
     * Ends the multi-touch phase.
     *
     * Only called once fewer than two fingers remain. The lock is deliberately **kept** if a finger
     * is still down outside the multi phase, because the single-finger tracking that resumes must not
     * suddenly start dragging the remote pointer as a leftover of a pinch; [endSingle] clears it when
     * the last finger lifts. A plain two-finger tap (never resolved as pinch or pan, and never held)
     * also ends here with nothing sent, which is intentional: two fingers mean "operate the view",
     * not "click".
     */
    private fun endMulti() {
        if (phase != Phase.MULTI) return
        phase = Phase.NONE
        multiResolved = false
        multiIsPinch = false
        multiPinchProbeUntilMs = 0L
        handler.removeCallbacks(longPress)
        // ★ Two fingers are never half a double click, and they also invalidate one: a pinch between
        //   two taps means the user did something else in between, so the earlier tap must not pair
        //   with whatever comes next.
        pendingFirstTap = null
    }

    /**
     * Emits wheel events in whole **notches**, keeping the remainder.
     *
     * ★★ Why whole notches, and not "whatever whole units have accumulated" (2026-10-05):
     *    `WM_MOUSEWHEEL` carries a multiple of `WHEEL_DELTA` (120) per detent. A value like 30 is not
     *    "a third of a notch" to most applications — the classic ones ignore it outright, and the
     *    modern ones can only accumulate it if the values eventually sum to 120. Sending small raw
     *    deltas is therefore exactly the reported "只移动光标但不触发滚轮": the pointer follows the
     *    fingers faithfully while the window underneath never moves.
     *
     * ★ The remainder is kept, so a slow drag still adds up to a notch rather than being discarded —
     *   it just arrives once there is a whole one to send.
     */
    private fun sendWheel(type: InputType, accumulated: Float): Float {
        val notches = (accumulated / WHEEL_DELTA_UNITS).toInt()
        if (notches == 0) return accumulated
        val amount = (notches * WHEEL_DELTA_UNITS).toInt()
            .coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
        send(RemoteInputEvent(type, value1 = amount))
        return accumulated - amount
    }

    private fun movePointerTo(point: TouchGestureEngine.Point) {
        val (remoteX, remoteY) = viewport.remoteCoordinates(point) ?: return
        onRemotePointer(remoteX, remoteY)
        send(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = remoteX, value2 = remoteY))
        viewport.viewCoordinates(remoteX, remoteY, onPointerMoved)
    }

    private fun leftClick() {
        view.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
        send(RemoteInputEvent(InputType.MOUSE_LEFT))
        send(RemoteInputEvent(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE))
    }

    private fun rightClick() {
        view.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY)
        send(RemoteInputEvent(InputType.MOUSE_RIGHT))
        send(RemoteInputEvent(InputType.MOUSE_RIGHT, flags = Protocol.INPUT_FLAG_RELEASE))
    }

    /**
     * True while this controller has told the host the left button is **down**.
     *
     * ★ Why it matters: [beginSingle] calls [releaseLeft] on every finger landing, as a safety net
     *   against an earlier gesture leaving the button stuck. That net used to fire **unconditionally**,
     *   so the second tap of a double click sent an extra LEFTUP with no matching LEFTDOWN wedged
     *   between the two clicks.
     *
     *   Measured on the real desktop (`05-探针与诊断/probe-2026-10-05-doubleclick/`): Windows tolerates
     *   the stray up and still reports `WM_LBUTTONDBLCLK`, so this was **not** the cause of the
     *   double-click report. It is still fixed, because it is a false statement about the button's
     *   state sent to the host on every single tap, and avoiding it is one boolean.
     */
    private var leftButtonDown = false

    private fun pressLeft() {
        if (leftButtonDown) return
        leftButtonDown = true
        send(RemoteInputEvent(InputType.MOUSE_LEFT))
    }

    private fun releaseLeft() {
        if (!leftButtonDown) return
        leftButtonDown = false
        send(RemoteInputEvent(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE))
    }

    private fun actionName(action: Int): String = when (action) {
        MotionEvent.ACTION_DOWN -> "DOWN"
        MotionEvent.ACTION_POINTER_DOWN -> "PTR_DOWN"
        MotionEvent.ACTION_POINTER_UP -> "PTR_UP"
        MotionEvent.ACTION_UP -> "UP"
        MotionEvent.ACTION_CANCEL -> "CANCEL"
        MotionEvent.ACTION_MOVE -> "MOVE"
        else -> "?$action"
    }

    private companion object {
        /** 单指长按（右键）：手感维持原值，见 [TouchGestureEngine.LONG_PRESS_MS]。 */
        const val LONG_PRESS_MS = 480L

        const val TAP_TIMEOUT_MS = 400L

        /**
         * Fraction of the touch slop at which the two-finger gesture is classified.
         *
         * ★ Deliberately **well under the slop**: the user asked for the decision to happen
         *   "双指触摸瞬间" — on the first real movement, not after the hand has travelled a distance.
         *   Half the slop is small enough to feel instant and still large enough that the jitter of
         *   two fingers resting on the glass does not classify anything.
         */
        const val MULTI_DECIDE_SLOP_FRACTION = 0.5f

        /**
         * How much more the fingers must separate/close than the pair must travel, for the gesture to
         * be read as a pinch rather than a scroll.
         *
         * 1.0 means "the distance between the fingers changed by more than the pair moved".
         *
         * ★ Deliberately **not below 1**. A real two-finger scroll almost always drifts the fingers
         *   slightly apart or together, and any ratio under 1 would let that drift decide the
         *   gesture — which is precisely the reported "双指滚轮会被误判为缩放".
         *
         * ★ And the margin on the other side is huge, so 1.0 costs nothing: a genuine pinch barely
         *   moves the centre at all, so its ratio goes to infinity. There is no realistic gesture
         *   sitting near the line, which is why one threshold is enough and no hysteresis is needed.
         */
        const val MULTI_PINCH_RELATIVE_RATIO = 1.0f

        /**
         * How long a pinch stays a **candidate** before it is allowed to zoom, in ms.
         *
         * ★★ The deciding frame is one sample, and one sample of a two-finger gesture is noisy — a
         *    scroll whose fingers start slightly out of step can easily show more shape change than
         *    travel on that single frame, which is the residual "小概率被误判为缩放" the user reported.
         *    So the pinch waits this long, with the evidence re-checked on every frame, and only then
         *    starts zooming. Nothing is zoomed during the probation, so a wrong call leaves **no**
         *    trace on the picture — the point of probing rather than correcting afterwards.
         *
         * ★ Short on purpose — at 60 Hz this is about **three frames**, which is enough to catch a
         *   single noisy sample but far below the point where a hand notices the gesture has not
         *   started. (It was 120 ms, and the user could feel it: "缩放有比较可感的延迟". Most clear
         *   pinches do not even wait this long — see [MULTI_PINCH_CONFIRM_RATIO].)
         */
        const val MULTI_PINCH_PROBE_MS = 50L

        /**
         * How much more the fingers must separate/close than the pair must travel for a pinch to be
         * confirmed **immediately**, without waiting out the probe.
         *
         * ★★ Without this the probe is a flat delay on every pinch, which is what the user reported
         *    as "缩放有比较可感的延迟": at 120 ms it was above the threshold where a hand notices a
         *    gesture "not having started yet". A deliberate pinch separates the fingers far faster
         *    than it moves them, so this test fires on the very first frame and the zoom feels direct;
         *    the probe is then left doing what it is actually for — covering the *ambiguous* openings,
         *    where shape change and travel are close together and one frame genuinely cannot decide.
         *
         * ★ 2.0 = "the shape changed at least twice as much as the pair travelled". Mutually exclusive
         *   with [MULTI_RECLASSIFY_TRAVEL_RATIO], which needs travel ≫ shape, so the two can never
         *   fire on the same frame.
         */
        const val MULTI_PINCH_CONFIRM_RATIO = 2.0f

        /**
         * How much bigger the pair's travel must be than the shape change for a pinch candidate to
         * be overruled into a wheel, once the probe has seen more of the gesture.
         *
         * 2.0 is the user's "相对靠近或者远离的幅度很小但是同方向移动的幅度很明显": the shape has to be
         * changing *substantially* more slowly than the pair is travelling for the verdict to flip.
         * A tighter ratio would let an ordinary hand tremor flip a genuine pinch.
         */
        const val MULTI_RECLASSIFY_TRAVEL_RATIO = 2.0f

        /**
         * One wheel detent, in the units `WM_MOUSEWHEEL` expects.
         *
         * ★★ Not a tunable: Windows defines one notch as 120, and applications rely on receiving
         *    multiples of it. The *feel* knob is [scrollScale] (finger px → these units), which is
         *    what the user-facing "滚轮速度" setting changes. See [sendWheel].
         */
        const val WHEEL_DELTA_UNITS = 120f

        // ★ `WHEEL_HOLD_MS` used to live here — 300 ms of holding before a two-finger drag would
        //   scroll. It is gone: the gesture is classified on its first few pixels of travel, so there
        //   is nothing to wait for. `TouchGestureEngine` still has its own copy for trackpad mode.

        /**
         * How long after the first tap the second one still counts as a double click, in ms.
         *
         * ★ Provisional (2026-10-05). 300 ms is Android's own `ViewConfiguration
         *   .getDoubleTapTimeout()` and comfortably inside the 500 ms the host's Windows will accept
         *   anyway, so the pair can still register on the desktop even if this client were slow.
         *   The real limit is the **distance**, not this number — see [resolveTap].
         */
        const val DOUBLE_TAP_TIMEOUT_MS = 300L

        /**
         * How far apart two taps may land, in **desktop pixels**, and still be one double click.
         *
         * ★★ Provisional, and the one number that actually decides the feature.
         *
         * The starting point is arithmetic, not measurement: the phone shows a 3440x1440 desktop
         * across roughly 1000-1400 view pixels, so one view pixel is about 2.5-3.4 desktop pixels. A
         * finger repeating a tap drifts a few millimetres — call it 2-5 view pixels, i.e. 5-17
         * desktop pixels. 24 px therefore covers a deliberate repeat while staying far below the
         * distance at which two taps could be meant for two different things (adjacent taskbar
         * buttons on a 3440-wide desktop are 40-70 px apart).
         *
         * The trace in [resolveTap] logs the measured distance for **every** tap, paired or not, so
         * this gets set from real numbers on the next device test rather than staying a guess.
         */
        const val DOUBLE_TAP_DISTANCE_PX = 24f
    }
}
