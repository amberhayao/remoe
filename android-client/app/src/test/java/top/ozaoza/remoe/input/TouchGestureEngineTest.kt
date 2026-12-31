package top.ozaoza.remoe.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent

class TouchGestureEngineTest {
    private val events = mutableListOf<RemoteInputEvent>()
    private val pointerPositions = mutableListOf<Pair<Int, Int>>()
    private val viewportPans = mutableListOf<TouchGestureEngine.Point>()
    private val viewportZooms = mutableListOf<Float>()
    private var viewportConsumesPan = false
    private var longPressFeedback = 0
    private var nowMs = 0L
    private var contentWidth = 1000f
    private var contentHeight = 500f
    private val engine = TouchGestureEngine(
        touchSlopPx = 8f,
        emit = {
            events += it
            true
        },
        relativeCoordinates = { deltaX, deltaY, currentX, currentY, result ->
            result[0] = (currentX + deltaX * 65_535f / contentWidth)
                .toInt().coerceIn(0, 65_535)
            result[1] = (currentY + deltaY * 65_535f / contentHeight)
                .toInt().coerceIn(0, 65_535)
            true
        },
        onPointerMoved = { x, y -> pointerPositions += x to y },
        panViewport = { x, y ->
            viewportPans += point(x, y)
            viewportConsumesPan
        },
        zoomViewport = { scale, _, _, _, _ -> viewportZooms += scale },
        // No scheduler is injected on purpose: the gesture must be decided from the clock alone, so
        // these tests exercise the same path a device would take even if the feedback timer never ran.
        onLongPress = { longPressFeedback++ },
        clockMs = { nowMs },
    )

    @Test
    fun tapClicksAtCurrentPointerWithoutJumpingToFinger() {
        engine.down(4, point(800f, 400f))
        engine.up(4, point(800f, 400f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
        assertTrue(pointerPositions.isEmpty())
    }

    @Test
    fun singleFingerMotionMovesPointerRelativelyWithoutDragging() {
        engine.down(2, point(100f, 100f))
        engine.move(mapOf(2 to point(200f, 150f)))
        engine.up(2, point(200f, 150f))

        assertEquals(
            listOf(event(InputType.MOUSE_MOVE, value1 = 39_321, value2 = 39_321)),
            events,
        )
        assertEquals(listOf(39_321 to 39_321), pointerPositions)
    }

    /**
     * 双击之后拖动不再滚轮 —— 只保留普通指针移动，一单位滚轮都不许发。
     *
     * 滚轮已经搬到「双指长按后拖动」上了（原因：两次触点的位置不可能完全一致，双击本身识别不稳）。
     * 这条用例把旧行为钉死，防止它被无意中带回来：拖动期间可以移动指针，但绝不能再出滚轮事件。
     */
    @Test
    fun doubleTapThenMoveNoLongerScrollsOrDrags() {
        engine.down(2, point(100f, 100f))
        engine.up(2, point(100f, 100f))
        nowMs = 120
        engine.down(2, point(105f, 104f))
        engine.move(mapOf(2 to point(125f, 114f)))
        engine.move(mapOf(2 to point(135f, 124f)))
        engine.up(2, point(135f, 124f))

        assertEquals(
            listOf(
                // 第一下的左键单击仍然照发。
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
                // 第二下拖动只是移动指针，逐帧增量发送。
                event(InputType.MOUSE_MOVE, value1 = 34_078, value2 = 34_078),
                event(InputType.MOUSE_MOVE, value1 = 34_733, value2 = 35_388),
            ),
            events,
        )
        assertTrue("双击拖动不能再出滚轮", events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
        assertEquals(listOf(34_078 to 34_078, 34_733 to 35_388), pointerPositions)
    }

    /**
     * ★真机回归：双指按住后拖动时，两指间距**自然抖动**不能把滚轮取消掉。
     *
     * 真机 bug（0.6.7 首次装机）：「有震动反馈，但没有滚轮效果，只有拖动和缩放」。
     * 原因是捏合判定用了「相对落下那一刻」的累计间距变化 —— 而两指按住时本来就会自然张合，
     * 长按阈值到期时累计变化早已超过 slop，于是**每一帧**都被判成捏合、把刚做的晋升当场撤销。
     * 震动已经抖过（撤不回来），用户看到的就是「震了但不滚」。
     */
    @Test
    fun twoFingerHoldThenDragStillScrollsWhenTheSpreadDrifts() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        // 按住期间两指悄悄张开：间距 28.3 → 70.7（变化 42，远超 slop），但中心几乎没动，
        // 所以长按仍然成立 —— 这正是真机上「手指按着不动，但手型在慢慢变化」的样子。
        nowMs = 600
        engine.move(mapOf(3 to point(4f, 4f), 8 to point(54f, 54f)))
        // 开始平行拖动（中心移动主导，间距保持不变）。
        engine.move(mapOf(3 to point(4f, 44f), 8 to point(54f, 94f)))
        engine.move(mapOf(3 to point(4f, 84f), 8 to point(54f, 134f)))
        engine.up(3, point(4f, 84f))

        assertTrue("间距自然漂移不该取消滚轮", events.any { it.type == InputType.MOUSE_WHEEL })
        assertEquals("长按震动只发一次", 1, longPressFeedback)
        assertTrue("滚轮不是平移，不能碰视口", viewportPans.isEmpty())
    }

    /**
     * 双指按住不动超过阈值再拖动 → 滚轮（上下 + 左右）。
     *
     * 这是本轮的核心需求。震动只发一次，且拖动过程中不移动指针、不碰视口。
     */
    @Test
    fun twoFingerHoldThenDragScrollsInsteadOfPanning() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        // 按住不动，时间走过长按阈值 —— 这一步决定手势是滚轮而不是平移。
        nowMs = 600
        engine.move(mapOf(3 to point(40f, 60f), 8 to point(60f, 80f)))
        // 越过 slop 的那一次被吞掉，从下一条开始真正出滚轮事件。
        engine.move(mapOf(3 to point(50f, 70f), 8 to point(70f, 90f)))
        engine.up(3, point(50f, 70f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_HORIZONTAL_WHEEL, value1 = 30),
                event(InputType.MOUSE_WHEEL, value1 = 30),
            ),
            events,
        )
        assertEquals("长按震动只发一次", 1, longPressFeedback)
        assertEquals("滚轮不是平移，不能碰视口", 0, viewportPans.size)
        assertTrue("滚轮不能移动远端指针", pointerPositions.isEmpty())
    }

