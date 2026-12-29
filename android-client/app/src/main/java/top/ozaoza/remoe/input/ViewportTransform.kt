package top.ozaoza.remoe.input

import kotlin.math.max
import kotlin.math.min

/**
 * Pure viewport transform shared by the Android view adapter and the JVM unit tests.
 *
 * ## Coordinate model
 *
 * [scale] is expressed **relative to the fit zoom**:
 *
 *  - `scale == 1f` means *the whole desktop is visible* (fit, with black letterbox on the slack axis),
 *  - `scale > 1f` zooms in (the desktop overflows and can be panned),
 *  - `scale < 1f` (down to [MINIMUM_SCALE]) pulls back further, showing the desktop smaller.
 *
 * The absolute zoom is `fit * scale` where `fit` is recomputed from the current rotation and viewport
 * on every query — this is why the class never caches a "current zoom" that callers could desync.
 *
 * ## Fit semantics: contain, never cover
 *
 * The fit uses `min(widthRatio, heightRatio)`. Filling every pixel of the phone (*cover*) would crop
 * the desktop, which is exactly the bug this class exists to prevent: **seeing the whole remote
 * desktop always wins**. The leftover area is simply black — the parent view is black already.
 *
 * ## One frame, always
 *
 * There is exactly **one** coordinate frame here: the screen, with the picture drawn upright in it.
 * Nothing in this class rotates anything, and nothing needs a second frame:
 *
 *  * the landscape/portrait switch is made by the **Activity's orientation**, so the screen box
 *    handed to [configure] is already the right shape and "portrait" needs no special case;
 *  * the picture is never turned — a desktop remote-control viewer keeps the desktop upright and lets
 *    the black bars absorb the slack, which is the whole point of being able to read it;
 *  * because finger coordinates and picture coordinates are the same coordinates, a drag pans along
 *    the axes the finger actually moved on and a hit-test needs no correction at all.
 *
 * An earlier revision scaled the picture to the screen's width and rotated it a quarter turn, and
 * every symptom the user reported traced back to that one decision: a reversed rotation, a mirrored
 * hit-test, and pan axes that had to be swapped. All of it disappears with the second frame.
 */
class ViewportTransform {

    data class Point(val x: Float, val y: Float)

    /**
     * A saved zoom + pan, plus the geometry it was captured against.
     *
     * ★★ The geometry is not decoration — it is the **validity check**. A pan is a pixel offset
     * inside a box of a particular shape, and a zoom is a ratio against a particular desktop size:
     * replayed after the desktop changed from 3440x1440 to 1920x1080, or after the phone was
     * rotated, the same numbers describe a completely different place. Carrying them along is what
     * lets the restore say "this still applies" instead of blindly applying it.
     */
    data class ViewportState(
        val scale: Float,
        val translationX: Float,
        val translationY: Float,
        /** Desktop size the state was captured against. */
        val contentWidth: Int,
        val contentHeight: Int,
        /** Screen box the state was captured against (the phone's shape, not the desktop's). */
        val viewportWidth: Int,
        val viewportHeight: Int,
    ) {
        /**
         * True when this state can be replayed against [contentWidth] x [contentHeight] shown in a
         * [viewportWidth] x [viewportHeight] box.
         *
         * ★ Both pairs must match exactly, and both are checked: a desktop resize changes the zoom
         *   that "fit" means, and a rotation changes where the pan may even point. Half-matching is
         *   exactly the case that produces a view pointed at nothing.
         */
        fun matches(
            contentWidth: Int,
            contentHeight: Int,
            viewportWidth: Int,
            viewportHeight: Int,
        ): Boolean =
            this.contentWidth == contentWidth &&
                this.contentHeight == contentHeight &&
                this.viewportWidth == viewportWidth &&
                this.viewportHeight == viewportHeight
    }

    /** Scale relative to the fit zoom. See the class docs. */
    var scale: Float = 1f
        private set

    /** Pan offset in view pixels, clamped to the active policy. */
    var translationX: Float = 0f
        private set
    var translationY: Float = 0f
        private set

