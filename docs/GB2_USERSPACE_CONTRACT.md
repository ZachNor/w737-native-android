# `gb2-hw_1.1.9+valadis6` Userspace Contract Audit (SM-W737PZ)

- **Source package audited:** `gb2-hw_1.1.9+valadis6_arm64.deb` (`sha256:0cf738080eae38644bb8202d7a5fe59fdf19e0f38255fc48a72766ed5b560185`, zip `sha256:63eaec29192d5880446e2741a838dd3885d7bf959e1b6c89126e9d69fc425b66`)
- **Live verification baseline:** Phase 0.5 live hardware probe (`docs/PHASE05_LIVE_REPORT.md`, `docs/reference/v1-running.dts`, `dpkg -L gb2-hw`, `dpkg -V gb2-hw`)
- **Purpose:** Account for **100% of non-DKMS userspace files, scripts, udev rules, modprobe configs, initramfs hooks, and systemd units** shipped by `gb2-hw`, mapping each hidden hardware policy to either **Layer C (Phase 1 Kernel / DT)**, **Phase 2 (Android `init.w737.rc` / `ueventd` / `fstab` / Native HAL)**, or **Dropped / Obsolete** so zero implicit hardware quirks are lost when leaving Debian/systemd for native Android 16.
- **Note on `T0.7` (Rescue USB):** Deferred until after Phase 1 `6.12.107` CI builds green; Debian v1 on the tablet remains untouched throughout Phase 1 as the live rescue OS (`ssh w737` + `/sys/fs/pstore`).

---

## 1. Critical Hardware Discoveries from Live Audit

1. **PM8998 GPIO 19 (`touch_vdd`) vs GPIO 18 (`w737-edp-1p2`) — 0-based sysfs vs 1-based DT:**
   - Legacy `/usr/lib/gb2-hw/gb2-touch-power` computed `sysfs_base (663) + 18 = 681`, which is **0-based line offset 18 = 1-based PM8998 `gpio19`** (`c440000.spmi:pmic@0:gpio@c000`).
   - In `qcom,spmi-gpio` DT bindings (`PMIC_GPIO_PHYSICAL_OFFSET = 1`), base `w737.dtb` **already** defines both rails cleanly:
     - `native-bridge-1p2` (`w737-edp-1p2`, 1.2V rail for TI SN65DSI86 display bridge): `gpio = <&pm8998_gpios 18 GPIO_ACTIVE_HIGH>` (`<0xeb 0x12 0x00>`), `pins = "gpio18"`, `regulator-boot-on`.
     - `regulator-touch-vdd` (`touch_vdd`, 3.3V rail for Synaptics `06CB:5810` at `11-0020` / `i2c@a8c000`): `gpio = <&pm8998_gpios 19 GPIO_ACTIVE_HIGH>` (`<0xeb 0x13 0x00>`), `pins = "gpio19"`, `regulator-boot-on`, linked via `vdd-supply` on `touchscreen@20` alongside `reset-gpios = <&tlmm 6 GPIO_ACTIVE_LOW>`.
   - Therefore, `gb2-touch-power.service` is already superseded by Layer A base DTS (`w737.dtb`). **Never** attach a touchscreen regulator to 1-based PM8998 `gpio18` (would collide with `native-bridge-1p2`).
2. **Volume Up (`PM8998 GPIO 6`) verified via live binary + journal:**
   - `journalctl -u gb2-volup` reports `gb2-volup: /dev/gpiochip1 line 5, idle level 1`; disassembly confirms 0-based line `5` (`= 1-based PM8998 gpio6`), active-low, 30 uA pull-up, 10 ms debounce, emitting `KEY_VOLUMEUP` (`0x73` = 115).
   - Internalized in Layer C DT (`0203`) as root `gpio-keys` `key-volume-up` with `gpios = <0xeb 0x06 0x01>` and `vol-up-n-state` on `pins = "gpio6"`.
