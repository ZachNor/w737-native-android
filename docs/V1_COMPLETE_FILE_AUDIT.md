# Complete V1 File Audit & Native Android 16 Mapping (`SM-W737PZ`)

This audit covers a full line-by-line (`1..EOF`) review of the local v1 reference harvest (`out/diag/v1-harvest/cutefish-w737-builder/`, `out/diag/v1-harvest/tablet-v1-runtime-harvest.tar.gz`, and the live runtime dump tail lines `28808..34946`). All sensitive device identifiers (MACs, BD_ADDRs, UUIDs, tokens) are redacted; zero proprietary blobs are copied into this repository.

---

## 1. Complete File-Read Coverage Table (`1..EOF`)

| # | File / Archive Source | Lines Read | Role in v1 (`Debian + Waydroid`) | Native Android 16 Target |
|---:|---|---:|---|---|
| 1 | `scripts/w737-native-hal.sh` | `1..3359` (EOF) | `libw737_light_fix.so` (LD_PRELOAD backlight), `w737-hw-daemon` (AVRCP/LocalSocket), `PATCHVENUS60`, `c2.v4l2` + `mediaswcodec` XML, Widevine L3 pointer | Native C++17 AIDL `ILights` HAL (`w737_bl`), Layer B Venus patch `0104`, clean `media_codecs*.xml`, drop `w737-hw-daemon` |
| 2 | `scripts/w737-waydroid-a16.sh` | `1..1615` (EOF) | `minigbm_gbm_mesa` 32B->128B stride binary patch, `c2.v4l2` strip `adaptive-playback`, PipeWire anti-pop, GENI I2C `power/control=on`, VCM soft-landing ramp, A16 compat flags, `ro.sf.lcd_density=240`, `Asia/Ho_Chi_Minh` | Source-level `minigbm` 128B align + `vendor.img` codec XML + `init.w737.rc` sysfs/props + Camera HAL VCM ramp |
| 3 | `scripts/w737-native-camera-fix.sh` | `1..1340` (EOF) | `libminigbm_gralloc_w737_fix.so` (`cros_gralloc_driver` 4-symbol hook), `libw737_camfix.so` (32-bit external camera shim), `W737ApertureOverlay` RRO | `minigbm` native fix + Native `libcamera` Android Camera HAL v3 + `W737ApertureOverlay` vendor RRO (drop `libw737_camfix.so` & `v4l2loopback`) |
| 4 | `scripts/w737-camera-bridge.sh` | `1..2131` (EOF) | `w737-camera-ctl`/`autod` driving `libcamera` (`s5k4h5yc` + `dw9807-vcm` & `s5k5e3yx`) via `v4l2loopback`, 12-frame warmup drop, post-first-frame VCM open, contrast AF, VCM park to `0` before stop | Native `libcamera` Android Camera HAL v3 (`simple` + `softISP` `SGRBG10_1X10`) + native `dw9807` VCM helper |
| 5 | `scripts/w737-autorotate.sh` | `1..823` (EOF) | SLPI SSC `AF_QIPCRTR` svc `400` QMI+protobuf client (`LSM6DSM` accel), exact verified axis signs, screen-off `MSG_DISABLE=10` | Native C++17 AIDL Sensors HAL (`AF_QIPCRTR` svc `400`, `LSM6DSM` Accel/Gyro + `AK0991x` Mag, `+ax,+ay,+az` preserved) + `hexagonrpcd` |
| 6 | `scripts/w737-android-polish.sh` | `1..1874` (EOF) | `w737-button-daemon`, `w737-battery-sync`, `w737-device-control` web UI, Waydroid launcher/permissions | Eliminated by native kernel `gpio-keys` Vol+, Health/Power HAL, Wi-Fi/BT HALs, `init.w737.rc` |
| 7 | `scripts/w737-free-orientation.sh` | `1..290` (EOF) | Android 13 `services.jar` DEX bytecode patch (`NOSENSOR -> UNSPECIFIED`) + `am compat` tablet flags | **Never patch `services.jar`** (`AGENTS.md` §3); Android 16 GSI natively supports `wm set-ignore-orientation-request true` + `am compat` flags |
| 8 | `scripts/w737-bluetooth-fix.sh` | `1..719` (EOF) | `uhid`/`hidp`/`hid_*`/`joydev` modules, `898000.serial/power/control=on`, BlueZ A2DP-only & BLE bonding, Waydroid gamepad bridge | Built into Phase 1 kernel config (`HID_*`, `JOYDEV`, `UHID`, `BT_HIDP`) + `init.w737.rc` UART wake lock + Native Android BT HAL (`hci0`) |
| 9 | `scripts/w737-display-24bpp.sh` | `1..197` (EOF) | `PATCH24BPP` on `ti-sn65dsi86.c` (`bpc == 0` -> 24-bpp True Color, reg `0x5b=00`) | Already in Phase 1 Layer B patch `0103-drm-bridge-ti-sn65dsi86-default-24bpp-when-bpc-unset.patch` |
| 10 | `scripts/w737-system-boost.sh` | `1..1585` (EOF) | `usbcore.autosuspend=-1`, `USBCPAST` (100ms PD poll / 5 retries), `schedutil` `policy0` min `576000` + GPU `polling_interval`, S Pen `uinput` bridge + palm rejection | Phase 1 Layer B `0102` + `usbcore.autosuspend=-1` cmdline + `init.w737.rc` CPU/GPU tune + **Native Android 16 S Pen IDC (`UnwantedInteractionBlocker`)** (drop Python bridge!) |
| 11 | `scripts/w737-power-tune.sh` | `1..443` (EOF) | ZRAM `lz4` + `vm.swappiness=60`, `LOCAL` RTC dual-boot note, adaptive clock auto-brightness daemon (no HW ALS) | `init.w737.rc` ZRAM `lz4` (50-60% RAM) + `rtc@6000 allow-set-time` + standard Android brightness slider |
| 12 | `scripts/w737-vp9-boost.sh` | `1..211` (EOF) | Removed legacy `libstagefrighthw.so` OMX wrapper and cleaned spoofed build identity props | Confirmed: never spoof build props (`AGENTS.md` §2.4); use native `c2.v4l2` + `mediaswcodec` |
| 13 | `scripts/w737-widevine-l3.sh` | `1..265` (EOF) | Android 16 Widevine L3 AIDL APEX download/extract reference (`tangorpro`, SHA-256 pinned, exclude `liboemcrypto.so`) | Documented for optional **on-device** install only; **zero Widevine binaries in Git/CI** (`AGENTS.md` §3) |
| 14 | `scripts/w737-spen-hover.sh` | `1..374` (EOF) | `W737HoverOverlay.java` (`app_process64` SurfaceControl ring) | **Replaced** by Native Android 16 `stylus_pointer_icon_enabled=1` + `persist.debug.input.force_enable_stylus_pointer_icon=true` |
| 15 | `scripts/w737-enable-usbc-hotplug.sh` | `1..728` (EOF) | `DTSPATCH` (dual-port Type-C + `ptn36502` + `snps,dis_u3_susphy_quirk`) + `USBCPATCH` (`gb2_usbc.c@9e2d524`) | Already in Phase 1 Layer A `0008`/`0009` + Layer B `0101`/`0106` |
| 16 | `scripts/w737-kernel-dmabuf.sh` & `.github/workflows/build-w737-kernel-dmabuf.yml` | `1..298`, `1..134` (EOF) | Built Debian 6.12 with `DMABUF_HEAPS` + `PSI`; udev rule deleting `/dev/dma_heap/reserved` to protect `libcamera` | **Fixed in Phase 1 Kconfig:** `DMABUF_HEAPS_SYSTEM=y`, `DMABUF_HEAPS_CMA=n` so `/dev/dma_heap/reserved` never exists |
| 17 | `scripts/w737-boot-polish.sh`, `w737-postinstall-fix.sh`, `w737-fingerprint-remove.sh`, `w737-security-harden.sh`, `w737-setup-all.sh`, `w737-selftest.sh`, `copy-w737-firmware.ps1` | `1..EOF` (all) | GRUB `next_entry` template, Egis `ET510` removal confirmation, 11 Windows DriverStore firmware list, full live self-test assertions | Informed `install-phase1-kernel.ps1`, `extract-w737-blobs.sh`, and Phase 2A verification matrix |
| 18 | `android-app/aperture-overlay/` (`AndroidManifest.xml`, `res/values/config.xml`) | `1..9`, `1..4` (EOF) | Vendor RRO `org.lineageos.aperture.auto_generated_rro_vendor__` enabling `config_enableAuxCameras=true` | Included cleanly as source under `device/samsung/w737/overlays/W737ApertureOverlay/` |
| 19 | `w737_missing_drivers_dump.txt` (runtime dump tail) | `28808..34946` (EOF) | ELF symbols of all custom `.so` shims, `vendor.img` layout, ALSA UCM2 `Book2/HiFi.conf`, live `amixer` state, `qrtr-lookup`, `media-ctl` topology, sensor registry JSON/persist list, `libcamera` IPA YAMLs | Direct oracle for `mixer_paths_w737.xml`, `libcamera` IPA YAMLs, Sensors HAL, VINTF manifest, and `extract-w737-blobs.sh` |
| 20 | `tablet-v1-runtime-harvest.tar.gz` | All relevant configs | `etc/udev/rules.d/99-w737-*.rules`, `media_codecs*.xml`, `audio_policy_volumes.xml`, `90-gb2-alsa.conf`, `90-gb2-camera.conf`, `gb2-modem-start`, `w737-ssc-ready`, `W737_*.idc` | Every single udev rule, ALSA/WirePlumber quirk, and startup dependency accounted for below |

