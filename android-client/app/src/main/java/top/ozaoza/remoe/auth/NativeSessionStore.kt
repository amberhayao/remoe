package top.ozaoza.remoe.auth

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import okhttp3.HttpUrl
import top.ozaoza.remoe.binding.BindingServer
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

data class NativeTokens(
    val accessToken: String,
    val refreshToken: String,
    val expiresIn: Int,
)

internal class NativeSessionScope(val server: HttpUrl)
internal class NativeBindingAttempt(val server: HttpUrl)
internal class NativeAccess(val scope: NativeSessionScope, val token: String, val expiresAt: Long)
internal class NativeRefresh(val scope: NativeSessionScope, val token: String)

internal data class StoredNativeSession(
    val server: String?,
    val refreshCiphertext: String?,
    val legacyServer: String?,
    val hasLegacyRefresh: Boolean,
)

internal interface NativeSessionPersistence {
    fun read(): StoredNativeSession
    fun write(server: HttpUrl?, encryptedRefresh: String?)
}

internal class NativeSessionStore(
    private val persistence: NativeSessionPersistence,
    private val fallback: HttpUrl,
    private val encrypt: (String) -> String,
    private val decrypt: (String) -> String,
) {
    constructor(context: Context, fallback: HttpUrl) : this(
        PreferencesNativeSession(context), fallback, NativeRefreshCipher::encrypt, NativeRefreshCipher::decrypt,
    )

    private var scope: NativeSessionScope
    private var confirmedServer: Boolean
    private var refreshCiphertext: String?
    private var upgradeRequiresLogin: Boolean
    private var access: NativeAccess? = null
    private var pendingBinding: NativeBindingAttempt? = null

    init {
        require(BindingServer.isValid(fallback))
        val stored = persistence.read()
        val confirmed = BindingServer.parse(stored.server)
        scope = NativeSessionScope(confirmed ?: BindingServer.parse(stored.legacyServer) ?: fallback)
        confirmedServer = confirmed != null
        // A legacy address is a login hint only; it never establishes a ciphertext's issuer.
        refreshCiphertext = if (confirmedServer) stored.refreshCiphertext else null
        upgradeRequiresLogin = refreshCiphertext == null && (stored.hasLegacyRefresh ||
            stored.refreshCiphertext != null || stored.legacyServer != null || stored.server != null && !confirmedServer)
    }

    @Synchronized fun current(): NativeSessionScope = scope

    @Synchronized fun isCurrent(expected: NativeSessionScope): Boolean = scope === expected

    @Synchronized fun requiresLoginAfterUpgrade(): Boolean = upgradeRequiresLogin

    @Synchronized fun requiresTargetConfirmation(expected: NativeSessionScope): Boolean =
        scope === expected && !confirmedServer && expected.server != fallback

    @Synchronized fun beginBinding(server: HttpUrl): NativeBindingAttempt {
        require(BindingServer.isValid(server))
        return NativeBindingAttempt(server).also { pendingBinding = it }
    }

    @Synchronized fun isPending(attempt: NativeBindingAttempt): Boolean = pendingBinding === attempt

    @Synchronized fun abandonBinding(attempt: NativeBindingAttempt) {
        if (pendingBinding === attempt) pendingBinding = null
    }

    @Synchronized fun completeBinding(attempt: NativeBindingAttempt, tokens: NativeTokens): Boolean {
        if (pendingBinding !== attempt) return false
        save(attempt.server, tokens)
        pendingBinding = null
        return true
    }

    @Synchronized fun completeLogin(expected: NativeSessionScope, tokens: NativeTokens): Boolean {
        if (scope !== expected) return false
        save(expected.server, tokens)
        return true
    }

    @Synchronized fun access(expected: NativeSessionScope): NativeAccess? =
        access?.takeIf { scope === expected && it.expiresAt > System.currentTimeMillis() + 30_000L }

    @Synchronized fun refresh(expected: NativeSessionScope): NativeRefresh? {
        if (scope !== expected) return null
        return refreshCiphertext?.let { encrypted ->
            runCatching { decrypt(encrypted) }.getOrNull()?.takeIf { it.isNotBlank() }
        }?.let { NativeRefresh(expected, it) }
    }

    @Synchronized fun updateAccess(expected: NativeSessionScope, token: String, expiresIn: Int): NativeAccess? {
        if (scope !== expected) return null
        return newAccess(expected, token, expiresIn).also { access = it }
    }

    @Synchronized fun clear(
        expected: NativeSessionScope,
        cancelBinding: Boolean = false,
    ): NativeSessionScope? {
        if (scope !== expected) return null
        persistence.write(if (confirmedServer) scope.server else null, null)
        access = null
        refreshCiphertext = null
        upgradeRequiresLogin = false
        if (cancelBinding) pendingBinding = null
        return NativeSessionScope(scope.server).also { scope = it }
    }

    private fun save(server: HttpUrl, tokens: NativeTokens) {
        val nextScope = NativeSessionScope(server)
        val nextAccess = newAccess(nextScope, tokens.accessToken, tokens.expiresIn)
        require(tokens.refreshToken.isNotBlank()) { "服务器返回的刷新令牌无效" }
        val nextRefresh = encrypt(tokens.refreshToken)
        persistence.write(server, nextRefresh)
        scope = nextScope
        access = nextAccess
        refreshCiphertext = nextRefresh
        confirmedServer = true
        upgradeRequiresLogin = false
    }

    private fun newAccess(expected: NativeSessionScope, token: String, expiresIn: Int): NativeAccess {
        require(token.isNotBlank() && expiresIn > 0) { "服务器返回的访问令牌无效" }
        return NativeAccess(expected, token, System.currentTimeMillis() + expiresIn * 1_000L)
    }
}

