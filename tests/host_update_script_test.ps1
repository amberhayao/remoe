param([Parameter(Mandatory=$true)][string]$PackageDirectory)
$ErrorActionPreference='Stop'
$package=(Resolve-Path -LiteralPath $PackageDirectory).Path
$script=Join-Path $package 'Update-Host.ps1'
function Assert($Condition, [string]$Message) { if(-not $Condition) { throw $Message } }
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
    . $script -PlanOnly
    Assert ($HostKind -eq 'X264' -and $serviceName -eq 'remoe-host-x264') 'Auto-detect X264'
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
Write-Output 'Host update plan-mode tests passed without installing/stopping services.'
