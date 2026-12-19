# W737 Hardware Facts (Samsung Galaxy Book2 SM-W737PZ, sdm850-samsung-w737)

Sources: `cutefish-w737-builder @ 714f40b`, `gb2-hw_1.1.9+valadis6_arm64.deb`, and Phase 0.5 live hardware probe (`2026-12-19`, see `docs/PHASE05_LIVE_REPORT.md` & `docs/reference/v1-running.dts`).
Tags: `[C]` = CONFIRMED ON LIVE HARDWARE, `[I]` = INFERRED / PENDING GUARDED EXPERIMENT.

## 1. Platform
- SoC Snapdragon 850 (SDM850, `qcom,sdm845` family): 4x Kryo 385 Silver (`MIDR=0x517f803c`, 300–1766.4 MHz) + 4x Kryo 385 Gold (`MIDR=0x516f802d`, 825.6–2841.6 MHz), **AArch32 `32-bit EL0` & `32-bit EL1` supported (`CONFIG_COMPAT=y`)**, Adreno 630 (`5000000.gpu` + `506a000.gmu`), Venus video (`aa00000.video-codec`), 4 GB RAM (~3.5 GiB usable, 4K pages, 52-bit VA) [C]
- UFS `SAMSUNG KLUDG4U1EA-B0C1` (rev `0002`, UFS 2.1 `0x0210`), **4096-byte logical & 4096-byte physical sectors across all 6 LUNs (`0:0:0:0`..`0:0:0:5`)** [C]
- UEFI `P02AHF.005.190624.WY.1542` (`06/24/2019`, American Megatrends EFI v2.60, SKU `GALAXY A5A5-PAHF`), Secure Boot disabled (`linux,uefi-secure-boot = <0x02>`), UEFI GOP `simple-framebuffer` `1920x1280` `a8r8g8b8` @ `0x80400000` (`0x960000` bytes) [C]; boot menu key `F10` [I: manual keypress]
- Panel `2160x1440` AMOLED (`card0-DPI-1` via `panel-simple` `native-edp-panel`, reports `bpc=0` -> requires `PATCH24BPP`) behind TI SN65DSI86 DSI-to-eDP bridge (`i2c 3-002c`), auxiliary backlight `w737_bl` (`max_brightness=400`, `type=raw`) [C]

## 2. Boot chain & pstore
- `grub-mkstandalone` `arm64-efi`, no shim -> `\EFI\BOOT\BOOTAA64.EFI`; kernel/initrd/DTB in `W737A_EFI:/w737-boot/`; 1024-byte `EFI/BOOT/grubenv` one-shot `next_entry` with `save_env` active [C]
- Active v1 kernel: `6.12.118-w737-dmabuf` (`DMABUF_HEAPS=y`, `_SYSTEM=y`, `_CMA=y`, `PSI=y`, `ANDROID_BINDER_IPC=m`, `EROFS_FS=m`, `F2FS_FS=m`, `FB_EFI=y`; `# CONFIG_ANDROID_BINDERFS is not set`, `# CONFIG_DRM_SIMPLEDRM is not set`), with `6.12.118+deb13-arm64` staged as `vmlinuz.stock` fallback [C]
- DTBs on `W737A_EFI:/w737-boot/` (identical to `/boot/dtb/`):
  - `w737-hotplug.dtb` (active default, sha256 `7f1db45687a53f597b1a87ca01d5912fec7e3f77557a71500b53d1595ba19ed8`; live FDT decompiled to `docs/reference/v1-running.dts`, FDT sha256 `77dc25d2c2e8d40e769aba88ee70d0d6f9b8ff0c02a0256c2dee3c70ecb4aa6f`) [C]
  - `w737-stock119.dtb` (safe, sha256 `18d28edd6d29e552761292e9217a52e92087170ec4bd6868f1229755854b7f90`) [C]
  - `w737-safe.dtb` (sha256 `7374268d14e540086db7f5230eb0a586dae8a97ec96d023c74ef9b1506dfb1c5`, lacks `ramoops`) [C]
  - `sdm850-samsung-w737-mainline.dtb` (reference, sha256 `16a4e8d3d519f33de559093f86942fd52e3fafb7f188ea37125ddd8b9cbd39ee`) [C]
  - Base `gb2-hw` `/usr/lib/gb2-hw/dtbs/w737.dtb` (sha256 `2411125260feef94605522dd3a2d908c9a02a0c30928b64668671a9cd83ad8e5`) [C]
