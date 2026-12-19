<#
.SYNOPSIS
  w737-winprobe.ps1 - Phase 0.5 READ-ONLY Windows-side probe for Samsung Galaxy Book2 SM-W737PZ.

.DESCRIPTION
  Run on the tablet's Windows 11 from an elevated (Administrator) PowerShell:
      powershell -NoProfile -ExecutionPolicy Bypass -File .\w737-winprobe.ps1 [-OutDir <dir>]

  Collects, without changing anything:
    - device / UEFI identity (no serial numbers), Secure Boot, Fast Startup, RTC-in-UTC setting;
    - BitLocker status and protector TYPES only (the recovery password is never read);
    - disks and partitions with logical/physical sector size and unallocated gaps;
    - BCD firmware / boot manager entries (bcdedit /enum, read-only);
    - SHA-256, size and driver-package version of the W737 firmware blobs in DriverStore
      (hashes only - blobs are never copied; they must not reach the public repo).
  Everything is written below -OutDir, then zipped.
#>
[CmdletBinding()]
param(
    [string]$OutDir = ""
)

$ErrorActionPreference = 'Continue'
Set-StrictMode -Version 2

$ProbeVersion = 1
$Ts = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
if (-not $OutDir) { $OutDir = Join-Path (Get-Location).Path "w737-winprobe-$Ts" }
if (Test-Path -LiteralPath $OutDir) { throw "Output already exists: $OutDir" }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
$Report = Join-Path $OutDir 'report.txt'
$Summary = [ordered]@{}

function Write-Report([string]$Text) {
    $Text | Out-File -FilePath $Report -Append -Encoding utf8
}

function Add-Section([string]$Title) {
    Write-Report "`r`n`r`n########## $Title ##########"
}

function Invoke-Probe([string]$Label, [scriptblock]$Block) {
    Write-Report "`r`n--- $Label"
    try {
        $out = & $Block 2>&1 | Out-String -Width 400
        Write-Report $out
    }
    catch {
        Write-Report ("ERROR: " + $_.Exception.Message)
    }
}

$IsAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
Write-Report "w737-winprobe v$ProbeVersion  started $Ts  admin=$IsAdmin"
if (-not $IsAdmin) {
    Write-Warning "Not elevated: BitLocker, Secure Boot and BCD probes will be incomplete. Re-run as Administrator."
}

# ------------------------------------------------------------------ 1. identity
Add-Section '1. Identity (no serial numbers)'
$cs = Get-CimInstance Win32_ComputerSystem -ErrorAction SilentlyContinue
$bios = Get-CimInstance Win32_BIOS -ErrorAction SilentlyContinue
$os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
Invoke-Probe 'ComputerSystem' { $cs | Select-Object Manufacturer, Model, SystemFamily, SystemSKUNumber, TotalPhysicalMemory | Format-List }
Invoke-Probe 'BIOS/UEFI' { $bios | Select-Object Manufacturer, SMBIOSBIOSVersion, ReleaseDate, SMBIOSMajorVersion, SMBIOSMinorVersion | Format-List }
Invoke-Probe 'OS' { $os | Select-Object Caption, Version, BuildNumber, OSArchitecture | Format-List; "PROCESSOR_ARCHITECTURE=$env:PROCESSOR_ARCHITECTURE" }
if ($cs) { $Summary['MODEL'] = "$($cs.Manufacturer) $($cs.Model) SKU=$($cs.SystemSKUNumber)" }
if ($bios) { $Summary['UEFI_VERSION'] = "$($bios.SMBIOSBIOSVersion)" }
if ($os) { $Summary['WINDOWS'] = "$($os.Caption) $($os.Version) $($os.OSArchitecture)" }

# ------------------------------------------------------------------ 2. Secure Boot / BitLocker / Fast Startup / RTC
Add-Section '2. Secure Boot / BitLocker / Fast Startup / RTC'
$sb = 'unknown'
try { $sb = [string](Confirm-SecureBootUEFI -ErrorAction Stop) } catch { $sb = "error: $($_.Exception.Message)" }
Write-Report "SecureBoot=$sb"
$Summary['SECURE_BOOT'] = $sb

$blSummary = @()
if (Get-Command Get-BitLockerVolume -ErrorAction SilentlyContinue) {
    Invoke-Probe 'BitLocker (protector types only)' {
        Get-BitLockerVolume -ErrorAction Stop | ForEach-Object {
            [pscustomobject]@{
                MountPoint        = $_.MountPoint
                VolumeType        = $_.VolumeType
                VolumeStatus      = $_.VolumeStatus
                ProtectionStatus  = $_.ProtectionStatus
                EncryptionPercent = $_.EncryptionPercentage
                EncryptionMethod  = $_.EncryptionMethod
                KeyProtectorTypes = (@($_.KeyProtector | ForEach-Object { $_.KeyProtectorType }) -join ',')
            }
        } | Format-Table -AutoSize
    }
    try {
        Get-BitLockerVolume -ErrorAction Stop | ForEach-Object {
            $blSummary += "$($_.MountPoint)=$($_.ProtectionStatus)/$($_.VolumeStatus)"
        }
    }
    catch { $blSummary += "error: $($_.Exception.Message)" }
}
else {
    Invoke-Probe 'manage-bde -status' { manage-bde -status }
    $blSummary += 'see report (manage-bde)'
}
$Summary['BITLOCKER'] = ($blSummary -join ' ')

