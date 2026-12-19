<#
.SYNOPSIS
  setup-ssh-w737.ps1 - One-time keyless SSH setup from this Windows PC to Galaxy Book2 (SM-W737PZ).

.DESCRIPTION
  Configures Channel 1 of Zero-Manual-Log-Hunting (see AGENTS.md section 5):
    1. Generates a dedicated Ed25519 key at ~/.ssh/id_ed25519_w737 (if absent).
    2. Writes/updates the 'Host w737' alias block in ~/.ssh/config (UTF-8 without BOM, LF).
    3. Pushes the public key to the tablet and (unless root or -SkipSudoSetup) configures
       /etc/sudoers.d/90-w737-diag validated via visudo so automated read-only probes can run
       non-interactively without password prompts.
    4. Verifies BatchMode SSH and non-interactive root capability end-to-end.

  All remote bash payloads are sent Base64-encoded so Windows PowerShell 5.1 never strips
  inner double quotes when invoking ssh.exe.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\setup-ssh-w737.ps1 -HostIp 192.168.1.50 -User user
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$HostIp,

    [string]$User = "",

    [ValidateRange(1, 65535)]
    [int]$Port = 22,

    [ValidatePattern('^[A-Za-z0-9._-]+$')]
    [string]$Alias = "w737",

    [switch]$ResetHostKey,

    [switch]$SkipSudoSetup
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

function ConvertTo-BashBase64([string]$Script) {
    $lf = (($Script -replace "`r`n", "`n") -replace "`r", "`n").TrimEnd("`n") + "`n"
    return [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($lf))
}

$HostIp = $HostIp.Trim()
if ($HostIp -notmatch '^[A-Za-z0-9._:-]+$') {
    throw "Invalid HostIp '$HostIp'."
}

if (-not $User) {
    $inputUser = Read-Host "Enter SSH username on Galaxy Book2 (default: user)"
    $User = if ($inputUser.Trim()) { $inputUser.Trim() } else { "user" }
}
if ($User -notmatch '^[A-Za-z0-9._-]+$') {
    throw "Invalid SSH username '$User'."
}

foreach ($bin in @('ssh.exe', 'scp.exe', 'ssh-keygen.exe')) {
    if (-not (Get-Command $bin -ErrorAction SilentlyContinue)) {
        throw "Required Windows OpenSSH binary '$bin' not found in PATH."
    }
}

$SshDir = Join-Path $HOME '.ssh'
if (-not (Test-Path -LiteralPath $SshDir)) {
    New-Item -ItemType Directory -Path $SshDir -Force | Out-Null
}

$KeyPath = Join-Path $SshDir 'id_ed25519_w737'
$PubKeyPath = "$KeyPath.pub"

if (-not (Test-Path -LiteralPath $KeyPath) -or -not (Test-Path -LiteralPath $PubKeyPath)) {
    if (Test-Path -LiteralPath $KeyPath) { Remove-Item -LiteralPath $KeyPath -Force }
    if (Test-Path -LiteralPath $PubKeyPath) { Remove-Item -LiteralPath $PubKeyPath -Force }
    $comment = ("w737-diag@" + ($env:COMPUTERNAME -replace '[^A-Za-z0-9._-]', ''))
    Write-Host "[1/4] Generating Ed25519 key at $KeyPath ..."
    # In Windows PowerShell 5.1, '""' passes a literal empty passphrase to native ssh-keygen.exe.
    & ssh-keygen.exe -q -t ed25519 -N '""' -C $comment -f $KeyPath
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $PubKeyPath)) {
        throw "ssh-keygen failed (exit code $LASTEXITCODE)."
    }
}
else {
    Write-Host "[1/4] Reusing existing SSH key at $KeyPath"
}

$PubKey = ([System.IO.File]::ReadAllText($PubKeyPath)).Trim()
if ($PubKey -notmatch '^ssh-ed25519\s+[A-Za-z0-9+/=]+(\s+[A-Za-z0-9._@-]+)?$') {
    throw "Unexpected public key format in $PubKeyPath"
}

if ($ResetHostKey) {
    Write-Host "      Removing stale known_hosts entries for $HostIp ..."
    & ssh-keygen.exe -R $HostIp 2>$null | Out-Null
    if ($Port -ne 22) {
        & ssh-keygen.exe -R ("[{0}]:{1}" -f $HostIp, $Port) 2>$null | Out-Null
    }
}

# Write ~/.ssh/config as UTF-8 without BOM + LF (OpenSSH rejects UTF-8 BOM on line 1).
$ConfigPath = Join-Path $SshDir 'config'
$BeginMarker = "# >>> w737-native-android diag ($Alias) >>>"
$EndMarker = "# <<< w737-native-android diag ($Alias) <<<"
$KeyForConfig = "~/.ssh/id_ed25519_w737"

