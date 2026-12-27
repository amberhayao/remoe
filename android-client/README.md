# Remoe Android

原生 Kotlin Android 客户端工程。阶段 A 提供 libwebrtc codec、MediaCodec 和 EGL/GPU
能力探针。启动 Debug APK 后会自动执行检测；顶部 `RESULT` 应在支持 AV1 的设备上显示 `PASS`。

libwebrtc 固定版本、校验值、revision 与许可证记录见
`third_party/webrtc-sdk-android/README.md`。

## 阶段 A 真机结果

2026-08-28 在 HONOR AAP-AN00（Android 16 / API 36）上验证通过：

```text
RESULT: PASS — low-latency AV1 decoder 已初始化 (c2.qti.av1.decoder.low_latency)
EGL vendor: Qualcomm
EGL renderer: Adreno (TM) 840
```

探针使用 `DefaultVideoDecoderFactory` 显示实际协商 codec/fmtp 列表，并通过一个仅接受
`.low_latency` MediaCodec 的 `HardwareVideoDecoderFactory` 执行 AV1 `initDecode(1920×1080)`。
这样既验证了所选 AAR 编译时包含 AV1，也验证了目标设备上的 libwebrtc → MediaCodec
低延迟硬件解码路径能够创建和初始化。

## 阶段 B protocol v11

`app/src/main/java/top/ozaoza/remoe/protocol/` 使用显式 little-endian 编解码全部 protocol v11
控制消息，包括有状态的 WRMS 分片/合并 frame buffer。JVM 测试使用来自现有 Web/C++ 布局的
硬编码 golden bytes，并覆盖错误 magic/version/header size、保留位、截断、超长和非法 UTF-8。

```powershell
.\gradlew.bat testDebugUnitTest
```

## 阶段 C 开发连接页

启动 APK 后可点“我的电脑”下的“使用临时邀请”，粘贴 Host 输出的完整临时邀请链接，建立 STUN-only WebRTC 会话。Android 作为 offerer 创建
recv-only AV1/H.264 transceiver 和可靠有序的 `remoe-control` DataChannel，完成 WRMS
ready/ack、ClientConfig、StreamHeader、StreamReady 后把远端 VideoTrack 连接到
基于 EGL 的 `TextureView` 渲染器。目标 HONOR 设备的 `SurfaceViewRenderer` 能收到并解码视频帧，
但系统合成结果为黑屏；`TextureView` 路径已真机验证，并按视频宽高比完整显示、避免裁掉任务栏。

用户打开远程画面的“性能”面板时，每秒采集 inbound RTP stats，并把脱敏诊断写入应用私有目录的
`files/diagnostics/latest.log`。日志只记录候选类型和传输协议，不记录 IP、端口、SDP、ICE
candidate、invite session 或其他 token；面板关闭后停止 stats 轮询以减少功耗。后台策略见下文“会话与输入”。

个人热点场景需要启用 libwebrtc 的 any-address candidate gathering，使未被 Android
`ConnectivityManager` 枚举的 tethering 接口也能形成 peer-reflexive ICE 路径。未启用时双方
可以交换 candidate 和 STUN 检查，但无法选出成功的 candidate pair。

2026-08-28 在 HONOR AAP-AN00 与连接其个人热点的 Windows Host 上完成真实闭环：ICE 进入
`COMPLETED`，DataChannel ready/ack 成功，`c2.qti.av1.decoder` 解码 2880×1800 AV1 VideoTrack。
按开发指令在约 6 分钟时主动结束长稳测试；结束前累计接收约 398 MB、333572 个 RTP 包，网络
丢包为 0，解码 9418 帧、丢弃 31 帧。设计文档要求的完整 10 分钟长稳验收仍留待阶段 H 补跑。

## 阶段 D 网页二维码绑定

服务端使用 SQLite 持久化两分钟绑定状态机；二维码 token 与 Android 独立生成的 client secret
都只保存 SHA-256。`claim` 通过数据库条件更新完成原子竞争，网页在显示设备名称、型号和短核对码
后才能批准或拒绝。服务端测试覆盖过期、并发抢扫、拒绝和二维码重复使用。

已登录网页的“绑定 Android 手机”面板可生成二维码并轮询 claim。Android 使用 CameraX 和随 APK
打包的 ML Kit QR 模型扫码，不依赖 Google Play Services 下载；相机只在扫码 Activity 位于前台时
运行，识别成功立即关闭。绑定状态轮询也只在主 Activity 前台、且状态未结束时运行。

绑定地址只接受可信的 HTTPS 站点。请先核对二维码中的地址；注册验证成功后，才保存该站点与加密刷新令牌。
设备登录、主机列表、连接和注销沿用签发站点。托管邀请要求 WSS 同主机和端口；账号请求不跟随重定向。
无法确认来源的旧版令牌不迁移，需重新登录。退出、重新登录或换站会使旧账号的恢复和接管操作失效。

网页批准后，阶段 E 会继续登记本机 Android Keystore 设备密钥并建立 native session。

## 阶段 E 本地实现

