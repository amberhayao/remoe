package top.ozaoza.remoe.binding

import android.os.Build
import android.util.Base64
import okhttp3.Call
import okhttp3.Callback
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import org.json.JSONObject
import java.io.IOException
import java.net.URI
import java.security.SecureRandom
import top.ozaoza.remoe.auth.NativeAccess
import top.ozaoza.remoe.auth.NativeBindingAttempt
import top.ozaoza.remoe.auth.NativeRefresh
import top.ozaoza.remoe.auth.NativeSessionScope
import top.ozaoza.remoe.auth.NativeSessionStore
import top.ozaoza.remoe.auth.NativeTokens
import top.ozaoza.remoe.signaling.ConnectionInvite
import top.ozaoza.remoe.signaling.InviteParser

data class BindingState(
    val bindingId: String,
    val status: String,
    val expiresAt: Long,
    val comparisonCode: String?,
)

internal class ActiveBinding(
    val attempt: NativeBindingAttempt,
    val bindingId: String,
    val clientSecret: String,
) {
    val server: HttpUrl get() = attempt.server
}

data class DeviceChallenge(val ceremonyId: String, val challenge: String)
data class AccessGrant(val accessToken: String, val expiresIn: Int)
data class HostSummary(val id: String, val name: String, val online: Boolean)
internal data class ManagedHostInvite(val invite: ConnectionInvite, val connectionId: String?)
internal sealed class ManagedHostRequest(val path: String, val expectedConnectionId: String?) {
    data object Connect : ManagedHostRequest("connect", null)
    class Resume(connectionId: String) : ManagedHostRequest("resume", connectionId)
    class Takeover(connectionId: String) : ManagedHostRequest("takeover", connectionId)
}
internal class BindingHttpFailure(
    message: String,
    val status: Int,
    val code: String? = null,
    val takeoverAllowed: Boolean = false,
    val connectionId: String? = null,
) : IOException(message) {
    fun takeoverTarget(operation: ManagedHostRequest): String? = connectionId?.takeIf {
        operation is ManagedHostRequest.Connect && status == 409 && code == "host-in-use" &&
            takeoverAllowed && it.isNotBlank()
    }
}

internal fun bindingTransport(client: OkHttpClient): OkHttpClient = client.newBuilder()
    .followRedirects(false)
    .followSslRedirects(false)
    .build()

