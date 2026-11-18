[CmdletBinding()]
param(
    [ValidateSet('AV1','X264')][string]$HostKind = 'AV1',
    [ValidateRange(1,500)][int]$Last = 40,
    [string]$LogPath
)
$ErrorActionPreference = 'Stop'
$hostFile = if ($HostKind -eq 'X264') { 'remoe_host_x264' } else { 'remoe_host' }
if (-not $LogPath) { $LogPath = Join-Path $env:ProgramFiles ('remoe/' + $hostFile + '.service.log') }
Write-Output ('Host clipboard report: {0}; collected={1}' -f $HostKind,(Get-Date -Format o))
$rows = @(Select-String -LiteralPath $LogPath -Pattern '^\[(?<stamp>[0-9]{13})\] (?<event>File clipboard: [a-z_]+(?: [a-z_]+=(?:[0-9]+|[a-z_]+))*)$' | Select-Object -Last $Last)
if (-not $rows.Count) { Write-Output 'No file clipboard events found in the service log.'; return }
foreach ($row in $rows) {
    $event = $row.Matches[0]
    $time = [DateTimeOffset]::FromUnixTimeMilliseconds([long]$event.Groups['stamp'].Value).ToLocalTime()
    Write-Output ('{0:yyyy-MM-dd HH:mm:ss.fff zzz} {1}' -f $time,$event.Groups['event'].Value)
}
