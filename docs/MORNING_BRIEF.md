### TL;DR
- **Hoàn tất nâng cấp toàn bộ `vendor.img` (4Kn) Chặng 2A lên đủ bộ binary mã nguồn mở cho Android 16 GSI mà TUYỆT ĐỐI không chạm vào tablet và giữ Git 100% sạch blob:** 12 gói mã nguồn mở được ghim SHA-256 trong [sources-vendor.lock](../sources-vendor.lock) và biên dịch chéo sang ARM64 Bionic trên GitHub Actions.
- **Đóng gói đủ 28 ELF AArch64/ARM32 chuẩn Bionic vào `vendor.img` 4Kn mới (`128 MiB` ext4 / `43 MiB` payload / `11.34 MiB` `.zst`):** Bổ sung đầy đủ `libdrm 2.4.134`, `Mesa 25.3.6` (`freedreno` EGL/GLES/GBM + `turnip` Vulkan), `drm_hwcomposer` (`HWC3` AIDL V4), `libcamera 0.7.2` Android Camera HAL v3 (`simple` + `softISP`), `qrtr 1.2` + `rmtfs 1.3` + `tqftpserv 1.3`, và `hexagonrpc 0.5.0` (`hexagonrpcd`).
- **Tất cả các luồng GitHub Actions đều chạy XANH 100% và cả 2 lệnh `-DryRun` cục bộ đều PASS:** `Lint & Gate Checks` (`#50578408626` `phase2a-alpha`, `#50577461069` `main`), `Phase 2A Vendor Image (4Kn)` (`#50578408625`, `7m38s`), `Phase 2A QEMU ARM64 4Kn Smoke-Test` (`#50578408624`, `6m19s` — kiểm chứng `LABEL=W737_A16` trong QEMU); đã tải sẵn `LineageOS-23.2-20260524-GAPPS-EXT4-GSI.img` (`raw-ext4`, `4096 B`) + Rescue USB về `C:\Users\ASUS\Downloads\w737-gsi\` ngoài repo.
- **Sẵn sàng kiểm chứng buổi sáng với 2 câu lệnh PowerShell 1 dòng đã điền sẵn đường dẫn & tham số HCTL mới ở Mục 5:** Lệnh 1 test one-shot Kernel Chặng 1 (dò `W737A_EFI` theo `HCTL 0:0:0:0 part 5`, `Debian v1` giữ nguyên `default=0`); Lệnh 2 rút firmware `ro` từ `HCTL 0:0:0:0 part 3` + `HCTL 0:0:0:4 MSADP` và cài thử Android 16 Alpha lên phân vùng riêng `W737_A16` (`-AndroidPartNum 7`).

---

# Báo Cáo Điểm Tin Buổi Sáng — Native Android 16 Cho Galaxy Book 2 (`SM-W737PZ`)

**Ngày cập nhật:** `2026-12-20`  
**Nhánh hiện tại:** `phase2a-alpha` (tách từ `main` XANH @ `0ddd62c`)  
**Trạng thái tablet:** Giữ nguyên trạng thái tắt/ngủ — **0** kết nối SSH, **0** chạy PS1, **0** ghi phân vùng, **0** reboot.

---

## 1. Tóm Tắt Nâng Cấp `vendor.img` 4Kn Chặng 2A (Cross-Compile Mã Nguồn Mở Trên Cloud CI)

Toàn bộ stack đồ họa, hiển thị, camera HAL v3 và dịch vụ Qualcomm QRTR/FastRPC nay được biên dịch tự động từ mã nguồn mở ghim SHA-256 trong [sources-vendor.lock](../sources-vendor.lock) bằng [build-vendor-components.sh](../tools/phase2a/build-vendor-components.sh) + [build-vendor-img.sh](../tools/phase2a/build-vendor-img.sh):

- **Dung lượng `vendor.img` mới (kiểm chứng trực tiếp từ `vendor-build-summary.txt` trên CI `#50562574233`):**
  - **Dung lượng phân vùng ảnh ext4 4Kn (`block_size=4096`):** **`128 MiB`** (`134,217,728 bytes`)
  - **Dung lượng payload thực tế bên trong `/vendor`:** **`43 MiB`** (`staged_payload_mib=43`, gồm **`28` ELF** AArch64/ARM32 đã kiểm tra sạch phụ thuộc glibc qua `readelf -d`)
  - **Dung lượng file nén artifact `vendor.img.zst`:** **`11,891,005 bytes` (~`11.34 MiB`)** (artifact zip trên GitHub Actions: `11,887,953 bytes`)
