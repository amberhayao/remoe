package top.ozaoza.remoe.binding

import okhttp3.HttpUrl
import okhttp3.MediaType
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.Request
import okhttp3.RequestBody
import okhttp3.RequestBody.Companion.toRequestBody
import okio.BufferedSink
private val managedJson = "application/json; charset=utf-8".toMediaType()
internal const val MANAGED_HOST_BUSY = "Host is already in use"

internal sealed interface ManagedHostConnectResult {
    class Invite(val value: String) : ManagedHostConnectResult

    // No data-class toString, saved state, or exception carries this transient credential.
    class Confirmation private constructor(private var pending: Pending?) : ManagedHostConnectResult {
        private class Pending(val takeoverId: String, val server: HttpUrl, val hostId: String, val bearer: String)

        fun discard() { pending = null }

        fun consumeRequest(): Request? {
            val confirmation = pending ?: return null
            discard()
            return Request.Builder().url(confirmation.server.managedHostUrl(confirmation.hostId, "takeover"))
                .header("Authorization", "Bearer ${confirmation.bearer}")
                .post(managedOneShotBody("""{"takeoverId":"${confirmation.takeoverId}"}""")).build()
        }

        companion object {
            private val idPattern = Regex("[A-Za-z0-9_-]{32}")

            fun fromConflict(
                code: Int, reconnect: Boolean, error: Any?, id: Any?, server: HttpUrl, hostId: String, bearer: String,
            ): Confirmation? =
                if (code == 409 && !reconnect && error == MANAGED_HOST_BUSY && id is String && idPattern.matches(id)) {
                    Confirmation(Pending(id, server, hostId, bearer))
                } else {
                    null
                }
        }
    }
}

private fun managedOneShotBody(json: String): RequestBody {
    val body = json.toRequestBody(managedJson)
    return object : RequestBody() {
        override fun contentType(): MediaType? = body.contentType()
        override fun contentLength(): Long = body.contentLength()
        override fun writeTo(sink: BufferedSink) = body.writeTo(sink)
        override fun isOneShot(): Boolean = true
    }
}

private fun HttpUrl.managedHostUrl(hostId: String, action: String) = newBuilder()
    .addPathSegments("api/client/hosts").addPathSegment(hostId).addPathSegment(action).build()

internal fun managedHostReconnect(automatic: Boolean, attempt: Int): Boolean = automatic || attempt > 1

internal fun managedHostConnectRequest(server: HttpUrl, hostId: String, bearer: String, reconnect: Boolean) =
    Request.Builder().url(server.managedHostUrl(hostId, "connect"))
        .header("Authorization", "Bearer $bearer")
        .apply { if (reconnect) header("X-Remoe-Reconnect", "1") }
        .post(if (reconnect) "{}".toRequestBody(managedJson) else managedOneShotBody("{}")).build()
