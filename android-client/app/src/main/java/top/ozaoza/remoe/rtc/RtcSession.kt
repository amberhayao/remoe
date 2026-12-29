package top.ozaoza.remoe.rtc

import android.content.Context
import android.os.SystemClock
import android.view.Choreographer
import okhttp3.OkHttpClient
import org.webrtc.DataChannel
import org.webrtc.CandidatePairChangeEvent
import org.webrtc.IceCandidate
import org.webrtc.IceCandidateErrorEvent
import org.webrtc.MediaConstraints
import org.webrtc.MediaStream
import org.webrtc.MediaStreamTrack
import org.webrtc.PeerConnection
import org.webrtc.RTCStatsReport
import org.webrtc.RtpReceiver
import org.webrtc.RtpTransceiver
import org.webrtc.SdpObserver
import org.webrtc.SessionDescription
import org.webrtc.VideoTrack
import top.ozaoza.remoe.clipboard.FileClipboardCodec
import top.ozaoza.remoe.clipboard.FilePacketResult
import top.ozaoza.remoe.clipboard.HostClipboardHistory
import top.ozaoza.remoe.clipboard.SessionClipboard
import top.ozaoza.remoe.clipboard.SessionFileClipboard
import top.ozaoza.remoe.clipboard.clipboardUtf8Size
import top.ozaoza.remoe.diagnostics.DiagnosticLog
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.ClientConfigCodec
import top.ozaoza.remoe.protocol.withFileClipboard
import top.ozaoza.remoe.protocol.ClipboardCodec
import top.ozaoza.remoe.protocol.ClipboardText
import top.ozaoza.remoe.protocol.CursorState
import top.ozaoza.remoe.protocol.CursorStateCodec
import top.ozaoza.remoe.protocol.InputEventCodec
import top.ozaoza.remoe.protocol.DisplayCatalog
import top.ozaoza.remoe.protocol.DisplayMode
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.SessionDisplayCodec
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.protocol.SignalFrame
import top.ozaoza.remoe.protocol.SignalFrameBuffer
import top.ozaoza.remoe.protocol.SignalFrameCodec
import top.ozaoza.remoe.protocol.SignalType
import top.ozaoza.remoe.protocol.StreamHeader
import top.ozaoza.remoe.protocol.StreamHeaderCodec
import top.ozaoza.remoe.protocol.SessionExtension
import top.ozaoza.remoe.protocol.StreamReadyCodec
import top.ozaoza.remoe.protocol.StreamStatusCodec
import top.ozaoza.remoe.protocol.TextInputCodec
import top.ozaoza.remoe.protocol.TextEditCodec
import top.ozaoza.remoe.protocol.VideoCodec
import top.ozaoza.remoe.protocol.VideoRateControl
import top.ozaoza.remoe.signaling.ConnectionInvite
import top.ozaoza.remoe.signaling.SignalWebSocket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit

