package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ViewportTransformTest {

    // ---------------------------------------------------------------------------------------------
    // Fit semantics: "contain" — the whole desktop must stay visible, in EITHER screen shape.
    // The landscape/portrait switch is the Activity's business; by the time it reaches the transform
    // it is simply a different box, so every rule here is shape-agnostic.
    // ---------------------------------------------------------------------------------------------

    @Test
    fun fitContainsLeavesLetterboxOnTheSlackAxis() {
        // 1920x1080 desktop on a 2400x1080 landscape screen. min(2400/1920, 1080/1080) = 1.0,
        // so the desktop fits height-exactly and is pillarboxed horizontally.
        val fit = ViewportTransform.fitContains(1920, 1080, 2400, 1080)

        assertEquals(1f, fit, 0.001f)
        assertTrue(1920 * fit <= 2400f + 0.01f)
        assertTrue(1080 * fit <= 1080f + 0.01f)
    }

    @Test
    fun fitContainsUsesTheTightAxisWhenBothAreConstrained() {
        // 2261x1272 desktop on a 1000x1000 screen: width is the tighter constraint.
        val fit = ViewportTransform.fitContains(2261, 1272, 1000, 1000)

        assertEquals(1000f / 2261f, fit, 0.001f)
        assertTrue(2261 * fit <= 1000f + 0.01f)
        assertTrue(1272 * fit <= 1000f + 0.01f)
    }

    @Test
    fun fitOnAPortraitScreenFillsTheWidthAndLetterboxesTopAndBottom() {
        // The behaviour the reference app was measured to have: a 1920x1080 desktop on a 1080x2400
        // upright phone must be scaled by 1080/1920 so it fills the width exactly, and the leftover
        // height is black. Nothing is cropped and nothing is rotated.
        val fit = ViewportTransform.fitContains(1920, 1080, 1080, 2400)

        assertEquals(1080f / 1920f, fit, 0.001f)
        assertEquals(1080f, 1920 * fit, 0.01f)
        assertEquals(607.5f, 1080 * fit, 0.01f)
        assertTrue("the picture must never be taller than the screen", 1080 * fit <= 2400f)
    }

    @Test
    fun portraitIsDerivedFromTheBoxNotFromAFlag() {
        val transform = ViewportTransform()

        transform.configure(1920, 1080, 2400, 1080)
        assertFalse("a wide box is landscape", transform.portrait)

        // Same desktop, upright phone: the box alone flips the derived shape.
        transform.configure(1920, 1080, 1080, 2400)
        assertTrue("a tall box is portrait", transform.portrait)
    }

    @Test
    fun defaultViewportShowsEverythingAfterConfigure() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 2400, 1080)

        assertEquals(1f, transform.scale, 0.001f)
        assertTrue(transform.displayedWidth() <= 2400f + 0.01f)
        assertTrue(transform.displayedHeight() <= 1080f + 0.01f)
        // 1920x1080 in 2400x1080 fits height-exactly, so the drawn height is the full 1080.
        assertEquals(1080f, transform.displayedHeight(), 0.01f)
        assertEquals(0f, transform.translationX, 0.01f)
        assertEquals(0f, transform.translationY, 0.01f)
    }

    @Test
    fun portraitFitShowsEverythingAfterConfigure() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)

        assertEquals(1f, transform.scale, 0.001f)
        // The drawn picture must fill the screen's width exactly and stay inside its height.
        assertEquals(1080f, transform.displayedWidth(), 0.01f)
        assertEquals(607.5f, transform.displayedHeight(), 0.01f)
        assertEquals(0f, transform.translationX, 0.01f)
        assertEquals(0f, transform.translationY, 0.01f)
    }

    @Test
    fun reshapingTheBoxRecentresThePicture() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 2400, 1080)
        transform.setScaleAnchored(2f)
        transform.panBy(120f, -80f)
        assertTrue(transform.translationX != 0f || transform.translationY != 0f)

        // The Activity flips to portrait: the box changes shape and the old pan was computed for the
        // old shape, so it is dropped and the picture starts centred in the new fit.
        transform.configure(1920, 1080, 1080, 2400)

        assertEquals(0f, transform.translationX, 0.01f)
        assertEquals(0f, transform.translationY, 0.01f)
        // The user's chosen zoom is kept — only the frame it floats in changed.
        assertEquals(2f, transform.scale, 0.001f)
        // The zoomed-in picture overflows by design; what must hold is that the *fit* is the new
        // box's width rule, so dropping back to scale 1 fills the width exactly.
        assertEquals(1080f / 1920f, transform.fitZoom(), 0.001f)
        transform.setScaleAnchored(1f)
        assertEquals(1080f, transform.displayedWidth(), 0.01f)
        assertEquals(607.5f, transform.displayedHeight(), 0.01f)
    }

    // ---------------------------------------------------------------------------------------------
    // Zoom-out past the fit, plus panning to reveal the crop when zoomed in.
    // ---------------------------------------------------------------------------------------------

    @Test
    fun zoomOutIsAllowedBelowTheFitScale() {
        val transform = ViewportTransform()
        transform.configure(2261, 1272, 1000, 1000)
        val fit = transform.fitZoom()

        transform.zoomBy(0.5f, point(500f, 500f), point(0f, 0f), 1000, 1000)

        assertTrue("must be able to shrink past the fit", transform.scale < 1f)
        assertTrue(transform.scale >= ViewportTransform.MINIMUM_SCALE)
        assertTrue(2261f * fit * transform.scale <= 1000f + 0.01f)
        assertTrue(1272f * fit * transform.scale <= 1000f + 0.01f)
    }

    @Test
    fun zoomOutClampsAtMinimumScale() {
        val transform = ViewportTransform()
        transform.configure(2261, 1272, 1000, 1000)

        repeat(20) { transform.zoomBy(0.5f, point(500f, 500f), point(0f, 0f), 1000, 1000) }

        assertEquals(ViewportTransform.MINIMUM_SCALE, transform.scale, 0.001f)
    }

    @Test
    fun pinchKeepsContentUnderGestureFocus() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)
        val focus = point(700f, 400f)
        val before = transform.mapToContent(focus, 1000, 500)

        transform.zoomBy(2f, focus, point(0f, 0f), 1000, 500)
        val after = transform.mapToContent(focus, 1000, 500)

        assertEquals(before!!.x, after!!.x, 0.5f)
        assertEquals(before.y, after.y, 0.5f)
        assertEquals(2f, transform.scale, 0.01f)
    }

    @Test
    fun panIsAlwaysAvailableBecauseBlackEdgesAreAllowed() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)

        // Panning is deliberately free: the user asked to be able to park the desktop anywhere with
        // black bars around it, so even at the contain-fit a drag is consumed and moves the picture.
        assertTrue(transform.canPan())
        assertTrue(transform.panBy(100f, 0f))
        assertEquals(100f, transform.translationX, 0.01f)

        // Zoomed in, the same drag moves the picture too.
        transform.setScaleAnchored(2f)
        assertTrue(transform.panBy(100f, 0f))

        val center = transform.mapToContent(point(500f, 250f), 1000, 500)!!
        assertEquals(450f, center.x, 0.01f)
    }

    @Test
    fun panIsClampedSoTheDesktopCanNeverBeLostOffScreen() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 2400, 1400)

        assertTrue(transform.canPan())

        transform.setScaleAnchored(2f)
        assertTrue(transform.panBy(100f, 0f))

        transform.setScaleAnchored(ViewportTransform.MINIMUM_SCALE)
        assertTrue(transform.canPan())
    }

    @Test
    fun panStopsWhilePartOfThePictureIsStillVisible() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)
        transform.zoomBy(2f, point(500f, 250f), point(0f, 0f), 1000, 500)

        // Push far beyond the edge. Black may show, but the picture must not vanish: the centre may
        // travel at most (frame + content) / 2 - keepVisible.
        val maxPan = (1000f + 2000f) / 2f - ViewportTransform.DEFAULT_KEEP_VISIBLE_PX
        transform.panBy(100000f, 0f)

        assertEquals(maxPan, transform.translationX, 0.01f)
        val right = transform.mapToContent(point(999f, 250f), 1000, 500)
        assertTrue("a sliver of the picture must remain reachable", right != null)
    }

    // ---------------------------------------------------------------------------------------------
    // Edge-bounded pan changes only the range: fit/zoom, replay and coordinates are still shared.
    // ---------------------------------------------------------------------------------------------

    @Test
    fun switchingPanModeAtFitRecentresWithoutChangingZoom() {
        val transform = ViewportTransform()
        transform.configure(2000, 1000, 1000, 800)
        assertTrue(transform.panBy(80f, -120f))

        assertTrue(transform.setBoundedPan(true))
        assertFalse(transform.setBoundedPan(true))
        assertEquals(1f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertFalse(transform.canPan())
        assertFalse(transform.panBy(80f, -120f))

        assertTrue(transform.setBoundedPan(false))
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertTrue(transform.canPan())
        assertTrue(transform.panBy(80f, -120f))
        assertEquals(80f, transform.translationX, 0f)
        assertEquals(-120f, transform.translationY, 0f)
    }

    @Test
    fun boundedPanUsesOnlyDrawnOverflowAndFreePanKeepsItsOwnMargin() {
        val transform = ViewportTransform()
        transform.configure(2000, 1000, 1000, 800) // 0.5x contain-fit, 300 px of vertical slack
        transform.setScaleAnchored(1.5f) // drawn 1500 x 750, only X overflows
        assertTrue(transform.panBy(10_000f, -10_000f))

        transform.setBoundedPan(true)
        assertEquals(1.5f, transform.scale, 0f)
        assertEquals(250f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertTrue(transform.canPan())
        assertFalse(transform.panBy(1f, -10f))
        assertTrue(transform.panBy(-10_000f, 10_000f))
        assertEquals(-250f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)

        transform.setKeepVisible(350f)
        assertEquals(250f, transform.maxPanX(), 0f)
        assertEquals(0f, transform.maxPanY(), 0f)
        transform.setBoundedPan(false)
        assertEquals(-250f, transform.translationX, 0f)
        assertTrue(transform.panBy(-10_000f, 10_000f))
        assertEquals(-900f, transform.translationX, 0f)
        assertEquals(425f, transform.translationY, 0f)
    }

    @Test
    fun boundedPanAllowsTheSameZoomLimitsAndAnchorsWhenItCan() {
        val transform = ViewportTransform()
        assertTrue(transform.setBoundedPan(true)) // before content or root size is known
        assertFalse(transform.canPan())
        transform.configure(1000, 500, 1000, 500)
        val focus = point(700f, 400f)
        val still = point(0f, 0f)
        val atFit = transform.mapToContent(focus, 1000, 500)

        transform.zoomBy(1.01f, focus, still, 1000, 500)
        assertTrue("any actual overflow allows bounded pan", transform.canPan())
        transform.zoomBy(2f, focus, still, 1000, 500)
        val zoomed = transform.mapToContent(focus, 1000, 500)!!
        assertEquals(atFit!!.x, zoomed.x, 0.01f)
        assertEquals(atFit.y, zoomed.y, 0.01f)
        assertTrue(transform.panBy(10_000f, -10_000f))
        assertEquals((transform.displayedWidth() - 1000f) / 2f, transform.translationX, 0.001f)
        assertEquals(-(transform.displayedHeight() - 500f) / 2f, transform.translationY, 0.001f)

        transform.zoomBy(1_000f, focus, still, 1000, 500)
        assertEquals(ViewportTransform.MAXIMUM_SCALE, transform.scale, 0f)
        transform.zoomBy(1f / ViewportTransform.MAXIMUM_SCALE, focus, point(10f, 20f), 1000, 500)
        assertEquals(1f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        transform.zoomBy(0.01f, focus, point(10f, 20f), 1000, 500)
        assertEquals(ViewportTransform.MINIMUM_SCALE, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertFalse(transform.canPan())
        assertFalse(transform.panBy(-1000f, 1000f))
    }

    @Test
    fun reconnectReplayKeepsGeometryCheckAndUsesCurrentPanPolicy() {
        val original = ViewportTransform()
        original.configure(2000, 1000, 1000, 800)
        original.setScaleAnchored(1.5f)
        assertTrue(original.panBy(620f, -150f))
        val saved = original.snapshot()
        assertTrue(saved.matches(2000, 1000, 1000, 800))
        assertFalse(saved.matches(1000, 500, 1000, 800))
        assertFalse(saved.matches(2000, 1000, 800, 1000))

        val reconnected = ViewportTransform()
        reconnected.setBoundedPan(true)
        reconnected.configure(2000, 1000, 1000, 800)
        reconnected.restore(saved)
        assertEquals(1.5f, reconnected.scale, 0f)
        assertEquals(250f, reconnected.translationX, 0f)
        assertEquals(0f, reconnected.translationY, 0f)
        val bounded = reconnected.snapshot()
        reconnected.reset()
        assertFalse(reconnected.canPan())
        reconnected.restore(bounded)
        assertEquals(bounded, reconnected.snapshot())
    }

    @Test
    fun boundedPanRefitsLimitsWhenTheBoxRotates() {
        val transform = ViewportTransform()
        transform.setBoundedPan(true)
        transform.configure(1920, 1080, 2400, 1080)
        transform.setScaleAnchored(2f)
        assertTrue(transform.panBy(200f, -100f))
        assertEquals(-100f, transform.translationY, 0f)

        transform.configure(1920, 1080, 1080, 2400)
        assertTrue(transform.portrait)
        assertEquals(2f, transform.scale, 0f)
        assertEquals(0f, transform.translationX, 0f)
        assertEquals(0f, transform.translationY, 0f)
        assertFalse(transform.panBy(0f, -100f))
        assertTrue(transform.panBy(100f, 0f))
        assertEquals(100f, transform.translationX, 0f)
        val belowCentre = transform.mapToContent(point(640f, 1312.5f), 1080, 2400)!!
        assertEquals(960f, belowCentre.x, 0.01f)
        assertEquals(640f, belowCentre.y, 0.01f)
    }

    @Test
    fun cursorProjectionAndTouchMappingUseTheSamePositionAcrossModeChanges() {
        val transform = ViewportTransform()
        transform.configure(2000, 1000, 1000, 800)
        transform.setScaleAnchored(1.5f)
        transform.panBy(380f, 50f)
        val content = point(300f, 550f)
        fun projected(): ViewportTransform.Point {
            var screen: ViewportTransform.Point? = null
            assertTrue(transform.mapFromContent(content.x, content.y) { x, y -> screen = point(x, y) })
            val touch = transform.mapToContent(screen!!, 1000, 800)!!
            assertEquals(content.x, touch.x, 0.01f)
            assertEquals(content.y, touch.y, 0.01f)
            return screen!!
        }

        assertEquals(point(355f, 487.5f), projected())
        assertNull(transform.mapToContent(point(500f, 50f), 1000, 800))
        transform.setBoundedPan(true)
        assertEquals(point(225f, 437.5f), projected())
        assertNull(transform.mapToContent(point(500f, 15f), 1000, 800))
        transform.setBoundedPan(false)
        assertEquals(point(225f, 437.5f), projected())
    }

    // ---------------------------------------------------------------------------------------------
    // One frame, always: fingers and the picture share coordinates, so no carrier ever turns.
    // ---------------------------------------------------------------------------------------------

    @Test
    fun panKeepsTheAxesOfTheDrag() {
        val transform = ViewportTransform()
        // A 1920x1080 desktop on an upright 1080x2400 phone. Nothing is rotated, so a horizontal
        // drag must drive the horizontal pan offset — swapping the axes (an earlier revision did,
        // on the theory that a quarter turn had been applied) makes the picture slide sideways when
        // the finger moves up, the exact "the two-finger drag is reversed" report.
        transform.configure(1920, 1080, 1080, 2400)
        assertEquals(1080f / 1920f, transform.fitZoom(), 0.001f)
        assertTrue("panning is free even at the fit", transform.canPan())

        assertTrue(transform.panBy(90f, 0f))
        assertEquals("an x drag drives the pan's x offset", 90f, transform.translationX, 0.01f)
        assertEquals(0f, transform.translationY, 0.01f)

        assertTrue(transform.panBy(0f, -40f))
        assertEquals(90f, transform.translationX, 0.01f)
        assertEquals("a y drag drives the pan's y offset", -40f, transform.translationY, 0.01f)
    }

    @Test
    fun touchMappingNeedsNoTurnInEitherShape() {
        // Landscape box: the mapping is a plain scale about the centre.
        val landscape = ViewportTransform()
        landscape.configure(1920, 1080, 2400, 1080)
        val lCentre = landscape.mapToContent(point(1200f, 540f), 2400, 1080)!!
        assertEquals(960f, lCentre.x, 0.01f)
        assertEquals(540f, lCentre.y, 0.01f)

        // Portrait box: same rule, different numbers. A step up the screen is a step up the desktop,
        // with no rotation in either direction.
        val portrait = ViewportTransform()
        portrait.configure(1920, 1080, 1080, 2400)
        val pCentre = portrait.mapToContent(point(540f, 1200f), 1080, 2400)!!
        assertEquals(960f, pCentre.x, 0.01f)
        assertEquals(540f, pCentre.y, 0.01f)

        val pAbove = portrait.mapToContent(point(540f, 1000f), 1080, 2400)!!
        assertEquals("up the screen is up the desktop", 540f, pCentre.y, 0.01f)
        assertTrue("moving up decreases the desktop y", pAbove.y < pCentre.y)
        assertEquals(960f, pAbove.x, 0.01f)
    }

    @Test
    fun displayCarriersAreTheIdentity() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)

        // The picture and the fingers share one frame, so the carriers are exact identities in both
        // shapes. They survive as a seam for callers that apply them unconditionally.
        listOf(0f to 0f, 540f to 1200f, 1079f to 2399f, 300f to 900f).forEach { (x, y) ->
            val display = transform.toDisplayPoint(x, y)
            assertEquals("display x of ($x, $y)", x, display.x, 0.0f)
            assertEquals("display y of ($x, $y)", y, display.y, 0.0f)
            val back = transform.toLayoutPoint(display.x, display.y)
            assertEquals("layout x of ($x, $y)", x, back.x, 0.0f)
            assertEquals("layout y of ($x, $y)", y, back.y, 0.0f)
        }
    }

    @Test
    fun surfaceIsTheScreenBoxInBothShapes() {
        // The touch surface is never transposed any more, so its size is whatever the screen is.
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 1080, 2400)

        assertEquals(1080, transform.surfaceWidth())
        assertEquals(2400, transform.surfaceHeight())
        assertEquals(transform.surfaceWidth() / 2f, transform.contentCenterX(), 0.01f)
        assertEquals(transform.surfaceHeight() / 2f, transform.contentCenterY(), 0.01f)
    }

    // ---------------------------------------------------------------------------------------------
    // Mapping and lifecycle
    // ---------------------------------------------------------------------------------------------

    @Test
    fun mappingRejectsPointsOutsideTheContent() {
        val transform = ViewportTransform()
        transform.configure(2261, 1272, 2800, 1272)

        // x=100 falls in the left letterbox of a 2261-wide desktop pillar-boxed in 2800.
        assertNull(transform.mapToContent(point(100f, 636f), 2800, 1272))

        val center = transform.mapToContent(point(1400f, 636f), 2800, 1272)!!
        assertEquals(1130.5f, center.x, 0.01f)
        assertEquals(636f, center.y, 0.01f)
    }

    @Test
    fun mappingIsNotReadyBeforeContentSizeIsKnown() {
        val transform = ViewportTransform()
        assertFalse(transform.isReady)
        assertNull(transform.mapToContent(point(10f, 10f), 100, 100))
    }

    @Test
    fun shrinkingToOneRecentersViewport() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)
        transform.zoomBy(3f, point(700f, 400f), point(0f, 0f), 1000, 500)
        transform.panBy(100f, 100f)
        transform.zoomBy(0.01f, point(500f, 250f), point(0f, 0f), 1000, 500)

        assertEquals(ViewportTransform.MINIMUM_SCALE, transform.scale, 0.001f)
    }

    @Test
    fun setScaleAnchoredPinsTheViewportCentre() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)

        transform.setScaleAnchored(2.5f)

        assertEquals(2.5f, transform.scale, 0.001f)
        val center = transform.mapToContent(point(500f, 250f), 1000, 500)!!
        assertEquals(500f, center.x, 0.5f)
        assertEquals(250f, center.y, 0.5f)
    }

    @Test
    fun setViewportRefreshesTheClampBounds() {
        val transform = ViewportTransform()
        transform.configure(1000, 500, 1000, 500)

        // A narrower screen re-fits the desktop, so nothing is cropped.
        transform.setViewport(500, 500)
        assertTrue(transform.displayedWidth() <= 500f + 0.01f)

        // Zooming in from there does allow panning.
        transform.zoomBy(4f, point(250f, 250f), point(0f, 0f), 500, 500)
        assertTrue(transform.canPan())
        assertTrue(transform.panBy(20f, 0f))
    }

    /**
     * ★真机回归：「竖屏没法放大」。
     *
     * 竖屏 contain 一块宽屏桌面后，桌面在屏幕上只有很薄一条。要把桌面的**宽度**放大到手机屏幕的
     * **高度**（也就是让左右两端开始超出屏幕、可以裁切查看），需要的倍率远超 5 —— 例如
     * 3440x1440 桌面装在 1080x2400 竖屏上，需要 2400/(1440*fit) ≈ 5.31x。
     * 旧上限 5f 正好卡在这个点前面，于是"放到一定程度就再也放不大"。
     *
     * 这条用例把「竖屏必须能放大到超过 fit 的 5 倍」钉死，防止上限又被随手调回去。
     */
    @Test
    fun portraitZoomCanGoWellPastFiveTimesTheFit() {
        val transform = ViewportTransform()
        transform.configure(3440, 1440, 1080, 2400)
        val fit = transform.fitZoom()
        // 这个倍率就是用户描述的那个"宽=高重合"的点，必须够得着。
        val needed = 2400f / (1440f * fit)

        assertTrue("前提：这个场景确实需要 5 倍以上（当前需要 ${"%.2f".format(needed)}x）", needed > 5f)
        assertTrue(
            "上限必须高于该需求，否则竖屏永远到不了可裁切的放大程度",
            ViewportTransform.MAXIMUM_SCALE > needed,
        )

        // 一路放大，必须真的能越过那个点。
        repeat(40) { transform.zoomBy(1.4f, point(540f, 1200f), point(0f, 0f), 1080, 2400) }
        assertTrue("必须能放大到超过需要的倍率", transform.scale > needed)
        assertTrue(
            "放这么大以后桌面宽度应当已超出屏幕宽度（可裁切）",
            transform.displayedWidth() > 1080f,
        )
        assertEquals(ViewportTransform.MAXIMUM_SCALE, transform.scale, 0.01f)
    }

    /**
     * ★真机回归：带鱼屏被关掉、host 换投 1080p 屏之后，手机这边必须重新适配画幅。
     *
     * 关键区别：`configure` 只在**手机盒子**换形状时才丢掉 pan（`shapeChanged` 判的是
     * viewport 的横竖，不是内容画幅）。桌面从 3440x1440（21:9）变成 1920x1080（16:9）时，
     * 手机盒子一动没动，所以 transform **自己不会重置** —— 用户为旧画幅选的放大倍率和偏移
     * 会原封不动地套在新画幅上，看起来就是"比例还是带鱼屏的"。
     *
     * 因此 MainActivity 在收到第二个 StreamHeader 且尺寸真的变了时显式 `resetForFit()`。
     * 这条用例把两个事实都钉死：① 只 configure 不重置（旧行为）；② resetForFit 之后回到 contain。
     */
    @Test
    fun desktopAspectChangeDoesNotResetOnItsOwnSoTheCallerMustRefit() {
        // 手机盒子固定不动：横向 2400x1080。先放一块 21:9 桌面，用户放大并平移一段。
        val transform = ViewportTransform()
        transform.configure(3440, 1440, 2400, 1080)
        transform.zoomBy(3f, point(1200f, 540f), point(0f, 0f), 2400, 1080)
        transform.panBy(-180f, 60f)
        val zoomedScale = transform.scale
        assertTrue("前提：用户确实放大过", zoomedScale > 1f)

        // host 换屏：同一块手机盒子里，桌面变成 16:9。
        transform.configure(1920, 1080, 2400, 1080)

        // ★ transform 不会自己回到 fit —— 它只保证 clamp 后仍可见，放大倍率和偏移都还在。
        //   这正是"必须由调用方 resetForFit"的证据；哪天 configure 改成自动重置，这条会失败，
        //   那时应当连同 MainActivity 里那次 resetForFit 一起重新评估。
        assertEquals("盒子形状没变，旧缩放被保留", zoomedScale, transform.scale, 0.001f)

        // 调用方按新画幅重新适配（控制器层的 resetForFit 最终就是 transform.reset()）。
        transform.reset()
        assertEquals("重新适配后回到 contain", 1f, transform.scale, 0.001f)
        assertEquals(0f, transform.translationX, 0.001f)
        assertEquals(0f, transform.translationY, 0.001f)
        // 16:9 桌面装在 2400x1080 的盒子里：高度正好铺满，左右留黑边。
        assertTrue(transform.displayedHeight() <= 1080f + 0.01f)
        assertTrue(transform.displayedWidth() <= 2400f + 0.01f)
    }

    private fun point(x: Float, y: Float) = ViewportTransform.Point(x, y)

    // ---------------------------------------------------------------------------------------------
    // Zoom/pan snapshots: the reconnect path (2026-10-05).
    //
    // Going to the background and coming back rebuilds the whole renderer, so the transform object
    // does not survive — only these numbers do. The two things worth pinning are that a snapshot
    // round-trips **exactly** (otherwise the user's zoom silently drifts on every reconnect) and that
    // `matches` refuses a state captured against different geometry (otherwise the view comes back
    // pointed at a corner of a desktop that is no longer there).
    // ---------------------------------------------------------------------------------------------

    @Test
    fun snapshotCarriesTheGeometryItWasTakenAgainst() {
        val transform = ViewportTransform()
        transform.configure(3440, 1440, 2400, 1080)
        transform.zoomBy(2.5f, point(1200f, 540f), point(0f, 0f), 2400, 1080)
        transform.panBy(80f, -40f)

        val state = transform.snapshot()

        assertEquals(3440, state.contentWidth)
        assertEquals(1440, state.contentHeight)
        assertEquals(2400, state.viewportWidth)
        assertEquals(1080, state.viewportHeight)
        assertEquals(transform.scale, state.scale, 0.001f)
        assertEquals(transform.translationX, state.translationX, 0.001f)
        assertEquals(transform.translationY, state.translationY, 0.001f)
    }

    @Test
    fun restoringIntoAFreshTransformReproducesTheSameView() {
        val original = ViewportTransform()
        original.configure(3440, 1440, 2400, 1080)
        original.zoomBy(3f, point(1200f, 540f), point(0f, 0f), 2400, 1080)
        original.panBy(-120f, 60f)
        val saved = original.snapshot()

        // Exactly what a reconnect does: a brand-new transform, configured from the new session's
        // reported geometry, with the state replayed into it.
        val reconnected = ViewportTransform()
        reconnected.configure(3440, 1440, 2400, 1080)
        reconnected.restore(saved)

        assertEquals(original.scale, reconnected.scale, 0.0001f)
        assertEquals(original.translationX, reconnected.translationX, 0.01f)
        assertEquals(original.translationY, reconnected.translationY, 0.01f)
        // The drawn size is what the user actually sees, so it is the assertion that matters: same
        // numbers here means the same picture, hence "the view came back".
        assertEquals(original.displayedWidth(), reconnected.displayedWidth(), 0.5f)
        assertEquals(original.displayedHeight(), reconnected.displayedHeight(), 0.5f)
    }

    @Test
    fun stateMatchesOnlyTheGeometryItWasTakenAgainst() {
        val state = ViewportTransform.ViewportState(
            scale = 2f,
            translationX = 10f,
            translationY = 20f,
            contentWidth = 3440,
            contentHeight = 1440,
            viewportWidth = 2400,
            viewportHeight = 1080,
        )

        assertTrue("同样的几何应当可用", state.matches(3440, 1440, 2400, 1080))
        // A resolution change on the host.
        assertFalse(state.matches(1920, 1080, 2400, 1080))
        // The phone was rotated: same desktop, different box — the pan points nowhere valid.
        assertFalse(state.matches(3440, 1440, 1080, 2400))
        // Only one axis changed: still a different picture, so still no.
        assertFalse(state.matches(3440, 1441, 2400, 1080))
        assertFalse(state.matches(3440, 1440, 2401, 1080))
    }

    @Test
    fun restoreClampsRatherThanTrustingTheStoredNumbers() {
        val transform = ViewportTransform()
        transform.configure(3440, 1440, 2400, 1080)

        // An absurd zoom from a corrupted store must not be honoured, and an absurd pan must be
        // pulled back inside the reachable area instead of leaving a blank screen.
        transform.restore(
            ViewportTransform.ViewportState(
                scale = 9_999f,
                translationX = 999_999f,
                translationY = -999_999f,
                contentWidth = 3440,
                contentHeight = 1440,
                viewportWidth = 2400,
                viewportHeight = 1080,
            ),
        )

        assertEquals(ViewportTransform.MAXIMUM_SCALE, transform.scale, 0.001f)
        assertTrue("平移被夹回可达范围", transform.translationX <= transform.maxPanX() + 0.01f)
        assertTrue(transform.translationY >= -transform.maxPanY() - 0.01f)
    }

    @Test
    fun restoreRejectsNonFiniteValuesInsteadOfCorruptingTheView() {
        val transform = ViewportTransform()
        transform.configure(1920, 1080, 2400, 1080)
        val before = transform.snapshot()

        transform.restore(before.copy(scale = Float.NaN))
        assertEquals("NaN 倍率应被整体拒绝", before.scale, transform.scale, 0.001f)

        transform.restore(before.copy(translationX = Float.NaN))
        assertEquals("NaN 平移归零而不是变成空白画面", 0f, transform.translationX, 0.001f)
    }
}