---

## 2. Exact Decoded Internals of v1 Binary Shims & Overlays

### 2.1 `minigbm_gbm_mesa` (128-byte HW-Video Stride Alignment)
- **Origin:** `w737-waydroid-a16.sh` (L191–295) binary-patched `/vendor/lib64/libminigbm_gralloc_gbm_mesa.so` in `_Z19gbm_mesa_bo_create2P2bojjjmb`.
- **Root Cause:** Upstream `gbm_mesa` aligned linear HW-video scanout buffers (`force_linear=true; use_scanout=true`, AArch64 sequence `add wN, wM, #0x1f` / `mov w8, #0x101` / `and wN, wN, #~0x1f`) to **32 bytes**. Qualcomm Venus SDM850 (`video12`) and Adreno 630 NV12 (`DRM_FORMAT_NV12`) require **128-byte** stride alignment; 32-byte alignment caused YouTube 480p / 2:1 aspect streams to corrupt or crash `SurfaceFlinger`.
- **Native Android 16 Mapping:** Patch `gbm_mesa` **at source level** (`ALIGN(width, 128)` for `DRM_FORMAT_NV12` / `BO_USE_HW_VIDEO_DECODER | BO_USE_SCANOUT`) in `device/samsung/w737/hardware/gralloc/`, paired with `CONFIG_DMABUF_HEAPS_CMA=n` so `/dev/dma_heap/reserved` never interferes with DMA-BUF allocation.