class RtcSession(
    private val runtime: RtcRuntime,
    httpClient: OkHttpClient,
    private val invite: ConnectionInvite,
    private val clientConfig: ClientConfig,
    private val diagnostics: DiagnosticLog,
    private val observer: Observer,
    private val audioBitrateKbps: Int = 96,
    private val receiveAudio: Boolean = false,
    private val videoCodecPreference: VideoCodecPreference = VideoCodecPreference.AUTOMATIC,
    private val weakNetwork: Boolean = false,
    private val dynamicResolution: Boolean = false,
    fileClipboardContext: Context? = null,
) {
    interface Observer {
        fun onStatus(message: String)
        fun onVideoTrack(track: VideoTrack)
        fun onStreamHeader(header: StreamHeader)
        fun onPerformanceStats(stats: RtcPerformanceStats)
        fun onDiagnostics(summary: String)
        fun onError(message: String, cause: SessionEnd)
        fun onClipboardChanged() = Unit
        fun onFileClipboardChanged() = Unit
        fun onDisplayCatalog(catalog: DisplayCatalog) = Unit
        fun onCursorState(state: CursorState) = Unit
    }

    internal val fileClipboard = fileClipboardContext?.let {
        SessionFileClipboard(it, ::sendFilePacket, observer::onFileClipboardChanged)
    }
    internal val clipboard = SessionClipboard()
    internal val hostClipboardHistory = HostClipboardHistory()
    private var pendingClipboardHistoryUnsubscribe: Int? = null
    private val sessionDisplays = SessionDisplayState()
    private var displayToken = 0
    private var displayResumeToken = 0
    private val clipboardTextEnabled = clientConfig.flags and Protocol.CLIENT_FLAG_CLIPBOARD_TEXT != 0
    private val signalBuffer = SignalFrameBuffer()
    private val pendingCandidates = mutableListOf<IceCandidate>()
    private val remoteMidToMLineIndex = mutableMapOf<String, Int>()
    private val statsExecutor = Executors.newSingleThreadScheduledExecutor()
    private val signalSocket = SignalWebSocket(
        httpClient,
        invite.websocketUrl,
        SignalListener(),
    )
    private var statsTask: ScheduledFuture<*>? = null
    private var peer: PeerConnection? = null
    private var control: DataChannel? = null
    private var remoteTrack: VideoTrack? = null
    @Volatile
    private var offeredAudioMid: String? = null
    @Volatile
    private var negotiatedAudioBitrate: Int? = null
    private var remoteDescriptionSet = false
    @Volatile
    private var offeredStreamStatusV12 = false
    @Volatile
    private var offeredVideo: VideoCodecSdp.Offer? = null
    private var negotiatedVideoCodec: VideoCodec? = null
    private var streamStatusV12Agreed = false
    @Volatile
    private var offeredExtensions = emptySet<SessionExtension>()
    @Volatile
    private var agreedExtensions = emptySet<SessionExtension>()
    @Volatile
    private var hostEncodeMs: Double? = null
    private var controlOpen = false
    private var videoTrackReady = false
    private var gatheringComplete = false
    private var remoteReady = false
    private var acknowledgementSent = false
    private var remoteAcknowledged = false
    @Volatile
    private var bootstrapComplete = false
    private var streamRequested = false
    @Volatile
    internal var videoRequestedAtMs: Long? = null
        private set
    @Volatile
    private var iceDisconnected = false
    @Volatile
    private var peerDisconnected = false
    internal val videoTransportInterrupted: Boolean get() = iceDisconnected || peerDisconnected
    private var streamHeader: StreamHeader? = null
    private var receivedCursorState = false
    private var localCandidateCount = 0
    private var remoteCandidateCount = 0
    private var lastIceStatsSummary: String? = null
    private val performanceStatsCalculator = RtcPerformanceStatsCalculator()
    private val receivedSignalCounts = mutableMapOf<SignalType, Int>()
    private var remoteSdpObserver: SdpObserver? = null
    private var inputSequence = 0u
    private var textSequence = 0u
    private var editSequence = 0u
    private var clipboardSequence = 0u
    private val inputChoreographer = Choreographer.getInstance()
    private val inputFrameCallback = Choreographer.FrameCallback { flushPendingMove() }
    private var pendingMove: RemoteInputEvent? = null
    private var inputFrameScheduled = false
    @Volatile
    private var stopped = false
    val isClosed: Boolean get() = stopped
    @Volatile
    private var performanceStatsEnabled = false

    fun connect() {
        check(!stopped) { "session is stopped" }
        status("正在注册邀请…")
        diagnostics.append("signal", "Connecting to WSS host=${invite.displayHost}")
        signalSocket.connect()
    }

    @Synchronized
    fun sendInput(event: RemoteInputEvent): Boolean {
        if (stopped || !bootstrapComplete || streamHeader == null) return false
        if (sessionDisplays.pointerPaused && event.type != InputType.KEYBOARD) return false
        if (event.type == InputType.MOUSE_MOVE) {
            // Pointer moves are absolute, so only the newest unsent position matters.
            pendingMove = event
            schedulePendingMove()
            return true
        }
        // Preserve ordering for button and wheel input, especially drag release.
        if (!flushPendingMove(force = true)) return false
        return sendInputNow(event)
    }

    @Synchronized
    internal fun displayCatalog() = sessionDisplays.catalog

    @Synchronized
    internal fun requestDisplay(op: Int, a: Int = 0, b: Int = 0): Boolean {
        if (stopped || streamHeader == null || !supportsExtension(SessionExtension.DISPLAYS) || sessionDisplays.pending != 0) return false
        val catalog = sessionDisplays.catalog
        if (op != SessionDisplayCodec.LIST && (catalog == null || catalog.locked || sessionDisplays.awaitingFrame != null)) return false
        if (op == SessionDisplayCodec.SELECT && catalog?.targets?.none { it.id == a } != false) return false
        if (op == SessionDisplayCodec.OPEN_VIRTUAL && catalog?.canOpenVirtual != true) return false
        if (op == SessionDisplayCodec.RESIZE_VIRTUAL && catalog?.modes?.contains(DisplayMode(a, b)) != true) return false
        if (op != SessionDisplayCodec.LIST) pendingMove = null
        val token = ++displayToken
        if (!sendControl(SessionDisplayCodec.request(op, token, a, b))) return false
        sessionDisplays.requested(token, op)
        return true
    }

    @Synchronized
    internal fun decodedDisplayFrame(width: Int, height: Int): Int? = sessionDisplays.decoded(DisplayMode(width, height))

    @Synchronized
    internal fun displayFramePresented(generation: Int): Boolean {
        if (stopped || sessionDisplays.awaitingFrame?.generation != generation) return false
        val token = ++displayToken
        if (!sendControl(SessionDisplayCodec.request(SessionDisplayCodec.RESUME, token, generation))) return false
        displayResumeToken = token
        return true
    }

    @Synchronized
    fun sendText(text: String): Boolean {
        if (stopped || !bootstrapComplete || streamHeader == null ||
            clientConfig.flags and Protocol.CLIENT_FLAG_TEXT_INPUT == 0
        ) return false
        val messages = TextInputCodec.encodeMessages(text, textSequence)
        if (!flushPendingMove(force = true)) return false
        for (message in messages) {
            if (!sendControl(message)) return false
            textSequence++
        }
        return true
    }

    @Synchronized
    internal fun sendTextEdit(backspaces: Int, text: String, base: UInt): UInt? {
        if (stopped || !bootstrapComplete || streamHeader == null ||
            !supportsExtension(SessionExtension.TEXT_EDITS)
        ) return null
        // Zero means no dependency. Advance even on a failed send: the packet
        // must never be attempted again with a reused sequence.
        if (++editSequence == 0u) ++editSequence
        val sequence = editSequence
        val message = TextEditCodec.encode(backspaces, text, sequence, base) ?: return null
        return if (flushPendingMove(force = true) && sendControl(message)) sequence else null
    }

    @Synchronized
    internal fun sendClipboardText(text: String): Boolean {
        if (stopped || !clipboard.isAvailable() || clipboardUtf8Size(text) == null) return false
        val sent = sendControl(ClipboardCodec.encode(ClipboardText(text, clipboardSequence)))
        if (sent) clipboardSequence++
        return sent
    }

    @Synchronized
    internal fun setClipboardHistoryEnabled(enabled: Boolean): Boolean {
        if (!enabled) {
            revokeClipboardHistory()
            return true
        }
        if (stopped || !clipboard.isAvailable() || !supportsExtension(SessionExtension.CLIPBOARD_HISTORY)) return false
        return hostClipboardHistory.subscribe(::sendControl)
    }

    private fun revokeClipboardHistory() {
        hostClipboardHistory.clear()?.let { pendingClipboardHistoryUnsubscribe = it }
        pushClipboardHistoryUnsubscribe()
    }

    @Synchronized
    private fun pushClipboardHistoryUnsubscribe() {
        val id = pendingClipboardHistoryUnsubscribe ?: return
        if (stopped || !supportsExtension(SessionExtension.CLIPBOARD_HISTORY)) return
        pendingClipboardHistoryUnsubscribe = null
        if (!sendControl(HostClipboardHistory.request(id, false))) pendingClipboardHistoryUnsubscribe = id
    }

    @Synchronized
    fun setPerformanceStatsEnabled(enabled: Boolean) {
        if (stopped || performanceStatsEnabled == enabled) return
        performanceStatsEnabled = enabled
        performanceStatsCalculator.reset()
        if (enabled) {
            startStats()
        } else {
            statsTask?.cancel(false)
            statsTask = null
        }
    }

    @Synchronized
    fun close(reason: String = "已断开") {
        if (stopped) return
        stopped = true
        fileClipboard?.close()
        clipboard.close()
        hostClipboardHistory.clear()
        pendingClipboardHistoryUnsubscribe = null
        if (clipboardTextEnabled) observer.onClipboardChanged()
        pendingMove = null
        if (inputFrameScheduled) {
            inputChoreographer.removeFrameCallback(inputFrameCallback)
            inputFrameScheduled = false
        }
        statsTask?.cancel(false)
        statsTask = null
        statsExecutor.shutdownNow()
        runCatching { control?.unregisterObserver() }
        runCatching { control?.close() }
        runCatching { control?.dispose() }
        control = null
        runCatching { peer?.close() }
        runCatching { peer?.dispose() }
        peer = null
        signalSocket.close()
        diagnostics.append("lifecycle", "RtcSession disposed: $reason")
        observer.onStatus(reason)
    }

    private fun createPeerConnection() {
        if (stopped) return
        val iceServer = PeerConnection.IceServer.builder(invite.stunUrl).createIceServer()
        val configuration = PeerConnection.RTCConfiguration(listOf(iceServer)).apply {
            bundlePolicy = PeerConnection.BundlePolicy.MAXBUNDLE
            iceTransportsType = PeerConnection.IceTransportsType.ALL
            sdpSemantics = PeerConnection.SdpSemantics.UNIFIED_PLAN
            enableIceGatheringOnAnyAddressPorts = true
        }
        diagnostics.append("ice", "Any-address candidate gathering enabled")
        val created = runtime.peerConnectionFactory.createPeerConnection(configuration, PeerObserver())
            ?: return fail("无法创建 PeerConnection")
        peer = created

        val audio = if (receiveAudio) prepareAudioReceiver(created) else null

        val transceiver = created.addTransceiver(
            MediaStreamTrack.MediaType.MEDIA_TYPE_VIDEO,
            RtpTransceiver.RtpTransceiverInit(RtpTransceiver.RtpTransceiverDirection.RECV_ONLY),
        )
        val receiverCodecs = runtime.peerConnectionFactory
            .getRtpReceiverCapabilities(MediaStreamTrack.MediaType.MEDIA_TYPE_VIDEO).codecs
        val videoPolicy = videoCodecPreference.offerPolicy(clientConfig.rateControl)
        val order = videoPolicy.order
        val preferredCodecs = if (order == null) {
            receiverCodecs.filter { it.mimeType.equals("video/AV1", true) || it.mimeType.equals("video/H264", true) }
        } else {
            val decoders = runtime.decoderFactory.supportedCodecs.mapNotNull { VideoCodecSdp.rtpCodec(it.name) }.toSet()
            order.filter { it in decoders }.flatMap { codec ->
                receiverCodecs.filter {
                    it.mimeType.equals("video/${codec.name}", true) && it.clockRate == 90000 &&
                        VideoCodecSdp.supportsParameters(codec, it.parameters)
                }
            }
        }
        if (order != null && preferredCodecs.isEmpty()) {
            return fail(if (clientConfig.rateControl == VideoRateControl.FIXED_QUALITY) {
                "固定质量需要本机支持 AV1；可切回 CBR"
            } else {
                "本机 WebRTC 没有可用的视频解码器"
            })
        }
        if (preferredCodecs.isNotEmpty()) {
            val result = transceiver.setCodecPreferences(preferredCodecs)
            diagnostics.append(
                "codec",
                "Preference=$videoCodecPreference receiver codecs=${preferredCodecs.joinToString { it.mimeType }} " +
                    "success=${result.isSuccess}",
            )
            if (order != null && !result.isSuccess) return fail("无法设置 WebRTC 视频编码偏好")
        }
        val offerPolicy = videoPolicy.copy(order = order?.filter { codec ->
            preferredCodecs.any { it.mimeType.equals("video/${codec.name}", true) }
        })

        val channel = created.createDataChannel("remoe-control", DataChannel.Init().apply {
            ordered = true
            maxRetransmits = -1
            maxRetransmitTimeMs = -1
        }) ?: return fail("无法创建 remoe-control DataChannel")
        control = channel
        channel.registerObserver(ControlObserver())

        status("正在交换 SDP/ICE…")
        created.createOffer(CreateOfferObserver(offerPolicy, audio), MediaConstraints())
    }

    private fun prepareAudioReceiver(connection: PeerConnection): RtpTransceiver? {
        var audio: RtpTransceiver? = null
        return runCatching {
            val opus = runtime.peerConnectionFactory
                .getRtpReceiverCapabilities(MediaStreamTrack.MediaType.MEDIA_TYPE_AUDIO)
                .codecs.filter { it.mimeType.equals("audio/opus", true) }
            if (opus.isEmpty()) return@runCatching null
            connection.setAudioRecording(false)
            connection.setAudioPlayout(false)
            val transceiver = connection.addTransceiver(
                MediaStreamTrack.MediaType.MEDIA_TYPE_AUDIO,
                RtpTransceiver.RtpTransceiverInit(RtpTransceiver.RtpTransceiverDirection.RECV_ONLY),
            )
            audio = transceiver
            // Older libwebrtc builds can still negotiate Opus without codec preferences.
            runCatching { transceiver.setCodecPreferences(opus) }
            transceiver
        }.getOrElse {
            runCatching { audio?.stopStandard() }
            diagnostics.append("audio", "Opus receiver unavailable; continuing without playback")
            null
        }
    }

    private inner class CreateOfferObserver(
        private val videoPolicy: VideoCodecOfferPolicy,
        private val audio: RtpTransceiver?,
    ) : SimpleSdpObserver() {
        private fun retryWithoutAudio(connection: PeerConnection) {
            diagnostics.append("audio", "Opus offer unavailable; continuing without playback")
            runCatching { audio?.stopStandard() }
            connection.createOffer(CreateOfferObserver(videoPolicy, null), MediaConstraints())
        }
        override fun onCreateSuccess(description: SessionDescription) {
            val currentPeer = peer ?: return
            val offer = if (audio != null) {
                val sdp = runCatching { OpusSdp.withBitrate(description.description, audioBitrateKbps) }
                    .getOrElse { return retryWithoutAudio(currentPeer) }
                SessionDescription(description.type, sdp)
            } else description
            currentPeer.setLocalDescription(object : SimpleSdpObserver() {
                override fun onSetSuccess() {
                    offeredAudioMid = if (audio != null) OpusSdp.offerMid(offer.description) else null
                    if (offeredAudioMid != null) diagnostics.append("audio", "Requested Opus bitrate kbps=$audioBitrateKbps")
                    val video = runCatching {
                        VideoCodecSdp.prepareOffer(offer.description, videoPolicy)
                    }.getOrElse { return fail("视频 SDP 无效：${it.message}") }
                    offeredVideo = video
                    val enabled = buildSet {
                        add(SessionExtension.TEXT_EDITS)
                        if (clipboardTextEnabled) add(SessionExtension.CLIPBOARD_HISTORY)
                        add(SessionExtension.DISPLAYS)
                        addAll(videoAdaptationExtensions(
                            clientConfig.rateControl, weakNetwork, dynamicResolution,
                            video.payloads.any { it.codec == VideoCodec.AV1 },
                        ))
                        if (fileClipboard != null) add(SessionExtension.FILE_CLIPBOARD)
                    }
                    val signaledSdp = SessionExtension.offer(StreamStatusCodec.advertiseInSdp(video.signaledSdp), enabled)
                    offeredExtensions = enabled.intersect(SessionExtension.advertised(signaledSdp))
                    offeredStreamStatusV12 = StreamStatusCodec.isAdvertised(signaledSdp)
                    sendSignal(
                        SignalFrame(
                            SignalType.DESCRIPTION,
                            signaledSdp,
                            offer.type.canonicalForm(),
                        ),
                    )
                }

                override fun onSetFailure(error: String) {
                    if (audio != null) retryWithoutAudio(currentPeer) else fail("设置 local SDP 失败：$error")
                }
            }, offer)
        }

        override fun onCreateFailure(error: String) {
            val currentPeer = peer ?: return
            if (audio != null) retryWithoutAudio(currentPeer) else fail("创建 SDP offer 失败：$error")
        }
    }

    private inner class PeerObserver : PeerConnection.Observer {
        override fun onSignalingChange(state: PeerConnection.SignalingState) {
            diagnostics.append("peer", "signaling=$state")
        }

        override fun onIceConnectionChange(state: PeerConnection.IceConnectionState) {
            iceDisconnected = state == PeerConnection.IceConnectionState.DISCONNECTED
            diagnostics.append("ice", "connection=$state")
            observer.onDiagnostics("ICE: $state")
            if (state == PeerConnection.IceConnectionState.FAILED) {
                fail("ICE 直连失败；当前没有 TURN 回退", SessionEnd.TRANSPORT_LOST)
            }
        }

        override fun onConnectionChange(state: PeerConnection.PeerConnectionState) {
            peerDisconnected = state == PeerConnection.PeerConnectionState.DISCONNECTED
            diagnostics.append("peer", "connection=$state")
            when (state) {
                PeerConnection.PeerConnectionState.CONNECTED -> updateClipboardTransport(connected = true)
                PeerConnection.PeerConnectionState.DISCONNECTED,
                PeerConnection.PeerConnectionState.CLOSED -> updateClipboardTransport(connected = false)
                else -> Unit
            }
            if (state == PeerConnection.PeerConnectionState.FAILED ||
                state == PeerConnection.PeerConnectionState.CLOSED
            ) fail("PeerConnection 已中断", SessionEnd.TRANSPORT_LOST)
        }

        override fun onIceGatheringChange(state: PeerConnection.IceGatheringState) {
            diagnostics.append("ice", "gathering=$state")
            if (state == PeerConnection.IceGatheringState.COMPLETE) {
                gatheringComplete = true
                maybeAcknowledge()
            }
        }

        override fun onIceCandidate(candidate: IceCandidate) {
            localCandidateCount += 1
            diagnostics.append(
                "ice",
                "local candidate #$localCandidateCount mid=${candidate.sdpMid ?: "none"} " +
                    "mline=${candidate.sdpMLineIndex} ${candidateSummary(candidate.sdp)}",
            )
            sendSignal(
                SignalFrame(
                    SignalType.CANDIDATE,
                    candidate.sdp,
                    candidate.sdpMid ?: "0",
                ),
            )
        }

        override fun onIceCandidateError(event: IceCandidateErrorEvent) {
            diagnostics.append(
                "ice",
                "candidate error code=${event.errorCode} urlScheme=${event.url.substringBefore(':')} text=${event.errorText}",
            )
        }

        override fun onSelectedCandidatePairChanged(event: CandidatePairChangeEvent) {
            diagnostics.append(
                "ice",
                "selected local=${candidateSummary(event.local.sdp)} remote=${candidateSummary(event.remote.sdp)} reason=${event.reason}",
            )
        }

        override fun onTrack(transceiver: RtpTransceiver) {
            handleRemoteTrack(transceiver.receiver.track())
        }

        override fun onAddTrack(receiver: RtpReceiver, mediaStreams: Array<out MediaStream>) {
            handleRemoteTrack(receiver.track())
        }

        override fun onDataChannel(channel: DataChannel) {
            diagnostics.append("data", "Unexpected remote DataChannel label=${channel.label()}")
            channel.close()
            channel.dispose()
        }

        override fun onIceConnectionReceivingChange(receiving: Boolean) = Unit
        override fun onIceCandidatesRemoved(candidates: Array<out IceCandidate>) = Unit
        override fun onAddStream(stream: MediaStream) = Unit
        override fun onRemoveStream(stream: MediaStream) = Unit
        override fun onRenegotiationNeeded() = Unit
    }

    @Synchronized
    private fun handleRemoteTrack(track: MediaStreamTrack?) {
        if (stopped) return
        if (track is org.webrtc.AudioTrack) {
            runCatching { track.setEnabled(negotiatedAudioBitrate != null) }
            return
        }
        if (track !is VideoTrack) return
        val existing = remoteTrack
        if (existing != null && existing.id() != track.id()) {
            fail("Host 发来了多个视频 Track")
            return
        }
        if (existing != null) return
        remoteTrack = track
        videoTrackReady = true
        diagnostics.append("video", "Remote VideoTrack attached id=${track.id()}")
        observer.onVideoTrack(track)
        maybeStartStream()
    }

    private inner class ControlObserver : DataChannel.Observer {
        override fun onStateChange() {
            val state = control?.state() ?: return
            diagnostics.append("data", "state=$state")
            when (state) {
                DataChannel.State.OPEN -> {
                    controlOpen = true
                    sendSignal(SignalFrame(SignalType.READY))
                    maybeAcknowledge()
                }
                DataChannel.State.CLOSING -> updateClipboardTransport(connected = false)
                DataChannel.State.CLOSED -> fail("控制 DataChannel 已关闭", SessionEnd.TRANSPORT_LOST)
                else -> Unit
            }
        }

        override fun onMessage(buffer: DataChannel.Buffer) {
            if (!buffer.binary) return fail("DataChannel 收到了非二进制消息")
            val source = buffer.data.duplicate().order(ByteOrder.LITTLE_ENDIAN)
            if (source.remaining() >= Int.SIZE_BYTES && source.getInt(source.position()) == FileClipboardCodec.MAGIC) {
                val files = fileClipboard?.takeIf { it.ready } ?: return
                if (source.remaining() > FileClipboardCodec.MAX_PACKET) {
                    files.receive(byteArrayOf()) // Invalidate the partial file without copying the invalid packet.
                } else {
                    files.receive(ByteArray(source.remaining()).also { source.get(it) })
                }
                return
            }
            val bytes = ByteArray(source.remaining())
            source.get(bytes)
            handleControlMessage(bytes)
        }

        override fun onBufferedAmountChange(previousAmount: Long) = pushClipboardHistoryUnsubscribe()
    }

    @Synchronized
    private fun handleControlMessage(bytes: ByteArray) {
        if (stopped) return
        try {
            val magic = if (bytes.size >= Int.SIZE_BYTES) {
                ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).int
            } else {
                0
            }
            if (magic == HostClipboardHistory.CHUNK_MAGIC) {
                if (supportsExtension(SessionExtension.CLIPBOARD_HISTORY) && clipboard.isAvailable() &&
                    hostClipboardHistory.receive(bytes)
                ) observer.onClipboardChanged()
                return
            }
            if (magic == SessionDisplayCodec.MAGIC) {
                if (streamHeader != null && supportsExtension(SessionExtension.DISPLAYS)) {
                    SessionDisplayCodec.resumed(bytes)?.let { (token, generation) ->
                        if (token == displayResumeToken && sessionDisplays.awaitingFrame?.generation == generation) {
                            sessionDisplays.presented(generation)
                            if (receivedCursorState) sendInputNow(RemoteInputEvent(InputType.REQUEST_CURSOR_STATE))
                        }
                        return
                    }
                    val catalog = SessionDisplayCodec.catalog(bytes) ?: return
                    val previousGeneration = sessionDisplays.catalog?.generation ?: 0
                    if (sessionDisplays.receive(catalog)) {
                        if (sessionDisplays.pointerPaused) pendingMove = null
                        if (catalog.generation > previousGeneration) {
                            sendControl(SessionDisplayCodec.request(SessionDisplayCodec.ARM, ++displayToken, catalog.generation))
                        }
                        observer.onDisplayCatalog(catalog)
                    }
                }
                return
            }
            if (magic == Protocol.CLIPBOARD_MAGIC) {
                if (clipboardTextEnabled && clipboard.isAvailable() &&
                    clipboard.receive(ClipboardCodec.decode(bytes).text)
                ) observer.onClipboardChanged()
                return
            }
            if (magic == Protocol.STREAM_STATUS_MAGIC) {
                val status = StreamStatusCodec.decodeOrNull(bytes, streamStatusV12Agreed) ?: return
                hostEncodeMs = status.encodeTimeUs?.toDouble()?.div(1_000)
                return
            }
            if (magic == Protocol.CURSOR_STATE_MAGIC) {
                if (streamHeader != null) {
                    CursorStateCodec.decodeOrNull(bytes)?.let { state ->
                        receivedCursorState = true
                        if (sessionDisplays.awaitingFrame == null) observer.onCursorState(state)
                    }
                }
                return
            }
            if (streamHeader != null) throw IllegalArgumentException("重复的 StreamHeader")
            val header = StreamHeaderCodec.decode(bytes)
            VideoCodecSdp.requireStreamCodec(negotiatedVideoCodec, header.codec)
            streamHeader = header
            diagnostics.append(
                "stream",
                "codec=${header.codec} ${header.width}x${header.height}@${header.fpsNum} bitrate=${header.bitrateBps}",
            )
            observer.onStreamHeader(header)
            if (!sendControl(StreamReadyCodec.encode())) throw IllegalStateException("发送 StreamReady 失败")
            if (clipboardTextEnabled) clipboard.markStreamReady()
            if (supportsExtension(SessionExtension.FILE_CLIPBOARD)) fileClipboard?.markReady()
            status("等待第一张 ${header.codec} 画面…")
        } catch (error: Throwable) {
            fail("控制消息无效：${error.message}")
        }
    }

    @Synchronized
    private fun updateClipboardTransport(connected: Boolean) {
        if (!connected) {
            fileClipboard?.close()
            revokeClipboardHistory()
        } else pushClipboardHistoryUnsubscribe()
        if (clipboardTextEnabled && clipboard.setTransportConnected(connected)) observer.onClipboardChanged()
    }

    private inner class SignalListener : SignalWebSocket.Listener {
        override fun onRegistered() {
            diagnostics.append("signal", "Invite registered")
            createPeerConnection()
        }

        override fun onBinaryMessage(bytes: ByteArray) {
            try {
                val frames = signalBuffer.push(bytes)
                diagnostics.append("signal", "Binary message bytes=${bytes.size} frames=${frames.size}")
                frames.forEach(::handleSignalFrame)
            } catch (error: Throwable) {
                fail("信令帧无效：${error.message}")
            }
        }

        override fun onFailure(message: String, cause: Throwable?) {
            diagnostics.append("signal", "$message (${cause?.javaClass?.simpleName ?: "no cause"})")
            if (!bootstrapComplete && !stopped) {
                fail(message)
            } else {
                diagnostics.append("signal", "WSS failed after bootstrap; keeping WebRTC session")
            }
        }

        override fun onClosed(code: Int, reason: String) {
            val cause = signalSessionEnd(code, reason)
            val terminalMessage = when (cause) {
                SessionEnd.REPLACED -> "连接已被另一会话接管"
                SessionEnd.REVOKED -> "连接授权已撤销"
                else -> null
            }
            when {
                terminalMessage != null -> fail(terminalMessage, cause)
                !bootstrapComplete -> fail("WebRTC 握手完成前 WSS 关闭：$reason")
                // A signaling socket alone cannot prove the peer transport is down.
                else -> diagnostics.append("signal", "WSS closed after bootstrap: $code")
            }
        }
    }

    private fun handleSignalFrame(frame: SignalFrame) {
        if (stopped) return
        val frameCount = synchronized(this) {
            val count = (receivedSignalCounts[frame.type] ?: 0) + 1
            receivedSignalCounts[frame.type] = count
            count
        }
        diagnostics.append("signal", "Received type=${frame.type} count=$frameCount")
        when (frame.type) {
            SignalType.DESCRIPTION -> {
                if (remoteDescriptionSet) return fail("Host 发来了多个 SDP description")
                val inlineCandidates = sdpCandidateSummaries(frame.value)
                diagnostics.append(
                    "signal",
                    "Remote SDP type=${frame.metadata} inlineICE=${inlineCandidates.size} " +
                        "endOfCandidates=${frame.value.lineSequence().any { it.trim() == "a=end-of-candidates" }}",
                )
                inlineCandidates.forEachIndexed { index, summary ->
                    diagnostics.append("ice", "remote SDP candidate #${index + 1} $summary")
                }
                synchronized(this) {
                    remoteMidToMLineIndex.clear()
                    remoteMidToMLineIndex.putAll(parseMidToMLineIndex(frame.value))
                }
                diagnostics.append("signal", "Remote SDP m-lines=${remoteMidToMLineIndex.size}")
                negotiatedAudioBitrate = if (frame.metadata == "answer")
                    OpusSdp.playbackBitrate(frame.value, offeredAudioMid, audioBitrateKbps) else null
                val description = SessionDescription(
                    SessionDescription.Type.fromCanonicalForm(frame.metadata),
                    frame.value,
                )
                if (description.type != SessionDescription.Type.ANSWER) return fail("Host 未返回 SDP answer")
                val video = offeredVideo ?: return fail("尚未发送本地视频 SDP")
                val selectedCodec = VideoCodecSdp.answerCodec(frame.value, video)
                val callback = object : SimpleSdpObserver() {
                    override fun onSetSuccess() {
                        val answer = description.type == SessionDescription.Type.ANSWER
                        onRemoteDescriptionSet(
                            answer && offeredStreamStatusV12 && StreamStatusCodec.isAdvertised(frame.value),
                            if (answer) offeredExtensions.intersect(SessionExtension.advertised(frame.value)) else emptySet(),
                            selectedCodec,
                        )
                        val bitrate = negotiatedAudioBitrate
                        if (bitrate != null && !stopped) {
                            runCatching { peer?.setAudioPlayout(true) }
                                .onSuccess { diagnostics.append("audio", "Negotiated Opus bitrate bps=$bitrate") }
                                .onFailure { diagnostics.append("audio", "Cannot enable playback; video unaffected") }
                        } else if (offeredAudioMid != null) {
                            diagnostics.append("audio", "No compatible Opus answer; continuing without playback")
                        }
                    }

                    override fun onSetFailure(error: String) {
                        remoteSdpObserver = null
                        fail("设置 remote SDP 失败：$error")
                    }
                }
                remoteSdpObserver = callback
                peer?.setRemoteDescription(callback, description)
            }
            SignalType.CANDIDATE -> {
                val mid = frame.metadata.ifBlank { "0" }
                val mLineIndex = synchronized(this) { remoteMidToMLineIndex[mid] ?: 0 }
                val candidate = IceCandidate(mid, mLineIndex, frame.value)
                val candidateCount = synchronized(this) {
                    remoteCandidateCount += 1
                    remoteCandidateCount
                }
                diagnostics.append(
                    "ice",
                    "remote candidate #$candidateCount mid=$mid mline=$mLineIndex " +
                        candidateSummary(frame.value),
                )
                val addNow = synchronized(this) {
                    if (remoteDescriptionSet) true
                    else {
                        pendingCandidates += candidate
                        false
                    }
                }
                if (addNow) addRemoteCandidate(candidate, "trickle")
            }
            SignalType.READY -> {
                remoteReady = true
                maybeAcknowledge()
            }
            SignalType.ACKNOWLEDGED -> {
                remoteAcknowledged = true
                maybeFinishBootstrap()
            }
        }
    }

    @Synchronized
    private fun onRemoteDescriptionSet(streamStatusV12: Boolean, extensions: Set<SessionExtension>, videoCodec: VideoCodec) {
        if (stopped) return
        remoteSdpObserver = null
        streamStatusV12Agreed = streamStatusV12
        agreedExtensions = if (videoCodec == VideoCodec.AV1) extensions
            else extensions - SessionExtension.ADAPTIVE_RESOLUTION
        negotiatedVideoCodec = videoCodec
        remoteDescriptionSet = true
        val candidates = pendingCandidates.toList()
        pendingCandidates.clear()
        candidates.forEach { addRemoteCandidate(it, "queued trickle") }
        diagnostics.append("signal", "Remote SDP set; pending ICE=${candidates.size}")
        maybeStartStream()
    }

    private fun addRemoteCandidate(candidate: IceCandidate, source: String) {
        val accepted = peer?.addIceCandidate(candidate) == true
        diagnostics.append("ice", "$source candidate accepted=$accepted")
        if (!accepted) fail("Host ICE candidate 无法加入 PeerConnection")
    }

    @Synchronized
    private fun maybeAcknowledge() {
        if (stopped || acknowledgementSent || !controlOpen || !gatheringComplete || !remoteReady) return
        acknowledgementSent = true
        sendSignal(SignalFrame(SignalType.ACKNOWLEDGED))
        maybeFinishBootstrap()
    }

    @Synchronized
    private fun maybeFinishBootstrap() {
        if (stopped || bootstrapComplete || !controlOpen || !acknowledgementSent ||
            !remoteAcknowledged
        ) return
        bootstrapComplete = true
        status("WebRTC 已连接，正在请求视频…")
        diagnostics.append("signal", "Bootstrap complete")
        maybeStartStream()
    }

    @Synchronized
    private fun maybeStartStream() {
        if (stopped || streamRequested || !remoteDescriptionSet || !bootstrapComplete || !videoTrackReady) return
        streamRequested = true
        val config = clientConfig.copy(flags = clientConfig.flags or Protocol.CLIENT_FLAG_CURSOR_STATE).withFileClipboard(
            allowed = fileClipboard != null,
            negotiated = supportsExtension(SessionExtension.FILE_CLIPBOARD),
        )
        if (sendControl(ClientConfigCodec.encode(config))) {
            videoRequestedAtMs = SystemClock.elapsedRealtime()
        } else {
            fail("发送 ClientConfig 失败")
        }
    }

    private fun sendSignal(frame: SignalFrame) {
        if (stopped) return
        val sent = signalSocket.send(SignalFrameCodec.encode(frame))
        diagnostics.append("signal", "Sent type=${frame.type} accepted=$sent")
        if (!sent) {
            fail("WSS 信令连接未打开")
        }
    }

    internal fun supportsExtension(extension: SessionExtension): Boolean =
        !stopped && extension in agreedExtensions

    @Synchronized
    private fun sendFilePacket(bytes: ByteArray, active: () -> Boolean): FilePacketResult {
        val channel = control ?: return FilePacketResult.CLOSED
        if (stopped || fileClipboard?.ready != true || !active() || channel.state() != DataChannel.State.OPEN) {
            return FilePacketResult.CLOSED
        }
        if (channel.bufferedAmount() > FileClipboardCodec.QUEUE_LIMIT - bytes.size) return FilePacketResult.FULL
        if (!active()) return FilePacketResult.CLOSED
        return if (sendControl(bytes)) FilePacketResult.SENT else FilePacketResult.CLOSED
    }

    private fun sendControl(bytes: ByteArray): Boolean {
        val channel = control ?: return false
        return channel.state() == DataChannel.State.OPEN &&
            channel.send(DataChannel.Buffer(ByteBuffer.wrap(bytes), true))
    }

    @Synchronized
    private fun flushPendingMove(force: Boolean = false): Boolean {
        inputFrameScheduled = false
        val event = pendingMove ?: return true
        val channel = control
        // Do not add replaceable input to an already congested reliable channel.
        if (!force && channel != null && channel.bufferedAmount() > MAX_BUFFERED_INPUT_BYTES) {
            schedulePendingMove()
            return true
        }
        pendingMove = null
        return sendInputNow(event)
    }

    private fun schedulePendingMove() {
        if (inputFrameScheduled || stopped) return
        inputFrameScheduled = true
        inputChoreographer.postFrameCallback(inputFrameCallback)
    }

    private fun sendInputNow(event: RemoteInputEvent): Boolean {
        if (stopped || !bootstrapComplete || streamHeader == null) return false
        return sendControl(InputEventCodec.encode(event.copy(sequence = inputSequence++)))
    }

    private fun startStats() {
        if (statsTask != null) return
        statsTask = statsExecutor.scheduleAtFixedRate(
            { if (!stopped) peer?.getStats(::reportStats) },
            0,
            1,
            TimeUnit.SECONDS,
        )
    }

    private fun reportStats(report: RTCStatsReport) {
        if (stopped || !performanceStatsEnabled) return
        reportIceStats(report)
        val inbound = report.statsMap.values.firstOrNull { stat ->
            stat.type == "inbound-rtp" &&
                (stat.members["kind"] == "video" || stat.members["mediaType"] == "video")
        } ?: return
        val members = inbound.members
        val codecId = members["codecId"] as? String
        val codec = codecId?.let { report.statsMap[it]?.members?.get("mimeType") as? String }
        val decodedFrames = members["framesDecoded"] as? Number
        val summary = buildString {
            append("codec=${codec ?: "unknown"}")
            append(" decoder=${members["decoderImplementation"] ?: "unknown"}")
            append(" ${number(members["frameWidth"])}x${number(members["frameHeight"])}")
            append(" fps=${decimal(members["framesPerSecond"])}")
            append(" bytes=${number(members["bytesReceived"])}")
            append(" packets=${number(members["packetsReceived"])}")
            append(" lost=${number(members["packetsLost"])}")
            append(" jitter=${decimal(members["jitter"])}s")
            append(" decoded=${number(members["framesDecoded"])}")
            append(" dropped=${number(members["framesDropped"])}")
        }
        diagnostics.append("stats", summary)
        performanceStatsCalculator.update(
            timestampNanos = SystemClock.elapsedRealtimeNanos(),
            bytesReceived = number(members["bytesReceived"]),
            framesDecoded = number(decodedFrames ?: members["framesReceived"]),
            packetsLost = number(members["packetsLost"]),
            // framesReceived is a fallback for the rate, not a measure of decode work.
            totalDecodeTime = decodedFrames?.let { (members["totalDecodeTime"] as? Number)?.toDouble() },
            inboundId = inbound.id,
        )?.let { observer.onPerformanceStats(it.copy(hostEncodeMs = hostEncodeMs, codec = codec)) }
    }

    private fun reportIceStats(report: RTCStatsReport) {
        val pairs = report.statsMap.values.filter { it.type == "candidate-pair" }
        if (pairs.isEmpty()) return
        val states = pairs.groupingBy { it.members["state"]?.toString() ?: "unknown" }
            .eachCount()
            .toSortedMap()
            .entries
            .joinToString(",") { "${it.key}:${it.value}" }
        val summary = buildString {
            append("pairs=${pairs.size} states=$states")
            append(" nominated=${pairs.count { it.members["nominated"] == true }}")
            append(" sent=${pairs.sumOf { number(it.members["requestsSent"]) }}")
            append(" recv=${pairs.sumOf { number(it.members["requestsReceived"]) }}")
            append(" responsesOut=${pairs.sumOf { number(it.members["responsesSent"]) }}")
            append(" responses=${pairs.sumOf { number(it.members["responsesReceived"]) }}")
            append(" bytesOut=${pairs.sumOf { number(it.members["bytesSent"]) }}")
            append(" bytesIn=${pairs.sumOf { number(it.members["bytesReceived"]) }}")
        }
        if (summary != lastIceStatsSummary) {
            lastIceStatsSummary = summary
            diagnostics.append("ice-stats", summary)
        }
    }

    private fun number(value: Any?): Long = (value as? Number)?.toLong() ?: 0L
    private fun decimal(value: Any?): String = "%.3f".format((value as? Number)?.toDouble() ?: 0.0)

    private fun candidateSummary(sdp: String): String {
        val fields = sdp.trim().split(Regex("\\s+"))
        val protocol = fields.getOrNull(2)?.lowercase() ?: "unknown"
        val address = fields.getOrNull(4).orEmpty()
        val addressFamily = when {
            address.endsWith(".local", true) -> "mdns"
            ':' in address -> "ipv6"
            '.' in address -> "ipv4"
            else -> "unknown"
        }
        val typeIndex = fields.indexOf("typ")
        val type = if (typeIndex >= 0) fields.getOrNull(typeIndex + 1) ?: "unknown" else "unknown"
        return "type=$type protocol=$protocol family=$addressFamily"
    }

    private fun sdpCandidateSummaries(sdp: String): List<String> = sdp
        .lineSequence()
        .map(String::trim)
        .filter { it.startsWith("a=candidate:") }
        .map { candidateSummary(it.removePrefix("a=")) }
        .toList()

    private fun parseMidToMLineIndex(sdp: String): Map<String, Int> {
        val result = mutableMapOf<String, Int>()
        var mLineIndex = -1
        sdp.lineSequence().forEach { rawLine ->
            val line = rawLine.trim()
            if (line.startsWith("m=")) mLineIndex += 1
            else if (line.startsWith("a=mid:") && mLineIndex >= 0) {
                result[line.removePrefix("a=mid:")] = mLineIndex
            }
        }
        return result
    }

    private fun status(message: String) {
        diagnostics.append("status", message)
        observer.onStatus(message)
    }

    @Synchronized
    private fun fail(message: String, cause: SessionEnd = SessionEnd.UNKNOWN) {
        if (stopped) return
        diagnostics.append("error", message)
        close("连接已停止")
        observer.onError(message, cause)
    }

    private open inner class SimpleSdpObserver : SdpObserver {
        override fun onCreateSuccess(description: SessionDescription) = Unit
        override fun onSetSuccess() = Unit
        override fun onCreateFailure(error: String) = fail(error)
        override fun onSetFailure(error: String) = fail(error)
    }

    private companion object {
        const val MAX_BUFFERED_INPUT_BYTES = 8L * 1024L
    }
}
