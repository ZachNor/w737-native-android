<#
.SYNOPSIS
  run-probe-w737.ps1 - Automated remote runner for Phase 0.5 read-only Linux probe over SSH.

.DESCRIPTION
  Executes tools/phase05/w737-probe.sh on the Galaxy Book2 via 'ssh w737' (Channel 1),
  pulls the resulting archive into local gitignored out/diag/, cleans up /tmp on the tablet,
  extracts the archive, prints SUMMARY.txt, and optionally exports sanitized
  docs/reference/v1-running.dts + docs/reference/v1-running.dtb.sha256 (never committing .dtb).

  Decompiling running.dtb uses local dtc.exe if available, or transparently calls
  'dtc -q -I dtb -O dts -s' on the tablet over SSH and validates that the sanitized DTS
  re-compiles cleanly with dtc. All remote bash payloads use Base64 so Windows PowerShell 5.1
  never mangles quotes.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\run-probe-w737.ps1 -ExportReferenceDts
#>
[CmdletBinding()]
param(
    [ValidatePattern('^[A-Za-z0-9._-]+$')]
    [string]$Alias = "w737",

    [string]$OutRoot = "",

    [switch]$ExportReferenceDts,

    [switch]$NoRedact
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

function ConvertTo-BashBase64([string]$Script) {
    $lf = (($Script -replace "`r`n", "`n") -replace "`r", "`n").TrimEnd("`n") + "`n"
    return [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($lf))
}

function Invoke-SshBash([string]$HostAlias, [string]$BashScript) {
    $b64 = ConvertTo-BashBase64 $BashScript
    return (& ssh.exe -T -o BatchMode=yes $HostAlias "echo $b64 | base64 -d | bash")
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$ProbeScript = Join-Path $RepoRoot 'tools\phase05\w737-probe.sh'
if (-not (Test-Path -LiteralPath $ProbeScript)) {
    throw "Probe script missing: $ProbeScript"
}
if (-not $OutRoot) {
    $OutRoot = Join-Path $RepoRoot 'out\diag'
}
New-Item -ItemType Directory -Path $OutRoot -Force | Out-Null
$OutRoot = (Resolve-Path -LiteralPath $OutRoot).Path

function ConvertTo-SanitizedDts([string]$DtsText) {
    $t = ($DtsText -replace "`r`n", "`n") -replace "`r", "`n"
    # Zero out boot/RNG seeds and UEFI runtime pointers in /chosen while preserving valid DTS syntax.
    $t = [regex]::Replace($t, '(?m)^([ \t]*kaslr-seed[ \t]*=[ \t]*)<[^>]*>;', '$1<0x0 0x0>;')
    $t = [regex]::Replace($t, '(?m)^([ \t]*rng-seed[ \t]*=[ \t]*)\[[^\]]*\];', '$1[00];')
    $t = [regex]::Replace($t, '(?m)^([ \t]*rng-seed[ \t]*=[ \t]*)<[^>]*>;', '$1<0x0>;')
    # Scrub serial numbers and MAC byte arrays if present anywhere in the FDT.
    $t = [regex]::Replace($t, '(?m)^([ \t]*serial-number[ \t]*=[ \t]*)"[^"]*";', '$1"REDACTED";')
    $t = [regex]::Replace($t, '(?m)^([ \t]*(?:local-)?mac-address[ \t]*=[ \t]*)\[[^\]]*\];', '$1[00 00 00 00 00 00];')
    # Scrub filesystem UUIDs / PARTUUIDs and colon-formatted MACs inside bootargs.
    $t = [regex]::Replace($t, '(?i)\b([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\b', '00000000-0000-0000-0000-000000000000')
    $t = [regex]::Replace($t, '(?i)\b([0-9a-f]{2}:){5}[0-9a-f]{2}\b', '00:00:00:00:00:00')
    if (-not $t.EndsWith("`n")) { $t += "`n" }
    return $t
}

Write-Host "[1/5] Checking non-interactive SSH + root access on '$Alias' ..."
$CheckScript = @'
set -eu
if [ "$(id -u)" -eq 0 ]; then
    echo DIRECT
elif sudo -n true 2>/dev/null; then
    echo SUDO
else
    echo NONE
fi
'@
$Mode = (Invoke-SshBash $Alias $CheckScript | Select-Object -First 1)
if ($LASTEXITCODE -ne 0 -or -not $Mode) {
    throw "Cannot connect to '$Alias' in BatchMode. Run tools/diag/setup-ssh-w737.ps1 first."
}
$Mode = "$Mode".Trim()
if ($Mode -eq 'NONE') {
    throw "Connected to '$Alias', but root/passwordless-sudo is unavailable. Re-run setup-ssh-w737.ps1."
}

$Ts = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
$RunName = "w737-probe-$Ts"
$LocalRunDir = Join-Path $OutRoot $RunName
New-Item -ItemType Directory -Path $LocalRunDir -Force | Out-Null

$RemoteScript = "/tmp/$RunName.sh"
$RemoteOut = "/tmp/$RunName"
$RemoteTar = "/tmp/$RunName.tar.gz"
$ExtraFlag = if ($NoRedact) { "--no-redact" } else { "" }

Write-Host "[2/5] Uploading w737-probe.sh to ${Alias}:${RemoteScript} ..."
& scp.exe -q -o BatchMode=yes $ProbeScript "${Alias}:${RemoteScript}"
if ($LASTEXITCODE -ne 0) {
    throw "scp upload failed (exit code $LASTEXITCODE)."
}

try {
    Write-Host "[3/5] Running read-only Phase 0.5 probe on tablet ..."
    $RunPrefix = if ($Mode -eq 'DIRECT') { "" } else { "sudo -n " }
    $ExecScript = @"
set -eu
${RunPrefix}bash '$RemoteScript' -o '$RemoteOut' $ExtraFlag
if [ '$Mode' = 'SUDO' ]; then
    sudo -n chown "`$(id -un)" '$RemoteTar'
fi
"@
    Invoke-SshBash $Alias $ExecScript | ForEach-Object { Write-Host "      $_" }
    if ($LASTEXITCODE -ne 0) {
        throw "Remote w737-probe.sh failed (exit code $LASTEXITCODE)."
    }

    $LocalTar = Join-Path $LocalRunDir "$RunName.tar.gz"
    Write-Host "[4/5] Pulling $RemoteTar -> $LocalTar ..."
    & scp.exe -q -o BatchMode=yes "${Alias}:${RemoteTar}" $LocalTar
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $LocalTar)) {
        throw "scp download failed (exit code $LASTEXITCODE)."
    }
}
finally {
    $CleanPrefix = if ($Mode -eq 'DIRECT') { "" } else { "sudo -n " }
    $CleanScript = @"
set -eu
${CleanPrefix}rm -rf '$RemoteOut' '$RemoteTar' '$RemoteScript'
"@
    Invoke-SshBash $Alias $CleanScript 2>$null | Out-Null
}

