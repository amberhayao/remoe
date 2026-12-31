package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.DisplayModes
import top.ozaoza.remoe.protocol.DisplayTargets

/** A screen list is evidence for this connection only. It is independent of virtual display support. */
internal class SessionDisplays {
    var modes: DisplayModes? = null
    var targets: DisplayTargets? = null
    private var autoRequested = false

    val canOpenVirtual: Boolean
        get() = modes?.let { it.virtualRequestable && it.physicalPresent && !it.adjustable } == true

    fun takeAutoRequest(enabled: Boolean): Boolean {
        if (!enabled || autoRequested || !canOpenVirtual) return false
        autoRequested = true
        return true
    }
}