Android 使用系统 Android Keystore 生成 P-256/ES256 设备密钥，私钥不可导出。登记 ceremony 只能
由已批准绑定的 client secret 领取；App 对包含 challenge、binding ID、device ID 和公钥的版本化消息
签名，服务端验证后在同一 SQLite 事务中保存设备公钥、native refresh session 并完成绑定。一个
网页账号可以关联多台 Android 设备，每台设备使用不同密钥。

refresh token 使用 Android Keystore 中的 AES-256-GCM key 加密后保存，access token 仅驻留内存；
应用重启时用 refresh token 换取新的短期 access token。refresh token 丢失时可用本机设备密钥
签名 challenge 重新登录；卸载或清除 App 数据会删除密钥，因此必须重新扫码绑定。

该流程不依赖 Credential Manager、Google Password Manager、Digital Asset Links 或 Google Play。
生产服务部署和 HONOR 真机扫码绑定、本机密钥登录验收均已完成。

## 阶段 F 本地实现

登录成功后，Android 使用内存中的短期 access token 获取账号 Host 列表并显示在线状态；点击在线
Host 会通过受认证接口领取一次性 WSS invite，再复用阶段 C 的 WebRTC VideoTrack 连接。access token
临近过期时才使用加密 refresh token 续期，不做后台定时刷新；注销会撤销服务端 refresh session 并
清除本地密文。当前保留手动 invite 输入作为开发诊断入口。

本阶段的 API、单测、lint 与 APK 构建已通过；真实账号 Host 列表、一次性 invite 和正式 WebRTC
连接已在 HONOR 真机验收。

## 阶段 G：触摸控制

新安装默认直触，已有选择会保留。轻点定位，长按 480 毫秒后松开右击，长按再移动拖拽。
单指滑动平移画面，双指同向滚动远端内容，捏合在 35%–1200% 范围缩放。菜单里的“适应窗口”
只复位本地视口，不移动远端指针。“旋转画面”切换横竖屏，不改变电脑端分辨率。

在“手势与画面”设置直触或触控板、滚轮速度、指针大小和画面方向。默认按连接时的握持方向锁定；
可切回自动旋转或指定横屏、竖屏。已保存的选择优先。
触控板模式可选长按后移动拖拽或经典双击拖拽。长按模式下，双指静止后再滑动可在放大时滚轮滚动。
切换输入模式会取消当前手势。操作栏可拖动和排序；点按性能面板可选指标和字号，拖动可改变位置。

“键盘”打开系统输入法；“屏幕键盘”和“快捷键”提供不依赖手机输入法的远程按键，
在窗口失焦、断开或收起面板时释放按键。

断开、窗口失焦和 `ACTION_CANCEL` 会释放尚未抬起的远端左键，离开远程模式会重置视口。坐标、
相对移动、点击、双击拖拽、双指右击、双指滚轮、缩放锚点、平移约束和取消释放均有 JVM 单元
测试；新的触控板指针交互等待用户真机验收。

“剪贴板”可手动发送手机文本，或将电脑推送的最近文本复制到手机。不自动读写手机系统剪贴板。
历史默认关闭，开启后仅保留本次连接随后收到的最多 20 条、合计 2 MiB 文本。断开或关闭历史即清空。
这与电脑端记录的历史不同。电脑端启用后，手机可在“剪贴板”中主动读取或关闭电脑历史。

- 连接设置可以选择自动、优先 AV1/H.265/H.264，或使用原版协商。以设备实际支持和对端回答为准。
- “弱网优先”和“动态分辨率（AV1）”各自默认关闭，限 CBR。后者调整编码尺寸，不改变桌面分辨率。
- “屏幕”只在主机支持时可用。自动选屏的 DD 主机可切换目标；已授权管理的虚拟屏可选用主机列出的模式。
- 电脑声音与[单文件收发](../docs/file-clipboard.md)分别按次勾选，自动恢复不沿用这两项。
- 状态面板可增选编码、解码耗时、尺寸、视口和指针详情；没有有效数据时显示“—”。
手机端拒绝发送标记为敏感的剪贴内容；旧 Host 发来的纯文本没有隐私标记，不能据此判断文本是否私密。

### 会话与输入

切后台立即释放触摸和按键。默认保留连接 45 秒，超时挂起；可设为 5–600 秒或持续连接。
在时限内回到前台会沿用仍有效的连接。前台服务不保证系统不会冻结进程。普通信令中断不会
单独终止已建立的 WebRTC 连接，明确接管、撤销则停止。

服务端支持按连接代次恢复时，只有已建立的托管连接会在前台尝试一次安全恢复。可单独关闭
意外断线恢复。旧服务器和临时邀请需手动重新连接。手动连接只有在服务器允许且用户再次确认
后才接管指定会话；自动恢复从不调用接管或普通连接接口。

连接前的视频设置与 Web 端一致，支持 1–240 FPS、1–1000 Mbps 网络目标、10%–100% 编码缩放，
以及 CBR / 固定质量码控；固定质量范围为 1–51，数值越小画质越高。远程画面可切换性能浮层，
显示解码 FPS、接收码率、实际网速、本周期丢帧事件和协商后的主机编码耗时（无样本为 —）。远程画面默认只保留右上角圆形“更多”入口，
性能、断开及后续远程操作统一放入其展开面板。App 会在参数通过校验并发起连接时保存这组视频
参数，下次启动自动恢复；invite 和连接令牌不会写入该设置。指标计算有 JVM 单元测试，真机显示
等待用户验收。

