package top.ozaoza.remoe.settings

import android.app.AlertDialog
import android.content.Context
import android.content.pm.ActivityInfo
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import androidx.core.content.edit

internal enum class RemoteOrientation(val label: String, val requested: Int) {
    AT_CONNECT("连接时锁定", ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT),
    AUTO("自动旋转", ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR),
    LANDSCAPE("横屏", ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE),
    PORTRAIT("竖屏", ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT),
}

internal data class RemoteControlSettings(
    val direct: Boolean = true,
    val scrollStep: Int = 3,
    val classicTrackpad: Boolean = false,
    val orientation: RemoteOrientation = RemoteOrientation.AT_CONNECT,
    val cursorPercent: Int = 100,
    val freePan: Boolean = false,
    val mirroredText: Boolean = true,
    val showVirtualCursor: Boolean = true,
    val virtualCursorFollowsSystem: Boolean = false,
) {
    fun save(context: Context) {
        context.getSharedPreferences("remote_input", Context.MODE_PRIVATE).edit {
            putBoolean("direct_touch", direct)
            putInt("scroll_step", scrollStep)
            putBoolean("classic_trackpad", classicTrackpad)
            putString("orientation", orientation.name)
            putInt("cursor_percent", cursorPercent)
            putBoolean("free_pan", freePan)
            putBoolean("mirrored_text", mirroredText)
            putBoolean("show_virtual_cursor", showVirtualCursor)
            putBoolean("virtual_cursor_follows_system", virtualCursorFollowsSystem)
        }
    }

    companion object {
        fun load(context: Context): RemoteControlSettings {
            val saved = context.getSharedPreferences("remote_input", Context.MODE_PRIVATE)
            val previous = context.getSharedPreferences("gesture_settings", Context.MODE_PRIVATE)
            val video = context.getSharedPreferences("video_connection_settings", Context.MODE_PRIVATE)
            return RemoteControlSettings(
                direct = saved.getBoolean("direct_touch", previous.getBoolean("direct_input", true)),
                scrollStep = saved.getInt("scroll_step", previous.getInt("scroll_step", 3)).coerceIn(1, 12),
                classicTrackpad = saved.getBoolean("classic_trackpad", false),
                orientation = RemoteOrientation.entries.firstOrNull {
                    it.name == saved.getString("orientation", null)
                } ?: RemoteOrientation.AT_CONNECT,
                cursorPercent = saved.getInt("cursor_percent",
                    video.getInt("virtual_cursor_scale_percent", 100),
                ).coerceIn(50, 200),
                freePan = saved.getBoolean("free_pan", false),
                mirroredText = saved.getBoolean("mirrored_text", true),
                showVirtualCursor = saved.getBoolean("show_virtual_cursor", video.getBoolean("show_virtual_cursor", true)),
                virtualCursorFollowsSystem = saved.getBoolean(
                    "virtual_cursor_follows_system", video.getBoolean("virtual_cursor_follows_system", false),
                ),
            )
        }
    }
}

internal fun showControlSettings(
    context: Context,
    current: RemoteControlSettings,
    onSave: (RemoteControlSettings) -> Unit,
) {
    val gap = (16 * context.resources.displayMetrics.density).toInt()
    val body = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(gap, 0, gap, gap)
    }
    fun label(value: String) = TextView(context).apply {
        text = value
        setPadding(0, gap / 2, 0, 0)
        body.addView(this)
    }
    fun slider(minimum: Int, maximum: Int, initial: Int, format: (Int) -> String): SeekBar {
        val readout = label(format(initial))
        return SeekBar(context).apply {
            min = minimum
            max = maximum
            progress = initial
            contentDescription = readout.text
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                    readout.text = format(value)
                    bar.contentDescription = readout.text
                }
                override fun onStartTrackingTouch(bar: SeekBar) = Unit
                override fun onStopTrackingTouch(bar: SeekBar) = Unit
            })
            body.addView(this)
        }
    }
    val direct = CheckBox(context).apply {
        text = "直触模式"
        isChecked = current.direct
        body.addView(this)
    }
    label("直触：轻点定位，单指移画面，双指同向滚动。关闭后用触控板相对移动指针。")
    val classic = CheckBox(context).apply {
        text = "触控板使用经典双击拖拽"
        isChecked = current.classicTrackpad
        body.addView(this)
    }
    label("默认长按松开右击，长按后移动拖拽。双指捏合缩放，选择「适应窗口」复位。")
    val freePan = CheckBox(context).apply {
        text = "直触可自由平移画面"
        isChecked = current.freePan
        body.addView(this)
    }
    label("缩小或适应窗口时也能拖动画面，始终保留可拖回的可见部分。")
    val wheel = slider(1, 12, current.scrollStep) { "滚轮速度  $it / 12" }
    val cursor = slider(50, 200, current.cursorPercent) { "指针大小  $it%" }
    val virtualCursor = CheckBox(context).apply {
        text = "显示虚拟鼠标光标"
        isChecked = current.showVirtualCursor
        body.addView(this)
    }
    val followHost = CheckBox(context).apply {
        text = "虚拟光标空闲时跟随主机光标"
        isChecked = current.virtualCursorFollowsSystem
        isEnabled = current.showVirtualCursor
        body.addView(this)
    }
    virtualCursor.setOnCheckedChangeListener { _, checked -> followHost.isEnabled = checked }
    label("关闭虚拟光标后，仅显示主机上报或画面自带的光标。跟随主机时，操作中仍以手指为准。")
    label("远程画面方向（不改变电脑显示设置）")
    val directions = RadioGroup(context).apply {
        orientation = RadioGroup.VERTICAL
        RemoteOrientation.entries.forEach { option ->
            val item = RadioButton(context).apply {
                id = android.view.View.generateViewId()
                text = option.label
                tag = option
            }
            addView(item)
            if (option == current.orientation) check(item.id)
        }
        body.addView(this)
    }
    label("连接时锁定：连接那一刻按握持方向选横屏或竖屏；自动旋转：持续跟随设备。")
    val mirror = CheckBox(context).apply {
        text = "键盘使用中文镜像差分"
        isChecked = current.mirroredText
        body.addView(this)
    }
    label("保留当前输入的镜像，支持中文组字和替换。关闭后仅发送批次提交；旧主机自动使用批次提交。")
    AlertDialog.Builder(context)
        .setTitle("远程控制设置")
        .setView(ScrollView(context).apply { addView(body) })
        .setNegativeButton("取消", null)
        .setNeutralButton("恢复推荐", null)
        .setPositiveButton("应用") { _, _ ->
            val direction = directions.findViewById<RadioButton>(directions.checkedRadioButtonId)
            onSave(RemoteControlSettings(
                direct = direct.isChecked,
                scrollStep = wheel.progress,
                classicTrackpad = classic.isChecked,
                orientation = direction.tag as RemoteOrientation,
                cursorPercent = cursor.progress,
                freePan = freePan.isChecked,
                mirroredText = mirror.isChecked,
                showVirtualCursor = virtualCursor.isChecked,
                virtualCursorFollowsSystem = followHost.isChecked,
            ))
        }
        .show().apply {
            getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                direct.isChecked = true
                classic.isChecked = false
                freePan.isChecked = false
                mirror.isChecked = true
                wheel.progress = 3
                cursor.progress = 100
                virtualCursor.isChecked = true
                followHost.isChecked = false
                directions.check(directions.getChildAt(0).id)
            }
        }
}
