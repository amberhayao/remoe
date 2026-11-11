# Windows 客户端：重连后立即退出修复

## 如何更新
关闭整个旧客户端进程，换用本包 remoe_client.exe 后再打开。
当前 Host 的 SHA256 已确认是 3A8B1442D6D0E6087962523A840EF566A322793C1A5BAE22B0DCBAB81BF55A3B，**不需要再次重装 Host**。
域名解析、原端口、Host 密钥和本机 DPAPI 记住的地址/密钥全部保留。

## 问题与修复
用户日志中每次 TLS/ICE/WebRTC 均已连通，流头收到约 100 ms 后，同一个会话线程便主动关闭连接，解码器随后才初始化。
旧 VideoWindow 的 WM_DESTROY 调用 PostQuitMessage，但消息循环先因 running=false 短路退出，WM_QUIT 留在线程队列。MSVC 的 std::async 会复用线程，下一次连接成功后会立即收到上次残留的 WM_QUIT，导致播放会话立即退出。等待可能使线程池换线程，看上去便像需要“冷却”。

修复：
- 播放窗口关闭只结束本窗口，不向可复用线程投递 WM_QUIT；主启动器正常退出逻辑保持不变。
- 远程关闭请求投递 WM_CLOSE，由窗口所属线程消费并销毁窗口后再结束本场会话。
- 客户端启动日志增加 build=windowfix-20261111；播放循环记录退出原因、返回值和持续时间。
- 保留前一版 TLS/TCP 及时释放、域名解析和 DPAPI 记住密钥功能。

## 验证
- 修复前：新增回归使用生产 WndProc 和消息循环，创建不可见真实 Win32 窗口，稳定失败，报 Playback window left WM_QUIT in reusable session thread。
- 修复后：同一线程连续 10 次窗口关闭/重开、早期 request_close、直接析构的回归通过。
- 原有 4 轮直接连接/关闭/立即重连和错误密钥拒绝回归通过。
- Release 构建成功。这些验证不访问公网，不需要 Intel GPU，也未执行真实跨机器视频、锁屏或用户机器验收。

## 如仍出现问题
复现后不要重启客户端，保留以下日志末尾。确认开头含 build=windowfix-20261111，重点查看 Playback message loop exited 的 reason 和 elapsed_ms。

~~~powershell
Get-Content "$env:LOCALAPPDATA\Remoe\logs\remoe-client.log" -Tail 120
~~~

日志和包不应包含实际密钥；如有配对码请遮住。source-overlay 保存本项目当前源码快照，不包含第三方依赖；licenses 保留依赖许可。