- Live cmdline (default):
  `BOOT_IMAGE=/w737-boot/vmlinuz root=UUID=<root> rw rootwait nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto mem_sleep_default=s2idle gb2entry=display systemd.mask=gb2-touch-power.service quiet loglevel=0 systemd.show_status=false rd.systemd.show_status=false logo.nologo vt.global_cursor_default=0 console=tty0 usbcore.autosuspend=-1` [C]
  Safe: same core + `module_blacklist=ipa,qcrypto,gb2_usbc loglevel=7 ignore_loglevel systemd.debug-shell=1 gb2kmsg` with `w737-stock119.dtb` [C]
- `pstore` / `ramoops`: DT node `ramoops@bfe00000` (`0xbfe00000..0xbfefffff`, 1 MiB `nomap`, `record-size=0x40000` 256 KiB, `console-size=0x80000` 512 KiB) is confirmed `reserved` in `/proc/iomem`, registered as `pstore` backend (`ramoops: using 0x100000@0xbfe00000, ecc: 0`), and mounted at `/sys/fs/pstore` [C] (warm/cold reset survival test pending E1 [I])
- PE patch (mandatory, else UEFI hard power-off) - implemented in `tools/pe/w737-pe-patch.py` (verified byte-for-byte against live `/boot/efi/w737-boot/vmlinuz` and `vmlinuz.stock`; v1 ref: `build-android-image.sh:1245-1289`). Input must start `MZ` (gzip `Image.gz` decompressed first). `pe = u32 @0x3C`; require `"PE\0\0"` @pe, Machine `u16 @pe+4 == 0xAA64`, OptMagic `u16 @pe+24 == 0x020B`. Then:
  - `u32 @pe+88` (`CheckSum`) = 0
  - `u16 @pe+94` (`DllCharacteristics`) = 0 (clears ALL flags incl. `NX_COMPAT 0x0100`)
  - if `u32 @pe+132` (`NumberOfRvaAndSizes`) > 4: `u32,u32 @pe+168` (`DataDirectory[4]` Certificate VA,Size) = `0,0` (cert bytes not truncated) [C]

## 3. UFS 6-LUN layout (all 4096 B logical/physical sectors) [C]
> Note: `gb2-hw`'s `80-gb2-hide-ufs-firmware.rules` erroneously assumed LUN 2 was main storage. On `SM-W737PZ` (`KLUDG4U1EA-B0C1`), **LUN 0 (`sda`) is main storage** and LUNs 1..5 hold bootloaders/firmware/EFS:
- **LUN 0 (`0:0:0:0`, `sda`, 118.8 GiB, 31,149,056 x 4K sectors):**
  - `sda1` (300 MiB, `EF00`, FAT32 **4096 B/sector**): Windows ESP; holds chainloader `\EFI\w737android\BOOTAA64.EFI` via `bcdedit` [C]
  - `sda2` (16 MiB, `0C01`): Microsoft reserved (`MSR`) [C]
  - `sda3` (87.4 GiB, `0700`, **unencrypted `ntfs`**): Windows 11 `C:` (`Basic data partition`) [C]
  - `sda5` (512 MiB, `EF00`, FAT32 **4096 B/sector**): `W737A_EFI` (sectors `22987776..23118847`), marker `/w737-android-ufs.marker`, `EFI/BOOT/{BOOTAA64.EFI,grub.cfg,grubenv}`, `w737-boot/`, `W737_FIRMWARE/` [C]
  - `sda6` (29.5 GiB, `8300`, `ext4` 4K block): `W737_ANDROID` (sectors `23118848..30851839`) [C]
  - `sda4` (1.1 GiB, `2700`, `ntfs`): Windows Recovery Environment at tail of disk (`30852096..31148287`) [C]