### 2.2 `libminigbm_gralloc_w737_fix.so` (`cros_gralloc_driver` 4-Symbol Wrapper)
- **Origin:** `w737-native-camera-fix.sh` (L145–465) compiled a C++ shared library injected via exact 31-byte `DT_NEEDED` rewrite (`libminigbm_gralloc_gbm_mesa.so` -> `libminigbm_gralloc_w737_fix.so`) into `android.hardware.graphics.mapper@4.0-impl.minigbm_gbm_mesa.so` (32/64) and `allocator@4.0-service.minigbm_gbm_mesa` (64).
- **Decoded Mechanism (4 intercepted methods):**
  1. `cros_gralloc_driver::lock(...)`: When `gbm_mesa` `lock()` fails to map a foreign DMA-BUF (camera/codec buffer), falls back to `lseek(fd, 0, SEEK_END)` + `mmap(PROT_READ|PROT_WRITE, MAP_SHARED)` (fallback `PROT_READ`) + `DMA_BUF_IOCTL_SYNC` (`DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW`), locating plane offsets from `cros_gralloc_handle` (`magic == 0xabcddcba` at word 29, `num_planes` at word 34/33, `offsets[i]` at `hwords[12+i]`).
  2. `cros_gralloc_driver::unlock(...)`: Issues `DMA_BUF_IOCTL_SYNC` (`DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW`) and `munmap()` on fallback-mapped handles.
  3. `cros_gralloc_driver::is_supported(...)`: For `RGBA_8888`/`RGBX_8888` (`droid_format` `1`/`2`, `AB24`/`XB24`) requested with `CAMERA_INPUT | CAMERA_OUTPUT` usage (`use_flags & 0xc0`), clears `0xc0` and retries so camera viewfinder buffers pass format validation.
  4. `cros_gralloc_driver::allocate(...)`: Applies the same `use_flags &= ~0xc0` retry on `RGBA_8888`/`RGBX_8888` camera allocations.
