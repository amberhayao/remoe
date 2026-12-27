package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

class ConfigurableTrackpadTest {
    private val events = mutableListOf<RemoteInputEvent>()
    private val pans = mutableListOf<TouchGestureEngine.Point>()
    private val zooms = mutableListOf<Float>()
    private var now = 0L
    private var feedback = 0
    private val engine = TouchGestureEngine(
        touchSlopPx = 8f,
        emit = { events.add(it) },
        relativeCoordinates = { dx, dy, x, y, result ->
            result[0] = x + dx.toInt()
            result[1] = y + dy.toInt()
            true
        },
        panViewport = { dx, dy -> pans.add(point(dx, dy)) },
        zoomViewport = { scale, _, _, _, _ -> zooms.add(scale) },
        clockMs = { now },
        onHoldOrScroll = { feedback++ },
    ).apply { configureGestures(scrollStep = 3, classicTrackpad = false) }

    @Test
    fun longPressClicksRightOnlyOnRelease() {
        engine.down(1, point(100f, 100f))
        now = 480
        engine.move(mapOf(1 to point(102f, 100f)))
        assertTrue(events.isEmpty())
        assertEquals(1, feedback)
        engine.up(1, point(102f, 100f))

        assertEquals(listOf(button(InputType.MOUSE_RIGHT), release(InputType.MOUSE_RIGHT)), events)
        assertEquals(1, feedback)
    }

    @Test
    fun longPressWorksWithoutIntermediateMoveButNotBeforeThreshold() {
        engine.down(1, point(100f, 100f))
        now = 479
        engine.up(1, point(100f, 100f))
        assertEquals(listOf(button(InputType.MOUSE_LEFT), release(InputType.MOUSE_LEFT)), events)
        events.clear()

        now = 500
        engine.down(1, point(100f, 100f))
        now = 980
        engine.up(1, point(100f, 100f))
        assertEquals(listOf(button(InputType.MOUSE_RIGHT), release(InputType.MOUSE_RIGHT)), events)
    }

    @Test
    fun firstMotionAfterHoldPressesLeftBeforeMovingAndCancelReleasesIt() {
        engine.down(1, point(100f, 100f))
        now = 480
        engine.move(mapOf(1 to point(125f, 120f)))
        engine.cancel()
        engine.up(1, point(125f, 120f))

        assertEquals(
            listOf(button(InputType.MOUSE_LEFT), move(32_793, 32_788), release(InputType.MOUSE_LEFT)),
            events,
        )
    }

    @Test
    fun heldDragAppliesTheFinalUpPositionBeforeReleasingLeft() {
        engine.down(1, point(100f, 100f))
        now = 480
        engine.move(mapOf(1 to point(125f, 120f)))
        engine.up(1, point(129f, 123f))

        assertEquals(
            listOf(button(InputType.MOUSE_LEFT), move(32_793, 32_788),
                move(32_797, 32_791), release(InputType.MOUSE_LEFT)),
            events,
        )
    }

    @Test
    fun movementBeforeHoldStaysRelativeEvenAfterTheTimeout() {
        engine.down(1, point(100f, 100f))
        now = 200
        engine.move(mapOf(1 to point(120f, 100f)))
        now = 480
        engine.move(mapOf(1 to point(125f, 120f)))
        engine.up(1, point(125f, 120f))

        assertEquals(listOf(move(32_788, 32_768), move(32_793, 32_788)), events)
    }

    @Test
    fun quickPairPansButHeldPairScrollsAtTheConfiguredStepEvenWhileZoomed() {
        startPair()
        now = 299
        movePair(2f, 12f)
        finishPair(2f, 12f)
        assertEquals(listOf(point(2f, 12f)), pans)
        assertTrue(events.isEmpty())
        assertEquals(0, feedback)

        now = 500
        engine.configureGestures(scrollStep = 12, classicTrackpad = false)
        startPair()
        now = 800
        movePair(2f, 12f)
        engine.configureGestures(scrollStep = 1, classicTrackpad = false)
        movePair(4f, 17f)
        finishPair(4f, 17f)

        assertEquals(1, feedback)
        assertEquals(listOf(point(2f, 12f)), pans)
        assertEquals(
            listOf(wheel(InputType.MOUSE_HORIZONTAL_WHEEL, 24), wheel(InputType.MOUSE_WHEEL, 144),
                wheel(InputType.MOUSE_HORIZONTAL_WHEEL, 2), wheel(InputType.MOUSE_WHEEL, 5)),
            events,
        )
    }

