<#
.SYNOPSIS
  run-backup-w737.ps1 - Automated read-only insurance backup of W737 GPT, LUNs 1..5, and W737A_EFI.

.DESCRIPTION
  Runs tools/phase05/w737-backup.sh on Galaxy Book2 over keyless SSH ('Host w737'), pulls
  the archive to gitignored out/diag/backup/w737-backup-<ts>/, removes /tmp staging files on
  the tablet in finally, extracts locally, and verifies EVERY file against SHA256SUMS using
  Windows Get-FileHash.

  SECURITY: out/diag/backup/ contains live NVRAM (sde) and Modem EFS (sdf) and MUST NEVER
  be committed to Git.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\run-backup-w737.ps1
#>
[CmdletBinding()]
param(
    [ValidatePattern('^[A-Za-z0-9._-]+$')]
    [string]$Alias = "w737",

    [string]$OutRoot = ""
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
$BackupScript = Join-Path $RepoRoot 'tools\phase05\w737-backup.sh'
if (-not (Test-Path -LiteralPath $BackupScript)) {
    throw "Backup script missing: $BackupScript"
}
if (-not $OutRoot) {
    $OutRoot = Join-Path $RepoRoot 'out\diag\backup'
}
New-Item -ItemType Directory -Path $OutRoot -Force | Out-Null
$OutRoot = (Resolve-Path -LiteralPath $OutRoot).Path

Write-Host "[1/6] Checking non-interactive SSH + root access on '$Alias' ..."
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
    throw "Connected to '$Alias', but root/passwordless-sudo is unavailable."
}

$Ts = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
$RunName = "w737-backup-$Ts"
$LocalRunDir = Join-Path $OutRoot $RunName
New-Item -ItemType Directory -Path $LocalRunDir -Force | Out-Null

$RemoteScript = "/tmp/$RunName.sh"
$RemoteOut = "/tmp/$RunName"
$RemoteTar = "/tmp/$RunName.tar.gz"

Write-Host "[2/6] Uploading w737-backup.sh to ${Alias}:${RemoteScript} ..."
& scp.exe -q -o BatchMode=yes $BackupScript "${Alias}:${RemoteScript}"
if ($LASTEXITCODE -ne 0) {
    throw "scp upload failed (exit code $LASTEXITCODE)."
}

try {
    Write-Host "[3/6] Running read-only backup on tablet (GPT sda..sdf, LUN 1..5 raw ~348 MiB, W737A_EFI) ..."
    $RunPrefix = if ($Mode -eq 'DIRECT') { "" } else { "sudo -n " }
    $ExecScript = @"
set -eu
${RunPrefix}bash '$RemoteScript' -o '$RemoteOut'
if [ '$Mode' = 'SUDO' ]; then
    sudo -n chown "`$(id -un)" '$RemoteTar'
fi
"@
    Invoke-SshBash $Alias $ExecScript | ForEach-Object { Write-Host "      $_" }
    if ($LASTEXITCODE -ne 0) {
        throw "Remote w737-backup.sh failed (exit code $LASTEXITCODE)."
    }

    $LocalTar = Join-Path $LocalRunDir "$RunName.tar.gz"
    Write-Host "[4/6] Pulling $RemoteTar -> $LocalTar ..."
    & scp.exe -q -o BatchMode=yes "${Alias}:${RemoteTar}" $LocalTar
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $LocalTar)) {
        throw "scp download failed (exit code $LASTEXITCODE)."
    }
}
finally {
    $CleanPrefix = if ($Mode -eq 'DIRECT') { "" } else { "sudo -n " }
    Invoke-SshBash $Alias "${CleanPrefix}rm -rf '$RemoteOut' '$RemoteTar' '$RemoteScript'" 2>$null | Out-Null
}

Write-Host "[5/6] Extracting backup bundle locally ..."
& tar.exe -xzf (Join-Path $LocalRunDir "$RunName.tar.gz") -C $LocalRunDir
if ($LASTEXITCODE -ne 0) {
    throw "tar extraction failed (exit code $LASTEXITCODE)."
}

$ExtractedDir = Join-Path $LocalRunDir $RunName
$SumsFile = Join-Path $ExtractedDir 'SHA256SUMS'
if (-not (Test-Path -LiteralPath $SumsFile)) {
    throw "SHA256SUMS missing in $ExtractedDir"
}

Write-Host "[6/6] Verifying every file against SHA256SUMS on Windows ..."
$Lines = @(Get-Content -LiteralPath $SumsFile | Where-Object { $_.Trim().Length -gt 0 })
if ($Lines.Count -eq 0) {
    throw "SHA256SUMS is empty!"
}

$VerifiedCount = 0
foreach ($Line in $Lines) {
    if ($Line -notmatch '^([0-9a-fA-F]{64})\s+\*?(.+)$') {
        throw "Malformed SHA256SUMS line: $Line"
    }
    $ExpectedHash = $Matches[1].ToLowerInvariant()
    $RelPath = $Matches[2].Trim()
    $TargetPath = Join-Path $ExtractedDir ($RelPath -replace '/', '\')
    if (-not (Test-Path -LiteralPath $TargetPath)) {
        throw "Missing file listed in SHA256SUMS: $RelPath"
    }
    $ActualHash = (Get-FileHash -LiteralPath $TargetPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($ActualHash -ne $ExpectedHash) {
        throw "SHA-256 mismatch for ${RelPath}: expected=$ExpectedHash actual=$ActualHash"
    }
    $VerifiedCount++
}

$GptBins = @(Get-ChildItem -LiteralPath (Join-Path $ExtractedDir 'gpt') -Filter 'gpt-*.bin' -File)
if ($GptBins.Count -ne 6) {
    throw "Expected 6 GPT binary backups, found $($GptBins.Count)."
}

$LunImgs = @(Get-ChildItem -LiteralPath (Join-Path $ExtractedDir 'luns') -File | Where-Object { $_.Name -match '-lun[1-5]\.img$' })
if ($LunImgs.Count -ne 5) {
    throw "Expected 5 LUN raw images (lun1..lun5), found $($LunImgs.Count)."
}
$LunBytes = ($LunImgs | Measure-Object -Property Length -Sum).Sum
if ([int64]$LunBytes -ne 364904448) {
    throw "Unexpected total LUN 1..5 size: got $LunBytes bytes, expected 364904448 bytes (348 MiB)."
}

$GrubCfg = Join-Path $ExtractedDir 'w737a_efi\EFI\BOOT\grub.cfg'
if (-not (Test-Path -LiteralPath $GrubCfg)) {
    throw "Expected W737A_EFI grub.cfg missing: $GrubCfg"
}

Write-Host ""
Write-Host "BACKUP VERIFIED: $VerifiedCount files matched SHA256SUMS"
Write-Host "  GPT tables : $($GptBins.Count) files (sda..sdf)"
Write-Host ("  LUN images : {0} files (lun1..lun5, {1:N0} bytes / 348 MiB)" -f $LunImgs.Count, $LunBytes)
Write-Host "  W737A_EFI  : EFI/ + w737-boot/*.dtb + ALL_ESP_FILES.sha256"
Write-Host "  Location   : $ExtractedDir (gitignored)"
