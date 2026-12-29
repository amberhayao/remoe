package top.ozaoza.remoe.settings

import android.app.AlertDialog
import android.content.Context
import android.text.InputType
import android.view.View
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import top.ozaoza.remoe.R

internal class SessionConnectionSettingsView(
    private val context: Context,
    private val store: SessionConnectionSettingsStore,
) {
    fun show() {
        val settings = store.load()
        val smart = RadioButton(context).apply {
            id = View.generateViewId()
            text = "智能后台挂起"
        }
        val continuous = RadioButton(context).apply {
            id = View.generateViewId()
            text = "后台保持连接"
        }
        val delay = EditText(context).apply {
            id = View.generateViewId()
            inputType = InputType.TYPE_CLASS_NUMBER
            setSingleLine(true)
            setText(context.getString(R.string.background_suspend_seconds, settings.suspendSeconds))
            isEnabled = settings.smartSuspend
        }
        val mode = RadioGroup(context).apply {
            addView(smart)
            addView(continuous)
            check(if (settings.smartSuspend) smart.id else continuous.id)
            setOnCheckedChangeListener { _, id -> delay.isEnabled = id == smart.id }
        }
        val auto = CheckBox(context).apply {
            text = "意外断线后自动恢复"
            isChecked = settings.recoverUnexpectedLoss
        }
        val pad = (24 * context.resources.displayMetrics.density).toInt()
        val content = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad / 2, pad, 0)
            addView(mode)
            addView(TextView(context).apply {
                text = context.getString(R.string.background_suspend_range,
                    SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS)
                labelFor = delay.id
            })
            addView(delay)
            addView(auto)
            addView(TextView(context).apply {
                text = "智能挂起后回到前台仍会自动恢复。自动恢复不会接管其他连接。"
            })
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle("连接与后台设置")
            .setView(content)
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton(android.R.string.ok, null)
            .show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val seconds = delay.text.toString().toIntOrNull()
            if (smart.isChecked && (seconds == null ||
                    seconds !in SessionConnectionSettings.MIN_SECONDS..SessionConnectionSettings.MAX_SECONDS)) {
                delay.error = context.getString(R.string.background_suspend_error,
                    SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS)
                return@setOnClickListener
            }
            store.save(SessionConnectionSettings(
                smartSuspend = smart.isChecked,
                suspendSeconds = if (smart.isChecked) checkNotNull(seconds) else settings.suspendSeconds,
                recoverUnexpectedLoss = auto.isChecked,
            ))
            dialog.dismiss()
        }
    }
}