- **Native Android 16 Mapping:** Compiled cleanly from source in `device/samsung/w737/hardware/gralloc/` (no ELF `DT_NEEDED` binary surgery!) for `vendor.img`, alongside Mesa `freedreno` (GLES 3.2) + `turnip` (Vulkan) and `drm_hwcomposer`.

### 2.3 `libw737_camfix.so` (32-bit External Camera Shim) — **RETIRED in Native Android 16**
- **Origin:** `w737-native-camera-fix.sh` (L561–1227), 32-bit ARM `LD_PRELOAD` shim for `camera.device@3.4-external-impl.so` paired with Thumb2 binary patching (`YV12 -> RGBA_8888`).
- **Decoded Mechanism:** Tracked `open("/dev/video20"|"21")` to rewrite `ANDROID_LENS_FACING` (`EXTERNAL -> BACK/FRONT`), hijacked `HandleImporter::lockYCbCr` to stash an `RGBA_8888` pointer behind magic `cStride = 0x57375247` (`"W7RG"`), and intercepted `libyuv` (`I420ToNV12 -> I420ToABGR`, repaired YV12/NV21 chroma pointers).
- **Native Android 16 Mapping:** **Completely eliminated.** Native Android 16 uses `libcamera` Android Camera HAL v3 (`simple` pipeline + `softISP` directly consuming `/dev/media0` `acb3000.camss` `SGRBG10_1X10` with `s5k4h5yc.yaml` / `s5k5e3yx.yaml`), plus the hardware-mandatory `dw9807-vcm` rules:
  - Drop the first **12 warmup frames** when opening either sensor stream.
  - Open `/dev/v4l-subdev20` (`dw9807-vcm`) **only after** the first real frame of `s5k4h5yc` (`16-0037`) arrives (shared power rail).
  - Ramp `V4L2_CID_FOCUS_ABSOLUTE` smoothly (`max_step <= 96`, `delay = 32 ms`) back to `0` (plus `25 ms` settle) **before** stopping/powering down `s5k4h5yc` to prevent loud mechanical lens clicks.

