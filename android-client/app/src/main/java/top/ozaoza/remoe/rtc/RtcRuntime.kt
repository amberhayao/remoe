package top.ozaoza.remoe.rtc

import android.content.Context
import org.webrtc.DefaultVideoDecoderFactory
import org.webrtc.EglBase
import org.webrtc.PeerConnectionFactory

class RtcRuntime private constructor(
    val eglBase: EglBase,
    val decoderFactory: DefaultVideoDecoderFactory,
    val peerConnectionFactory: PeerConnectionFactory,
) {
    companion object {
        /**
         * `PeerConnectionFactory.initialize` 是"整个进程一次"的事，[create] 可能被调用多次
         * （运行时会被重建，见 [RemoeApplication.resetRtcRuntime]），所以这里要挡住重复初始化。
         */
        private var globalsInitialized = false

        fun create(context: Context): RtcRuntime {
            synchronized(this) {
                if (!globalsInitialized) {
                    PeerConnectionFactory.initialize(
                        PeerConnectionFactory.InitializationOptions.builder(context.applicationContext)
                            .setEnableInternalTracer(false)
                            .createInitializationOptions(),
                    )
                    globalsInitialized = true
                }
            }

            val eglBase = EglBase.create()
            try {
                val decoderFactory = DefaultVideoDecoderFactory(eglBase.eglBaseContext)
                val peerConnectionFactory = PeerConnectionFactory.builder()
                    .setVideoDecoderFactory(decoderFactory)
                    .createPeerConnectionFactory()
                return RtcRuntime(eglBase, decoderFactory, peerConnectionFactory)
            } catch (error: Throwable) {
                eglBase.release()
                throw error
            }
        }
    }

    fun release() {
        peerConnectionFactory.dispose()
        eglBase.release()
    }
}
