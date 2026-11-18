[CmdletBinding()]
param(
    [string]$PackageDirectory = $PSScriptRoot,
    [switch]$PayloadOnly
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path -LiteralPath $PackageDirectory).Path
$required = @('remoe_host.exe','SHA256.json','BUILD-INFO.txt')
$releaseMarker = Join-Path $root 'AV1-HOST-ONLY.txt'
if (-not $PayloadOnly -and (Test-Path -LiteralPath $releaseMarker -PathType Leaf)) {
    if ((Get-Content -LiteralPath $releaseMarker -Raw -Encoding ASCII).Trim() -cne 'remoe-release: av1-host-only') { throw 'Invalid AV1 Host-only release marker' }
    $required += 'AV1-HOST-ONLY.txt'
    foreach ($license in @('oneVPL.txt','libdatachannel-MPL-2.0.txt','libjuice-MPL-2.0.txt','libSRTP.txt','usrsctp.md','plog.txt','Mbed-TLS.txt','Everest.md','P256-M.md','Opus.txt','NVIDIA-Video-Codec-SDK.pdf','NVIDIA-Video-Codec-SDK-NOTICES.txt','Corresponding-Source.txt')) {
        if (-not (Test-Path -LiteralPath (Join-Path $root ('licenses/' + $license)) -PathType Leaf)) { throw "Missing license file: $license" }
    }
} else {
    $required += @('remoe_client.exe','remoe_host_x264.exe')
}
if (-not $PayloadOnly) {
    $required += @('Update-Host.cmd','Update-Host.ps1','Rollback-Host.ps1','Get-HostStatus.ps1',
        'New-DirectKey.ps1','Install-DirectHost.ps1','Test-Package.ps1','README.md','AUDIO-README.md')
}
foreach ($name in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $root $name) -PathType Leaf)) { throw "Missing package file: $name" }
}
if (-not $PayloadOnly) {
    # Publishing uses a runtime-only allowlist. PayloadOnly is reserved for
    # validating legacy input packages, never for validating a published output.
    $allowedRootFiles = $required
    if (-not (Test-Path -LiteralPath (Join-Path $root 'licenses') -PathType Container)) { throw 'Missing package directory: licenses' }
    foreach ($item in Get-ChildItem -LiteralPath $root -Recurse -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Runtime package may not contain links or junctions' }
        if ($item.Name -ieq 'source-overlay') { throw 'Forbidden source-overlay in runtime package' }
        if ($item.Name.TrimEnd([char[]]' .') -ieq 'third_party') { throw 'Forbidden third_party in runtime package' }
        if ($item.PSIsContainer -and $item.Name -in @('src','tests','.git','node_modules')) { throw ('Forbidden development directory: ' + $item.Name) }
    }
    foreach ($item in Get-ChildItem -LiteralPath $root -Force) {
        if ($item.PSIsContainer) {
            if ($item.Name -ine 'licenses') { throw ("Unexpected runtime directory: " + $item.Name) }
        } elseif ($item.Name -notin $allowedRootFiles) {
            throw ("Unexpected runtime file: " + $item.Name)
        }
    }
    foreach ($file in Get-ChildItem -LiteralPath (Join-Path $root 'licenses') -File -Recurse -Force) {
        if ($file.Extension.ToLowerInvariant() -notin @('.txt','.md','.pdf','.html','.rst')) {
            throw ("Unexpected license file type: " + $file.Name)
        }
    }
}
$manifest = Get-Content -LiteralPath (Join-Path $root 'SHA256.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if ($manifest -isnot [array]) { throw 'Expected a full file-inventory release manifest.' }
$seen = @{}
$prefix = $root.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
foreach ($entry in $manifest) {
    if (-not $entry.PSObject.Properties['path'] -or -not $entry.PSObject.Properties['sha256']) { throw 'Invalid manifest entry' }
    $relative = [string]$entry.path
    if ([string]::IsNullOrWhiteSpace($relative) -or [IO.Path]::IsPathRooted($relative) -or $relative.Contains(':')) { throw 'Invalid manifest path' }
    $full = [IO.Path]::GetFullPath((Join-Path $root $relative))
    if (-not $full.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or $seen.ContainsKey($full)) { throw 'Unsafe or duplicate manifest path' }
    $seen[$full] = $true
    if (-not (Test-Path -LiteralPath $full -PathType Leaf)) { throw "Manifest file missing: $relative" }
    if ([string]$entry.sha256 -notmatch '^[A-Fa-f0-9]{64}$' -or
        (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash -ine [string]$entry.sha256) { throw "Checksum mismatch: $relative" }
}
$manifestPath = Join-Path $root 'SHA256.json'
foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File -Force) {
    if ($file.FullName -ine $manifestPath -and -not $seen.ContainsKey($file.FullName)) { throw "Unlisted package file: $($file.Name)" }
}
if (-not $PayloadOnly) {
    foreach ($file in Get-ChildItem -LiteralPath $root -Filter '*.ps1' -File) {
        $tokens = $null; $errors = $null
        $null = [Management.Automation.Language.Parser]::ParseFile($file.FullName,[ref]$tokens,[ref]$errors)
        if ($errors.Count) { throw "PowerShell syntax error in $($file.Name): $($errors[0].Message)" }
    }
    $wrapper = @(Get-Content -LiteralPath (Join-Path $root 'Update-Host.cmd'))
    $invocation = @($wrapper | Where-Object { $_ -match '^powershell\.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Update-Host\.ps1" %\*$' })
    if ($invocation.Count -ne 1 -or $wrapper -notcontains 'set "UPDATE_EXIT_CODE=%ERRORLEVEL%"' -or
        $wrapper -notcontains 'exit /b %UPDATE_EXIT_CODE%') { throw 'Invalid Update-Host.cmd launcher: must invoke adjacent updater, forward arguments and preserve exit code' }
}
Write-Output ("Package verified: {0} manifest files; updater layout={1}" -f $seen.Count,(-not $PayloadOnly))
