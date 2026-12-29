package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

class DirectTouchGestureTest {
    private val events = mutableListOf<RemoteInputEvent>()
    private val pans = mutableListOf<TouchGestureEngine.Point>()
    private val zooms = mutableListOf<Zoom>()
    private val feedback = mutableListOf<String>()
    private var nowMs = 0L
    private var acceptsCoordinates = true
    private var acceptsMove = true
    private var rejectedReleases = 0
    private val start = point(100f, 100f)
    private val end = point(140f, 120f)
    private val engine = TouchGestureEngine(
        touchSlopPx = 8f,
        emit = {
            events += it
            if (it.flags == Protocol.INPUT_FLAG_RELEASE && rejectedReleases > 0) {
                rejectedReleases--
                false
            } else {
                it.type != InputType.MOUSE_MOVE || acceptsMove
            }
        },
        relativeCoordinates = { dx, dy, x, y, result ->
            result[0] = x + dx.toInt()
            result[1] = y + dy.toInt()
            true
        },
        panViewport = { dx, dy ->
            pans += point(dx, dy)
            true
        },
        zoomViewport = { scale, x, y, dx, dy -> zooms += Zoom(scale, point(x, y), point(dx, dy)) },
        scrollScale = 3f,
        clockMs = { nowMs },
        onDirectTap = { feedback += "tap" },
        onHoldOrScroll = { feedback += "hold or scroll" },
        absoluteCoordinates = {
            if (acceptsCoordinates && it.y <= 240f) (it.x * 10).toInt() to (it.y * 10).toInt() else null
        },
    ).apply { setDirectInput(true) }

    @Test
    fun twoTapsWithSmallJitterClickAtTheFirstLocation() {
        engine.down(1, start)
        engine.up(1, start)

        assertClickAt(1000, 1000, InputType.MOUSE_LEFT)
        events.clear()

        nowMs = 120
        val jittered = point(104f, 103f)
        engine.down(1, jittered)
        engine.up(1, jittered)
        assertClickAt(1000, 1000, InputType.MOUSE_LEFT)
        assertEquals(listOf("tap", "tap"), feedback)
    }

    @Test
    fun tapWithNoRemoteCoordinateDoesNotClick() {
        acceptsCoordinates = false
        engine.down(1, start)
        engine.up(1, start)

        assertTrue(events.isEmpty())
        assertTrue(feedback.isEmpty())
    }

    @Test
    fun rejectedPointerMoveDoesNotClick() {
        acceptsMove = false
        engine.down(1, start)
        engine.up(1, start)

        assertEquals(listOf(moveTo(1000, 1000)), events)
    }

    @Test
    fun holdingStillFor480MillisClicksRightOnRelease() {
        engine.down(1, start)
        nowMs = 480
        engine.move(mapOf(1 to start))
        assertTrue(buttonEvents().isEmpty())

        engine.up(1, start)
        assertClickAt(1000, 1000, InputType.MOUSE_RIGHT)
        assertEquals(listOf("hold or scroll"), feedback)
    }

    @Test
    fun movingAfterLongPressDragsWithTheLeftButton() {
        startDrag()
        val press = events.indexOf(RemoteInputEvent(InputType.MOUSE_LEFT))
        assertTrue(press > 0)
        assertTrue(events.take(press).contains(moveTo(1000, 1000)))
        assertTrue(events.drop(press + 1).contains(moveTo(1400, 1200)))

        engine.up(1, point(150f, 128f))
        assertLeftReleased()
        val releaseIndex = events.indexOf(release(InputType.MOUSE_LEFT))
        assertEquals(moveTo(1500, 1280), events.take(releaseIndex).last { it.type == InputType.MOUSE_MOVE })
        assertEquals(listOf("hold or scroll"), feedback)
    }

    @Test
    fun cancelReleasesDragAndIgnoresTheTrailingUp() {
        startDrag()
        engine.cancel()
        assertLeftReleased()

        engine.up(1, end)
        assertLeftReleased()
    }

    @Test
    fun secondFingerReleasesDragAndTheSurvivorDoesNotRestartIt() {
        startDrag()
        engine.pointerDown(mapOf(1 to end, 2 to point(200f, 120f)))
        assertLeftReleased()

        engine.pointerUp(2, mapOf(1 to end))
        val afterLift = point(180f, 140f)
        val eventCount = events.size
        engine.move(mapOf(1 to afterLift))
        engine.up(1, afterLift)
        assertEquals(eventCount, events.size)
    }

    @Test
    fun singleFingerDragPansWithoutSendingInput() {
        engine.down(1, start)
        engine.move(mapOf(1 to end))
        val farther = point(160f, 130f)
        engine.move(mapOf(1 to farther))
        engine.up(1, farther)

        assertTrue(pans.any { it.x > 0 && it.y > 0 })
        assertTrue(events.isEmpty())
    }

