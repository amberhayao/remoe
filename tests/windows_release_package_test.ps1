param([Parameter(Mandatory=$true)][string]$PackageDirectory, [string]$VerifierPath)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$package = (Resolve-Path -LiteralPath $PackageDirectory).Path
$verifier = if ($VerifierPath) { (Resolve-Path -LiteralPath $VerifierPath).Path } else { Join-Path $package 'Test-Package.ps1' }
function Assert($Condition,[string]$Message) { if (-not $Condition) { throw $Message } }
function Write-Inventory([string]$Root) {
    $manifestPath = Join-Path $Root 'SHA256.json'
    $entries = @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force | Where-Object { $_.FullName -ine $manifestPath } | Sort-Object FullName | ForEach-Object {
        [pscustomobject]@{path=$_.FullName.Substring($Root.Length+1).Replace([IO.Path]::DirectorySeparatorChar,'/');sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}
    })
    $entries | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
}
& $verifier -PackageDirectory $package
$fixtureName = 'remoe-runtime-guard-' + [guid]::NewGuid().ToString('N')
$fixtureExpected = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) $fixtureName))
New-Item -ItemType Directory -Path $fixtureExpected | Out-Null
try {
    $cases = @(
        @{Name='missing-cmd';Error='Missing package file: Update-Host.cmd'},
        @{Name='fake-cmd';Error='Invalid Update-Host.cmd launcher'},
        @{Name='missing-argument-forwarding';Error='Invalid Update-Host.cmd launcher'},
        @{Name='source-overlay';Error='Forbidden source-overlay'},
        @{Name='empty-overlay';Error='Forbidden source-overlay'},
        @{Name='nested-overlay';Error='Forbidden source-overlay'},
        @{Name='unexpected-source-file';Error='Unexpected runtime file'},
        @{Name='src-directory';Error='Forbidden development directory'},
        @{Name='license-source';Error='Unexpected license file type'},
        @{Name='third-party-root';Error='Forbidden third_party'},
        @{Name='third-party-nested';Error='Forbidden third_party'},
        @{Name='third-party-file';Error='Forbidden third_party'}
    )
    if (Test-Path -LiteralPath (Join-Path $package 'CLIENT-ONLY.txt') -PathType Leaf) {
        $cases += @(
            @{Name='client-only-host';Error='Unexpected runtime file: remoe_host.exe'},
            @{Name='client-only-extra-license';Error='Unexpected client-only license entry'},
            @{Name='ambiguous-profile';Error='Ambiguous runtime package profile'}
        )
    }
    foreach ($case in $cases) {
        $root = Join-Path $fixtureExpected $case.Name
        New-Item -ItemType Directory -Path $root | Out-Null
        foreach ($item in Get-ChildItem -LiteralPath $package -Force) {
            if ($case.Name -eq 'missing-cmd' -and $item.Name -eq 'Update-Host.cmd') { continue }
            Copy-Item -LiteralPath $item.FullName -Destination (Join-Path $root $item.Name) -Recurse
        }
        switch ($case.Name) {
            'fake-cmd' { [IO.File]::WriteAllText((Join-Path $root 'Update-Host.cmd'),'@echo off' + [Environment]::NewLine + 'echo %~dp0Update-Host.ps1',[Text.Encoding]::ASCII) }
            'missing-argument-forwarding' {
                $path = Join-Path $root 'Update-Host.cmd'
                $text = (Get-Content -LiteralPath $path -Raw).Replace(' %*','')
                [IO.File]::WriteAllText($path,$text,[Text.Encoding]::ASCII)
            }
            'source-overlay' {
                New-Item -ItemType Directory -Path (Join-Path $root 'source-overlay') | Out-Null
                Set-Content -LiteralPath (Join-Path $root 'source-overlay/fake.txt') -Value 'synthetic source fixture'
            }
            'empty-overlay' { New-Item -ItemType Directory -Path (Join-Path $root 'SOURCE-OVERLAY') | Out-Null }
            'nested-overlay' { New-Item -ItemType Directory -Path (Join-Path $root 'licenses/nested/SoUrCe-OvErLaY') -Force | Out-Null }
            'unexpected-source-file' { Set-Content -LiteralPath (Join-Path $root 'source.zip') -Value 'not a real archive: test fixture' }
            'third-party-root' { New-Item -ItemType Directory -Path (Join-Path $root 'third_party') | Out-Null }
            'third-party-nested' { New-Item -ItemType Directory -Path (Join-Path $root 'licenses/nested/ThIrD_PaRtY') -Force | Out-Null }
            'third-party-file' { Set-Content -LiteralPath (Join-Path $root 'licenses/third_party') -Value 'forbidden component' }
            'src-directory' { New-Item -ItemType Directory -Path (Join-Path $root 'src') | Out-Null }
            'license-source' { Set-Content -LiteralPath (Join-Path $root 'licenses/hidden.cpp') -Value '// test fixture, not a license' }
            'client-only-host' { Set-Content -LiteralPath (Join-Path $root 'remoe_host.exe') -Value 'not executable: test fixture' }
            'client-only-extra-license' { Set-Content -LiteralPath (Join-Path $root 'licenses/extra.txt') -Value 'unexpected text' }
            'ambiguous-profile' { Set-Content -LiteralPath (Join-Path $root 'AV1-HOST-ONLY.txt') -Value 'remoe-release: av1-host-only' }
        }
        # Recompute all hashes so failures prove policy enforcement, not merely
        # that a changed file invalidates a checksum.
        Write-Inventory $root
        $rejected = $false
        try { & $verifier -PackageDirectory $root } catch {
            if ($_.Exception.Message -notlike ('*' + $case.Error + '*')) { throw }
            $rejected = $true
        }
        Assert $rejected ('Runtime guard accepted invalid package: ' + $case.Name)
        Write-Output ('Runtime guard rejected: ' + $case.Name)
    }
    $wrapperFixture = Join-Path $fixtureExpected 'wrapper test with spaces'
    New-Item -ItemType Directory -Path $wrapperFixture | Out-Null
    Copy-Item -LiteralPath (Join-Path $package 'Update-Host.cmd') -Destination $wrapperFixture
    @'
param([string]$HostKind, [switch]$PlanOnly)
if ($HostKind -eq 'AV1' -and $PlanOnly) { exit 37 }
exit 38
'@ | Set-Content -LiteralPath (Join-Path $wrapperFixture 'Update-Host.ps1') -Encoding ASCII
    Push-Location -LiteralPath $wrapperFixture
    try {
        & cmd.exe /d /c 'Update-Host.cmd -HostKind AV1 -PlanOnly < NUL' | Out-Null
        Assert ($LASTEXITCODE -eq 37) 'Update-Host.cmd lost arguments or the adjacent updater exit code'
    } finally { Pop-Location }
} finally {
    $resolved = (Resolve-Path -LiteralPath $fixtureExpected).Path
    if ($resolved -ine $fixtureExpected -or (Split-Path -Leaf $resolved) -ne $fixtureName) { throw 'Unsafe runtime-test cleanup path' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
Write-Output ("Runtime package guard tests passed: 1 valid package and $($cases.Count) negative cases. No services changed.")
