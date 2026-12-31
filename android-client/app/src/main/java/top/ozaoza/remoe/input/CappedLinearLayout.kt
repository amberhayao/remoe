package top.ozaoza.remoe.input

import android.content.Context
import android.view.View
import android.widget.LinearLayout
import top.ozaoza.remoe.settings.cappedPanelHeight

/**
 * 一个**高度封顶**的纵向 `LinearLayout`：高度仍由内容决定，只在内容超过上限时截断。
 *
 * ## 为什么不能像以前那样改 `layoutParams.height`
 *
 * 0.7.20 给性能面板加的"超限就钉住"是这样写的：
 *
 * ```
 * it.height = limit                       // limit = 屏高 × 0.6
 * performancePanel.layoutParams = it
 * ```
 *
 * 它把面板的高度**永久**从内容上摘了下来 —— **一次**超限之后，哪怕面板里只剩两行读数，
 * 它也会一直占着整块上限高度。2026-09-30 的真机日志正是这个结果：
 *
 * ```
 * [panel] overlay 1196x1680 root 1280x2800 children 5
 * ```
 *
 * `1680 = 2800 × 0.6` **恰好**等于上限，而 `children 5`（4 列 × 2 行读数 + 3 行细节）
 * 实际只需要约 430px ⇒ 用户看到的就是"性能面板占满整屏、下面一大片空背景"。
 *
 * ★ 所以封顶必须做在**测量**这一层：**内容要多少就给多少，只是不超过上限**。
 *
 * ## [naturalHeight] 与 [maxHeightPx]
 *
 * 顺便把这两个数留下来 —— 诊断日志里（"内容本来要多少" vs "上限是多少" vs "实际多少"）
 * 一对比，就能直接区分"内容真的很多（该加列数）"和"面板被人为撑大（是 bug）"。
 */
class CappedLinearLayout(context: Context) : LinearLayout(context) {

    /**
     * 高度上限占**屏幕高度**的比例。
     *
     * ★ 用屏高而不是父容器的当前高度：面板是按屏幕比例约束的，而父容器的可用高度会随
     *   软键盘、分屏、系统栏显隐忽大忽小 —— 拿它算上限，面板的高度会跟着一起抖。
     * `<= 0` 或 `>= 1` 表示不限制（见 [cappedPanelHeight]）。
     */
    var maxScreenHeightFraction: Float = 0f

    /** 本次测量真正生效的上限（px）；0 表示未限制。 */
    var maxHeightPx: Int = 0
        private set

    /** 最近一次测量中，**内容本身**需要的高度（封顶之前）。 */
    var naturalHeight: Int = 0
        private set

    /** 本次测量用来算上限的那个"屏高"（px）—— 记进日志才能解释上限为什么是这个数。 */
    var screenHeightPx: Int = 0
        private set

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // ★★★ 高度必须用 **UNSPECIFIED** 单独测一遍，才能拿到"内容真正需要多高"。
        //
        //   直接 `super.onMeasure(widthSpec, heightSpec)` 的话：父容器若给的是 `EXACTLY`
        //   （FrameLayout 在若干路径下就会这么给），`LinearLayout` 会**填满父高** ——
        //   `measuredHeight` 于是变成"屏幕高"而不是"内容高"，[naturalHeight] 失真、
        //   封顶算出来的上限也跟着不对，面板就变成一大块带空白的板子
        //   （真机实测：面板 400px 而内容需要 480px，最后两行 details 被裁在面板外，
        //     用户报的"几何三项不显示"+"下面一片空白"就是这个）。
        //   ⇒ 用 UNSPECIFIED 量内容：子 view 仍是 WRAP_CONTENT，量出来的就是它们的自然高度。
        val unboundedHeight = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        super.onMeasure(widthMeasureSpec, unboundedHeight)
        naturalHeight = measuredHeight
        // ★ 上限的基准取"面板真正能占的空间"：优先用**父容器的高度**（它才是这块画面），
        //   再看父给的 spec，最后退 displayMetrics。
        //   ★ 不用 displayMetrics 优先：分屏、自由窗口、旋转过程中它都可能与实际可用高度不一致；
        //     真机上就出现过"面板几乎占满整屏"，而静态读代码看不出来。
        val parentHeight = (parent as? View)?.height ?: 0
        screenHeightPx = when {
            parentHeight > 0 -> parentHeight
            MeasureSpec.getSize(heightMeasureSpec) > 0 -> MeasureSpec.getSize(heightMeasureSpec)
            else -> resources.displayMetrics.heightPixels
        }
        maxHeightPx = cappedPanelHeight(
            naturalHeightPx = naturalHeight,
            screenHeightPx = screenHeightPx,
            maxFraction = maxScreenHeightFraction,
        )
        if (maxHeightPx in 1 until naturalHeight) {
            setMeasuredDimension(measuredWidth, maxHeightPx)
        } else {
            // 内容和父给的宽度都要保住：UNSPECIFIED 只影响高度那一维。
            setMeasuredDimension(measuredWidth, naturalHeight)
        }
    }
}