### 2.4 `libw737_light_fix.so` (HIDL Backlight `LD_PRELOAD` Shim) — **REPLACED by Native AIDL**
- **Origin:** `w737-native-hal.sh` (L2563–2772), 64-bit `LD_PRELOAD` intercepting `android::hardware::Parcel::readBuffer` (`buffer_size == 20`, `light_type == 0` BACKLIGHT) to compute `1 + (lvl * (max_b - 1) + 127) / 255` and `pwrite` `/sys/class/backlight/w737_bl/brightness` (`max_brightness = 400`).
- **Native Android 16 Mapping:** Replaced by a clean Native C++17 AIDL `android.hardware.light.ILights/default` service (`device/samsung/w737/hardware/light/`) directly driving `/sys/class/backlight/w737_bl/brightness` and `/sys/class/backlight/w737_bl/bl_power` (zero `LD_PRELOAD`, zero `Parcel` hooking).

### 2.5 `W737ApertureOverlay` (Vendor RRO)
- **Origin:** `android-app/aperture-overlay/` (`AndroidManifest.xml` + `res/values/config.xml`).
- **Mechanism:** Static vendor RRO (`org.lineageos.aperture.auto_generated_rro_vendor__`, target `org.lineageos.aperture`, `android:isStatic="true"`, `android:priority="100"`) setting `<bool name="config_enableAuxCameras">true</bool>` so LineageOS Aperture exposes all camera IDs cleanly.
- **Native Android 16 Mapping:** Preserved cleanly under `device/samsung/w737/overlays/W737ApertureOverlay/` and staged in `/vendor/overlay/`.

---

## 3. Critical Hardware & Subsystem Contracts Extracted From v1

### 3.1 SLPI SSC Sensors (`AF_QIPCRTR` Service `400`) — Axis Orientation Proof
- **Transport:** Linux `AF_QIPCRTR` (`42`), QMI service `400` (dynamically discovered via QRTR control socket), QMI request `0x0020`, indications `0x0021`/`0x0022`, TLV `0x01` (protobuf payload) + TLV `0x10` (`1`), responses in TLV `0x02`.
- **Protobuf Messages:** SUID lookup (`SUID_LOW = SUID_HIGH = 0xABABABABABABABAB`, `MSG_REQUEST_SUID = 512`, `MSG_RESPONSE_SUID = 768`), continuous stream enable (`MSG_ENABLE_CONTINUOUS = 513`, float Hz), stream disable (`MSG_DISABLE = 10` — **MUST send on screen-off / sensor deactivate to avoid SLPI power drain**), sample report (`MSG_REPORT_MEASUREMENT = 1025`).
- **Verified Axis Sign Convention (`w737-autorotate.sh` L419–425):**
  - Raw `lsm6dsm` accelerometer from SLPI reports: `ay > 0` = Landscape upright (`rotation=0`), `ay < 0` = inverted (`rotation=2`), `ax > 0` = 90° CCW (`rotation=1`), `ax < 0` = 270° CCW (`rotation=3`).
  - **CRITICAL:** This matches Android `WindowOrientationListener`'s native coordinate frame directly (`+ax, +ay, +az`). Do **NOT** apply Linux `iio-sensor-proxy`'s `ACCEL_MOUNT_MATRIX="-1,0,0;0,-1,0;0,0,1"` (which would flip Android upside down 180°).
- **FastRPC Registry Dependency:** `hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s` serves `/vendor/etc/sensors/config/*.json` + `/mnt/vendor/persist/sensors/registry/` (`sns_reg_config` etc.) + `/vendor/etc/qcom/socinfo/` (`hw_platform=CLS`, `soc_id=321`, `revision=3.1`, `platform_version=65536`). Extracted on-device by `extract-w737-blobs.sh` (never committed to Git).

### 3.2 Audio `wcd934x` + Q6ASM/SLIMbus (UCM2 `Book2` -> TinyALSA `mixer_paths_w737.xml`)
- **Anti-Pop:** `echo -1 > /sys/devices/platform/sound/*/pmdown_time` (in `init.w737.rc`).
- **ADSP Capture Wedge (`90-gb2-alsa.conf`):** Capture MUST stay stereo `48 kHz 2ch S16_LE` (`hw:0,1`, `MultiMedia2`), never 4-channel, paired with kernel `gb2_q6asm_quiesce_capture()` (already in Phase 1 Layer A `0007`) to prevent ADSP `CMD_CLOSE (0x10bcd)` timeout.
- **Volume:** Single-stage Android volume (`ro.config.media_vol_steps=25`) with `mixer_paths_w737.xml` mapping `speaker`, `headphones`, `builtin-mic`, and `headset-mic` directly from verified `Book2/HiFi.conf` + live `amixer` values.

