# Opus 系统声音传输

## 使用与升级

Host 与客户端均须支持 Opus。DD、GDI 硬编和 x264 三种主机均包含系统声音采集。
Windows、Web 和 Android 默认无声。每次新连接须明确选择声音，保存码率本身不会自动收音。
主机需使用 `--enable-system-audio` 或在 `--settings` 中授权。未协商到兼容音轨时仍可继续静音连接。
新的 Host 仍接受不提供音轨的旧客户端；旧 Host 不保证能接受新客户端提供的音轨，应一并升级。
无需修改信令服务器或控制协议 v12，也不需要新端口或 TURN。直连和账号/WSS 邀请均复用现有 SDP/ICE 通道。

- 采集主机默认输出设备正在播放的系统声音，不采集麦克风；不支持客户端向主机发送语音。
- WASAPI 共享模式负责转成 48 kHz float PCM 双声道，Opus 每包 20 ms（每声道 960 样本）。
- 编码目标由客户端协商，默认 96 kbps，可设 6–510 kbps；约束 VBR、complexity 5。最大 Opus 负载 1275 字节，RTP 时钟固定 48 kHz。
  码率指 Opus 负载平均目标，不包含 RTP/SRTP/UDP 开销，也不代表每个瞬时包都等于该码率。
- 通过 WebRTC RTP/SRTP 发送，不挤占可靠控制或文件传输 DataChannel，也不经过视频帧队列或视频 RTP pacer。
- 浏览器与 Android 使用各自 libwebrtc 原生 Opus 解码、抖动缓冲和播放。
- Windows 使用 libopus 解码与 WASAPI 输出；独立工作线程、约 40 ms 启播缓冲、最多 6 包队列；
  乱序重排、重复/迟到丢弃、RTP 时间戳回绕处理、短丢包 PLC，突发积压丢弃旧包，避免无限延迟。
- 声卡不可用或失效时每秒重试，音频故障不结束视频会话。关闭会话停止并回收音频线程和设备。

## 客户端设置与协商

- Windows 启动器（账号连接和 IP 直连共用）：填写 **Opus kbps**。独立于视频码率及 CBR/固定质量选项；保存到本机设置。
  旧版设置自动迁移，保留全部视频参数，音频默认 96 kbps；新格式带校验和及原子替换，非法值不会覆盖上一次设置。
- Windows 命令行：使用 `--audio-bitrate 32`（单位 kbps，默认 96）。
- 网页：邀请连接和设备列表均提供 **Opus kbps**；参数也传入弹出的远程窗口。
- Android：勾选“本次接收电脑声音”后显示 **Opus kbps**。码率随视频参数保存；勾选只对本次连接及其重连生效。

客户端在创建 SDP offer 时，把所选值转换为 bps，写到实际 Opus payload 的 `maxaveragebitrate`（不假定固定 RTP payload ID）。
Host 按 RFC 7587 范围 6000–510000 bps 校验，以该值创建 Opus 编码器（包括声卡失效后重建），
并在 SDP answer 中返回采用的值。Windows/Android 日志和网页回调可看到协商结果。
不传该参数的旧 Opus 客户端仍使用 96 kbps。畸形、溢出、越界或重复的码率参数不会按高码率放行。
不修改控制消息布局、视频 SDP、剪贴板协议或信令服务器。
**码率在连接建立时协商；修改后需要重新连接，不是会话中热更新。**
需要将 Host 更新到此版本，否则旧 Host 仍可能固定编码为 96 kbps，不支持本次码率协商。

## 音量、权限与限制

主机和客户端均需有可用的默认输出设备，并取消静音。WASAPI 回环受主机系统/应用音量影响。
远程运行客户端与 Host 在同一声音设备上可能产生回环，不建议这种方式做人工试听。
浏览器若因自动播放策略阻止声音，会显示提示；点击画面或按键后重试。页面关闭/断开后释放音轨。
Android 不请求录音权限，只添加 RECV_ONLY 音轨。
当前没有单独音量/静音按钮，使用系统或浏览器音量控制。
设备失效会重新打开默认设备；仅切换默认设备而旧设备仍然可用时，请重新连接以切换音频设备。
受保护内容、不同 Windows 会话/音频设备上的声音不保证能被回环采集。

## 构建与验证

运行包不包含源码和构建材料；下文的源码、测试及 third_party 路径均指开发仓库，而不是运行包。必需许可证仍随运行包分发。

Opus 1.5.2 以静态库链接，不需要额外 Opus DLL。源码来源和归档 SHA256 记录在 third_party/opus-SOURCE.md，许可在 third_party/opus-1.5.2/COPYING。

~~~powershell
cmd /c build.cmd Release
ctest --test-dir build-local -C Release --output-on-failure
cd web-client
npm test
npm run build
cd ../android-client
cmd /c "gradlew.bat --offline :app:assembleDebug :app:testDebugUnitTest"
~~~

新增 opus_audio 测试编解码/带宽、PLC、非法输入，以及抖动队列的丢包/乱序/重复/回绕/上限/不连续恢复。
新增 opus_transport 测试实际 TLS-PSK 直连协商和 WebRTC SRTP 音频负载，在 6/32/96/192/510 kbps 五档分别验证请求、回答、编码及传输，并验证 48 kHz 时钟递增、回绕与关闭。
码率测试覆盖 SDP 参数解析、旧客户端默认、越界/溢出/重复参数、不同档位实际编码数据量差异、Windows 设置 v1 迁移、三端 UI/保存/SDP 参数路径。
原有视频/控制/剪贴板回归继续验证无音轨的连接。
新增浏览器测试覆盖播放、自动播放阻止后的用户手势重试、关闭清理和延迟 Promise 拒绝。
新增 windows_audio_smoke 在真实默认声卡上执行低音量正弦播放 -> WASAPI 回环 -> Opus 编解码；
没有设备或设备已静音时以 77 明确跳过，不改变用户音量。

本次 Release 构建成功：原生 22 项通过、1 项静音声卡测试跳过（无失败）；网页 41 项测试及生产构建通过；Android Debug 构建和 55 项单元测试通过。

本机运行环境的默认输出设备已静音，因此实际非静音声卡回环测试跳过；
仍需在目标主机/Windows 客户端、真实浏览器和 Android 设备上验收试听、长时间音画同步与设备切换。
未部署到远程 Host 或网站，也没有替换正在运行的旧进程。
