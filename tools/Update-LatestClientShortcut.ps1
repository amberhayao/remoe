[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$ClientExecutable,
    [ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedSha256
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$workspace = Split-Path -Parent $PSScriptRoot
$artifacts = [IO.Path]::GetFullPath((Join-Path $workspace 'artifacts'))
$inputPath = if ([IO.Path]::IsPathRooted($ClientExecutable)) { $ClientExecutable } else { Join-Path $workspace $ClientExecutable }
$target = (Resolve-Path -LiteralPath $inputPath).Path
if (-not (Test-Path -LiteralPath $target -PathType Leaf)) { throw 'Client target must be an existing executable.' }
$prefix = $artifacts + [IO.Path]::DirectorySeparatorChar
if (-not $target.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or [IO.Path]::GetFileName($target) -ine 'remoe_client.exe') {
    throw 'Shortcut target must be a published remoe_client.exe inside this workspace artifacts directory.'
}
if ($ExpectedSha256 -and (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ine $ExpectedSha256) {
    throw 'Client checksum does not match the verified release. Shortcut not changed.'
}
$shortcutPath = Join-Path $artifacts 'remoe-client.lnk'
$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($shortcutPath)
$shortcut.TargetPath = $target
$shortcut.WorkingDirectory = Split-Path -Parent $target
$shortcut.Arguments = ''
$shortcut.Description = 'remoe client - latest published release'
$shortcut.IconLocation = $target + ',0'
$shortcut.WindowStyle = 1
$shortcut.Save()
# Re-open the saved LNK; never claim it updated based only on the in-memory object.
$verified = $shell.CreateShortcut($shortcutPath)
if ($verified.TargetPath -ine $target -or $verified.WorkingDirectory -ine (Split-Path -Parent $target) -or
    $verified.Arguments -ne '' -or -not (Test-Path -LiteralPath $verified.TargetPath -PathType Leaf)) {
    throw 'Saved latest-client shortcut did not verify.'
}
[pscustomobject]@{ Shortcut=$shortcutPath; Target=$verified.TargetPath; WorkingDirectory=$verified.WorkingDirectory }
