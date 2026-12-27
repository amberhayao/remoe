package top.ozaoza.remoe.binding

import android.app.Application
import java.util.concurrent.CompletableFuture
import java.util.concurrent.TimeUnit
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class ManagedHostConnectionTest {
    @Test fun safeOperationsPostOnlyToTheDedicatedConditionalEndpoints() {
        val operations = listOf(
            Triple(ManagedHostRequest.Connect, "connect", null),
            Triple(ManagedHostRequest.Resume("previous-owner"), "resume", "previous-owner"),
            Triple(ManagedHostRequest.Takeover("confirmed-owner"), "takeover", "confirmed-owner"),
        )
        for ((operation, path, prior) in operations) {
            val (request, result) = call(operation, 200, """{"invite":"synthetic","connectionId":"new-owner"}""")
            assertEquals("POST", request.method)
            assertEquals("/api/client/hosts/example-host/$path", request.url.encodedPath)
            assertEquals(prior, request.url.queryParameter("expectedConnectionId"))
            assertEquals(ManagedHostInvite("synthetic", "new-owner"), result.getOrThrow())
        }
    }

    @Test fun legacyInviteHasNoOwnershipAndConditionalDenialsRemainFailures() {
        val (_, legacy) = call(ManagedHostRequest.Connect, 200, """{"invite":"synthetic"}""")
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
            AndroidBindingClient(client).connectHost("example-host", "test", operation) { completed.complete(it) }
            observed.get(10, TimeUnit.SECONDS) to completed.get(10, TimeUnit.SECONDS)
        } finally {
            client.dispatcher.executorService.shutdownNow()
            client.connectionPool.evictAll()
        }
    }
}
