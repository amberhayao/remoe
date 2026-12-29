package top.ozaoza.remoe.binding

import java.io.IOException
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.Request
import okio.Buffer
import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.signaling.isManagedConnectionReplacement

class HostConnectionPolicyTest {
    private val site = "https://policy.invalid/tenant/".toHttpUrl()

    @Test fun onlyExactKnownPolicyValuesExposeASetting() {
        assertEquals(HostConnectionPolicy.PROTECT, HostConnectionPolicy.fromWire("protect"))
        assertEquals(HostConnectionPolicy.REPLACE, HostConnectionPolicy.fromWire("replace"))
        assertEquals(HostConnectionPolicy.TAKEOVER, HostConnectionPolicy.fromWire("takeover"))
        listOf(null, false, 1, "", "REPLACE", " protect", "replace ", "unknown").forEach {
            assertNull(HostConnectionPolicy.fromWire(it))
        }
    }

    @Test fun confirmationOptionRequiresBothPolicyAndBooleanTrueCapability() {
        val oldOptions = listOf(HostConnectionPolicy.PROTECT, HostConnectionPolicy.REPLACE)
        assertTrue(managedHostPolicyOptions(null, true).isEmpty())
        assertEquals(HostConnectionPolicy.entries, managedHostPolicyOptions(HostConnectionPolicy.PROTECT, supportsManagedTakeover(true)))
        for (value in listOf(null, false, "true", 1)) {
            assertFalse(supportsManagedTakeover(value))
            assertEquals(oldOptions, managedHostPolicyOptions(HostConnectionPolicy.PROTECT, supportsManagedTakeover(value)))
            assertEquals(oldOptions, managedHostPolicyOptions(HostConnectionPolicy.TAKEOVER, supportsManagedTakeover(value)))
        }
    }

    @Test fun policyWriteSendsOnlyRequestedValueAndRequiresMatchingEcho() {
        for (policy in HostConnectionPolicy.entries) {
            val request = managedHostPolicyRequest(site, "host/例", "synthetic", policy)
            assertEquals("POST", request.method)
            assertEquals("/tenant/api/client/hosts/host%2F%E4%BE%8B/connection-policy", request.url.encodedPath)
            assertEquals("Bearer synthetic", request.header("Authorization"))
            assertEquals("""{"connectionPolicy":"${policy.wireValue}"}""", request.bodyText())
            assertEquals(policy, policy.confirmedBy(policy.wireValue))
            assertThrows(IOException::class.java) { policy.confirmedBy(null) }
            for (other in HostConnectionPolicy.entries.filterNot { it == policy }) {
                assertThrows(IOException::class.java) { policy.confirmedBy(other.wireValue) }
            }
        }
    }

    @Test fun onlyFirstManualRequestMayReplaceAnExistingConnection() {
        for ((automatic, attempt) in listOf(false to 1, false to 2, true to 1, true to 3)) {
            val request = managedHostConnectRequest(site, "id", "synthetic", managedHostReconnect(automatic, attempt))
            assertEquals("POST", request.method)
            assertEquals("/tenant/api/client/hosts/id/connect", request.url.encodedPath)
            assertEquals("{}", request.bodyText())
            assertEquals("Bearer synthetic", request.header("Authorization"))
            assertEquals(if (!automatic && attempt == 1) null else "1", request.header("X-Remoe-Reconnect"))
            assertEquals(!automatic && attempt == 1, request.body?.isOneShot())
        }
    }

    @Test fun onlyExactFirstManualBusyConflictCanBecomeAConfirmation() {
        val token = "Aa0_-".padEnd(32, 'x')
        assertNotNull(confirmation(token))
        assertNull(confirmation(token, code = 200))
        assertNull(confirmation(token, code = 401))
        assertNull(confirmation(token, reconnect = true))
        assertNull(confirmation(token, error = "Host is already in use!"))
        assertNull(confirmation(token, error = null))
        listOf(null, 123, token.dropLast(1), token + "x", token + 10.toChar(), "/" + token.drop(1), "é" + token.drop(1)).forEach {
            assertNull(confirmation(it))
        }
    }

    @Test fun confirmedCredentialIsBoundAndConsumedOnlyOnce() {
        val token = "Aa0_-".padEnd(32, 'x')
        val confirmation = checkNotNull(confirmation(token))
        assertFalse(confirmation.toString().contains(token))
        val request = checkNotNull(confirmation.consumeRequest())
        assertEquals("POST", request.method)
        assertEquals("/tenant/api/client/hosts/host%2F%E4%BE%8B/takeover", request.url.encodedPath)
        assertNull(request.url.query)
        assertFalse(request.toString().contains(token))
        assertEquals("Bearer original-login", request.header("Authorization"))
        assertNull(request.header("X-Remoe-Reconnect"))
        assertTrue(checkNotNull(request.body).isOneShot())
        assertEquals("""{"takeoverId":"$token"}""", request.bodyText())
        assertNull(confirmation.consumeRequest())
    }

    @Test fun dismissedOrInvalidatedConfirmationCannotBeSubmitted() {
        val confirmation = checkNotNull(confirmation("x".repeat(32)))
        confirmation.discard()
        assertNull(confirmation.consumeRequest())
    }

    private fun confirmation(token: Any?, code: Int = 409, reconnect: Boolean = false, error: Any? = MANAGED_HOST_BUSY) =
        ManagedHostConnectResult.Confirmation.fromConflict(code, reconnect, error, token, site, "host/例", "original-login")

    @Test fun onlyTheExactReplacementCloseIsTerminal() {
        assertTrue(isManagedConnectionReplacement(4001, "Replaced by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4000, "Replaced by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4001, "Reclaimed by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4001, "Host disconnected"))
        assertFalse(isManagedConnectionReplacement(4001, "Invite expired"))
    }

    private fun Request.bodyText(): String = Buffer().also { checkNotNull(body).writeTo(it) }.readUtf8()
}
