# 项目发布约定（用户要求，后续必须遵守）

- 每次发布新的 Windows 客户端版本，都必须在工作区 artifacts 目录保留并更新 remoe-client.lnk（Windows 中显示为 remoe-client），始终指向最新已构建、校验的发布版 remoe_client.exe。
- 当前工作区对应 C:\Users\judge\projects\remoe，固定入口是 C:\Users\judge\projects\remoe\artifacts\remoe-client.lnk。
- 快捷方式必须直接指向新版本目录中的程序，WorkingDirectory 设为该版本目录，Arguments 留空，不放入密钥、令牌或邀请链接。
- 发布时调用 tools/Update-LatestClientShortcut.ps1，传入已验证的新发布程序路径和 SHA256；该脚本会重新打开保存的快捷方式，验证目标和工作目录。
- 在宣称新版本发布完成前必须完成此步骤。保留旧版本目录，不覆盖可能正在运行的旧程序，不用另存一个同名 exe 代替快捷方式。
- 快捷方式仅影响下一次启动，不自动替换已经运行的旧进程。

## 禁止归档 third_party（用户要求，运行包和源码包均适用）

- 不得向用户交付或发布任何含 third_party 路径的归档。根目录、嵌套目录、空目录及大小写变体一律禁止。本地编译可以照常使用该目录，不要删掉编译依赖。
- 任何用于发布或交付的 ZIP/APK 必须先通过 tools/Test-ReleaseArchive.ps1；不通过就中止，不得上传、交付或更新客户端快捷方式。不得用手工 tar/zip 或整仓复制绕过门禁。源码快照必须使用 tools/New-SourceRelease.ps1 从已提交的版本导出；它不包含第三方依赖树。
- 许可证和版权声明照常保留。涉及 GPL 等对应源码义务时，通过单独渠道提供确切上游版本和本项目实际改动；不能满足义务时，不发布受影响的二进制包。

## 运行包内容与更新入口（用户要求，后续必须遵守）

- Windows 运行包必须使用 tools/New-WindowsRelease.ps1 按明确白名单组装，禁止整目录复制旧发布包。
- 运行包内任何层级都不得出现 source-overlay（包括空目录及大小写变体）；也不得混入 src、tests、third_party、源码压缩包等开发材料。源码应作为独立交付物管理，不得混在运行包或许可证目录中。
- 保留必需许可证和版权声明；移除源码目录不豁免 x264/GPL 等对应源码交付义务，应通过独立源码渠道处理。
- 每次发布都必须从版本控制中的 tools/host-update/Update-Host.cmd 模板重新生成包根目录的 Update-Host.cmd，并配套同目录的 Update-Host.ps1 及其回滚、状态、直连安装辅助脚本；不能依赖旧包恰好带有入口。
- Update-Host.cmd 必须实际调用相邻 Update-Host.ps1，转发全部参数并保留失败退出码。禁止放入密钥、令牌或邀请。
- 打包前和 ZIP 解压后必须运行 Test-Package.ps1；缺少/损坏更新入口、出现源码目录、白名单以外内容或校验失败均必须阻止发布及快捷方式更新。
- 发布流程必须执行缺少 Update-Host.cmd、伪更新入口及源码混入的负向回归测试，不能只靠文字提醒或人工检查。
- 保留旧版本目录供回退，不覆盖正在运行的旧程序。新发布给用户的当前运行包必须满足以上规则。

示例（在工作区根目录的 PowerShell 执行）：

~~~powershell
.\tools\Update-LatestClientShortcut.ps1 -ClientExecutable 'artifacts\<新发布目录>\remoe_client.exe' -ExpectedSha256 '<已校验的程序SHA256>'
~~~