    @Test
    fun driftingPinchZoomsAtTheInitialFocusWithoutRemoteInput() {
        startTwoFingers()
        engine.move(mapOf(1 to point(70f, 105f), 2 to point(210f, 105f)))
        nowMs = 80
        val first = point(60f, 110f)
        engine.move(mapOf(2 to point(230f, 110f), 1 to first))
        engine.pointerUp(2, mapOf(1 to first))
        engine.up(1, first)

        assertTrue(zooms.any { it.scale > 1f })
        assertTrue(zooms.all { it.focus == point(130f, 100f) && it.delta == point(0f, 0f) })
        assertTrue(pans.isEmpty())
        assertTrue(events.isEmpty())
        assertTrue(feedback.isEmpty())
    }

    @Test
    fun parallelMotionAccumulatesWheelNotchesOnlyInsideTheRemotePicture() {
        startTwoFingers()
        movePair(140f)
        assertTrue(wheelEvents().isEmpty())
        movePair(150f)
        movePair(179f)
        assertTrue(wheelEvents().isEmpty())

        movePair(180f)
        assertEquals(listOf("hold or scroll"), feedback)
        val notch = wheelEvents().single()
        assertEquals(120, kotlin.math.abs(notch.value1))
        val wheelIndex = events.indexOf(notch)
        assertEquals(moveTo(1300, 1800), events.take(wheelIndex).last { it.type == InputType.MOUSE_MOVE })

        movePair(185f)
        movePair(260f)
        val first = point(100f, 260f)
        engine.pointerUp(2, mapOf(1 to first))
        engine.up(1, first)
        assertEquals(listOf(notch), wheelEvents())
        assertTrue(pans.isEmpty())
        assertTrue(zooms.isEmpty())
        assertTrue(buttonEvents().isEmpty())
    }

    @Test
    fun ambiguousPinchBecomesScrollingWithoutZooming() {
        startTwoFingers()
        engine.move(mapOf(1 to point(97f, 110f), 2 to point(175f, 110f)))
        assertTrue(zooms.isEmpty())
        assertTrue(wheelEvents().isEmpty())

        nowMs = 20
        movePair(160f)
        movePair(220f)
        assertTrue(wheelEvents().isNotEmpty())
        assertTrue(zooms.isEmpty())
    }

    @Test
    fun switchingToTrackpadReleasesDragAndRetainsThePointer() {
        startDrag()
        engine.setDirectInput(false)
        assertLeftReleased()
        engine.up(1, end)
        assertLeftReleased()
        events.clear()

        engine.down(1, end)
        val farther = point(175f, 140f)
        engine.move(mapOf(1 to farther))
        engine.up(1, farther)

        assertTrue(events.contains(moveTo(1435, 1220)))
        assertTrue(buttonEvents().isEmpty())
    }

    @Test
    fun failedReleaseIsRetriedBeforeAnotherGesture() {
        startDrag()
        rejectedReleases = 2
        engine.cancel()
        events.clear()

        engine.down(1, start)
        engine.up(1, start)
        assertEquals(release(InputType.MOUSE_LEFT), events.first())
        assertEquals(moveTo(1000, 1000), events[1])
        assertEquals(0, rejectedReleases)
    }

    private fun startDrag() {
        engine.down(1, start)
        nowMs = 480
        engine.move(mapOf(1 to end))
    }

    private fun startTwoFingers() {
        engine.down(1, start)
        engine.pointerDown(mapOf(1 to start, 2 to point(160f, 100f)))
    }

    private fun movePair(y: Float) = engine.move(mapOf(1 to point(100f, y), 2 to point(160f, y)))

    private fun wheelEvents() = events.filter {
        it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
    }

    private fun assertClickAt(x: Int, y: Int, type: InputType) {
        val press = RemoteInputEvent(type)
        assertEquals(listOf(press, release(type)), buttonEvents())
        val pressIndex = events.indexOf(press)
        val lastMove = events.take(pressIndex).lastOrNull { it.type == InputType.MOUSE_MOVE }
        assertEquals(moveTo(x, y), lastMove)
    }

    private fun assertLeftReleased() {
        val type = InputType.MOUSE_LEFT
        assertEquals(listOf(RemoteInputEvent(type), release(type)), buttonEvents())
    }

    private fun buttonEvents() = events.filter { it.type == InputType.MOUSE_LEFT || it.type == InputType.MOUSE_RIGHT }

    private fun release(type: InputType) = RemoteInputEvent(type, flags = Protocol.INPUT_FLAG_RELEASE)

    private fun moveTo(x: Int, y: Int) = RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x, value2 = y)

    private fun point(x: Float, y: Float) = TouchGestureEngine.Point(x, y)

    private data class Zoom(
        val scale: Float,
        val focus: TouchGestureEngine.Point,
        val delta: TouchGestureEngine.Point,
    )
}
