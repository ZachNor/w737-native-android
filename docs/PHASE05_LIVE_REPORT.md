# Phase 0.5 Live Hardware Probe Report (`SM-W737PZ`)

- **Timestamp (UTC):** `2026-12-19T16:46:47Z`
- **Channel:** Channel 1 (`tools/diag/run-probe-w737.ps1 -ExportReferenceDts` over `ssh w737`, strictly read-only)
- **Redaction:** All MAC addresses, serial numbers, and filesystem/partition UUIDs stripped; no proprietary firmware blobs copied.

---

## 1. Executive Verdict on Previously `[I]` / `UNVERIFIED` Items

| Item | Previous State | Live Hardware Finding (`[C]`) | Impact on Phase 1 & 2 Design |
|---|---|---|---|
| **UFS Logical/Physical Sector Size** | `[I]` | **4096 / 4096 bytes** across all 6 UFS LUNs (`sda`..`sdf`); both `sda1` (Win ESP) and `sda5` (`W737A_EFI`) use **FAT32 4096 B/sector** | Every ext4/erofs/f2fs/FAT (`-S 4096`) image and `lpmake --block-size=4096` must be 4K-native. |
| **UFS 6-LUN Mapping (`KLUDG4U1EA-B0C1`)** | Assumed LUN 2 = main (`gb2-hw` udev comment) | **LUN 0 (`sda`, 118.8 GiB) is main storage!** LUN 1 (`sdb`, 8M) = XBL A; LUN 2 (`sdc`, 8M) = XBL B; LUN 3 (`sdd`, 12M) = `cdt`/`ddr`; LUN 4 (`sde`, 256M) = TZ/AOP/HYP/DEVCFG/UEFI_BS_NV/MSADP; LUN 5 (`sdf`, 64M) = Modem EFS | Critical fix for `w737-backup.sh` and Android `ueventd`/fstab: backup dumps LUNs **1..5** (total 348 MiB), never raw-dumping 118.8 GiB LUN 0. |
| **Windows 11 `C:` (`sda3`) Encryption** | Unknown (BitLocker?) | **`blkid` `TYPE="ntfs"` (unencrypted NTFS, 87.4 GiB)**; Secure Boot disabled (`linux,uefi-secure-boot = <0x02>`) | Installer can mount `/dev/sda3` read-only directly on-device to extract the 11 DriverStore blobs without needing Windows-side scripts. |
| **Kryo 385 AArch32 EL0** | `[I]` | **`CPU features: detected: 32-bit EL0 Support` & `32-bit EL1 Support`** (`CONFIG_COMPAT=y`, 4x Silver `0x517f803c` + 4x Gold `0x516f802d`) | Kernel keeps `CONFIG_COMPAT=y`; LineageOS userspace can support 64-bit primary + 32-bit secondary Zygote if needed (or 64-bit-only to save RAM on 4 GB). |
| **`ramoops` / `pstore` Region** | `[I]` | `ramoops@bfe00000` (`0xbfe00000..0xbfefffff`, 1 MiB `nomap`, `record=256K`, `console=512K`) is `reserved` in `/proc/iomem` and active (`ramoops: using 0x100000@0xbfe00000`) | Reuse `ramoops@bfe00000` directly in Phase 1 (`CONFIG_PSTORE_RAM=y`, `CONFIG_PSTORE_CONSOLE=y`, `CONFIG_PSTORE_PMSG=y`). Only panic retention across warm/cold reset remains for guarded experiment **E1**. |
| **RTC (`rtc-pm8xxx`) & UEFI Runtime** | `UNVERIFIED` | `rtc0` (`c440000.spmi:pmic@0:rtc@6000`) counts from epoch (`1970-01-01 02:13:38` at boot) and **lacks `allow-set-time` in DT**. UEFI `P02AHF.005.190624.WY.1542` logs corrupt `EFI Memory Attributes table version -1347440721` | **Lock `efi=noruntime` permanently on all GRUB entries** (removal experiment cancelled). Group `rtc@6000` `allow-set-time` + `pstore` panic test into one controlled run at the start of Phase 1; prepare Android `/data/vendor/time` offset fallback if TZ blocks writes. |
| **Active v1 Kernel & DTB** | `[I]` | Running `6.12.118-w737-dmabuf` + `w737-hotplug.dtb` (`7f1db456...`); live FDT exported to `docs/reference/v1-running.dts` | `docs/reference/v1-running.dts` is now locked as text diff oracle for Phase 1 `dt-compare.sh`. |
| **Touchscreen, S Pen & Vol+ GPIO** | `[I]` | Touch = Synaptics `hid-over-i2c 06CB:5810` (`11-0020`, `INPUT_PROP_DIRECT`) powered by **PM8998 GPIO 18**; S Pen = Wacom `w9013 2D1F:005D` (`15-0009`); **Vol+ = PM8998 GPIO 6 (active-low, 30uA pull-up)** | Replace `gb2-touch-power` and binary `gb2-volup` daemon purely in DT (`regulator-fixed` on PM8998 GPIO 18 + `gpio-keys` `KEY_VOLUMEUP` on PM8998 GPIO 6). |
| **Sensors & Cameras** | `[I]` | Sensors behind SLPI SSC (`svc 400`, `node 9 port 12` + `hexagonrpcd-sdsp`) = **`LSM6DSM` (Accel/Gyro)** + **`AK0991x` (Mag)**, no ALS; Rear cam = **`s5k4h5yc` (`16-0037`) + `dw9807-vcm` (`16-000c`)**; Front cam = **`s5k5e3yx` (`17-0010`)** | Native C++ Sensors HAL targets `LSM6DSM` + `AK0991x` via QRTR `svc 400` + FastRPC registry; both camera sensors identified for Phase 2+. |
| **USB-C PD/Mux & Charger/Battery** | `[I]` | Dual **`S2MM005` (`hw=7.0.0.2`) + `SM5508`** (`12-0033` port0 + `PTN36502` `12-001a` mux; `0-0033` port1); Charger = **`ISL9238` (`7-0009`)**; Battery = **`SDI 4404D61` (`7-000b`)** | Exact driver set confirmed: `gb2_usbc.c@9e2d524` (+ `USBCPATCH` + `USBCPAST`), `gb2-charger.c@9e2d524`, mainline `sbs-battery`. |
| **`qcrypto` / `ipa` / SoundWire Quirks** | `[I]` | `qcrypto` causes Asynchronous SError panic on `xts-aes-qce` self-test; `ipa` 3.5.1 lacks stable reset; `wcd934x-soundwire` runtime-suspend fails `SCP_STAT` with `-EIO` | Hard-disable `CONFIG_CRYPTO_DEV_QCE=n` & `CONFIG_QCOM_IPA=n`; add `ufs-qcom` clkgate quirk and SoundWire `pm_runtime_forbid` quirk in Phase 1 kernel. |