### 3.3 S Pen (`W9013` `2D1F:005D`) & Touch (`06CB:5810`) — Native Android 16 Architecture
- **Eliminate v1 Python `w737-spen-bridge` and `W737HoverOverlay.java`:** Both were Waydroid/Cage workarounds.
- **Native Android 16 IDC & Palm Rejection:**
  - Both `/vendor/usr/idc/Vendor_06cb_Product_5810.idc` (Synaptics capacitive touch) and `/vendor/usr/idc/Vendor_2d1f_Product_005d.idc` (Wacom `W9013` S Pen) declare:
    ```ini
    device.internal = 1
    touch.deviceType = touchScreen
    touch.orientationAware = 1
    ```
    so Android 16's native `UnwantedInteractionBlocker` activates hardware-grade Palm Rejection automatically during hover and palm rest.
  - Enable native Android 16 stylus UX: `stylus_pointer_icon_enabled=1`, `stylus_handwriting_enabled=1`, `persist.debug.input.force_enable_stylus_pointer_icon=true`.
  - Preserve standard `BTN_STYLUS -> BUTTON_STYLUS_PRIMARY` (no forced eraser remap) and pass full 4096-level `ABS_PRESSURE`, `ABS_DISTANCE`, `ABS_TILT_X`, `ABS_TILT_Y`.
- **GENI I2C Wake Lock:** Keep `/sys/bus/i2c/devices/11-0020/power/control=on`, `/sys/bus/i2c/devices/15-0009/power/control=on`, and parent `geni_se_qup`/`gi2c` `power/control=on` in `init.w737.rc` for zero wakeup lag.

### 3.4 Media Codec2 (`c2.v4l2` + `mediaswcodec`)
- Strip `<Feature name="adaptive-playback" />` from `c2.v4l2.avc.decoder`, `c2.v4l2.hevc.decoder`, and `c2.v4l2.vp9.decoder` in `/vendor/etc/media_codecs_v4l2_c2_video.xml` (avoids Venus DRC `EBUSY` -> 480p YouTube fallback).
- Keep `mediaswcodec` enabled (do **not** set `debug.stagefright.ccodec=0`) so xHE-AAC and software codecs remain functional; cap `c2.android.av1-dav1d.decoder` at `1280x720` (`rank="512"`).
- Props: `media.c2.hal.selection=aidl`, `debug.stagefright.c2-poolmask=0xffffff`, `persist.vendor.v4l2_codec2.rank.decoder=1`, `ro.vendor.v4l2_codec2.decode_concurrent_instances=8`.

