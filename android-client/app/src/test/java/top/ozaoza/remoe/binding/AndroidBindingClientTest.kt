package top.ozaoza.remoe.binding

import android.content.Context
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import okio.Buffer
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import top.ozaoza.remoe.auth.NativeSessionStore
import top.ozaoza.remoe.auth.NativeTokens
import top.ozaoza.remoe.auth.PreferencesNativeSession
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class AndroidBindingClientTest {
    private val fallback = "https://default.example/".toHttpUrl()
    private val custom = "https://selfhost.example:8443/".toHttpUrl()
    private val prior = NativeTokens("access-prior", "refresh-prior", 300)
    private val nativeTokens = """{"accessToken":"access-custom","refreshToken":"refresh-custom","expiresIn":300}"""

    @Test fun bindingSwitchesOnlyOnRegistrationAndEveryAccountRequestFollowsNewIssuer() {
        val backend = Backend { request ->
            when (request.url.encodedPath) {
                "/api/android/bind/claim", "/api/android/bind/status" -> reply(
                    request, """{"bindingId":"binding-fixture","status":"approved","expiresAt":3600}""",
                )
                "/api/android/device/register/options", "/api/android/device/login/options" -> reply(
                    request, """{"ceremonyId":"ceremony-fixture","challenge":"challenge-fixture"}""",
                )
                "/api/android/device/register/verify", "/api/android/device/login/verify" -> reply(request, nativeTokens)
                "/api/client/token/refresh" -> reply(request, """{"accessToken":"access-fresh","expiresIn":300}""")
                "/api/client/hosts" -> reply(request, """{"hosts":[{"id":"host-fixture","name":"fixture","online":true}]}""")
                "/api/client/hosts/host-fixture/connect" -> reply(
                    request, """{"invite":"wss://selfhost.example:8443/signal#fixture123"}""",
                )
                "/api/client/logout" -> reply(request, "{}")
                else -> error("Unexpected endpoint")
            }
        }
        val sessions = store()
        assertTrue(sessions.completeLogin(sessions.current(), prior))
        val oldScope = sessions.current()
        val client = AndroidBindingClient(backend.client, sessions)
        val attempt = sessions.beginBinding(custom)
        val (binding, state) = await<Pair<ActiveBinding, BindingState>> { client.claim(attempt, "qr-fixture", it) }.getOrThrow()
        assertEquals("approved", state.status)
        assertEquals("qr-fixture", backend.take(custom.host, "/api/android/bind/claim").json().getString("token"))
        assertEquals("approved", await<BindingState> { client.status(binding, it) }.getOrThrow().status)
        assertEquals("Bearer ${binding.clientSecret}", backend.take(custom.host, "/api/android/bind/status").header("Authorization"))
        assertEquals(fallback, sessions.current().server)
        assertEquals(prior.refreshToken, sessions.refresh(oldScope)?.token)

        val registration = await<DeviceChallenge> { client.registrationOptions(binding, it) }.getOrThrow()
        backend.take(custom.host, "/api/android/device/register/options")
        val verified = await<NativeTokens> {
            client.verifyRegistration(binding, registration.ceremonyId, "device", "pubkey", "signature", it)
        }.getOrThrow()
        backend.take(custom.host, "/api/android/device/register/verify")
        assertEquals(fallback, sessions.current().server)
        assertTrue(sessions.completeBinding(attempt, verified))

        val scope = sessions.current()
        assertEquals(custom, scope.server)
        val refresh = checkNotNull(sessions.refresh(scope))
        val grant = await<AccessGrant> { client.refresh(refresh, it) }.getOrThrow()
        assertEquals("refresh-custom", backend.take(custom.host, "/api/client/token/refresh").json().getString("refreshToken"))
        val access = checkNotNull(sessions.updateAccess(scope, grant.accessToken, grant.expiresIn))
        val hosts = await<List<HostSummary>> { client.hosts(access, it) }.getOrThrow()
        assertEquals("Bearer access-fresh", backend.take(custom.host, "/api/client/hosts").header("Authorization"))
        val invite = await<ManagedHostInvite> { client.connectHost(hosts.single().id, access, ManagedHostRequest.Connect, it) }.getOrThrow()
        assertEquals("fixture123", invite.invite.sessionId)
        assertEquals("Bearer access-fresh", backend.take(custom.host, "/api/client/hosts/host-fixture/connect").header("Authorization"))

        val loggedOut = checkNotNull(sessions.clear(scope))
        assertNull(sessions.refresh(loggedOut))
        await<Unit> { client.logout(refresh, it) }.getOrThrow()
        assertEquals("refresh-custom", backend.take(custom.host, "/api/client/logout").json().getString("refreshToken"))
        val login = await<DeviceChallenge> { client.loginOptions(loggedOut, "device", it) }.getOrThrow()
        backend.take(custom.host, "/api/android/device/login/options")
        val signedIn = await<NativeTokens> { client.verifyLogin(loggedOut, login.ceremonyId, "device", "signature", it) }.getOrThrow()
        backend.take(custom.host, "/api/android/device/login/verify")
        assertTrue(sessions.completeLogin(loggedOut, signedIn))
        assertEquals(custom, store().current().server)
    }

    @Test fun redirectsAndCrossOriginConnectionInvitesAreRejected() {
        val backend = Backend { request ->
            if (request.url.encodedPath.endsWith("/connect")) {
                reply(request, """{"invite":"wss://unrelated.example/signal#fixture123"}""")
            } else {
                reply(request, nativeTokens, 307, "https://unrelated.example/")
            }
        }
        val sessions = store()
        assertTrue(sessions.completeLogin(sessions.current(), prior))
        val scope = sessions.current()
        val client = AndroidBindingClient(backend.client, sessions)
        assertTrue(backend.client.followRedirects)
        assertFalse(bindingTransport(backend.client).followRedirects)
        assertFalse(bindingTransport(backend.client).followSslRedirects)
        val attempt = sessions.beginBinding(custom)
        val rejected = await<NativeTokens> {
            client.verifyRegistration(ActiveBinding(attempt, "binding", "client-fixture"), "ceremony", "device", "pubkey", "sig", it)
        }.exceptionOrNull() as BindingHttpFailure
        assertEquals(307, rejected.status)
        backend.take(custom.host, "/api/android/device/register/verify")
        assertEquals(fallback, sessions.current().server)
        assertEquals(prior.refreshToken, sessions.refresh(scope)?.token)

        val refresh = checkNotNull(sessions.refresh(scope))
        assertTrue(await<AccessGrant> { client.refresh(refresh, it) }.isFailure)
        assertEquals(prior.refreshToken, backend.take(fallback.host, "/api/client/token/refresh").json().getString("refreshToken"))
        val access = checkNotNull(sessions.access(scope))
        assertTrue(await<ManagedHostInvite> { client.connectHost("host", access, ManagedHostRequest.Connect, it) }.isFailure)
        backend.take(fallback.host, "/api/client/hosts/host/connect")
        assertTrue(backend.requests.isEmpty())
    }

    @Test fun staleAccessAndRefreshCannotBeUsedAfterSwitchButRevocationUsesOldIssuer() {
        val backend = Backend { request -> reply(request, "{}") }
        val sessions = store()
        assertTrue(sessions.completeLogin(sessions.current(), prior))
        val previous = sessions.current()
        val oldAccess = checkNotNull(sessions.access(previous))
        val oldRefresh = checkNotNull(sessions.refresh(previous))
        assertTrue(sessions.completeBinding(sessions.beginBinding(custom), NativeTokens("new-access", "new-refresh", 300)))
        val client = AndroidBindingClient(backend.client, sessions)

        assertTrue(await<List<HostSummary>> { client.hosts(oldAccess, it) }.isFailure)
        assertTrue(await<AccessGrant> { client.refresh(oldRefresh, it) }.isFailure)
        assertTrue(await<DeviceChallenge> { client.loginOptions(previous, "device", it) }.isFailure)
        assertTrue(backend.requests.isEmpty())
        await<Unit> { client.logout(oldRefresh, it) }.getOrThrow()
        assertEquals(prior.refreshToken, backend.take(fallback.host, "/api/client/logout").json().getString("refreshToken"))
        assertEquals("new-refresh", sessions.refresh(sessions.current())?.token)
    }

    @Test fun realPreferenceAdapterDoesNotPromoteLegacyCiphertextToChosenServer() {
        val context = RuntimeEnvironment.getApplication()
        val preferences = context.getSharedPreferences("native_session", Context.MODE_PRIVATE)
        preferences.edit().putString("refresh_ciphertext_v1", "old-opaque-data").apply()
        context.getSharedPreferences("remoe_server", Context.MODE_PRIVATE).edit()
            .putString("signal_server_v1", custom.toString()).apply()
        val sessions = store()
        val hinted = sessions.current()
        assertEquals(custom, hinted.server)
        assertNull(sessions.refresh(hinted))
        assertTrue(sessions.requiresTargetConfirmation(hinted))
        assertTrue(sessions.completeLogin(hinted, NativeTokens("verified-access", "verified-refresh", 300)))
        assertFalse(preferences.contains("refresh_ciphertext_v1"))
        val reopened = store()
        assertEquals("verified-refresh", reopened.refresh(reopened.current())?.token)
        assertEquals(custom, reopened.current().server)
    }

    private fun store() = NativeSessionStore(
        PreferencesNativeSession(RuntimeEnvironment.getApplication()), fallback,
        { "fixture-cipher:$it" }, { it.removePrefix("fixture-cipher:") },
    )

    private fun <T> await(request: ((Result<T>) -> Unit) -> Unit): Result<T> {
        val replies = ArrayBlockingQueue<Result<T>>(1)
        request { replies.add(it) }
        return checkNotNull(replies.poll(5, TimeUnit.SECONDS)) { "No binding callback" }
    }

    private fun reply(request: Request, body: String, code: Int = 200, location: String? = null): Response =
        Response.Builder().request(request).protocol(Protocol.HTTP_1_1).code(code).message("fixture")
            .apply { if (location != null) header("Location", location) }
            .body(body.toResponseBody("application/json".toMediaType())).build()

    private fun Request.json(): JSONObject = JSONObject(Buffer().apply { checkNotNull(body).writeTo(this) }.readUtf8())

    private class Backend(reply: (Request) -> Response) {
        val requests = LinkedBlockingQueue<Request>()
        val client = OkHttpClient.Builder().addInterceptor { chain ->
            val request = chain.request()
            requests.add(request)
            reply(request)
        }.build()

        fun take(host: String, path: String): Request = checkNotNull(requests.poll()).also {
            assertEquals("https", it.url.scheme)
            assertEquals(host, it.url.host)
            assertEquals(if (host == "selfhost.example") 8443 else 443, it.url.port)
            assertEquals(path, it.url.encodedPath)
        }
    }
}