    /**
     * Natural (decoded video) size. Held here rather than read back from a view, because an earlier
     * revision read back the size it had just written and the picture grew by ~1.25x per layout pass.
     */
    var contentWidth: Int = 0
        private set
    var contentHeight: Int = 0
        private set

    /** Viewport size captured from the last [configure] / [setViewport] call. */
    private var viewportWidth: Int = 0
    private var viewportHeight: Int = 0

    /** Margin that must stay on screen when panning freely; see [setKeepVisible]. */
    private var keepVisiblePx: Float = DEFAULT_KEEP_VISIBLE_PX
    private var boundedPanEnabled = false

    /**
     * The box the picture is fitted into, in the same coordinates the touch layer receives.
     *
     * Nothing is rotated anywhere, so this is simply the screen / touch surface, exactly as the
     * caller declares it. There is no second frame to reconcile.
     */
    private fun frameWidth(): Int = viewportWidth

    private fun frameHeight(): Int = viewportHeight

    /** Size of the surface as it is actually laid out, i.e. the same box as [frameWidth]. */
    fun layoutWidth(): Int = viewportWidth

    fun layoutHeight(): Int = viewportHeight

    /** The size the surface must be *laid out* at. Identical to the frame: nothing is transposed. */
    fun surfaceWidth(): Int = viewportWidth

    fun surfaceHeight(): Int = viewportHeight

    /**
     * True when the picture is taller than it is wide, i.e. the caller is in portrait.
     *
     * Purely derived from the box it was last configured with — there is no mode flag, so this cannot
     * disagree with the geometry. Kept because a couple of call sites want to know how much slack the
     * letterbox leaves.
     */
    val portrait: Boolean get() = viewportHeight > viewportWidth

    /** True once a usable content size and viewport size are both known. */
    val isReady: Boolean
        get() = contentWidth > 1 && contentHeight > 1 && viewportWidth > 1 && viewportHeight > 1

    /**
     * Declares the natural content size and the box it should fit into.
     *
     * Called from a layout pass, so it must be idempotent for unchanged input: re-configuring with the
     * same arguments keeps the user's current zoom and pan untouched.
     *
     * The screen shape is taken entirely from the box; there is no orientation flag, because the
     * landscape/portrait switch is made by the Activity and arrives here as a different box. When that
     * box changes shape the old pan can be far out of range, so the offset is dropped and the picture
     * starts centred in the new fit.
     */
    fun configure(
        naturalWidth: Int,
        naturalHeight: Int,
        viewportWidth: Int,
        viewportHeight: Int,
    ) {
        val shapeChanged = (viewportHeight > viewportWidth) != portrait
        contentWidth = naturalWidth
        contentHeight = naturalHeight
        this.viewportWidth = viewportWidth
        this.viewportHeight = viewportHeight
        if (shapeChanged) {
            // Re-frame: keep the zoom the user chose, but centre the picture in the new shape.
            translationX = 0f
            translationY = 0f
        }
        // Always re-clamp, even when nothing changed: the bounds depend on the scale as well as on
        // this configuration, and a zoom may have moved the picture out of range since the last pass.
        clamp()
    }

    fun setViewport(width: Int, height: Int) {
        if (width == viewportWidth && height == viewportHeight) return
        viewportWidth = width
        viewportHeight = height
        clamp()
    }

    /** Current viewport width captured by [configure] / [setViewport]. */
    fun viewportWidth(): Int = viewportWidth

    /** Current viewport height captured by [configure] / [setViewport]. */
    fun viewportHeight(): Int = viewportHeight

    /**
     * Where the desktop centre sits, in the surface's own coordinates.
     *
     * The picture is laid out with a CENTER gravity inside the surface and then translated about its
     * own centre, so the desktop centre always coincides with the surface centre. Overlay content that
     * has to line up with the picture (the cursor, the hit-test maths) uses this instead of
     * hard-coding a centre, so the three can never drift apart.
     */
    fun contentCenterX(): Float = viewportWidth / 2f

    fun contentCenterY(): Float = viewportHeight / 2f

