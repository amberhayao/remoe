package top.ozaoza.remoe.settings

import top.ozaoza.remoe.rtc.VideoCodecPreference

internal data class SessionConnectionSettings(
    val smartSuspend: Boolean = true,
    val suspendSeconds: Int = DEFAULT_SUSPEND_SECONDS,
    val recoverUnexpectedLoss: Boolean = true,
    val videoCodecPreference: VideoCodecPreference = VideoCodecPreference.AUTOMATIC,
) {
    val suspendMillis: Long get() = suspendSeconds.coerceIn(MIN_SECONDS, MAX_SECONDS) * 1_000L

    companion object {
        const val DEFAULT_SUSPEND_SECONDS = 45
        const val MIN_SECONDS = 5
        const val MAX_SECONDS = 600
    }
}
