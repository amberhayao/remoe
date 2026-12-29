package top.ozaoza.remoe.settings

internal enum class SessionRecoveryReason { SMART_SUSPEND, UNEXPECTED_LOSS }

internal data class SessionConnectionSettings(
    val smartSuspend: Boolean = true,
    val suspendSeconds: Int = DEFAULT_SUSPEND_SECONDS,
    val recoverUnexpectedLoss: Boolean = true,
) {
    val suspendDelayMillis: Long?
        get() = if (smartSuspend) suspendSeconds.coerceIn(MIN_SECONDS, MAX_SECONDS) * 1_000L else null

    fun permitsRecovery(reason: SessionRecoveryReason): Boolean = when (reason) {
        SessionRecoveryReason.SMART_SUSPEND -> smartSuspend
        SessionRecoveryReason.UNEXPECTED_LOSS -> recoverUnexpectedLoss
    }

    companion object {
        const val DEFAULT_SUSPEND_SECONDS = 45
        const val MIN_SECONDS = 5
        const val MAX_SECONDS = 600
    }
}