- **LUN 1 (`0:0:0:1`, `sdb`, 8 MiB):** `XBL` (7.5 MiB), `XBL_CONFIG` (128 KiB) [C]
- **LUN 2 (`0:0:0:2`, `sdc`, 8 MiB):** `XBL` (3.5 MiB), `XBL_CONFIG` (128 KiB) [C]
- **LUN 3 (`0:0:0:3`, `sdd`, 12 MiB):** `cdt` (128 KiB), `ddr` (1 MiB) [C]
- **LUN 4 (`0:0:0:4`, `sde`, 256 MiB, 27 partitions):** `DPP`, `PLAT`, `SEC`, `TOOLSFV`, `APDP`, `MSADP` (`sde6`, 256 KiB), `LogFS`, `SSD`, `UEFI_BS_NV`, `BOOTMODE`, `AOP`, `TZ`, `DEVCFG`, `HYP`, `TZAPPS`, `RESERVEDRO`, `QUP`, `limits`, `ImageFv`, plus `BACKUP_*` [C]
- **LUN 5 (`0:0:0:5`, `sdf`, 64 MiB):** Modem EFS (`modemst1` 2 MiB, `modemst2` 2 MiB, `fsg` 2 MiB, `fsc` 128 KiB) [C]
- USB-boot images (512 B logical sectors on external USB) require Backup GPT relocated to disk end (`copy-w737-firmware.ps1:84-96`) [C]

## 4. Firmware (never committed to Git; extracted from `sda3` Windows DriverStore or `sde6`) [C]
Staged in `W737A_EFI:/W737_FIRMWARE/` and installed to `/lib/firmware/qcom/sdm850/samsung/w737/` (exact live SHA-256 recorded in `docs/PHASE05_LIVE_REPORT.md`):

| Blob | Active consumer / extra path (confirmed live) |
|---|---|
| `qcadsp850.mbn` | `remoteproc1` (`adsp`) -> `qcom/sdm850/samsung/w737/qcadsp850.mbn` (`running`) [C] |
| `qccdsp850.mbn` | `remoteproc2` (`cdsp`) -> `qcom/sdm850/samsung/w737/qccdsp850.mbn` (`running`) [C] |
| `qcdsp1v2850.mbn` | `remoteproc0` (`4080000.remoteproc`, MSS MBA) -> `qcom/sdm850/samsung/w737/qcdsp1v2850.mbn` (`running`, started by `gb2-modem.service`) [C] |
| `qcdsp2850.mbn` | MSS main modem image loaded after `qcdsp1v2850.mbn` (`msadp` copied to `/lib/firmware/msadp` from `sde6`/`msadp.mdt`) [C] |
| `qcdsp2850_nm.mbn` | MSS no-modem variant staged alongside `qcdsp2850.mbn` [C] |
| `qcslpi850.mbn` | `remoteproc3` (`slpi`, `5c00000.remoteproc`) -> `qcom/sdm850/samsung/w737/qcslpi850.mbn` (`running`) [C] |
| `qcvss850.mbn` | Venus video firmware (`aa00000.video-codec`) [C] |
| `qcwdsp850.mbn` | WLAN DSP image staged in `w737/` [C] |
| `wlanmdsp.mbn` | Also -> `/lib/firmware/ath10k/WCN3990/hw1.0/wlanmdsp.mbn` & `/lib/firmware/qcom/sdm845/wlanmdsp.mbn`; served to MSS WLAN PD (`WLAN.HL.2.1-02690-QCAHLSWMTPLZ-2`) via `rmtfs` (QRTR svc 14) + `tqftpserv` (QRTR svc 4096) [C] |
| `ipa_fws.elf` | IPA firmware (`ipa` blacklisted) [C] |
| `qcdxkmsuc850.mbn` | Also -> `/lib/firmware/qcom/sdm845/a630_zap.mbn` (Adreno 630 ZAP shader, identical sha256) [C] |

- Standard `linux-firmware` (`20250410-2`) files loaded at boot [C]:
  - Adreno 630: `qcom/a630_sqe.fw`, `qcom/a630_gmu.bin` (`firmware-qcom-soc`)
  - Wi-Fi `ath10k_snoc` (`18800000.wifi`): `ath10k/WCN3990/hw1.0/board-2.bin`, `ath10k/WCN3990/hw1.0/firmware-5.bin` (`firmware-atheros`; `pre-cal`/`cal`/`firmware-6.bin` return `-ENOENT` and fall back cleanly to `firmware-5.bin`)
  - Bluetooth `btqca` (`898000.serial`, QCA SOC `0x40010214` ver `0x02140201`): `qca/crbtfw21.tlv`, `qca/crnv21.bin` (`firmware-atheros`)

