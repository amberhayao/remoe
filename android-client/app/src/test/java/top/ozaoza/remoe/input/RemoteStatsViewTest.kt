package top.ozaoza.remoe.input

import android.content.Context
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
    fun extraReadoutsAreOptInAndNeverReuseMissingValues() {
        val app = RuntimeEnvironment.getApplication()
        val overlay = RemoteStatsView(app)
        val stats = RtcPerformanceStats(codec = "video/AV1", decodeMs = 0.625)
        val details = RemoteStatsView.Details(
            desktopSize = 2560 to 1440,
            videoSize = 1920 to 1080,
            viewport = ViewportTransform.Snapshot(ViewportTransform.Geometry(900, 506, 900, 640), 2f, 0f, 0f),
            orientation = "横屏",
            pointer = RemoteTouchController.PointerSnapshot(123, 456, 43, 56),
        )
        overlay.render(stats, details)
        assertEquals(5, overlay.text.lines().size)

        app.getSharedPreferences("remote_stats", Context.MODE_PRIVATE).edit().apply {
            (5..9).forEach { putBoolean("field_$it", true) }
        }.apply()
        overlay.render(stats, details)
        assertEquals(listOf(
            "编码格式   video/AV1", "解码耗时   0.63 ms", "桌面 2560×1440   视频 1920×1080   窗口 900×640",
            "缩放 2.00×   横屏", "指针 123, 456 → 窗口 43, 56",
        ), overlay.text.lines().takeLast(5))

        overlay.render(RtcPerformanceStats(), RemoteStatsView.Details(videoSize = 1280 to 720))
        assertEquals(listOf(
            "编码格式   —", "解码耗时   —", "桌面 —   视频 1280×720   窗口 —",
            "缩放 —   —", "指针 — → 窗口 —",
        ), overlay.text.lines().takeLast(5))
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

    @Test
    @Config(qualifiers = "mdpi")
    fun releaseNearEdgesSnapsInsideMarginsAndPersistsAcrossRotation() {
        val panel = layoutWithMargins(420, 750)
        touch(panel, MotionEvent.ACTION_DOWN, 5f, 5f)
        touch(panel, MotionEvent.ACTION_MOVE, 27f, 614f)
        assertEquals(34f, panel.x, 0.01f)
        assertEquals(621f, panel.y, 0.01f)
        touch(panel, MotionEvent.ACTION_UP, 27f, 614f)
        assertEquals(12f, panel.x, 0.01f)
        assertEquals(648f, panel.y, 0.01f)
        val rotated = layoutWithMargins(750, 420)
        assertEquals(12f, rotated.x, 0.01f)
        assertEquals(318f, rotated.y, 0.01f)
    }

    @Test
    @Config(qualifiers = "mdpi")
    fun releaseAwayFromEdgesPreservesPositionAndCancelRestoresIt() {
        val panel = layoutWithMargins(420, 750)
        touch(panel, MotionEvent.ACTION_DOWN, 5f, 5f)
        touch(panel, MotionEvent.ACTION_MOVE, 49f, 235f)
        touch(panel, MotionEvent.ACTION_UP, 49f, 235f)
        assertEquals(56f, panel.x, 0.01f) // Exactly at the threshold is not near the edge.
        assertEquals(242f, panel.y, 0.01f)

        touch(panel, MotionEvent.ACTION_DOWN, 5f, 5f)
        touch(panel, MotionEvent.ACTION_MOVE, 1000f, 1000f)
        touch(panel, MotionEvent.ACTION_CANCEL, 1000f, 1000f)
        assertEquals(56f, panel.x, 0.01f)
        assertEquals(242f, panel.y, 0.01f)

        val recreated = layoutWithMargins(420, 750)
        assertEquals(56f, recreated.x, 0.01f)
        assertEquals(242f, recreated.y, 0.01f)
    }

    private fun layoutWithMargins(width: Int, height: Int): RemoteStatsView {
        val app = RuntimeEnvironment.getApplication()
        val root = FrameLayout(app)
        val overlay = RemoteStatsView(app)
        root.addView(overlay, FrameLayout.LayoutParams(160, 90).apply { setMargins(12, 12, 12, 12) })
        root.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY))
        root.layout(0, 0, width, height)
        return overlay
    }

    private fun touch(panel: RemoteStatsView, kind: Int, x: Float, y: Float) {
        val event = MotionEvent.obtain(1, 2, kind, x, y, 0)
        try { assertTrue(panel.dispatchTouchEvent(event)) } finally { event.recycle() }
    }
}
