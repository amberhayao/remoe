package top.ozaoza.remoe.settings

import android.content.Context
import androidx.core.content.edit

internal class SessionConnectionSettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("session_connection", Context.MODE_PRIVATE)

    fun load(): SessionConnectionSettings = SessionConnectionSettings(
        smartSuspend = prefs.getBoolean("smart_suspend", true),
        suspendSeconds = prefs.getInt("suspend_seconds", SessionConnectionSettings.DEFAULT_SUSPEND_SECONDS)
            .coerceIn(SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS),
        recoverUnexpectedLoss = prefs.getBoolean("recover_unexpected_loss", true),
    )

    fun save(settings: SessionConnectionSettings) = prefs.edit {
        putBoolean("smart_suspend", settings.smartSuspend)
        putInt("suspend_seconds", settings.suspendSeconds
            .coerceIn(SessionConnectionSettings.MIN_SECONDS, SessionConnectionSettings.MAX_SECONDS))
        putBoolean("recover_unexpected_loss", settings.recoverUnexpectedLoss)
    }
}
