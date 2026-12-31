package top.ozaoza.remoe.settings

import android.content.Context

/**
 * The action column's user-adjustable behaviour and appearance.
 *
 * ## Why every one of these is a setting
 *
 * The column was authored for one phone and one pair of hands: labels showed for a fixed 4s, the
 * whole thing folded away after a fixed 30s, one row was 38dp, and the label slot was 64dp. On a
 * tablet the fixed sizes are too small; on a small phone they crowd the picture; and the label slot
 * left a gap the user noticed on every button ("文字右侧仍然有空位"). Rather than re-guess one
 * compromise for every device, the numbers become the user's.
 *
 * ## The two timeouts and their precedence
 *
 * [labelVisibleMillis] controls the **text**. [collapseMillis] controls the **whole column**. They
 * are independent, and the column's timeout wins by construction: when the column folds away there
 * is no text left to show. That is what "按钮显示时间优先级高于文字显示时间" means in practice —
 * a label set to "always" still disappears if the column itself has timed out.
 */
data class ActionBarSettings(
    /**
     * How long the label stays up after the last interaction.
     *
     *  * [LABEL_ALWAYS] (-1) — never hide the label (while the column is open).
     *  * [LABEL_HIDDEN] (0) — never show it: the column is icons only.
     *  * 1..[MAX_LABEL_VISIBLE_MILLIS] — show it for that many milliseconds.
     *
     * ★ "Never hide" now also means **touching the desktop does not retract it** — see
     * [RemoteActionBar.collapseLabelsNow]. A setting that says "always" has to mean always, or the
     * user cannot tell "the setting is not respected" from "the app decided otherwise".
     */
    val labelVisibleMillis: Long = DEFAULT_LABEL_VISIBLE_MILLIS,
    /**
     * How long the whole column stays open without being touched.
     *
     *  * [LABEL_ALWAYS] (-1) — never fold away.
     *  * [MIN_COLLAPSE_MILLIS]..[MAX_COLLAPSE_MILLIS] — fold away after that long.
     */
    val collapseMillis: Long = DEFAULT_COLLAPSE_MILLIS,
    /** Overall size of one row (icon + label), as a percentage of the design size. */
    val scalePercent: Int = DEFAULT_SCALE_PERCENT,
    /** Width of the label slot, in dp. Text shrinks to fit when this is too narrow. */
    val labelWidthDp: Int = DEFAULT_LABEL_WIDTH_DP,
    /**
     * Button order, as a list of button keys. Empty = never reordered, use the built-in order.
     *
     * Keys the running build does not know (a button that was removed) are ignored on apply, and
     * buttons missing from the list keep their relative order at the end — so an old stored order
     * can never make a button disappear.
     */
    val order: List<String> = emptyList(),
    /**
     * Where the user last dragged the whole column, as a fraction (0..1) of the room it has to move
     * in; null = the default corner.
     *
     * ★ A fraction rather than pixels, so the same spot is kept across a rotation or a different
     *   device — see `MainActivity.installToolbarDrag`.
     */
    val positionXFraction: Float? = null,
    val positionYFraction: Float? = null,
    /**
     * How much of the room it *could* use the column may actually take, as a percentage.
     *
     * 100 = the historical behaviour (the full right edge in landscape, half the screen in portrait).
     * Anything less shortens the column, so it covers less of the picture — which is the point: the
     * column sits over the desktop, and on a small screen it is a large share of it.
     */
    val lengthPercent: Int = DEFAULT_LENGTH_PERCENT,
    /**
     * Lay the column out horizontally — menu on the left, buttons running to the right — instead of
     * the default vertical strip down the right edge.
     *
     * ★ Note what "长度" means in each case: it is the dimension the column **grows along**.
     *   Vertical ⇒ it caps the height; horizontal ⇒ it caps the width. That is why one slider is
     *   enough (see `MainActivity.applyRemoteOverlaySizes`).
     */
    val barHorizontal: Boolean = false,
) {

    init {
        require(labelVisibleMillis == LABEL_ALWAYS || labelVisibleMillis in 0..MAX_LABEL_VISIBLE_MILLIS) {
            "action bar label time out of range: $labelVisibleMillis"
        }
        require(collapseMillis == LABEL_ALWAYS || collapseMillis in MIN_COLLAPSE_MILLIS..MAX_COLLAPSE_MILLIS) {
            "action bar collapse time out of range: $collapseMillis"
        }
        require(scalePercent in MIN_SCALE_PERCENT..MAX_SCALE_PERCENT) {
            "action bar scale out of range: $scalePercent"
        }
        require(labelWidthDp in MIN_LABEL_WIDTH_DP..MAX_LABEL_WIDTH_DP) {
            "action bar label width out of range: $labelWidthDp"
        }
        require(positionXFraction == null || positionXFraction in 0f..1f) {
            "action bar x fraction out of range: $positionXFraction"
        }
        require(positionYFraction == null || positionYFraction in 0f..1f) {
            "action bar y fraction out of range: $positionYFraction"
        }
        require(lengthPercent in MIN_LENGTH_PERCENT..MAX_LENGTH_PERCENT) {
            "action bar length out of range: $lengthPercent"
        }
    }

    /** True when the user asked for icons only. */
    val labelsNeverShown: Boolean get() = labelVisibleMillis == LABEL_HIDDEN

    /** True when the label, once shown, should stay until the column folds. */
    val labelsNeverHide: Boolean get() = labelVisibleMillis == LABEL_ALWAYS

    /** True when the column should stay open until the user closes it. */
    val barNeverCollapses: Boolean get() = collapseMillis == LABEL_ALWAYS

    companion object {
        /** The "always" sentinel, shared by both timeouts. */
        const val LABEL_ALWAYS = -1L

        /** "Do not show the label at all." */
        const val LABEL_HIDDEN = 0L

        /** Ceiling for the label timeout: the user asked for 0..10s. */
        const val MAX_LABEL_VISIBLE_MILLIS = 10_000L

        /** The long-standing value, kept so an untouched install behaves as before. */
        const val DEFAULT_LABEL_VISIBLE_MILLIS = 4_000L

        /** The user asked for 10..180s for the column. */
        const val MIN_COLLAPSE_MILLIS = 10_000L
        const val MAX_COLLAPSE_MILLIS = 180_000L

        /** The long-standing value. */
        const val DEFAULT_COLLAPSE_MILLIS = 30_000L

        /** 30% still shows a few rows; 100% is "use everything available" — the old behaviour. */
        const val MIN_LENGTH_PERCENT = 30
        const val MAX_LENGTH_PERCENT = 100
        const val DEFAULT_LENGTH_PERCENT = 100

        /**
         * 60% keeps every glyph legible; above 160% a single row starts crowding a phone in
         * portrait, where the column shares the screen with the picture.
         */
        const val MIN_SCALE_PERCENT = 60
        const val MAX_SCALE_PERCENT = 160
        const val DEFAULT_SCALE_PERCENT = 100

        /**
         * The label slot.
         *
         * The default is narrower than the historical 64dp on purpose: the longest label is four
         * CJK glyphs ("隐藏性能"), which at 12sp plus the 2dp+6dp padding comes to roughly 56dp, so
         * 64dp always carried a visible gap on the right of every button. 56dp removes it while
         * still fitting that label at the design size — the auto-shrink below is only a safety net
         * for a user who narrows it further, or for a device with a large font scale.
         */
        const val MIN_LABEL_WIDTH_DP = 34
        const val MAX_LABEL_WIDTH_DP = 120
        const val DEFAULT_LABEL_WIDTH_DP = 56

        /** Design size of one row and of the icon slot inside it, in dp. */
        const val BASE_ROW_DP = 38
        const val BASE_ICON_DP = 38

        /** Label text size at 100% scale, in sp. */
        const val BASE_LABEL_SP = 12f

        /**
         * The smallest size the label may auto-shrink to.
         *
         * ★ This is a **fraction of the current design size**, not a fixed sp value: with a fixed
         * floor the drawer had only one step left at small scales (min and max both rounded to 7sp),
         * so auto-sizing had nothing to work with and the label was simply clipped. Expressed as a
         * fraction it always leaves the shrinker a real range.
         */
        const val MIN_LABEL_SP_FRACTION = 0.45f

        /** Absolute floor, so an extreme scale cannot produce a zero/negative text size. */
        const val MIN_LABEL_SP_ABSOLUTE = 4f

        /**
         * The integer sp range auto-sizing may use when the design size is [maxSp].
         *
         * ★ Guaranteed to be a **real** range whenever one is possible: the floor is a fraction of the
         * design size, and it is clamped to at most `max - 1`. A range that collapses to a single
         * value turns auto-sizing into a no-op — the text then never shrinks, so a narrow slot clips
         * it, **and** Android's own validation sits exactly on that degenerate boundary. Both reported
         * symptoms ("crashes below 67" and "text clipped at the smallest size") came from that state.
         *
         * Pure and public so it can be unit-tested across every supported scale; the widget just
         * consumes it.
         */
        fun labelShrinkRange(maxSp: Float): IntRange {
            val maxInt = maxSp.toInt().coerceAtLeast(1)
            val floor = maxOf(maxSp * MIN_LABEL_SP_FRACTION, MIN_LABEL_SP_ABSOLUTE)
            val minInt = floor.toInt()
                .coerceIn(1, maxInt)
                .coerceAtMost(maxInt - 1)
                .coerceAtLeast(1)
            return minInt..maxInt
        }
    }
}