$hiber = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power' -Name HiberbootEnabled -ErrorAction SilentlyContinue)
$Summary['FAST_STARTUP'] = if ($hiber) { "HiberbootEnabled=$($hiber.HiberbootEnabled)" } else { 'unknown' }
$tz = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\TimeZoneInformation' -ErrorAction SilentlyContinue
$rtu = 'absent(=local time)'
if ($tz -and ($tz.PSObject.Properties.Name -contains 'RealTimeIsUniversal')) { $rtu = "$($tz.RealTimeIsUniversal)" }
$Summary['RTC_IS_UTC(RealTimeIsUniversal)'] = $rtu
Invoke-Probe 'Time zone / w32tm' { "TimeZoneKeyName=$($tz.TimeZoneKeyName)"; "RealTimeIsUniversal=$rtu"; w32tm /query /status }

# ------------------------------------------------------------------ 3. disks / partitions / gaps
Add-Section '3. Disks / partitions (sector sizes, gaps)'
$disks = @(Get-Disk -ErrorAction SilentlyContinue)
Invoke-Probe 'Get-Disk' {
    $disks | Select-Object Number, FriendlyName, BusType, PartitionStyle, LogicalSectorSize, PhysicalSectorSize,
    @{n = 'SizeGiB'; e = { [math]::Round($_.Size / 1GB, 2) } } | Format-Table -AutoSize
}
$parts = @(Get-Partition -ErrorAction SilentlyContinue)
$partRows = foreach ($p in $parts) {
    $vol = $null
    try { $vol = $p | Get-Volume -ErrorAction Stop } catch { }
    [pscustomobject]@{
        Disk       = $p.DiskNumber
        Part       = $p.PartitionNumber
        OffsetMiB  = [math]::Round($p.Offset / 1MB, 2)
        SizeMiB    = [math]::Round($p.Size / 1MB, 2)
        GptType    = $p.GptType
        Type       = $p.Type
        Letter     = $p.DriveLetter
        IsSystem   = $p.IsSystem
        IsBoot     = $p.IsBoot
        IsHidden   = $p.IsHidden
        Label      = if ($vol) { $vol.FileSystemLabel } else { '' }
        FileSystem = if ($vol) { $vol.FileSystem } else { '' }
        AllocUnit  = if ($vol) { $vol.AllocationUnitSize } else { '' }
    }
}
$partRows | Export-Csv -NoTypeInformation -Encoding UTF8 -Path (Join-Path $OutDir 'partitions.csv')
Invoke-Probe 'Get-Partition + Get-Volume' { $partRows | Format-Table -AutoSize }

$gapLines = @()
foreach ($d in $disks) {
    if ($d.PartitionStyle -ne 'GPT') { continue }
    $dp = @($parts | Where-Object { $_.DiskNumber -eq $d.Number } | Sort-Object Offset)
    $cursor = [int64]1MB
    foreach ($p in $dp) {
        $gap = [int64]$p.Offset - $cursor
        if ($gap -ge 1MB) { $gapLines += ('disk{0} gap before part{1}: offset {2:N0} MiB, {3:N2} GiB' -f $d.Number, $p.PartitionNumber, ($cursor / 1MB), ($gap / 1GB)) }
        $cursor = [int64]$p.Offset + [int64]$p.Size
    }
    $tail = [int64]$d.Size - $cursor - 1MB
    if ($tail -ge 1MB) { $gapLines += ('disk{0} tail gap: offset {1:N0} MiB, {2:N2} GiB' -f $d.Number, ($cursor / 1MB), ($tail / 1GB)) }
}
Invoke-Probe 'Unallocated gaps >= 1 MiB (approximate)' { if ($gapLines) { $gapLines } else { 'none' } }
$Summary['DISK_SECTORS'] = (($disks | ForEach-Object { "disk$($_.Number):$($_.BusType):L$($_.LogicalSectorSize)/P$($_.PhysicalSectorSize)" }) -join ' ')
$Summary['FREE_GAPS'] = if ($gapLines) { ($gapLines -join ' | ') } else { 'none' }