## 5. Devices
- GPU: Freedreno FD630 (`5000000.gpu` + `506a000.gmu`) [C]
- Video: Venus V4L2 M2M (`aa00000.video-codec`) `/dev/video12` (`qcom-venus-decoder`), `/dev/video13` (`qcom-venus-encoder`); clk 19.2 MHz idle -> 404/533 MHz under load after OPP patch [C]
- Wi-Fi: WCN3990 `ath10k_snoc` (`18800000.wifi`, `qmi chip_id 0x30214 chip_family 0x4001`), requires MSS remoteproc + `rmtfs` + `tqftpserv` (exposes QRTR svc 69 `ATH10k WLAN firmware service`) [C]
- Bluetooth: WCN3990 via `hci_uart`/`btqca` on UART `898000.serial` (`power/control=on`), `hci0`, dual-mode BR/EDR + BLE [C]
- Audio: `WCD934x` (`major 0x108, minor 0x1, Version 0x411`) over SLIMbus + `qcom-soundwire` `v1.3.0` (`wcd934x-soundwire.5.auto`, `power/control=on`) + q6 ADSP APR (`MultiMedia1..3`, `SLIM Playback`, `SLIM Capture`); card 0 `Book2` longname `SAMSUNGELECTRONICSCO.LTD.-GalaxyBook2-2.1-SM_W737PZSBSPR` symlinked in ALSA UCM2 to `...SM_W737YZSBTEL.conf` -> `Book2/HiFi.conf` [C]
- Touch & S Pen (both HID-over-I2C via `i2c_hid_of`, no `sec_ts` driver):
  - **Touchscreen:** Synaptics `hid-over-i2c 06CB:5810` on **`11-0020` (`a8c000.i2c`, `INPUT_PROP_DIRECT`)**, rail powered by **PM8998 GPIO 19** (`c440000.spmi:pmic@0:gpio@c000`, 1-based DT `<&pm8998_gpios 19 0>` / 0-based sysfs offset 18, `out high`; already in base `w737.dtb` as `regulator-touch-vdd`, whereas 1-based PM8998 GPIO 18 `<&pm8998_gpios 18 0>` is `native-bridge-1p2` `w737-edp-1p2`) [C]
  - **S Pen:** Wacom `w9013 2D1F:005D` on **`15-0009` (`a9c000.i2c`)** (exposes `"w9013 2D1F:005D Stylus"` + `"w9013 2D1F:005D"`) [C]
- Keys & Switches:
  - `pm8941_pwrkey` (`c440000.spmi:pmic@0:pon@800:pwrkey`) [C]
  - `pm8941_resin` (Volume Down, `pon@800:resin`) [C]
  - **Volume Up:** **PM8998 GPIO 6** (`c440000.spmi:pmic@0:gpio@c000` pin 6, `in high`, `pull-up 30uA`, active-low; driven in v1 by userspace `gb2-volup` daemon -> convert to DT `gpio-keys`) [C]
  - `Book2 Headset Jack` (`sound/card0`) [C]; `w737-tablet-switch` (virtual input from `w737-tablet-mode.service`) [C]
- Sensors: SLPI SSC (`5c00000.remoteproc`), QRTR service `400` (`node 9, port 12`), FastRPC `/dev/fastrpc-sdsp` (`hexagonrpcd-sdsp.service`) backed by `/usr/share/qcom/sensors/` registry for **STMicro `LSM6DSM` (`lsm6dsm_0`: 6-axis Accel + Gyro + Temp)** and **AKM `AK0991x` (`ak0991x_0`: Magnetometer)**; mount matrix `-1,0,0;0,-1,0;0,0,1`; no hardware ALS config present [C]
- Cameras (`acb3000.camss` `/dev/media0`, `/dev/video0..11`):
  - **Rear:** Samsung **`s5k4h5yc` (`16-0037`)** + **`dw9807-vcm` (`16-000c`)** on CCI I2C bus 16 (shared rail: open VCM after first frame) [C]
  - **Front:** Samsung **`s5k5e3yx` (`17-0010`)** on CCI I2C bus 17 [C]
