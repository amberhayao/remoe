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
import android.view.ActionMode
import android.view.Menu
import android.view.MenuItem
import android.view.WindowManager
import android.widget.Button
import androidx.appcompat.widget.AppCompatEditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.text.DateFormat
import java.util.Date
import java.util.concurrent.atomic.AtomicBoolean
import top.ozaoza.remoe.protocol.Protocol
import kotlin.math.roundToInt

internal class ClipboardPanel(private val context: Context) {
    private class OpenPanel(
        val dialog: AlertDialog,
        val clipboard: SessionClipboard,
        val toggleHistory: Button,
        val receivedItems: LinearLayout,
        val hostHistory: HostClipboardHistory?,
        val toggleHostHistory: Button,
        val hostItems: LinearLayout,
        val setHostHistoryEnabled: (Boolean) -> Boolean,
    ) {
        var detail: AlertDialog? = null
        var detailEntry: HostClipboardHistory.Entry? = null
    }

    private val handler = Handler(Looper.getMainLooper())
    private val refreshPending = AtomicBoolean()
    private var openPanel: OpenPanel? = null

    fun show(clipboard: SessionClipboard, send: (String) -> Boolean) =
        show(clipboard, send, hostHistory = null, setHostHistoryEnabled = { false })

    fun show(
        clipboard: SessionClipboard,
        send: (String) -> Boolean,
        hostHistory: HostClipboardHistory?,
        setHostHistoryEnabled: (Boolean) -> Boolean,
        fileAction: (() -> Unit)? = null,
    ) {
        if (!clipboard.isAvailable()) {
            if (fileAction != null) fileAction() else message("剪贴板通道尚未就绪")
            return
        }
        dismiss()
        val sendButton = Button(context).apply { text = "发送手机剪贴板到电脑" }
        val toggle = Button(context)
        val items = column()
        val hostToggle = Button(context)
        val hostItems = column()
        val content = column().apply {
            val padding = (16 * resources.displayMetrics.density).roundToInt()
            setPadding(padding, 0, padding, 0)
            addView(sendButton)
            if (fileAction != null) addView(Button(context).apply {
                text = "文件收发"
                setOnClickListener { fileAction() }
            })
            addView(toggle)
            addView(TextView(context).apply {
                text = "历史默认关闭，只保留电脑最近发来的一条文本。开启后仅记录本次连接后续收到的文本；不会自动复制到手机。"
            })
            addView(items)
            if (hostHistory != null) {
                addView(hostToggle)
                addView(hostItems)
            }
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle("剪贴板")
            .setView(ScrollView(context).apply { addView(content) })
            .setNegativeButton("关闭", null)
            .create()
        dialog.window?.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        val panel = OpenPanel(dialog, clipboard, toggle, items, hostHistory, hostToggle, hostItems, setHostHistoryEnabled)
        openPanel = panel
        dialog.setOnDismissListener {
            if (openPanel === panel) clearPanel(panel)
        }
        hostToggle.setOnClickListener {
            if (openPanel !== panel || hostHistory == null) return@setOnClickListener
            val enable = hostHistory.snapshot().state == HostClipboardHistory.State.OFF
            if (!setHostHistoryEnabled(enable)) message("请求电脑历史失败，请检查连接")
            render(panel)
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
        clearPanel(panel)
        panel.dialog.dismiss()
    }

    private fun clearPanel(panel: OpenPanel) {
        openPanel = null
        panel.detail?.dismiss()
        panel.detail = null
        panel.detailEntry = null
        panel.receivedItems.removeAllViews()
        panel.hostItems.removeAllViews()
        if (panel.hostHistory != null) panel.setHostHistoryEnabled(false)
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
        renderHostHistory(panel)
    }

    private fun renderHostHistory(panel: OpenPanel) {
        val history = panel.hostHistory ?: return
        val snapshot = history.snapshot()
        panel.detailEntry?.let { if (!history.isCurrent(it)) panel.detail?.dismiss() }
        panel.toggleHostHistory.text = if (snapshot.state == HostClipboardHistory.State.OFF) {
            "读取电脑历史"
        } else {
            "关闭电脑历史"
        }
        panel.hostItems.removeAllViews()
        val hint = when (snapshot.state) {
            HostClipboardHistory.State.OFF -> "电脑历史独立于本次历史；仅在这里手动开启后才接收。"
            HostClipboardHistory.State.WAITING -> "正在请求电脑历史…"
            HostClipboardHistory.State.HOST_DISABLED -> "电脑未启用主机剪贴板历史"
            HostClipboardHistory.State.FAILED -> "无法读取电脑历史，请关闭后重试"
            HostClipboardHistory.State.AVAILABLE -> if (snapshot.entries.isEmpty()) "电脑历史为空" else "点按复制，长按选择文本"
        }
        panel.hostItems.addView(TextView(context).apply { text = hint })
        val format = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT)
        for (entry in snapshot.entries) {
            panel.hostItems.addView(Button(context).apply {
                val end = minOf(entry.text.length, 100).let {
                    if (it < entry.text.length && entry.text[it - 1].isHighSurrogate()) it - 1 else it
                }
                val preview = entry.text.take(end).map { if (it.isISOControl()) ' ' else it }.joinToString("")
                text = "${format.format(Date(entry.timestampMs))}  $preview" +
                    if (end < entry.text.length) "…" else ""
                maxLines = 2
                ellipsize = TextUtils.TruncateAt.END
                setOnClickListener {
                    if (openPanel === panel && history.isCurrent(entry)) copyToPhone(entry.text)
                }
                setOnLongClickListener {
                    if (openPanel === panel && history.isCurrent(entry)) selectHostText(panel, history, entry)
                    true
                }
            })
        }
    }

    private fun selectHostText(panel: OpenPanel, history: HostClipboardHistory, entry: HostClipboardHistory.Entry) {
        panel.detail?.dismiss()
        fun copySelected(view: AppCompatEditText) {
            if (openPanel !== panel || !history.isCurrent(entry)) return
            val start = minOf(view.selectionStart, view.selectionEnd)
            val end = maxOf(view.selectionStart, view.selectionEnd)
            copyToPhone(if (start >= 0 && start < end && end <= entry.text.length) {
                entry.text.substring(start, end)
            } else {
                entry.text
            })
        }
        val text = object : AppCompatEditText(context) {
            override fun onTextContextMenuItem(id: Int): Boolean = when (id) {
                android.R.id.copy -> {
                    copySelected(this)
                    true
                }
                android.R.id.selectAll -> super.onTextContextMenuItem(id)
                else -> false
            }
        }.apply {
            setText(entry.text)
            keyListener = null
            setTextIsSelectable(true)
            showSoftInputOnFocus = false
            maxLines = 12
            customSelectionActionModeCallback = object : ActionMode.Callback {
                override fun onCreateActionMode(mode: ActionMode, menu: Menu) = true
                override fun onPrepareActionMode(mode: ActionMode, menu: Menu): Boolean {
                    val hidden = (0 until menu.size()).map { menu.getItem(it).itemId }
                        .filter { it != android.R.id.copy && it != android.R.id.selectAll }
                    hidden.forEach(menu::removeItem)
                    return hidden.isNotEmpty()
                }
                override fun onActionItemClicked(mode: ActionMode, item: MenuItem): Boolean =
                    item.itemId != android.R.id.copy && item.itemId != android.R.id.selectAll
                override fun onDestroyActionMode(mode: ActionMode) = Unit
            }
        }
        val detail = AlertDialog.Builder(context)
            .setTitle("选择电脑剪贴板文本")
            .setView(text)
            .setPositiveButton("复制选中") { _, _ -> copySelected(text) }
            .setNegativeButton("关闭", null)
            .create()
        detail.window?.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        panel.detail = detail
        panel.detailEntry = entry
        detail.setOnDismissListener {
            if (panel.detail === detail) {
                panel.detail = null
                panel.detailEntry = null
            }
        }
        detail.show()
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
