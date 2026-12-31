package top.ozaoza.remoe.binding

import okhttp3.HttpUrl.Companion.toHttpUrl
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「本机该用哪台信令服务器」的选择规则。
 *
 * 2026-10-08：绑定二维码里本来就带服务器地址，但绑定之后的请求却用硬编码的
 * DEFAULT_SERVER —— 扫了 A 服务器的码、后续去 B 服务器要数据。这里守住"跟着记录走"。
 */
class ServerSelectionTest {
    private val fallback = "https://fallback.example/".toHttpUrl()
    private val bound = "https://signal.example/".toHttpUrl()

    // ---- resolve：有记录就用记录，没有才兜底 ----

    @Test
    fun prefersRecordedServerOverFallback() {
        assertEquals(bound, ServerSelection.resolve(bound, fallback))
    }

    @Test
    fun fallsBackOnlyWhenNothingRecorded() {
        assertEquals(fallback, ServerSelection.resolve(null, fallback))
    }

    // ---- decode：脏数据一律当作"没有记录"，绝不产生一个坏地址 ----

    @Test
    fun decodesPlainHttpsAddress() {
        assertEquals(bound, ServerSelection.decode("https://signal.example"))
    }

    @Test
    fun decodesTrimmedAddress() {
        assertEquals(bound, ServerSelection.decode("  https://signal.example  "))
    }

    @Test
    fun treatsMissingOrBlankAsNoRecord() {
        assertNull(ServerSelection.decode(null))
        assertNull(ServerSelection.decode(""))
        assertNull(ServerSelection.decode("   "))
    }

    @Test
    fun treatsUnparsableAsNoRecord() {
        assertNull(ServerSelection.decode("not a url"))
        assertNull(ServerSelection.decode("signal.example"))
        assertNull(ServerSelection.decode("remoe://bind?v=1"))
    }

    // ---- validate：与绑定二维码同一套约束（HTTPS、无凭据） ----

    @Test
    fun acceptsPlainHttpsOrigin() {
        assertTrue(ServerSelection.validate(bound))
        assertTrue(ServerSelection.validate("https://signal.example/".toHttpUrl()))
    }

    @Test
    fun rejectsCleartext() {
        assertFalse(ServerSelection.validate("http://signal.example/".toHttpUrl()))
    }

    @Test
    fun rejectsEmbeddedCredentials() {
        assertFalse(ServerSelection.validate("https://user:pass@signal.example/".toHttpUrl()))
    }
}
