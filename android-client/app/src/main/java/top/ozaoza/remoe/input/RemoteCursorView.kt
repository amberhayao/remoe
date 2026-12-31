package top.ozaoza.remoe.input

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.view.View

/** High-contrast mouse cursor with a larger touch-screen-friendly footprint. */
class RemoteCursorView(context: Context) : View(context) {
    private val cursor = Path()
    private val density = resources.displayMetrics.density
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        style = Paint.Style.FILL
    }
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.BLACK
        style = Paint.Style.STROKE
        strokeWidth = density * 2.5f
        strokeJoin = Paint.Join.ROUND
    }

    init {
        isClickable = false
        isFocusable = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val scaleX = width / BASE_WIDTH
        val scaleY = height / BASE_HEIGHT
        // ★ 0.7.33: 线宽跟着尺寸走。这个 View 的**大小**由 layoutParams 决定（见
        //   MainActivity 里的光标大小比例），路径已经按 width/height 缩放，但描边原来写死
        //   成 density*2.5 —— 于是把光标放大到 200% 之后，轮廓还是原来那么细，看起来像
        //   一个"变大了但变糊了"的光标。按同一个比例缩放，形状才整体成立。
        strokePaint.strokeWidth = density * 2.5f * minOf(scaleX, scaleY)
        cursor.reset()
        cursor.moveTo(3f * scaleX, 2f * scaleY)
        cursor.lineTo(3f * scaleX, 38f * scaleY)
        cursor.lineTo(12f * scaleX, 29f * scaleY)
        cursor.lineTo(20f * scaleX, 49f * scaleY)
        cursor.lineTo(28f * scaleX, 45f * scaleY)
        cursor.lineTo(20f * scaleX, 27f * scaleY)
        cursor.lineTo(34f * scaleX, 27f * scaleY)
        cursor.close()
        canvas.drawPath(cursor, fillPaint)
        canvas.drawPath(cursor, strokePaint)
    }

    companion object {
        /** 设计尺寸（dp）。MainActivity 按"虚拟光标大小"比例缩放这两个值（见 applyRemoteCursorSize）。 */
        const val BASE_WIDTH = 38f
        const val BASE_HEIGHT = 52f
    }
}
