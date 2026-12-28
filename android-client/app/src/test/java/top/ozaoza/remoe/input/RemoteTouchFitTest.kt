package top.ozaoza.remoe.input

import android.app.Application
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.RemoteInputEvent

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteTouchFitTest {
    @Test
    fun fittingRedrawsCurrentPointerWithoutSendingRemoteInput() = withController { fixture ->
        val center = 120f
        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 110f to center))
        assertTrue(fixture.send(secondFingerDown, 110f to center, 190f to center))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 70f to center, 230f to center))
        assertTrue(fixture.send(MotionEvent.ACTION_CANCEL, 70f to center, 230f to center))
        assertEquals(2f, fixture.content.scaleX, 0f)

        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 110f to center))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 170f to center))
        assertTrue(fixture.send(MotionEvent.ACTION_UP, 170f to center))
        val remote = fixture.events.single { it.type == InputType.MOUSE_MOVE }
        fixture.events.clear()
        fixture.draws.clear()

        fixture.controller.fitViewport()

        assertEquals(1f, fixture.content.scaleX, 0f)
        assertEquals(1f, fixture.content.scaleY, 0f)
        assertEquals(0f, fixture.content.translationX, 0f)
        assertEquals(0f, fixture.content.translationY, 0f)
        assertTrue(fixture.events.isEmpty())
        val (x, y) = fixture.draws.single()
        assertEquals(30f + remote.value1 * 239f / 65_535f, x, 0.001f)
        assertEquals(30f + remote.value2 * 179f / 65_535f, y, 0.001f)
        fixture.controller.syncPointerPosition()
        assertEquals(remote, fixture.events.single())
    }

    @Test
    fun customTrackpadCanStartInLetterboxButDirectTouchCannot() = withController { fixture ->
        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 12f to 120f))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 25f to 120f))
        assertTrue(fixture.send(MotionEvent.ACTION_CANCEL, 25f to 120f))
        assertEquals(InputType.MOUSE_MOVE, fixture.events.single().type)
        fixture.events.clear()
        fixture.controller.setDirectInput(true)

        assertFalse(fixture.send(MotionEvent.ACTION_DOWN, 12f to 120f))
        assertFalse(fixture.send(MotionEvent.ACTION_UP, 12f to 120f))
        assertTrue(fixture.events.isEmpty())
    }

    @Test
    fun freePanMovesTheFittedDesktopAndOnlyRealTapsSendInput() = withController { fixture ->
        fun swipe() {
            assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 150f to 120f))
            assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 700f to 120f))
            assertTrue(fixture.send(MotionEvent.ACTION_UP, 700f to 120f))
        }

        fixture.controller.setDirectInput(true)
        swipe()
        assertEquals(0f, fixture.content.translationX, 0f)
        assertTrue(fixture.events.isEmpty())

        fixture.controller.setDirectInput(true, freePan = true)
        fixture.draws.clear()
        swipe()
        val margin = (48f * fixture.content.resources.displayMetrics.density).coerceAtMost(240f)
        val translation = (301f + 240f) / 2f - margin
        assertEquals(translation, fixture.content.translationX, 0.001f)
        assertEquals(1f, fixture.content.scaleX, 0f)
        assertEquals(149.5f + translation, fixture.draws.last().first, 0.01f)
        assertTrue(fixture.events.isEmpty())

        // The shifted desktop owns its visible pixels, but the new black area is not clickable.
        assertFalse(fixture.send(MotionEvent.ACTION_DOWN, 12f to 120f))
        assertFalse(fixture.send(MotionEvent.ACTION_UP, 12f to 120f))
        assertTrue(fixture.events.isEmpty())
        val videoLeft = 30f + translation
        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, videoLeft to 30f))
        assertTrue(fixture.send(MotionEvent.ACTION_UP, videoLeft to 30f))
        val move = fixture.events.single { it.type == InputType.MOUSE_MOVE }
        assertEquals(0, move.value1)
        assertEquals(0, move.value2)
        assertEquals(listOf(InputType.MOUSE_MOVE, InputType.MOUSE_LEFT, InputType.MOUSE_LEFT),
            fixture.events.map { it.type })

        fixture.events.clear()
        fixture.draws.clear()
        fixture.controller.setDirectInput(true, freePan = false)
        assertEquals(0f, fixture.content.translationX, 0f)
        assertEquals(30f to 30f, fixture.draws.single())
        assertTrue(fixture.events.isEmpty())
    }

    @Test
    fun aSecondFingerRestoresThePreGestureOffsetAndTrackpadStillScrollsAtFit() = withController { fixture ->
        fixture.controller.setDirectInput(true, freePan = true)
        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 120f to 100f))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 180f to 100f))
        assertEquals(60f, fixture.content.translationX, 0.001f)
        assertTrue(fixture.send(secondFingerDown, 180f to 100f, 220f to 100f))
        assertEquals(0f, fixture.content.translationX, 0f)
        assertTrue(fixture.send(MotionEvent.ACTION_CANCEL, 180f to 100f, 220f to 100f))
        assertTrue(fixture.events.isEmpty())

        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 120f to 100f))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 180f to 100f))
        assertTrue(fixture.send(MotionEvent.ACTION_UP, 180f to 100f))
        assertEquals(60f, fixture.content.translationX, 0.001f)
        fixture.controller.setDirectInput(false, freePan = true)
        assertEquals(0f, fixture.content.translationX, 0f)
        assertTrue(fixture.events.isEmpty())

        assertTrue(fixture.send(MotionEvent.ACTION_DOWN, 110f to 80f))
        assertTrue(fixture.send(secondFingerDown, 110f to 80f, 190f to 80f))
        assertTrue(fixture.send(MotionEvent.ACTION_MOVE, 110f to 150f, 190f to 150f))
        assertTrue(fixture.send(MotionEvent.ACTION_CANCEL, 110f to 150f, 190f to 150f))
        assertEquals(0f, fixture.content.translationY, 0f)
        assertEquals(InputType.MOUSE_WHEEL, fixture.events.single().type)
    }

    private fun withController(action: (Fixture) -> Unit) {
        val fixture = Fixture()
        try {
            action(fixture)
        } finally {
            fixture.controller.dispose()
        }
    }

    private class Fixture {
        val events = mutableListOf<RemoteInputEvent>()
        val draws = mutableListOf<Pair<Float, Float>>()
        private val app = RuntimeEnvironment.getApplication()
        private val input = View(app).apply { layout(0, 0, 301, 240) }
        val content = View(app).apply { layout(30, 30, 270, 210) }
        val controller = RemoteTouchController(input, content, { events.add(it) }) { x, y -> draws += x to y }
        private var down = 0L

        fun send(action: Int, vararg points: Pair<Float, Float>): Boolean {
            val now = SystemClock.uptimeMillis()
            if (action == MotionEvent.ACTION_DOWN) down = now
            val props = Array(points.size) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(points.size) { index ->
                MotionEvent.PointerCoords().apply {
                    x = points[index].first
                    y = points[index].second
                    pressure = 1f
                    size = 1f
                }
            }
            val event = MotionEvent.obtain(down, now, action, points.size, props, coords,
                0, 0, 1f, 1f, 0, 0, 0, 0)
            return try {
                controller.onTouch(input, event)
            } finally {
                event.recycle()
            }
        }
    }

    private companion object {
        val secondFingerDown = MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
    }
}