- Fingerprint: Egis `ET510` (`gb2-egisfp`, `/dev/egisfp`, `egisfp64.mbn`), non-functional for biometric auth without QSEE/TEE (excluded in v2) [C]
- USB-C x2 & Power:
  - **Port 0 (`12-0033`, `i2c@a90000`, `gb2-typec0`):** Silicon Mitus **`S2MM005` (`hw=7.0.0.2`) + `SM5508` MUIC** (`siliconmitus,s2mm005`) + **NXP `PTN36502` (`12-001a`, `id=0x02 rev=0x12`, USB3 Type-C switch+mux)** + QMP `phy@88e8000` (`sw=1 mux=1 vbus=1 muic=1`) [C]
  - **Port 1 (`0-0033`, `i2c@880000`, `gb2-typec1`):** Silicon Mitus **`S2MM005` (`hw=7.0.0.2`) + `SM5508` MUIC** (`sw=0 mux=0 vbus=1 muic=1`) [C]
  - **Charger (`7-0009`, `i2c@89c000`):** Renesas/Intersil **`ISL9238`** (`gb2-sbs-charger`, `8696 mV`, up to `2000 mA`) [C]
  - **Battery (`7-000b`, `i2c@89c000`):** Samsung **`SDI 4404D61`** (`sbs,sbs-battery`, Li-poly `7.7V` nom / `8.8V` max, `47.12 Wh` / `6120 mAh` design) [C]

## 6. Kernel-side sources to port (pinned to Linux `6.12.107`)
- Base C sources come from `gb2-hw_1.1.9+valadis6_arm64` `.deb` (zip sha256 `63eaec29192d5880446e2741a838dd3885d7bf959e1b6c89126e9d69fc425b66`), containing **8 DKMS packages** built against **Linux `6.12.107`**:
  1. `gb2-display-1.0`: `drm/msm` fork (with DSI 10nm PLL boot-handoff fix + DPU DSPP PCC `GAMMA_LUT`), `sn65/ti-sn65dsi86.c` (+ `w737-aux-backlight.h`), `panel/panel-w737.c` *(strip DKMS artifacts: `drm/msm/msm.ko.xz`, `drm_crtc_internal.h`, `TRACE_INCLUDE_PATH` sed)*
  2. `gb2-venus-1.0`: `venus/` (`venus.patch` on core/helpers/hfi_parser/vdec/venc)
  3. `gb2-wifi-1.0`: `ath/` (`ath.patch` on `ath10k/snoc.c` and `ath/regd.c`)
  4. `gb2-audio-1.0`: `qcom/` (`qdsp6.patch` on `q6afe/q6apm/q6asm/q6asm-dai` + `sdm845.patch`; strip DKMS headers `codecs/rt5663.h`, `rl6231.h`)
  5. `gb2-power-1.0`: superseded by `Valadis2701/GalaxyBook2-Linux @ 9e2d524b402c71e507c53a270487f8328f6fdbf9` `dkms/gb2-power-1.0/{usbc/gb2_usbc.c,charger/gb2-charger.c}` (already includes `req_mv == 0 && req_ma == 0` SDI gauge fallback at line 217)
  6. `gb2-camera-1.0`: `s5k4h5yc.c`, `s5k5e3yx.c`, `dw9807-vcm.c`
  7. `gb2-ipa-1.0`: experimental IPA 3.5.1 reset candidate (**DO NOT PORT**)
  8. `gb2-fingerprint-1.0`: `gb2-egisfp.c` (**DO NOT PORT**, lacks QSEE)
- Unique v1 delta patches to convert into clean Git commits (6 total; `PATCHVENUS60` is identical to `PATCHVENUSLIVE`, and `patch-gb2-charger.py` is already in `9e2d524`):
  1. `USBCPATCH` (`build-android-image.sh:296`): port1 consumer/path-owner release under `gb2_path_lock` + `msleep(50)` before `provider_switch(true)`; `-EPROBE_DEFER` handling for `fwnode_typec_{switch,mux}_get`; probe handles log
  2. `USBCPAST` (`w737-system-boost.sh:291`): `GB2_POLL_MS=100`, `pd_retry >= 5`
  3. `PATCH24BPP` (`w737-display-24bpp.sh:81`): `ti_sn_bridge_get_bpp` `bpc && bpc <= 6` (`bpc==0` -> 24 bpp)
  4. `PATCHVENUSLIVE` (`w737-native-hal.sh:3241`): `vdec.c` default 60 fps; `pm_helpers.c` `vpp_freq` floor 533 MHz (>489600) / 380 MHz (>244800) and decoder BW `mbs_per_sec *= 2` (>244800)
  5. `VBUSINJ` (`build-android-image.sh:412`): `stock119` DTS `#include`s base `w737.dtb` DTS and adds `regulator-boot-on` to `regulator-vbus-port1`
  6. `DTSPATCH` (`build-android-image.sh:431-893`): `hotplug` DTS adds `usb-c-connector` + VBUS regulators for both `s2mm005`, `ptn36502` endpoint, QMP `phy@88e8000` `port@0`, `battery@b`/`charger@9`, `dwc3` nodes (must match `docs/reference/v1-running.dts`)
