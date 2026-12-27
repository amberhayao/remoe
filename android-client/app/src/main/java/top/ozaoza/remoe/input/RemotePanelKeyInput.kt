package top.ozaoza.remoe.input

/** Panel input runs on the UI thread, like physical-key dispatch. Never blocks between chord events. */
internal class RemotePanelKeyInput(
    private val keyboard: RemoteKeyboardController,
    private val schedule: (Runnable, Long) -> Unit,
    private val unschedule: (Runnable) -> Unit,
) {
    private val owned = linkedSetOf<Int>()
    private val latched = linkedSetOf<Int>()
    private var pending: Runnable? = null

    fun held(code: Int): Boolean = code in latched && keyboard.isPressed(code)

    fun pressKey(code: Int) {
        if (pending != null) return
        if (code in RemotePanelKeys.modifiers && held(code)) {
            release(code)
            return
        }
        if (!retryUnlatched()) return
        if (code in RemotePanelKeys.modifiers) {
            if (!keyboard.isPressed(code) && press(code)) latched.add(code)
        } else if (!keyboard.isPressed(code) && !keyboard.tap(code) && keyboard.isPressed(code)) {
            owned.add(code)
        }
    }

    fun play(codes: List<Int>): Boolean {
        if (pending != null || !RemotePanelKeys.validChord(codes) || !retryUnlatched()) return false
        val keys = codes.toList()
        val chordOwned = mutableListOf<Int>()

        fun releaseAt(index: Int) {
            if (index < 0) {
                retryUnlatched()
                return
            }
            if (!release(chordOwned[index])) {
                // Do not continue a timed sequence after a failed transport write.
                retryUnlatched()
                return
            }
            if (index > 0) next(EVENT_GAP_MS) { releaseAt(index - 1) }
        }

        fun pressAt(index: Int): Boolean {
            val code = keys[index]
            if (keyboard.isPressed(code)) {
                if (code !in RemotePanelKeys.modifiers) {
                    retryUnlatched()
                    return false
                }
            } else if (press(code)) {
                chordOwned.add(code)
            } else {
                retryUnlatched()
                return false
            }
            if (index + 1 < keys.size) next(EVENT_GAP_MS) { pressAt(index + 1) }
            else if (chordOwned.isNotEmpty()) {
                val hold = if (keys.size == 1) EVENT_GAP_MS else CHORD_HOLD_MS
                next(hold) { releaseAt(chordOwned.lastIndex) }
            }
            return true
        }
        return pressAt(0)
    }

    fun cancel() {
        pending?.let(unschedule)
        pending = null
        latched.clear()
        retryUnlatched()
    }

    private fun press(code: Int): Boolean {
        keyboard.keyDown(code)
        return keyboard.isPressed(code).also { if (it) owned.add(code) }
    }

    private fun release(code: Int): Boolean {
        keyboard.keyUp(code)
        if (keyboard.isPressed(code)) return false
        owned.remove(code)
        latched.remove(code)
        return true
    }

    private fun retryUnlatched(): Boolean {
        // Reconcile lifecycle-wide RELEASE_ALL before handling a fresh panel event.
        latched.removeAll { !keyboard.isPressed(it) }
        var released = true
        for (code in owned.toList().asReversed()) {
            if (code !in latched && !release(code)) released = false
        }
        return released
    }

    private fun next(delay: Long, action: () -> Unit) {
        val step = object : Runnable {
            override fun run() {
                if (pending !== this) return
                pending = null
                action()
            }
        }
        pending = step
        schedule(step, delay)
    }

    private companion object {
        const val EVENT_GAP_MS = 40L
        const val CHORD_HOLD_MS = 80L
    }
}
