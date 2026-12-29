package top.ozaoza.remoe.binding

import android.content.Context
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull

/**
 * 「本机绑定到哪台信令服务器」的选择规则。
 *
 * 抽成纯函数是为了能单测 —— [ServerSettingsStore] 需要 Context，测不了；
 * 而"该用哪个地址"这件事本身不该依赖 Android。
 */
object ServerSelection {
    /** 有记录就用记录，没有才回退到兜底地址。 */
    fun resolve(stored: HttpUrl?, fallback: HttpUrl): HttpUrl = stored ?: fallback

    /** 存储的字符串 → HttpUrl；空或非法一律返回 null（当作没有记录）。 */
    fun decode(stored: String?): HttpUrl? =
        stored?.trim()?.takeIf { it.isNotEmpty() }?.toHttpUrlOrNull()

    /** 与绑定二维码同一套约束：只接受 HTTPS，且不带用户名/密码。 */
    fun validate(server: HttpUrl): Boolean =
        server.scheme == "https" && server.username.isEmpty() && server.password.isEmpty()
}

/**
 * 记住本机绑定到了哪台信令服务器。
 *
 * 背景（2026-10-08）
 * -----------------
 * 绑定二维码里本来就带服务器地址（`remoe://bind?v=1&server=...&token=...`，
 * 见 [BindInviteParser]），`claim` 和后续的设备注册也都用 [BindInvite.server]。
 * 但**绑定之后**的 refresh / hosts / connectHost / login / logout 却用的是
 * [AndroidBindingClient.DEFAULT_SERVER] 这个硬编码地址 —— 于是"扫了 A 服务器的码、
 * 后续却去 B 服务器要数据"，两套服务器对不上，表现是绑定成功但看不到自己的电脑。
 *
 * 现在把扫码得到的地址存下来，让后续请求跟着它走；
 * `DEFAULT_SERVER` 退化成「首次尚未绑定任何服务器」时的兜底值。
 */
class ServerSettingsStore(context: Context) {
    private val preferences =
        context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    /** 当前记录的服务器；没有记录时返回 null（由调用方回退到兜底地址）。 */
    fun current(): HttpUrl? = ServerSelection.decode(preferences.getString(KEY_SERVER, null))

    /**
     * 记住服务器地址。只接受通过 [ServerSelection.validate] 的地址 ——
     * 宁可退回兜底，也不要把一个 http 或不带域名的地址持久化下来。
     */
    fun save(server: HttpUrl) {
        if (!ServerSelection.validate(server)) return
        preferences.edit().putString(KEY_SERVER, server.toString()).apply()
    }

    /** 清掉记录（下次会退回兜底地址）。预留给将来的"切换服务器"。 */
    fun clear() {
        preferences.edit().remove(KEY_SERVER).apply()
    }

    private companion object {
        const val PREFERENCES_NAME = "remoe_server"
        const val KEY_SERVER = "signal_server_v1"
    }
}