3. **Hidden Q6ASM Audio Capture Quirk (`90-gb2-alsa.conf` & `q6asm-dai.c`):**
   - Closing an active Q6ASM capture stream on this ADSP firmware without quiescing triggers a timeout on `CMD_CLOSE (0x10bcd)`, wedging the capture session so subsequent opens return silence until reboot; additionally, `SLIM Capture` must use stereo (2 ch, 48 kHz, S16_LE) because 4-ch probing is rejected by ADSP.
   - `gb2-hw_1.1.9+valadis6` already patches `q6asm-dai.c` (`gb2_q6asm_quiesce_capture()` issuing `CMD_PAUSE` + `CMD_OUT_FLUSH` before `CMD_CLOSE`, `open_cmd_err` `ADSP_EALREADY` recovery, and `CMD_PAUSE` instead of `CMD_EOS` on capture `TRIGGER_STOP`), which is now preserved verbatim in kernel Layer A (`0007`). Phase 2 Android AIDL Audio HAL must still enforce 2-ch 48 kHz S16_LE on capture and test standby/close cycles on hardware.
4. **UFS 6-LUN Bug in `80-gb2-hide-ufs-firmware.rules`:**
   - `gb2-hw`'s udev rule erroneously assumed LUN 2 (`0:0:0:2`) was main storage. Live Phase 0.5 probe proved **LUN 0 (`sda`, 118.8 GiB) is main storage** and **LUNs 1..5 (`sdb..sdf`, 348 MiB total)** hold `XBL`, `cdt`/`ddr`, `TZ`/`AOP`/`HYP`/`UEFI_BS_NV`/`MSADP`, and Modem EFS (`modemst1/2`, `fsg`, `fsc`).

---

## 2. Complete Inventory & Classification (`gb2-hw_1.1.9+valadis6`)

### 2.1 Initramfs Scripts & Hooks

| `gb2-hw` Path | Original Behavior | Disposition | Native Android v2 Implementation |
|---|---|---|---|
| `/etc/initramfs-tools/scripts/init-top/00-gb2-ufs-clkgate` | Forces `1d84000.ufshc/power/control=on`, loads `ufs_qcom`, polls sysfs to set `clkgate_enable=0`. | `[Layer C - Kernel]` | Patch `0201`: `ufs_qcom_set_caps()` omits `UFSHCD_CAP_CLK_GATING`, `UFSHCD_CAP_HIBERN8_WITH_CLK_GATING`, `UFSHCD_CAP_RPM_AUTOSUSPEND`, and `ufs_qcom_probe()` calls `pm_runtime_forbid(dev)` on `samsung,w737`. `CONFIG_SCSI_UFS_QCOM=y` + `CONFIG_PHY_QCOM_QMP_UFS=y` built-in. |
| `/etc/initramfs-tools/scripts/init-premount/00-gb2-ufs-clkgate` | Synchronous pre-root-mount wait to write `clkgate_enable=0` and `power/control=on`. | `[Layer C - Kernel]` | Eliminated by Patch `0201` (clock gating never enabled from probe). |
| `/etc/initramfs-tools/scripts/init-bottom/00-gb2-kmsg` | When `gb2kmsg` / `gb2ipa=early` is in cmdline, mounts ESP and dumps `dmesg` to `w737/ipa-early-kmsg.log`. | `[Layer C - Kernel]` | Replaced by built-in `CONFIG_PSTORE_RAM=y`, `CONFIG_PSTORE_CONSOLE=y`, `CONFIG_PSTORE_PMSG=y` on `ramoops@bfe00000` (1 MiB) + Phase 1 smoke log writer in `initramfs/w737-smoke`. |
| `/usr/share/initramfs-tools/hooks/gb2` | Bundles `msm`, `ti_sn65dsi86`, `panel_simple`, Adreno FW (`a630_*`), and `99-gb2-ufs-clkgate.rules` into initrd. | `[Phase 1/2 Ramdisk]` | `CONFIG_FB_EFI=y` + `CONFIG_FRAMEBUFFER_CONSOLE=y` gives immediate UEFI GOP `1920x1280` early display; `msm.ko`/`ti-sn65dsi86.ko`/`panel-simple.ko` load after firmware partition (`/vendor/firmware` or `W737A_EFI:/W737_FIRMWARE`) is mounted. UFS rule eliminated by `0201`. |
| `/usr/share/initramfs-tools/hooks/gb2-kmsg` | Copies `dmesg`/`grep`/`sync` and `vfat`/`nls_*` modules into initrd. | `[Layer C - Kernel]` | `CONFIG_VFAT_FS=y`, `CONFIG_NLS_CODEPAGE_437=y`, `CONFIG_NLS_ASCII=y` built-in; `busybox-static` provides `dmesg`/`grep`/`sync` in Phase 1 smoke initramfs. |
| `/usr/lib/gb2-hw/native-initramfs-modules` | Module list (`ufs_qcom`, `r8152`, `usbnet`, `ramoops`, `vfat`, `panel_simple`, `ti_sn65dsi86`). | `[Layer C + Phase 2]` | `ufs_qcom`, `ramoops`, `vfat` built-in (`=y`); `panel_simple`, `ti_sn65dsi86`, `r8152` built as `=m` in `modules.tar.zst` / `vendor_ramdisk`. |

