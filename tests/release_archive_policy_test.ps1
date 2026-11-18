$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$workspace = Split-Path -Parent $PSScriptRoot
$guard = Join-Path $workspace 'tools/Test-ReleaseArchive.ps1'
$name = 'remoe-archive-policy-' + [guid]::NewGuid().ToString('N')
$root = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) $name))
[IO.Directory]::CreateDirectory($root) | Out-Null
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

function New-FixtureArchive([string]$Name, [string]$Entry) {
    $path = Join-Path $root $Name
    $zip = [IO.Compression.ZipFile]::Open($path, [IO.Compression.ZipArchiveMode]::Create)
    try { $null = $zip.CreateEntry($Entry) } finally { $zip.Dispose() }
    return $path
}
function Assert-Rejected([scriptblock]$Action) {
    try { & $Action | Out-Null } catch {
        if ($_.Exception.Message -notlike '*Forbidden third_party*') { throw }
        return
    }
    throw 'Archive policy accepted forbidden third_party.'
}
function Invoke-FixtureGit {
    & git -C $repo -c core.hooksPath=$hooks -c commit.gpgsign=false -c user.name='Archive Test' -c user.email=archive@example.invalid @args
    if ($LASTEXITCODE -ne 0) { throw 'Fixture Git command failed.' }
}

try {
    & $guard -ArchivePath (New-FixtureArchive 'good.zip' 'project/docs/third_party-notice.txt')
    foreach ($entry in @('third_party/code.c','project/vendor/ThIrD_PaRtY/','project\THIRD_PARTY\file','project/third_party. /file','project/third_party')) {
        $bad = New-FixtureArchive 'bad.apk' $entry
        Assert-Rejected { & $guard -ArchivePath $bad }
        [IO.File]::Delete($bad)
        Write-Output "Archive entry rejected: $entry"
    }
    $repo = Join-Path $root 'repo'
    $hooks = Join-Path $root 'empty-hooks'
    foreach ($dir in @('third_party','deps/ThIrD_PaRtY','src','tools')) {
        [IO.Directory]::CreateDirectory((Join-Path $repo $dir)) | Out-Null
    }
    [IO.Directory]::CreateDirectory($hooks) | Out-Null
    Set-Content -LiteralPath (Join-Path $repo 'src/main.cpp') -Value '// project source'
    Set-Content -LiteralPath (Join-Path $repo 'third_party/root.cpp') -Value '// unwanted dependency'
    Set-Content -LiteralPath (Join-Path $repo 'deps/ThIrD_PaRtY/nested.cpp') -Value '// unwanted nested dependency'
    & $guard -Directory (Join-Path $repo 'src')
    Assert-Rejected { & $guard -Directory $repo }
    $sourceBuilder = Join-Path $repo 'tools/New-SourceRelease.ps1'
    Copy-Item -LiteralPath (Join-Path $workspace 'tools/New-SourceRelease.ps1') -Destination $sourceBuilder
    Copy-Item -LiteralPath $guard -Destination (Join-Path $repo 'tools/Test-ReleaseArchive.ps1')
    Invoke-FixtureGit init -q
    Invoke-FixtureGit add --all
    Invoke-FixtureGit commit -qm 'Unfiltered input fixture'
    $refused = Join-Path $root 'must-not-exist.zip'
    Assert-Rejected { & $sourceBuilder -Destination $refused }
    if ((Test-Path -LiteralPath $refused) -or (Get-ChildItem -LiteralPath $root -Filter '.remoe-source-*.zip' -Force)) {
        throw 'Source release left a forbidden output or pending archive.'
    }
    Copy-Item -LiteralPath (Join-Path $workspace '.gitattributes') -Destination (Join-Path $repo '.gitattributes')
    Invoke-FixtureGit add -- .gitattributes
    Invoke-FixtureGit commit -qm 'Enable source export filters'
    $source = Join-Path $root 'source.zip'
    & $sourceBuilder -Destination $source
    $zip = [IO.Compression.ZipFile]::OpenRead($source)
    try {
        if (-not $zip.GetEntry('remoe-source/src/main.cpp')) { throw 'Project source missing in filtered export.' }
    } finally { $zip.Dispose() }
    Write-Output 'Release archive policy tests passed: folder, ZIP/APK and Git source export.'
} finally {
    $resolved = (Resolve-Path -LiteralPath $root).Path
    if ($resolved -ine $root -or (Split-Path -Leaf $resolved) -ne $name) { throw 'Unsafe archive-policy test cleanup path.' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
