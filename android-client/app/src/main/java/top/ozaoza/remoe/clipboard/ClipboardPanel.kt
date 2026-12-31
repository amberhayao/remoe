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
import kotlin.math.roundToInt
import top.ozaoza.remoe.protocol.Protocol

internal class ClipboardPanel(private val context: Context) {
    private class OpenPanel(
        val dialog: AlertDialog,
        val actions: ClipboardPanelActions,
        val toggleHistory: Button,
        val receivedItems: LinearLayout,
    )

    private val handler = Handler(Looper.getMainLooper())
    private val refreshPending = AtomicBoolean()
    private var openPanel: OpenPanel? = null

    /** Called on the main thread from the existing host clipboard panel. */
    fun show(clipboard: SessionClipboard, send: (String) -> Boolean) {
        if (!clipboard.isAvailable()) {
            message("剪贴板通道尚未就绪")
            return
        }
        dismiss()
        val actions = ClipboardPanelActions(clipboard, AndroidPhoneClipboard(context), send)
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
            .setTitle("本次连接的文本剪贴板")
            .setView(ScrollView(context).apply { addView(content) })
            .setNegativeButton("关闭", null)
            .create()
        dialog.window?.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val panel = OpenPanel(dialog, actions, toggle, items)
        openPanel = panel
        dialog.setOnDismissListener {
            panel.receivedItems.removeAllViews()
            if (openPanel === panel) openPanel = null
        }
        sendButton.setOnClickListener {
            if (openPanel === panel) actions.sendPhoneText()?.let(::message)
        }
        toggle.setOnClickListener {
            if (openPanel !== panel) return@setOnClickListener
            actions.toggleHistory()
            render(panel)
        }
        dialog.show()
        render(panel)
    }

    /** WebRTC notifications carry no clipboard content and share a single UI refresh. */
    fun onClipboardChanged() {
        if (!refreshPending.compareAndSet(false, true)) return
        handler.post {
            refreshPending.set(false)
            openPanel?.let(::render)
        }
    }

    /** Called on the main thread when leaving the remote UI or losing the session. */
    fun dismiss() {
        val panel = openPanel ?: return
        openPanel = null
        panel.receivedItems.removeAllViews()
        panel.dialog.dismiss()
    }

    private fun render(panel: OpenPanel) {
        val snapshot = panel.actions.snapshot()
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
                    if (openPanel === panel) message(panel.actions.copyToPhone(item.id))
                }
            })
        }
    }

    private fun column() = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }

    private fun message(text: String) = Toast.makeText(context, text, Toast.LENGTH_SHORT).show()
}

/** Button actions kept independent of Android views so JVM tests can use a fake clipboard. */
internal class ClipboardPanelActions(
    private val clipboard: SessionClipboard,
    private val phoneClipboard: PhoneClipboard,
    private val send: (String) -> Boolean,
) {
    fun snapshot() = clipboard.snapshot()

    fun toggleHistory() = clipboard.setHistoryEnabled(!snapshot().historyEnabled)

    fun sendPhoneText(): String? {
        if (!clipboard.isAvailable()) return null
        if (phoneClipboard.isPrimarySensitive()) return PRIVATE_TEXT
        val clip = phoneClipboard.readPrimary() ?: return "没有可读取的手机剪贴板文本"
        // Metadata and content can come from different clipboard generations.
        if (clip.sensitive) return PRIVATE_TEXT
        val text = clip.plainText
        if (text == null || text.length > Protocol.MAX_CLIPBOARD_TEXT_SIZE) {
            return "仅支持一条普通文本（最多 1 MiB）"
        }
        val value = text.toString()
        if (clipboardUtf8Size(value) == null) return "文本为空、过大或包含不支持的字符"
        return if (send(value)) "文本已提交到发送通道" else "发送失败，请检查连接"
    }

    fun copyToPhone(id: Long): String {
        val text = clipboard.textForCopy(id) ?: return "这条文本已不可用"
        return if (phoneClipboard.copySensitiveText(text)) "已复制到手机" else "复制到手机失败"
    }

    private companion object {
        const val PRIVATE_TEXT = "已标记为私密的手机剪贴板不会发送"
    }
}

internal interface PhoneClipboard {
    data class PrimaryClip(val sensitive: Boolean, val plainText: CharSequence?)

    fun isPrimarySensitive(): Boolean
    fun readPrimary(): PrimaryClip?
    fun copySensitiveText(text: String): Boolean
}

private class AndroidPhoneClipboard(private val context: Context) : PhoneClipboard {
    private fun manager() = context.getSystemService(ClipboardManager::class.java)

    override fun isPrimarySensitive(): Boolean =
        runCatching { manager()?.primaryClipDescription?.isSensitive() }.getOrNull() == true

    override fun readPrimary(): PhoneClipboard.PrimaryClip? {
        val clip = runCatching { manager()?.primaryClip }.getOrNull() ?: return null
        if (clip.description.isSensitive()) return PhoneClipboard.PrimaryClip(true, null)
        val item = if (clip.itemCount == 1) clip.getItemAt(0) else null
        val text = if (clip.description.hasMimeType(ClipDescription.MIMETYPE_TEXT_PLAIN)) {
            item?.takeIf { it.uri == null && it.intent == null }?.text
        } else null
        return PhoneClipboard.PrimaryClip(false, text)
    }

    override fun copySensitiveText(text: String): Boolean = runCatching {
        val clipboard = manager() ?: return@runCatching false
        val clip = ClipData.newPlainText("远程剪贴板", text)
        // CLIP carries no sensitivity metadata. Suppress Android previews for all remote text.
        clip.description.extras = PersistableBundle().apply { putBoolean(SENSITIVE_CLIP, true) }
        clipboard.setPrimaryClip(clip)
        true
    }.getOrDefault(false)

    private fun ClipDescription.isSensitive() = extras?.getBoolean(SENSITIVE_CLIP) == true

    private companion object {
        // The public ClipDescription constant was added in API 33; Android uses this same key.
        const val SENSITIVE_CLIP = "android.content.extra.IS_SENSITIVE"
    }
}
