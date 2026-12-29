package top.ozaoza.remoe

import android.content.Intent
import android.app.AlertDialog
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.text.TextUtils
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.view.WindowCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import org.webrtc.RendererCommon
import org.webrtc.VideoSink
import org.webrtc.VideoTrack
import top.ozaoza.remoe.auth.AndroidDeviceProtocol
import top.ozaoza.remoe.auth.DeviceIdentityStore
import top.ozaoza.remoe.auth.NativeAccess
import top.ozaoza.remoe.auth.NativeBindingAttempt
import top.ozaoza.remoe.auth.NativeSessionScope
import top.ozaoza.remoe.auth.NativeSessionStore
import top.ozaoza.remoe.binding.ActiveBinding
import top.ozaoza.remoe.binding.AndroidBindingClient
import top.ozaoza.remoe.binding.BindInvite
import top.ozaoza.remoe.binding.BindInviteParser
import top.ozaoza.remoe.binding.BindingHttpFailure
import top.ozaoza.remoe.binding.BindingState
import top.ozaoza.remoe.binding.ManagedHostConnector
import top.ozaoza.remoe.binding.ManagedHostRequest
import top.ozaoza.remoe.binding.QrScannerActivity
import top.ozaoza.remoe.clipboard.ClipboardPanel
import top.ozaoza.remoe.clipboard.FileClipboardPanel
import top.ozaoza.remoe.input.RemoteCursorView
import top.ozaoza.remoe.input.RemotePointer
import top.ozaoza.remoe.input.RemoteKeyPanels
import top.ozaoza.remoe.input.RemoteStatsView
import top.ozaoza.remoe.input.RemoteToolbar
import top.ozaoza.remoe.input.ToolbarIcon
import top.ozaoza.remoe.input.RemoteTouchController
import top.ozaoza.remoe.input.RemoteKeyboardController
import top.ozaoza.remoe.input.RemoteKeyboardView
import top.ozaoza.remoe.input.ViewportTransform
import top.ozaoza.remoe.rtc.RtcCodecProbe
import top.ozaoza.remoe.rtc.RtcPerformanceStats
import top.ozaoza.remoe.rtc.RtcRuntime
import top.ozaoza.remoe.rtc.RtcSession
import top.ozaoza.remoe.rtc.SessionEnd
import top.ozaoza.remoe.rtc.SessionFrameHealth
import top.ozaoza.remoe.rtc.SessionResumePolicy
import top.ozaoza.remoe.rtc.TextureViewVideoRenderer
import top.ozaoza.remoe.signaling.ConnectionInvite
import top.ozaoza.remoe.signaling.InviteParser
import top.ozaoza.remoe.protocol.InputType as RemoteInputType
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.protocol.CursorState
import top.ozaoza.remoe.protocol.SessionExtension
import top.ozaoza.remoe.protocol.DisplayCatalog
import top.ozaoza.remoe.protocol.DisplayTarget
import top.ozaoza.remoe.protocol.SessionDisplayCodec
import top.ozaoza.remoe.protocol.StreamHeader
import top.ozaoza.remoe.protocol.VideoRateControl
import top.ozaoza.remoe.settings.ConnectionOrientation
import top.ozaoza.remoe.settings.RemoteControlSettings
import top.ozaoza.remoe.settings.RemoteOrientation
import top.ozaoza.remoe.settings.SessionConnectionSettingsView
import top.ozaoza.remoe.settings.VideoConnectionSettings
import top.ozaoza.remoe.settings.VideoSettingsStore
import top.ozaoza.remoe.settings.showControlSettings
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

