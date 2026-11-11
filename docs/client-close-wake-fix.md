# Windows 客户端：关闭窗口后按钮一直灰色修复

## 更新
这是 closewake-20261111 客户端补丁。退出整个旧客户端进程，换用本包 remoe_client.exe 即可。
**Host 不用再更新，不改密钥，不清除本机记住的域名、端口和 DPAPI 加密密钥。**

## 本次实际定位
当前挂起进程的日志最后仍停留在播放中，未出现 Playback message loop exited。
读取其原生线程栈发现播放线程阻塞在 GetMessageW；该线程已经没有任何窗口，解码线程则等待空帧队列。
对这个已无窗口的播放线程投递一条无操作 WM_NULL 后，实际客户端立即记录播放循环退出并关闭连接；随后读取按钮状态，确认“IP 直连”已重新启用。没有结束进程、重启服务或读取实际密钥。

上一版消除了跨会话残留 WM_QUIT，但遗漏了另一条关闭路径：同步 SendMessage(WM_CLOSE) 可以在 GetMessage 内部被分发。窗口虽然销毁且 running=false，GetMessage 却不一定返回，循环无法检查标志，session future 也就一直不完成，启动器所有会话按钮保持禁用。

## 修复
- WM_DESTROY 保持不投递 WM_QUIT，避免污染复用的会话线程。
- 在 WM_DESTROY 投递一条中性的线程 WM_NULL，明确唤醒可能仍在阻塞的 GetMessage。
- 即使 WM_NULL 留到下一次会话，它也不会结束会话，不携带窗口指针或密钥。
- 客户端启动日志标记 build=closewake-20261111；记录 transport、剪贴板、时钟和解码线程的各阶段清理进度，便于区分其他硬件/驱动清理问题。

## 回归证据
- 修复前：新增与实际挂起情况一致的跨线程同步 WM_CLOSE 回归失败，报 Synchronous WM_CLOSE destroyed HWND but GetMessage needed an external wake。测试使用救援唤醒保证能报告失败，不无限挂住。
- 修复后：同步关闭、同一线程 10 次普通关闭/重开、进入循环前 request_close、直接析构全部通过（video_window_lifecycle，0.51 秒）。
- direct_connection_smoke 的错误密钥拒绝和 4 轮立即重连通过（8.80 秒）。共 2/2 通过。
- Release 构建及发布文件哈希校验完成。未进行新程序的跨机器 GPU 视频实测；实际旧进程的挂起恢复和按钮重新启用已直接确认。

## 如还有卡住
不要重启程序，先保存以下日志尾部；本版本应包含 build=closewake-20261111，并显示最后完成的 Session cleanup 阶段。

~~~powershell
Get-Content "$env:LOCALAPPDATA\Remoe\logs\remoe-client.log" -Tail 120
~~~

不要发送实际密钥。包内不包含真实连接密钥、加密配置或账号凭据。