- **Thành phần nhị phân ARM64 Bionic (API 36) mới đóng gói trong `vendor.img`:**
  1. **`libdrm 2.4.134` + Mesa `25.3.6` (`freedreno` & `turnip`):**
     - `/vendor/lib64/libdrm.so`, `/vendor/lib64/libdrm_freedreno.so`
     - `/vendor/lib64/egl/libEGL_mesa.so`, `libGLESv1_CM_mesa.so`, `libGLESv2_mesa.so`
     - `/vendor/lib64/libgallium_dri.so`, `/vendor/lib64/libgbm_mesa.so` (+ symlink `libgbm.so`), `/vendor/lib64/gbm/dri_gbm.so`
     - `/vendor/lib64/hw/vulkan.freedreno.so` (Turnip Vulkan ICD trên KMD `msm`)
  2. **`drm_hwcomposer` (Android 16 `hwc3` AIDL V4, commit `3fc5c3d4bd`):**
     - Biên dịch trong container `android16-release` (SDK 36, `bp2a`) aospless chính thức của Freedesktop (`x86_64_aospless:20250815_a16--aec7a6ce7bb38902c70641526f6611e27141784a`):
     - `/vendor/bin/hw/android.hardware.composer.hwc3-service.drm`
     - `/vendor/etc/init/hwc3-drm.rc` + `/vendor/etc/vintf/manifest/hwc3-drm.xml` (đã gỡ bỏ khai báo `composer3` trùng lặp khỏi [manifest.xml](../device/samsung/w737/etc/vintf/manifest.xml))
  3. **`libcamera 0.7.2` Android Camera HAL v3 (`simple` pipeline + `softISP` IPA):**
     - Liên kết tĩnh với `libyaml 0.2.5`, `libexif 0.6.26`, `libjpeg-turbo 3.1.0`, `libyuv`:
     - `/vendor/lib64/hw/camera.libcamera.so` (+ symlink `/vendor/lib64/libcamera-hal.so`), `/vendor/lib64/libcamera.so`, `/vendor/lib64/libcamera-base.so`, `/vendor/lib64/libcamera/ipa/ipa_soft_simple.so`, `/vendor/lib64/libc++_shared.so`
     - Đã stage [camera_hal.yaml](../device/samsung/w737/etc/camera/camera_hal.yaml) tại cả `/vendor/etc/libcamera/camera_hal.yaml` và `/vendor/etc/camera/camera_hal.yaml`
  4. **`qrtr 1.2` + `rmtfs 1.3` + `tqftpserv 1.3` (cho WCN3990 Wi-Fi / MSS remoteproc):**
     - `/vendor/lib64/libqrtr.so`, `/vendor/bin/qrtr-ns`, `qrtr-lookup`, `qrtr-cfg`
     - `/vendor/bin/rmtfs` (biên dịch `-DANDROID`, chạy qua [w737-boot-tune.sh](../device/samsung/w737/bin/w737-boot-tune.sh) `rmtfs-daemon` tự dò đường dẫn UFS `by-name` cho `modemst1/2`, `fsg`, `fsc` kèm cờ `-r` read-only và `androidboot.boot_devices=soc@0/1d84000.ufshc`)
     - `/vendor/bin/tqftpserv`
  5. **`hexagonrpc 0.5.0` (`hexagonrpcd` mã nguồn mở từ `linux-msm/hexagonrpc`):**
     - `/vendor/lib64/libhexagonrpc.so`, `/vendor/bin/hexagonrpcd` (gọi qua [w737-boot-tune.sh](../device/samsung/w737/bin/w737-boot-tune.sh) khi có `/dev/fastrpc-sdsp`)
- **Thành phần W737 sẵn có giữ nguyên từ vòng kiểm toán `v1-harvest` ([V1_COMPLETE_FILE_AUDIT.md](V1_COMPLETE_FILE_AUDIT.md)):**
  - 4 HAL/helper C++17 (`android.hardware.lights-service.w737`, `android.hardware.sensors-service.w737` giữ nguyên `+ax,+ay,+az`, `w737-camera-vcm-ctl`, `libminigbm_gralloc_w737_fix.so` 64/32-bit), `W737ApertureOverlay.apk`, toàn bộ cấu hình Media (`adaptive-playback` đã gỡ sạch), Audio UCM2 -> `mixer_paths_w737.xml`, Native S Pen Android 16 IDC (`device.internal = 1` trên cả `06CB:5810` và `2D1F:005D`), và `CONFIG_DMABUF_HEAPS_CMA=n` trong Kernel `6.12.107`.

---

## 2. Danh Sách Các Workflow CI Đã XANH & Link Artifact

