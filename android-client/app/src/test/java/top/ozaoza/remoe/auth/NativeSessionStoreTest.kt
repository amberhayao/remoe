package top.ozaoza.remoe.auth

import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class NativeSessionStoreTest {
    private val fallback = "https://default.example/".toHttpUrl()
    private val first = "https://first.example/".toHttpUrl()
    private val next = "https://next.example:8443/".toHttpUrl()
    private val oldTokens = NativeTokens("access-first", "refresh-first", 300)
    private val nextTokens = NativeTokens("access-next", "refresh-next", 300)

    @Test fun legacyAddressRequiresConfirmationAndNeverSuppliesLegacyCredentials() {
        val persistence = Memory(StoredNativeSession(null, null, first.toString(), true))
        val store = store(persistence) { error("Legacy ciphertext must not be decrypted") }
        val scope = store.current()

        assertEquals(first, scope.server)
        assertTrue(store.requiresTargetConfirmation(scope))
        assertTrue(store.requiresLoginAfterUpgrade())
        assertNull(store.refresh(scope))
        assertNull(store.access(scope))
        assertEquals(0, persistence.writes)
    }

    @Test fun invalidSavedTargetsCannotAttachCiphertextToFallbackOrLegacyServer() {
        for (legacy in listOf("http://insecure.example/", first.toString())) {
            val persistence = Memory(StoredNativeSession("https://user@invalid.example/", "untrusted", legacy, true))
            val store = store(persistence) { error("Unscoped ciphertext must not be decrypted") }
            assertEquals(if (legacy == first.toString()) first else fallback, store.current().server)
            assertNull(store.refresh(store.current()))
            assertTrue(store.requiresLoginAfterUpgrade())
        }
    }

    @Test fun pendingFailureOrInvalidTokensDoNotChangeVerifiedSession() {
        val persistence = Memory()
        val store = store(persistence)
        assertTrue(store.completeBinding(store.beginBinding(first), oldTokens))
        val scope = store.current()
        val abandoned = store.beginBinding(next)
        assertSame(scope, store.current())
        assertEquals(oldTokens.refreshToken, store.refresh(scope)?.token)
        assertEquals(1, persistence.writes)

        store.abandonBinding(abandoned)
        assertFalse(store.completeBinding(abandoned, nextTokens))
        val malformed = store.beginBinding(next)
        assertThrows(IllegalArgumentException::class.java) {
            store.completeBinding(malformed, nextTokens.copy(refreshToken = ""))
        }
        assertSame(scope, store.current())
        assertEquals(oldTokens.accessToken, store.access(scope)?.token)
        assertEquals(first.toString(), persistence.value.server)
        assertEquals(1, persistence.writes)
    }

    @Test fun winningRegistrationPersistsNewIssuerAndRejectsLateCallbacks() {
        val persistence = Memory()
        val store = store(persistence)
        assertTrue(store.completeBinding(store.beginBinding(first), oldTokens))
        val original = store.current()
        val originalAccess = checkNotNull(store.access(original))
        val originalRefresh = checkNotNull(store.refresh(original))
        val losing = store.beginBinding(fallback)
        val winning = store.beginBinding(next)

        assertFalse(store.completeBinding(losing, oldTokens))
        assertTrue(store.completeBinding(winning, nextTokens))
        assertFalse(store.completeBinding(losing, oldTokens))
        assertFalse(store.completeLogin(original, oldTokens))
        assertNull(store.updateAccess(original, "stale-refresh-response", 300))
        assertNull(store.clear(original, cancelBinding = true))
        assertNull(store.access(original))
        assertNull(store.refresh(original))
        assertEquals(first, originalAccess.scope.server)
        assertEquals(first, originalRefresh.scope.server)

        val restarted = store(persistence)
        assertEquals(next, restarted.current().server)
        assertEquals(nextTokens.refreshToken, restarted.refresh(restarted.current())?.token)
        assertNull(restarted.access(restarted.current()))
        assertEquals(2, persistence.writes)
    }

    @Test fun logoutInvalidatesPendingWorkButRetainsVerifiedLoginTarget() {
        val persistence = Memory()
        val store = store(persistence)
        assertTrue(store.completeBinding(store.beginBinding(first), oldTokens))
        val signedIn = store.current()
        val pending = store.beginBinding(next)
        val loggedOut = checkNotNull(store.clear(signedIn, cancelBinding = true))

        assertFalse(store.completeBinding(pending, nextTokens))
        assertFalse(store.completeLogin(signedIn, oldTokens))
        assertNull(store.updateAccess(signedIn, oldTokens.accessToken, 300))
        assertNull(store.refresh(loggedOut))
        assertTrue(store.completeLogin(loggedOut, nextTokens))
        assertNull(store.clear(loggedOut))
        assertEquals(first, store.current().server)
        assertEquals(nextTokens.refreshToken, store.refresh(store.current())?.token)
    }

    private fun store(persistence: Memory, decrypt: (String) -> String = { it.removePrefix("cipher:") }) =
        NativeSessionStore(persistence, fallback, { "cipher:$it" }, decrypt)

    private class Memory(
        var value: StoredNativeSession = StoredNativeSession(null, null, null, false),
    ) : NativeSessionPersistence {
        var writes = 0
        override fun read() = value
        override fun write(server: HttpUrl?, encryptedRefresh: String?) {
            writes++
            value = StoredNativeSession(server?.toString(), encryptedRefresh, value.legacyServer, false)
        }
    }
}
