package top.ozaoza.remoe.input

import android.app.Activity
import android.app.Application
import android.os.Looper
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteViewportLayoutTest {
    @Test
    fun reconnectReplaysTheViewTransformAndRedrawsTheCursorWithoutRemoteInput() = withViewport { viewport ->
        val saved = viewport.controller.snapshotViewport()!!
        viewport.controller.fitViewport()
        viewport.assertFit()
        viewport.clearPointerDraws()
        viewport.controller.restoreViewportAfterLayout(saved)
        viewport.preDraw()
        viewport.assertViewport(width = 300, translationX = 90f)
    }

    @Test
    fun incompatibleReconnectLayoutConsumesTheSnapshotAndKeepsFit() = withViewport { viewport ->
        val saved = viewport.controller.snapshotViewport()!!
        viewport.controller.fitViewport()
        viewport.relayout(width = 440, contentWidth = 320)
        viewport.controller.restoreViewportAfterLayout(saved)
        viewport.preDraw()
        viewport.assertFit()
        viewport.relayout(width = 300, contentWidth = 240)
        viewport.assertFit()
        viewport.assertNoRemoteInput()
    }

    @Test
    fun relayoutCentersTheAxisThatNoLongerOverflows() = withViewport { viewport ->
        viewport.relayout(width = 520, contentWidth = 240)

        viewport.assertViewport(width = 520, translationX = 0f)
    }

    @Test
    fun inputLayoutBeforeContentDoesNotClipTheFinalOffset() = withViewport(inputFirst = true) { viewport ->
        // The old content is too narrow for the offset in the new input bounds.
        viewport.relayout(width = 440, contentWidth = 320)

        viewport.assertViewport(width = 440, translationX = 90f)
    }

    @Test
    fun contentLayoutBeforeInputDoesNotClipTheFinalOffset() = withViewport { viewport ->
        // The new content is too narrow for the offset in the old input bounds.
        viewport.relayout(width = 160, contentWidth = 180)

        viewport.assertViewport(width = 160, translationX = 90f)
    }

    @Test
    fun directTouchUsesTheActualLeftEdgeOfOddWidthLayout() = withViewport(zoomed = false) { viewport ->
        viewport.relayout(width = 301, contentWidth = 240)
        viewport.controller.setDirectInput(true)

        assertFalse(viewport.dispatch(MotionEvent.ACTION_DOWN, 29f to 30f))
        assertFalse(viewport.dispatch(MotionEvent.ACTION_UP, 29f to 30f))
        viewport.assertNoRemoteInput()

        assertTrue(viewport.dispatch(MotionEvent.ACTION_DOWN, 30f to 30f))
        assertTrue(viewport.dispatch(MotionEvent.ACTION_UP, 30f to 30f))
        viewport.assertClickAtTopLeft(30f, 30f)
    }

    @Test
    fun directTouchDoesNotClickAfterContentChangesDuringThePress() = withViewport(zoomed = false) { viewport ->
        viewport.controller.setDirectInput(true)
        assertTrue(viewport.dispatch(MotionEvent.ACTION_DOWN, 150f to 120f))
        viewport.relayout(width = 300, contentWidth = 200)
        viewport.dispatch(MotionEvent.ACTION_UP, 150f to 120f)

        viewport.assertNoRemoteInput()
    }

    @Test
    fun addingASecondFingerRestoresTheViewportBeforeTheSingleFingerPan() = withViewport { viewport ->
        viewport.controller.setDirectInput(true)
        assertTrue(viewport.dispatch(MotionEvent.ACTION_DOWN, 150f to 120f))
        assertTrue(viewport.dispatch(MotionEvent.ACTION_MOVE, 120f to 120f))
        assertTrue(viewport.dispatch(MotionEvent.ACTION_UP, 120f to 120f))
        viewport.assertViewport(width = 300, translationX = 60f)

        assertTrue(viewport.dispatch(MotionEvent.ACTION_DOWN, 120f to 120f))
        assertTrue(viewport.dispatch(MotionEvent.ACTION_MOVE, 200f to 120f))
        viewport.assertViewport(width = 300, translationX = 90f)
        assertTrue(viewport.dispatch(SECOND_POINTER_DOWN, 200f to 120f, 250f to 120f))
        assertTrue(viewport.dispatch(MotionEvent.ACTION_CANCEL, 200f to 120f, 250f to 120f))

        viewport.assertViewport(width = 300, translationX = 60f)
    }

    private fun withViewport(
        inputFirst: Boolean = false,
        zoomed: Boolean = true,
        test: (Viewport) -> Unit,
    ) {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().visible()
        val viewport = Viewport(activity.get(), inputFirst)
        try {
            viewport.relayout(width = 300, contentWidth = 240)
            if (zoomed) {
                viewport.zoomAndPan()
                viewport.assertViewport(width = 300, translationX = 90f)
            }
            viewport.clearPointerDraws()
            test(viewport)
        } finally {
            viewport.controller.dispose()
            activity.pause().stop().destroy()
        }
    }

    private class Viewport(activity: Activity, inputFirst: Boolean) {
        private val root = FrameLayout(activity)
        private val input = View(activity)
        private val content = View(activity)
        private val sent = mutableListOf<RemoteInputEvent>()
        private val pointerDraws = mutableListOf<Pair<Float, Float>>()
        val controller = RemoteTouchController(input, content, { sent.add(it) }) { x, y ->
            pointerDraws.add(x to y)
        }

        init {
            val matchParent = FrameLayout.LayoutParams.MATCH_PARENT
            input.layoutParams = FrameLayout.LayoutParams(matchParent, matchParent)
            content.layoutParams = FrameLayout.LayoutParams(240, 180, Gravity.CENTER)
            val layers = if (inputFirst) listOf(input, content) else listOf(content, input)
            layers.forEach { root.addView(it) }
            activity.setContentView(FrameLayout(activity).apply {
                addView(root, FrameLayout.LayoutParams(300, 240))
            })
        }

        fun relayout(width: Int, contentWidth: Int) {
            root.layoutParams = FrameLayout.LayoutParams(width, 240)
            content.layoutParams = FrameLayout.LayoutParams(contentWidth, 180, Gravity.CENTER)
            root.measure(
                View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(240, View.MeasureSpec.EXACTLY),
            )
            root.layout(0, 0, width, 240)
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals(width, input.width)
            assertEquals(contentWidth, content.width)
        }

        fun zoomAndPan() {
            gesture(120f to 120f, 180f to 120f, 90f to 120f, 210f to 120f)
            gesture(90f to 110f, 150f to 110f, 195f to 155f, 255f to 155f)
        }

        fun clearPointerDraws() = pointerDraws.clear()

        fun preDraw() { input.viewTreeObserver.dispatchOnPreDraw() }

        fun assertFit() {
            assertEquals(1f, content.scaleX, 0f)
            assertEquals(1f, content.scaleY, 0f)
            assertEquals(0f, content.translationX, 0f)
            assertEquals(0f, content.translationY, 0f)
        }

        fun assertViewport(width: Int, translationX: Float) {
            assertEquals(2f, content.scaleX, 0.01f)
            assertEquals(2f, content.scaleY, 0.01f)
            assertTrue("Expected the local pointer to be redrawn", pointerDraws.isNotEmpty())
            assertTrue("Layout and viewport gestures must not send remote input", sent.isEmpty())
            assertEquals(translationX, content.translationX, 0.01f)
            assertEquals(45f, content.translationY, 0.01f)
            val (x, y) = pointerDraws.last()
            assertEquals(width / 2f + translationX - 1f, x, 0.02f)
            assertEquals(120f + 45f - 1f, y, 0.02f)
        }

        private fun gesture(
            first: Pair<Float, Float>,
            second: Pair<Float, Float>,
            movedFirst: Pair<Float, Float>,
            movedSecond: Pair<Float, Float>,
        ) {
            assertTrue(dispatch(MotionEvent.ACTION_DOWN, first))
            assertTrue(dispatch(SECOND_POINTER_DOWN, first, second))
            assertTrue(dispatch(MotionEvent.ACTION_MOVE, movedFirst, movedSecond))
            assertTrue(dispatch(MotionEvent.ACTION_CANCEL, movedFirst, movedSecond))
        }

        fun assertNoRemoteInput() = assertTrue(sent.isEmpty())

        fun assertClickAtTopLeft(x: Float, y: Float) {
            assertEquals(
                listOf(
                    RemoteInputEvent(InputType.MOUSE_MOVE, value1 = 0, value2 = 0),
                    RemoteInputEvent(InputType.MOUSE_LEFT),
                    RemoteInputEvent(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
                ),
                sent,
            )
            val (pointerX, pointerY) = pointerDraws.last()
            assertEquals(x, pointerX, 0.01f)
            assertEquals(y, pointerY, 0.01f)
        }

        private var downTime = 0L
        private var eventTime = 0L

        fun dispatch(action: Int, vararg points: Pair<Float, Float>): Boolean {
            if (action == MotionEvent.ACTION_DOWN) {
                downTime = SystemClock.uptimeMillis()
                eventTime = downTime
            }
            val properties = Array(points.size) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coordinates = Array(points.size) { index ->
                MotionEvent.PointerCoords().apply {
                    x = points[index].first
                    y = points[index].second
                    pressure = 1f
                    size = 1f
                }
            }
            val event = MotionEvent.obtain(
                downTime, eventTime++, action, points.size, properties, coordinates,
                0, 0, 1f, 1f, 0, 0, android.view.InputDevice.SOURCE_TOUCHSCREEN, 0,
            )
            try {
                return controller.onTouch(input, event)
            } finally {
                event.recycle()
            }
        }
    }

    private companion object {
        val SECOND_POINTER_DOWN = MotionEvent.ACTION_POINTER_DOWN or
            (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
    }
}