/**
 * 把"面板内容想要的高度"封顶到屏幕高度的一个比例之内。
 *
 * ★ 顶层函数而不是某个设置类的成员：用它的既有**性能面板**、也有 [CappedLinearLayout]
 *   这样的通用容器 —— "上限"的语义只该有一份。
 *
 * ★ 抽成纯函数，是为了把三个边界都穷举出来（见单测）：内容本来就够矮 ⇒ 原样返回；
 *   内容**恰好等于**上限 ⇒ 原样返回；内容超过上限 ⇒ 返回上限。
 *
 * ★★ 为什么封顶只能做在"高度"这一层，而不能像 0.7.20 那样把 `layoutParams.height`
 *   写死成上限：后者把面板高度**永久**从内容上摘了下来 —— 一次超限之后，哪怕只剩两行读数，
 *   面板也一直占着整块上限高度。2026-09-30 的真机日志正是这个结果：
 *   `[panel] overlay 1196x1680 root 1280x2800 children 5`
 *   （`1680 = 2800 × 0.6` 恰好是上限，而 5 个子 view 只需要约 430px）
 *   ⇒ 用户看到的就是"性能面板占满整屏、下面一大片空背景"。
 *
 * 屏高未知（`<= 0`）或比例不合法（`NaN` / `<= 0` / `>= 1`）时**不封顶**：
 * 宁可不限制，也别把它压成 0。
 */