Write-Host "[5/5] Extracting probe bundle into $LocalRunDir ..."
& tar.exe -xzf (Join-Path $LocalRunDir "$RunName.tar.gz") -C $LocalRunDir
if ($LASTEXITCODE -ne 0) {
    throw "tar extraction failed (exit code $LASTEXITCODE)."
}

$ExtractedDir = Join-Path $LocalRunDir $RunName
$SummaryFile = Join-Path $ExtractedDir 'SUMMARY.txt'
if (-not (Test-Path -LiteralPath $SummaryFile)) {
    throw "Expected SUMMARY.txt not found in $ExtractedDir"
}

if ($ExportReferenceDts) {
    $RunningDtb = Join-Path $ExtractedDir 'running.dtb'
    if (Test-Path -LiteralPath $RunningDtb) {
        $RefDir = Join-Path $RepoRoot 'docs\reference'
        New-Item -ItemType Directory -Path $RefDir -Force | Out-Null
        $Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

        $Sha = (Get-FileHash -LiteralPath $RunningDtb -Algorithm SHA256).Hash.ToLowerInvariant()
        $ShaOut = Join-Path $RefDir 'v1-running.dtb.sha256'
        [System.IO.File]::WriteAllText($ShaOut, "$Sha  v1-running.dtb`n", $Utf8NoBom)

        $RawDts = ""
        $LocalDtc = Get-Command dtc.exe -ErrorAction SilentlyContinue
        if ($LocalDtc) {
            Write-Host "      Decompiling running.dtb with local dtc.exe (-I dtb -O dts -s) ..."
            $RawDts = ((& $LocalDtc.Source -q -I dtb -O dts -s $RunningDtb) -join "`n")
            if ($LASTEXITCODE -ne 0 -or -not $RawDts) {
                throw "Local dtc.exe decompile failed (exit code $LASTEXITCODE)."
            }
        }
        else {
            Write-Host "      Decompiling running.dtb via remote 'dtc -q -I dtb -O dts -s' on '$Alias' ..."
            $RemoteDtb = "/tmp/w737-ref-$Ts.dtb"
            $RemoteDts = "/tmp/w737-ref-$Ts.dts"
            $LocalTmpDts = Join-Path $LocalRunDir 'raw-from-dtc.dts'
            try {
                & scp.exe -q -o BatchMode=yes $RunningDtb "${Alias}:${RemoteDtb}"
                if ($LASTEXITCODE -ne 0) { throw "scp upload of running.dtb failed." }
                $DtcScript = @"
set -eu
command -v dtc >/dev/null 2>&1
dtc -q -I dtb -O dts -s -o '$RemoteDts' '$RemoteDtb'
"@
                Invoke-SshBash $Alias $DtcScript | Out-Null
                if ($LASTEXITCODE -ne 0) { throw "Remote dtc decompile failed." }
                & scp.exe -q -o BatchMode=yes "${Alias}:${RemoteDts}" $LocalTmpDts
                if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $LocalTmpDts)) {
                    throw "scp download of decompiled DTS failed."
                }
                $RawDts = [System.IO.File]::ReadAllText($LocalTmpDts)
            }
            finally {
                Invoke-SshBash $Alias "rm -f '$RemoteDtb' '$RemoteDts'" 2>$null | Out-Null
            }
        }

        $CleanDts = ConvertTo-SanitizedDts $RawDts
        $DtsOut = Join-Path $RefDir 'v1-running.dts'
        [System.IO.File]::WriteAllText($DtsOut, $CleanDts, $Utf8NoBom)

        # Round-trip syntax check via dtc so sanitized DTS is guaranteed compilable.
        $RemoteVerifyDts = "/tmp/w737-verify-$Ts.dts"
        try {
            & scp.exe -q -o BatchMode=yes $DtsOut "${Alias}:${RemoteVerifyDts}"
            if ($LASTEXITCODE -eq 0) {
                Invoke-SshBash $Alias "set -eu; dtc -q -I dts -O dtb -o /dev/null '$RemoteVerifyDts'" | Out-Null
                if ($LASTEXITCODE -ne 0) {
                    throw "Sanitized DTS failed dtc syntax validation!"
                }
            }
        }
        finally {
            Invoke-SshBash $Alias "rm -f '$RemoteVerifyDts'" 2>$null | Out-Null
        }

        Write-Host "      Exported & dtc-verified sanitized DTS -> $DtsOut"
        Write-Host "      Exported DTB SHA-256                  -> $ShaOut ($Sha)"
    }
    else {
        Write-Warning "running.dtb missing in probe archive; skipped reference DTS export."
    }
}

Write-Host ""
Write-Host "==================== PROBE SUMMARY ===================="
Get-Content -LiteralPath $SummaryFile
Write-Host "======================================================="
Write-Host "Local probe bundle: $ExtractedDir"