### 2.2 `modprobe.d`, `depmod.d`, and `modules-load.d`

| `gb2-hw` Path | Original Behavior | Disposition | Native Android v2 Implementation |
|---|---|---|---|
| `/etc/modprobe.d/gb2-audio-pdr.conf` | `softdep qcom_q6v5_pas pre: qcom_pd_mapper` so ADSP finds `msm/adsp/audio_pd` on boot. | `[Layer C - Config]` | `CONFIG_RPMSG=y`, `CONFIG_RPMSG_QCOM_*=y`, `CONFIG_QRTR=y`, `CONFIG_QRTR_SMD=y`, `CONFIG_QCOM_PD_MAPPER=y` built-in while `CONFIG_QCOM_Q6V5_PAS=m` is a module. Ordering race becomes impossible. |
| `/etc/modprobe.d/gb2-crypto.conf` | `blacklist qcrypto` (prevents `xts-aes-qce` `-ENOKEY` self-test & Asynchronous SError panic). | `[Layer C - Config]` | `# CONFIG_CRYPTO_DEV_QCE is not set` (enforced by `tools/kernel/check-config.sh`); uses ARMv8 `aes_ce`. |
| `/etc/modprobe.d/gb2-spmi-peek.conf` | `blacklist gb2_spmi_peek` + `install /bin/false`. | `[Dropped]` | Out-of-tree diagnostic module is not ported. |
| `/etc/depmod.d/gb2-dkms.conf` | `search updates/dkms updates extra built-in`. | `[Dropped]` | All drivers are built in-tree; DKMS is completely eliminated. |
| `/etc/modules-load.d/gb2-hw.conf` | Loads `i2c-dev`, `sbs-battery`, `gb2-egisfp`. | `[Layer C + Dropped]` | `CONFIG_I2C_CHARDEV=y` built-in; `sbs-battery` (`=m`) auto-binds via DT `sbs,sbs-battery`; `gb2-egisfp` dropped (no QSEE/TEE). |

### 2.3 `udev` Rules