    /**
     * Carries a point from the picture's frame into the frame the caller draws in.
     *
     * Both frames are now the same one — the screen, with the picture upright — so this is the
     * identity in *every* mode. It survives only as a seam: callers apply it unconditionally, and it
     * is the single place to touch if a future mode ever does need a second frame.
     */
    fun toDisplayPoint(x: Float, y: Float): Point = Point(x, y)

    /** Inverse of [toDisplayPoint]; also the identity, for the same reason. */
    fun toLayoutPoint(x: Float, y: Float): Point = Point(x, y)

    /**
     * The zoom at which the entire desktop is visible, as an absolute multiplier on the natural size.
     *
     * `min` (contain) so nothing is ever cropped; the slack axis is letterboxed in black. This is the
     * same rule in both orientations — the screen's shape is already in [frameWidth]/[frameHeight], so
     * there is nothing left to special-case.
     */
    fun fitZoom(): Float = fitContains(
        naturalWidth = contentWidth,
        naturalHeight = contentHeight,
        frameWidth = frameWidth(),
        frameHeight = frameHeight(),
    )

    /** Absolute zoom: `fit * scale`. Use this to size the on-screen picture. */
    fun absoluteScale(): Float = fitZoom() * scale

    /** Size of the desktop as drawn on screen, at the current scale. */
    fun displayedWidth(): Float = contentWidth * absoluteScale()

    fun displayedHeight(): Float = contentHeight * absoluteScale()

    /** Smallest allowed [scale]. */
    val minimumScale: Float get() = MINIMUM_SCALE

    fun zoomBy(
        scaleFactor: Float,
        focus: Point,
        focusDelta: Point,
        frameWidth: Int,
        frameHeight: Int,
    ) {
        if (!scaleFactor.isFinite() || scaleFactor <= 0f) return
        if (frameWidth > 1 && frameHeight > 1) setViewport(frameWidth, frameHeight)
        if (!isReady) return
        val oldScale = scale
        val newScale = (oldScale * scaleFactor).coerceIn(MINIMUM_SCALE, MAXIMUM_SCALE)
        if (newScale == oldScale) return
        // Work in absolute pixels so the content point under the fingers stays put.
        val ratio = newScale / oldScale
        val centerX = contentCenterX()
        val centerY = contentCenterY()
        val previousFocusX = focus.x - focusDelta.x
        val previousFocusY = focus.y - focusDelta.y
        // The transform maps content -> screen as: screen = centre + translation + (content - cCentre) * absolute.
        // Solving for the translation that keeps `focus` stationary under a `ratio` change.
        translationX = focus.x - centerX - (previousFocusX - centerX - translationX) * ratio
        translationY = focus.y - centerY - (previousFocusY - centerY - translationY) * ratio
        scale = newScale
        // Any pinch drag the focus made at the same time is part of the same gesture, so it pans the
        // picture too — otherwise a two-finger pinch that also slides would zoom about a stale point.
        panBy(focusDelta.x, focusDelta.y)
    }

    /**
     * Pans by [deltaX]/[deltaY] **view** pixels.
     *
     * The deltas arrive in the view's frame, and since the picture is drawn upright in that very same
     * frame in both display modes, each axis of the drag drives the *same* axis of the pan offset.
     * Swapping them (an earlier revision did, on the theory that a quarter turn had been applied)
     * makes the picture slide sideways when the finger moves up — "the two-finger drag is reversed".
     *
     * @return true when the clamp actually moved the picture, which is what tells a caller whether a
     *   two-finger drag belonged to the local view or should be forwarded to the remote as a wheel
     *   event.
     */
    fun panBy(deltaX: Float, deltaY: Float): Boolean {
        if (!isReady) return false
        val beforeX = translationX
        val beforeY = translationY
        translationX += deltaX
        translationY += deltaY
        clamp()
        return translationX != beforeX || translationY != beforeY
    }

    /** True when the picture has room to move under the active pan policy. */
    fun canPan(): Boolean {
        if (!isReady) return false
        val threshold = if (boundedPanEnabled) 0f else PAN_CONFIDENCE_BAND
        return maxPanX() > threshold || maxPanY() > threshold
    }

