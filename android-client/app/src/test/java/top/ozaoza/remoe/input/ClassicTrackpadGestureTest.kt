package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

class ClassicTrackpadGestureTest {
    private val events = mutableListOf<RemoteInputEvent>()
    private val attempts = mutableListOf<RemoteInputEvent>()
    private val pans = mutableListOf<Pair<Float, Float>>()
    private val zooms = mutableListOf<Float>()
    private val timers = mutableSetOf<Runnable>()
    private var now = 0L
    private var buzzes = 0
    private var consumePan = false
    private var accept: (RemoteInputEvent) -> Boolean = { true }
    private val leftDown = RemoteInputEvent(InputType.MOUSE_LEFT)
    private val leftUp = RemoteInputEvent(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE)
    private val rightDown = RemoteInputEvent(InputType.MOUSE_RIGHT)
    private val rightUp = RemoteInputEvent(InputType.MOUSE_RIGHT, flags = Protocol.INPUT_FLAG_RELEASE)
    private val engine = TouchGestureEngine(
        touchSlopPx = 8f,
        emit = { event ->
            attempts += event
            accept(event).also { if (it) events += event }
        },
        relativeCoordinates = { dx, dy, x, y, out ->
            out[0] = x + dx.toInt()
            out[1] = y + dy.toInt()
            true
        },
        panViewport = { dx, dy ->
            pans += dx to dy
            consumePan
        },
        zoomViewport = { scale, _, _, _, _ -> zooms += scale },
        onLongPress = { buzzes++ },
        scheduleLongPress = { runnable, _ -> timers += runnable },
        cancelLongPress = { runnable -> timers -= runnable },
        clockMs = { now },
    )

    @Test
    fun classicSecondDownPressesImmediatelyAndDragReleasesExactlyOnce() {
        engine.setClassicTrackpad(true)
        tap()
        now = 120
        engine.down(2, point(106f, 104f))
        assertEquals(listOf(leftDown, leftUp, leftDown), events)
        assertTrue(timers.isEmpty())
        engine.move(2, 126f, 114f)
        engine.up(2, point(126f, 114f))
        engine.cancel()
        assertEquals(listOf(leftDown, leftUp, leftDown, move(32_788, 32_778), leftUp), events)
    }

