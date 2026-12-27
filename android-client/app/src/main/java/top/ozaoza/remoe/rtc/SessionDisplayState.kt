package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.DisplayCatalog
import top.ozaoza.remoe.protocol.DisplayMode
import top.ozaoza.remoe.protocol.SessionDisplayCodec

/** Owned by the connection. A result for an old command cannot reopen pointer input. */
internal class SessionDisplayState {
    var catalog: DisplayCatalog? = null
        private set
    var pending = 0
        private set
    private var pendingChangesDisplay = false
    var awaitingFrame: DisplayCatalog? = null
        private set
    val pointerPaused get() = pendingChangesDisplay || awaitingFrame != null

    fun requested(token: Int, op: Int) {
        pending = token
        pendingChangesDisplay = op != SessionDisplayCodec.LIST
    }

    fun receive(value: DisplayCatalog): Boolean {
        val previous = catalog?.generation ?: 0
        if (value.generation < previous || (value.token != 0 && value.token != pending)) return false
        if (value.token != 0) {
            pending = 0
            pendingChangesDisplay = false
        }
        if (value.generation > previous) awaitingFrame = value
        catalog = value
        return true
    }

    fun decoded(size: DisplayMode): Int? = awaitingFrame?.takeIf { it.encoded == size }?.generation

    fun presented(generation: Int) {
        if (awaitingFrame?.generation == generation) awaitingFrame = null
    }
}
