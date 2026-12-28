package top.ozaoza.remoe.input

import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.view.MotionEvent
import android.view.ViewConfiguration
import android.view.ViewGroup
import androidx.appcompat.widget.AppCompatTextView
import androidx.core.content.edit
import top.ozaoza.remoe.rtc.RtcPerformanceStats
import java.util.Locale
import kotlin.math.hypot

/** Persist fractions of the available travel, not screen pixels, across rotation and IME changes. */
internal class RemoteStatsView(context: Context) : AppCompatTextView(context) {
    private val prefs = context.getSharedPreferences("remote_stats", Context.MODE_PRIVATE)
    private val fields = arrayOf("解码帧率", "接收码率", "实际网速", "丢帧事件", "主机编码耗时")
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private var horizontal = prefs.getFloat("x", 0f).coerceIn(0f, 1f)
    private var vertical = prefs.getFloat("y", 0f).coerceIn(0f, 1f)
    private var startX = 0f
    private var startY = 0f
    private var startTranslationX = 0f
    private var startTranslationY = 0f
    private var moving = false
    private var last = RtcPerformanceStats()

    init {
        typeface = Typeface.MONOSPACE
        setTextColor(Color.WHITE)
        textSize = prefs.getInt("sp", 13).coerceIn(10, 20).toFloat()
        val padding = (10 * resources.displayMetrics.density).toInt()
        setPadding(padding, padding, padding, padding)
        setBackgroundColor(Color.argb(210, 8, 11, 16))
        setOnClickListener { showSettings() }
    }

    fun render(stats: RtcPerformanceStats) {
        last = stats
        val values = listOf(
            String.format(Locale.US, "解码 FPS   %.1f", stats.fps),
            String.format(Locale.US, "接收码率   %.1f Mbps", stats.bitrateMbps),
            String.format(Locale.US, "实际网速   %.1f KB/s", stats.dataRateKBps),
            "丢帧事件   ${stats.lossEvents}",
            stats.hostEncodeMs?.let { String.format(Locale.US, "主机编码   %.2f ms", it) } ?: "主机编码   —",
        )
        text = values.filterIndexed { index, _ -> prefs.getBoolean("field_$index", true) }.joinToString("\n")
    }

    fun showSettings() {
        val choices = BooleanArray(fields.size) { prefs.getBoolean("field_$it", true) }
        val dialog = AlertDialog.Builder(context)
            .setTitle("性能面板 · 点按设置，拖动定位")
            .setMultiChoiceItems(fields, choices) { _, index, checked -> choices[index] = checked }
            .setNegativeButton("取消", null)
            .setNeutralButton("字号", null)
            .setPositiveButton("应用", null)
            .show()
        var size = prefs.getInt("sp", 13)
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).apply {
            text = "字号 $size"
            setOnClickListener {
                size = when (size) { 13 -> 16; 16 -> 19; 19 -> 10; else -> 13 }
                text = "字号 $size"
            }
        }
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            if (choices.none { it }) {
                dialog.setTitle("请至少选择一项指标")
                return@setOnClickListener
            }
            prefs.edit {
                choices.forEachIndexed { index, enabled -> putBoolean("field_$index", enabled) }
                putInt("sp", size)
            }
            textSize = size.toFloat()
            render(last)
            dialog.dismiss()
        }
    }

    fun place() {
        if (parent == null || width == 0 || height == 0) return
        translationX = travelX() * horizontal
        translationY = travelY() * vertical
    }

    private fun travelX(): Float {
        val root = parent as ViewGroup
        val margins = layoutParams as ViewGroup.MarginLayoutParams
        return (root.width - root.paddingRight - margins.rightMargin - right).coerceAtLeast(0).toFloat()
    }

    private fun travelY(): Float {
        val root = parent as ViewGroup
        val margins = layoutParams as ViewGroup.MarginLayoutParams
        return (root.height - root.paddingBottom - margins.bottomMargin - bottom).coerceAtLeast(0).toFloat()
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        super.onLayout(changed, left, top, right, bottom)
        place()
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                moving = false
                startX = event.rawX
                startY = event.rawY
                startTranslationX = translationX
                startTranslationY = translationY
            }
            MotionEvent.ACTION_MOVE -> {
                val dx = event.rawX - startX
                val dy = event.rawY - startY
                if (hypot(dx, dy) > slop) moving = true
                if (moving) {
                    translationX = (startTranslationX + dx).coerceIn(0f, travelX())
                    translationY = (startTranslationY + dy).coerceIn(0f, travelY())
                }
            }
            MotionEvent.ACTION_UP -> if (moving) {
                settleAndSavePosition()
            } else {
                performClick()
            }
            MotionEvent.ACTION_CANCEL -> place()
        }
        return true
    }

    private fun settleAndSavePosition() {
        val root = parent as ViewGroup
        val margins = layoutParams as ViewGroup.MarginLayoutParams
        val threshold = (SNAP_THRESHOLD_DP * resources.displayMetrics.density).toInt()
        val maxX = travelX()
        val maxY = travelY()
        if (maxX > 0) {
            translationX = snapOffset(translationX, maxX, left - root.paddingLeft, margins.rightMargin, threshold)
            horizontal = translationX / maxX
        }
        if (maxY > 0) {
            translationY = snapOffset(translationY, maxY, top - root.paddingTop, margins.bottomMargin, threshold)
            vertical = translationY / maxY
        }
        prefs.edit { putFloat("x", horizontal); putFloat("y", vertical) }
    }

    // Check distance to the edge, but snap to the legal endpoints (which already include the margins).
    private fun snapOffset(offset: Float, travel: Float, startInset: Int, endInset: Int, threshold: Int): Float =
        when {
            startInset + offset < threshold -> 0f
            endInset + travel - offset < threshold -> travel
            else -> offset
        }

    private companion object {
        const val SNAP_THRESHOLD_DP = 56
    }
}
