package top.ozaoza.remoe.clipboard

import top.ozaoza.remoe.protocol.Protocol

/** A single RTC session owns this text; no Android clipboard or persistent storage is involved. */
internal class SessionClipboard(
    private val maxEntries: Int = 20,
    private val maxBytes: Int = 2 * 1024 * 1024,
) {
    data class Item(val id: Long, val preview: String)
    data class Snapshot(val available: Boolean, val historyEnabled: Boolean, val items: List<Item>)

    private class Entry(val item: Item, val text: String, val bytes: Int)

    private val entries = ArrayDeque<Entry>()
    private var totalBytes = 0L
    private var nextId = 0L
    private var streamReady = false
    private var transportConnected = true
    private var closed = false
    private var historyEnabled = false
    private val available get() = streamReady && transportConnected && !closed

    @Synchronized
    fun markStreamReady() {
        streamReady = true
    }

    @Synchronized
    fun setTransportConnected(connected: Boolean): Boolean {
        if (closed || transportConnected == connected) return false
        transportConnected = connected
        if (!connected) revoke()
        return streamReady
    }

    @Synchronized
    fun close() {
        closed = true
        revoke()
    }

    @Synchronized
    fun setHistoryEnabled(enabled: Boolean) {
        if (!available || historyEnabled == enabled) return
        clear() // Only texts that arrive after opting in may become history.
        historyEnabled = enabled
    }

    @Synchronized
    fun receive(text: String): Boolean {
        if (!available) return false
        if (text.isEmpty()) {
            if (historyEnabled || entries.isEmpty()) return false
            clear()
            return true
        }
        val bytes = clipboardUtf8Size(text) ?: return false
        if (bytes > maxBytes) return false
        if (entries.firstOrNull()?.text == text) return false
        if (!historyEnabled) clear() else {
            entries.firstOrNull { it.text == text }?.let {
                entries.remove(it)
                totalBytes -= it.bytes
            }
        }
        entries.addFirst(Entry(Item(nextId++, preview(text)), text, bytes))
        totalBytes += bytes
        val countLimit = if (historyEnabled) maxEntries else 1
        while (entries.size > countLimit || totalBytes > maxBytes) {
            totalBytes -= entries.removeLast().bytes
        }
        return true
    }

    @Synchronized
    fun isAvailable(): Boolean = available

    @Synchronized
    fun snapshot() = Snapshot(available, historyEnabled, entries.map { it.item })

    @Synchronized
    fun textForCopy(id: Long): String? =
        if (available) entries.firstOrNull { it.item.id == id }?.text else null

    private fun revoke() {
        historyEnabled = false
        clear()
    }

    private fun clear() {
        entries.clear()
        totalBytes = 0L
    }

    private fun preview(text: String): String {
        var end = minOf(text.length, 100)
        if (end < text.length && text[end - 1].isHighSurrogate()) end--
        return text.substring(0, end).map { if (it.isISOControl()) ' ' else it }
            .joinToString("") + if (end < text.length) "…" else ""
    }
}

/** Strict UTF-8 byte count for nonempty Windows clipboard text, without encoding it twice. */
internal fun clipboardUtf8Size(text: String): Int? {
    val limit = Protocol.MAX_CLIPBOARD_TEXT_SIZE
    if (text.length !in 1..limit) return null
    var size = 0
    var index = 0
    while (index < text.length) {
        val codeUnit = text[index++]
        size += when {
            codeUnit == '\u0000' -> return null
            codeUnit <= '\u007F' -> 1
            codeUnit <= '\u07FF' -> 2
            codeUnit.isHighSurrogate() -> {
                if (index == text.length || !text[index++].isLowSurrogate()) return null
                4
            }
            codeUnit.isLowSurrogate() -> return null
            else -> 3
        }
        if (size > limit) return null
    }
    return size
}