    @Test
    fun classicDoubleTapWithoutMotionIsStillTwoClicks() {
        engine.setClassicTrackpad(true)
        tap()
        now = 120
        tap()
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp), events)
    }

    @Test
    fun classicSecondDownOutsideTimeOrDistanceLimitDoesNotStartDrag() {
        engine.setClassicTrackpad(true)
        tap()
        now = TouchGestureEngine.DOUBLE_TAP_TIMEOUT_MS
        engine.down(2, point())
        assertEquals(listOf(leftDown, leftUp), events)
        engine.up(2, point())
        now += 10
        engine.down(3, point(128f, 100f))
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp), events)
        engine.up(3, point(128f, 100f))
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp, leftDown, leftUp), events)
    }

    @Test
    fun classicSingleHoldDoesNotBuzzDragOrRightClick() {
        engine.setClassicTrackpad(true)
        engine.down(1, point())
        now = 600
        engine.up(1, point())
        assertTrue(events.isEmpty())
        engine.down(1, point())
        now += 600
        engine.move(1, 120f, 100f)
        engine.up(1, point(120f, 100f))
        assertEquals(listOf(move(32_788, 32_768)), events)
        assertEquals(0, buzzes)
        assertTrue(timers.isEmpty())
    }

    @Test
    fun classicPairKeepsRightClickPanWheelAndPinchWithoutHold() {
        engine.setClassicTrackpad(true)
        pairDown()
        now = TouchGestureEngine.WHEEL_HOLD_MS + 10
        engine.pointerUp(2, 1, 100f, 100f)
        engine.up(1, point())
        assertEquals(listOf(rightDown, rightUp), events)
        events.clear()

        pairDown()
        now += TouchGestureEngine.WHEEL_HOLD_MS + 10
        consumePan = true
        engine.move(1, 100f, 120f, 2, 120f, 120f, 2)
        assertEquals(listOf(0f to 20f), pans)
        assertTrue(events.isEmpty())
        engine.cancel()

        pairDown()
        consumePan = false
        engine.move(1, 110f, 120f, 2, 130f, 120f, 2)
        assertEquals(listOf(
            RemoteInputEvent(InputType.MOUSE_HORIZONTAL_WHEEL, value1 = 30),
            RemoteInputEvent(InputType.MOUSE_WHEEL, value1 = 60),
        ), events)
        engine.cancel()
        events.clear()

        pairDown()
        engine.move(1, 90f, 100f, 2, 130f, 100f, 2)
        assertEquals(listOf(2f), zooms)
        assertTrue(events.isEmpty())
        assertEquals(0, buzzes)
        assertTrue(timers.isEmpty())
    }

    @Test
    fun switchingReleasesActiveClassicDragAndRestoresCustomLongPress() {
        engine.setClassicTrackpad(true)
        tap()
        now = 120
        engine.down(2, point())
        engine.move(2, 110f, 100f)
        engine.setClassicTrackpad(true) // Same-value slider/UI refresh must not cancel the drag.
        assertEquals(move(32_778, 32_768), events.last())
        engine.setClassicTrackpad(false)
        engine.pointerDown(2, 110f, 100f, 3, 130f, 100f, 2)
        engine.move(2, 140f, 100f)
        engine.up(2, point(140f, 100f))
        assertEquals(listOf(leftDown, leftUp, leftDown, move(32_778, 32_768), leftUp), events)
        events.clear()

        engine.down(3, point())
        now += TouchGestureEngine.LONG_PRESS_MS + 1
        engine.up(3, point())
        assertEquals(listOf(rightDown, rightUp), events)
        assertEquals(1, buzzes)
    }

    @Test
    fun switchingDisarmsCustomTimersAndClearsClassicTapHistory() {
        pairDown()
        assertTrue(timers.isNotEmpty())
        engine.setClassicTrackpad(true)
        assertTrue(timers.isEmpty())
        tap()
        now = 120
        engine.setClassicTrackpad(false)
        engine.setClassicTrackpad(true)
        engine.down(1, point())
        assertEquals(listOf(leftDown, leftUp), events)
    }

    @Test
    fun switchingAwayFromCustomDragReleasesItBeforeClassicStarts() {
        engine.down(1, point())
        now = TouchGestureEngine.LONG_PRESS_MS + 1
        engine.move(1, 100f, 100f) // Promote the existing custom HOLD before moving out of its slop.
        engine.move(1, 120f, 100f)
        engine.setClassicTrackpad(true)
        engine.up(1, point(120f, 100f))
        assertEquals(listOf(leftDown, move(32_788, 32_768), leftUp), events)
        assertTrue(timers.isEmpty())
    }

    @Test
    fun canceledOrInterruptedClassicDragDoesNotLeaveLeftButtonDown() {
        engine.setClassicTrackpad(true)
        tap()
        now = 120
        engine.down(1, point())
        engine.cancel()
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp), events)
        events.clear()

        tap()
        now = 240
        pairDown()
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp), events)
    }

    @Test
    fun failedReleaseOnSwitchStaysPendingBeforeNextPress() {
        engine.setClassicTrackpad(true)
        tap()
        now = 120
        engine.down(1, point())
        accept = { it != leftUp }
        engine.setClassicTrackpad(false)
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp, leftUp), attempts)
        pairDown()
        engine.up(1, point())
        assertEquals(listOf(leftDown, leftUp, leftDown), events)
        accept = { true }
        tap()
        assertEquals(listOf(leftDown, leftUp, leftDown, leftUp, leftDown, leftUp), events)
    }

    @Test
    fun failedFirstClickDoesNotArmAClassicDrag() {
        engine.setClassicTrackpad(true)
        accept = { it != leftDown }
        tap()
        accept = { true }
        now = 120
        engine.down(1, point())
        assertEquals(listOf(leftDown), attempts)
        engine.up(1, point())
        assertEquals(listOf(leftDown, leftUp), events)
    }

    private fun tap() {
        engine.down(1, point())
        engine.up(1, point())
    }

    private fun pairDown() {
        engine.down(1, point())
        engine.pointerDown(1, 100f, 100f, 2, 120f, 100f, 2)
    }

    private fun point(x: Float = 100f, y: Float = 100f) = TouchGestureEngine.Point(x, y)

    private fun move(x: Int, y: Int) = RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x, value2 = y)
}