| `gb2-hw` Path | Original Behavior | Disposition | Native Android v2 Implementation |
|---|---|---|---|
| `/usr/lib/udev/rules.d/99-gb2-ufs-clkgate.rules` | On `1d84000.ufshc` bind, writes `power/control=on` and `clkgate_enable=0`. | `[Layer C - Kernel]` | Patch `0201` in `drivers/ufs/host/ufs-qcom.c`. |
| `/usr/lib/udev/rules.d/90-qcom-soundwire-no-autosuspend.rules` | On `wcd934x-soundwire.*` add/bind, writes `power/control=on` to avoid `swrm_runtime_suspend()` `-EIO` death. | `[Layer C - Kernel]` | Patch `0202` in `drivers/soundwire/qcom.c` (`pm_runtime_forbid(dev)` on `samsung,w737`). |
| `/usr/lib/udev/rules.d/90-gb2-usb-hub-awake.rules` | Forces `power/control=on` on USB class `09` hubs so suspended hubs do not miss hotplug. | `[Layer C + Phase 2]` | Mandatory `usbcore.autosuspend=-1` on GRUB kernel cmdline (disables autosuspend globally for all USB devices & hubs), reinforced in Phase 2 `init.w737.rc` (`write /sys/module/usbcore/parameters/autosuspend -1`). |
| `/usr/lib/udev/rules.d/80-gb2-hide-ufs-firmware.rules` | Sets `UDISKS_IGNORE=1` / `UDISKS_SYSTEM=1` on non-main UFS LUNs (bug: kept LUN 2 instead of LUN 0). | `[Phase 2 - fstab/ueventd]` | Android `vold` mounts only explicit `fstab.w737` partitions on LUN 0 (`sda`). LUNs 1..5 (`sdb..sdf`) remain unmanaged by `vold`; `ueventd.w737.rc` grants restricted vendor access only to `sde6` (`MSADP`) and `sdf2..sdf5` (`modemst1/2`, `fsg`, `fsc`) for `rmtfs`. |
| `/usr/lib/udev/rules.d/99-w737-ssc.rules` | Tags `fastrpc-sdsp*` with `IIO_SENSOR_PROXY_TYPE=ssc-accel` and `ACCEL_MOUNT_MATRIX="-1,0,0;0,-1,0;0,0,1"`. | `[Phase 2 - Sensors HAL]` | Native C++ AIDL Sensors HAL (`AF_QIPCRTR` svc 400) applies mount matrix `[-1,0,0; 0,-1,0; 0,0,1]`; `ueventd.w737.rc` sets `/dev/fastrpc-sdsp` owner/mode for `hexagonrpcd`. |
| `/usr/lib/udev/rules.d/99-w9013-phantom.rules` | Sets `LIBINPUT_IGNORE_DEVICE=1` on unused vendor HID collection `"w9013 2D1F:005D"` (keeps `"w9013 2D1F:005D Stylus"`). | `[Phase 2 - Android IDC]` | Android `EventHub` ignores HID devices lacking standard input capabilities; `vendor/usr/idc/Vendor_2d1f_Product_005d.idc` configures stylus active area (`253x168 mm`) and button/eraser mapping. |

### 2.4 `systemd` Units, Daemons, & Helper Binaries

