[CmdletBinding(DefaultParameterSetName='Full')]
param(
    [Parameter(Mandatory=$true,ParameterSetName='Full')][string]$BasePackageDirectory,
    [Parameter(Mandatory=$true,ParameterSetName='Av1')][switch]$Av1HostOnly,
    [Parameter(Mandatory=$true,ParameterSetName='LocalClient')][switch]$LocalClientOnly,
    [Parameter(Mandatory=$true,ParameterSetName='Av1')]
    [Parameter(Mandatory=$true,ParameterSetName='LocalClient')][ValidatePattern('^[0-9a-f]{40}$')][string]$CorrespondingSourceRevision,
    [Parameter(Mandatory=$true)][string]$Destination,
    [Parameter(ParameterSetName='Full')]
    [Parameter(Mandatory=$true,ParameterSetName='LocalClient')][string]$ClientExecutable,
    [Parameter(ParameterSetName='Full')]
    [Parameter(Mandatory=$true,ParameterSetName='LocalClient')][ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedClientSha256,
    [Parameter(ParameterSetName='Full')]
    [Parameter(ParameterSetName='Av1')][string]$HostExecutable,
    [Parameter(ParameterSetName='Full')]
    [Parameter(ParameterSetName='Av1')][ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedHostSha256,
    [Parameter(ParameterSetName='Full')][string]$HostX264Executable,
    [Parameter(ParameterSetName='Full')][ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedHostX264Sha256
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$workspace = Split-Path -Parent $PSScriptRoot
$base = if ($PSCmdlet.ParameterSetName -eq 'Full') { (Resolve-Path -LiteralPath $BasePackageDirectory).Path } else { $null }
$destinationPath = [IO.Path]::GetFullPath($Destination)
$artifactsPrefix = [IO.Path]::GetFullPath((Join-Path $workspace 'artifacts')) + [IO.Path]::DirectorySeparatorChar
if (-not $destinationPath.StartsWith($artifactsPrefix,[StringComparison]::OrdinalIgnoreCase)) { throw 'Destination must be a new version directory under workspace artifacts.' }
if ($base -and $destinationPath.StartsWith($base.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'Destination cannot be inside the base package.' }
if ((Test-Path -LiteralPath $destinationPath) -or (Test-Path -LiteralPath ($destinationPath + '.zip'))) { throw 'Destination already exists; old releases are never overwritten.' }
$updaterRoot = Join-Path $PSScriptRoot 'host-update'
$verifier = Join-Path $updaterRoot 'Test-Package.ps1'
$template = Join-Path $updaterRoot 'Update-Host.cmd'
$helpers = @('Update-Host.ps1','Rollback-Host.ps1','Get-HostStatus.ps1','New-DirectKey.ps1','Install-DirectHost.ps1','Test-Package.ps1')
foreach ($name in (@('Update-Host.cmd') + $helpers)) {
    if (-not (Test-Path -LiteralPath (Join-Path $updaterRoot $name) -PathType Leaf)) { throw "Missing required release template: $name" }
}
if ($LocalClientOnly) {
    $inputs = [ordered]@{ 'remoe_client.exe' = @{ Path = $ClientExecutable; Hash = $ExpectedClientSha256 } }
} elseif ($Av1HostOnly) {
    if (-not $HostExecutable -or -not $ExpectedHostSha256) { throw 'AV1-only releases require a verified new Host executable and SHA256.' }
    $inputs = [ordered]@{ 'remoe_host.exe' = @{ Path = $HostExecutable; Hash = $ExpectedHostSha256 } }
} else {
    # Legacy input may include development files. Verify it, but assemble only from the allowlist.
    & $verifier -PackageDirectory $base -PayloadOnly
    $inputs = [ordered]@{
        'remoe_client.exe' = @{ Path = $ClientExecutable; Hash = $ExpectedClientSha256 }
        'remoe_host.exe' = @{ Path = $HostExecutable; Hash = $ExpectedHostSha256 }
        'remoe_host_x264.exe' = @{ Path = $HostX264Executable; Hash = $ExpectedHostX264Sha256 }
    }
}
foreach ($name in $inputs.Keys) {
    $item = $inputs[$name]
    if ([bool]$item.Path -ne [bool]$item.Hash) { throw "Supply both an executable and a verified SHA256 for $name." }
    $item.Rebuilt = [bool]$item.Path
    $item.Path = if ($item.Rebuilt) { (Resolve-Path -LiteralPath $item.Path).Path } else { Join-Path $base $name }
    $hash = (Get-FileHash -LiteralPath $item.Path -Algorithm SHA256).Hash
    if ($item.Rebuilt -and $hash -ine $item.Hash) { throw "New binary checksum mismatch: $name" }
    $item.Hash = $hash
}
New-Item -ItemType Directory -Path $destinationPath | Out-Null
foreach ($name in $inputs.Keys) {
    $binaryInput = $inputs[$name].Path
    Copy-Item -LiteralPath $binaryInput -Destination (Join-Path $destinationPath $name)
    if ((Get-FileHash -LiteralPath (Join-Path $destinationPath $name) -Algorithm SHA256).Hash -ine $inputs[$name].Hash) {
        throw "Binary copy mismatch: $name"
    }
}
if ($Av1HostOnly -or $LocalClientOnly) {
    # Both use the static WebRTC stack. Copy only the licenses for this profile.
    $licenseFiles = [ordered]@{
        'oneVPL.txt' = 'libvpl/LICENSE'
        'libdatachannel-MPL-2.0.txt' = 'libdatachannel-0.24.5/LICENSE'
        'libjuice-MPL-2.0.txt' = 'libdatachannel-0.24.5/deps/libjuice/LICENSE'
        'libSRTP.txt' = 'libdatachannel-0.24.5/deps/libsrtp/LICENSE'
        'usrsctp.md' = 'libdatachannel-0.24.5/deps/usrsctp/LICENSE.md'
        'plog.txt' = 'libdatachannel-0.24.5/deps/plog/LICENSE'
        'Mbed-TLS.txt' = 'mbedtls-3.6.7/LICENSE'
        'Everest.md' = 'mbedtls-3.6.7/3rdparty/everest/README.md'
        'P256-M.md' = 'mbedtls-3.6.7/3rdparty/p256-m/README.md'
        'Opus.txt' = 'opus-1.5.2/COPYING'
    }
    if ($Av1HostOnly) {
        $licenseFiles['NVIDIA-Video-Codec-SDK.pdf'] = 'NVENC_Video_Codec_SDK_13.0.37/License.pdf'
        $licenseFiles['NVIDIA-Video-Codec-SDK-NOTICES.txt'] = 'NVENC_Video_Codec_SDK_13.0.37/NOTICES.txt'
    }
    $licenses = Join-Path $destinationPath 'licenses'
    New-Item -ItemType Directory -Path $licenses | Out-Null
    foreach ($name in $licenseFiles.Keys) {
        Copy-Item -LiteralPath (Join-Path (Join-Path $workspace 'third_party') $licenseFiles[$name]) -Destination (Join-Path $licenses $name)
    }
    @(
        'Corresponding source for the MPL 2.0 components in this local build:'
        ("In this remoe workspace, Git revision $CorrespondingSourceRevision contains the exact vendored sources of these components.")
        'libdatachannel: third_party/libdatachannel-0.24.5 (upstream v0.24.5 plus tracked project changes).'
        'libjuice: third_party/libdatachannel-0.24.5/deps/libjuice (the exact vendored tree at that revision).'
        'These sources are available separately in that checkout, under their respective MPL 2.0 licenses.'
    ) | Set-Content -LiteralPath (Join-Path $licenses 'Corresponding-Source.txt') -Encoding ASCII
    if ($LocalClientOnly) {
        Set-Content -LiteralPath (Join-Path $destinationPath 'CLIENT-ONLY.txt') -Value 'remoe-release: client-only' -Encoding ASCII
    } else {
        Set-Content -LiteralPath (Join-Path $destinationPath 'AV1-HOST-ONLY.txt') -Value 'remoe-release: av1-host-only' -Encoding ASCII
    }
} else {
    Copy-Item -LiteralPath (Join-Path $base 'licenses') -Destination (Join-Path $destinationPath 'licenses') -Recurse
}
foreach ($name in $helpers) { Copy-Item -LiteralPath (Join-Path $updaterRoot $name) -Destination (Join-Path $destinationPath $name) }
# Generate the launcher on EVERY release from the version-controlled template.
# A stale launcher in the previous package is intentionally never consulted.
$launcher = Get-Content -LiteralPath $template -Raw -Encoding ASCII
$launcher = $launcher.Replace("`r`n","`n").Replace("`n","`r`n")
[IO.File]::WriteAllText((Join-Path $destinationPath 'Update-Host.cmd'),$launcher,[Text.Encoding]::ASCII)
$readme = if ($LocalClientOnly) { 'docs/windows-client-local-package.md' }
          elseif ($Av1HostOnly) { 'docs/windows-av1-update-package.md' } else { 'docs/windows-update-package.md' }
Copy-Item -LiteralPath (Join-Path $workspace $readme) -Destination (Join-Path $destinationPath 'README.md')
if (-not $LocalClientOnly) {
    Copy-Item -LiteralPath (Join-Path $workspace 'docs/opus-audio.md') -Destination (Join-Path $destinationPath 'AUDIO-README.md')
}
@(
    'remoe Windows runtime-only release',
    ('Packaged: ' + (Get-Date -Format o)),
    $(if ($LocalClientOnly) { 'Profile: Local client only; no Host binary or retained archive' }
        elseif ($base) { 'Validated binary input: ' + (Split-Path -Leaf $base) }
        else { 'Profile: AV1 Host only; no client or X264 binary' }),
    $(foreach ($name in $inputs.Keys) {
        $source = if ($inputs[$name].Rebuilt) { 'verified new build' } else { 'verified base payload' }
        "$name ($source) SHA256: $($inputs[$name].Hash)"
    }),
    'Contents: approved EXEs, generated Update-Host.cmd, updater helpers, README files, licenses and SHA256 inventory.',
    'No source-overlay, development directories or source archives are included.',
    'Source and build materials must be delivered separately; required licenses are retained.',
    'Package and extracted ZIP checked under Windows PowerShell, including negative runtime-layout tests and mocked Host update plans.',
    'No real Host services installed, stopped, updated or rolled back during packaging.',
    $(if ($Av1HostOnly) { 'No client release or shortcut change.' } else { 'The latest-client shortcut is updated only after all release checks pass.' })
) | Set-Content -LiteralPath (Join-Path $destinationPath 'BUILD-INFO.txt') -Encoding UTF8
$manifest = @(Get-ChildItem -LiteralPath $destinationPath -Recurse -File -Force | Sort-Object FullName | ForEach-Object {
    [pscustomobject]@{path=$_.FullName.Substring($destinationPath.Length+1).Replace([IO.Path]::DirectorySeparatorChar,'/');sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
})
$manifest | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path $destinationPath 'SHA256.json') -Encoding UTF8
& $verifier -PackageDirectory $destinationPath
$archiveGuard = Join-Path $PSScriptRoot 'Test-ReleaseArchive.ps1'
& $archiveGuard -Directory $destinationPath
$archive = $destinationPath + '.zip'
$pending = $destinationPath + '.pending-' + [guid]::NewGuid().ToString('N') + '.zip'
$tempName = 'remoe release check ' + [guid]::NewGuid().ToString('N')
$tempExpected = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) $tempName))
try {
    Compress-Archive -LiteralPath $destinationPath -DestinationPath $pending -CompressionLevel Optimal
    & $archiveGuard -ArchivePath $pending
    Expand-Archive -LiteralPath $pending -DestinationPath $tempExpected
    $extracted = Join-Path $tempExpected (Split-Path -Leaf $destinationPath)
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $extracted 'Test-Package.ps1') -PackageDirectory $extracted
    if ($LASTEXITCODE -ne 0) { throw 'Extracted runtime package verification failed.' }
    foreach ($test in @('host_update_script_test.ps1','windows_release_package_test.ps1')) {
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $workspace ('tests/' + $test)) -PackageDirectory $extracted
        if ($LASTEXITCODE -ne 0) { throw "Extracted-package regression failed: $test" }
    }
    if (-not $LocalClientOnly) { [IO.File]::Move($pending, $archive) }
} finally {
    if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) }
    if (Test-Path -LiteralPath $tempExpected) {
        $resolved = (Resolve-Path -LiteralPath $tempExpected).Path
        if ($resolved -ine $tempExpected -or (Split-Path -Leaf $resolved) -ne $tempName) { throw 'Unsafe archive-test cleanup path' }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
$archiveHash = $null
if ($LocalClientOnly) {
    $archive = $null
} else {
    $archiveHash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
    ($archiveHash + '  ' + [IO.Path]::GetFileName($archive)) | Set-Content -LiteralPath ($archive + '.sha256') -Encoding ascii
}
$clientHash = $null
if (-not $Av1HostOnly) {
    $client = Join-Path $destinationPath 'remoe_client.exe'
    $clientHash = $inputs['remoe_client.exe'].Hash
    & (Join-Path $PSScriptRoot 'Update-LatestClientShortcut.ps1') -ClientExecutable $client -ExpectedSha256 $clientHash
}
[pscustomobject]@{PackageDirectory=$destinationPath;Archive=$archive;SHA256=$archiveHash;Files=$manifest.Count;ClientSHA256=$clientHash}
