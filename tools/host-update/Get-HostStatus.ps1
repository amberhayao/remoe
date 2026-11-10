[CmdletBinding()]
param([ValidateSet('AV1','X264')][string]$HostKind = 'AV1', [switch]$Follow, [switch]$Broker)
$ErrorActionPreference = 'Stop'
$name = if ($HostKind -eq 'X264') { 'remoe-host-x264' } else { 'remoe-host' }
$exe = if ($HostKind -eq 'X264') { 'remoe_host_x264.exe' } else { 'remoe_host.exe' }
Get-CimInstance Win32_Service -Filter "Name='$name'" | Select-Object Name,State,StartMode,StartName,ProcessId
Get-CimInstance Win32_Process -Filter "Name='$exe'" | Select-Object ProcessId,ParentProcessId,SessionId
$extension = if ($Broker) { 'broker.log' } else { 'service.log' }
$logName = [IO.Path]::ChangeExtension($exe, $extension)
$log = Join-Path $env:ProgramFiles ('remoe/' + $logName)
if (-not (Test-Path -LiteralPath $log)) { Write-Warning 'No worker log yet. Wait for an interactive console session or inspect the service in Event Viewer.'; return }
Write-Warning 'The log may contain a short-lived pairing code. Do not publish it. Administrator access is required.'
if ($Follow) { Get-Content -LiteralPath $log -Tail 60 -Wait }
else { Get-Content -LiteralPath $log -Tail 60 }
