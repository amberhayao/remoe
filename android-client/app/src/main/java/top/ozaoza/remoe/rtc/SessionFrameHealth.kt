package top.ozaoza.remoe.rtc

/** Video progress for one renderer; decode and EGL callbacks run on different threads. */
internal class SessionFrameHealth {
    enum class Failure { NO_FIRST_FRAME, STALLED }

    private var headerAtMs: Long? = null
    private var renderedAtMs: Long? = null
    private var hasSurface = false
    private var lastDecodedAtMs: Long? = null
    private var firstUndrawnDecodeAtMs: Long? = null

    @Synchronized fun streamHeader(now: Long) {
        if (headerAtMs == null) headerAtMs = now
    }

    @Synchronized fun surfaceChanged(available: Boolean) {
        hasSurface = available
        firstUndrawnDecodeAtMs = null
    }

    @Synchronized fun decoded(now: Long) {
        if (!hasSurface) return
        val last = lastDecodedAtMs
        if (firstUndrawnDecodeAtMs == null || last == null || now - last > STALE_FRAME_MS) {
            firstUndrawnDecodeAtMs = now
        }
        lastDecodedAtMs = now
    }

    @Synchronized fun rendered(now: Long) {
        renderedAtMs = now
        firstUndrawnDecodeAtMs = null
    }

    @Synchronized fun firstFrameDelay(now: Long): Long? {
        val header = headerAtMs ?: return null
        return if (renderedAtMs == null) (FIRST_FRAME_MS - (now - header)).coerceAtLeast(0) else null
    }

    @Synchronized fun hasDrawn(): Boolean = renderedAtMs != null

    @Synchronized fun failure(
        now: Long, returning: Boolean, videoRequestedAtMs: Long?, transportInterrupted: Boolean,
    ): Failure? {
        val drawn = renderedAtMs
        if (drawn == null) {
            val expected = headerAtMs ?: videoRequestedAtMs?.takeIf { returning } ?: return null
            return Failure.NO_FIRST_FRAME.takeIf { now - expected >= FIRST_FRAME_MS }
        }
        if (!returning || now - drawn <= STALE_FRAME_MS) return null

        // Desktop Duplication can send nothing while the desktop is unchanged. Require either
        // interrupted transport or a sustained run of decoded frames that never reached EGL.
        val first = firstUndrawnDecodeAtMs
        val last = lastDecodedAtMs
        val decoderStillActive = first != null && last != null &&
            last - first > STALE_FRAME_MS && now - last <= STALE_FRAME_MS
        return Failure.STALLED.takeIf { transportInterrupted || decoderStillActive }
    }

    private companion object {
        const val FIRST_FRAME_MS = 8_000L
        const val STALE_FRAME_MS = 3_000L
    }
}