| `gb2-hw` Path | Original Behavior | Disposition | Native Android v2 Implementation |
|---|---|---|---|
| `gb2-touch-power.service` + `/usr/lib/gb2-hw/gb2-touch-power` | Legacy sysfs GPIO export on `base + 18` (= 1-based PM8998 `gpio19`) + bind `11-0020`. Disabled by `gb2-hw.postinst`. | `[Layer A - Base DT]` | Already internalized in base `w737.dtb` (`regulator-touch-vdd` on PM8998 `gpio19` `<0xeb 0x13 0x00>`, `regulator-boot-on`, linked to `i2c@a8c000/touchscreen@20` `vdd-supply` + `reset-gpios`). `CONFIG_I2C_HID_OF=y`, `CONFIG_HID_MULTITOUCH=y`. |
| `gb2-volup.service` + `/usr/lib/gb2-hw/gb2-volup` | Userspace ELF daemon monitoring `/dev/gpiochip1` line `5` (= 1-based PM8998 `gpio6`) and injecting `KEY_VOLUMEUP` via `uinput`. | `[Layer C - DT]` | Patch `0203`: DT `gpio-keys` `key-volume-up` on `<0xeb 0x06 0x01>` (`vol-up-n-state`, `KEY_VOLUMEUP` `0x73`, 15 ms debounce) + `CONFIG_KEYBOARD_GPIO=y`. |
| `gb2-power-key.service` + `/usr/lib/gb2-hw/gb2-power-key` + `/etc/dconf/db/local.d/00-gb2-power` + `/etc/systemd/logind.conf.d/gb2-no-sleep.conf` | Intercepts `pm8941_pwrkey` to run `loginctl lock-sessions` and suppresses GNOME/logind sleep. | `[Phase 2 - Power HAL]` | `pm8941_pwrkey` (`KEY_POWER` `0x74`) and `pm8941_resin` (`KEY_VOLUMEDOWN` `0x72`) feed Android `InputReader` / `PhoneWindowManager` directly; Phase 2 Power HAL / `init.w737.rc` inhibits deep suspend until Adreno 630 GMU resume passes testing. |
| `gb2-modem.service` + `/usr/lib/gb2-hw/gb2-modem-start` | Waits for `rmtfs` + `tqftpserv`, stages `/lib/firmware/msadp`, writes `start` to `4080000.remoteproc/state` for WCN3990 WLAN PD. | `[Phase 2 - init.w737.rc]` | Vendor `init.w737.rc` starts `rmtfs` (QRTR svc 14) and `tqftpserv` (QRTR svc 4096), ensures `/vendor/firmware/msadp` from `sde6`, then starts `4080000.remoteproc` before Wi-Fi HAL brings up `ath10k_snoc`. |
| `gb2-audio-recover.service` + `/usr/lib/gb2-hw/gb2-audio-recover` | Safety-net restarts ADSP remoteproc if APR bus missed PD-mapper. | `[Eliminated - Layer C]` | Built-in `CONFIG_QCOM_PD_MAPPER=y` guarantees PD-mapper exists before `qcom_q6v5_pas.ko` loads. |
| `hexagonrpcd-sdsp.service` + `w737-ssc-ready` + `iio-sensor-proxy.service.d/gb2-ssc.conf` + `/usr/lib/gb2-hw/sensors/*` + `/usr/share/qcom/sensors/*` | Runs `hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s` and patched `iio-sensor-proxy` over `AF_QIPCRTR` svc `400`. | `[Phase 2 - init + Sensors HAL]` | Vendor `init.w737.rc` launches native `hexagonrpcd` against `/dev/fastrpc-sdsp` with sensor registry provisioned in `/mnt/vendor/persist/sensors/registry` (extracted/provisioned at install, never committed to Git); Native C++ AIDL Sensors HAL talks QMI/protobuf directly to QRTR svc `400` (`LSM6DSM` + `AK0991x`). |
| `w737-tablet-mode.service` + `/usr/bin/w737-tablet-mode` | Uses `EVIOCGRAB` to disable touch during stylus hover and injects virtual `w737-tablet-switch`. | `[Phase 2 - Native AOSP Input]` | AOSP `InputReader` / `TouchInputMapper` natively performs stylus hover palm rejection (`TOOL_PEN` + `INPUT_PROP_DIRECT`) and hardware keyboard attach/detach desktop-mode switching without userspace `EVIOCGRAB` daemons. |
| `gb2-ipa-early.service`, `gb2-ipa-trace-writer@.service`, `/usr/lib/gb2-hw/gb2-ipa-*` | One-shot ftrace diagnostics for experimental `gb2-ipa` module. | `[Dropped]` | `# CONFIG_QCOM_IPA is not set`; `gb2-ipa` explicitly excluded. |
| `gb2-kmsg-capture.service` + `/usr/lib/gb2-hw/gb2-kmsg-capture` | Rewrites and `sync`s `dmesg` to ESP every 1 s for 180 s on diagnostic boots. | `[Dropped - Layer C]` | Replaced by zero-wear built-in `pstore`/`ramoops@bfe00000` (`record=256K`, `console=512K`, `pmsg=256K`). |
| `fprintd.service.d/gb2-egistz.conf` + `/usr/sbin/gb2-egisfp` | Userspace client for `/dev/egisfp` (`gb2-egisfp` module). | `[Dropped]` | Egis `ET510` cannot provide Android biometric auth without QSEE/TEE; excluded in v2. |
| `/usr/sbin/gb2-firmware` | Exports/imports 11 Windows firmware blobs + dumps `MSADP` partition (`sde6`). | `[Phase 1.5 - Installer]` | Replaced by Phase 1.5 on-device installer mounting `sda3` (`ntfs3`, `ro`) and `sde6` (`MSADP`) with SHA-256 verification against `docs/PHASE05_LIVE_REPORT.md`. |
| `/usr/sbin/gb2-i2c-reset` | Unbinds/rebinds `a8c000.i2c` (`geni_i2c`) if Synaptics touchscreen stalls. | `[Diagnostic Reference]` | Not a resident service; retained as debug reference only (DT `post-power-on-delay-ms` & `post-reset-deassert-delay-ms` handle normal bring-up). |

