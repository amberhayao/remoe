[CmdletBinding(DefaultParameterSetName='Archive')]
param(
    [Parameter(Mandatory,ParameterSetName='Archive')][string]$ArchivePath,
    [Parameter(Mandatory,ParameterSetName='Directory')][string]$Directory
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Assert-AllowedReleasePath([string]$Path) {
    foreach ($segment in $Path -split '[/\\]') {
        # Also reject aliases which can normalize to the banned name on Windows.
        if ($segment.TrimEnd([char[]]' .') -ieq 'third_party') {
            throw "Forbidden third_party in release payload: $Path"
        }
    }
}

if ($PSCmdlet.ParameterSetName -eq 'Directory') {
    $root = Get-Item -LiteralPath $Directory -Force
    if (-not $root.PSIsContainer) { throw 'Expected a release staging directory.' }
    Assert-AllowedReleasePath $root.Name
    Get-ChildItem -LiteralPath $root.FullName -Recurse -Force | ForEach-Object {
        Assert-AllowedReleasePath $_.Name
    }
} else {
    # APK is ZIP too. Read raw entries so empty directories and names an
    # extractor might normalize or skip are still checked before publication.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $ArchivePath).Path)
    try {
        foreach ($entry in $zip.Entries) { Assert-AllowedReleasePath $entry.FullName }
    } finally {
        $zip.Dispose()
    }
}
Write-Output 'Release archive policy passed: no third_party paths.'
