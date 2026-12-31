package top.ozaoza.remoe.rtc

/**
 * 回到前台时，要不要自动重连。
 *
 * ★ 单独抽出来的理由：这是个**多条件布尔判断**，而其中大多数组合的正确答案都是"别动" ——
 *   错在这里的代价特别难看：要么用户断开后又自己冒出来一个连接，要么对着一个活得好好的会话
 *   重连、白断一次画面。两种情况都只在真机上、而且只在特定时序下才出现，靠人眼测不划算。
 *   所以把判据做成纯函数，让单测把每一种组合钉住。
 *
 * 五个输入各自回答一个问题：
 *
 *  * [userWantsConnected] —— **用户想不想连着**。用户点过「断开」就是不想；此后任何自动重连
 *    都是错的，哪怕会话确实已经结束。
 *  * [hasSavedRequest] —— 手头有没有可用的连接参数。没有参数就无从恢复（比如进程被杀后重建）。
 *  * [sessionDiedInBackground] —— **已知**它在后台死掉了（host 侧/ICE 报错，或后台超时主动挂起）。
 *  * [sessionIsClosed] —— 会话对象自己说自己已经停了。这条兜住那些不走错误回调的结束路径：
 *    对端正常关闭、ICE 自己判死之后并不一定有人来通知。
 *  * [sessionLooksStale] —— ★ 会话对象**还说自己活着**，但画面已经不再来了。
 *    这条是后来补的，也是最容易漏掉的一条：**进程在后台被冻结时，ICE 的超时回调根本不会被执行**
 *    —— 两边都还"以为"连着，前四条判据会一致地给出"健康"，于是永不重连，用户回来只看到一张
 *    定格画面。判据因此必须落在**用户能感知的那件事**上（还有没有帧），而不是对象状态上。
 *
 *    ★★ 2026-09-29 修正：这条判据原先只覆盖"**曾经有帧、现在停了**"，要求
 *    `lastFrameAtMs > 0`。于是"**连上了却一帧都没画出来**"这一类被判成健康 ——
 *    症状是 host 侧会话健在、一直在推流，客户端全是黑屏，切后台再回来也不重连。
 *    现在由调用方把两种形态合并成一个布尔值传进来：
 *      - 曾经有帧、且距上一帧已超过 `STALE_FRAME_AFTER_MS`；
 *      - 从未有帧、但会话已建立超过 `FIRST_FRAME_GRACE_MS` 且仍未画出来。
 *    **把"从未有帧"也算作 stale 是关键**：它同样是"用户看着黑屏"，不该被排除在外。
 */
internal object SessionResumePolicy {

    fun shouldResume(
        userWantsConnected: Boolean,
        hasSavedRequest: Boolean,
        sessionDiedInBackground: Boolean,
        sessionIsClosed: Boolean,
        sessionLooksStale: Boolean,
    ): Boolean {
        if (!userWantsConnected || !hasSavedRequest) return false
        return sessionDiedInBackground || sessionIsClosed || sessionLooksStale
    }
}
