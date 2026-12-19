<#
.SYNOPSIS
  pull-logs-w737.ps1 - Read-only remote log collector across SSH (Channels 1/2) and ADB (Channel 3).

.DESCRIPTION
  Automatically pulls diagnostic logs into gitignored out/diag/logs-<ts>/ without modifying
  or deleting anything on the tablet:
    - SSH mode (Debian v1 or Rescue Linux after GRUB one-shot fallback):
      uname, /proc/cmdline, dmesg, kernel journal, /sys/fs/pstore/*, and W737A_EFI:/w737-logs/*.
    - ADB mode (Phase 1/2 dev builds over USB-C Gadget ADB or Wi-Fi ADB):
      getprop, uname/cmdline, dmesg, logcat -b all -d, /sys/fs/pstore/*, and /data/tombstones/*.

  All remote SSH bash payloads use Base64 so Windows PowerShell 5.1 never mangles quotes.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\pull-logs-w737.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('auto', 'ssh', 'adb')]
    [string]$Mode = 'auto',

    [ValidatePattern('^[A-Za-z0-9._-]+$')]
    [string]$Alias = 'w737',

    [string]$AdbSerial = '',

    [string]$OutRoot = '',

    [switch]$NoRedact
)

$ErrorActionPreference = 'Continue'
Set-StrictMode -Version 2

function ConvertTo-BashBase64([string]$Script) {
    $lf = (($Script -replace "`r`n", "`n") -replace "`r", "`n").TrimEnd("`n") + "`n"
    return [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($lf))
}

function Invoke-SshBash([string]$HostAlias, [string]$BashScript, [int]$ConnectTimeoutSec = 10) {
    $b64 = ConvertTo-BashBase64 $BashScript
    return (& ssh.exe -T -o BatchMode=yes -o "ConnectTimeout=$ConnectTimeoutSec" $HostAlias "echo $b64 | base64 -d | bash")
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $OutRoot) {
    $OutRoot = Join-Path $RepoRoot 'out\diag'
}
$Ts = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
$RunDir = Join-Path $OutRoot "logs-$Ts"
New-Item -ItemType Directory -Path $RunDir -Force | Out-Null
$RunDir = (Resolve-Path -LiteralPath $RunDir).Path
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Save-Utf8([string]$Path, [string]$Content) {
    $norm = (($Content -replace "`r`n", "`n") -replace "`r", "`n")
    [System.IO.File]::WriteAllText($Path, $norm, $Utf8NoBom)
}

function Protect-LogText([string]$Text) {
    if ($NoRedact) { return $Text }
    $r = [regex]::Replace($Text, '(?i)\b([0-9a-f]{2}[:-]){5}[0-9a-f]{2}\b', 'XX:XX:XX:XX:XX:XX')
    $r = [regex]::Replace($r, '(?m)((?:POWER_SUPPLY_SERIAL_NUMBER|ID_SERIAL[A-Z_]*|ro\.serialno|ro\.boot\.serialno|SerialNumber)[ \t]*[=:][ \t]*)[^\r\n \t]+', '$1<redacted>')
    return $r
}

$Collected = @()

# ------------------------------------------------------------------ SSH (Channels 1 & 2)
if ($Mode -eq 'auto' -or $Mode -eq 'ssh') {
    $ProbePrivScript = @'
set -eu
if [ "$(id -u)" -eq 0 ]; then
    echo DIRECT
elif sudo -n true 2>/dev/null; then
    echo SUDO
else
    echo USER
fi
'@
    $SshProbe = (Invoke-SshBash $Alias $ProbePrivScript 5 2>$null | Select-Object -First 1)
    if ($LASTEXITCODE -eq 0 -and $SshProbe) {
        $Priv = if ("$SshProbe".Trim() -eq 'SUDO') { 'sudo -n ' } else { '' }
        $SshDir = Join-Path $RunDir 'ssh'
        New-Item -ItemType Directory -Path $SshDir -Force | Out-Null

        Write-Host "[SSH] Collecting kernel, journal, and pstore logs from '$Alias' ..."
        $IdOut = (Invoke-SshBash $Alias "uname -a`ncat /proc/cmdline`nuptime" 10 2>&1 | Out-String)
        Save-Utf8 (Join-Path $SshDir 'identity.txt') (Protect-LogText $IdOut)

        $DmesgOut = (Invoke-SshBash $Alias "${Priv}dmesg" 10 2>&1 | Out-String)
        Save-Utf8 (Join-Path $SshDir 'dmesg.txt') (Protect-LogText $DmesgOut)

        $JournalOut = (Invoke-SshBash $Alias "${Priv}journalctl -k -b --no-pager -o short-monotonic 2>/dev/null || true" 10 2>&1 | Out-String)
        Save-Utf8 (Join-Path $SshDir 'journal-k.txt') (Protect-LogText $JournalOut)

        $RemoteTar = "/tmp/w737-pstore-$Ts.tar.gz"
        $PackScript = @"
set -eu
stg="/tmp/w737-pstore-$Ts"
mkdir -p "`$stg/pstore" "`$stg/w737-logs"
if [ -d /sys/fs/pstore ]; then
    ${Priv}cp -p /sys/fs/pstore/* "`$stg/pstore/" 2>/dev/null || true
fi
mp="`$(findmnt -rn -t vfat -o TARGET 2>/dev/null | while read -r m; do [ -e "`$m/w737-android-ufs.marker" ] && echo "`$m"; done | head -n 1)"
if [ -n "`$mp" ] && [ -d "`$mp/w737-logs" ]; then
    cp -rp "`$mp/w737-logs/." "`$stg/w737-logs/" 2>/dev/null || true
fi
if [ -n '$Priv' ]; then
    sudo -n chown -R "`$(id -un)" "`$stg" 2>/dev/null || true
fi
tar -C "`$stg" -czf '$RemoteTar' .
${Priv}rm -rf "`$stg"
"@
        Invoke-SshBash $Alias $PackScript 15 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) {
            $LocalPstoreTar = Join-Path $SshDir 'pstore-and-bootlogs.tar.gz'
            & scp.exe -q -o BatchMode=yes "${Alias}:${RemoteTar}" $LocalPstoreTar 2>$null
            Invoke-SshBash $Alias "rm -f '$RemoteTar'" 10 2>$null | Out-Null
            if (Test-Path -LiteralPath $LocalPstoreTar) {
                & tar.exe -xzf $LocalPstoreTar -C $SshDir
                Remove-Item -LiteralPath $LocalPstoreTar -Force
            }
        }
        $Collected += 'ssh'
    }
    elseif ($Mode -eq 'ssh') {
        throw "SSH connection to '$Alias' failed."
    }
}

# ------------------------------------------------------------------ ADB (Channel 3)
if ($Mode -eq 'auto' -or $Mode -eq 'adb') {
    $AdbCmd = Get-Command adb.exe -ErrorAction SilentlyContinue
    $AdbExe = if ($AdbCmd) { $AdbCmd.Source } else { Join-Path $env:LOCALAPPDATA 'Android\Sdk\platform-tools\adb.exe' }
    if (Test-Path -LiteralPath $AdbExe) {
        if ($AdbSerial -and $AdbSerial -match ':') {
            & $AdbExe connect $AdbSerial | Out-Null
        }
        $AdbArgs = if ($AdbSerial) { @('-s', $AdbSerial) } else { @() }
        $State = (& $AdbExe @AdbArgs get-state 2>$null | Select-Object -First 1)
        if ($LASTEXITCODE -eq 0 -and "$State".Trim() -eq 'device') {
            $AdbDir = Join-Path $RunDir 'adb'
            New-Item -ItemType Directory -Path $AdbDir -Force | Out-Null
            Write-Host "[ADB] Collecting logcat, dmesg, pstore, and tombstones ..."

            Save-Utf8 (Join-Path $AdbDir 'identity.txt') (Protect-LogText ((& $AdbExe @AdbArgs shell 'uname -a; cat /proc/cmdline; uptime' 2>&1) | Out-String))
            Save-Utf8 (Join-Path $AdbDir 'getprop.txt') (Protect-LogText ((& $AdbExe @AdbArgs shell getprop 2>&1) | Out-String))
            Save-Utf8 (Join-Path $AdbDir 'dmesg.txt') (Protect-LogText ((& $AdbExe @AdbArgs shell 'dmesg 2>/dev/null || su 0 dmesg' 2>&1) | Out-String))
            Save-Utf8 (Join-Path $AdbDir 'logcat-all.txt') (Protect-LogText ((& $AdbExe @AdbArgs logcat -b all -d 2>&1) | Out-String))

            & $AdbExe @AdbArgs pull /sys/fs/pstore (Join-Path $AdbDir 'pstore') 2>$null | Out-Null
            & $AdbExe @AdbArgs pull /data/tombstones (Join-Path $AdbDir 'tombstones') 2>$null | Out-Null
            $Collected += 'adb'
        }
        elseif ($Mode -eq 'adb') {
            throw "No online ADB device found."
        }
    }
    elseif ($Mode -eq 'adb') {
        throw "adb.exe not found in PATH or $AdbExe."
    }
}

if ($Collected.Count -eq 0) {
    Remove-Item -LiteralPath $RunDir -Recurse -Force -ErrorAction SilentlyContinue
    throw "No reachable diagnostic channel (tried Mode=$Mode, Alias=$Alias)."
}

Write-Host "Collected channels: $($Collected -join ', ') -> $RunDir"
