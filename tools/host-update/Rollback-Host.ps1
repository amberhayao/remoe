[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$BackupDirectory)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Administrator PowerShell is required.' }
$backup = (Resolve-Path -LiteralPath $BackupDirectory).Path
$root = [IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'remoe/backups')) + [IO.Path]::DirectorySeparatorChar
if (-not $backup.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw 'Only backups under Program Files/remoe/backups are accepted.' }
$metadata = Get-Content -LiteralPath (Join-Path $backup 'rollback.json') -Raw | ConvertFrom-Json
if ($metadata.ExecutableName -notin @('remoe_host.exe','remoe_host_x264.exe')) { throw 'Unexpected backup executable.' }
$executable = Join-Path $backup $metadata.ExecutableName
Write-Warning 'Rolling back stops the service and disconnects its clients.'
$process = Start-Process -FilePath $executable -ArgumentList ('--install-service ' + $metadata.WorkerArguments) -Wait -PassThru -NoNewWindow
if ($process.ExitCode -ne 0) { throw "Rollback failed, exit code $($process.ExitCode)." }
Write-Host 'Previous Host restored; verify service and connectivity before removing the update package.'