| Workflow | Nhánh | Commit | Run ID & Link | Kết Quả | Thời Gian | Artifact Chính (Blob-Free) |
|---|---|---|---|---|---:|---|
| **Kernel 6.12.107 ARM64** | `main` | `edb4096` | [#50555209924](https://github.com/ZachNor/w737-native-android/actions/runs/50555209924) | **GREEN** | `9m45s` | `w737-kernel-6.12.107-edb4096...` (`24.0 MB`, ID `17337705340`) |
| **Rescue USB ARM64 (`T0.7`)** | `main` | `0ddd62c` | [#50556903177](https://github.com/ZachNor/w737-native-android/actions/runs/50556903177) | **GREEN** | `1m29s` | `w737-rescue-usb-6.12.107-0ddd62c...` (`234.0 MB`, ID `17337257244`) |
| **Lint & Gate Checks (`main`)** | `main` | `d19ee99` | [#50577461069](https://github.com/ZachNor/w737-native-android/actions/runs/50577461069) | **GREEN** | `25s` | Đồng bộ fix `install-phase1-kernel.ps1` (HCTL `0:0:0:0` part 5) |
| **Lint & Gate Checks** | `phase2a-alpha` | `b04fc88` | [#50578408626](https://github.com/ZachNor/w737-native-android/actions/runs/50578408626) | **GREEN** | `28s` | ShellCheck, `check-no-blobs.sh`, `sources*.lock`, `dtc`, `pytest` 100% PASS |
| **Phase 2A Vendor Image (4Kn)** | `phase2a-alpha` | `b04fc88` | [#50578408625](https://github.com/ZachNor/w737-native-android/actions/runs/50578408625) | **GREEN** | `7m38s` | `w737-vendor-phase2a-b04fc88...` (`11,890,365 B` / `11.34 MiB`, ID `17346533687`) |
| **Phase 2A QEMU ARM64 4Kn Smoke-Test** | `phase2a-alpha` | `b04fc88` | [#50578408624](https://github.com/ZachNor/w737-native-android/actions/runs/50578408624) | **GREEN** | `6m19s` | `w737-phase2a-initramfs-and-smoke-b04fc88...` (`13,572,504 B` / `12.94 MiB`, ID `17346736623`) |

---

## 3. Kết Quả Smoke-Test QEMU ARM64 4Kn (`#50578408624`)

Chạy trên `ubuntu-24.04-arm` bằng `qemu-system-aarch64 -machine virt -cpu max -m 2048` với ổ ảo `virtio-blk-pci` (`logical_block_size=4096, physical_block_size=4096`), boot `Image.efi` + `initramfs-android16-w737.cpio.gz` + `vendor.img` (128 MiB 4Kn):

- **Thời gian boot & hoàn tất kiểm tra:** `5.19s` (**0** kernel panic/oops, poweroff sạch tại `5.23s`).
- **Toàn bộ cổng kiểm tra đạt PASS:**
  - `4Kn logical block size == 4096B`, mount sạch `system.img`, `vendor.img` (4Kn), `userdata.img`
  - Hợp lệ toàn bộ cấu hình: `fstab.w737`, `init.w737.rc`, `ueventd.rc`, `vintf/manifest.xml`, `hwc3-drm.rc`, `hwc3-drm.xml`, `mixer_paths_w737.xml`, `media_codecs.xml`, `media_codecs_v4l2_c2_video.xml` (đã loại bỏ `adaptive-playback`), và `device.internal = 1` trên cả 2 IDC cảm ứng & S Pen
  - Xác nhận nhân có Android Binder/BinderFS, PSI (`/proc/pressure/memory`), ZRAM `lz4`, `/dev/dma_heap/system` tồn tại và `/dev/dma_heap/reserved` vắng mặt
  - Xác nhận ELF hợp lệ trên toàn bộ nhị phân mới trong `vendor.img` 4Kn: `libdrm.so`, `libdrm_freedreno.so`, `libEGL_mesa.so`, `libGLESv1_CM_mesa.so`, `libGLESv2_mesa.so`, `libgbm.so`, `vulkan.freedreno.so`, `android.hardware.composer.hwc3-service.drm`, `libcamera.so`, `libcamera-base.so`, `camera.libcamera.so`, `ipa_soft_simple.so`, `libc++_shared.so`, `libqrtr.so`, `qrtr-ns`, `rmtfs`, `tqftpserv`, `libhexagonrpc.so`, `hexagonrpcd`, cùng 4 HAL/helper W737
  - Kết quả cuối: **`W737_QEMU_SMOKE_RESULT=PASS`**

---

## 4. Các Điểm Cần Lưu Ý Khi Mang Lên Máy Thật (`SM-W737PZ`)

- **Dò đĩa theo SCSI HCTL (không gán cứng `/dev/sda*`/`/dev/sde6`) & Tách nhãn `W737_A16`:** Kiểm tra `lsblk` thực tế trên máy cho thấy thứ tự `/dev/sd*` của các LUN UFS có thể bị đảo (ví dụ LUN 0 `0:0:0:0` là `/dev/sdc`, còn `/dev/sda` là LUN 3 `0:0:0:3`), đồng thời phân vùng Debian v1 (part 6, `/`) đang mang sẵn `LABEL=W737_ANDROID` và `PARTLABEL=W737_ANDROID`. Toàn bộ bộ cài và `ramdisk/init` đã chuyển sang dò theo **`HCTL 0:0:0:0`**, bảo vệ tuyệt đối part `1..4` (Windows 11), part `5` (`W737A_EFI`, không format), part `6` (Debian v1 `/` mang nhãn `W737_ANDROID`) và toàn bộ LUN có `HCTL != 0:0:0:0`. Android 16 dùng nhãn riêng **`W737_A16`** (cả `LABEL` lẫn `PARTLABEL`) trên part `7`+ (>= 20 GiB).
- **Trích xuất blob độc quyền tại chỗ (không có trong Git/CI):** Repo và `vendor.img` hoàn toàn sạch blob; Lệnh 2 chạy [extract-w737-blobs.sh](../tools/install/extract-w737-blobs.sh) trên thiết bị (dò Windows `HCTL 0:0:0:0 part 3` `ntfs` mount `ro`, đọc `MSADP` từ `HCTL 0:0:0:4 PARTLABEL=MSADP` không cần gán cứng `sde6`) để lấy 11 blob Qualcomm (`wlanmdsp.mbn`, `qcdsp*.mbn`, `qcadsp850.mbn`, `qcslpi850.mbn`, `qcvss850.mbn`, `qcdxkmsuc850.mbn`, ...), `msadp`, và sensor registry cho `hexagonrpcd` (`/mnt/vendor/persist/sensors/`).
- **An toàn Modem EFS & SELinux:** `vendor.rmtfs` được cấu hình cờ `-r` (chỉ đọc) qua bộ dò `rmtfs-daemon` để không ghi đè `modemst1`/`modemst2` trên LUN 5 (`HCTL 0:0:0:5`) trong giai đoạn Alpha; cấu hình `sepolicy` vendor và hoàn thiện bộ HAL phụ trợ còn lại (`minigbm_gbm_mesa` `allocator@4.0`/`mapper@4.0`, `v4l2_codec2`, Audio/BT/Wi-Fi HALs tùy chọn bên ngoài GSI) sẽ được tinh chỉnh dựa trên `adb logcat` / `dmesg` thực tế sau lần boot đầu tiên.
- **Lưu ý nhỏ về dung lượng `vendor.img` (`128 MiB`):** `vendor.img` chỉ là 1 file ext4 `128 MiB` nằm trong `/mnt/store/android/vendor.img` trên phân vùng `W737_A16` (>= 20 GiB).

---

## 5. Hai Câu Lệnh PowerShell 1 Dòng Cho Buổi Sáng

> **GSI & Rescue USB đã tải và giải nén sẵn ngoài repo tại `C:\Users\ASUS\Downloads\w737-gsi\`:**
> - **Android 16 GSI (`LineageOS 23.2` `GAPPS-EXT4`):** `C:\Users\ASUS\Downloads\w737-gsi\LineageOS-23.2-20260524-GAPPS-EXT4-GSI.img` (`3,446,353,920 bytes` / `3.210 GiB`, `raw-ext4`, `fs_block_size=4096`, `mod4096=0`, SHA-256 `321ff2fc3a498109bec94a38b515f3c709cc1534320c897cddb587f6aa4303d4` — khớp trực tiếp `fstab.w737` + `ramdisk/init`).
> - **Rescue USB ARM64 (`T0.7`):** `C:\Users\ASUS\Downloads\w737-gsi\rescue-usb\w737-rescue-usb-arm64.img.zst` (`234,271,077 bytes`, đã kiểm `SHA256SUMS` khớp `ae2af93f539ba6d803895d37367ffff37bd49a03bc742fe71efec665eb1eaa72`).

### Lệnh 1 — Test One-Shot Kernel `6.12.107` Chặng 1 (An Toàn Tuyệt Đối, Dò `W737A_EFI` Theo `HCTL 0:0:0:0 part 5`)
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\install\install-phase1-kernel.ps1
```

### Lệnh 2 — Rút Firmware Tại Chỗ (`HCTL 0:0:0:0 part 3` RO + `0:0:0:4 MSADP`) & Cài Thử Android 16 Alpha Lên `W737_A16` (`part 7`)
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -GsiPath "C:\Users\ASUS\Downloads\w737-gsi\LineageOS-23.2-20260524-GAPPS-EXT4-GSI.img" -AndroidPartNum 7
```