    /** How far the picture's centre may travel from the frame centre, per axis. */
    fun maxPanX(): Float = panLimit(frameWidth(), displayedWidth())

    fun maxPanY(): Float = panLimit(frameHeight(), displayedHeight())

    private fun panLimit(frameSize: Int, displayedSize: Float): Float {
        if (!isReady) return 0f
        return if (boundedPanEnabled) {
            // Use drawn pixels (contain-fit × user zoom), not the natural desktop size.
            // At/below fit, stay centred even if rounding leaves a tiny apparent overflow.
            if (scale <= 1f) 0f else max(0f, (displayedSize - frameSize) / 2f)
        } else {
            // Leave a reachable sliver; exposing black edges in this mode is intentional.
            max(0f, (frameSize + displayedSize) / 2f - keepVisiblePx)
        }
    }

    /** Changes the pan policy and re-clamps the current position without changing the zoom. */
    internal fun setBoundedPan(enabled: Boolean): Boolean {
        if (boundedPanEnabled == enabled) return false
        boundedPanEnabled = enabled
        clamp()
        return true
    }

    /**
     * Jumps to [target] (clamped) with the viewport centre as the anchor.
     *
     * Used for programmatic zoom presets (e.g. "fit" / "100%") where there is no gesture focus.
     */
    fun setScaleAnchored(target: Float) {
        if (!target.isFinite() || target <= 0f) return
        scale = target.coerceIn(MINIMUM_SCALE, MAXIMUM_SCALE)
        translationX = 0f
        translationY = 0f
        clamp()
    }

    /**
     * Maps a point to desktop pixel coordinates.
     *
     * No rotation is applied: the touch layer and picture share the same upright frame.
     *
     * @return null when the point falls outside the desktop (letterbox area), so callers can ignore
     *   stray taps instead of clamping them onto the closest edge.
     */
    fun mapToContent(point: Point, layoutWidth: Int, layoutHeight: Int): Point? {
        if (layoutWidth > 1 && layoutHeight > 1) setViewport(layoutWidth, layoutHeight)
        if (!isReady) return null
        // Measured from the same point the picture is drawn around: the content view is centred by
        // its layout gravity, so the desktop centre always coincides with the frame centre.
        val centerX = contentCenterX()
        val centerY = contentCenterY()
        val relativeX = point.x - centerX - translationX
        val relativeY = point.y - centerY - translationY
        // Back into content space: offsets are measured in drawn pixels, so divide by the absolute
        // zoom to reach natural desktop pixels.
        val absolute = absoluteScale()
        if (absolute <= 0f) return null
        val contentX = contentWidth / 2f + relativeX / absolute
        val contentY = contentHeight / 2f + relativeY / absolute
        if (contentX < 0f || contentX > contentWidth - 1f ||
            contentY < 0f || contentY > contentHeight - 1f
        ) return null
        return Point(contentX, contentY)
    }

    /** Projects a desktop pixel to the same frame used by [mapToContent], even if off screen. */
    internal inline fun mapFromContent(x: Float, y: Float, onCoordinates: (Float, Float) -> Unit): Boolean {
        if (!isReady) return false
        val absolute = absoluteScale()
        onCoordinates(
            contentCenterX() + (x - contentWidth / 2f) * absolute + translationX,
            contentCenterY() + (y - contentHeight / 2f) * absolute + translationY,
        )
        return true
    }

    /** Resets zoom and pan. The screen shape is not ours to change, so it is left alone. */
    fun reset() {
        scale = 1f
        translationX = 0f
        translationY = 0f
        clamp()
    }

    /**
     * The zoom/pan triple as it stands right now — the payload of [restore].
     *
     * A plain data snapshot rather than a live reference on purpose: the transform that produced it
     * is thrown away and rebuilt on every reconnect (the whole renderer is recreated), so anything
     * retained has to be values, not a handle into a dead object.
     */
    fun snapshot(): ViewportState =
        ViewportState(scale, translationX, translationY, contentWidth, contentHeight, viewportWidth, viewportHeight)

