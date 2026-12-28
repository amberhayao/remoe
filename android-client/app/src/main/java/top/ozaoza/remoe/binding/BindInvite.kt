package top.ozaoza.remoe.binding

import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import java.net.URI
import java.net.URLDecoder
import java.nio.charset.StandardCharsets

data class BindInvite(val server: HttpUrl, val token: String)

internal object BindingServer {
    fun parse(value: String?): HttpUrl? {
        val candidate = value?.trim() ?: return null
        val uri = runCatching { URI(candidate) }.getOrNull() ?: return null
        if (!uri.scheme.equals("https", ignoreCase = true) || uri.host == null ||
            uri.rawUserInfo != null || uri.rawQuery != null || uri.rawFragment != null ||
            uri.rawAuthority.endsWith(':')
        ) return null
        return candidate.toHttpUrlOrNull()?.takeIf(::isValid)
    }

    fun isValid(server: HttpUrl): Boolean =
        server.isHttps && server.username.isEmpty() && server.password.isEmpty() &&
            server.query == null && server.fragment == null
}

object BindInviteParser {
    private val tokenPattern = Regex("^[A-Za-z0-9_-]{32,256}$")

    fun parse(value: String): BindInvite {
        val uri = try {
            URI(value.trim())
        } catch (_: Exception) {
            throw IllegalArgumentException("这不是有效的 remoe 绑定二维码")
        }
        val query = mutableMapOf<String, String>()
        for (part in uri.rawQuery.orEmpty().split('&').filter { it.isNotEmpty() }) {
            val pair = part.split('=', limit = 2)
            val key = decode(pair[0])
            require(query.put(key, decode(pair.getOrElse(1) { "" })) == null) {
                "绑定二维码包含重复字段"
            }
        }
        require(uri.scheme == "remoe" && uri.rawAuthority == "bind" && uri.rawFragment == null &&
            uri.rawPath in listOf("", "/") && query["v"] == "1"
        ) {
            "这不是有效的 remoe 绑定二维码"
        }
        val server = BindingServer.parse(query["server"])
            ?: throw IllegalArgumentException("绑定服务器地址必须使用 HTTPS，且不得包含用户信息、查询或片段")
        val token = query["token"].orEmpty()
        require(tokenPattern.matches(token)) { "绑定令牌无效" }
        return BindInvite(server, token)
    }

    private fun decode(value: String): String =
        URLDecoder.decode(value, StandardCharsets.UTF_8.name())
}
