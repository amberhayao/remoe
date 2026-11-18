# Remoe Windows AV1 Host 更新包

仅供 Windows AV1 Host 使用，不含客户端或 x264 Host。可继续使用现有支持文件剪贴板的 Windows Client。此版本通过登录用户的权限读取文件剪贴板，修复 LocalSystem Host 在同一交互会话里看不到资源管理器文件格式的问题。不会以 SYSTEM 权限打开从剪贴板读出的源文件。

## 更新与回滚

1. 完整解压 ZIP。
2. 保留本机操作能力或备用远程通道。**更新会停止 AV1 Host 服务并断开远程连接。**
3. 在解压目录以管理员运行 `Update-Host.cmd`，或在管理员 PowerShell 中运行：

~~~powershell
.\Update-Host.ps1 -HostKind AV1
~~~

已有连接参数、端口和密钥文件路径会保留。普通更新不要添加 `-SignalUrl` 或 `-Direct`。加 `-PlanOnly` 可预览，不会停止服务。要回滚，用 `Rollback-Host.ps1` 的 `-BackupDirectory` 指定更新脚本输出的备份目录。

## 更新后检查

重新连接后，在 Host 资源管理器复制一个小文件，等几秒，再到 Client 本机的资源管理器粘贴。若失败，请保留复现时间和两端剪贴板事件。Host 的 `listener_started` 表示监听已注册，`user_capture_read` 表示已用登录用户的权限读到文件路径；Client 的 `publish_ok` 才表示已写入接收端剪贴板。不要分享整份 Host 服务日志。

此包通过构建和发布门禁，未安装或实机验证跨机器粘贴。许可证和对应源码信息见 `licenses`。