- SLPI accel QMI/QRTR protocol (`w737-autorotate.sh:11-265, 293-301`): `AF_QIPCRTR=42` `SOCK_DGRAM`, service `400` (`node 9, port 12`). QMI req `<B flags=0 H txn H msg=0x0020 H len>` + TLV `0x01` `<H pblen>`+protobuf + TLV `0x10` `<u8 1>`; indications `flags=0x04`, msg `0x21/0x22`, payload in TLV `0x02`. Lookup SUID `0xABAB..AB`/`0xABAB..AB`, msg `512` inner `f1="accel", f3=1`; resp `768`; enable msg `513` inner `f1` float Hz; data msg `1025` (m/s^2); disable `10`.

## 7. Quirks & Userspace Contract to Internalize
- **UFS clkgate:** `1d84000.ufshc` runs with `power/control=on`, `clkgate_enable=0`, `clkscale_enable=1`, `auto_hibern8=150000` (enforced by initramfs + udev in gb2 to prevent silent corruption -> internalize as `ufs-qcom` quirk for `samsung,w737`) [C]
- **SoundWire autosuspend death:** `wcd934x-soundwire.5.auto` MUST keep `power/control=on` (`swrm_runtime_suspend()` fails broadcast `SCP_STAT` with `-EIO`, leaving slaves `UNATTACHED` and breaking audio until reboot -> internalize `pm_runtime_forbid` in kernel) [C]
- **ADSP PD-mapper ordering:** `qcom_pd_mapper` must probe before `qcom_q6v5_pas` boots ADSP, else `msm/adsp/audio_pd` never starts (`CONFIG_QCOM_PD_MAPPER=y` built-in eliminates `softdep` race) [C]
- **USB autosuspend:** `usbcore.autosuspend=-1` + USB hubs `power/control=on` required so suspended hubs do not miss hotplug [C]
- **`qcrypto` & `ipa` blacklist reasons:** `qcrypto` (`CRYPTO_DEV_QCE`) fails `xts-aes-qce` (`-ENOKEY`) self-test and can raise a fatal **Asynchronous SError panic** (use ARMv8 `aes_ce`, set `CONFIG_CRYPTO_DEV_QCE=n`); stock `ipa` (`CONFIG_QCOM_IPA=n`) lacks working W737 IPA 3.5.1 reset sequence [C]
- **UEFI `efi=noruntime` & RTC:** UEFI `P02AHF.005` logs `efi: memattr: Unexpected EFI Memory Attributes table version -1347440721`; **`efi=noruntime` is permanently locked on ALL GRUB entries** (any experiment removing `efi=noruntime` is cancelled) [C]. `rtc-pm8xxx` (`rtc0` @ `c440000.spmi:pmic@0:rtc@6000`) currently lacks `allow-set-time` in DT and reports seconds since power-on (`1970-01-01 02:13:38` at boot) [C]; controlled test of `allow-set-time` together with `pstore` panic survival is scheduled at the start of Phase 1 once backup + rescue are in place [I]
- **Suspend/s2idle:** Adreno 630 GMU hangs on deep resume -> lid/sleep = screen lock only until GMU resume is verified [I: per gb2-hw notes]
- **DRM / Media:** No QSEE/TEE/keybox -> Widevine L3 only [C]; stock Venus OPP too low for 1440p60 without `PATCHVENUSLIVE` [C]; `v4l2_codec2` adaptive-playback DRC -> `EBUSY` (keep `swcodec` enabled alongside Venus) [C]

## 8. Live check (automated from PC via `tools/diag/run-probe-w737.ps1`)
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\run-probe-w737.ps1 -ExportReferenceDts
```
