[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$BasePackageDirectory,
    [Parameter(Mandatory=$true)][string]$Destination,
    [string]$ClientExecutable,
    [ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedClientSha256,
    [string]$HostExecutable,
    [ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedHostSha256,
    [string]$HostX264Executable,
    [ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedHostX264Sha256
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$workspace = Split-Path -Parent $PSScriptRoot
$base = (Resolve-Path -LiteralPath $BasePackageDirectory).Path
$destinationPath = [IO.Path]::GetFullPath($Destination)
$artifactsPrefix = [IO.Path]::GetFullPath((Join-Path $workspace 'artifacts')) + [IO.Path]::DirectorySeparatorChar
if (-not $destinationPath.StartsWith($artifactsPrefix,[StringComparison]::OrdinalIgnoreCase)) { throw 'Destination must be a new version directory under workspace artifacts.' }
if ($destinationPath.StartsWith($base.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)) { throw 'Destination cannot be inside the base package.' }
if ((Test-Path -LiteralPath $destinationPath) -or (Test-Path -LiteralPath ($destinationPath + '.zip'))) { throw 'Destination already exists; old releases are never overwritten.' }
$updaterRoot = Join-Path $PSScriptRoot 'host-update'
$verifier = Join-Path $updaterRoot 'Test-Package.ps1'
$template = Join-Path $updaterRoot 'Update-Host.cmd'
$helpers = @('Update-Host.ps1','Rollback-Host.ps1','Get-HostStatus.ps1','New-DirectKey.ps1','Install-DirectHost.ps1','Test-Package.ps1')
foreach ($name in (@('Update-Host.cmd') + $helpers)) {
    if (-not (Test-Path -LiteralPath (Join-Path $updaterRoot $name) -PathType Leaf)) { throw "Missing required release template: $name" }
}
# Legacy input may include development files. Verify its integrity, but NEVER
# clone the old directory: output is assembled only from this runtime allowlist.
& $verifier -PackageDirectory $base -PayloadOnly
$inputs = [ordered]@{
    'remoe_client.exe' = @{ Path = $ClientExecutable; Hash = $ExpectedClientSha256 }
    'remoe_host.exe' = @{ Path = $HostExecutable; Hash = $ExpectedHostSha256 }
    'remoe_host_x264.exe' = @{ Path = $HostX264Executable; Hash = $ExpectedHostX264Sha256 }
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
Copy-Item -LiteralPath (Join-Path $base 'licenses') -Destination (Join-Path $destinationPath 'licenses') -Recurse
foreach ($name in $helpers) { Copy-Item -LiteralPath (Join-Path $updaterRoot $name) -Destination (Join-Path $destinationPath $name) }
# Generate the launcher on EVERY release from the version-controlled template.
# A stale launcher in the previous package is intentionally never consulted.
$launcher = Get-Content -LiteralPath $template -Raw -Encoding ASCII
$launcher = $launcher.Replace("`r`n","`n").Replace("`n","`r`n")
[IO.File]::WriteAllText((Join-Path $destinationPath 'Update-Host.cmd'),$launcher,[Text.Encoding]::ASCII)
Copy-Item -LiteralPath (Join-Path $workspace 'docs/windows-update-package.md') -Destination (Join-Path $destinationPath 'README.md')
Copy-Item -LiteralPath (Join-Path $workspace 'docs/opus-audio.md') -Destination (Join-Path $destinationPath 'AUDIO-README.md')
@(
    'remoe Windows runtime-only release',
    ('Packaged: ' + (Get-Date -Format o)),
    ('Validated binary input: ' + (Split-Path -Leaf $base)),
    $(foreach ($name in $inputs.Keys) {
        $source = if ($inputs[$name].Rebuilt) { 'verified new build' } else { 'verified base payload' }
        "$name ($source) SHA256: $($inputs[$name].Hash)"
    }),
    'Contents: three EXEs, generated Update-Host.cmd, updater helpers, README files, licenses and SHA256 inventory.',
    'No source-overlay, development directories or source archives are included.',
    'Source and build materials must be delivered separately; required licenses are retained.',
    'Package and extracted ZIP checked under Windows PowerShell, including negative runtime-layout tests and mocked Host update plans.',
    'No real Host services installed, stopped, updated or rolled back during packaging.',
    'The latest-client shortcut is updated only after all release checks pass.'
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
    [IO.File]::Move($pending, $archive)
} finally {
    if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) }
    if (Test-Path -LiteralPath $tempExpected) {
        $resolved = (Resolve-Path -LiteralPath $tempExpected).Path
        if ($resolved -ine $tempExpected -or (Split-Path -Leaf $resolved) -ne $tempName) { throw 'Unsafe archive-test cleanup path' }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
$archiveHash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
($archiveHash + '  ' + [IO.Path]::GetFileName($archive)) | Set-Content -LiteralPath ($archive + '.sha256') -Encoding ascii
$client = Join-Path $destinationPath 'remoe_client.exe'
$clientHash = (Get-FileHash -LiteralPath $client -Algorithm SHA256).Hash
& (Join-Path $PSScriptRoot 'Update-LatestClientShortcut.ps1') -ClientExecutable $client -ExpectedSha256 $clientHash
[pscustomobject]@{Archive=$archive;SHA256=$archiveHash;Files=$manifest.Count;ClientSHA256=$clientHash}
