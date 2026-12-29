package top.ozaoza.remoe.rtc

import android.content.Context
import android.graphics.SurfaceTexture
import android.util.AttributeSet
import android.view.TextureView
import org.webrtc.EglBase
import org.webrtc.EglRenderer
import org.webrtc.GlRectDrawer
import org.webrtc.RendererCommon
import org.webrtc.VideoFrame
import org.webrtc.VideoSink

/** WebRTC EGL renderer backed by TextureView for devices with broken SurfaceView composition. */
class TextureViewVideoRenderer @JvmOverloads constructor(
    context: Context,
    attributes: AttributeSet? = null,
) : TextureView(context, attributes), TextureView.SurfaceTextureListener, VideoSink {
    private val eglRenderer = EglRenderer("TextureViewVideoRenderer")
    private var rendererEvents: RendererCommon.RendererEvents? = null
    private var initialized = false
    private var firstFrameRendered = false
    private var frameWidth = 0
    private var frameHeight = 0
    private var frameRotation = 0
    @Volatile private var desktopGeometry = false

    /**
     * Surface 生命周期事件的出口，接到诊断日志上。
     *
     * ★ 加它是因为"画面出不来"这条线上一轮完全看不见：渲染器丢掉了 EGL surface、或者
     *   surface 根本没重建，客户端日志里都**没有任何痕迹**，只能靠猜。
     *   这几个事件是全链路里唯一能区分"surface 没了"和"帧没来"的观测点。
     */
    var onSurfaceEvent: ((String) -> Unit)? = null

    /** Decoded video dimensions after applying the frame rotation; not necessarily desktop pixels. */
    val naturalWidth: Int get() = frameWidth
    val naturalHeight: Int get() = frameHeight

    init {
        surfaceTextureListener = this
        isOpaque = true
    }

    fun init(sharedContext: EglBase.Context, events: RendererCommon.RendererEvents) {
        check(!initialized) { "TextureViewVideoRenderer is already initialized" }
        rendererEvents = events
        eglRenderer.init(sharedContext, EglBase.CONFIG_PLAIN, GlRectDrawer())
        eglRenderer.addRenderListener {
            if (!firstFrameRendered) {
                firstFrameRendered = true
                rendererEvents?.onFirstFrameRendered()
            }
        }
        initialized = true
        if (isAvailable) surfaceTexture?.let(eglRenderer::createEglSurface)
        updateLayoutAspectRatio(width, height)
    }

    fun setMirror(mirror: Boolean) = eglRenderer.setMirror(mirror)

    /** The View fits the desktop; EGL must sample the entire coded frame into that rectangle. */
    fun useDesktopGeometry() {
        desktopGeometry = true
        // 0 selects the frame aspect ratio in WebRTC, disabling its layout-aspect crop.
        eglRenderer.setLayoutAspectRatio(0f)
    }

    /**
     * Ignored on purpose.
     *
     * Aspect fitting is done by [ViewportTransform] rather than the WebRTC layout measure, because
     * the layout measure would force the view to the video's aspect ratio and fight the rotation
     * transform (which needs the surface to fill its container). Kept as a no-op so callers can
     * still express intent.
     */
    fun setScalingType(scalingType: RendererCommon.ScalingType) = Unit

    fun clearImage() = eglRenderer.clearImage()

    fun release() {
        initialized = false
        rendererEvents = null
        eglRenderer.release()
    }

    override fun onFrame(frame: VideoFrame) {
        val width = frame.rotatedWidth
        val height = frame.rotatedHeight
        if (width != frameWidth || height != frameHeight || frame.rotation != frameRotation) {
            frameWidth = width
            frameHeight = height
            frameRotation = frame.rotation
            rendererEvents?.onFrameResolutionChanged(width, height, frame.rotation)
            if (!desktopGeometry) post { requestLayout() }
        }
        eglRenderer.onFrame(frame)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // Fill the container. Shape (letterboxing, fitting, zoom) is owned by ViewportTransform, so
        // the surface must not shrink-wrap the video.
        setMeasuredDimension(
            MeasureSpec.getSize(widthMeasureSpec),
            MeasureSpec.getSize(heightMeasureSpec),
        )
    }

    override fun onSurfaceTextureAvailable(texture: SurfaceTexture, width: Int, height: Int) {
        onSurfaceEvent?.invoke("surface available ${width}x$height initialized=$initialized")
        if (initialized) eglRenderer.createEglSurface(texture)
        updateLayoutAspectRatio(width, height)
    }

    override fun onSurfaceTextureSizeChanged(texture: SurfaceTexture, width: Int, height: Int) {
        updateLayoutAspectRatio(width, height)
    }

    /**
     * Surface 被销毁：**只通知渲染器放掉它，绝不等**。
     *
     * ★★ 这里原先有一段 `ThreadUtils.awaitUninterruptibly` —— 那是本次"黑屏连不回来、
     *    只能杀进程"的根因（归档铁律 80）。
     *
     * `releaseEglSurface` 只是往 **EGL 渲染线程**投一个任务。而这条回调本身跑在**主线程**上。
     * 于是：
     *   - App 在后台被冻结时，EGL 线程可能压根不被调度 ⇒ 主线程**一直等**；
     *   - 更糟的是这个回调发生在**屏幕熄灭 / 窗口 surface 销毁**的时刻，也常常正是最不
     *     该阻塞的一刻。
     * 结果不是"渲染慢一拍"，而是**主线程永久阻塞**：界面不再刷新、所有 `postUi` 的恢复任务
     * 排队不执行、手动断开重连也没反应 —— 真机表现就是"黑屏、连不回来、必须杀进程重开"，
     * 而之前弹出的那次「remoe 无响应」就是同一件事。
     *
     * 返回 `true` 表示 SurfaceTexture 交给系统释放，所以这里本来也不需要等它——
     * 传一个空完成回调即可。
     */
    override fun onSurfaceTextureDestroyed(texture: SurfaceTexture): Boolean {
        onSurfaceEvent?.invoke("surface destroyed initialized=$initialized")
        if (!initialized) return true
        // 空回调：只投递，不等待。
        eglRenderer.releaseEglSurface { }
        return true
    }

    override fun onSurfaceTextureUpdated(texture: SurfaceTexture) = Unit

    private fun updateLayoutAspectRatio(width: Int, height: Int) {
        if (!desktopGeometry && width > 0 && height > 0) {
            eglRenderer.setLayoutAspectRatio(width.toFloat() / height)
        }
    }
}