    @Test
    fun stationaryHeldPairIsNotATapButShortPairTapsRight() {
        startPair()
        now = 300
        finishPair(0f, 0f)
        assertTrue(events.isEmpty())

        startPair()
        now = 350
        finishPair(0f, 0f)
        assertEquals(listOf(button(InputType.MOUSE_RIGHT), release(InputType.MOUSE_RIGHT)), events)
    }

    @Test
    fun clearPinchAfterHoldingStillZoomsBeforeAnyWheelTicks() {
        startPair()
        now = 300
        movePair(0f, 0f)
        engine.move(mapOf(1 to point(80f, 100f), 2 to point(160f, 100f)))

        assertEquals(listOf(2f), zooms)
        assertTrue(events.isEmpty())
        assertEquals(0, feedback)
    }

    @Test
    fun changingOnlySpreadDuringAnActiveWheelDoesNotChangeToPinch() {
        startPair()
        now = 300
        movePair(0f, 10f)
        engine.move(mapOf(1 to point(80f, 110f), 2 to point(160f, 110f)))
        engine.move(mapOf(1 to point(80f, 112f), 2 to point(160f, 112f)))

        assertEquals(listOf(wheel(InputType.MOUSE_WHEEL, 30), wheel(InputType.MOUSE_WHEEL, 6)), events)
        assertTrue(zooms.isEmpty())
    }

    @Test
    fun classicDoubleTapDragCanBeEnabledAndSwitchingBackReleasesIt() {
        engine.configureGestures(scrollStep = 3, classicTrackpad = true)
        engine.down(1, point(100f, 100f))
        engine.up(1, point(100f, 100f))
        now = 120
        engine.down(1, point(100f, 100f))
        engine.move(mapOf(1 to point(120f, 100f)))
        engine.configureGestures(scrollStep = 3, classicTrackpad = false)
        engine.up(1, point(120f, 100f))

        val left = InputType.MOUSE_LEFT
        assertEquals(listOf(button(left), release(left), button(left), move(32_788, 32_768), release(left)), events)

        events.clear()
        engine.down(1, point(100f, 100f))
        engine.up(1, point(100f, 100f))
        now = 240
        engine.down(1, point(100f, 100f))
        assertEquals(listOf(button(left), release(left)), events)
        engine.up(1, point(100f, 100f))
        assertEquals(listOf(button(left), release(left), button(left), release(left)), events)
    }

    private fun startPair() {
        engine.down(1, point(100f, 100f))
        engine.pointerDown(mapOf(1 to point(100f, 100f), 2 to point(140f, 100f)))
    }

    private fun movePair(dx: Float, dy: Float) {
        engine.move(mapOf(1 to point(100f + dx, 100f + dy), 2 to point(140f + dx, 100f + dy)))
    }

    private fun finishPair(dx: Float, dy: Float) {
        val first = point(100f + dx, 100f + dy)
        engine.pointerUp(2, mapOf(1 to first))
        engine.up(1, first)
    }

    private fun point(x: Float, y: Float) = TouchGestureEngine.Point(x, y)
    private fun move(x: Int, y: Int) = RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x, value2 = y)
    private fun button(type: InputType) = RemoteInputEvent(type)
    private fun wheel(type: InputType, amount: Int) = RemoteInputEvent(type, value1 = amount)
    private fun release(type: InputType) = RemoteInputEvent(type, flags = Protocol.INPUT_FLAG_RELEASE)
}