internal class PreferencesNativeSession(context: Context) : NativeSessionPersistence {
    private val preferences = context.getSharedPreferences("native_session", Context.MODE_PRIVATE)
    private val legacy = context.getSharedPreferences("remoe_server", Context.MODE_PRIVATE)

    override fun read(): StoredNativeSession {
        val values = preferences.all
        return StoredNativeSession(
            server = values[SERVER_KEY] as? String,
            refreshCiphertext = values[SCOPED_REFRESH_KEY] as? String,
            legacyServer = legacy.all["signal_server_v1"] as? String,
            hasLegacyRefresh = values.containsKey(LEGACY_REFRESH_KEY),
        )
    }

    override fun write(server: HttpUrl?, encryptedRefresh: String?) {
        require(encryptedRefresh == null || server != null)
        // Persist the verified server and its encrypted refresh token in the same editor.
        preferences.edit()
            .putString(SERVER_KEY, server?.toString())
            .putString(SCOPED_REFRESH_KEY, encryptedRefresh)
            .remove(LEGACY_REFRESH_KEY)
            .apply()
    }

    private companion object {
        const val SERVER_KEY = "verified_server_v1"
        const val SCOPED_REFRESH_KEY = "scoped_refresh_ciphertext_v1"
        const val LEGACY_REFRESH_KEY = "refresh_ciphertext_v1"
    }
}

private object NativeRefreshCipher {
    fun encrypt(value: String): String {
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.ENCRYPT_MODE, secretKey())
        val payload = cipher.iv + cipher.doFinal(value.toByteArray(Charsets.UTF_8))
        return Base64.encodeToString(payload, Base64.NO_WRAP)
    }

    fun decrypt(value: String): String {
        val payload = Base64.decode(value, Base64.NO_WRAP)
        require(payload.size > IV_BYTES)
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.DECRYPT_MODE, secretKey(), GCMParameterSpec(128, payload, 0, IV_BYTES))
        return cipher.doFinal(payload, IV_BYTES, payload.size - IV_BYTES).toString(Charsets.UTF_8)
    }

    private fun secretKey(): SecretKey {
        val keyStore = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (keyStore.getKey(KEY_ALIAS, null) as? SecretKey)?.let { return it }
        return KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(
                KEY_ALIAS,
                KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT,
            ).setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build())
            generateKey()
        }
    }

    private const val KEY_ALIAS = "remoe_native_refresh_v1"
    private const val TRANSFORMATION = "AES/GCM/NoPadding"
    private const val IV_BYTES = 12
}