fun cappedPanelHeight(
    naturalHeightPx: Int,
    screenHeightPx: Int,
    maxFraction: Float,
): Int {
    if (naturalHeightPx <= 0 || screenHeightPx <= 0) return naturalHeightPx
    // ★ 写成"必须落在 (0,1)"而不是逐个排除，这样 NaN 也会被这一句挡掉
    //   （`NaN <= 0f` 与 `NaN >= 1f` 同时为 false，逐个排除会漏掉它）。
    if (!(maxFraction > 0f && maxFraction < 1f)) return naturalHeightPx
    return minOf(naturalHeightPx, (screenHeightPx * maxFraction).toInt())
}

/**
 * Which lines the performance overlay shows, how it is laid out, and how big it is.
 *
 * Every line is a switch rather than a fixed layout because the overlay sits on top of the picture:
 * on a phone the full set covers a meaningful part of the desktop, while on a tablet there is room
 * for all of it. The user picks.
 *
 * ★ The pointer/geometry readout used to be one switch for all of it. It is three now: the size
 * lines, the view/zoom lines and the pointer line answer different questions, and wanting the
 * pointer coordinates while not caring about the viewport box is a completely normal preference.
 */
data class PerformancePanelSettings(
    val showFps: Boolean = true,
    val showBitrate: Boolean = true,
    val showDataRate: Boolean = true,
    val showLoss: Boolean = true,
    /** The codec the host actually negotiated (from the WebRTC inbound-rtp stats). */
    val showCodec: Boolean = true,
    /** Average time the decoder spends on one frame. */
    val showDecodeMs: Boolean = true,
    /**
     * Average time the **host** spends encoding one frame.
     *
     * The only line here that costs the Host something to produce, which is why it is switchable on
     * its own — and why turning it off stops the measurement at the source instead of merely hiding
     * the number.
     */
    val showHostEncodeMs: Boolean = true,
    /** Desktop and window size. */
    val showGeometrySize: Boolean = true,
    /** Zoom, box shape, portrait flag. */
    val showGeometryView: Boolean = true,
    /** The pointer position and the screen pixel it maps to. */
    val showGeometryPointer: Boolean = true,
    /**
     * The translucent backing behind the readouts.
     *
     * Off leaves the text floating on the picture — readable over a dark desktop, hard over a
     * light one. Kept as a switch because "which of the two is worse" depends entirely on what the
     * desktop looks like.
     */
    val showBackground: Boolean = true,
    /** Size of the readout text, and of the gaps between readouts, as a percentage. */
    val fontScalePercent: Int = DEFAULT_FONT_SCALE_PERCENT,
    /**
     * Minimum gap between two readout columns, in dp.
     *
     * The user's number, because the columns are sized by their own widest text (see
     * `renderPerformanceStats`) and whether that looks cramped or loose is a matter of taste — the
     * user asked for exactly this knob after the fixed 4dp still read as "too wide".
     */
    val gapDp: Int = DEFAULT_GAP_DP,
    /**
     * Where the user last dragged the overlay, as a fraction (0..1) of the free space; null = the
     * default top-left corner.
     *
     * ★ A fraction, not pixels: the same spot is wanted on a rotated screen or a different device,
     *   whereas raw pixels would put it off-screen.
     */
    val positionXFraction: Float? = null,
    val positionYFraction: Float? = null,
) {

    init {
        require(fontScalePercent in MIN_FONT_SCALE_PERCENT..MAX_FONT_SCALE_PERCENT) {
            "performance panel font scale out of range: $fontScalePercent"
        }
        require(gapDp in MIN_GAP_DP..MAX_GAP_DP) {
            "performance panel gap out of range: $gapDp"
        }
        require(positionXFraction == null || positionXFraction in 0f..1f) {
            "performance panel x fraction out of range: $positionXFraction"
        }
        require(positionYFraction == null || positionYFraction in 0f..1f) {
            "performance panel y fraction out of range: $positionYFraction"
        }
    }

    /** Text and gap multiplier. */
    val fontScale: Float get() = fontScalePercent / 100f

    /** Every switch, paired with a stable key + label, in the order the settings panel lists them. */
    val items: List<Item>
        get() = listOf(
            Item("fps", "解码 FPS", showFps),
            Item("bitrate", "接收码率", showBitrate),
            Item("dataRate", "实际网速", showDataRate),
            Item("loss", "丢帧事件", showLoss),
            Item("codec", "编码格式", showCodec),
            Item("decodeMs", "解码耗时", showDecodeMs),
            Item("hostEncodeMs", "编码耗时", showHostEncodeMs),
            Item("geometrySize", "桌面/窗口尺寸", showGeometrySize),
            Item("geometryView", "缩放/盒型/竖屏", showGeometryView),
            Item("geometryPointer", "指针坐标", showGeometryPointer),
            Item("background", "面板背景", showBackground),
        )

    /**
     * True when no **content** line is enabled — the background switch does not count as content,
     * so "only 面板背景 is on" still means the overlay has nothing to say and should say so.
     */
    val showsNoReadouts: Boolean
        get() = !showFps && !showBitrate && !showDataRate && !showLoss &&
            !showCodec && !showDecodeMs && !showHostEncodeMs &&
            !showGeometrySize && !showGeometryView && !showGeometryPointer

    fun with(key: String, enabled: Boolean): PerformancePanelSettings = when (key) {
        "fps" -> copy(showFps = enabled)
        "bitrate" -> copy(showBitrate = enabled)
        "dataRate" -> copy(showDataRate = enabled)
        "loss" -> copy(showLoss = enabled)
        "codec" -> copy(showCodec = enabled)
        "decodeMs" -> copy(showDecodeMs = enabled)
        "hostEncodeMs" -> copy(showHostEncodeMs = enabled)
        "geometrySize" -> copy(showGeometrySize = enabled)
        "geometryView" -> copy(showGeometryView = enabled)
        "geometryPointer" -> copy(showGeometryPointer = enabled)
        "background" -> copy(showBackground = enabled)
        else -> this
    }

    /** One switchable overlay line. [key] is what [with] matches on and what is stored. */
    data class Item(val key: String, val label: String, val enabled: Boolean)

    companion object {
        const val MIN_FONT_SCALE_PERCENT = 70
        const val MAX_FONT_SCALE_PERCENT = 180
        const val DEFAULT_FONT_SCALE_PERCENT = 100

        /** 0 lets the user pack columns edge to edge; 24 is already very airy for this content. */
        const val MIN_GAP_DP = 0
        const val MAX_GAP_DP = 24
        const val DEFAULT_GAP_DP = 4
    }
}

