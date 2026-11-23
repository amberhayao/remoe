param([Parameter(Mandatory=$true)][string]$PackageDirectory)
$ErrorActionPreference='Stop'
$package=(Resolve-Path -LiteralPath $PackageDirectory).Path
$script=Join-Path $package 'Update-Host.ps1'
function Assert($Condition, [string]$Message) { if(-not $Condition) { throw $Message } }
if (Test-Path -LiteralPath (Join-Path $package 'CLIENT-ONLY.txt') -PathType Leaf) {
    function Get-CimInstance { throw 'Unexpected service query' }
    function Start-Process { throw 'Unexpected mutation' }
    $rejected = $false
    try { & $script -HostKind AV1 -PlanOnly } catch {
        if ($_.Exception.Message -notlike 'This is a client-only package.*') { throw }
        $rejected = $true
    }
    Assert $rejected 'Client-only build must refuse Host updates'
    $rejected = $false
    try { & (Join-Path $package 'Install-DirectHost.ps1') } catch {
        if ($_.Exception.Message -notlike 'This is a client-only package.*') { throw }
        $rejected = $true
    }
    Assert $rejected 'Client-only build must refuse direct Host installation'
    Write-Output 'Client-only package rejects Host update and install before touching services or keys.'
    return
}
# Run only PlanOnly under mocked service discovery. Any mutation is a failure.
& {
    function Get-CimInstance { param($ClassName,$Filter) return $null }
    function Start-Process { throw 'Unexpected mutation' }
    . $script -HostKind AV1 -SignalUrl 'wss://signal.example.com/signal' -PlanOnly
    Assert ($workerArguments -eq '--signal-url "wss://signal.example.com/signal"') 'New service arguments'
    $parsed=Read-ServiceCommand '"C:\Program Files\remoe\remoe_host.exe" --service --signal-url "wss://host/signal" --output 1 --max-fps 60'
    Assert ($parsed.Executable -eq 'C:\Program Files\remoe\remoe_host.exe') 'Parse quoted executable'
    Assert ($parsed.Arguments -eq '--signal-url "wss://host/signal" --output 1 --max-fps 60') 'Preserve exact native arguments'
}
& {
    function Get-CimInstance {
        param($ClassName,$Filter)
        if($Filter -eq "Name='remoe-host'") { return [pscustomobject]@{ StartName='LocalSystem'; PathName='"C:\Program Files\remoe\remoe_host.exe" --service --signal-url "wss://old/signal" --output 2' } }
        return $null
    }
    function Start-Process { throw 'Unexpected mutation' }
    . $script -PlanOnly
    Assert ($HostKind -eq 'AV1' -and $workerArguments -eq '--signal-url "wss://old/signal" --output 2') 'Existing AV1 configuration preserved'
}
& {
    function Get-CimInstance {
        param($ClassName,$Filter)
        if($Filter -eq "Name='remoe-host-x264'") { return [pscustomobject]@{ StartName='LocalSystem'; PathName='"C:\Program Files\remoe\remoe_host_x264.exe" --service --signal-url "wss://old/signal" --max-fps 30' } }
        return $null
    }
    function Start-Process { throw 'Unexpected mutation' }
    if (Test-Path -LiteralPath (Join-Path $package 'AV1-HOST-ONLY.txt') -PathType Leaf) {
        $rejected = $false
        try { & $script -PlanOnly } catch {
            if ($_.Exception.Message -notlike '*Missing package binary: remoe_host_x264.exe*') { throw }
            $rejected = $true
        }
        Assert $rejected 'AV1-only package rejects updating an existing X264 service'
    } else {
        . $script -PlanOnly
        Assert ($HostKind -eq 'X264' -and $serviceName -eq 'remoe-host-x264') 'Auto-detect X264'
    }
}
& {
    function Get-CimInstance { param($ClassName,$Filter) return [pscustomobject]@{ StartName='LocalSystem' } }
    $rejected=$false
    try { & $script -PlanOnly } catch { $rejected=$true }
    Assert $rejected 'Reject ambiguous dual-service installation'
}
& {
    function Get-CimInstance { param($ClassName,$Filter) return $null }
    $rejected=$false
    try { & $script -HostKind AV1 -SignalUrl 'https://not-wss.example/signal' -PlanOnly } catch { $rejected=$true }
    Assert $rejected 'Reject insecure signal scheme'
}
& {
    function Get-CimInstance {
        param($ClassName,$Filter)
        if ($Filter -eq "Name='remoe-host'") {
            return [pscustomobject]@{ StartName='LocalSystem'; PathName='"C:\Program Files\remoe\remoe_host.exe" --service --direct --bind "0.0.0.0" --port 5000 --direct-key-file "C:\ProgramData\remoe\direct.key"' }
        }
        return $null
    }
    function Start-Process { throw 'Unexpected mutation' }
    . $script -PlanOnly
    Assert ($workerArguments -eq '--direct --bind "0.0.0.0" --port 5000 --direct-key-file "C:\ProgramData\remoe\direct.key"') 'Preserve direct mode and key-file path without reading or rotating a key'
}
# Exercise both manifest generations and corrupted-package rejection with
# synthetic bytes. Never execute fixtures or query any real service.
$fixtureName = 'remoe-update-fixture-' + [guid]::NewGuid().ToString('N')
$fixtureExpected = [IO.Path]::GetFullPath((Join-Path ([IO.Path]::GetTempPath()) $fixtureName))
New-Item -ItemType Directory -Path $fixtureExpected | Out-Null
try {
    Copy-Item -LiteralPath $script -Destination (Join-Path $fixtureExpected 'Update-Host.ps1')
    $dummy = Join-Path $fixtureExpected 'remoe_host.exe'
    [IO.File]::WriteAllBytes($dummy,[Text.Encoding]::ASCII.GetBytes('not executable: updater test fixture'))
    $goodHash = (Get-FileHash -LiteralPath $dummy -Algorithm SHA256).Hash
    $fixtureScript = Join-Path $fixtureExpected 'Update-Host.ps1'
    function Invoke-FixturePlan {
        function Get-CimInstance { param($ClassName,$Filter) return $null }
        function Start-Process { throw 'Unexpected mutation' }
        & $fixtureScript -HostKind AV1 -SignalUrl 'wss://signal.example.com/signal' -PlanOnly
    }
    @{ 'remoe_host.exe'=$goodHash } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $fixtureExpected 'SHA256.json') -Encoding UTF8
    Invoke-FixturePlan
    @(@{path='remoe_host.exe';sha256=$goodHash},@{path='other.txt';sha256=$goodHash}) |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $fixtureExpected 'SHA256.json') -Encoding UTF8
    Invoke-FixturePlan
    [IO.File]::WriteAllBytes($dummy,[Text.Encoding]::ASCII.GetBytes('modified test fixture'))
    $rejected=$false; try { Invoke-FixturePlan } catch { $rejected=$true }
    Assert $rejected 'Reject corrupted binary before mutation'
    $currentHash = (Get-FileHash -LiteralPath $dummy -Algorithm SHA256).Hash
    @(@{path='remoe_host.exe';sha256=$currentHash},@{path='remoe_host.exe';sha256=$currentHash}) |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $fixtureExpected 'SHA256.json') -Encoding UTF8
    $rejected=$false; try { Invoke-FixturePlan } catch { $rejected=$true }
    Assert $rejected 'Reject duplicate binary entries'
    @{path='other.exe';sha256=$currentHash} | ConvertTo-Json |
        Set-Content -LiteralPath (Join-Path $fixtureExpected 'SHA256.json') -Encoding UTF8
    $rejected=$false; try { Invoke-FixturePlan } catch { $rejected=$true }
    Assert $rejected 'Reject missing binary manifest entry'
} finally {
    $resolved = (Resolve-Path -LiteralPath $fixtureExpected).Path
    if ($resolved -ine $fixtureExpected -or (Split-Path -Leaf $resolved) -ne $fixtureName) { throw 'Unsafe test cleanup path' }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
Write-Output 'Host update plan-mode tests passed: new/existing AV1/X264, preserved direct config, both manifest formats, corrupt/duplicate/missing rejection. No services changed.'
