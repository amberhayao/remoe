package top.ozaoza.remoe.clipboard

import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.PersistableBundle
import android.text.TextUtils
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.util.concurrent.atomic.AtomicBoolean
import top.ozaoza.remoe.protocol.Protocol
import kotlin.math.roundToInt

internal class ClipboardPanel(private val context: Context) {
    private class OpenPanel(
        val dialog: AlertDialog,
        val clipboard: SessionClipboard,
        val toggleHistory: Button,
        val receivedItems: LinearLayout,
    )

    private val handler = Handler(Looper.getMainLooper())
    private val refreshPending = AtomicBoolean()
    private var openPanel: OpenPanel? = null

    fun show(clipboard: SessionClipboard, send: (String) -> Boolean) {
        if (!clipboard.isAvailable()) {
            message("剪贴板通道尚未就绪")
            return
        }
        dismiss()
        val sendButton = Button(context).apply { text = "发送手机剪贴板到电脑" }
        val toggle = Button(context)
        val items = column()
        val content = column().apply {
            val padding = (16 * resources.displayMetrics.density).roundToInt()
            setPadding(padding, 0, padding, 0)
            addView(sendButton)
            addView(toggle)
            addView(TextView(context).apply {
                text = "历史默认关闭，只保留电脑最近发来的一条文本。开启后仅记录本次连接后续收到的文本；不会自动复制到手机。"
            })
            addView(items)
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle("剪贴板")
            .setView(ScrollView(context).apply { addView(content) })
            .setNegativeButton("关闭", null)
            .create()
        dialog.window?.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val panel = OpenPanel(dialog, clipboard, toggle, items)
        openPanel = panel
        dialog.setOnDismissListener {
            panel.receivedItems.removeAllViews()
            if (openPanel === panel) openPanel = null
        }
        sendButton.setOnClickListener {
            if (openPanel === panel && clipboard.isAvailable()) sendPhoneClipboard(send)
        }
        toggle.setOnClickListener {
            if (openPanel !== panel) return@setOnClickListener
            val enabled = clipboard.snapshot().historyEnabled
            clipboard.setHistoryEnabled(!enabled)
            render(panel)
        }
        dialog.show()
        render(panel)
    }

    /** Notifications from WebRTC carry no clipboard content and share a single UI refresh. */
    fun onClipboardChanged() {
        if (!refreshPending.compareAndSet(false, true)) return
        handler.post {
            refreshPending.set(false)
            openPanel?.let(::render)
        }
    }

    fun dismiss() {
        val panel = openPanel ?: return
        openPanel = null
        panel.receivedItems.removeAllViews()
        panel.dialog.dismiss()
    }

    private fun render(panel: OpenPanel) {
        val snapshot = panel.clipboard.snapshot()
        if (!snapshot.available) {
            if (openPanel === panel) dismiss()
            return
        }
        panel.toggleHistory.text = if (snapshot.historyEnabled) "关闭并清空本次历史" else "开启本次历史"
        panel.receivedItems.removeAllViews()
        if (snapshot.items.isEmpty()) {
            panel.receivedItems.addView(TextView(context).apply { text = "尚未收到电脑剪贴板文本" })
        }
        for (item in snapshot.items) {
            panel.receivedItems.addView(TextView(context).apply {
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                text = item.preview
            })
            panel.receivedItems.addView(Button(context).apply {
                text = "复制到手机"
                setOnClickListener {
                    if (openPanel !== panel) return@setOnClickListener
                    val selected = panel.clipboard.textForCopy(item.id)
                    if (selected == null) message("这条文本已不可用") else copyToPhone(selected)
                }
            })
        }
    }

    private fun column() = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }

    private fun phoneClipboard(): ClipboardManager = context.getSystemService(ClipboardManager::class.java)

    private fun sendPhoneClipboard(send: (String) -> Boolean) {
        val clipboard = phoneClipboard()
        val description = runCatching { clipboard.primaryClipDescription }.getOrNull()
        if (description?.isSensitive() == true) {
            message("已标记为私密的手机剪贴板不会发送")
            return
        }
        val clip = runCatching { clipboard.primaryClip }.getOrNull()
        if (clip == null) {
            message("没有可读取的手机剪贴板文本")
            return
        }
        // The system clipboard may change between querying metadata and retrieving the item.
        if (clip.description.isSensitive()) {
            message("已标记为私密的手机剪贴板不会发送")
            return
        }
        val item = if (clip.itemCount == 1) clip.getItemAt(0) else null
        val text = item?.takeIf { it.uri == null && it.intent == null }?.text
        if (!clip.description.hasMimeType(ClipDescription.MIMETYPE_TEXT_PLAIN) || text == null ||
            text.length > Protocol.MAX_CLIPBOARD_TEXT_SIZE
        ) {
            message("仅支持一条普通文本（最多 1 MiB）")
            return
        }
        val value = text.toString()
        if (clipboardUtf8Size(value) == null) {
            message("文本为空、过大或包含不支持的字符")
            return
        }
        if (send(value)) message("文本已提交到发送通道") else message("发送失败，请检查连接")
    }

    private fun ClipDescription.isSensitive() = extras?.getBoolean(SENSITIVE_CLIP) == true

    private fun copyToPhone(text: String) {
        val copied = runCatching {
            val clip = ClipData.newPlainText("远程剪贴板", text)
            // CLIP carries no sensitivity metadata. Suppress Android previews for all remote text.
            clip.description.extras = PersistableBundle().apply { putBoolean(SENSITIVE_CLIP, true) }
            phoneClipboard().setPrimaryClip(clip)
        }.isSuccess
        message(if (copied) "已复制到手机" else "复制到手机失败")
    }

    private fun message(text: String) = Toast.makeText(context, text, Toast.LENGTH_SHORT).show()

    private companion object {
        // The public ClipDescription constant was added in API 33; Android uses this same key.
        const val SENSITIVE_CLIP = "android.content.extra.IS_SENSITIVE"
    }
}
