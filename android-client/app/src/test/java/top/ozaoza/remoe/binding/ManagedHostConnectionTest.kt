package top.ozaoza.remoe.binding

import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.content.Context
import android.os.Looper
import java.util.concurrent.CompletableFuture
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowAlertDialog
import top.ozaoza.remoe.auth.NativeSessionPersistence
import top.ozaoza.remoe.auth.NativeSessionStore
import top.ozaoza.remoe.auth.NativeTokens
import top.ozaoza.remoe.auth.StoredNativeSession
import top.ozaoza.remoe.signaling.InviteParser

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class ManagedHostConnectionTest {
    private val fallback = "https://default.example/".toHttpUrl()
    private val selfHosted = "https://self-managed.example:8443/remoe/".toHttpUrl()
    private val wsInvite = "wss://self-managed.example:8443/signal#session-fixture"
    private val newOwner = """{"invite":"$wsInvite","connectionId":"new-owner"}"""
    private val tokens = NativeTokens("access-self-hosted", "refresh-self-hosted", 300)

    @Test fun safeOperationsPostOnlyToTheDedicatedConditionalEndpoints() {
        val operations = listOf(
            Triple(ManagedHostRequest.Connect, "connect", null),
            Triple(ManagedHostRequest.Resume("previous-owner"), "resume", "previous-owner"),
            Triple(ManagedHostRequest.Takeover("confirmed-owner"), "takeover", "confirmed-owner"),
        )
        for ((operation, path, prior) in operations) {
            val (request, result) = call(operation, 200, newOwner)
            assertEquals("POST", request.method)
            assertEquals("/remoe/api/client/hosts/example-host/$path", request.url.encodedPath)
            assertEquals("https", request.url.scheme)
            assertEquals(selfHosted.host, request.url.host)
            assertEquals(selfHosted.port, request.url.port)
            assertEquals("Bearer ${tokens.accessToken}", request.header("Authorization"))
            assertEquals(prior, request.url.queryParameter("expectedConnectionId"))
            assertEquals(ManagedHostInvite(InviteParser.parse(wsInvite), "new-owner"), result.getOrThrow())
        }
    }

    @Test fun legacyInviteHasNoOwnershipAndConditionalDenialsRemainFailures() {
        val (_, legacy) = call(ManagedHostRequest.Connect, 200, """{"invite":"$wsInvite"}""")
        assertNull(legacy.getOrThrow().connectionId)
        val (request, rejected) = call(ManagedHostRequest.Resume("previous-owner"), 404, """{"error":"Not found"}""")
        assertTrue(request.url.encodedPath.endsWith("/resume"))
        assertEquals(404, (rejected.exceptionOrNull() as BindingHttpFailure).status)
        val (_, changed) = call(ManagedHostRequest.Takeover("previous-owner"), 409,
            """{"code":"connection-changed","takeoverAllowed":true,"connectionId":"successor"}""")
        assertNull((changed.exceptionOrNull() as BindingHttpFailure).takeoverTarget(ManagedHostRequest.Connect))
    }

    @Test fun onlyAnExplicitlyAllowedHostConflictHasAConfirmationTarget() {
        val (_, busy) = call(ManagedHostRequest.Connect, 409,
            """{"code":"host-in-use","takeoverAllowed":true,"connectionId":"observed-owner"}""")
        val conflict = busy.exceptionOrNull() as BindingHttpFailure
        assertEquals("observed-owner", conflict.takeoverTarget(ManagedHostRequest.Connect))
        assertNull(conflict.takeoverTarget(ManagedHostRequest.Resume("previous-owner")))
        assertNull(conflict.takeoverTarget(ManagedHostRequest.Takeover("previous-owner")))
        val (_, protected) = call(ManagedHostRequest.Connect, 409,
            """{"code":"host-in-use","takeoverAllowed":false,"connectionId":"observed-owner"}""")
        assertNull((protected.exceptionOrNull() as BindingHttpFailure).takeoverTarget(ManagedHostRequest.Connect))
    }

    @Test fun conditionalOperationsRejectDifferentHostsPortsAndCleartextInvites() {
        val foreignInvites = listOf(
            "wss://other.example:8443/signal#session-fixture",
            "wss://self-managed.example:8444/signal#session-fixture",
            "ws://self-managed.example:8443/signal#session-fixture",
        )
        for (operation in conditionalRequests()) {
            for (invite in foreignInvites) {
                val (_, rejected) = call(operation, 200, """{"invite":"$invite","connectionId":"new-owner"}""")
                assertTrue(rejected.isFailure)
            }
            val (_, redirected) = call(operation, 307, newOwner)
            assertEquals(307, (redirected.exceptionOrNull() as BindingHttpFailure).status)
        }
    }

    @Test fun staleConditionalCredentialsAreNeverSentAndQueuedUiCallbacksAreIgnored() {
        for (operation in conditionalRequests()) {
            fixture(RuntimeEnvironment.getApplication()) { newOwner }.use { fixture ->
                val account = fixture.sessions.current()
                val access = checkNotNull(fixture.sessions.access(account))
                var deliveries = 0
                fixture.connector.request("example-host", account, operation, { true }, { deliveries++ }, { _, _ -> deliveries++ })
                val oldReply = fixture.nextUi()
                assertEquals(selfHosted.host, fixture.nextRequest().url.host)
                assertTrue(fixture.sessions.completeBinding(fixture.sessions.beginBinding(fallback), tokens))
                oldReply()
                assertEquals(0, deliveries)
                var failure: Result<ManagedHostInvite>? = null
                assertNull(fixture.client.connectHost("example-host", access, operation) { failure = it })
                assertTrue(checkNotNull(failure).isFailure)
                assertTrue(fixture.requests.isEmpty())
            }
        }
    }

    @Test fun takeoverConfirmationRemainsBoundToTheOriginalAccount() {
        for (switchAccount in listOf(false, true)) {
            val activity = Robolectric.buildActivity(Activity::class.java).setup()
            try {
                fixture(activity.get()) { request ->
                    if (request.url.encodedPath.endsWith("/connect")) {
                        """{"code":"host-in-use","takeoverAllowed":true,"connectionId":"confirmed-owner"}"""
                    } else {
                        newOwner
                    }
                }.use { fixture ->
                    val account = fixture.sessions.current()
                    var accepted: ManagedHostInvite? = null
                    fixture.connector.request("example-host", account, ManagedHostRequest.Connect, { true },
                        { accepted = it }, { message, _ -> fail(message) })
                    fixture.nextUi().invoke()
                    assertTrue(fixture.nextRequest().url.encodedPath.endsWith("/connect"))
                    assertTrue(fixture.requests.isEmpty())
                    val dialog = ShadowAlertDialog.getLatestAlertDialog()
                    assertTrue(dialog.isShowing)
                    if (switchAccount) assertTrue(fixture.sessions.completeLogin(account, tokens))
                    dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick()
                    shadowOf(Looper.getMainLooper()).idle()
                    if (switchAccount) {
                        assertTrue(fixture.requests.isEmpty())
                        assertNull(accepted)
                    } else {
                        val takeover = fixture.nextRequest()
                        assertEquals(selfHosted.host, takeover.url.host)
                        assertEquals(selfHosted.port, takeover.url.port)
                        assertTrue(takeover.url.encodedPath.endsWith("/takeover"))
                        assertEquals("confirmed-owner", takeover.url.queryParameter("expectedConnectionId"))
                        assertEquals("Bearer ${tokens.accessToken}", takeover.header("Authorization"))
                        fixture.nextUi().invoke()
                        assertEquals("new-owner", accepted?.connectionId)
                    }
                }
            } finally {
                activity.pause().stop().destroy()
            }
        }
    }

    private fun conditionalRequests() = listOf(
        ManagedHostRequest.Resume("previous-owner"), ManagedHostRequest.Takeover("confirmed-owner"),
    )

    private fun newStore() = NativeSessionStore(object : NativeSessionPersistence {
        override fun read() = StoredNativeSession(null, null, null, false)
        override fun write(server: HttpUrl?, encryptedRefresh: String?) = Unit
    }, fallback, { it }, { it }).also { store ->
        check(store.completeBinding(store.beginBinding(selfHosted), tokens))
    }

    private fun fixture(context: Context, body: (Request) -> String) = Fixture(context, newStore(), body)

    private class Fixture(
        context: Context,
        val sessions: NativeSessionStore,
        body: (Request) -> String,
    ) : AutoCloseable {
        val requests = LinkedBlockingQueue<Request>()
        private val ui = LinkedBlockingQueue<() -> Unit>()
        private val transport = OkHttpClient.Builder().addInterceptor { chain ->
            val request = chain.request().also(requests::add)
            val payload = body(request)
            Response.Builder().request(request).protocol(Protocol.HTTP_1_1)
                .code(if (payload.contains("host-in-use")) 409 else 200).message("test response")
                .body(payload.toResponseBody("application/json".toMediaType())).build()
        }.build()
        val client = AndroidBindingClient(transport, sessions)
        val connector = ManagedHostConnector(context, client, { ui.add(it) }, sessions::isCurrent) { scope, active, _, use ->
            if (active()) use(checkNotNull(sessions.access(scope)))
        }

        fun nextUi(): () -> Unit = checkNotNull(ui.poll(5, TimeUnit.SECONDS)) { "missing UI callback" }
        fun nextRequest(): Request = checkNotNull(requests.poll(5, TimeUnit.SECONDS)) { "missing HTTP request" }

        override fun close() {
            connector.cancel()
            transport.dispatcher.executorService.shutdownNow()
            transport.connectionPool.evictAll()
        }
    }

    private fun call(operation: ManagedHostRequest, status: Int, body: String): Pair<Request, Result<ManagedHostInvite>> {
        val observed = CompletableFuture<Request>()
        val completed = CompletableFuture<Result<ManagedHostInvite>>()
        val client = OkHttpClient.Builder().addInterceptor { chain ->
            check(observed.complete(chain.request())) { "unexpected second request" }
            Response.Builder()
                .request(chain.request())
                .protocol(Protocol.HTTP_1_1)
                .code(status)
                .message("test response")
                .body(body.toResponseBody("application/json".toMediaType()))
                .build()
        }.build()
        return try {
            val sessions = newStore()
            val access = checkNotNull(sessions.access(sessions.current()))
            AndroidBindingClient(client, sessions).connectHost("example-host", access, operation) { completed.complete(it) }
            observed.get(10, TimeUnit.SECONDS) to completed.get(10, TimeUnit.SECONDS)
        } finally {
            client.dispatcher.executorService.shutdownNow()
            client.connectionPool.evictAll()
        }
    }
}