---

## 2. Firmware & DTB SHA-256 Baseline (Recorded for `sources.lock` / Installer Verification)

### Device-specific firmware (`/lib/firmware/qcom/sdm850/samsung/w737/`)

| File | Size (bytes) | SHA-256 |
|---|---:|---|
| `ipa_fws.elf` | 33,088 | `c3ebf4d6191a09d661ad3ea7c0dde823f13765c93d9d22f5d6d56f1ef670a39a` |
| `msadp` / `msadp.mdt` (from `sde6`) | 262,144 | `8a39d2abd3999ab73c34db2476849cddf303ce389b35826850f9a700589b4a90` |
| `qcadsp850.mbn` | 10,819,684 | `852a27951da525bb5988551bdcb35558750f3ef3d251d217b3a8d336d58a8254` |
| `qccdsp850.mbn` | 2,717,204 | `11d49daaa8cc0fe5d699185ce38a656766d0e912cbc68faa8ebb605bb7d53dee` |
| `qcdsp1v2850.mbn` | 238,304 | `99ba0b0f316f34f73150aaebbb69ce0290b5793a08fac70bad6efbfcee8f3868` |
| `qcdsp2850.mbn` | 62,685,392 | `1a65922a767e5a926ab32d46b4de3fbe2ff6d1d35aa9b7f93fbc2706ca96f17c` |
| `qcdsp2850_nm.mbn` | 5,660,880 | `2df9dc434793911d18fd1f57363951af08822ed151305cdbfb527ceec69cecf6` |
| `qcdxkmsuc850.mbn` (`a630_zap.mbn`) | 14,240 | `5d582357d74522ea64c73ff6e2c42287661f344a679bb62ae0217f3dd9ca8dd5` |
| `qcslpi850.mbn` | 6,783,124 | `95c9358b158b9aba7226842c83e52274ca1eea75c685ae16cb601f2f7a27ddcf` |
| `qcvss850.mbn` | 896,916 | `1e36a269697c9ce5115f1d78935b9433d2883ef05cd47181067f01fa9fe7964a` |
| `qcwdsp850.mbn` | 2,139,519 | `558967beaa18ef247508fb883aaa4baefc54fbdb40b05c64161f42f589c770c5` |
| `wlanmdsp.mbn` | 3,020,948 | `abfd2007ba77823ea2c923b70114f43f3ba7cf6715fe9aed045fb95b1784241d` |