# ------------------------------------------------------------------ 4. BCD (read-only)
Add-Section '4. BCD (bcdedit /enum, read-only)'
Invoke-Probe 'bcdedit /enum {fwbootmgr} /v' { bcdedit /enum '{fwbootmgr}' /v }
Invoke-Probe 'bcdedit /enum firmware /v' { bcdedit /enum firmware /v }
Invoke-Probe 'bcdedit /enum {bootmgr} /v' { bcdedit /enum '{bootmgr}' /v }
$bcdAll = ''
try { $bcdAll = (bcdedit /enum firmware /v 2>&1 | Out-String) } catch { }
$Summary['BCD_W737_CHAINLOADER'] = if ($bcdAll -match '(?i)w737android') { 'present' } else { 'not-found (or not elevated)' }

# ------------------------------------------------------------------ 5. DriverStore firmware (hashes only)
Add-Section '5. DriverStore firmware blobs (sha256 only, never copied)'
$expected = @(
    'qcadsp850.mbn', 'qccdsp850.mbn', 'qcdsp1v2850.mbn', 'qcdsp2850.mbn', 'qcdsp2850_nm.mbn',
    'qcslpi850.mbn', 'qcvss850.mbn', 'qcwdsp850.mbn', 'wlanmdsp.mbn', 'ipa_fws.elf', 'qcdxkmsuc850.mbn'
)
$discover = @('*.mbn', '*.tlv', '*.jsn', 'msadp*', 'ipa_fws.*', '*.elf')
# Non-expected candidates are only reported from Qualcomm/Samsung/WCN driver packages (keeps the scan small).
$pkgFilter = '^(qc|qcom|qualcomm|sam|wcn|bt)'
$repo = Join-Path $env:windir 'System32\DriverStore\FileRepository'
$infVer = @{}
$blobRows = @()
if (Test-Path -LiteralPath $repo) {
    $files = @(Get-ChildItem -LiteralPath $repo -Recurse -File -Include $discover -ErrorAction SilentlyContinue)
    foreach ($f in $files) {
        $pkg = $f.FullName.Substring($repo.Length + 1).Split('\')[0]
        $isExpected = ($expected -contains $f.Name.ToLowerInvariant())
        if (-not $isExpected -and ($pkg -notmatch $pkgFilter)) { continue }
        if (-not $infVer.ContainsKey($pkg)) {
            $ver = ''
            $inf = Get-ChildItem -LiteralPath (Join-Path $repo $pkg) -Filter '*.inf' -File -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($inf) {
                $m = Select-String -LiteralPath $inf.FullName -Pattern '^\s*DriverVer\s*=\s*(.+)$' -ErrorAction SilentlyContinue | Select-Object -First 1
                if ($m) { $ver = $m.Matches[0].Groups[1].Value.Trim() }
            }
            $infVer[$pkg] = $ver
        }
        $sha = ''
        try { $sha = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant() }
        catch { $sha = 'unreadable: ' + $_.Exception.Message }
        $blobRows += [pscustomobject]@{
            Name      = $f.Name
            Expected  = $isExpected
            Size      = $f.Length
            SHA256    = $sha
            Package   = $pkg
            DriverVer = $infVer[$pkg]
            Path      = $f.FullName
        }
    }
}
$blobRows | Sort-Object Name, Package | Export-Csv -NoTypeInformation -Encoding UTF8 -Path (Join-Path $OutDir 'driverstore-blobs.csv')
Invoke-Probe 'Expected W737 blobs' {
    $blobRows | Where-Object { $_.Expected } | Sort-Object Name | Format-Table Name, Size, SHA256, Package, DriverVer -AutoSize
}
$found = @($blobRows | Where-Object { $_.Expected } | ForEach-Object { $_.Name.ToLowerInvariant() } | Sort-Object -Unique)
$missing = @($expected | Where-Object { $found -notcontains $_ })
$dupes = @($blobRows | Where-Object { $_.Expected } | Group-Object Name | Where-Object { $_.Count -gt 1 } | ForEach-Object { "$($_.Name)x$($_.Count)" })
$Summary['DRIVERSTORE_EXPECTED_FOUND'] = "$($found.Count)/11"
$Summary['DRIVERSTORE_MISSING'] = if ($missing) { $missing -join ',' } else { 'none' }
$Summary['DRIVERSTORE_MULTI_VERSION'] = if ($dupes) { $dupes -join ',' } else { 'none' }
$Summary['DRIVERSTORE_OTHER_CANDIDATES'] = @($blobRows | Where-Object { -not $_.Expected }).Count

# ------------------------------------------------------------------ summary + packaging
Add-Section 'SUMMARY'
$sumLines = $Summary.GetEnumerator() | ForEach-Object { '{0,-34} {1}' -f $_.Key, $_.Value }
$sumLines | Out-File -FilePath (Join-Path $OutDir 'SUMMARY.txt') -Encoding utf8
Write-Report ($sumLines -join "`r`n")

$zip = "$OutDir.zip"
Compress-Archive -Path (Join-Path $OutDir '*') -DestinationPath $zip -Force
$sumLines
Write-Host ''
Write-Host "w737-winprobe: done -> $zip"