class MainActivity : ComponentActivity() {
    private val probeExecutor = Executors.newSingleThreadExecutor()
    private lateinit var app: RemoeApplication
    private lateinit var remoteRoot: FrameLayout
    private lateinit var remoteViewport: FrameLayout
    private lateinit var remoteTouchLayer: RemoteKeyboardView
    private val keyboardController = RemoteKeyboardController(::sendOutsideTextMirror)
    private lateinit var keyboardButton: Button
    private lateinit var keyboardBar: HorizontalScrollView
    private lateinit var textMirrorPreview: TextView
    private lateinit var clipboardPanel: ClipboardPanel
    private val modifierButtons = mutableMapOf<Int, Button>()
    private var keyboardVisible = false
    private var renderer: TextureViewVideoRenderer? = null
    private lateinit var remoteCursor: RemoteCursorView
    private var touchController: RemoteTouchController? = null
    private lateinit var inviteInput: EditText
    private lateinit var fpsInput: EditText
    private lateinit var bitrateInput: EditText
    private lateinit var audioBitrateInput: EditText
    private lateinit var receiveAudioCheck: CheckBox
    private lateinit var scaleInput: EditText
    private lateinit var qualityInput: EditText
    private lateinit var rateControlButton: Button
    private lateinit var weakNetworkCheck: CheckBox
    private lateinit var dynamicResolutionCheck: CheckBox
    private lateinit var statusView: TextView
    private lateinit var diagnosticsView: TextView
    private lateinit var connectButton: Button
    private lateinit var disconnectButton: Button
    private lateinit var codecProbeButton: Button
    private lateinit var scanBindButton: Button
    private lateinit var deviceLoginButton: Button
    private lateinit var bindingStatusView: TextView
    private lateinit var hostListView: LinearLayout
    private lateinit var controlPanel: ScrollView
    private lateinit var remoteStopButton: Button
    private lateinit var remoteToolbar: RemoteToolbar
    private lateinit var remoteMenuButton: Button
    private lateinit var displayButton: Button
    private var displayPicker: AlertDialog? = null
    private var autoVirtualRequested = false
    private var renderedDisplayGeneration = 0
    private lateinit var touchModeButton: Button
    private lateinit var performanceButton: Button
    private lateinit var performanceStatsView: RemoteStatsView
    private lateinit var keyPanels: RemoteKeyPanels
    private lateinit var controls: RemoteControlSettings
    private lateinit var developerPanel: LinearLayout
    private lateinit var bindingClient: AndroidBindingClient
    private lateinit var managedConnector: ManagedHostConnector
    private lateinit var deviceIdentityStore: DeviceIdentityStore
    private lateinit var nativeSessionStore: NativeSessionStore
    private lateinit var videoSettingsStore: VideoSettingsStore
    private lateinit var sessionSettings: SessionConnectionSettingsView
    private val bindingHandler = Handler(Looper.getMainLooper())
    private val sessionPolicy = SessionResumePolicy()
    private var backgroundSince: Long? = null
    private var suspendTask: Runnable? = null
    private var firstFrameTask: Runnable? = null
    private var streamHeader: StreamHeader? = null
    private data class ReconnectViewport(
        val target: SessionResumePolicy.Desktop,
        val width: Int,
        val height: Int,
        val display: DisplayTarget?,
        val snapshot: ViewportTransform.Snapshot,
    )
    private var reconnectViewport: ReconnectViewport? = null
    private var sessionVideoSettings: VideoConnectionSettings? = null
    private val tryResume = Runnable {
        val pending = sessionPolicy.hasPending()
        val resume = sessionPolicy.takeResume(sessionSettings.load(), nativeSessionStore.current())
        val video = sessionVideoSettings
        if (resume != null && video != null) {
            requestManagedInvite(resume.generation, resume.owner.hostId, resume.owner.account, video,
                ManagedHostRequest.Resume(resume.owner.connectionId))
        } else if (pending && sessionPolicy.foreground) {
            reconnectViewport = reconnectViewport?.takeIf { nativeSessionStore.isCurrent(it.target.account) }
            showStatus("请在「我的电脑」中点按电脑重新连接。")
        }
    }
    private var bindingAttempt: NativeBindingAttempt? = null
    private var activeBinding: ActiveBinding? = null
    private var bindingForeground = false
    private var session: RtcSession? = null
    private val fileClipboardPanel = FileClipboardPanel(this) { session?.fileClipboard }
    private lateinit var nextFileClipboard: CheckBox
    private var fileClipboardConsentGeneration: Long? = null
    private var remoteTrack: VideoTrack? = null
    private var remoteVideoSink: VideoSink? = null
    private var selectedRateControl = VideoRateControl.CBR
    private var showPerformanceStats = false
    private val closeOverlay = object : OnBackPressedCallback(false) {
        override fun handleOnBackPressed() {
            setRemoteMenuExpanded(false)
            closeKeyPanel()
        }
    }
    private val connectionOrientation = ConnectionOrientation()
    private var remotePointer = RemotePointer()
    private val cursorRefresh = Runnable { renderRemoteCursor() }
    private var cursorFramePending = false
    private val cursorFrame = Runnable {
        cursorFramePending = false
        renderRemoteCursor()
    }
    private var remoteModeActive = false
    private var connectionPreparing = false
    private val qrScannerLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        if (result.resultCode == RESULT_OK) {
            handleBindingQr(result.data?.getStringExtra(QrScannerActivity.EXTRA_RESULT).orEmpty())
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        app = application as RemoeApplication
        nativeSessionStore = app.nativeSessionStore
        bindingClient = AndroidBindingClient(app.httpClient, nativeSessionStore)
        managedConnector = ManagedHostConnector(this, bindingClient, ::postUi, nativeSessionStore::isCurrent, ::withAccess)
        deviceIdentityStore = DeviceIdentityStore(this)
        videoSettingsStore = VideoSettingsStore(this)
        controls = RemoteControlSettings.load(this)
        onBackPressedDispatcher.addCallback(this, closeOverlay)
        sessionSettings = SessionConnectionSettingsView(this)
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT

        textMirrorPreview = TextView(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), 0, dp(8), 0)
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.rgb(17, 26, 34))
            setSingleLine(true)
            ellipsize = TextUtils.TruncateAt.START
            visibility = View.GONE
        }
        remoteTouchLayer = RemoteKeyboardView(this).apply {
            sendText = { text ->
                val sent = runCatching {
                    keyboardController.shortcutText(text) ?: (session?.sendText(text) == true)
                }.getOrDefault(false)
                if (!sent) Toast.makeText(this@MainActivity, "文字发送失败，请检查连接", Toast.LENGTH_SHORT).show()
                sent
            }
            mirrorEnabled = ::canMirrorText
            onMirrorChanged = ::renderTextMirror
            sendTextEdit = { backspaces, text, base ->
                val sequence = runCatching { session?.sendTextEdit(backspaces, text, base) }.getOrNull()
                if (sequence == null) Toast.makeText(this@MainActivity, "差分文字发送失败，已清空镜像", Toast.LENGTH_SHORT).show()
                sequence
            }
            sendKey = ::sendRemoteKey
            tapKey = keyboardController::tap
            isFocusable = false
        }
        keyboardBar = createKeyboardBar()
        clipboardPanel = ClipboardPanel(this)
        remoteCursor = RemoteCursorView(this).apply { visibility = View.GONE }
        updateCursorSize()
        keyPanels = RemoteKeyPanels(this, keyboardController, ::closeKeyPanel).apply {
            addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> reserveKeyboardSpace() }
        }

        controlPanel = createControlPanel()
        remoteStopButton = secondaryButton("断开").apply {
            isFocusable = false
            setOnClickListener { disconnect("用户断开", rememberViewport = true) }
        }
        performanceButton = secondaryButton("性能").apply {
            isFocusable = false
            setOnClickListener { setPerformanceStatsVisible(!showPerformanceStats) }
        }
        keyboardButton = secondaryButton("键盘").apply {
            isFocusable = false
            setOnClickListener {
                remoteToolbar.collapseAfterAction()
                if (keyboardVisible) hideRemoteKeyboard() else showRemoteKeyboard()
            }
        }
        remoteMenuButton = circularIconButton("⋮", "展开远程操作").apply { isFocusable = false }
        touchModeButton = action(touchModeAction()) {
            updateControls(controls.copy(direct = !controls.direct))
        }
        displayButton = action("屏幕") { showDisplayPicker() }.apply { visibility = View.GONE }
        remoteToolbar = RemoteToolbar(this, remoteMenuButton, listOf(
            keyboardButton.withIcon(ToolbarIcon.KEYBOARD),
            action("屏幕键盘") { openKeyPanel(shortcuts = false) }.withIcon(ToolbarIcon.SCREEN_KEYBOARD),
            action("快捷键") { openKeyPanel(shortcuts = true) }.withIcon(ToolbarIcon.SHORTCUTS),
            touchModeButton.withIcon(ToolbarIcon.TOUCH),
            action("旋转画面") {
                val landscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
                val direction = if (landscape) RemoteOrientation.PORTRAIT else RemoteOrientation.LANDSCAPE
                updateControls(controls.copy(orientation = direction))
            }.withIcon(ToolbarIcon.ROTATE),
            action("适应窗口") { touchController?.fitViewport() }.withIcon(ToolbarIcon.FIT),
            action("手势与画面") { editControls() }.withIcon(ToolbarIcon.CONTROLS),
            performanceButton.withIcon(ToolbarIcon.PERFORMANCE),
            action("工具栏设置") { remoteToolbar.showSettings() }.withIcon(ToolbarIcon.SETTINGS),
            remoteStopButton.withIcon(ToolbarIcon.DISCONNECT),
            action("剪贴板") {
                hideRemoteKeyboard()
                session?.let { active ->
                    clipboardPanel.show(
                        active.clipboard,
                        active::sendClipboardText,
                        active.hostClipboardHistory.takeIf {
                            active.supportsExtension(top.ozaoza.remoe.protocol.SessionExtension.CLIPBOARD_HISTORY)
                        },
                        active::setClipboardHistoryEnabled,
                        fileClipboardPanel::show.takeIf { active.fileClipboard?.ready == true },
                    )
                }
            }.withIcon(ToolbarIcon.CLIPBOARD),
            displayButton.withIcon(ToolbarIcon.DISPLAY),
        ), ::setRemoteMenuExpanded).apply { visibility = View.GONE }
        performanceStatsView = RemoteStatsView(this).apply { visibility = View.GONE }
        renderPerformanceStats(RtcPerformanceStats())

        // Keep video, input and the cursor in one coordinate space above the IME toolbar.
        remoteViewport = FrameLayout(this).apply {
            addView(remoteTouchLayer, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(remoteCursor, FrameLayout.LayoutParams(dp(38), dp(52), Gravity.TOP or Gravity.START))
        }
        remoteRoot = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            addView(remoteViewport, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(controlPanel, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(keyPanels, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM,
            ))
            addView(remoteToolbar, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END,
            ).apply { setMargins(dp(12), dp(12), dp(12), dp(12)) })
            addView(performanceStatsView, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.START,
            ).apply { setMargins(dp(12), dp(12), dp(12), dp(12)) })
            addView(keyboardBar, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                dp(48),
                Gravity.BOTTOM,
            ))
            addView(textMirrorPreview, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, dp(32), Gravity.BOTTOM,
            ).apply { bottomMargin = dp(48) })
        }
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE or
            WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN)
        ViewCompat.setOnApplyWindowInsetsListener(remoteRoot) { _, insets ->
            val imeVisible = remoteModeActive && insets.isVisible(WindowInsetsCompat.Type.ime())
            if (keyboardVisible && !imeVisible) releaseKeyboardInput()
            keyboardVisible = imeVisible
            keyboardButton.text = if (imeVisible) "隐藏键盘" else "键盘"
            keyboardBar.visibility = if (imeVisible) View.VISIBLE else View.GONE
            if (!imeVisible) textMirrorPreview.visibility = View.GONE
            else if (canMirrorText() && textMirrorPreview.visibility != View.VISIBLE) renderTextMirror("")
            remoteRoot.setPadding(0, 0, 0, if (imeVisible) {
                insets.getInsets(WindowInsetsCompat.Type.ime()).bottom
            } else 0)
            reserveKeyboardSpace()
            insets
        }
        remoteRoot.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> performanceStatsView.place() }
        setContentView(remoteRoot)
        showStatus("登录后选择一台在线电脑")
        restoreNativeSession()
    }

    private fun createControlPanel(): ScrollView {
        val storedVideoSettings = videoSettingsStore.load()
        inviteInput = editText(getString(R.string.invite_hint), InputType.TYPE_CLASS_TEXT).apply {
            isSingleLine = true
            isSaveEnabled = false
            importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
            imeOptions = imeOptions or android.view.inputmethod.EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
        }
        fpsInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.fps.toString())
        }
        bitrateInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.bitrateMbps.toString())
        }
        audioBitrateInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.audioBitrateKbps.toString())
            isEnabled = false
        }
        receiveAudioCheck = CheckBox(this).apply {
            text = "接收电脑声音（仅本次）"
            isSaveEnabled = false
            setOnCheckedChangeListener { _, checked -> audioBitrateInput.isEnabled = checked }
        }
        scaleInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.scalePercent.toString())
        }
        qualityInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.quality.toString())
        }
        selectedRateControl = storedVideoSettings.rateControl
        rateControlButton = secondaryButton("CBR").apply {
            setOnClickListener {
                selectedRateControl = if (selectedRateControl == VideoRateControl.CBR) {
                    VideoRateControl.FIXED_QUALITY
                } else {
                    VideoRateControl.CBR
                }
                renderRateControl()
            }
        }
        val networkChoices = buildNetworkChoices()
        renderRateControl()
        statusView = textView(15f, Color.WHITE).apply { typeface = Typeface.DEFAULT_BOLD }
        diagnosticsView = textView(11f, Color.rgb(205, 214, 228)).apply {
            typeface = Typeface.MONOSPACE
            setTextIsSelectable(true)
            maxHeight = dp(180)
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
        }
        connectButton = primaryButton(getString(R.string.connect)).apply { setOnClickListener { connect() } }
        disconnectButton = secondaryButton(getString(R.string.disconnect)).apply {
            isEnabled = false
            setOnClickListener { disconnect("用户断开", rememberViewport = true) }
        }
        codecProbeButton = secondaryButton(getString(R.string.run_codec_probe)).apply {
            setOnClickListener { runCodecProbe() }
        }
        scanBindButton = primaryButton("扫描网页二维码").apply {
            setOnClickListener {
                qrScannerLauncher.launch(Intent(this@MainActivity, QrScannerActivity::class.java))
            }
        }
        deviceLoginButton = secondaryButton("使用本机密钥登录").apply {
            setOnClickListener { loginWithDeviceKey() }
        }
        bindingStatusView = textView(14f, Color.rgb(205, 214, 228))
        hostListView = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val accountActions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(secondaryButton("刷新").apply {
                setOnClickListener { loadHosts() }
            }, LinearLayout.LayoutParams(0, dp(52), 1f))
            addView(secondaryButton("退出账号").apply {
                setOnClickListener { logoutNativeSession() }
            }, LinearLayout.LayoutParams(0, dp(52), 1f).apply { marginStart = dp(8) })
        }

        val primaryVideoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(settingColumn("FPS", fpsInput), weightedColumn())
            addView(settingColumn("网络 Mbps", bitrateInput), weightedColumn(start = 8))
            addView(settingColumn("编码缩放 %", scaleInput), weightedColumn(start = 8))
        }
        val qualityVideoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(settingColumn("码控", rateControlButton), weightedColumn())
            addView(settingColumn("质量（小=好）", qualityInput), weightedColumn(start = 8))
            addView(settingColumn("Opus kbps", audioBitrateInput), weightedColumn(start = 8))
        }
        val videoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(primaryVideoSettings, matchWrap())
            addView(qualityVideoSettings, matchWrap(top = 8))
            addView(receiveAudioCheck, matchWrap(top = 4))
            addView(networkChoices, matchWrap(top = 8))
            addView(secondaryButton("").also(sessionSettings::attach), matchWrap(top = 8))
        }
        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(connectButton, LinearLayout.LayoutParams(0, dp(52), 1f))
            addView(disconnectButton, LinearLayout.LayoutParams(0, dp(52), 1f))
        }
        developerPanel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(codecProbeButton, matchWrap(top = 6))
            addView(diagnosticsView, matchWrap(top = 10))
            visibility = View.GONE
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(28), dp(22), dp(36))
            addView(textView(34f, Color.WHITE).apply {
                text = "remoe"
                typeface = Typeface.DEFAULT_BOLD
            })
            addView(textView(14f, Color.rgb(145, 154, 170)).apply {
                text = "从手机安全连接你的电脑"
            }, matchWrap(top = 4))
            addView(textView(20f, Color.WHITE).apply {
                text = "账号"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(scanBindButton, matchWrap(top = 12))
            addView(deviceLoginButton, matchWrap(top = 8))
            addView(bindingStatusView, matchWrap(top = 12))
            addView(textView(20f, Color.WHITE).apply {
                text = "我的电脑"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(accountActions, matchWrap(top = 8))
            nextFileClipboard = CheckBox(context).apply {
                text = "下次手动连接允许文件收发（电脑可能发来文件，另存需确认）"
                setTextColor(Color.WHITE)
                isSaveEnabled = false
            }
            addView(nextFileClipboard, matchWrap(top = 8))
            addView(hostListView, matchWrap(top = 12))
            val invitePanel = LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                addView(inviteInput, matchWrap(top = 10))
                addView(actions, matchWrap(top = 6))
                visibility = View.GONE
            }
            addView(secondaryButton("使用临时邀请").apply {
                setOnClickListener {
                    val open = invitePanel.visibility != View.VISIBLE
                    invitePanel.visibility = if (open) View.VISIBLE else View.GONE
                    text = if (open) "收起临时邀请" else "使用临时邀请"
                    if (!open) inviteInput.text.clear()
                }
            }, matchWrap(top = 10))
            addView(invitePanel, matchWrap())
            addView(statusView, matchWrap(top = 20))
            addView(textView(20f, Color.WHITE).apply {
                text = "远程操作"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(textView(14f, Color.rgb(166, 183, 197)).apply {
                text = "连接后点 ⋮ 打开操作栏。轻点定位，长按右击，双指捏合缩放。可切换触控板、选择画面方向和调节滚轮速度。"
            }, matchWrap(top = 8))
            addView(secondaryButton("手势与画面").apply {
                setOnClickListener { editControls() }
            }, matchWrap(top = 8))
            addView(secondaryButton("工具栏设置").apply {
                setOnClickListener { remoteToolbar.showSettings() }
            }, matchWrap(top = 8))
            addView(secondaryButton("性能面板设置").apply {
                setOnClickListener { performanceStatsView.showSettings() }
            }, matchWrap(top = 8))
            addView(textView(20f, Color.WHITE).apply {
                text = "视频参数"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(textView(12f, Color.rgb(145, 154, 170)).apply {
                text = "固定质量仅使用 AV1；数值越小画质越高"
            }, matchWrap(top = 4))
            addView(videoSettings, matchWrap(top = 10))
            addView(secondaryButton("开发工具").apply {
                setOnClickListener {
                    developerPanel.visibility =
                        if (developerPanel.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                }
            }, matchWrap(top = 28))
            addView(developerPanel)
        }
        return ScrollView(this).apply {
            setBackgroundColor(Color.rgb(8, 11, 16))
            isFillViewport = true
            addView(content)
        }
    }

    private fun handleBindingQr(raw: String) {
        val invite = try {
            BindInviteParser.parse(raw)
        } catch (error: IllegalArgumentException) {
            bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
            bindingStatusView.text = error.message
            return
        }
        val current = nativeSessionStore.current()
        if (current.server != invite.server || nativeSessionStore.requiresTargetConfirmation(current)) {
            AlertDialog.Builder(this)
                .setTitle("确认绑定服务器")
                .setMessage("将向以下服务器发送绑定请求。请核对它是你信任的服务器：\n${invite.server}\n\n只有设备注册成功后才会切换账号服务器。")
                .setNegativeButton("取消", null)
                .setPositiveButton("继续绑定") { _, _ -> claimBinding(invite) }
                .show()
        } else {
            claimBinding(invite)
        }
    }

    private fun claimBinding(invite: BindInvite) {
        val attempt = nativeSessionStore.beginBinding(invite.server)
        bindingAttempt = attempt
        scanBindButton.isEnabled = false
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "正在安全认领绑定…"
        bindingClient.claim(attempt, invite.token) { result ->
            postBindingUi(attempt) {
                result.onSuccess { (active, state) ->
                    activeBinding = active
                    renderBindingState(state)
                    scheduleBindingPoll()
                }.onFailure { error ->
                    finishBindingPolling()
                    bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
                    bindingStatusView.text = "绑定失败：${error.message}"
                }
            }
        }
    }

    private fun postBindingUi(attempt: NativeBindingAttempt, action: () -> Unit) = postUi {
        if (bindingAttempt === attempt && nativeSessionStore.isPending(attempt)) action()
    }

    private fun scheduleBindingPoll(delayMs: Long = 1_500) {
        bindingHandler.removeCallbacks(bindingPoll)
        if (activeBinding != null && bindingForeground && !isFinishing) {
            bindingHandler.postDelayed(bindingPoll, delayMs)
        }
    }

    private val bindingPoll = object : Runnable {
        override fun run() {
            val binding = activeBinding ?: return
            bindingClient.status(binding) { result ->
                postBindingUi(binding.attempt) {
                    if (activeBinding !== binding) return@postBindingUi
                    result.onSuccess(::renderBindingState).onFailure { error ->
                        bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
                        bindingStatusView.text = "检查绑定状态失败：${error.message}"
                    }
                    if (activeBinding != null) scheduleBindingPoll(2_000)
                }
            }
        }
    }

    private fun renderBindingState(state: BindingState) {
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        when (state.status) {
            "claimed" -> bindingStatusView.text =
                "请在网页核对并批准：\n${state.comparisonCode ?: "核对码不可用"}"
            "approved" -> {
                beginDeviceRegistration()
            }
            "rejected" -> {
                bindingStatusView.text = "网页已拒绝本次绑定。"
                finishBindingPolling()
            }
            "expired" -> {
                bindingStatusView.text = "绑定已过期，请重新扫描。"
                finishBindingPolling()
            }
            else -> bindingStatusView.text = "等待网页确认…"
        }
    }

    private fun finishBindingPolling() {
        bindingAttempt?.let(nativeSessionStore::abandonBinding)
        bindingAttempt = null
        activeBinding = null
        bindingHandler.removeCallbacks(bindingPoll)
        scanBindButton.isEnabled = true
    }

    private fun beginDeviceRegistration() {
        val binding = activeBinding ?: return
        activeBinding = null
        bindingHandler.removeCallbacks(bindingPoll)
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "网页已批准，正在创建设备密钥…"
        probeExecutor.execute {
            try {
                val identity = deviceIdentityStore.getOrCreate()
                bindingClient.registrationOptions(binding) { result ->
                    result.onSuccess { challenge ->
                        try {
                            val message = AndroidDeviceProtocol.registrationMessage(
                                challenge.ceremonyId,
                                challenge.challenge,
                                binding.bindingId,
                                identity.deviceId,
                                identity.publicKey,
                            )
                            val signature = deviceIdentityStore.sign(message)
                            postBindingUi(binding.attempt) { bindingStatusView.text = "正在验证设备密钥…" }
                            bindingClient.verifyRegistration(
                                binding,
                                challenge.ceremonyId,
                                identity.deviceId,
                                identity.publicKey,
                                signature,
                            ) { verification ->
                                postBindingUi(binding.attempt) {
                                    val committed = verification.mapCatching {
                                        nativeSessionStore.completeBinding(binding.attempt, it)
                                    }
                                    finishBindingPolling()
                                    committed.onSuccess {
                                        if (!it) return@postBindingUi
                                        onAccountChanged()
                                        deviceLoginButton.isEnabled = true
                                        bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                                        bindingStatusView.text = "本机已安全绑定到账号：${binding.server}"
                                        loadHosts()
                                    }.onFailure(::showBindingFailure)
                                }
                            }
                        } catch (error: Exception) {
                            postBindingUi(binding.attempt) {
                                showBindingFailure(error)
                                finishBindingPolling()
                            }
                        }
                    }.onFailure { error ->
                        postBindingUi(binding.attempt) {
                            showBindingFailure(error)
                            finishBindingPolling()
                        }
                    }
                }
            } catch (error: Exception) {
                postBindingUi(binding.attempt) {
                    showBindingFailure(error)
                    finishBindingPolling()
                }
            }
        }
    }

    private fun loginWithDeviceKey() {
        val scope = nativeSessionStore.current()
        if (nativeSessionStore.requiresTargetConfirmation(scope)) {
            AlertDialog.Builder(this)
                .setTitle("确认登录服务器")
                .setMessage("旧版本记录了以下服务器。请核对地址，确认后才使用本机密钥登录：\n${scope.server}")
                .setNegativeButton("取消", null)
                .setPositiveButton("登录") { _, _ ->
                    if (nativeSessionStore.isCurrent(scope)) loginWithDeviceKey(scope)
                }
                .show()
        } else {
            loginWithDeviceKey(scope)
        }
    }

    private fun loginWithDeviceKey(scope: NativeSessionScope) {
        deviceLoginButton.isEnabled = false
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "正在验证本机身份…"
        probeExecutor.execute {
            val identity = deviceIdentityStore.current()
            if (identity == null) {
                postSessionUi(scope) {
                    showBindingFailure(IllegalStateException("本机尚未绑定，请先扫描网页二维码"))
                    deviceLoginButton.isEnabled = true
                }
                return@execute
            }
            bindingClient.loginOptions(scope, identity.deviceId) { result ->
                result.onSuccess { challenge ->
                    try {
                        val signature = deviceIdentityStore.sign(
                            AndroidDeviceProtocol.loginMessage(
                                challenge.ceremonyId, challenge.challenge, identity.deviceId,
                            ),
                        )
                        bindingClient.verifyLogin(
                            scope, challenge.ceremonyId, identity.deviceId, signature,
                        ) { verification ->
                            postSessionUi(scope) {
                                verification.mapCatching { nativeSessionStore.completeLogin(scope, it) }.onSuccess {
                                    if (!it) return@postSessionUi
                                    onAccountChanged()
                                    bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                                    bindingStatusView.text = "本机密钥登录成功。"
                                    loadHosts()
                                }.onFailure(::showBindingFailure)
                                deviceLoginButton.isEnabled = true
                            }
                        }
                    } catch (error: Exception) {
                        postSessionUi(scope) {
                            showBindingFailure(error)
                            deviceLoginButton.isEnabled = true
                        }
                    }
                }.onFailure { error ->
                    postSessionUi(scope) {
                        showBindingFailure(error)
                        deviceLoginButton.isEnabled = true
                    }
                }
            }
        }
    }

    private fun showBindingFailure(error: Throwable) {
        bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
        bindingStatusView.text = "账号验证失败：${error.message ?: error.javaClass.simpleName}"
    }

    private fun postSessionUi(scope: NativeSessionScope, action: () -> Unit) = postUi {
        if (nativeSessionStore.isCurrent(scope)) action()
    }

    private fun restoreNativeSession() {
        val scope = nativeSessionStore.current()
        val refresh = nativeSessionStore.refresh(scope)
        if (refresh == null) {
            if (nativeSessionStore.requiresLoginAfterUpgrade()) {
                bindingStatusView.text = "旧登录无法确认签发服务器，请重新登录或重新扫码。"
            }
            return
        }
        deviceLoginButton.isEnabled = false
        bindingStatusView.text = "正在恢复 Android 登录…"
        bindingClient.refresh(refresh) { result ->
            postSessionUi(scope) {
                result.onSuccess { grant ->
                    nativeSessionStore.updateAccess(scope, grant.accessToken, grant.expiresIn)
                    bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                    bindingStatusView.text = "Android 登录已恢复。"
                    loadHosts()
                }.onFailure { showRefreshFailure(scope, it, ::showBindingFailure) }
                deviceLoginButton.isEnabled = true
            }
        }
    }

    private fun withAccess(
        scope: NativeSessionScope = nativeSessionStore.current(),
        isCurrent: () -> Boolean = { true },
        onFailure: (Throwable) -> Unit = ::showBindingFailure,
        action: (NativeAccess) -> Unit,
    ) {
        if (!nativeSessionStore.isCurrent(scope) || !isCurrent()) return
        val current = nativeSessionStore.access(scope)
        if (current != null) {
            action(current)
            return
        }
        val refresh = nativeSessionStore.refresh(scope)
        if (refresh == null) {
            onFailure(IllegalStateException("请先使用本机密钥登录"))
            return
        }
        bindingClient.refresh(refresh) { result ->
            postSessionUi(scope) {
                if (!isCurrent()) return@postSessionUi
                result.onSuccess { grant ->
                    nativeSessionStore.updateAccess(scope, grant.accessToken, grant.expiresIn)?.let(action)
                }.onFailure { showRefreshFailure(scope, it, onFailure) }
            }
        }
    }

    private fun showRefreshFailure(scope: NativeSessionScope, error: Throwable, onFailure: (Throwable) -> Unit) {
        if (error is BindingHttpFailure && error.status == 401 && nativeSessionStore.clear(scope) != null) {
            onAccountChanged()
            hostListView.removeAllViews()
            deviceLoginButton.isEnabled = true
            showBindingFailure(IllegalStateException("登录已过期，请重新登录"))
        } else {
            onFailure(error)
        }
    }

    private fun onAccountChanged() {
        reconnectViewport = null
        if (sessionPolicy.hasManagedIntent()) disconnect("账号会话已变更，请重新选择电脑。")
    }

    private fun loadHosts() = withAccess { access ->
        hostListView.removeAllViews()
        hostListView.addView(textView(13f, Color.rgb(145, 154, 170)).apply {
            text = "正在载入电脑…"
        })
        bindingClient.hosts(access) { result ->
            postSessionUi(access.scope) {
                hostListView.removeAllViews()
                result.onSuccess { hosts ->
                    if (hosts.isEmpty()) {
                        hostListView.addView(textView(13f, Color.rgb(145, 154, 170)).apply {
                            text = "账号下还没有 Host。"
                        })
                    }
                    hosts.forEach { host ->
                        hostListView.addView(secondaryButton(
                            "${if (host.online) "●" else "○"} ${host.name}",
                        ).apply {
                            isEnabled = host.online && session == null
                            setOnClickListener { connectManagedHost(host.id, access.scope) }
                        }, matchWrap(top = 4))
                    }
                }.onFailure(::showBindingFailure)
            }
        }
    }

    private fun connectManagedHost(hostId: String, account: NativeSessionScope) {
        if (!nativeSessionStore.isCurrent(account) || session != null || connectionPreparing) return
        val video = readConnectionSettings() ?: return
        val generation = sessionPolicy.start(hostId, account) ?: return
        captureFileClipboardConsent(generation)
        reconnectViewport = reconnectViewport?.takeIf { it.target.matches(sessionPolicy.desktop(generation)) }
        bindingHandler.removeCallbacks(tryResume)
        requestManagedInvite(generation, hostId, account, video, ManagedHostRequest.Connect, consumeReceiveAudio())
    }

    private fun requestManagedInvite(
        generation: Long,
        hostId: String,
        account: NativeSessionScope,
        video: VideoConnectionSettings,
        operation: ManagedHostRequest,
        receiveAudio: Boolean = false,
    ) {
        fun current() = sessionPolicy.isCurrent(generation) && sessionPolicy.foreground
        if (!current() || !nativeSessionStore.isCurrent(account)) return
        val recovering = operation is ManagedHostRequest.Resume
        updateConnectionControls(busy = true)
        connectionPreparing = true
        showStatus(if (recovering) "正在请求安全恢复…" else "正在请求电脑连接…")
        managedConnector.request(
            hostId = hostId,
            account = account,
            operation = operation,
            current = ::current,
            onInvite = { response ->
                val invite = response.invite
                if (sessionPolicy.acceptManagedInvite(generation, response.connectionId, invite.sessionId)) {
                    startRtc(generation, invite, video, account, receiveAudio)
                } else {
                    val message = if (recovering) ManagedHostConnector.RECOVERY_FAILED else "没有收到有效的新邀请"
                    finishConnectionAttempt(generation, message)
                }
            },
            onEnd = { message, error -> finishConnectionAttempt(generation, message, error) },
        )
    }

    private fun logoutNativeSession() {
        val scope = nativeSessionStore.current()
        val refresh = nativeSessionStore.refresh(scope)
        val loggedOut = nativeSessionStore.clear(scope, cancelBinding = true) ?: return
        disconnect("已停止当前连接和自动恢复")
        finishBindingPolling()
        deviceLoginButton.isEnabled = true
        hostListView.removeAllViews()
        if (refresh == null) {
            bindingStatusView.text = "当前没有 Android 登录。"
            return
        }
        bindingStatusView.text = "已清除本地登录，正在通知服务器…"
        bindingClient.logout(refresh) { result ->
            postSessionUi(loggedOut) {
                if (result.isSuccess) {
                    bindingStatusView.text = "已退出 Android 账号。"
                } else {
                    bindingStatusView.text = "本地登录已清除；服务端撤销将在会话过期后生效。"
                }
            }
        }
    }

    private fun connect() {
        if (session != null || connectionPreparing) return
        val invite = try {
            InviteParser.parse(inviteInput.text.toString())
        } catch (error: IllegalArgumentException) {
            return showStatus(error.message ?: "邀请无效", true)
        }
        val video = readConnectionSettings() ?: return
        val generation = sessionPolicy.start() ?: return
        captureFileClipboardConsent(generation)
        reconnectViewport = null
        bindingHandler.removeCallbacks(tryResume)
        startRtc(generation, invite, video, receiveAudio = consumeReceiveAudio())
    }

    private fun consumeReceiveAudio(): Boolean = receiveAudioCheck.isChecked.also {
        receiveAudioCheck.isChecked = false
    }

    private fun captureFileClipboardConsent(generation: Long) {
        fileClipboardConsentGeneration = generation.takeIf { nextFileClipboard.isChecked }
        nextFileClipboard.isChecked = false
    }

    private fun readConnectionSettings(): VideoConnectionSettings? {
        val fps = fpsInput.text.toString().toIntOrNull()
        val bitrateMbps = bitrateInput.text.toString().toIntOrNull()
        val audioBitrateKbps = if (receiveAudioCheck.isChecked) audioBitrateInput.text.toString().toIntOrNull()
            else videoSettingsStore.load().audioBitrateKbps
        val scale = scaleInput.text.toString().toIntOrNull()
        val quality = qualityInput.text.toString().toIntOrNull()
        if (fps !in 1..240 || bitrateMbps !in 1..1000 || scale !in 10..100 ||
            quality !in 1..51 || audioBitrateKbps !in 6..510
        ) {
            showStatus("FPS/码率/缩放/质量参数无效；Opus 码率范围 6–510 kbps", true)
            return null
        }
        return VideoConnectionSettings(
            fps = fps!!,
            bitrateMbps = bitrateMbps!!,
            scalePercent = scale!!,
            rateControl = selectedRateControl,
            quality = quality!!,
            audioBitrateKbps = audioBitrateKbps!!,
        )
    }

    private fun startRtc(
        generation: Long,
        invite: ConnectionInvite,
        videoSettings: VideoConnectionSettings,
        account: NativeSessionScope? = null,
        receiveAudio: Boolean = false,
    ) {
        sessionVideoSettings = videoSettings
        val config = videoSettings.toClientConfig()
        val videoCodecPreference = sessionSettings.load().videoCodecPreference
        val weakNetwork = videoSettingsStore.weakNetwork
        val dynamicResolution = videoSettingsStore.dynamicResolution
        videoSettingsStore.save(videoSettings)
        diagnosticsView.text = "log: ${app.diagnosticLog.path()}"
        updateConnectionControls(busy = true)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        connectionPreparing = true
        enterRemoteMode()
        showStatus("正在准备 WebRTC 解码器…")
        probeExecutor.execute {
            val runtime = runCatching { app.rtcRuntime }
            postSessionUi(generation) {
                if (account != null && !nativeSessionStore.isCurrent(account)) {
                    finishConnectionAttempt(generation, "账号会话已变更，请重新选择电脑。")
                    return@postSessionUi
                }
                runtime.onSuccess { readyRuntime ->
                    try {
                        ensureRemoteRenderer(generation, readyRuntime)
                        val fileConsent = fileClipboardConsentGeneration == generation
                        fileClipboardConsentGeneration = null
                        val readySession = RtcSession(
                            runtime = readyRuntime,
                            httpClient = if (account == null) app.httpClient else bindingClient.managedSignalTransport,
                            invite = invite,
                            clientConfig = config,
                            audioBitrateKbps = videoSettings.audioBitrateKbps,
                            receiveAudio = receiveAudio,
                            videoCodecPreference = videoCodecPreference,
                            weakNetwork = weakNetwork,
                            dynamicResolution = dynamicResolution,
                            diagnostics = app.diagnosticLog,
                            observer = sessionObserver(generation),
                            fileClipboardContext = this.takeIf { fileConsent },
                        )
                        session = readySession
                        connectionPreparing = false
                        RemoteSessionService.start(this)
                        readySession.connect()
                    } catch (error: Throwable) {
                        finishConnectionAttempt(generation, "WebRTC 初始化失败：${error.message ?: error.javaClass.simpleName}")
                    }
                }.onFailure { error ->
                    finishConnectionAttempt(generation, "WebRTC 初始化失败：${error.message ?: error.javaClass.simpleName}")
                }
            }
        }
    }

    private fun disconnect(reason: String, rememberViewport: Boolean = false) {
        reconnectViewport = if (rememberViewport) viewportForCurrentDesktop() else null
        sessionPolicy.cancel()
        sessionVideoSettings = null
        bindingHandler.removeCallbacks(tryResume)
        clearSession(reason)
        showStatus(reason)
    }

    private fun finishConnectionAttempt(generation: Long, message: String, error: Boolean = true) {
        if (!sessionPolicy.isCurrent(generation)) return
        reconnectViewport = viewportForCurrentDesktop()
        sessionPolicy.cancel()
        sessionVideoSettings = null
        clearSession(message)
        showStatus(message, error)
    }

    private fun clearSession(reason: String) {
        cancelBackgroundSuspend()
        managedConnector.cancel()
        connectionPreparing = false
        fileClipboardPanel.dismiss()
        clipboardPanel.dismiss()
        hideRemoteKeyboard()
        touchController?.cancel()
        detachRemoteTrack()
        setPerformanceStatsVisible(false)
        session?.close(reason)
        session = null
        RemoteSessionService.stop(this)
        updateConnectionControls(busy = false)
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        releaseRemoteRenderer()
        if (remoteModeActive) leaveRemoteMode()
    }

    private fun updateConnectionControls(busy: Boolean) {
        connectButton.isEnabled = !busy
        receiveAudioCheck.isEnabled = !busy
        audioBitrateInput.isEnabled = !busy && receiveAudioCheck.isChecked
        disconnectButton.isEnabled = busy
        codecProbeButton.isEnabled = !busy
    }

    private fun runCodecProbe() {
        if (session != null || connectionPreparing) return
        codecProbeButton.isEnabled = false
        diagnosticsView.text = getString(R.string.codec_probe_running)
        probeExecutor.execute {
            val report = RtcCodecProbe(app.rtcRuntime).run()
            runOnUiThread {
                if (!isDestroyed) {
                    diagnosticsView.text = report
                    codecProbeButton.isEnabled = true
                }
            }
        }
    }

    private fun ensureRemoteRenderer(generation: Long, runtime: RtcRuntime) {
        if (renderer != null) return
        val readyRenderer = TextureViewVideoRenderer(this).apply {
            init(runtime.eglBase.eglBaseContext, object : RendererCommon.RendererEvents {
                override fun onFirstFrameRendered() = postSessionUi(generation) {
                    sessionPolicy.rendered(generation)
                    cancelFirstFrameCheck()
                    restoreViewportAfterReconnect()
                    showStatus("第一帧已渲染")
                }
                override fun onFrameResolutionChanged(width: Int, height: Int, rotation: Int) =
                    postSessionUi(generation) {
                        app.diagnosticLog.append("renderer", "resolution=${width}x$height rotation=$rotation")
                        touchController?.refreshPointerPosition()
                    }
            })
            setScalingType(RendererCommon.ScalingType.SCALE_ASPECT_FIT)
            setMirror(false)
            onDisplayFramePresented = displayPresented@ { displayGeneration ->
                if (!sessionPolicy.isCurrent(generation) || renderedDisplayGeneration == displayGeneration) return@displayPresented
                val active = session ?: return@displayPresented
                touchController?.cancel()
                touchController?.resetViewport()
                // TextureView may deliver its update before the new fit layout has run.
                remoteViewport.post {
                    if (session === active && sessionPolicy.isCurrent(generation) && active.displayFramePresented(displayGeneration)) {
                        renderedDisplayGeneration = displayGeneration
                        clearPresentedDisplay(displayGeneration)
                        touchController?.refreshPointerPosition()
                        showStatus("已切换屏幕")
                    }
                }
            }
        }
        renderer = readyRenderer
        touchController = RemoteTouchController(
            view = remoteTouchLayer,
            contentView = readyRenderer,
            send = ::sendOutsideTextMirror,
        ).apply {
            onRemotePointerMoved = { x, y ->
                remotePointer.local = RemotePointer.Point(x, y)
                renderRemoteCursor()
            }
            onGestureStart = {
                bindingHandler.removeCallbacks(cursorRefresh)
                remotePointer.touchStarted(cursorMode(), SystemClock.elapsedRealtime())
                    .also { renderRemoteCursor() }
                    ?.let { it.x to it.y }
            }
            onGestureEnd = {
                remotePointer.touchEnded(SystemClock.elapsedRealtime())
                bindingHandler.removeCallbacks(cursorRefresh)
                bindingHandler.postDelayed(cursorRefresh, RemotePointer.TOUCH_HOLD_MS)
            }
            onTouchDown = remoteToolbar::collapseLabelsNow
            applyControls()
        }
        remoteViewport.addView(readyRenderer, 0, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT,
            FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.CENTER,
        ))
    }

    private fun releaseRemoteRenderer() {
        cancelFirstFrameCheck()
        streamHeader = null
        displayPicker?.dismiss()
        displayPicker = null
        displayButton.visibility = View.GONE
        autoVirtualRequested = false
        renderedDisplayGeneration = 0
        touchController?.dispose()
        touchController = null
        remoteCursor.removeCallbacks(cursorFrame)
        cursorFramePending = false
        bindingHandler.removeCallbacks(cursorRefresh)
        remotePointer = RemotePointer()
        renderer?.let { readyRenderer ->
            remoteViewport.removeView(readyRenderer)
            readyRenderer.release()
        }
        renderer = null
    }

    private fun sessionObserver(generation: Long): RtcSession.Observer = object : RtcSession.Observer {
        override fun onStatus(message: String) = postSessionUi(generation) { showStatus(message) }

        override fun onVideoTrack(track: VideoTrack) = postSessionUi(generation) {
            if (session?.isClosed != false) return@postSessionUi
            val currentRenderer = renderer ?: return@postSessionUi
            detachRemoteTrack()
            val firstFrame = AtomicBoolean(false)
            val sink = VideoSink { frame ->
                if (sessionPolicy.isCurrent(generation)) {
                    if (firstFrame.compareAndSet(false, true)) {
                        app.diagnosticLog.append("renderer",
                            "first sink frame=${frame.buffer.width}x${frame.buffer.height} rotation=${frame.rotation}")
                    }
                    currentRenderer.onDisplayFrame(frame, session?.decodedDisplayFrame(frame.rotatedWidth, frame.rotatedHeight))
                }
            }
            remoteTrack = track
            remoteVideoSink = sink
            try {
                track.addSink(sink)
            } catch (error: IllegalStateException) {
                if (session?.isClosed != true) endSession(generation, "无法附加视频轨道", SessionEnd.UNKNOWN)
                return@postSessionUi
            }
            showStatus("VideoTrack 已连接，等待 StreamHeader…")
        }

        override fun onStreamHeader(header: StreamHeader) = postSessionUi(generation) {
            streamHeader = header
            sessionPolicy.established(generation)
            renderer?.frameHealth?.streamHeader(SystemClock.elapsedRealtime())
            armFirstFrameCheck(generation)
            val restoringViewport = reconnectViewport != null
            restoreViewportAfterReconnect()
            val rate = if (header.rateControl == VideoRateControl.FIXED_QUALITY) {
                "固定质量 ${header.quality} · 网络 ${header.bitrateBps / 1_000_000.0} Mbps"
            } else {
                "${header.bitrateBps / 1_000_000.0} Mbps CBR"
            }
            showStatus("${header.codec} ${header.width}×${header.height} · ${header.fpsNum} FPS · $rate")
            if (keyboardVisible && canMirrorText()) renderTextMirror("")
            if (restoringViewport || cursorMode() != RemotePointer.Mode.TOUCH) touchController?.refreshPointerPosition()
            else touchController?.syncPointerPosition()
        }

        override fun onCursorState(state: CursorState) = postSessionUi(generation) {
            remotePointer.receive(state)
            // Position reports can arrive more often than the UI draws.
            if (!cursorFramePending) {
                cursorFramePending = true
                remoteCursor.postOnAnimation(cursorFrame)
            }
        }

        override fun onPerformanceStats(stats: RtcPerformanceStats) = postSessionUi(generation) {
            if (showPerformanceStats) renderPerformanceStats(stats)
        }

        override fun onDisplayCatalog(catalog: DisplayCatalog) = postSessionUi(generation) {
            displayButton.visibility = View.VISIBLE
            if (catalog.result != 0) showStatus("无法更改屏幕；请刷新清单后重试")
            if (catalog.generation != renderedDisplayGeneration) {
                touchController?.cancel()
                remotePointer.clearDisplay()
                renderRemoteCursor()
                remoteTouchLayer.breakTextMirror()
                reconnectViewport = null
            } else {
                restoreViewportAfterReconnect()
            }
            val autoOpen = getPreferences(MODE_PRIVATE).getBoolean("auto_virtual_display", false)
            if (autoOpen && !autoVirtualRequested && catalog.canOpenVirtual &&
                catalog.targets.any { !it.virtual } && catalog.targets.none { it.id == catalog.active && it.virtual }
            ) {
                autoVirtualRequested = true
                sendDisplayRequest(SessionDisplayCodec.OPEN_VIRTUAL)
            }
        }

        override fun onClipboardChanged() = postSessionUi(generation) {
            clipboardPanel.onClipboardChanged()
        }

        override fun onFileClipboardChanged() = postSessionUi(generation) {
            fileClipboardPanel.refresh()
        }

        override fun onDiagnostics(summary: String) = postSessionUi(generation) {
            diagnosticsView.text = "$summary\n\n${app.diagnosticLog.snapshot()}"
        }

        override fun onError(message: String, cause: SessionEnd) = postSessionUi(generation) {
            endSession(generation, message, cause)
        }
    }

    private fun endSession(generation: Long, message: String, cause: SessionEnd) {
        if (!sessionPolicy.isCurrent(generation)) return
        val recoverable = cause == SessionEnd.BACKGROUND_SUSPEND || cause == SessionEnd.TRANSPORT_LOST ||
            cause == SessionEnd.VIDEO_STALLED
        reconnectViewport = if (recoverable) viewportForCurrentDesktop() else null
        val scheduled = sessionPolicy.end(generation, cause, sessionSettings.load())
        if (!scheduled) sessionVideoSettings = null
        clearSession(message)
        when {
            scheduled -> {
                showStatus("$message；将在前台尝试安全恢复。")
                scheduleResume()
            }
            recoverable ->
                showStatus("$message；请点按电脑重新连接，或使用新的邀请。",
                    error = cause != SessionEnd.BACKGROUND_SUSPEND)
            else -> showStatus(message, true)
        }
    }

    private fun viewportForCurrentDesktop(): ReconnectViewport? {
        val target = sessionPolicy.desktop()?.takeIf { nativeSessionStore.isCurrent(it.account) } ?: return null
        val header = streamHeader
        if (header != null && renderer?.frameHealth?.hasDrawn() == true) {
            val catalog = session?.displayCatalog()
            if (catalog != null && (catalog.currentTarget == null || catalog.generation != renderedDisplayGeneration)) return null
            if (catalog == null && session?.supportsExtension(SessionExtension.DISPLAYS) == true) return null
            val snapshot = touchController?.snapshotViewport()
            if (snapshot != null) return ReconnectViewport(target, header.width, header.height, catalog?.currentTarget, snapshot)
        }
        return reconnectViewport?.takeIf { it.target.matches(target) }
    }

    private fun restoreViewportAfterReconnect() {
        val saved = reconnectViewport ?: return
        val header = streamHeader ?: return
        val catalog = session?.displayCatalog()
        if (catalog == null && session?.supportsExtension(SessionExtension.DISPLAYS) == true) return
        if (catalog?.currentTarget != saved.display || (catalog != null && catalog.currentTarget == null) ||
            !saved.target.matches(sessionPolicy.desktop()) || !nativeSessionStore.isCurrent(saved.target.account) ||
            header.width != saved.width || header.height != saved.height
        ) {
            reconnectViewport = null
            return
        }
        if (renderer?.frameHealth?.hasDrawn() != true) return
        reconnectViewport = null
        // The laid-out view must still agree before replaying pixel-based pan offsets.
        touchController?.restoreViewportAfterLayout(saved.snapshot)
    }

    private fun cancelFirstFrameCheck() {
        firstFrameTask?.let { bindingHandler.removeCallbacks(it) }
        firstFrameTask = null
    }

    private fun armFirstFrameCheck(generation: Long) {
        cancelFirstFrameCheck()
        if (!sessionPolicy.foreground) return
        val delay = renderer?.frameHealth?.firstFrameDelay(SystemClock.elapsedRealtime()) ?: return
        firstFrameTask = Runnable {
            firstFrameTask = null
            checkFrameHealth(generation, returning = false)
        }.also { bindingHandler.postDelayed(it, delay) }
    }

    private fun checkFrameHealth(generation: Long, returning: Boolean) {
        if (!sessionPolicy.isCurrent(generation) || !sessionPolicy.foreground) return
        val current = session?.takeUnless { it.isClosed } ?: return
        val failure = renderer?.frameHealth?.failure(
            SystemClock.elapsedRealtime(), returning, current.videoRequestedAtMs, current.videoTransportInterrupted,
        ) ?: return
        app.diagnosticLog.append("renderer", "session video health: $failure")
        val message = when (failure) {
            SessionFrameHealth.Failure.NO_FIRST_FRAME -> "已连接，但未渲染首帧"
            SessionFrameHealth.Failure.STALLED -> "远程画面已停止更新"
        }
        endSession(generation, message, SessionEnd.VIDEO_STALLED)
    }

    private fun scheduleResume() {
        bindingHandler.removeCallbacks(tryResume)
        if (sessionPolicy.foreground && sessionPolicy.hasPending()) {
            // Give the managed host time to release and re-register its signaling socket.
            bindingHandler.postDelayed(tryResume, 2_500)
        }
    }

    private fun cancelBackgroundSuspend() {
        suspendTask?.let { bindingHandler.removeCallbacks(it) }
        suspendTask = null
    }

    private fun suspendBackgroundSession(generation: Long) {
        if (session != null && !sessionPolicy.foreground && sessionSettings.load().smartSuspend) {
            endSession(generation, "连接已在后台挂起", SessionEnd.BACKGROUND_SUSPEND)
        }
    }

    override fun onStop() {
        bindingForeground = false
        trackConnectionOrientation()
        sessionPolicy.foregroundChanged(false)
        bindingHandler.removeCallbacks(bindingPoll)
        bindingHandler.removeCallbacks(tryResume)
        cancelBackgroundSuspend()
        cancelFirstFrameCheck()
        touchController?.cancel()
        if (connectionPreparing) {
            finishConnectionAttempt(sessionPolicy.generation, "连接准备已取消，请点按电脑重新连接。", error = false)
        }
        backgroundSince = SystemClock.elapsedRealtime()
        val settings = sessionSettings.load()
        if (session != null) {
            app.diagnosticLog.append("lifecycle", "Activity stopped; retaining RtcSession")
            if (settings.smartSuspend) {
                val generation = sessionPolicy.generation
                suspendTask = Runnable { suspendBackgroundSession(generation) }.also {
                    bindingHandler.postDelayed(it, settings.suspendMillis)
                }
            }
        }
        super.onStop()
    }

    override fun onPause() {
        fileClipboardPanel.dismiss()
        clipboardPanel.dismiss()
        hideRemoteKeyboard()
        touchController?.cancel()
        super.onPause()
    }

    override fun onStart() {
        super.onStart()
        bindingForeground = true
        trackConnectionOrientation()
        cancelBackgroundSuspend()
        val settings = sessionSettings.load()
        // Handler uses uptime; elapsed realtime also counts time spent asleep or frozen.
        val elapsed = backgroundSince?.let { SystemClock.elapsedRealtime() - it }
        if (settings.smartSuspend && elapsed != null && elapsed >= settings.suspendMillis) {
            suspendBackgroundSession(sessionPolicy.generation)
        }
        backgroundSince = null
        sessionPolicy.foregroundChanged(true)
        if (session != null) {
            app.diagnosticLog.append("lifecycle", "Activity started; resuming retained RtcSession")
            val generation = sessionPolicy.generation
            if (elapsed != null) checkFrameHealth(generation, returning = true)
            if (sessionPolicy.isCurrent(generation)) armFirstFrameCheck(generation)
        }
        if (activeBinding != null) scheduleBindingPoll(0)
        scheduleResume()
    }

    override fun onDestroy() {
        sessionPolicy.destroy()
        reconnectViewport = null
        sessionVideoSettings = null
        bindingHandler.removeCallbacks(tryResume)
        cancelBackgroundSuspend()
        managedConnector.cancel()
        connectionPreparing = false
        releaseKeyboardInput()
        detachRemoteTrack()
        session?.close("界面已销毁，连接已断开")
        session = null
        RemoteSessionService.stop(this)
        releaseRemoteRenderer()
        probeExecutor.shutdownNow()
        bindingAttempt?.let(nativeSessionStore::abandonBinding)
        bindingHandler.removeCallbacks(bindingPoll)
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus) {
            touchController?.cancel()
            releaseKeyboardInput()
        } else if (remoteModeActive && keyboardVisible) {
            getSystemService(InputMethodManager::class.java).restartInput(remoteTouchLayer)
        }
    }

    private fun detachRemoteTrack() {
        // RtcSession may already have disposed the track on a transport failure.
        remoteVideoSink?.let { sink -> runCatching { remoteTrack?.removeSink(sink) } }
        remoteTrack = null
        remoteVideoSink = null
    }

    private fun showStatus(message: String, error: Boolean = false) {
        statusView.setTextColor(if (error) Color.rgb(255, 130, 130) else Color.WHITE)
        statusView.text = message
    }

    private fun postUi(action: () -> Unit) {
        runOnUiThread { if (!isDestroyed) action() }
    }

    private fun postSessionUi(generation: Long, action: () -> Unit) = postUi {
        if (sessionPolicy.isCurrent(generation)) action()
    }

    private fun trackConnectionOrientation() {
        connectionOrientation.watch(this,
            bindingForeground && !remoteModeActive && controls.orientation == RemoteOrientation.AT_CONNECT)
    }

    private fun enterRemoteMode() {
        remoteModeActive = true
        trackConnectionOrientation()
        remoteCursor.visibility = View.INVISIBLE
        touchController?.resetViewport()
        setRemoteMenuExpanded(false)
        requestedOrientation = connectionOrientation.requested(controls.orientation)
        controlPanel.visibility = View.GONE
        remoteTouchLayer.isFocusableInTouchMode = true
        remoteTouchLayer.requestFocus()
        remoteToolbar.visibility = View.VISIBLE
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowCompat.getInsetsController(window, window.decorView).apply {
            systemBarsBehavior =
                WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun leaveRemoteMode() {
        clipboardPanel.dismiss()
        hideRemoteKeyboard()
        remoteModeActive = false
        trackConnectionOrientation()
        remoteTouchLayer.clearFocus()
        remoteTouchLayer.isFocusable = false
        remoteCursor.visibility = View.GONE
        touchController?.resetViewport()
        setRemoteMenuExpanded(false)
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
        remoteToolbar.visibility = View.GONE
        performanceStatsView.visibility = View.GONE
        controlPanel.visibility = View.VISIBLE
        WindowCompat.getInsetsController(window, window.decorView)
            .show(WindowInsetsCompat.Type.systemBars())
        WindowCompat.setDecorFitsSystemWindows(window, true)
    }

    private fun canMirrorText(): Boolean = controls.mirroredText && !keyboardController.shortcutHeld() &&
        session?.supportsExtension(SessionExtension.TEXT_EDITS) == true

    private fun renderTextMirror(text: String?) {
        textMirrorPreview.text = text?.ifEmpty { "文字镜像（清空后仍可继续退格）" }.orEmpty()
        textMirrorPreview.visibility = if (text != null && keyboardVisible) View.VISIBLE else View.GONE
        if (::remoteViewport.isInitialized) reserveKeyboardSpace()
    }

    private fun sendOutsideTextMirror(event: RemoteInputEvent): Boolean {
        if (event.type != RemoteInputType.MOUSE_MOVE && event.type != RemoteInputType.MOUSE_MOVE_RELATIVE) {
            remoteTouchLayer.breakTextMirror()
        }
        return session?.sendInput(event) == true
    }

    private fun sendRemoteKey(event: KeyEvent): Boolean {
        if (!remoteModeActive) return false
        val handled = when (event.action) {
            KeyEvent.ACTION_DOWN -> keyboardController.keyDown(event.keyCode, event.repeatCount)
            KeyEvent.ACTION_UP -> keyboardController.keyUp(event.keyCode)
            else -> false
        }
        if (handled) {
            if (keyboardController.shortcutHeld()) renderTextMirror(null)
            else if (canMirrorText() && textMirrorPreview.visibility != View.VISIBLE) renderTextMirror("")
            renderModifierButtons()
        }
        return handled
    }

    private fun showRemoteKeyboard() {
        if (!remoteModeActive || session == null) return
        closeKeyPanel()
        remoteTouchLayer.requestFocus()
        remoteTouchLayer.post {
            if (remoteModeActive && !keyPanels.active && remoteTouchLayer.hasWindowFocus()) {
                getSystemService(InputMethodManager::class.java)
                    .apply {
                        restartInput(remoteTouchLayer)
                        showSoftInput(remoteTouchLayer, InputMethodManager.SHOW_IMPLICIT)
                    }
            }
        }
    }

    private fun hideRemoteKeyboard() {
        if (!::remoteTouchLayer.isInitialized) return
        closeKeyPanel()
        releaseKeyboardInput()
        getSystemService(InputMethodManager::class.java)
            .hideSoftInputFromWindow(remoteTouchLayer.windowToken, 0)
        keyboardVisible = false
        if (::keyboardBar.isInitialized) keyboardBar.visibility = View.GONE
        if (::keyboardButton.isInitialized) keyboardButton.text = "键盘"
        if (::remoteViewport.isInitialized) reserveKeyboardSpace()
    }

    private fun releaseKeyboardInput() {
        keyboardController.releaseAll()
        if (::remoteTouchLayer.isInitialized) remoteTouchLayer.discardComposition()
        renderModifierButtons()
    }

    private fun renderModifierButtons() {
        modifierButtons.forEach { (key, button) ->
            button.setTextColor(if (keyboardController.isPressed(key)) Color.rgb(73, 220, 175) else Color.WHITE)
            button.isSelected = keyboardController.isPressed(key)
        }
    }

    private fun createKeyboardBar(): HorizontalScrollView {
        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun addKey(label: String, keyCode: Int, modifier: Boolean = false) {
            val button = secondaryButton(label).apply {
                isFocusable = false
                minHeight = 0
                minimumHeight = 0
                setOnClickListener {
                    remoteTouchLayer.finishComposition()
                    if (modifier) {
                        if (keyboardController.isPressed(keyCode)) keyboardController.keyUp(keyCode)
                        else keyboardController.keyDown(keyCode)
                    } else {
                        keyboardController.tap(keyCode)
                    }
                    if (keyboardController.shortcutHeld()) renderTextMirror(null)
                    else if (canMirrorText() && textMirrorPreview.visibility != View.VISIBLE) renderTextMirror("")
                    renderModifierButtons()
                }
            }
            if (modifier) modifierButtons[keyCode] = button
            row.addView(button, LinearLayout.LayoutParams(dp(64), dp(48)))
        }
        row.addView(secondaryButton("收起").apply {
            isFocusable = false
            minHeight = 0
            minimumHeight = 0
            setOnClickListener { hideRemoteKeyboard() }
        }, LinearLayout.LayoutParams(dp(64), dp(48)))
        addKey("Esc", KeyEvent.KEYCODE_ESCAPE)
        addKey("Tab", KeyEvent.KEYCODE_TAB)
        addKey("Ctrl", KeyEvent.KEYCODE_CTRL_LEFT, modifier = true)
        addKey("Alt", KeyEvent.KEYCODE_ALT_LEFT, modifier = true)
        addKey("Shift", KeyEvent.KEYCODE_SHIFT_LEFT, modifier = true)
        addKey("Win", KeyEvent.KEYCODE_META_LEFT, modifier = true)
        addKey("←", KeyEvent.KEYCODE_DPAD_LEFT)
        addKey("↑", KeyEvent.KEYCODE_DPAD_UP)
        addKey("↓", KeyEvent.KEYCODE_DPAD_DOWN)
        addKey("→", KeyEvent.KEYCODE_DPAD_RIGHT)
        addKey("退格", KeyEvent.KEYCODE_DEL)
        addKey("Del", KeyEvent.KEYCODE_FORWARD_DEL)
        addKey("Enter", KeyEvent.KEYCODE_ENTER)
        for (index in 0..11) addKey("F${index + 1}", KeyEvent.KEYCODE_F1 + index)
        return HorizontalScrollView(this).apply {
            isFocusable = false
            visibility = View.GONE
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.rgb(8, 11, 16))
            addView(row)
        }
    }

    private fun primaryButton(label: String): Button = Button(this).apply {
        text = label
        textSize = 15f
        isAllCaps = false
        setTextColor(Color.rgb(6, 16, 13))
        backgroundTintList = ColorStateList.valueOf(Color.rgb(73, 220, 175))
        minHeight = dp(52)
    }

    private fun secondaryButton(label: String): Button = Button(this).apply {
        text = label
        textSize = 15f
        isAllCaps = false
        setTextColor(Color.rgb(225, 233, 240))
        backgroundTintList = ColorStateList.valueOf(Color.rgb(37, 46, 57))
        minHeight = dp(52)
    }

    private fun circularIconButton(label: String, description: String): Button = Button(this).apply {
        text = label
        textSize = 28f
        isAllCaps = false
        contentDescription = description
        setTextColor(Color.WHITE)
        backgroundTintList = null
        background = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(Color.argb(230, 28, 34, 43))
            setStroke(dp(1), Color.rgb(78, 89, 104))
        }
        minWidth = 0
        minHeight = 0
        minimumWidth = 0
        minimumHeight = 0
        setPadding(0, 0, 0, 0)
    }

    private fun editText(hintText: String, type: Int): EditText = EditText(this).apply {
        hint = hintText
        inputType = type
        setTextColor(Color.WHITE)
        setHintTextColor(Color.rgb(145, 154, 170))
        backgroundTintList = null
        background = StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), inputBackground(Color.rgb(73, 220, 175)))
            addState(intArrayOf(), inputBackground(Color.rgb(78, 89, 104)))
        }
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(12), 0, dp(12), 0)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            textCursorDrawable = ColorDrawable(Color.WHITE)
        }
    }

    private fun inputBackground(strokeColor: Int): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(8).toFloat()
        setColor(Color.rgb(28, 34, 43))
        setStroke(dp(1), strokeColor)
    }

    private fun textView(size: Float, color: Int): TextView = TextView(this).apply {
        textSize = size
        setTextColor(color)
    }

    private fun settingColumn(label: String, control: View): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(textView(12f, Color.rgb(145, 154, 170)).apply { text = label })
        addView(control, LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            dp(52),
        ).apply { topMargin = dp(4) })
    }

    private fun weightedColumn(start: Int = 0): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginStart = dp(start)
        }

    private fun buildNetworkChoices(): LinearLayout {
        fun choice(label: String, saved: Boolean, save: (Boolean) -> Unit) = CheckBox(this).apply {
            text = label
            isChecked = saved
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked -> save(checked) }
        }
        weakNetworkCheck = choice("弱网优先", videoSettingsStore.weakNetwork) {
            videoSettingsStore.weakNetwork = it
        }
        dynamicResolutionCheck = choice("动态分辨率（AV1）", videoSettingsStore.dynamicResolution) {
            videoSettingsStore.dynamicResolution = it
        }
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(weakNetworkCheck, weightedColumn())
            addView(dynamicResolutionCheck, weightedColumn(start = 8))
        }
    }

    private fun renderRateControl() {
        val fixedQuality = selectedRateControl == VideoRateControl.FIXED_QUALITY
        rateControlButton.text = if (fixedQuality) "固定质量" else "CBR"
        qualityInput.isEnabled = fixedQuality
        qualityInput.alpha = if (fixedQuality) 1f else 0.45f
        for (choice in listOf(weakNetworkCheck, dynamicResolutionCheck)) {
            choice.isEnabled = !fixedQuality
            choice.alpha = if (fixedQuality) 0.45f else 1f
        }
    }

    private fun setPerformanceStatsVisible(visible: Boolean) {
        showPerformanceStats = visible
        remoteToolbar.setActionLabel(performanceButton, if (visible) "隐藏性能" else "性能", active = visible)
        performanceStatsView.visibility = if (visible) View.VISIBLE else View.GONE
        if (visible) remoteToolbar.bringToFront()
        if (!visible) renderPerformanceStats(RtcPerformanceStats())
        session?.setPerformanceStatsEnabled(visible)
    }

    private fun sendDisplayRequest(op: Int, a: Int = 0, b: Int = 0) {
        touchController?.cancel()
        if (session?.requestDisplay(op, a, b) != true) {
            showStatus("屏幕操作不可用或正在切换")
        } else {
            showStatus("正在处理屏幕请求…")
        }
    }

    private fun showDisplayPicker() {
        val active = session ?: return
        val catalog = active.displayCatalog() ?: return
        hideRemoteKeyboard()
        val labels = mutableListOf<String>()
        val handlers = mutableListOf<() -> Unit>()
        fun item(label: String, action: () -> Unit) {
            labels.add(label)
            handlers.add(action)
        }
        if (!catalog.locked) {
            catalog.targets.forEachIndexed { index, target ->
                val name = if (target.virtual) "虚拟屏" else "实体屏 ${index + 1}"
                val current = if (catalog.active == target.id) "（当前）" else ""
                item("$name · ${target.mode.width}×${target.mode.height}$current") {
                    if (catalog.active != target.id) sendDisplayRequest(SessionDisplayCodec.SELECT, target.id)
                }
            }
            if (catalog.canOpenVirtual && catalog.targets.none { it.virtual }) {
                item("请求虚拟屏") { sendDisplayRequest(SessionDisplayCodec.OPEN_VIRTUAL) }
            }
            if (catalog.modes.isNotEmpty()) {
                item("虚拟屏分辨率") {
                    displayPicker = AlertDialog.Builder(this).setTitle("虚拟屏分辨率")
                        .setItems(catalog.modes.map { "${it.width}×${it.height}" }.toTypedArray()) { _, index ->
                            if (session === active) {
                                val mode = catalog.modes[index]
                                sendDisplayRequest(SessionDisplayCodec.RESIZE_VIRTUAL, mode.width, mode.height)
                            }
                        }.setNegativeButton("关闭", null).show()
                }
            }
            val prefs = getPreferences(MODE_PRIVATE)
            val autoOpen = prefs.getBoolean("auto_virtual_display", false)
            if (catalog.canOpenVirtual || autoOpen) {
                item(if (autoOpen) "关闭自动请求虚拟屏" else "连接后自动请求虚拟屏") {
                    prefs.edit().putBoolean("auto_virtual_display", !autoOpen).apply()
                }
            }
            item("刷新清单") {
                if (!active.requestDisplay(SessionDisplayCodec.LIST)) showStatus("无法刷新屏幕清单")
            }
        }
        val dialog = AlertDialog.Builder(this).setTitle("远程屏幕").setNegativeButton("关闭", null)
        if (catalog.locked) dialog.setMessage("主机已固定目标，不能在会话内切换屏幕。")
        else dialog.setItems(labels.toTypedArray()) { _, index -> if (session === active) handlers[index]() }
        displayPicker = dialog.show()
    }

    private fun Button.withIcon(icon: ToolbarIcon) = RemoteToolbar.Action(this, icon)

    private fun action(label: String, run: () -> Unit): Button = secondaryButton(label).apply {
        isFocusable = false
        setOnClickListener {
            remoteToolbar.collapseAfterAction()
            run()
        }
    }

    private fun touchModeAction() = if (controls.direct) "改用触控板" else "改用直触"

    private fun editControls() = showControlSettings(this, controls, ::updateControls)

    private fun updateControls(value: RemoteControlSettings) {
        val textModeChanged = controls.mirroredText != value.mirroredText
        controls = value
        controls.save(this)
        trackConnectionOrientation()
        if (textModeChanged) {
            remoteTouchLayer.discardComposition()
            if (keyboardVisible) {
                getSystemService(InputMethodManager::class.java).restartInput(remoteTouchLayer)
                if (canMirrorText()) renderTextMirror("")
            }
        }
        remoteToolbar.setActionLabel(touchModeButton, touchModeAction(), active = controls.direct)
        touchController?.applyControls()
        updateCursorSize()
        renderRemoteCursor()
        if (remoteModeActive) requestedOrientation = connectionOrientation.requested(controls.orientation)
    }

    private fun RemoteTouchController.applyControls() {
        setDirectInput(controls.direct, freePan = controls.freePan)
        configureGestures(controls.scrollStep, controls.classicTrackpad)
    }

    private fun updateCursorSize() {
        remoteCursor.pivotX = dp(3).toFloat()
        remoteCursor.pivotY = dp(2).toFloat()
        remoteCursor.scaleX = controls.cursorPercent / 100f
        remoteCursor.scaleY = remoteCursor.scaleX
    }

    private fun setRemoteMenuExpanded(expanded: Boolean) {
        remoteToolbar.setExpanded(expanded)
        remoteMenuButton.text = if (expanded) "×" else "⋮"
        remoteMenuButton.contentDescription = if (expanded) "收起远程操作" else "展开远程操作"
        closeOverlay.isEnabled = expanded || keyPanels.active
    }

    private fun openKeyPanel(shortcuts: Boolean) {
        if (!remoteModeActive || session == null) return
        hideRemoteKeyboard()
        if (shortcuts) keyPanels.showShortcuts() else keyPanels.showKeyboard()
        closeOverlay.isEnabled = true
        reserveKeyboardSpace()
    }

    private fun closeKeyPanel() {
        if (!::keyPanels.isInitialized || !keyPanels.active) return
        keyPanels.hidePanels()
        closeOverlay.isEnabled = remoteToolbar.isExpanded
        reserveKeyboardSpace()
    }

    private fun reserveKeyboardSpace() {
        val height = when {
            keyboardVisible -> dp(if (textMirrorPreview.visibility == View.VISIBLE) 80 else 48)
            keyPanels.active -> keyPanels.height
            else -> 0
        }
        val layout = remoteViewport.layoutParams as FrameLayout.LayoutParams
        if (layout.bottomMargin == height) return
        layout.bottomMargin = height
        remoteViewport.layoutParams = layout
        for (overlay in listOf(remoteToolbar, performanceStatsView)) {
            val params = overlay.layoutParams as FrameLayout.LayoutParams
            params.bottomMargin = height + dp(12)
            overlay.layoutParams = params
        }
    }

    private fun renderPerformanceStats(stats: RtcPerformanceStats) {
        if (!showPerformanceStats) {
            performanceStatsView.render(stats)
            return
        }
        val orientation = when (resources.configuration.orientation) {
            Configuration.ORIENTATION_PORTRAIT -> "竖屏"
            Configuration.ORIENTATION_LANDSCAPE -> "横屏"
            else -> null
        }
        val desktop = session?.displayCatalog()?.let { catalog ->
            catalog.targets.firstOrNull { it.id == catalog.active }?.mode
        }
        performanceStatsView.render(stats, RemoteStatsView.Details(
            desktopSize = desktop?.let { it.width to it.height },
            videoSize = streamHeader?.let { it.width to it.height },
            viewport = touchController?.snapshotViewport(),
            orientation = orientation,
            pointer = touchController?.snapshotPointer(),
        ))
    }

    private fun cursorMode() = when {
        !controls.showVirtualCursor -> RemotePointer.Mode.HOST_ONLY
        controls.virtualCursorFollowsSystem -> RemotePointer.Mode.FOLLOW_HOST
        else -> RemotePointer.Mode.TOUCH
    }

    private fun renderRemoteCursor() {
        if (!remoteModeActive) return
        val point = remotePointer.drawnPoint(cursorMode(), SystemClock.elapsedRealtime())
        var visible = false
        if (point != null) touchController?.projectPointer(point.x, point.y) { x, y ->
            remoteCursor.translationX = x - dp(3)
            remoteCursor.translationY = y - dp(2)
            visible = true
        }
        val visibility = if (visible) View.VISIBLE else View.INVISIBLE
        if (remoteCursor.visibility != visibility) remoteCursor.visibility = visibility
    }

    private fun matchWrap(top: Int = 0): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        LinearLayout.LayoutParams.MATCH_PARENT,
        LinearLayout.LayoutParams.WRAP_CONTENT,
    ).apply { topMargin = dp(top) }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

}
