[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Path)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$full = [IO.Path]::GetFullPath($Path)
if (Test-Path -LiteralPath $full) { throw 'Refusing to overwrite an existing key. Reuse it or choose a new path.' }
$parent = Split-Path -Parent $full
if (-not (Test-Path -LiteralPath $parent -PathType Container)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
New-Item -ItemType File -Path $full | Out-Null
# Apply a private ACL before writing any secret bytes. SYSTEM is needed by Host services.
$acl = New-Object Security.AccessControl.FileSecurity
$acl.SetAccessRuleProtection($true, $false)
$current = [Security.Principal.WindowsIdentity]::GetCurrent().User
$acl.SetOwner($current)
foreach ($sid in @($current.Value, 'S-1-5-18', 'S-1-5-32-544') | Select-Object -Unique) {
    $identity = New-Object Security.Principal.SecurityIdentifier($sid)
    $rule = New-Object Security.AccessControl.FileSystemAccessRule($identity, 'FullControl', 'Allow')
    $acl.AddAccessRule($rule)
}
Set-Acl -LiteralPath $full -AclObject $acl
$bytes = New-Object byte[] 32
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
$key = -join ($bytes | ForEach-Object { $_.ToString('x2') })
[IO.File]::WriteAllText($full, $key, [Text.Encoding]::ASCII)
[Array]::Clear($bytes, 0, $bytes.Length)
$key = $null
Write-Host "Created private direct key: $full"
Write-Host 'Transfer this key securely to the trusted client. Never upload it with logs or release packages.'