### 2.5 Audio, Camera, Stylus, & Bootloader Configs

| `gb2-hw` Path | Original Behavior | Disposition | Native Android v2 Implementation |
|---|---|---|---|
| `/usr/share/alsa/ucm2/Book2/HiFi.conf` & `conf.d/sdm845/SM_W737*.conf` | ALSA UCM2 mixer routing for `Book2` (`WCD934x` + `SLIM Playback`/`SLIM Capture` + `Headset Jack`). | `[Phase 2 - Audio HAL]` | Ported to single-gain-stage Android TinyALSA `mixer_paths_w737.xml` + AIDL Audio HAL. |
| `/usr/share/wireplumber/wireplumber.conf.d/90-gb2-alsa.conf` | Forces UCM2, locks capture to 2 ch (`api.acp.pro-channels = 2`), and sets `session.suspend-timeout-seconds = 0` on capture nodes to prevent ADSP `CMD_CLOSE (0x10bcd)` wedge. | `[Layer A + Phase 2 Audio HAL]` | Kernel Layer A (`0007` `q6asm-dai.c`) already internalizes `gb2_q6asm_quiesce_capture()` (`CMD_PAUSE` + `CMD_OUT_FLUSH` before `CMD_CLOSE`, `ADSP_EALREADY` recovery); WirePlumber itself is dropped, and Phase 2 Android Audio HAL still enforces 2-ch 48 kHz S16_LE capture and verifies standby/resume behavior. |
| `/usr/share/wireplumber/wireplumber.conf.d/90-gb2-camera.conf` + `/usr/lib/.../libcamera*` + `/usr/share/libcamera/ipa/simple/{s5k4h5yc,s5k5e3yx}.yaml` | Exposes `s5k4h5yc` (rear) & `s5k5e3yx` (front) through libcamera simple pipeline + softISP while hiding raw `acb3000.camss` Bayer V4L2 nodes. | `[Phase 2+ - Camera HAL]` | Kernel exports `acb3000.camss` + `s5k4h5yc` (`16-0037`) + `dw9807-vcm` (`16-000c`, deferred SAC3 on shared rail) + `s5k5e3yx` (`17-0010`) via Layer A `0010`; Phase 2+ builds Android Camera HAL (libcamera Android HAL / softISP). |
| `/usr/share/libwacom/wacom-isdv4-2d1f-005d.tablet` | Describes Wacom W9013 EMR stylus (`2D1F:005D`, `253x168 mm`, tilt, hover, side button, eraser). | `[Phase 2 - Android IDC]` | Ported to Android Input Device Configuration (`Vendor_2d1f_Product_005d.idc`). |
| `/etc/grub.d/09_gb2` & `gb2-hw.postinst` | Generates Debian GRUB entries and rebuilds DKMS / initramfs. | `[Phase 1.5 - GRUB]` | Replaced by standalone `W737A_EFI:/EFI/BOOT/grub.cfg` keeping rescue Linux at `default=0`, permanent `efi=noruntime`, and one-shot `next_entry` via `grubenv`. |
