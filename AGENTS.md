# 项目发布约定（用户要求，后续必须遵守）

- 每次发布新的 Windows 客户端版本，都必须在工作区 artifacts 目录保留并更新 remoe-client.lnk（Windows 中显示为 remoe-client），始终指向最新已构建、校验的发布版 remoe_client.exe。
- 当前工作区对应 C:\Users\judge\projects\remoe，固定入口是 C:\Users\judge\projects\remoe\artifacts\remoe-client.lnk。
- 快捷方式必须直接指向新版本目录中的程序，WorkingDirectory 设为该版本目录，Arguments 留空，不放入密钥、令牌或邀请链接。
- 发布时调用 tools/Update-LatestClientShortcut.ps1，传入已验证的新发布程序路径和 SHA256；该脚本会重新打开保存的快捷方式，验证目标和工作目录。
- 在宣称新版本发布完成前必须完成此步骤。保留旧版本目录，不覆盖可能正在运行的旧程序，不用另存一个同名 exe 代替快捷方式。
- 快捷方式仅影响下一次启动，不自动替换已经运行的旧进程。

示例（在工作区根目录的 PowerShell 执行）：

~~~powershell
.\tools\Update-LatestClientShortcut.ps1 -ClientExecutable 'artifacts\<新发布目录>\remoe_client.exe' -ExpectedSha256 '<已校验的程序SHA256>'
~~~
