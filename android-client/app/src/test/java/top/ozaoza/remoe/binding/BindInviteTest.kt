package top.ozaoza.remoe.binding

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class BindInviteTest {
    private val token = "abcdefghijklmnopqrstuvwxyz_ABCDEFGHIJKLMN1234"

    @Test
    fun parsesVersionedHttpsInvite() {
        val invite = BindInviteParser.parse(
            "remoe://bind?v=1&server=https%3A%2F%2Fremoe.example&token=$token",
        )
        assertEquals("https://remoe.example/", invite.server.toString())
        assertEquals(token, invite.token)
    }

    @Test
    fun rejectsCleartextAndForeignSchemes() {
        assertThrows(IllegalArgumentException::class.java) {
            BindInviteParser.parse(
                "remoe://bind?v=1&server=http%3A%2F%2Fremoe.example&token=$token",
            )
        }
        assertThrows(IllegalArgumentException::class.java) {
            BindInviteParser.parse("https://remoe.example/?token=$token")
        }
    }

    @Test fun acceptsCanonicalHttpsAddressWithCustomPortAndBasePath() {
        val invite = BindInviteParser.parse(qr("HTTPS://Setup.Example:8443/remoe/"))
        assertEquals("https://setup.example:8443/remoe/", invite.server.toString())
    }

    @Test fun rejectsAmbiguousOrUnsafeServersAndDuplicateFields() {
        for (server in listOf(
            "https://example.org?token=x", "https://example.org/#fragment", "https://user@example.org/",
            "https://@example.org/", "https://example.org:65536/", "https://example.org:/",
            "https:example.org", """https://good.example\@bad.example/""", "https://example.org/ new",
        )) {
            assertThrows(server, IllegalArgumentException::class.java) { BindInviteParser.parse(qr(server)) }
        }
        assertThrows(IllegalArgumentException::class.java) {
            BindInviteParser.parse(qr("https://first.example/") + "&%73erver=https%3A%2F%2Fsecond.example")
        }
    }

    private fun qr(server: String) = "remoe://bind?v=1&server=" +
        java.net.URLEncoder.encode(server, "UTF-8") + "&token=$token"
}
