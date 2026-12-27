package top.ozaoza.remoe.input

import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import top.ozaoza.remoe.rtc.RtcPerformanceStats

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RemoteStatsViewTest {
    @Test
    fun noHostSampleIsNotZeroAndOldValuesAreNotReused() {
        val overlay = RemoteStatsView(RuntimeEnvironment.getApplication())
        overlay.render(RtcPerformanceStats(hostEncodeMs = 2.125))
        assertTrue(overlay.text.endsWith("2.13 ms"))
        overlay.render(RtcPerformanceStats())
        assertTrue(overlay.text.endsWith("—"))
    }

    @Test
    fun draggingToTheCornerPersistsAcrossRecreationAndRotation() {
        val app = RuntimeEnvironment.getApplication()
        fun layout(width: Int, height: Int): RemoteStatsView {
            val root = FrameLayout(app)
            val overlay = RemoteStatsView(app)
            root.addView(overlay, FrameLayout.LayoutParams(160, 90))
            root.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY))
            root.layout(0, 0, width, height)
            return overlay
        }
        val panel = layout(420, 750)
        fun touch(kind: Int, coordinate: Float) {
            val event = MotionEvent.obtain(1, 2, kind, coordinate, coordinate, 0)
            try { assertTrue(panel.dispatchTouchEvent(event)) } finally { event.recycle() }
        }
        touch(MotionEvent.ACTION_DOWN, 5f)
        touch(MotionEvent.ACTION_MOVE, 1000f)
        touch(MotionEvent.ACTION_UP, 1000f)
        assertEquals(260f, panel.x, 0.01f)
        assertEquals(660f, panel.y, 0.01f)
        val rotated = layout(750, 420)
        assertEquals(590f, rotated.x, 0.01f)
        assertEquals(330f, rotated.y, 0.01f)
    }
}
