package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.auth.NativeSessionScope
import top.ozaoza.remoe.settings.SessionConnectionSettings

enum class SessionEnd { BACKGROUND_SUSPEND, TRANSPORT_LOST, VIDEO_STALLED, REPLACED, REVOKED, UNKNOWN }

internal fun signalSessionEnd(code: Int, reason: String): SessionEnd = when {
    code == 4003 -> SessionEnd.REVOKED
    code == 4001 && reason == "Replaced by a newer connection" -> SessionEnd.REPLACED
    code == 4001 && reason == "Host disconnected" -> SessionEnd.TRANSPORT_LOST
    else -> SessionEnd.UNKNOWN
}

/** Activity-scoped intent. Neither an invitation nor ownership is persisted. */
internal class SessionResumePolicy {
    data class Desktop(val hostId: String, val account: NativeSessionScope) {
        fun matches(other: Desktop?): Boolean = other != null && other.hostId == hostId && other.account === account
    }

    data class Owner(
        val hostId: String,
        val connectionId: String,
        val inviteId: String,
        val account: NativeSessionScope,
    )
    data class Resume(val generation: Long, val owner: Owner)

    private class Attempt(val hostId: String?, val account: NativeSessionScope?, val previous: Owner?) {
        var owner: Owner? = null
        var established = false
        var rendered = false
    }

    @Volatile
    var generation = 0L
        private set
    var foreground = false
        private set
    private var destroyed = false
    private var attempt: Attempt? = null
    private var pending: Pair<Owner, SessionEnd>? = null

    fun isCurrent(id: Long): Boolean = generation == id

    fun desktop(id: Long = generation): Desktop? {
        val current = attempt?.takeIf { isCurrent(id) } ?: return null
        return Desktop(current.hostId ?: return null, current.account ?: return null)
    }

    fun foregroundChanged(value: Boolean) {
        foreground = value && !destroyed
    }

    fun start(hostId: String? = null, account: NativeSessionScope? = null): Long? {
        require((hostId == null) == (account == null))
        if (!foreground || destroyed) return null
        cancel()
        attempt = Attempt(hostId, account, previous = null)
        return generation
    }

    fun acceptManagedInvite(id: Long, connectionId: String?, inviteId: String): Boolean {
        val active = attempt?.takeIf { isCurrent(id) } ?: return false
        val hostId = active.hostId ?: return false
        val account = active.account ?: return false
        val newId = connectionId?.takeIf { it.isNotBlank() && it != inviteId }
        val previous = active.previous
        if (previous != null && (newId == null || newId == previous.connectionId || inviteId == previous.inviteId)) {
            return false
        }
        active.owner = newId?.let { Owner(hostId, it, inviteId, account) }
        return true
    }

    fun established(id: Long) {
        if (isCurrent(id)) attempt?.established = true
    }

    fun rendered(id: Long) {
        if (isCurrent(id)) attempt?.rendered = true
    }

    fun end(id: Long, cause: SessionEnd, settings: SessionConnectionSettings): Boolean {
        if (!isCurrent(id)) return false
        // A recovery that establishes control but still never draws must not request invites forever.
        val owner = attempt?.takeIf {
            it.established && (cause != SessionEnd.VIDEO_STALLED || it.previous == null || it.rendered)
        }?.owner
        cancel()
        if (owner == null || !settings.permits(cause)) return false
        pending = owner to cause
        return true
    }

    fun hasPending(): Boolean = pending != null

    fun hasManagedIntent(): Boolean = attempt?.account != null || pending != null

    fun takeResume(settings: SessionConnectionSettings, currentAccount: NativeSessionScope): Resume? {
        if (!foreground || destroyed) return null
        val (owner, cause) = pending ?: return null
        pending = null
        if (owner.account !== currentAccount || !settings.permits(cause)) return null
        generation++
        attempt = Attempt(owner.hostId, owner.account, previous = owner)
        return Resume(generation, owner)
    }

    fun cancel() {
        generation++
        attempt = null
        pending = null
    }

    fun destroy() {
        destroyed = true
        foreground = false
        cancel()
    }

    private fun SessionConnectionSettings.permits(cause: SessionEnd): Boolean = when (cause) {
        SessionEnd.BACKGROUND_SUSPEND -> smartSuspend
        SessionEnd.TRANSPORT_LOST, SessionEnd.VIDEO_STALLED -> recoverUnexpectedLoss
        SessionEnd.REPLACED, SessionEnd.REVOKED, SessionEnd.UNKNOWN -> false
    }
}
