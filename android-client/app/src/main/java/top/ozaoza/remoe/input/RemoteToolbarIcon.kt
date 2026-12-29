package top.ozaoza.remoe.input

import android.graphics.Canvas
import android.graphics.ColorFilter
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PixelFormat
import android.graphics.drawable.Drawable

/** The order of the compact toolbar; the text toolbar keeps the caller’s order. */
enum class ToolbarIcon {
    PERFORMANCE, CONTROLS, SCREEN_KEYBOARD, SHORTCUTS, TOUCH, ROTATE, FIT, DISPLAY,
    KEYBOARD, CLIPBOARD, SETTINGS, DISCONNECT,
}

internal class RemoteToolbarIcon(private val icon: ToolbarIcon, color: Int) : Drawable() {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        this.color = color
        style = Paint.Style.STROKE
        strokeWidth = 1.7f
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    private val path = Path()

    override fun draw(canvas: Canvas) {
        val saved = canvas.save()
        canvas.translate(bounds.left.toFloat(), bounds.top.toFloat())
        canvas.scale(bounds.width() / 24f, bounds.height() / 24f)
        fun line(vararg points: Int) {
            path.rewind()
            path.moveTo(points[0].toFloat(), points[1].toFloat())
            for (i in 2 until points.size step 2) path.lineTo(points[i].toFloat(), points[i + 1].toFloat())
            canvas.drawPath(path, paint)
        }
        fun rect(l: Int, t: Int, r: Int, b: Int) =
            canvas.drawRoundRect(l.toFloat(), t.toFloat(), r.toFloat(), b.toFloat(), 1.5f, 1.5f, paint)
        when (icon) {
            ToolbarIcon.PERFORMANCE -> {
                line(3, 4, 3, 21, 21, 21)
                line(6, 16, 10, 10, 14, 13, 21, 5)
            }
            ToolbarIcon.CONTROLS -> {
                line(4, 6, 10, 6); line(14, 6, 20, 6); line(10, 3, 10, 9)
                line(4, 12, 14, 12); line(18, 12, 20, 12); line(14, 9, 14, 15)
                line(4, 18, 7, 18); line(11, 18, 20, 18); line(7, 15, 7, 21)
            }
            ToolbarIcon.SCREEN_KEYBOARD -> {
                rect(2, 5, 22, 19)
                for (y in 9..12 step 3) for (x in 6..18 step 4) canvas.drawPoint(x.toFloat(), y.toFloat(), paint)
                line(8, 15, 16, 15)
            }
            ToolbarIcon.SHORTCUTS -> line(13, 2, 5, 14, 11, 14, 10, 22, 19, 10, 13, 10, 13, 2)
            ToolbarIcon.TOUCH -> {
                line(8, 13, 8, 5, 10, 3, 12, 5, 12, 11, 15, 10, 19, 12, 18, 19,
                    16, 21, 10, 21, 5, 15, 5, 13, 8, 13)
            }
            ToolbarIcon.ROTATE -> {
                canvas.drawArc(4f, 5f, 20f, 21f, -75f, 290f, false, paint)
                line(6, 3, 14, 5, 10, 11)
            }
            ToolbarIcon.FIT -> {
                line(9, 3, 3, 3, 3, 9); line(15, 3, 21, 3, 21, 9)
                line(3, 15, 3, 21, 9, 21); line(21, 15, 21, 21, 15, 21)
                rect(7, 8, 17, 16)
            }
            ToolbarIcon.DISPLAY -> {
                rect(2, 4, 22, 17); line(12, 17, 12, 21); line(7, 21, 17, 21)
            }
            ToolbarIcon.KEYBOARD -> {
                line(3, 4, 21, 4); line(8, 20, 16, 20); line(12, 4, 12, 20)
                line(3, 4, 3, 7); line(21, 4, 21, 7)
            }
            ToolbarIcon.CLIPBOARD -> {
                rect(5, 5, 19, 22); rect(9, 2, 15, 7)
                line(8, 12, 16, 12); line(8, 16, 16, 16)
            }
            ToolbarIcon.SETTINGS -> {
                line(9, 3, 15, 3, 16, 6, 20, 7, 22, 12, 19, 15, 19, 18, 15, 21,
                    12, 19, 9, 21, 5, 18, 5, 15, 2, 12, 4, 7, 8, 6, 9, 3)
                canvas.drawCircle(12f, 12f, 3f, paint)
            }
            ToolbarIcon.DISCONNECT -> {
                line(11, 4, 4, 4, 4, 20, 11, 20)
                line(9, 12, 22, 12); line(17, 7, 22, 12, 17, 17)
            }
        }
        canvas.restoreToCount(saved)
    }

    override fun setAlpha(alpha: Int) { paint.alpha = alpha; invalidateSelf() }
    override fun setColorFilter(colorFilter: ColorFilter?) { paint.colorFilter = colorFilter; invalidateSelf() }
    @Suppress("OVERRIDE_DEPRECATION")
    override fun getOpacity(): Int = PixelFormat.TRANSLUCENT
}