### 3.5 Complete Udev Rule Audit (`etc/udev/rules.d/99-w737-*.rules`) -> Native Android 16
| v1 Udev Rule File | Hardware Purpose | Native Android 16 Replacement |
|---|---|---|
| `99-w737-ufs-clkgate-safety.rules` | Disable UFS `1d84000.ufshc` `clkgate_enable` | Kernel Layer C patch `0201` (`ufs-qcom.c`) + `init.w737.rc` belt-and-suspenders check |
| `99-w737-dmabuf.rules` | `/dev/dma_heap/system` `0666`, delete `reserved` | Kernel `CONFIG_DMABUF_HEAPS_CMA=n` (no `reserved` created!) + `ueventd.w737.rc` `0666` on `system` |
| `99-w737-touch-latency.rules` | `power/control=on` on `11-0020`, `15-0009`, `geni_se_qup`, `gi2c` | `init.w737.rc` `on boot` sysfs writes |
| `99-w737-bluetooth.rules` | `898000.serial/power/control=on`, `/dev/uhid` `0660`, gamepads | `init.w737.rc` UART wake lock + `ueventd.w737.rc` `/dev/uhid` + kernel HID/gamepad modules |
| `99-w737-backlight-hal.rules` | `w737_bl` perms, `/dev/rfkill`, `5000000.gpu/polling_interval=10` | `init.w737.rc` + `ueventd.w737.rc` + Native AIDL Light HAL |
| `99-w737-usb-power.rules` | USB `power/control=on` (`usbcore.autosuspend=-1`) | Kernel cmdline `usbcore.autosuspend=-1` + `init.w737.rc` |
| `99-w737-venus.rules` | `/dev/video12`, `/dev/video13` `0666` | `ueventd.w737.rc` `0660 mediacodec mediacodec` (and `media` group) |
| `99-w737-spen.rules` / `99-w737-uinput.rules` / `99-w737-v4l2loopback.rules` | Waydroid Cage `LIBINPUT_IGNORE_DEVICE`, `uinput` proxy, `video20/21` | **Retired** — Native Android InputFlinger + native `libcamera` HAL v3 read hardware nodes directly |

---

## 4. Phase 1 Kernel & DTS Cross-Check Fixes Applied Immediately

Four findings from this complete audit were backported immediately to Phase 1 (`main`) before branching `phase2a-alpha`:

1. **Bluetooth `local-bd-address` Sanitization (`0001`, `v1-running.dts`, `0203`, `dt-compare.sh`):**
   - While Wi-Fi `local-mac-address` had already been zeroed in `0001` and `docs/reference/v1-running.dts`, Bluetooth `local-bd-address` from `gb2-hw` was still present at `serial@898000/bluetooth`.
   - Zeroed `local-bd-address = [00 00 00 00 00 00];` in `0001` and `v1-running.dts` (preserving 0-line `hotplug.dtb == v1-running.dts` equivalence), added `/delete-property/ local-bd-address;` and `/delete-property/ local-mac-address;` to `sdm850-samsung-w737-v2.dts` (`0203`) so `btqca` and `ath10k_snoc` read hardware OTP/NVM addresses cleanly, and added a hard negative gate in `tools/kernel/dt-compare.sh`.
2. **Eliminate `/dev/dma_heap/reserved` at Kernel Build Time (`kernel/configs/android16.fragment`, `check-config.sh`):**
   - Disabled `CONFIG_DMABUF_HEAPS_CMA` while keeping `CONFIG_DMABUF_HEAPS=y`, `CONFIG_DMABUF_HEAPS_SYSTEM=y`, `CONFIG_CMA=y`, and `CONFIG_DMA_CMA=y` so `/dev/dma_heap/reserved` is never created (protecting `libcamera` without any udev delete hack).
3. **Gamepad & Bluetooth HID Kernel Drivers (`kernel/configs/w737.fragment`):**
   - Explicitly enabled `CONFIG_HID_GENERIC=y`, `CONFIG_INPUT_FF_MEMLESS=y`, `CONFIG_INPUT_JOYDEV=m`, `CONFIG_HID_PLAYSTATION=m`, `CONFIG_HID_SONY=m`, `CONFIG_HID_NINTENDO=m`, and `CONFIG_HID_MICROSOFT=m` (matching `w737-bluetooth-fix.sh`).
4. **QEMU ARM64 `virt` 4Kn Built-Ins (`kernel/configs/w737.fragment`, `check-config.sh`):**
   - Explicitly locked `CONFIG_VIRTIO_PCI=y`, `CONFIG_VIRTIO_MMIO=y`, `CONFIG_VIRTIO_BLK=y`, `CONFIG_SERIAL_AMBA_PL011=y`, and `CONFIG_SERIAL_AMBA_PL011_CONSOLE=y` so the exact same PE64 `Image.efi` runs both real `SM-W737PZ` hardware and CI QEMU ARM64 4Kn smoke tests.
