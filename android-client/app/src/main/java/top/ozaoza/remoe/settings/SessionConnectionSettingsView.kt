package top.ozaoza.remoe.settings

import android.app.AlertDialog
import android.content.Context
import android.text.InputType
import android.view.View
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.TextView
import androidx.core.content.edit
import top.ozaoza.remoe.R
import top.ozaoza.remoe.rtc.VideoCodecPreference

internal class SessionConnectionSettingsView(private val context: Context) {
    private val prefs = context.getSharedPreferences("session_connection", Context.MODE_PRIVATE)

    fun load(): SessionConnectionSettings = SessionConnectionSettings(
        smartSuspend = prefs.getBoolean("smart_suspend", true),
        suspendSeconds = prefs.getInt("suspend_seconds", SessionConnectionSettings.DEFAULT_SUSPEND_SECONDS)
            .coerceIn(SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS),
        recoverUnexpectedLoss = prefs.getBoolean("recover_unexpected_loss", true),
        videoCodecPreference = VideoCodecPreference.fromStored(prefs.getString("video_codec_preference", null)),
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
        val codecs = VideoCodecPreference.entries
        val codecLabels = codecs.map {
            context.getString(when (it) {
                VideoCodecPreference.AUTOMATIC -> R.string.session_video_codec_automatic
                VideoCodecPreference.AV1 -> R.string.session_video_codec_av1
                VideoCodecPreference.H265 -> R.string.session_video_codec_h265
                VideoCodecPreference.H264 -> R.string.session_video_codec_h264
                VideoCodecPreference.LEGACY -> R.string.session_video_codec_legacy
            })
        }
        val videoCodec = Spinner(context).apply {
            id = View.generateViewId()
            adapter = ArrayAdapter(context, android.R.layout.simple_spinner_item, codecLabels).apply {
                setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item)
            }
            setSelection(codecs.indexOf(settings.videoCodecPreference))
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
            addView(TextView(context).apply {
                setText(R.string.session_video_codec_preference)
                labelFor = videoCodec.id
            })
            addView(videoCodec)
            addView(TextView(context).apply { setText(R.string.session_video_codec_description) })
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle(R.string.session_connection_settings)
            .setView(ScrollView(context).apply { addView(content) })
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
                putString("video_codec_preference", codecs[videoCodec.selectedItemPosition].name)
            }
            dialog.dismiss()
        }
    }
}