## 实时键盘输入

远程画面打开右上角“更多”→“键盘”即可调起手机输入法，无需切换到另一个键盘。
“更多”→“手势与画面”中，“键盘使用中文镜像差分”默认开启；协商成功时会显示最近输入的
本地镜像，并向 Windows 当前焦点控件发送退格与新后缀以同步组字、提交和替换。镜像清空后仍可继续退格。
关闭该选项，或主机仅支持原版 TEXT 时，回到批次提交：组字和候选留在手机，仅把确认的文本发给 Windows。
键盘上方的横向工具条提供 Esc、Tab、Ctrl、Alt、Shift、Win、方向键、退格、Del、Enter
 和 F1–F12；修饰键点按后保持，再次点按释放，例如 Ctrl → c 可复制，Ctrl → v 可粘贴。

外接物理键盘直接映射 Windows scan code，保留左右修饰键、方向键与数字小键盘的区别，并支持
长按重复。Android 系统返回键仍用于收起本地键盘，远端 Escape 使用工具条的 Esc 或物理 Esc。
收起键盘、窗口失焦、切后台及断开连接时释放远端按键，并清空本地组合和镜像，不回删已输入的文字。

镜像使用单独协商的 `RTXE`，一次最多 16 KiB UTF-8 正文和 4096 次退格；镜像预览保留最近约 2048 个 UTF-16 单元，
不会切断字符簇。镜像不是对远端控件的文本读取；控件若有特殊退格行为，可切回原版批次提交。
批次模式仍使用 protocol v11 的 `TEXT` 和现有 `ClientConfig.flags` bit 4；没有实现原版 TEXT 的更早 Host
仍不兼容该文本能力。两模式均不依赖剪贴板，旧 Web/Windows 客户端不受影响。厂商输入法和真实 Windows
控件的端到端体验仍需真机验收。

## 自行管理 Release 签名

项目不使用 Google Play / Play App Signing。Release APK 必须始终使用同一枚自行保管的密钥；密钥
丢失后，已安装用户无法升级到新版本。运行以下脚本交互式创建密钥，密码只在 `keytool` 中输入：

```powershell
.\create-release-keystore.ps1
```

`private/` 与常见 keystore 后缀已被 Git 忽略；仍应在密码管理器保存密码，并把 keystore 加密备份
到至少两个独立位置。Release 签名只用于 APK 安装与升级身份，不参与 Android 设备密钥协议。

Release 构建只从进程环境读取签名配置：

```powershell
$env:REMOE_RELEASE_STORE_FILE = 'C:\secure\remoe-release.p12'
$env:REMOE_RELEASE_STORE_PASSWORD = '<from password manager>'
$env:REMOE_RELEASE_KEY_ALIAS = 'remoe-release'
$env:REMOE_RELEASE_KEY_PASSWORD = '<from password manager>'
.\gradlew.bat assembleRelease
```

缺少任一变量时，Release 构建会直接失败，不会悄悄生成未签名 APK。

## 本机命令

```powershell
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
.\gradlew.bat assembleDebug
.\gradlew.bat installDebug
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" shell am start -n top.ozaoza.remoe/.MainActivity
```

建议直接用 Android Studio 打开本目录。连接实体设备后，设备应在以下命令中显示为 `device`：

```powershell
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" devices -l
```

## GitHub 自动构建

仓库的 `Build and release` GitHub Actions workflow 会在主分支提交、`v*` 标签和手动触发时运行
Android JVM 单元测试，并使用固定的自管密钥构建 arm64-v8a Release APK。构建结果可在 workflow
run 的 Artifacts 中下载，文件名为 `remoe-android-arm64-v8a-release.apk`；`v*` 标签触发的
GitHub Release 也会附带同名 APK。PR 不会运行签名构建，避免向不受信任的 PR 暴露签名密钥。

首次运行前，在仓库的 `Settings` → `Secrets and variables` → `Actions` 中配置以下 Repository
secrets：

- `REMOE_RELEASE_KEYSTORE_BASE64`：`remoe-release.p12` 文件的 Base64 内容。
- `REMOE_RELEASE_STORE_PASSWORD`：密钥库密码。
- `REMOE_RELEASE_KEY_ALIAS`：密钥 alias，默认创建脚本使用 `remoe-release`。
- `REMOE_RELEASE_KEY_PASSWORD`：密钥密码。

可以在 PowerShell 中把密钥库转换为 Base64 并直接复制到剪贴板，命令不会修改原文件：

```powershell
[Convert]::ToBase64String(
    [IO.File]::ReadAllBytes((Resolve-Path .\private\remoe-release.p12))
) | Set-Clipboard
```

必须持续使用同一个 `.p12` 和同一 alias；更换或丢失密钥后，GitHub 生成的新 APK 将无法覆盖升级
已经安装的版本。