internal class AndroidBindingClient(
    httpClient: OkHttpClient,
    private val sessions: NativeSessionStore,
) {
    private val httpClient = bindingTransport(httpClient)
    val managedSignalTransport: OkHttpClient get() = httpClient
    private val jsonType = "application/json; charset=utf-8".toMediaType()
    private val conditionalClient by lazy {
        managedSignalTransport.newBuilder().retryOnConnectionFailure(false).build()
    }

    fun claim(
        attempt: NativeBindingAttempt,
        token: String,
        callback: (Result<Pair<ActiveBinding, BindingState>>) -> Unit,
    ) {
        if (!sessions.isPending(attempt)) return stale(callback)
        val secret = createSecret()
        val body = JSONObject()
            .put("token", token)
            .put("clientSecret", secret)
            .put("deviceName", Build.DEVICE.ifBlank { "Android device" })
            .put("deviceModel", "${Build.MANUFACTURER} ${Build.MODEL}".trim())
        val request = Request.Builder()
            .url(attempt.server.newBuilder().addPathSegments("api/android/bind/claim").build())
            .post(body.toString().toRequestBody(jsonType))
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback) { json ->
            val state = parseState(json)
            ActiveBinding(attempt, state.bindingId, secret) to state
        })
    }

    fun status(binding: ActiveBinding, callback: (Result<BindingState>) -> Unit) {
        if (!sessions.isPending(binding.attempt)) return stale(callback)
        val url = binding.server.newBuilder()
            .addPathSegments("api/android/bind/status")
            .addQueryParameter("id", binding.bindingId)
            .build()
        val request = Request.Builder().url(url)
            .header("Authorization", "Bearer ${binding.clientSecret}")
            .get()
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback, ::parseState))
    }

    fun registrationOptions(
        binding: ActiveBinding,
        callback: (Result<DeviceChallenge>) -> Unit,
    ) {
        if (!sessions.isPending(binding.attempt)) return stale(callback)
        val body = JSONObject().put("bindingId", binding.bindingId)
        postJson(
            binding.server, "api/android/device/register/options", body,
            binding.clientSecret, callback,
        ) { json -> DeviceChallenge(json.getString("ceremonyId"), json.getString("challenge")) }
    }

    fun verifyRegistration(
        binding: ActiveBinding,
        ceremonyId: String,
        deviceId: String,
        publicKey: String,
        signature: String,
        callback: (Result<NativeTokens>) -> Unit,
    ) {
        if (!sessions.isPending(binding.attempt)) return stale(callback)
        val body = JSONObject()
            .put("bindingId", binding.bindingId)
            .put("ceremonyId", ceremonyId)
            .put("deviceId", deviceId)
            .put("publicKey", publicKey)
            .put("signature", signature)
        postJson(
            binding.server, "api/android/device/register/verify", body,
            binding.clientSecret, callback, ::parseTokens,
        )
    }

    fun loginOptions(scope: NativeSessionScope, deviceId: String, callback: (Result<DeviceChallenge>) -> Unit) {
        if (!sessions.isCurrent(scope)) return stale(callback)
        postJson(
            scope.server,
            "api/android/device/login/options",
            JSONObject().put("deviceId", deviceId),
            null,
            callback,
        ) {
            DeviceChallenge(it.getString("ceremonyId"), it.getString("challenge"))
        }
    }

    fun verifyLogin(
        scope: NativeSessionScope,
        ceremonyId: String,
        deviceId: String,
        signature: String,
        callback: (Result<NativeTokens>) -> Unit,
    ) {
        if (!sessions.isCurrent(scope)) return stale(callback)
        val body = JSONObject()
            .put("ceremonyId", ceremonyId)
            .put("deviceId", deviceId)
            .put("signature", signature)
        postJson(
            scope.server, "api/android/device/login/verify", body, null, callback, ::parseTokens,
        )
    }

    fun refresh(credential: NativeRefresh, callback: (Result<AccessGrant>) -> Unit) {
        if (!sessions.isCurrent(credential.scope)) return stale(callback)
        postJson(
            credential.scope.server,
            "api/client/token/refresh",
            JSONObject().put("refreshToken", credential.token),
            null,
            callback,
        ) { json ->
            AccessGrant(json.getString("accessToken"), json.getInt("expiresIn")).also {
                require(it.accessToken.isNotBlank() && it.expiresIn > 0) { "服务器返回的访问令牌无效" }
            }
        }
    }

    fun hosts(credential: NativeAccess, callback: (Result<List<HostSummary>>) -> Unit) {
        if (!sessions.isCurrent(credential.scope)) return stale(callback)
        val request = Request.Builder()
            .url(credential.scope.server.newBuilder().addPathSegments("api/client/hosts").build())
            .header("Authorization", "Bearer ${credential.token}")
            .get()
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback) { json ->
            val hosts = json.getJSONArray("hosts")
            List(hosts.length()) { index ->
                val host = hosts.getJSONObject(index)
                HostSummary(host.getString("id"), host.getString("name"), host.getBoolean("online"))
            }
        })
    }

    internal fun connectHost(
        hostId: String,
        credential: NativeAccess,
        operation: ManagedHostRequest,
        callback: (Result<ManagedHostInvite>) -> Unit,
    ): Call? {
        if (!sessions.isCurrent(credential.scope)) {
            stale(callback)
            return null
        }
        val server = credential.scope.server
        val url = server.newBuilder()
            .addPathSegments("api/client/hosts")
            .addPathSegment(hostId)
            .addPathSegment(operation.path)
            .apply {
                operation.expectedConnectionId?.let { addQueryParameter("expectedConnectionId", it) }
            }
            .build()
        val request = Request.Builder()
            .url(url)
            .header("Authorization", "Bearer ${credential.token}")
            .post(JSONObject().toString().toRequestBody(jsonType))
            .build()
        val client = if (operation is ManagedHostRequest.Connect) httpClient else conditionalClient
        val respond: (Result<ManagedHostInvite>) -> Unit = {
            if (sessions.isCurrent(credential.scope)) callback(it) else stale(callback)
        }
        return client.newCall(request).also { call ->
            call.enqueue(jsonCallback(respond) {
                val invite = InviteParser.parse(it.getString("invite"))
                val signal = URI(invite.websocketUrl)
                val origin = "https://${signal.rawAuthority}".toHttpUrl()
                require(signal.scheme == "wss" && origin.host == server.host && origin.port == server.port) {
                    "Host 邀请与当前服务器不同源"
                }
                ManagedHostInvite(invite, it.opt("connectionId") as? String)
            })
        }
    }

    fun logout(credential: NativeRefresh, callback: (Result<Unit>) -> Unit) {
        // Local logout may already have invalidated the scope. Revoke only at its original issuer.
        postJson(
            credential.scope.server,
            "api/client/logout",
            JSONObject().put("refreshToken", credential.token),
            null,
            callback,
        ) { Unit }
    }

    private fun <T> stale(callback: (Result<T>) -> Unit) =
        callback(Result.failure(IllegalStateException("账号会话或绑定已变更")))

    private fun <T> postJson(
        server: HttpUrl,
        path: String,
        body: JSONObject,
        bearer: String?,
        callback: (Result<T>) -> Unit,
        transform: (JSONObject) -> T,
    ) {
        val request = Request.Builder()
            .url(server.newBuilder().addPathSegments(path).build())
            .apply { if (bearer != null) header("Authorization", "Bearer $bearer") }
            .post(body.toString().toRequestBody(jsonType))
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback, transform))
    }

    private fun <T> jsonCallback(
        callback: (Result<T>) -> Unit,
        transform: (JSONObject) -> T,
    ) = object : Callback {
        override fun onFailure(call: Call, error: IOException) = callback(Result.failure(error))

        override fun onResponse(call: Call, response: Response) {
            val result = runCatching {
                response.use {
                    if (it.code in 300..399) throw BindingHttpFailure("服务器返回重定向，已拒绝", it.code)
                    val content = it.body.string()
                    if (!it.isSuccessful) {
                        val json = runCatching { JSONObject(content) }.getOrNull()
                        throw BindingHttpFailure(
                            message = json?.optString("error")?.takeIf(String::isNotBlank) ?: "请求失败 (${it.code})",
                            status = it.code,
                            code = json?.opt("code") as? String,
                            takeoverAllowed = json?.opt("takeoverAllowed") == true,
                            connectionId = json?.opt("connectionId") as? String,
                        )
                    }
                    transform(JSONObject(content))
                }
            }
            callback(result)
        }
    }

    private fun parseState(json: JSONObject) = BindingState(
        bindingId = json.getString("bindingId"),
        status = json.getString("status"),
        expiresAt = json.getLong("expiresAt"),
        comparisonCode = json.optString("comparisonCode").ifBlank { null },
    )

    private fun parseTokens(json: JSONObject) = NativeTokens(
        accessToken = json.getString("accessToken"),
        refreshToken = json.getString("refreshToken"),
        expiresIn = json.getInt("expiresIn"),
    )

    private fun createSecret(): String {
        val bytes = ByteArray(32).also(SecureRandom()::nextBytes)
        return Base64.encodeToString(bytes, Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING)
    }

    companion object {
        val DEFAULT_SERVER: HttpUrl = "https://remoe.oza-oza.top/".toHttpUrl()
    }
}