$BlockLines = @(
    $BeginMarker,
    "Host $Alias",
    "    HostName $HostIp",
    "    User $User",
    "    Port $Port",
    "    IdentityFile $KeyForConfig",
    "    IdentitiesOnly yes",
    "    ServerAliveInterval 15",
    "    ServerAliveCountMax 3",
    "    ConnectTimeout 10",
    "    StrictHostKeyChecking accept-new",
    $EndMarker
)
$BlockText = ($BlockLines -join "`n")

$Existing = ""
if (Test-Path -LiteralPath $ConfigPath) {
    $Existing = [System.IO.File]::ReadAllText($ConfigPath)
    if ($Existing.Length -gt 0 -and [int][char]$Existing[0] -eq 0xFEFF) {
        $Existing = $Existing.Substring(1)
    }
    $Existing = $Existing -replace "`r`n", "`n"
}

$Pattern = "(?ms)^" + [regex]::Escape($BeginMarker) + ".*?^" + [regex]::Escape($EndMarker) + "\n?"
if ($Existing -match $Pattern) {
    $Updated = [regex]::Replace($Existing, $Pattern, ($BlockText + "`n"))
}
elseif ($Existing.Trim().Length -gt 0) {
    $Updated = $Existing.TrimEnd() + "`n`n" + $BlockText + "`n"
}
else {
    $Updated = $BlockText + "`n"
}

$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($ConfigPath, $Updated, $Utf8NoBom)
Write-Host "[2/4] Updated SSH alias 'Host $Alias' -> ${User}@${HostIp}:${Port} in $ConfigPath"

$WantSudo = if ($SkipSudoSetup -or $User -eq 'root') { '0' } else { '1' }
$RemoteSetupScript = @"
set -eu
umask 077
mkdir -p ~/.ssh
touch ~/.ssh/authorized_keys
chmod 700 ~/.ssh
chmod 600 ~/.ssh/authorized_keys
if ! grep -qxF '$PubKey' ~/.ssh/authorized_keys; then
    printf '%s\n' '$PubKey' >> ~/.ssh/authorized_keys
fi
if [ '$WantSudo' = '1' ] && [ "`$(id -u)" -ne 0 ] && ! sudo -n true 2>/dev/null; then
    echo '[w737-diag] Configuring passwordless sudo (/etc/sudoers.d/90-w737-diag) for automated read-only probes...'
    tmp="/tmp/90-w737-diag.`$`$"
    printf '%s ALL=(ALL) NOPASSWD: ALL\n' '$User' > "`$tmp"
    sudo visudo -cf "`$tmp" >/dev/null
    sudo install -m 0440 -o root -g root "`$tmp" /etc/sudoers.d/90-w737-diag
    rm -f "`$tmp"
fi
"@
$SetupB64 = ConvertTo-BashBase64 $RemoteSetupScript
# Zero quotes in ssh.exe remote command string; runs via temp file so TTY stdin stays attached for sudo.
$TtyRunner = "echo $SetupB64 | base64 -d > /tmp/.w737-setup.`$`$ && bash /tmp/.w737-setup.`$`$; rc=`$?; rm -f /tmp/.w737-setup.`$`$; exit `$rc"

Write-Host "[3/4] Connecting to ${User}@${HostIp}:${Port} (enter tablet password once if prompted) ..."
& ssh.exe -t -p $Port -o StrictHostKeyChecking=accept-new -i $KeyPath "${User}@${HostIp}" $TtyRunner
if ($LASTEXITCODE -ne 0) {
    throw "Remote key/sudo setup failed (ssh exit code $LASTEXITCODE)."
}

Write-Host "[4/4] Verifying non-interactive BatchMode SSH via 'ssh $Alias' ..."
$VerifyScript = @'
set -eu
printf 'USER=%s\nUID=%s\nUNAME=%s\n' "$(id -un)" "$(id -u)" "$(uname -srm)"
if [ "$(id -u)" -eq 0 ]; then
    echo 'ROOT_ACCESS=direct'
elif sudo -n true 2>/dev/null; then
    echo 'ROOT_ACCESS=sudo-nopasswd'
else
    echo 'ROOT_ACCESS=missing'
fi
'@
$VerifyB64 = ConvertTo-BashBase64 $VerifyScript
$VerifyOut = & ssh.exe -T -o BatchMode=yes $Alias "echo $VerifyB64 | base64 -d | bash"
if ($LASTEXITCODE -ne 0) {
    throw "BatchMode verification failed (exit code $LASTEXITCODE)."
}

$VerifyOut | ForEach-Object { Write-Host "      $_" }
if (($VerifyOut -join "`n") -match 'ROOT_ACCESS=missing') {
    Write-Warning "Keyless SSH works, but sudo still requires a password. Re-run without -SkipSudoSetup or use -User root so w737-probe.sh can run non-interactively."
}
else {
    Write-Host ""
    Write-Host "READY: 'ssh $Alias' is connected and ready for automated Phase 0.5 probing."
}
