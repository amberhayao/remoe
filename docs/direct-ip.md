# Windows 原生客户端 IP 直连（2026-11-11）

## 最新客户端补丁：关闭窗口后的 GetMessage 唤醒

`closewake-20261111` 修复关闭播放窗口后按钮一直灰色的问题。同步 WM_CLOSE 会在 GetMessage 内部销毁窗口；仅清除 running 标志不足以让 GetMessage 返回。现在 WM_DESTROY 额外投递中性 WM_NULL 唤醒，仍不使用会污染下一场会话的 WM_QUIT。实际挂起旧进程已经通过这一中性唤醒恢复，确认连接按钮重新启用；新增同步关闭回归修复前失败、修复后通过。只更新客户端，不更改 Host、端口或密钥。详情见 client-close-wake-fix.md。

## 前一客户端补丁：复用线程中的播放窗口退出消息

Host 哈希为 `3A8B1442D6D0E6087962523A840EF566A322793C1A5BAE22B0DCBAB81BF55A3B` 时已安装下面的 Host 修复，无需再次更新 Host。最新 `windowfix-20261111` 补丁只需关闭旧客户端进程并替换 remoe_client.exe，域名、端口及本机记住的密钥保留。

新增定位：旧播放器在 WM_DESTROY 调用 PostQuitMessage，但会话循环先因 running=false 退出，留下 WM_QUIT。MSVC std::async 复用同一会话线程时，新会话握手成功后马上读到这条线程退出消息，于是主动断线。修复为仅结束本窗口，不向可复用线程投递 WM_QUIT；远程关闭请求由窗口线程消费 WM_CLOSE 后退出。新增日志记录播放循环退出原因及持续时间。

验证：修复前，使用生产 WndProc/消息循环的隐藏 Win32 窗口回归稳定失败，提示残留 WM_QUIT。修复后，同一线程 10 次窗口关闭/重开、进入循环前关闭、无消息循环直接析构通过；原 4 轮直连立即重连测试也通过。不创建 GPU/解码器，不是跨机器视频验收。

## 前一版：Host 直连断开检测修复

**这次必须同时更新 Host 和 Windows 原生客户端。** 只更换客户端不能修复旧 Host 未监测 TCP 断开的行为。

1. 在 Host 上完整解压本包，保留本地/备用远程通道，以管理员身份运行 Update-Host.cmd。它保留现有直连模式、端口、密钥路径并备份旧程序，不会重新生成密钥。
2. 客户端关闭旧程序，替换为本包 remoe_client.exe。此前记住的地址和加密密钥仍可继续使用。
3. 再尝试“连接 → 关闭播放窗口 → 立即连接”，不需要主动等待冷却时间。

修复：客户端主动结束 TLS/TCP；握手完成后双方继续监测 TLS/TCP 的关闭，Host 及时结束旧会话并回到监听，而不是仅靠 WebRTC 的 UDP 超时。监测线程在会话关闭时停止并等待退出，旧会话的通知不跨到新会话。此修复不改变鉴权协议，也不增加域名 SNI。物理断网/没有 FIN 的故障仍可能受网络超时影响。

## 范围
恢复 Windows 原生客户端到 Windows Host 的 IP:端口连接，不依赖 remoe 服务器、账号、域名或配对码。原账号/WSS 模式保持可选；同一个 Host 进程一次只选一种模式。

这不是把 HTTPS URL 改成 IP，也不是关闭证书检查。双方使用私下共享的 256 位随机密钥，通过标准 TLS 1.2 ECDHE-PSK + ChaCha20-Poly1305 认证并加密 SDP/ICE 协商；客户端不设置 TLS hostname，不发送域名 SNI。填写数字 IP 时不进行 DNS 查询；填写域名时仅使用系统 DNS 解析 A/AAAA 地址，再连接得到的 IP，TLS 仍不设置 hostname，不发送域名 SNI。DNS 查询本身可能暴露域名，且需确保解析结果正确。直连不配置外部 STUN/TURN。视频、控制和剪贴板仍由加密 WebRTC 传输。