    /**
     * Puts a [ViewportState] back, replacing the current zoom and pan wholesale.
     *
     * Used after a reconnect to give the user the view they had before, instead of the contain-fit
     * they would otherwise be dropped into. The pan is clamped exactly as a drag would clamp it, so
     * a state captured against a slightly different geometry degrades to "as close as fits" rather
     * than to an unreachable or blank view.
     *
     * ★ Deliberately does not check the geometry itself — deciding *whether* a snapshot still applies
     *   (same desktop size, same screen shape) is the caller's judgement, because it alone knows what
     *   the peer reported. See `MainActivity.restoreViewportAfterReconnect`.
     */
    fun restore(state: ViewportState) {
        if (!state.scale.isFinite() || state.scale <= 0f) return
        scale = state.scale.coerceIn(MINIMUM_SCALE, MAXIMUM_SCALE)
        translationX = if (state.translationX.isFinite()) state.translationX else 0f
        translationY = if (state.translationY.isFinite()) state.translationY else 0f
        clamp()
    }

    private fun clamp() {
        if (!isReady) return
        val maxX = maxPanX()
        val maxY = maxPanY()
        translationX = translationX.coerceIn(-maxX, maxX)
        translationY = translationY.coerceIn(-maxY, maxY)
    }

    /** Sets the free-pan "never drag the content completely off screen" margin, in pixels. */
    fun setKeepVisible(px: Float) {
        keepVisiblePx = px.coerceAtLeast(0f)
        clamp()
    }

    /** Current keep-visible margin, in pixels. */
    fun keepVisiblePxValue(): Float = keepVisiblePx

    companion object {
        /**
         * Hard cap on zoom-in, relative to the fit.
         *
         * ★ This used to be 5f, and 5f was **not enough for portrait viewing of a wide desktop** —
         * the user reported "竖直屏幕没法放大". The arithmetic explains it: a 3440x1440 desktop
         * contain-fitted into a 1080x2400 portrait phone shows as 1080x452, so even bringing the
         * desktop's *width* up to the phone's *height* needs 2400/452 ≈ 5.31x — past the old cap.
         * The picture therefore stopped growing right at that point.
         *
         * The cap should not be derived from the fit at all: what the user wants is "keep zooming in
         * until I am looking at the pixels I care about", and the honest limits are (a) legibility —
         * beyond ~1 picture pixel per screen pixel everything is interpolated anyway — and (b) not
         * letting a runaway gesture produce an absurd value. 12f is ~3.8x native pixels on a
         * portrait phone, which comfortably covers "crop in on a region" without ever being the
         * thing that stops the gesture.
         */
        const val MAXIMUM_SCALE = 12f

        /**
         * How far the user may zoom out below "fit". The user explicitly asked to be able to pull back
         * further, so this is generous rather than clamped at 1.
         */
        const val MINIMUM_SCALE = 0.35f

        /**
         * Minimum pan range (in pixels) that counts as pannable in free-pan mode.
         */
        const val PAN_CONFIDENCE_BAND = 8f

        /**
         * Default margin of content that must remain inside the frame when panning, in pixels.
         *
         * Panning is deliberately free enough to expose black edges (the user asked for that), so the
         * only thing this prevents is losing the desktop entirely off screen.
         */
        const val DEFAULT_KEEP_VISIBLE_PX = 96f

        /**
         * The zoom that makes the entire desktop visible: `min` (= contain), never `max` (= cover).
         *
         * The frame the caller passes already has the current screen's shape — portrait or landscape
         * is just a different pair of numbers by the time it gets here — so one rule covers both.
         * Filling every pixel (*cover*) would crop the desktop, which is the bug this class exists to
         * prevent: seeing the whole remote desktop always wins, and the slack is letterboxed black.
         */
        fun fitContains(
            naturalWidth: Int,
            naturalHeight: Int,
            frameWidth: Int,
            frameHeight: Int,
        ): Float {
            if (naturalWidth <= 1 || naturalHeight <= 1 || frameWidth <= 1 || frameHeight <= 1) {
                return 1f
            }
            return min(
                frameWidth / naturalWidth.toFloat(),
                frameHeight / naturalHeight.toFloat(),
            )
        }
    }
}
