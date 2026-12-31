package top.ozaoza.remoe.rtc

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 把「回前台要不要自动重连」的每一种组合钉住。
 *
 * 这个判据的难点不在"什么时候该连"，而在**什么时候不该连** —— 不该连的组合里，有两种
 * （用户已断开、会话还活着且画面正常）在真机上表现得很像正常情况，只有特意断言才守得住。
 */
class SessionResumePolicyTest {

    /** 除了个别参数，其余都取"一个健康的会话"的样子。 */
    private fun resume(
        userWantsConnected: Boolean = true,
        hasSavedRequest: Boolean = true,
        sessionDiedInBackground: Boolean = false,
        sessionIsClosed: Boolean = false,
        sessionLooksStale: Boolean = false,
    ) = SessionResumePolicy.shouldResume(
        userWantsConnected = userWantsConnected,
        hasSavedRequest = hasSavedRequest,
        sessionDiedInBackground = sessionDiedInBackground,
        sessionIsClosed = sessionIsClosed,
        sessionLooksStale = sessionLooksStale,
    )

    @Test
    fun resumesWhenTheSessionIsKnownToHaveDied() {
        assertTrue(resume(sessionDiedInBackground = true))
    }

    @Test
    fun resumesWhenTheSessionReportsItselfClosedWithoutAnErrorCallback() {
        // 对端关闭、ICE 判死这些路径不一定走 onError，所以 `isClosed` 必须自己站得住。
        assertTrue(resume(sessionIsClosed = true))
    }

    @Test
    fun resumesWhenTheSessionClaimsToBeAliveButNoFramesArrive() {
        // ★ 这是真机反馈补上的一条：进程在后台被冻结时 ICE 超时回调没跑，
        //   会话对象一直"健康"，可画面早就停了。用户回来只看到一张定格画面。
        assertTrue(resume(sessionLooksStale = true))
    }

    @Test
    fun leavesAHealthySessionAlone() {
        // 已经连着、画面也在来，却重连一次 = 白断一次画面。
        assertFalse(resume())
    }

    @Test
    fun neverResumesAfterTheUserDisconnected() {
        for (died in listOf(true, false)) {
            for (closed in listOf(true, false)) {
                for (stale in listOf(true, false)) {
                    assertFalse(
                        "用户已经断开，任何自动重连都是错的",
                        resume(
                            userWantsConnected = false,
                            sessionDiedInBackground = died,
                            sessionIsClosed = closed,
                            sessionLooksStale = stale,
                        ),
                    )
                }
            }
        }
    }

    @Test
    fun neverResumesWithoutSavedParameters() {
        for (died in listOf(true, false)) {
            for (closed in listOf(true, false)) {
                for (stale in listOf(true, false)) {
                    assertFalse(
                        "没有连接参数就无从恢复",
                        resume(
                            hasSavedRequest = false,
                            sessionDiedInBackground = died,
                            sessionIsClosed = closed,
                            sessionLooksStale = stale,
                        ),
                    )
                }
            }
        }
    }
}
