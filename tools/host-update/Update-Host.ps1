[CmdletBinding()]
param(
    [ValidateSet('Auto','AV1','X264')][string]$HostKind = 'Auto',
    [string]$SignalUrl,
    [switch]$Direct,
    [string]$BindAddress = '0.0.0.0',
    [ValidateRange(1,65535)][int]$Port = 5000,
    [string]$DirectKeyFile,
    [switch]$PlanOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'CLIENT-ONLY.txt')) {
    throw 'This is a client-only package. Use a Host package to install or update the Host.'
}
function Read-ServiceCommand([string]$Command) {
    $match = [regex]::Match($Command, '^\s*(?:"(?<exe>[^"]+)"|(?<exe>\S+))\s+--service(?:\s+(?<args>.*))?\s*$')
    if (-not $match.Success) { throw 'Unrecognized service command. Use the manual install command in the README; no changes made.' }
    [pscustomobject]@{ Executable=$match.Groups['exe'].Value; Arguments=$match.Groups['args'].Value }
}
$av1 = Get-CimInstance Win32_Service -Filter "Name='remoe-host'"
$x264 = Get-CimInstance Win32_Service -Filter "Name='remoe-host-x264'"
if ($HostKind -eq 'Auto') {
    if ($av1 -and $x264) { throw 'Both Host services exist. Specify -HostKind AV1 or X264.' }
    $HostKind = if ($x264) { 'X264' } else { 'AV1' }
}
$serviceName = if ($HostKind -eq 'X264') { 'remoe-host-x264' } else { 'remoe-host' }
$exeName = if ($HostKind -eq 'X264') { 'remoe_host_x264.exe' } else { 'remoe_host.exe' }
$existing = if ($HostKind -eq 'X264') { $x264 } else { $av1 }
$executable = Join-Path $PSScriptRoot $exeName
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) { throw "Missing package binary: $exeName" }
$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'SHA256.json') -Raw -Encoding UTF8 | ConvertFrom-Json
# Accept both legacy { executable: hash } manifests and the full release
# inventory [{ path, sha256 }]. Never accept missing or duplicate binary entries.
$entries = @($manifest | Where-Object { $_.PSObject.Properties['path'] -and $_.path -ceq $exeName })
if ($entries.Count -eq 1) {
    $hashProperty = $entries[0].PSObject.Properties['sha256']
    $expected = if ($hashProperty) { [string]$hashProperty.Value } else { '' }
} elseif ($entries.Count -eq 0 -and $manifest -isnot [array] -and $manifest.PSObject.Properties[$exeName]) {
    $expected = [string]$manifest.PSObject.Properties[$exeName].Value
} else {
    throw 'Missing or duplicate binary entry in SHA256.json. Extract a fresh package.'
}
if ($expected -notmatch '^[A-Fa-f0-9]{64}$' -or
    (Get-FileHash -LiteralPath $executable -Algorithm SHA256).Hash -ine $expected) {
    throw 'Binary checksum mismatch. Extract a fresh package.'
}
$old = $null
if ($existing) {
    if ($SignalUrl) { throw 'Omit -SignalUrl when updating an existing service; its complete configuration is preserved.' }
    if ($existing.StartName -notin @('LocalSystem','NT AUTHORITY\SYSTEM')) { throw 'Existing service is not LocalSystem. Inspect its configuration before updating.' }
    $old = Read-ServiceCommand $existing.PathName
    if ([IO.Path]::GetFileName($old.Executable) -ne $exeName) { throw 'Unexpected existing service executable name.' }
    $workerArguments = $old.Arguments
} elseif (-not $Direct) {
    if (-not $SignalUrl -and -not $PlanOnly) { $SignalUrl = Read-Host 'WSS signal URL (for example wss://signal.example.com/signal)' }
    $uri = $null
    if (-not [uri]::TryCreate($SignalUrl, [UriKind]::Absolute, [ref]$uri) -or $uri.Scheme -ne 'wss' -or $SignalUrl.Contains('"')) {
        throw 'For a new service, specify -SignalUrl with a valid wss:// URL.'
    }
    $workerArguments = '--signal-url "' + $SignalUrl + '"'
}
if ($Direct) {
    if ($SignalUrl) { throw 'Do not combine -Direct with -SignalUrl.' }
    $ip = $null
    if (-not [Net.IPAddress]::TryParse($BindAddress, [ref]$ip) -or $BindAddress.Contains('"')) { throw 'BindAddress must be a numeric IP.' }
    if (-not $DirectKeyFile) { throw '-Direct requires -DirectKeyFile. Generate one with New-DirectKey.ps1 first.' }
    $keyPath = (Resolve-Path -LiteralPath $DirectKeyFile).Path
    if ($keyPath.Contains('"')) { throw 'Unsupported quote in key file path.' }
    $keyText = [IO.File]::ReadAllText($keyPath).TrimEnd()
    if ($keyText -cnotmatch '^[A-Fa-f0-9]{64}$') { throw 'Key file must contain 64 hexadecimal characters.' }
    $keyText = $null
    $workerArguments = '--direct --bind "' + $BindAddress + '" --port ' + $Port + ' --direct-key-file "' + $keyPath + '"'
} elseif ($DirectKeyFile -or $BindAddress -ne '0.0.0.0' -or $Port -ne 5000) {
    throw '-DirectKeyFile/-BindAddress/-Port require -Direct.'
}
Write-Host "Target: $serviceName ($HostKind), installs into Program Files/remoe."
Write-Host 'This script updates only the Host. New features may also require updating the client or Web static assets; see the package README.'
Write-Warning 'Updating stops this Host service and disconnects remote clients. Keep local access or another remote-control tool available.'
if ($PlanOnly) { Write-Host 'Plan only: no changes made.'; return }
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script in an Administrator PowerShell window (or right-click Update-Host.cmd > Run as administrator).'
}
$backupDirectory = $null
if ($existing) {
    if (-not (Test-Path -LiteralPath $old.Executable -PathType Leaf)) { throw 'Previous executable is missing; cannot create rollback backup.' }
    $backupDirectory = Join-Path $env:ProgramFiles ('remoe/backups/' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $backupDirectory -Force | Out-Null
    Copy-Item -LiteralPath $old.Executable -Destination (Join-Path $backupDirectory $exeName)
    $oldDll = Join-Path (Split-Path -Parent $old.Executable) 'datachannel.dll'
    if (Test-Path -LiteralPath $oldDll) { Copy-Item -LiteralPath $oldDll -Destination $backupDirectory }
    @{ ServiceName=$serviceName; ExecutableName=$exeName; WorkerArguments=$old.Arguments } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $backupDirectory 'rollback.json') -Encoding UTF8
    Write-Host "Backup: $backupDirectory"
}
# No shell evaluation: the preserved native command line goes straight to the exe.
$process = Start-Process -FilePath $executable -ArgumentList ('--install-service ' + $workerArguments) -Wait -PassThru -NoNewWindow
if ($process.ExitCode -ne 0) {
    if ($backupDirectory) {
        Write-Warning 'Install failed. Attempting to restore the previous Host.'
        & (Join-Path $PSScriptRoot 'Rollback-Host.ps1') -BackupDirectory $backupDirectory
    }
    throw "Host installer failed with exit code $($process.ExitCode)."
}
$service = Get-Service -Name $serviceName
$service.WaitForStatus([ServiceProcess.ServiceControllerStatus]::Running, [TimeSpan]::FromSeconds(20))
Write-Host 'Service is running. This does not yet prove that pairing/video/PIN login is working.'
Write-Host 'Use Get-HostStatus.ps1 to read the worker log/pairing code, then complete the acceptance checklist.'
if ($backupDirectory) { Write-Host "Rollback: ./Rollback-Host.ps1 -BackupDirectory '$backupDirectory'" }
