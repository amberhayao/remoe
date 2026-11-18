# Windows 发布包：安装与更新

本包是纯运行包，只包含程序、根目录更新脚本、使用说明、许可证与校验清单，不包含 source-overlay 或其他开发材料。
包含 Update-Host.cmd、Update-Host.ps1、Rollback-Host.ps1、Get-HostStatus.ps1、New-DirectKey.ps1、Install-DirectHost.ps1 和 Test-Package.ps1，及三份 EXE、许可证和完整 SHA256 清单。
本次重新构建 Windows Client、AV1 Host 和 X264 Host，新增双向文件剪贴板诊断；协议、临时文件缓存及原有重试策略不变。定位 Host → Client 的问题请更新两端，重新连接后复制一个小文件，记录复现时间。

## 更新已安装的 Host（推荐）

1. **先完整解压压缩包**，不要在压缩包预览中运行，也不要只复制脚本或 EXE。
2. 在 Host 机器上右键根目录 **Update-Host.cmd → 以管理员身份运行**。
3. 脚本自动识别已有 AV1 或 X264 服务，校验新程序，备份旧程序并保留原有完整启动参数。
   已有账号配置、IP 直连模式、端口和密钥文件路径不需要重新填写，不会重新生成密钥。
4. 如果两种 Host 服务都已安装，必须在管理员 PowerShell 中显式选择，不会猜测或同时更新。

~~~powershell
# 当前目录为完整解压后的包目录
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Test-Package.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Update-Host.ps1 -HostKind AV1
# 或者兼容 x264 Host
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Update-Host.ps1 -HostKind X264
~~~

**更新会停止选中的 Host 服务并断开远程连接。请保留本地操作能力或备用远程工具。**
不要在已有服务的普通更新命令上加 -SignalUrl 或 -Direct；这些是新装或主动改配置时使用的参数。
仅预览（仍会读取服务配置及校验程序，但不会修改服务）：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Update-Host.ps1 -PlanOnly
~~~

## 首次安装（没有 Host 服务时）

账号/WSS 模式须填写自己的信令 URL，不要照抄示例域名：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Update-Host.ps1 -HostKind AV1 -SignalUrl "wss://你的信令域名/signal"
~~~

首次安装 IP 直连，可在管理员 PowerShell 中执行：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Install-DirectHost.ps1 -HostKind AV1 -Port 5000
~~~

该安装脚本仅在密钥文件不存在时创建密钥，会将选中的 Host 切到直连模式，并添加程序/端口限定的 TCP 防火墙规则。
已有账号模式服务**不要**使用此命令做普通更新。WebRTC 媒体仍需要可达的 UDP，单独映射 TCP 端口不等于媒体中继。
密钥只在目标机器本地创建，发布包不包含任何真实密钥、令牌或邀请。

## 状态与回滚

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Get-HostStatus.ps1 -HostKind AV1
# X264 时将 AV1 改为 X264；查看持续日志可加 -Follow
# 使用更新脚本输出的实际备份目录：
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ./Rollback-Host.ps1 -BackupDirectory "C:/Program Files/remoe/backups/实际备份目录"
~~~

备份保存在 Program Files/remoe/backups 下。回滚同样会中断连接。
日志可能包含短期配对码，分享前请遮住；服务显示 Running 也不等于视频、音频或登录验收完成。

## 文件剪贴板诊断

Host 服务日志和 Windows Client 原有诊断日志中筛选 File clipboard:。同一次连接、同一方向使用相同的传输 ID；比较复现时间和字节数。新增日志不记录文件名、路径或内容。服务日志的其他行可能包含配对码，请勿分享整份日志。

| 阶段 | 含义 |
| --- | --- |
| capture_open_failed / source_open_failed | 源端未能读取剪贴板 / 打开源文件 |
| tx_begin_queued | 开始消息已交给本地 DataChannel，不代表对端收到 |
| rx_begin / rx_saved | 接收端已收到开始消息 / 已完成落盘 |
| publish_ok / publish_open_failed | 已写进接收端剪贴板 / 无法打开接收端剪贴板 |
| publish_skipped_sequence_changed | 接收期间剪贴板被更改，未覆盖现有内容 |

## Windows 客户端

客户端为便携程序，无需 Host 服务安装脚本。退出**整个旧客户端进程**，从新版本目录运行 remoe_client.exe。
不要覆盖正在运行的旧 EXE；保留旧目录可回退。本工作区的 artifacts/remoe-client.lnk 已由发布工具校验并切换到新目录，只影响下一次启动。
Host、客户端均需支持本次 Opus 码率协商；设置 Opus kbps（6–510，默认 96）后重新连接生效。
网页和 Android 的设置实现不由 Update-Host.ps1 部署；本包不包含源码、Android APK 或网站部署器。源码与构建材料须单独交付，不能用运行包代替 GPL 等所要求的完整对应源码。

## 校验与验证边界

运行包和项目源码快照均不得包含 third_party（包括嵌套位置、空目录和大小写变体）。发布前检查目录及最终 ZIP 的原始条目；检查失败不会更新快捷方式。项目源码快照从提交版本导出，第三方依赖和依法需要提供的对应源码另走各自渠道，不混入交付归档。

每次发布都会从版本控制模板重新生成 Update-Host.cmd，不从旧包继承。Test-Package.ps1 强制检查根目录运行文件白名单、任何层级不得出现 source-overlay、更新入口必须实际调用相邻脚本并转发参数/退出码、所有文件 SHA256 以及 PowerShell 语法；不停止服务、不运行 EXE。
发布还会在 ZIP 解压后执行缺少更新入口、伪入口、源码混入、空源码目录、嵌套/大小写变体等负向回归；任何一项失败都阻止发布和快捷方式更新。
SHA256 是完整性校验，不是发布者数字签名。更新脚本兼容旧版二进制哈希映射及新版完整文件清单。
本次还在解压后的包上执行了基于模拟服务发现的 PlanOnly 回归，覆盖 AV1/X264、保留账号/直连参数、损坏程序及异常清单拒绝。
**没有在本机或远程机器实际安装、停止、更新或回滚用户的 Host 服务。**
Opus 音频功能及此前原生/Web/Android 测试结果见同目录 AUDIO-README.md；非静音声卡与目标设备试听仍需现场验收。