package top.ozaoza.remoe.binding

import android.app.AlertDialog
import android.content.Context
import okhttp3.Call

/** One managed request or confirmation at a time, owned by the current Activity attempt. */
internal class ManagedHostConnector(
    private val context: Context,
    private val client: AndroidBindingClient,
    private val postUi: (() -> Unit) -> Unit,
    private val withAccess: (() -> Boolean, (Throwable) -> Unit, (String) -> Unit) -> Unit,
) {
    private var call: Call? = null
    private var dialog: AlertDialog? = null

    fun request(
        hostId: String,
        operation: ManagedHostRequest,
        current: () -> Boolean,
        onInvite: (ManagedHostInvite) -> Unit,
        onEnd: (message: String, error: Boolean) -> Unit,
    ) {
        if (!current()) return
        val fail: (Throwable) -> Unit = { error ->
            val message = when {
                operation is ManagedHostRequest.Resume -> RECOVERY_FAILED
                (error as? BindingHttpFailure)?.code == "connection-changed" ->
                    "连接已变化，未接管。请重新选择电脑。"
                else -> "请求连接失败：${error.message ?: "未知错误"}"
            }
            onEnd(message, true)
        }
        withAccess(current, fail) { token ->
            call = client.connectHost(hostId, token, operation) { result ->
                postUi resultUi@{
                    if (!current()) return@resultUi
                    call = null
                    result.onSuccess(onInvite).onFailure { error ->
                        val target = (error as? BindingHttpFailure)?.takeoverTarget(operation)
                        if (target == null) fail(error)
                        else confirm(
                            onCancel = { onEnd("未接管现有连接。", false) },
                            onConfirm = {
                                request(hostId, ManagedHostRequest.Takeover(target), current, onInvite, onEnd)
                            },
                        )
                    }
                }
            }
        }
    }

    private fun confirm(onCancel: () -> Unit, onConfirm: () -> Unit) {
        dialog = AlertDialog.Builder(context)
            .setTitle("电脑正在被使用")
            .setMessage("接管会断开当前连接。是否接管刚才检测到的这次连接？")
            .setNegativeButton(android.R.string.cancel) { _, _ -> onCancel() }
            .setPositiveButton("接管") { _, _ ->
                dialog = null
                onConfirm()
            }
            .setOnCancelListener { onCancel() }
            .show()
    }

    fun cancel() {
        call?.cancel()
        call = null
        dialog?.dismiss()
        dialog = null
    }

    companion object {
        const val RECOVERY_FAILED = "无法确认可安全恢复，请在「我的电脑」中点按电脑重新连接。"
    }
}