    /**
     * 双指长按后抬手，绝不能变成右键。
     *
     * 这是与「双指轻点 = 右键」的分界线：一旦长按震动已经触发，用户要的是滚轮，
     * 抬手再补一个右键会弹出右键菜单，正好毁掉这次操作。
     */
    @Test
    fun twoFingerHoldThenReleaseDoesNotRightClick() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        nowMs = 600
        engine.up(3, point(10f, 10f))

        assertTrue("长按触发后抬手不能右击", events.isEmpty())
        assertEquals(1, longPressFeedback)
    }

    /**
     * ★★真机回归（0.6.11）：长按成立后，**即使只微动一点点也必须出滚轮**。
     *
     * 这条用例的前身叫 `twoFingerHoldWithSubSlopDragDoesNotScroll`，断言「长按后没超 slop 就不滚」。
     * 0.6.10 装机后用户反馈「双指长按有震动，但是比较难触发滚轮」，日志显示长按 480ms 其实
     * 100% 成立（`HOLD OK`、中心漂移 0~15px），卡住的是震动之后那道 **24px 起步门槛** ——
     * 真人按住后只轻推一下就抬手，永远凑不够 24px，于是永远不出滚轮。
     *
     * 结论：长按本身（300ms 未漂超 slop）已经足够说明「这是要滚」，起步再加位移门槛纯属多余。
     * 现在震动那一下就把手势钉成滚轮，第一格由紧随其后的真实位移发出。
     */
    @Test
    fun twoFingerHoldThenTinyDragStillScrolls() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        nowMs = 600
        // 长按早已成立；这一帧只挪了几像素（远在 slop 之内）。
        engine.move(mapOf(3 to point(13f, 12f), 8 to point(33f, 32f)))
        // 再挪一点点，才是真正要滚的那一帧。
        engine.move(mapOf(3 to point(13f, 22f), 8 to point(33f, 42f)))
        engine.up(3, point(13f, 22f))

        assertTrue(
            "长按成立后微动也必须出滚轮（0.6.11：去掉 24px 起步门槛）",
            events.any {
                it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
            },
        )
    }

    /**
     * ★ 反面护栏：长按**未成立**（中心已漂超 slop）时，两指移动绝不能出滚轮 —— 那是在平移。
     *
     * 去掉起步门槛之后，长按成立与否就成了唯一的关卡，这条守着它不被放宽。
     */
    @Test
    fun twoFingerTravellingBeforeHoldStillNeverScrolls() {
        viewportConsumesPan = true
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        // 两指同向走，中心迅速漂过 slop ⇒ 长按被拒，解析成 PAN。
        nowMs = 100
        engine.move(mapOf(3 to point(30f, 30f), 8 to point(50f, 50f)))
        nowMs = 600
        engine.move(mapOf(3 to point(60f, 60f), 8 to point(80f, 80f)))

        assertTrue("中心漂超 slop 时不该出滚轮", events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
    }

    /**
     * 双指按住但**没有**到长按阈值就拖动 → 照旧平移画面，不是滚轮。
     *
     * 「只有长按进入滚动态才滚轮，其余照旧」这条用户决定的行为，就靠这条守着。
     */
    @Test
    fun twoFingerDragBeforeTheHoldThresholdStillPans() {
        viewportConsumesPan = true
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        nowMs = 100                      // 远未到 300ms 的长按阈值
        engine.move(mapOf(3 to point(20f, 30f), 8 to point(40f, 50f)))

        assertEquals(listOf(point(10f, 20f)), viewportPans)
        assertEquals(0, longPressFeedback)
        assertTrue(events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
    }

    /**
     * 长按阈值之前就捏合 → 仍然是缩放，且要**持续**缩放，不能被长按反复撤销而卡死。
     *
     * ★真机回归（0.6.7）：「竖屏没法放大，横屏好像还行」。根因是晋升被撤销后没有任何记忆，
     * 下一帧立刻重新晋升（时钟早过阈值、trackedDistance 在晋升期间不增长）→ 无限「晋升→撤销」，
     * 手势既不放缩也不滚动，画面完全不动。
     */
    @Test
    fun twoFingerPinchIsNotHijackedByTheHold() {
        engine.down(3, point(40f, 50f))
        engine.pointerDown(mapOf(3 to point(40f, 50f), 8 to point(60f, 50f)))
        nowMs = 600                       // 时间够长，但手势已经解析成捏合
        engine.move(mapOf(3 to point(30f, 50f), 8 to point(70f, 50f)))
        nowMs = 900
        engine.move(mapOf(3 to point(20f, 50f), 8 to point(80f, 50f)))
        nowMs = 1200
        engine.move(mapOf(3 to point(10f, 50f), 8 to point(90f, 50f)))

        assertTrue("捏合不能被长按劫持成滚轮", events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
        assertTrue("捏合应当产生缩放", viewportZooms.isNotEmpty())
        // ★ 必须是「持续」缩放：每一帧都放大（>1），而不是第一帧之后被卡死。
        assertEquals("三帧都要出缩放，不能被晋升/撤销循环卡住", 3, viewportZooms.size)
        assertTrue("每一帧都应当是放大（scale factor > 1）", viewportZooms.all { it > 1f })
    }

    /**
     * ★★真机回归：「按住不动」必须按**中心漂移**判定，不能按两指各自位移的累加。
     *
     * 真机 bug（0.6.9 装机）：「双指长按有震动，但比较难触发滚轮，经常变成长按右键/拖动或平移缩放」。
     *
     * 根因（实测数据）：真人双指按住时，两指各自的位移累加高达 **90~100px**（每根手指都在自己抖），
     * 但两指的**中心**只漂 **2~4px**。而旧判据用的是累加值 vs `scaledTouchSlop`（真机 3x ≈ 24px）——
     * 于是「累加 < slop」这条永不可能被真人满足，长按几乎必然失败，手势全被解析成平移/缩放。
     *
     * 本用例用一层真实的抖动（每帧每指 0.5~3px、共 30 帧约 480ms）复现：判据必须是中心漂移才过得去。
     * ⚠️ 若把判据改回累加口径，这条测试必须失败 —— 拿它当护栏。
     */
    @Test
    fun twoFingerHoldSurvivesRealisticHandJitter() {
        // 用真机量级的 slop：3x 密度 → scaledTouchSlop ≈ 24px。
        val deviceEngine = TouchGestureEngine(
            touchSlopPx = 24f,
            emit = { events += it; true },
            relativeCoordinates = { _, _, cx, cy, r -> r[0] = cx; r[1] = cy; true },
            onPointerMoved = { _, _ -> },
            panViewport = { _, _ -> false },
            zoomViewport = { _, _, _, _, _ -> },
            onLongPress = { longPressFeedback++ },
            clockMs = { nowMs },
        )
        // 两指落点相距 40px，与真机手型一致。
        var f1x = 100f; var f1y = 400f
        var f2x = 140f; var f2y = 400f
        deviceEngine.down(3, point(f1x, f1y))
        deviceEngine.pointerDown(3, f1x, f1y, 8, f2x, f2y, 2)
        // 30 帧 × 16ms = 480ms，两指各自低频漂移（不同方向，模拟两只手不平行）。
        val jitter = listOf(
            1.5f to 1.2f, -1.0f to 0.8f, 2.0f to -1.5f, -1.5f to -0.5f,
            1.2f to 2.0f, -2.0f to 1.0f, 1.8f to -1.2f, -1.0f to -1.8f,
            0.8f to 1.5f, -1.6f to 0.6f, 2.2f to -0.8f, -1.2f to -1.4f,
            1.4f to 1.0f, -1.8f to 1.6f, 1.0f to -1.8f, -0.6f to -1.0f,
        )
        var t = 0L
        for (i in 0 until 30) {
            t += 16; nowMs = t
            val (d, e) = jitter[i % jitter.size]
            f1x += d; f1y += d * 0.6f
            f2x += e; f2y += e * 0.6f
            deviceEngine.move(3, f1x, f1y, 8, f2x, f2y, 2)
        }
        assertEquals("按住够久后长按必须成立（中心只漂了 2~4px）", 1, longPressFeedback)
        // 真正开始拖动：这次是两根手指同向移动，中心明显位移。
        t += 16; nowMs = t
        deviceEngine.move(3, f1x, f1y + 60f, 8, f2x, f2y + 60f, 2)
        t += 16; nowMs = t
        deviceEngine.move(3, f1x, f1y + 120f, 8, f2x, f2y + 120f, 2)
        deviceEngine.up(3, point(f1x, f1y + 120f))

        assertTrue(
            "真机抖动下长按后拖动应当出滚轮",
            events.any { it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL },
        )
    }

    /**
     * ★ 反面确认：两指**同向**明显移动（真正的"要平移"）不能被误判成长按。
     *
     * 中心漂移判据可能过于宽松 —— 这条守着它不会把平移吃掉。
     */
    @Test
    fun twoFingerCentreTravelIsNotMistakenForAHold() {
        viewportConsumesPan = true
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        // 两指同向、每帧走 15px：中心每帧也走 15px，很快就超 slop。
        nowMs = 100
        engine.move(mapOf(3 to point(25f, 25f), 8 to point(45f, 45f)))
        nowMs = 200
        engine.move(mapOf(3 to point(40f, 40f), 8 to point(60f, 60f)))
        nowMs = 600   // 即使时钟越过阈值，手势早已解析成平移，不该再变长按

        assertEquals("平移必须仍被解析为 PAN，不触发长按", 0, longPressFeedback)
        assertTrue("平移应该落到视口", viewportPans.isNotEmpty())
        assertTrue("不能出滚轮", events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
    }

    /** 双击（不拖）仍然是普通的左键双击。 */
    @Test
    fun doubleTapWithoutDragIsADoubleClick() {
        engine.down(2, point(100f, 100f))
        engine.up(2, point(100f, 100f))
        nowMs = 120
        engine.down(2, point(105f, 104f))
        engine.up(2, point(105f, 104f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
    }

    /** A hold that never travels right clicks on release, and buzzes once it is recognised. */
    @Test
    fun longPressWithoutMovingClicksRightAndBuzzes() {
        engine.down(2, point(100f, 100f))
        nowMs = 600
        engine.up(2, point(100f, 100f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_RIGHT),
                event(InputType.MOUSE_RIGHT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
        assertEquals(1, longPressFeedback)
    }

    /** A hold that then travels holds the left button down: the touch mode's drag-and-drop gesture. */
    @Test
    fun longPressThenDragHoldsLeftButtonAndReleasesOnFingerUp() {
        engine.down(2, point(100f, 100f))
        nowMs = 600
        engine.move(mapOf(2 to point(104f, 100f)))   // past the hold threshold, still inside the slop
        engine.move(mapOf(2 to point(120f, 100f)))   // past the slop -> drag starts
        engine.up(2, point(120f, 100f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_MOVE, value1 = 33_030, value2 = 32_768),
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_MOVE, value1 = 34_078, value2 = 32_768),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
        assertEquals(1, longPressFeedback)
    }

    /** A quick tap must stay a left click — the hold threshold has to be respected. */
    @Test
    fun aPressShorterThanTheHoldThresholdStillLeftClicks() {
        engine.down(2, point(100f, 100f))
        // 明确停在阈值**之前**（阈值 300ms，这里 200ms），不要把时长写成阈值本身 ——
        // 判据是 `>= LONG_PRESS_MS`，正好相等会被判成长按，用例就会随阈值一起漂。
        nowMs = 200
        engine.up(2, point(100f, 100f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_LEFT),
                event(InputType.MOUSE_LEFT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
        assertEquals(0, longPressFeedback)
    }

    /** 手势中途取消，不能留下卡住的左键，也不能补出多余的点击。 */
    @Test
    fun cancelDuringGestureEmitsNothingExtra() {
        engine.down(2, point(100f, 100f))
        engine.up(2, point(100f, 100f))
        nowMs = 120
        engine.down(2, point(105f, 104f))
        val before = events.size
        engine.cancel()

        assertEquals(before, events.size)
        assertEquals(0, longPressFeedback)
    }

    /** 双指长按滚轮进行到一半取消，同样不能留下多余事件。 */
    @Test
    fun cancelDuringTwoFingerHoldScrollLeavesNothingBehind() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        nowMs = 600
        engine.move(mapOf(3 to point(40f, 60f), 8 to point(60f, 80f)))
        engine.move(mapOf(3 to point(50f, 70f), 8 to point(70f, 90f)))
        val before = events.size
        engine.cancel()

        assertEquals("取消不应再产生事件", before, events.size)
    }

    @Test
    fun twoFingerTapClicksRight() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        engine.pointerUp(8, mapOf(3 to point(10f, 10f)))
        engine.up(3, point(10f, 10f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_RIGHT),
                event(InputType.MOUSE_RIGHT, flags = Protocol.INPUT_FLAG_RELEASE),
            ),
            events,
        )
    }

    @Test
    fun stableTwoFingerPanSendsVerticalAndHorizontalWheelOnly() {
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        engine.move(mapOf(8 to point(40f, 50f), 3 to point(20f, 30f)))
        engine.pointerUp(8, mapOf(3 to point(20f, 30f)))
        engine.up(3, point(20f, 30f))

        assertEquals(
            listOf(
                event(InputType.MOUSE_HORIZONTAL_WHEEL, value1 = 30),
                event(InputType.MOUSE_WHEEL, value1 = 60),
            ),
            events,
        )
    }

    @Test
    fun twoFingerSpreadSelectsPinchWithoutSendingWheel() {
        engine.down(3, point(40f, 50f))
        engine.pointerDown(mapOf(3 to point(40f, 50f), 8 to point(60f, 50f)))
        engine.move(mapOf(3 to point(30f, 50f), 8 to point(70f, 50f)))

        assertEquals(listOf(2f), viewportZooms)
        assertTrue(events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
    }

    @Test
    fun zoomedViewportConsumesTwoFingerPanInsteadOfWheel() {
        viewportConsumesPan = true
        engine.down(3, point(10f, 10f))
        engine.pointerDown(mapOf(3 to point(10f, 10f), 8 to point(30f, 30f)))
        engine.move(mapOf(3 to point(20f, 30f), 8 to point(40f, 50f)))

        assertEquals(listOf(point(10f, 20f)), viewportPans)
        assertTrue(events.none {
            it.type == InputType.MOUSE_WHEEL || it.type == InputType.MOUSE_HORIZONTAL_WHEEL
        })
    }

    @Test
    fun relativePointerCoordinatesAreClampedToProtocolRange() {
        engine.down(1, point(0f, 0f))
        engine.move(mapOf(1 to point(5_000f, 5_000f)))
        engine.move(mapOf(1 to point(-5_000f, -5_000f)))

        assertEquals(event(InputType.MOUSE_MOVE, value1 = 65_535, value2 = 65_535), events[0])
        assertEquals(event(InputType.MOUSE_MOVE, value1 = 0, value2 = 0), events[1])
    }

    @Test
    fun resetPointerReturnsVisibleCursorToCenterWithoutSendingRemoteInput() {
        engine.resetPointer()

        assertEquals(listOf(32_768 to 32_768), pointerPositions)
        assertTrue(events.isEmpty())
    }

    @Test
    fun syncPointerAlignsRemoteCursorWithVisibleCursor() {
        engine.syncPointer()

        assertEquals(event(InputType.MOUSE_MOVE, value1 = 32_768, value2 = 32_768), events.single())
        assertEquals(listOf(32_768 to 32_768), pointerPositions)
    }

    private fun point(x: Float, y: Float) = TouchGestureEngine.Point(x, y)

    private fun event(
        type: InputType,
        flags: Int = 0,
        value1: Int = 0,
        value2: Int = 0,
    ) = RemoteInputEvent(type, flags, value1, value2)
}