/**
 * Persists [ActionBarSettings] and [PerformancePanelSettings].
 *
 * One store for both because they are two halves of the same question — "how should the session
 * screen look" — and are edited from the same panel.
 */
class SessionUiSettingsStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    /**
     * Reads the stored action-bar settings.
     *
     * Wrapped because [ActionBarSettings] validates its own ranges: a value written by a future (or
     * corrupted) store that this build considers out of range would otherwise throw on startup and
     * take the whole app down. Falling back to the defaults loses an appearance preference, which is
     * the right size of failure.
     */
    fun loadActionBar(): ActionBarSettings = runCatching {
        ActionBarSettings(
            labelVisibleMillis = preferences.getLong(
                KEY_LABEL_MILLIS,
                ActionBarSettings.DEFAULT_LABEL_VISIBLE_MILLIS,
            ),
            collapseMillis = preferences.getLong(
                KEY_COLLAPSE_MILLIS,
                ActionBarSettings.DEFAULT_COLLAPSE_MILLIS,
            ),
            scalePercent = preferences.getInt(
                KEY_SCALE_PERCENT,
                ActionBarSettings.DEFAULT_SCALE_PERCENT,
            ),
            labelWidthDp = preferences.getInt(
                KEY_LABEL_WIDTH_DP,
                ActionBarSettings.DEFAULT_LABEL_WIDTH_DP,
            ),
            order = readOrder(),
            positionXFraction = readFraction(KEY_X_FRACTION),
            positionYFraction = readFraction(KEY_Y_FRACTION),
            lengthPercent = preferences.getInt(
                KEY_LENGTH_PERCENT,
                ActionBarSettings.DEFAULT_LENGTH_PERCENT,
            ),
            barHorizontal = preferences.getBoolean(KEY_BAR_HORIZONTAL, false),
        )
    }.getOrDefault(ActionBarSettings())

    fun saveActionBar(settings: ActionBarSettings) {
        preferences.edit()
            .putLong(KEY_LABEL_MILLIS, settings.labelVisibleMillis)
            .putLong(KEY_COLLAPSE_MILLIS, settings.collapseMillis)
            .putInt(KEY_SCALE_PERCENT, settings.scalePercent)
            .putInt(KEY_LABEL_WIDTH_DP, settings.labelWidthDp)
            .putString(KEY_ORDER, settings.order.joinToString(ORDER_SEPARATOR))
            .putFloat(KEY_X_FRACTION, settings.positionXFraction ?: NO_POSITION)
            .putFloat(KEY_Y_FRACTION, settings.positionYFraction ?: NO_POSITION)
            .putInt(KEY_LENGTH_PERCENT, settings.lengthPercent)
            .putBoolean(KEY_BAR_HORIZONTAL, settings.barHorizontal)
            .apply()
    }

    /** `NO_POSITION` on disk means "never dragged" — the sentinel is what keeps "corner" distinct. */
    private fun readFraction(key: String): Float? =
        preferences.getFloat(key, NO_POSITION).takeIf { it != NO_POSITION }

    /** Keys never contain the separator, so a plain split is enough. */
    private fun readOrder(): List<String> =
        preferences.getString(KEY_ORDER, null)
            ?.split(ORDER_SEPARATOR)
            ?.filter { it.isNotEmpty() }
            ?: emptyList()

    fun loadPerformancePanel(): PerformancePanelSettings {
        val defaults = PerformancePanelSettings()
        return runCatching {
            PerformancePanelSettings(
                showFps = preferences.getBoolean(KEY_PANEL_FPS, defaults.showFps),
                showBitrate = preferences.getBoolean(KEY_PANEL_BITRATE, defaults.showBitrate),
                showDataRate = preferences.getBoolean(KEY_PANEL_DATA_RATE, defaults.showDataRate),
                showLoss = preferences.getBoolean(KEY_PANEL_LOSS, defaults.showLoss),
                showCodec = preferences.getBoolean(KEY_PANEL_CODEC, defaults.showCodec),
                showDecodeMs = preferences.getBoolean(KEY_PANEL_DECODE_MS, defaults.showDecodeMs),
                showHostEncodeMs = preferences.getBoolean(
                    KEY_PANEL_HOST_ENCODE_MS,
                    defaults.showHostEncodeMs,
                ),
                showGeometrySize = preferences.getBoolean(
                    KEY_PANEL_GEOMETRY_SIZE,
                    defaults.showGeometrySize,
                ),
                showGeometryView = preferences.getBoolean(
                    KEY_PANEL_GEOMETRY_VIEW,
                    defaults.showGeometryView,
                ),
                showGeometryPointer = preferences.getBoolean(
                    KEY_PANEL_GEOMETRY_POINTER,
                    defaults.showGeometryPointer,
                ),
                showBackground = preferences.getBoolean(
                    KEY_PANEL_BACKGROUND,
                    defaults.showBackground,
                ),
                fontScalePercent = preferences.getInt(
                    KEY_PANEL_FONT_SCALE,
                    defaults.fontScalePercent,
                ),
                gapDp = preferences.getInt(KEY_PANEL_GAP_DP, defaults.gapDp),
                positionXFraction = readFraction(KEY_PANEL_X_FRACTION),
                positionYFraction = readFraction(KEY_PANEL_Y_FRACTION),
            )
        }.getOrDefault(defaults)
    }

    fun savePerformancePanel(settings: PerformancePanelSettings) {
        preferences.edit()
            .putBoolean(KEY_PANEL_FPS, settings.showFps)
            .putBoolean(KEY_PANEL_BITRATE, settings.showBitrate)
            .putBoolean(KEY_PANEL_DATA_RATE, settings.showDataRate)
            .putBoolean(KEY_PANEL_LOSS, settings.showLoss)
            .putBoolean(KEY_PANEL_CODEC, settings.showCodec)
            .putBoolean(KEY_PANEL_DECODE_MS, settings.showDecodeMs)
            .putBoolean(KEY_PANEL_HOST_ENCODE_MS, settings.showHostEncodeMs)
            .putBoolean(KEY_PANEL_GEOMETRY_SIZE, settings.showGeometrySize)
            .putBoolean(KEY_PANEL_GEOMETRY_VIEW, settings.showGeometryView)
            .putBoolean(KEY_PANEL_GEOMETRY_POINTER, settings.showGeometryPointer)
            .putBoolean(KEY_PANEL_BACKGROUND, settings.showBackground)
            .putInt(KEY_PANEL_FONT_SCALE, settings.fontScalePercent)
            .putInt(KEY_PANEL_GAP_DP, settings.gapDp)
            .putFloat(KEY_PANEL_X_FRACTION, settings.positionXFraction ?: NO_POSITION)
            .putFloat(KEY_PANEL_Y_FRACTION, settings.positionYFraction ?: NO_POSITION)
            .apply()
    }

    private companion object {
        const val PREFERENCES_NAME = "session_ui_settings"
        const val KEY_LABEL_MILLIS = "action_label_millis"
        const val KEY_COLLAPSE_MILLIS = "action_collapse_millis"
        const val KEY_SCALE_PERCENT = "action_scale_percent"
        const val KEY_LABEL_WIDTH_DP = "action_label_width_dp"
        const val KEY_ORDER = "action_order"
        const val KEY_X_FRACTION = "action_x_fraction"
        const val KEY_Y_FRACTION = "action_y_fraction"
        const val KEY_LENGTH_PERCENT = "action_length_percent"
        const val KEY_BAR_HORIZONTAL = "action_bar_horizontal"
        const val KEY_PANEL_FPS = "panel_fps"
        const val KEY_PANEL_BITRATE = "panel_bitrate"
        const val KEY_PANEL_DATA_RATE = "panel_data_rate"
        const val KEY_PANEL_LOSS = "panel_loss"
        const val KEY_PANEL_CODEC = "panel_codec"
        const val KEY_PANEL_DECODE_MS = "panel_decode_ms"
        const val KEY_PANEL_HOST_ENCODE_MS = "panel_host_encode_ms"
        const val KEY_PANEL_GEOMETRY_SIZE = "panel_geometry_size"
        const val KEY_PANEL_GEOMETRY_VIEW = "panel_geometry_view"
        const val KEY_PANEL_GEOMETRY_POINTER = "panel_geometry_pointer"
        const val KEY_PANEL_BACKGROUND = "panel_background"
        const val KEY_PANEL_FONT_SCALE = "panel_font_scale"
        const val KEY_PANEL_GAP_DP = "panel_gap_dp"
        const val KEY_PANEL_X_FRACTION = "panel_x_fraction"
        const val KEY_PANEL_Y_FRACTION = "panel_y_fraction"

        /** Sentinel for "the user has never dragged the panel". */
        const val NO_POSITION = -1f
        const val ORDER_SEPARATOR = ","
    }
}
