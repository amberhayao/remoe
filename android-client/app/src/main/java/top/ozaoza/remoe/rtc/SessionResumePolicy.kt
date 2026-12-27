package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.settings.SessionConnectionSettings

enum class SessionEnd { BACKGROUND_SUSPEND, TRANSPORT_LOST, REPLACED, REVOKED, UNKNOWN }

internal fun signalSessionEnd(code: Int, reason: String): SessionEnd = when {
    code == 4003 -> SessionEnd.REVOKED
    code == 4001 && reason == "Replaced by a newer connection" -> SessionEnd.REPLACED
    code == 4001 && reason == "Host disconnected" -> SessionEnd.TRANSPORT_LOST
    else -> SessionEnd.UNKNOWN
}

/** Activity-scoped intent. Neither an invitation nor ownership is persisted. */
internal class SessionResumePolicy {
    data class Owner(val hostId: String, val connectionId: String, val inviteId: String)
    data class Resume(val generation: Long, val owner: Owner)

    private class Attempt(val hostId: String?, val previous: Owner?) {
        var owner: Owner? = null
        var established = false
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

    fun foregroundChanged(value: Boolean) {
        foreground = value && !destroyed
    }

    fun start(hostId: String? = null): Long? {
        if (!foreground || destroyed) return null
        cancel()
        attempt = Attempt(hostId, previous = null)
        return generation
    }

    fun acceptManagedInvite(id: Long, connectionId: String?, inviteId: String): Boolean {
        val active = attempt?.takeIf { isCurrent(id) } ?: return false
        val hostId = active.hostId ?: return false
        val newId = connectionId?.takeIf { it.isNotBlank() && it != inviteId }
        val previous = active.previous
        if (previous != null && (newId == null || newId == previous.connectionId || inviteId == previous.inviteId)) {
            return false
        }
        active.owner = newId?.let { Owner(hostId, it, inviteId) }
        return true
    }

    fun established(id: Long) {
        if (isCurrent(id)) attempt?.established = true
    }

    fun end(id: Long, cause: SessionEnd, settings: SessionConnectionSettings): Boolean {
        if (!isCurrent(id)) return false
        val owner = attempt?.takeIf { it.established }?.owner
        cancel()
        if (owner == null || !settings.permits(cause)) return false
        pending = owner to cause
        return true
    }

    fun hasPending(): Boolean = pending != null

    fun takeResume(settings: SessionConnectionSettings): Resume? {
        if (!foreground || destroyed) return null
        val (owner, cause) = pending ?: return null
        pending = null
        if (!settings.permits(cause)) return null
        generation++
        attempt = Attempt(owner.hostId, previous = owner)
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
        SessionEnd.TRANSPORT_LOST -> recoverUnexpectedLoss
        SessionEnd.REPLACED, SessionEnd.REVOKED, SessionEnd.UNKNOWN -> false
    }
}
