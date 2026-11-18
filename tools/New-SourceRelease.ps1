[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Destination,
    [string]$Ref = 'HEAD'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
if ([IO.Path]::GetExtension($path) -ine '.zip' -or (Test-Path -LiteralPath $path)) {
    throw 'Destination must be a new .zip archive.'
}
$commit = & git -C $root rev-parse --verify --end-of-options ($Ref + '^{commit}')
if ($LASTEXITCODE -ne 0) { throw 'Expected a committed Git ref for source export.' }
$pending = Join-Path ([IO.Path]::GetDirectoryName($path)) ('.remoe-source-' + [guid]::NewGuid().ToString('N') + '.zip')
try {
    # Export committed project files only. Attributes in that commit drop
    # dependency directories; the archive gate also rejects them independently.
    & git -C $root archive --format=zip --prefix=remoe-source/ "--output=$pending" $commit
    if ($LASTEXITCODE -ne 0) { throw 'Git source export failed.' }
    & (Join-Path $PSScriptRoot 'Test-ReleaseArchive.ps1') -ArchivePath $pending
    [IO.File]::Move($pending, $path) # Does not overwrite an existing release.
    Write-Output $path
} finally {
    if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) }
}
