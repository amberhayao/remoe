[CmdletBinding()]
param(
    [ValidateSet('AV1','X264')][string]$HostKind = 'AV1',
    [string]$BindAddress = '0.0.0.0',
    [ValidateRange(1,65535)][int]$Port = 5000,
    [string]$KeyFile = (Join-Path $env:ProgramData 'remoe/direct.key')
)
$ErrorActionPreference = 'Stop'
if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'CLIENT-ONLY.txt')) {
    throw 'This is a client-only package. Use a Host package to install or update the Host.'
}
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run in Administrator PowerShell.' }
if (-not (Test-Path -LiteralPath $KeyFile)) { & (Join-Path $PSScriptRoot 'New-DirectKey.ps1') -Path $KeyFile }
Write-Warning 'This changes the selected Host service to standalone IP mode, replacing its account mode. Existing sessions disconnect.'
& (Join-Path $PSScriptRoot 'Update-Host.ps1') -HostKind $HostKind -Direct -BindAddress $BindAddress -Port $Port -DirectKeyFile $KeyFile
$exeName = if ($HostKind -eq 'X264') { 'remoe_host_x264.exe' } else { 'remoe_host.exe' }
$program = Join-Path $env:ProgramFiles ('remoe/' + $exeName)
# Explicit, program- and port-scoped opt-in inbound rule. Existing rules are left intact.
$name = 'remoe-direct-' + $HostKind + '-' + $Port
if (-not (Get-NetFirewallRule -Name $name -ErrorAction SilentlyContinue)) {
    New-NetFirewallRule -Name $name -DisplayName $name -Program $program -Direction Inbound -Action Allow -Protocol TCP -LocalPort $Port -Profile Any | Out-Null
}
Write-Host "Direct Host installed. TCP port: $Port; key file: $KeyFile"
Write-Host 'WebRTC media still uses UDP. Use LAN/VPN or directly reachable IPs; TCP forwarding alone does not provide media relay.'
Write-Host 'The native Windows client currently requires an AV1-capable Host and Intel AV1 decoding.'
