package top.ozaoza.remoe.clipboard

import android.app.AlertDialog
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.result.contract.ActivityResultContracts

internal class FileClipboardPanel(
    private val activity: ComponentActivity,
    private val current: () -> SessionFileClipboard?,
) {
    private class OpenPanel(
        val owner: SessionFileClipboard, val dialog: AlertDialog, val send: Button, val cancel: Button,
        val save: Button, val discard: Button, val details: TextView, val status: TextView,
        val selected: TextView, val confirm: Button, val clear: Button,
    ) {
        var shownOffer: FileClipboardInbox.Offer? = null
        var shownSource: SessionFileClipboard.Source? = null
    }
    private var panel: OpenPanel? = null
    private var picking: SessionFileClipboard? = null
    private var saving: Pair<SessionFileClipboard, FileClipboardInbox.Offer>? = null
    private val choose = activity.registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val owner = picking
        picking = null
        if (uri != null && owner != null && current() === owner) {
            if (owner.select(uri)) show() else message("当前不能发送文件")
        }
    }
    private val create = activity.registerForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream"),
    ) { uri ->
        val decision = saving
        saving = null
        if (uri != null && (decision == null || current() !== decision.first || !decision.first.save(decision.second, uri))) {
            SessionFileClipboard.discardDestination(activity, uri)
            message("该文件已不可用")
        }
    }

    fun show() {
        val owner = current()?.takeIf { it.ready } ?: return
        dismiss()
        val details = TextView(activity)
        val status = TextView(activity)
        val selected = TextView(activity)
        val confirm = button("确认发送到电脑") {
            val source = panel?.shownSource ?: return@button
            if (!owner.sendSelected(source)) message("当前不能发送文件")
        }
        val clear = button("清除选择") { panel?.shownSource?.let(owner::clearSelection) }
        val send = button("选择一个文件…") {
            if (current() !== owner || !owner.ready || picking != null) return@button
            picking = owner
            try {
                choose.launch(arrayOf("*/*"))
            } catch (_: android.content.ActivityNotFoundException) {
                picking = null
                message("无法打开系统文件选择器")
            }
        }
        val cancel = button("取消发送") { owner.cancelSend() }
        val save = button("另存为…") {
            if (current() !== owner || saving != null) return@button
            val offer = panel?.shownOffer?.takeIf { owner.pending === it } ?: return@button
            saving = owner to offer
            try {
                create.launch(offer.name)
            } catch (_: android.content.ActivityNotFoundException) {
                saving = null
                message("无法打开系统文件选择器")
            }
        }
        val discard = button("丢弃") { panel?.shownOffer?.let(owner::discard) }
        val column = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            val padding = (16 * resources.displayMetrics.density).toInt()
            setPadding(padding, 0, padding, 0)
            listOf(send, selected, confirm, clear, cancel, details, save, discard, status).forEach { addView(it) }
        }
        val dialog = AlertDialog.Builder(activity)
            .setTitle("文件收发（单文件，最大 64 MiB）")
            .setView(column)
            .setNegativeButton("关闭", null)
            .create()
        dialog.window?.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        panel = OpenPanel(owner, dialog, send, cancel, save, discard, details, status, selected, confirm, clear)
        dialog.setOnDismissListener { if (panel?.dialog === dialog) panel = null }
        dialog.show()
        refresh()
    }

    fun refresh() {
        val views = panel ?: return
        val owner = views.owner
        if (current() !== owner || !owner.ready) {
            dismiss()
            return
        }
        val source = owner.selected
        views.shownSource = source
        views.send.isEnabled = !owner.sending && !owner.selecting
        views.selected.text = source?.let { describe(it.name, it.size) }.orEmpty()
        views.selected.visibility = if (source == null) View.GONE else View.VISIBLE
        views.confirm.visibility = views.selected.visibility
        views.clear.visibility = views.selected.visibility
        views.cancel.visibility = if (owner.sending) View.VISIBLE else View.GONE
        val offer = owner.pending
        views.shownOffer = offer
        views.details.text = when {
            owner.saving -> "正在处理接收的文件…"
            offer == null -> "尚未收到电脑文件；收到后由你决定是否另存。"
            else -> describe(offer.name, offer.size)
        }
        views.save.visibility = if (offer != null && !owner.saving) View.VISIBLE else View.GONE
        views.discard.visibility = views.save.visibility
        val sendStatus = when (owner.sendResult) {
            SessionFileClipboard.Result.SENT -> "文件已排入发送队列，等待电脑确认。"
            SessionFileClipboard.Result.PUBLISHED -> "文件已复制到电脑剪贴板。"
            SessionFileClipboard.Result.REJECTED -> "电脑未将文件复制到剪贴板。"
            SessionFileClipboard.Result.FAILED -> "无法读取或发送文件。"
            else -> when {
                owner.sending -> "正在发送…"
                owner.selecting -> "正在读取所选文件的名称和大小…"
                else -> null
            }
        }
        val saveStatus = when (owner.saveResult) {
            SessionFileClipboard.Result.FAILED -> "无法保存文件。"
            SessionFileClipboard.Result.SAVED -> "已保存文件。"
            else -> null
        }
        views.status.text = listOfNotNull(sendStatus, saveStatus).joinToString("\n")
    }

    fun dismiss() {
        panel?.dialog?.dismiss()
        panel = null
    }

    private fun button(label: String, action: () -> Unit): Button = Button(activity).apply {
        text = label
        setOnClickListener { action() }
    }

    private fun describe(name: String, size: Long): String {
        val label = name.filterNot { Character.getType(it) == Character.FORMAT.toInt() }
        return "$label（$size 字节）"
    }

    private fun message(text: String) = Toast.makeText(activity, text, Toast.LENGTH_SHORT).show()
}
