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
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import top.ozaoza.remoe.protocol.RemoteInputEvent

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteViewportLayoutTest {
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

    private fun withViewport(inputFirst: Boolean = false, test: (Viewport) -> Unit) {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().visible()
        val viewport = Viewport(activity.get(), inputFirst)
        try {
            viewport.relayout(width = 300, contentWidth = 240)
            viewport.zoomAndPan()
            viewport.assertViewport(width = 300, translationX = 90f)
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
            val downTime = SystemClock.uptimeMillis()
            var eventTime = downTime
            fun dispatch(action: Int, vararg points: Pair<Float, Float>) {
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
                    assertTrue(controller.onTouch(input, event))
                } finally {
                    event.recycle()
                }
            }
            dispatch(MotionEvent.ACTION_DOWN, first)
            dispatch(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), first, second)
            dispatch(MotionEvent.ACTION_MOVE, movedFirst, movedSecond)
            dispatch(MotionEvent.ACTION_CANCEL, movedFirst, movedSecond)
        }
    }
}