### DTBs on `W737A_EFI` & `gb2-hw`

| File | Size (bytes) | SHA-256 |
|---|---:|---|
| `/usr/lib/gb2-hw/dtbs/w737.dtb` (base) | 110,673 | `2411125260feef94605522dd3a2d908c9a02a0c30928b64668671a9cd83ad8e5` |
| `/boot/efi/w737-boot/w737-stock119.dtb` | 110,685 | `18d28edd6d29e552761292e9217a52e92087170ec4bd6868f1229755854b7f90` |
| `/boot/efi/w737-boot/w737-hotplug.dtb` | 112,092 | `7f1db45687a53f597b1a87ca01d5912fec7e3f77557a71500b53d1595ba19ed8` |
| `/sys/firmware/fdt` (`v1-running.dtb` in RAM) | — | `77dc25d2c2e8d40e769aba88ee70d0d6f9b8ff0c02a0256c2dee3c70ecb4aa6f` |

---

## 3. Phase 0.5 Closure & Deferred Phase 1 Experiments

1. **No Windows 11 boot needed for `w737-winprobe.ps1`:** `sda3` is unencrypted `ntfs`, UEFI/DMI/Secure Boot/FAT-4K/LUN layout and all 11+2 firmware SHA-256 hashes are already 100% captured from Debian.
2. **Backup (`T0.6`, Completed Offline):** GPT tables of `sda..sdf`, raw images of small firmware/EFS LUNs **1..5 (`sdb..sdf`, 348 MiB total)**, and `W737A_EFI` configs/DTBs are stored locally on the PC under gitignored `out/diag/backup/` with verified `SHA256SUMS` (never committed to Git).
3. **`efi=noruntime` Removal Experiment Cancelled:** Permanently cancelled due to confirmed corrupt UEFI `EFI Memory Attributes` table header (`version -1347440721`); all GRUB entries keep `efi=noruntime`.
4. **Deferred to Early Phase 1 (Single Controlled Test, After Rescue Ready):**
   - **`pstore` survival:** Verify `dmesg-ramoops-0` survives `panic=5` warm reboot into default GRUB entry `0`.
   - **`rtc@6000` `allow-set-time`:** Test one-shot DTB with `allow-set-time` on `rtc@6000` to distinguish driver gate vs TrustZone SPMI write protection.