运营商仍能观察目标 IP、端口、TLS/WebRTC 流量特征与流量大小；这不是全流量匿名，也不保证能通过 IP/UDP 封锁。

本次只实现 Windows 原生客户端。浏览器不能使用这个原生 TCP/TLS-PSK 入口，Android 未增加该入口。

## 网络与硬件前提
- 推荐同一局域网、可路由的 VPN/组网，或无需 NAT 穿透即可互通的公网 IP。
- 默认 TCP 5000 仅用于加密协商，视频/控制依然需要 WebRTC UDP（当前候选端口范围 1024–65535）。**只做 TCP 5000 端口映射，不等于跨 NAT 的视频能连通。** 本模式不提供 TCP 视频回退或 TURN 中继；双方都在 NAT 后面时，推荐先组 VPN。
- 默认绑定 0.0.0.0（沿用 TcpServer 双栈监听逻辑，尝试 IPv4 和 IPv6）；可通过 -BindAddress/--bind 指定具体本机 IP。IPv6 输入不带方括号或端口；目前不支持带 %zone 的链路本地地址。
- Windows 10/11 x64。当前原生客户端仅支持 AV1，接收端需要符合既有要求的 Intel AV1 硬件解码环境，Host 需要 Intel/NVIDIA AV1 编码能力。
- 若画面经常停顿，可在连接前勾选[弱网模式](windows-client-weak-network.md)，或给客户端命令追加 `--video-mode weak-network`。保留原有直连地址、端口与密钥配置。新版两端通过现有 WebRTC 连接协商纠错与动态分辨率，无需额外开放端口。
- 包中的 X264 Host 保留兼容能力，但**当前 Windows 原生客户端不能接收 H.264**，不能把二者作为可用的原生直连组合。
- 直连入口显式启用，必须提供密钥；账号服务不会为直连提供权限校验，持有该密钥的人就有连接权限。

## 1. 在 Host 上安装直连服务
完整解压发布包，保留本地操作或 ToDesk 等备用通道。以管理员 PowerShell 进入解压目录：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Install-DirectHost.ps1
~~~

默认选择 AV1、TCP 5000，首次在 C:\ProgramData\remoe\direct.key 创建随机密钥文件。生成器先设置仅当前用户、SYSTEM 和管理员可读写的文件 ACL，再写入密钥，不把密钥打印到日志。

脚本会把选中的现有 Host 服务改为独立直连模式（会断开当前连接），备份旧程序和原来的完整启动参数；原来的账号设备此时将离线，但原配对身份仍保留。回到账号模式可使用备份回滚，或重新安装带原 --signal-url 参数的服务。

脚本显式添加当前程序/当前 TCP 端口的 Windows 防火墙入站规则；已有规则不删除。Host 继续使用既有 UDP 程序规则。安装完成只说明服务运行，不等于跨机器视频已验收。

自定义端口/本机绑定：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Install-DirectHost.ps1 -BindAddress 192.168.1.10 -Port 5000
~~~

将密钥安全地交给可信客户端。可在 Host 本机以管理员权限打开密钥文件查看；不要把它放进公开发布包、截图或排障日志，不要通过被屏蔽/不可信的服务明文传递。

如果自己提供密钥文件，必须包含恰好 64 个十六进制字符（允许末尾换行），使用密码学随机数生成，不要使用短口令补零。自行创建的文件也必须设置私有 ACL，且 SYSTEM 服务必须能读取它。

## 2026-11-11 域名解析修复
旧版客户端错误地只允许数字 IP。此修复版允许直接填写域名，解析后仍按原有无 SNI 的 TLS-PSK 协议连接。域名解析功能本身只需更换客户端；但当前包同时包含立即重连修复，必须按文首说明同时更新 Host 和客户端，不重新生成密钥。

