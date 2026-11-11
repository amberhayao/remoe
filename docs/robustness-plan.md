# 鲁棒性增强：让用户始终有取消、重试、退出的路径

## 目标与边界
“任何情况都不卡住”不能作为对操作系统/内核/显卡驱动永久故障的绝对保证。可验证的产品要求是：任何已知的后台网络/编解码/清理阻塞不得占住启动器线程；用户始终可以取消、结束会话、重新连接、打开日志或退出，不依赖阻塞任务自行返回。
不可通过只把按钮改亮、强杀线程或让仍引用栈对象的线程 detach 来伪造恢复。

## 已确认的薄弱点（2026-11-11）
- 启动器用 std::async 执行播放会话；关闭启动器还显式 wait()。底层驱动、TLS 清理或 decoder.join 卡住就让用户无法退出或重试。
- 会话运行时没有启动器侧独立停止/强制结束入口，WM_CLOSE 直接拒绝退出。
- 账号 HTTP 请求虽有单次 WinHTTP 超时，但组合请求、慢速响应和授权轮询没有整体预算/用户取消；future 析构和 show() 尾部仍会等待后台任务。
- WinHTTP 读取响应没有大小上限或整体读取期限。
- oneVPL busy/surface synchronization 循环、驱动创建/销毁可能长时间阻塞。
- Host 服务已有 broker/worker 隔离，仍需审计卡住但未退出的 worker 是否能被恢复。
- 先前修复了 WM_QUIT 跨会话残留和同步 WM_CLOSE 缺少唤醒；这些修复保留，不当成完整鲁棒性方案。

## 实施顺序
1. 通用隔离工作进程监督器：异步启动，不在 UI 线程等待 CreateProcess；Job Object 生命周期约束；匿名共享内存传递敏感请求；状态/阶段 IPC；软停止和超时强制结束；销毁监督器不 join。
2. 播放会话接入子进程，增加随时可用的取消/断开/强制结束入口、分阶段超时、进度和独立日志。
3. 账号网络任务接入可取消边界和总预算，允许取消/重试且忽略旧任务结果；关闭主界面不等网络。
4. 网络响应大小、持续时间、异常状态及 codec 等待循环的内部防护。
5. Host broker 卡住 worker 的检测与恢复，避免旧会话挂死后必须人工重启服务。
6. 故障注入回归及发行包；每个宣称已覆盖的故障必须有证据，保留未覆盖的目标机/驱动边界。

## 故障矩阵
- 启动前卡住、子进程永久 Sleep、崩溃、无结果退出、返回超限/损坏结果。
- 用户取消、连续取消/重试、关启动器、子进程忽略软停止、进程被系统结束。
- 解析/连接/TLS/HTTP 无响应、慢速无限响应、断网后恢复、服务端异常。
- 窗口同步/异步关闭、解码初始化卡住、解码或销毁不返回、清理卡住。
- Worker 未完成时不得自动读取新请求或覆盖新会话；密钥/令牌不出现在命令行、环境变量或临时明文文件。
- 父进程退出应终止受控子进程；新会话的状态不接受旧 worker 的迟到消息。

## 当前实现与验证（第一阶段）
- 新增 src/isolated_worker.h/.cpp：CreateProcess 在独立、自持有的启动状态线程中执行；UI 侧 poll/stop/force/destructor 不 join；全局最多 4 个仍在创建进程的后台启动线程。
- 使用匿名共享内存传递有界请求/结果，PSK、invite、token 不进入命令行、环境变量或明文临时文件；HANDLE_LIST 仅继承 mapping。
- Windows Job List 在 CreateProcess 时原子绑定 Job Object，消除先创建再 AssignProcessToJobObject 的孤儿进程竞态。KILL_ON_JOB_CLOSE 保证父进程异常退出也结束子进程。
- 启动预算默认 45 秒、清理预算 4 秒、软停止宽限 1.5 秒；Playing 阶段不以启动预算误杀长会话。force 和析构不等待子进程退出，取消过程中的迟到启动不会执行旧请求。
- tests/isolated_worker_test.cpp 已编译并通过：永久 Sleep、忽略软停止、主动强制结束、启动/清理超时、崩溃/无响应退出、结果/请求超限、缺少 executable、析构不等卡住子进程、非白名单句柄和命令行数据不泄漏、10 次取消/重试。另实际强杀一个监督父进程（不执行析构），确认嵌套子进程被内核 Job 生命周期回收。
- 最后 isolated_worker 定向回归 1/1 通过（1.42 秒）；此前与 video_window_lifecycle/direct_connection_smoke 合跑 3/3 通过（10.65 秒）。无公网请求。
- **尚未把该底座接入 remoe_client 的生产 UI**：当前 launcher_window.cpp 的 session_task_/task_ 仍是 std::async，show() 仍会 wait。现在不发布客户端，也不能声称用户控制问题已解决。

## 接续实施要点
1. 将播放请求序列化为有版本/长度边界的二进制消息（ClientLaunchSelection）；启动同一 exe 的 --isolated-worker <mapping-handle>。在 wWinMain 先识别 WorkerContext，再进入普通 parse_options；worker 失败写 IPC，不弹不可取消的 MessageBox。
2. show_client_launcher/start_remote_session 改为持有 optional<IsolatedWorker>，WM_TIMER 轮询而不等 future。提供“取消/断开”“强制结束”“打开日志”按钮。WM_CLOSE 不再拒绝退出；结束 job 后立即退出主窗口。
3. child 侧 Context 用共享所有权传入 run()/解码回调，不捕获会提前销毁的栈引用。Connecting/Initializing/Playing/CleaningUp 阶段发布到 IPC；首帧成功呈现再进入 Playing，以便初始化挂起受预算限制。
4. ClientDiagnosticLog 为 worker 使用 remoe-worker-<pid>.log，避免子进程启动把父启动器/其他 session 的日志截断。父进程日志记录 worker pid、阶段、停止/超时结果，绝不打印请求或密钥。
5. 将账号任务也置于隔离边界；仅完成播放隔离还不够，因为 account future 仍会阻塞退出。保留已有 DPAPI、域名无 SNI 和窗口关闭修复。
6. 继续网络响应大小/总期限、Host broker 卡住 worker 的恢复、实际 UI 故障注入及发行包；鲁棒性增强仍未完成。
