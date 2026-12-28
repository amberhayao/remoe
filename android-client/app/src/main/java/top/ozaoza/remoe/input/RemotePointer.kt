package top.ozaoza.remoe.input

import top.ozaoza.remoe.protocol.CursorState

internal class RemotePointer {
    enum class Mode { TOUCH, FOLLOW_HOST, HOST_ONLY }
    data class Point(val x: Int, val y: Int)

    var local: Point? = null
    private var host: CursorState? = null
    private var lastSequence: UInt? = null
    private var followed: Point? = null
    private var touching = false
    private var holdUntilMs = 0L
    private var sequenceAtTouch: UInt? = null
    private var localAtTouch: Point? = null
    private var supersededSequence: UInt? = null

    fun receive(state: CursorState) {
        val previous = lastSequence
        // Sequence numbers are scoped to a session and may wrap.
        if (previous != null && (state.sequence - previous).toInt() <= 0) return
        lastSequence = state.sequence
        host = state
    }

    fun clearDisplay() {
        host = null
        followed = null
    }

    fun touchStarted(mode: Mode, nowMs: Long): Point? {
        val origin = drawnPoint(mode, nowMs).takeUnless { mode == Mode.TOUCH }
        sequenceAtTouch = lastSequence
        localAtTouch = local
        touching = true
        followed = null
        return origin
    }

    fun touchEnded(nowMs: Long) {
        touching = false
        holdUntilMs = nowMs + TOUCH_HOLD_MS
        // An unchanged report from before a local move cannot confirm its new position.
        if (sequenceAtTouch == lastSequence && local != localAtTouch && local != hostPoint()) {
            supersededSequence = lastSequence
        }
    }

    fun drawnPoint(mode: Mode, nowMs: Long): Point? {
        val state = host
        if (state?.embeddedInVideo == true) return null
        val hostPoint = hostPoint()
        return when (mode) {
            Mode.TOUCH -> local
            Mode.HOST_ONLY -> hostPoint
            Mode.FOLLOW_HOST -> {
                if (touching || nowMs < holdUntilMs) local
                else {
                    if (hostPoint != null && state?.sequence != supersededSequence) followed = hostPoint
                    followed ?: local
                }
            }
        }
    }

    private fun hostPoint(): Point? = host?.takeIf { it.visible && it.insideOutput }?.let { Point(it.x, it.y) }

    companion object {
        const val TOUCH_HOLD_MS = 200L
    }
}
