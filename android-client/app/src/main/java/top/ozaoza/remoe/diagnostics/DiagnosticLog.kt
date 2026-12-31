package top.ozaoza.remoe.diagnostics

import android.content.Context
import android.os.SystemClock
import android.util.Log
import java.io.File
import java.time.Instant

class DiagnosticLog(context: Context) {
    private val file = File(context.filesDir, "diagnostics/latest.log")
    private val recent = ArrayDeque<String>()

    init {
        file.parentFile?.mkdirs()
        if (file.length() > MAX_FILE_BYTES) {
            file.delete()
        }
    }

    @Synchronized
    fun append(category: String, message: String) {
        val safeCategory = category.take(32).replace(unsafeCharacters, "_")
        val safeMessage = message.replace('\r', ' ').replace('\n', ' ').take(MAX_MESSAGE_LENGTH)
        val line = "${Instant.now()} +${SystemClock.elapsedRealtime()}ms [$safeCategory] $safeMessage"
        recent.addLast(line)
        while (recent.size > MAX_RECENT_LINES) recent.removeFirst()
        Log.i(TAG, "[$safeCategory] $safeMessage")
        runCatching {
            if (file.length() > MAX_FILE_BYTES) file.delete()
            file.appendText("$line\n", Charsets.UTF_8)
        }.onFailure { Log.w(TAG, "Unable to append diagnostic log", it) }
    }

    @Synchronized
    fun snapshot(): String = recent.joinToString("\n")

    fun path(): String = file.absolutePath

    private companion object {
        const val TAG = "RemoeDiagnostic"
        // ★ 2026-09-29 从 200 提到 800。200 行在"重连卡循环"里只够装下十几次重试 ——
        //   而真正要看的是**第一轮**是怎么进去的（谁先失败、判据各是什么），等用户
        //   发现问题、展开诊断面板时，那几行早被后来的重试刷掉了。
        //   多留 600 行的代价只是几十 KB 内存。
        const val MAX_RECENT_LINES = 800
        const val MAX_MESSAGE_LENGTH = 2_048
        const val MAX_FILE_BYTES = 2L * 1024 * 1024
        val unsafeCharacters = Regex("[^A-Za-z0-9_.-]")
    }
}