## 2. 在 Windows 客户端连接
运行 remoe_client.exe，在窗口下方“IP 直连”区域填写：
- IP/域名：如 192.168.1.10、可路由的 IPv6，或 home.oza-oza.top（域名只用于 DNS 解析）。不要填写 https:// 或 :5000，端口单独填写。多个 A/AAAA 解析结果会依次尝试连接；国际化域名需填写 punycode。
- 端口：默认 5000，与 Host 一致。
- 密钥：Host 密钥文件中的 64 位十六进制值。

点击“IP 直连”，不需要登录。输入框隐藏密钥，不写入日志。

勾选“记住地址和密钥（本机加密）”（默认勾选）后，点击 IP 直连时保存最后一组地址、端口和密钥；下次打开客户端自动填入，但不自动联网。密钥通过当前 Windows 用户的 DPAPI 加密保存在 `%LOCALAPPDATA%\remoe\client-direct.bin`，不以明文写盘，也不上传到服务器。它与账号登录凭据分开保存。此功能仅用于图形启动器，命令行 `--direct-key-file` 仍读取指定文件，不自动保存。

修改地址或端口时会清除自动填入的密钥，避免把它发送给另一台 Host。点击“忘记密钥”删除本机保存的配置并清空密钥输入；取消“记住”也会删除磁盘上的保存记录。不会修改 Host 自己的密钥。当前只记住最后一个直连地址；换电脑或 Windows 用户需要重新输入。使用同一 Windows 账号运行的程序仍可能访问解密后的内容，不要把 DPAPI 当成抵御已入侵本机的隔离措施。

记住密钥功能本身只改客户端；当前立即重连修复版还必须更新 Host（见文首），不需要重新生成密钥。
为避免直连时仍泄露原账号域名，启动器不再自动请求原账号服务器；如果要用账号模式，点击“刷新”恢复已保存的登录，或手动使用 passkey 登录。

命令行也可连接（密钥不放在命令行，只传文件路径）：

~~~powershell
.\remoe_client.exe --host 192.168.1.10 --port 5000 --direct-key-file "C:\Private\direct.key" --fps 60 --bitrate 20
~~~

## 手动前台启动 Host
无需安装服务即可在普通桌面使用（锁屏/PIN/UAC 仍需要 SYSTEM 服务）：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\New-DirectKey.ps1 -Path "C:\Private\direct.key"
.\remoe_host.exe --direct --bind 0.0.0.0 --port 5000 --direct-key-file "C:\Private\direct.key"
~~~

前台运行时需自行配置 TCP 防火墙；不要与同类型 SYSTEM 服务同时监听同一端口。运行中的服务参数可用以下方式查看（命令行不包含密钥内容）：

~~~powershell
Get-CimInstance Win32_Service -Filter "Name='remoe-host'" | Select-Object State, PathName
~~~

## 更新、回滚、限制
- 已经是直连服务：以管理员运行 Update-Host.cmd，默认保留原来的直连参数和密钥路径，不重新生成密钥。
- 回滚：管理员 PowerShell 运行 Rollback-Host.ps1 -BackupDirectory "更新时显示的备份目录"。脚本恢复原程序及原启动模式。回滚不自动移除新建的 TCP 防火墙规则；可按实际端口显式删除 remoe-direct-AV1-5000 等规则。
- 密钥变更后需同步给客户端，并重启 Host 服务。密钥不放进本包；没有默认通用密钥。
- 当前直连模式单会话工作：先关闭旧播放窗口，再由另一个客户端连接。前面的“后连接接管”适用于账号信令模式；本次没有扩展到原生直连监听器。
- 网络扫描或错误密钥不会获得桌面控制；TLS 握手有 10 秒上限，WebRTC bootstrap 有 15 秒上限。公网暴露端口仍可能受扫描/拒绝服务影响，建议限制防火墙来源或放在 VPN 内。
- 本次已完成 Release 构建，并只执行本机 direct_connection_smoke 定向回归：错误密钥拒绝、域名解析路径、4 次连续建立会话并关闭后不延时重连通过。测试刻意保留已关闭 transport 对象，确认释放不依赖最终析构；Host 关闭通知须在 2 秒内到达。没有访问公网域名，没有执行真实锁屏、服务切换或跨机器实测，目标机仍需确认。
