package top.ozaoza.remoe.settings

import android.app.AlertDialog
import android.content.Context
import android.text.InputType
import android.view.View
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import androidx.core.content.edit
import top.ozaoza.remoe.R

internal class SessionConnectionSettingsView(private val context: Context) {
    private val prefs = context.getSharedPreferences("session_connection", Context.MODE_PRIVATE)

    fun load(): SessionConnectionSettings = SessionConnectionSettings(
        smartSuspend = prefs.getBoolean("smart_suspend", true),
        suspendSeconds = prefs.getInt("suspend_seconds", SessionConnectionSettings.DEFAULT_SUSPEND_SECONDS)
            .coerceIn(SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS),
        recoverUnexpectedLoss = prefs.getBoolean("recover_unexpected_loss", true),
    )

    fun attach(button: Button) {
        button.setText(R.string.session_connection_settings)
        button.setOnClickListener { show() }
    }

    private fun show() {
        val settings = load()
        val smart = RadioButton(context).apply {
            id = View.generateViewId()
            setText(R.string.session_smart_suspend)
        }
        val continuous = RadioButton(context).apply {
            id = View.generateViewId()
            setText(R.string.session_continuous)
        }
        val delay = EditText(context).apply {
            id = View.generateViewId()
            inputType = InputType.TYPE_CLASS_NUMBER
            setSingleLine(true)
            setText(settings.suspendSeconds.toString())
            isEnabled = settings.smartSuspend
        }
        val mode = RadioGroup(context).apply {
            addView(smart)
            addView(continuous)
            check(if (settings.smartSuspend) smart.id else continuous.id)
            setOnCheckedChangeListener { _, id -> delay.isEnabled = id == smart.id }
        }
        val auto = CheckBox(context).apply {
            setText(R.string.session_recover_unexpected_loss)
            isChecked = settings.recoverUnexpectedLoss
        }
        val pad = (24 * context.resources.displayMetrics.density).toInt()
        val content = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad / 2, pad, 0)
            addView(mode)
            addView(TextView(context).apply {
                setText(R.string.session_suspend_seconds)
                labelFor = delay.id
            })
            addView(delay)
            addView(auto)
            addView(TextView(context).apply { setText(R.string.session_recovery_description) })
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle(R.string.session_connection_settings)
            .setView(content)
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton(android.R.string.ok, null)
            .show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val seconds = delay.text.toString().toIntOrNull()
            if (smart.isChecked && (seconds == null ||
                    seconds !in SessionConnectionSettings.MIN_SECONDS..SessionConnectionSettings.MAX_SECONDS)) {
                delay.error = context.getString(R.string.session_suspend_seconds_invalid)
                return@setOnClickListener
            }
            prefs.edit {
                putBoolean("smart_suspend", smart.isChecked)
                putInt("suspend_seconds", if (smart.isChecked) seconds!! else settings.suspendSeconds)
                putBoolean("recover_unexpected_loss", auto.isChecked)
            }
            dialog.dismiss()
        }
    }
}
