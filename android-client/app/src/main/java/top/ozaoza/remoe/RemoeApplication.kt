package top.ozaoza.remoe

import android.app.Application
import androidx.core.content.pm.PackageInfoCompat
import okhttp3.OkHttpClient
import top.ozaoza.remoe.diagnostics.DiagnosticLog
import top.ozaoza.remoe.rtc.RtcRuntime

class RemoeApplication : Application() {
    private val runtimeLock = Any()
    private var runtime: RtcRuntime? = null

    /**
     * 整个进程共用的 WebRTC 运行时：**共享 EGL context** + 解码器工厂 + PeerConnectionFactory。
     *
     * ★ 它是全链路里唯一"换不掉"的一层：渲染器每次新建、会话每次新建、邀请每次重新申请，
     *   但所有渲染器都从**同一个** EglBase 取 context，所有会话都从**同一个**解码器工厂取解码器。
     *   真机上出现过"全新渲染器照样黑屏、只有杀掉进程才恢复"—— 杀进程唯一重置的就是这一层，
     *   所以它必须可重建（[resetRtcRuntime]）。
     */
    val rtcRuntime: RtcRuntime
        get() = runtime ?: synchronized(runtimeLock) {
            runtime ?: RtcRuntime.create(this).also {
                diagnosticLog.append("application", "WebRTC runtime initialized on demand")
                runtime = it
            }
        }

    /**
     * 丢掉并重建整个 WebRTC 运行时。
     *
     * 最典型的触发场景是**屏幕熄灭/系统回收显示资源之后 EGL context 丢失** ——
     * libwebrtc 的 `EglBase` 不会自愈，此后每一次 `createEglSurface` 都建不出可用表面，
     * 表现就是"连上了、会话在、就是黑屏"，而且换渲染器也没用。
     *
     * ★ 调用方必须先确保**没有任何会话和渲染器还在用旧运行时**（顺序在
     *   `MainActivity.resumeConnectionNow` 里有注释）；这里只负责释放。
     */
    fun resetRtcRuntime() {
        val dying = synchronized(runtimeLock) {
            runtime.also { runtime = null }
        } ?: return
        // ★★★ 0.7.35：release() **必须**在独立线程上做 —— 绝不能在调用方的线程上等它。
        //
        // 它内部要跟 EGL / WebRTC 的原生线程握手收尾，而**设备休眠、或 App 被系统冻结时，
        // 那几条线程根本不被调度** ⇒ 调用方**永久阻塞**。
        //
        // 这个调用点的调用方正是 `probeExecutor`（会话准备的**单线程** executor）：
        // 一卡住，整个准备阶段就永远完不成 ⇒ `connectionPreparing` 永远停在 true
        // ⇒ `MainActivity.connect()` 第一行的 `if (connectionPreparing) return`
        //   **把用户的每一次点击静默吃掉** ⇒ 用户看到的是
        //   "黑屏 + 点什么都没反应 + 只有杀进程才行"。
        //
        // ★ 2026-10-02 真机现场确认（`05-探针与诊断/现场-2026-10-02/`）：
        //   日志里 `connection preparation stuck for 12000ms` 反复出现，
        //   而它设的是 12 秒看门狗却过了 **73 分钟**才响 —— 因为看门狗挂在主线程上，
        //   主线程同样被这一行堵住了（看门狗已改为独立线程，见 MainActivity）。
        //
        // ★ 代价：旧运行时的释放变成"尽力而为"，极端情况下可能留下一点资源。
        //   权衡很明确 —— 现在 100% 卡死（唯一出路是杀进程），改完最坏是多占一点内存。
        Thread({
            runCatching { dying.release() }
                .onSuccess { diagnosticLog.append("lifecycle", "old runtime released") }
                .onFailure {
                    diagnosticLog.append("lifecycle", "old runtime release failed: ${it.message}")
                }
        }, "rtc-runtime-release").apply {
            isDaemon = true
            start()
        }
    }
    lateinit var httpClient: OkHttpClient
        private set
    lateinit var diagnosticLog: DiagnosticLog
        private set

    override fun onCreate() {
        super.onCreate()
        diagnosticLog = DiagnosticLog(this)
        httpClient = OkHttpClient.Builder().build()
        // ★ 把版本号写在日志最开头。用户粘贴回来的诊断日志因此自带 build 身份 ——
        //   否则每次都要靠别的线索猜他装的是哪一版（0.6.9~0.6.11 都在改滚轮，极易搞混）。
        //   从 PackageManager 读而不是 BuildConfig：AGP 8+ 默认不生成 BuildConfig，为一个字符串
        //   去开 buildFeatures 不划算。
        val version = runCatching {
            val info = packageManager.getPackageInfo(packageName, 0)
            "${info.versionName} (versionCode ${PackageInfoCompat.getLongVersionCode(info)})"
        }.getOrDefault("unknown")
        diagnosticLog.append("application", "remoe $version started")
    }
}
