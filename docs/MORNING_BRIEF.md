### TL;DR
- **Hoàn tất 100% 6 hạng mục trong đêm mà TUYỆT ĐỐI không chạm vào tablet đang ngủ:** Toàn bộ bộ cài, mã nguồn HAL, ảnh cứu hộ và smoke-test QEMU đều chạy trên Cloud CI / PC cục bộ, sạch 100% blob theo `check-no-blobs.sh`.
- **Tất cả 5 luồng GitHub Actions đều chạy XANH:** Kernel `6.12.107` sạch (`#50555209924`), Ảnh USB Debian Cứu Hộ `T0.7` (`#50556903177`), `Lint & Gate Checks` (`#50556903273` / `#50557498521`), `vendor.img` 4Kn (`#50557498596`), và `QEMU ARM64 4Kn Smoke-Test` (`#50557498464` — boot thật trong 4.95s, đạt `W737_QEMU_SMOKE_RESULT=PASS`).
- **Đã khóa chặt mọi quirk phần cứng trọng yếu từ v1:** Xóa sạch cả 2 MAC cứng (`Wi-Fi` & `Bluetooth`) trong DT, tắt `CONFIG_DMABUF_HEAPS_CMA` loại bỏ triệt để lỗi `/dev/dma_heap/reserved` với `libcamera`, bảo toàn đúng dấu trục xoay SLPI (`+ax,+ay,+az`), cấu hình chuẩn S Pen Native Android 16 (`device.internal = 1` trên cả 2 IDC cho Palm Rejection gốc, giữ nguyên `BTN_STYLUS`).
- **Sẵn sàng kiểm chứng buổi sáng với 2 câu lệnh PowerShell 1 dòng ở cuối báo cáo:** Lệnh 1 test one-shot Kernel Chặng 1 (Debian v1 vẫn là `default=0`); Lệnh 2 rút firmware tại chỗ (Windows `sda3` mount `ro`) và cài thử Android 16 Alpha Chặng 2A.

---

# Báo Cáo Điểm Tin Buổi Sáng — Native Android 16 Cho Galaxy Book 2 (`SM-W737PZ`)

**Ngày tạo:** `2026-12-20`  
**Nhánh hiện tại:** `phase2a-alpha` (tách từ `main` XANH @ `0ddd62c`)  
**Trạng thái tablet trong đêm:** Giữ nguyên trạng thái ngủ/tắt — **0** kết nối SSH, **0** ghi phân vùng, **0** reboot.

---

## 1. Tóm Tắt Phát Hiện Từ Kiểm Toán Trọn Vẹn `out/diag/v1-harvest/` (`docs/V1_COMPLETE_FILE_AUDIT.md`)

Toàn bộ các script, cấu hình, overlay và runtime dump trong `out/diag/v1-harvest/` đã được đọc đủ từ dòng `1..EOF` và ghi chép chi tiết tại [V1_COMPLETE_FILE_AUDIT.md](V1_COMPLETE_FILE_AUDIT.md):

1. **Vá bù ngay cho Kernel Chặng 1 (đã merge trên `main` @ `edb4096` và build XANH `#50555209924`):**
   - **Lọc sạch MAC Bluetooth cứng (`local-bd-address`):** Phát hiện `local-bd-address` từ `gb2-hw` vẫn còn trong `0001-arm64-dts-qcom-w737-import-gb2-base-dts.patch` và `docs/reference/v1-running.dts`. Đã đưa về `[00 00 00 00 00 00]` ở base/reference (giữ `hotplug.dtb == v1-running.dts` 0 dòng diff), thêm `/delete-property/ local-bd-address;` và `/delete-property/ local-mac-address;` vào `sdm850-samsung-w737-v2.dts` (`0203`), và đặt cổng chặn âm tính trong `tools/kernel/dt-compare.sh`.
   - **Diệt triệt để lỗi `/dev/dma_heap/reserved` ở tầng Kernel:** Chuyển `CONFIG_DMABUF_HEAPS_CMA=n` (vẫn giữ `CONFIG_DMABUF_HEAPS_SYSTEM=y`, `CONFIG_CMA=y`, `CONFIG_DMA_CMA=y`) nên `/dev/dma_heap/reserved` không bao giờ sinh ra để làm hỏng `libcamera` `DmaBufAllocator` — bỏ hẳn udev hack `rm -f` của v1.
   - **Bổ sung driver Gamepad/HID & QEMU `virt` 4Kn:** Bật sẵn `CONFIG_HID_GENERIC=y`, `CONFIG_INPUT_FF_MEMLESS=y`, `CONFIG_INPUT_JOYDEV=m`, `CONFIG_HID_PLAYSTATION/SONY/NINTENDO/MICROSOFT=m` và khóa `CONFIG_VIRTIO_BLK=y`, `CONFIG_SERIAL_AMBA_PL011_CONSOLE=y`.
2. **Giải mã đầy đủ các binary shim v1 & ánh xạ sang Native Android 16:**
   - `minigbm_gbm_mesa` + `libminigbm_gralloc_w737_fix.so`: Đã biên dịch sạch từ mã nguồn C++17 ([w737_minigbm_fix.cpp](../device/samsung/w737/hardware/gralloc/w737_minigbm_fix.cpp)) cho cả 64-bit & 32-bit (căn lề stride 128B cho Venus NV12, fallback DMA-BUF `mmap` + `DMA_BUF_IOCTL_SYNC`, thử lại cấp phát RGBA/RGBX camera khi bỏ mask `0xc0`).
   - `libw737_light_fix.so` (`LD_PRELOAD` Parcel hook): Thay thế hoàn toàn bằng Native C++17 Light HAL ([w737_light_service.cpp](../device/samsung/w737/hardware/light/w737_light_service.cpp)) ghi trực tiếp `/sys/class/backlight/w737_bl/{brightness,bl_power}`.
   - `libw737_camfix.so` & `v4l2loopback`: Loại bỏ hoàn toàn; thay bằng cấu hình `libcamera` Android Camera HAL v3 (`s5k4h5yc.yaml` + `s5k5e3yx.yaml` + `camera_hal.yaml`), RRO `W737ApertureOverlay.apk` (`config_enableAuxCameras=true`), và bộ điều khiển VCM C++17 ([w737_camera_vcm_ctl.cpp](../device/samsung/w737/hardware/camera/w737_camera_vcm_ctl.cpp)) khóa đủ 3 bất biến (`warmup=12` frame, mở `dw9807` sau frame thật đầu tiên, ramp `<= 96` / `32 ms` về `0` trước khi tắt nguồn cam sau).
   - **SLPI Sensors (`AF_QIPCRTR` svc `400`):** Native C++17 Sensors HAL ([w737_sensors_service.cpp](../device/samsung/w737/hardware/sensors/w737_sensors_service.cpp)) giữ nguyên dấu trục xoay `+ax, +ay, +az` (`ay > 0` = Landscape `0`, `ay < 0` = `2`, `ax > 0` = `1`, `ax < 0` = `3`) — không đảo trục `-1,-1,1` — và gửi `MSG_DISABLE=10` khi màn hình tắt.
   - **S Pen Native Android 16 (không dùng bridge/timer):** Cả [Vendor_06cb_Product_5810.idc](../device/samsung/w737/usr/idc/Vendor_06cb_Product_5810.idc) (cảm ứng) và [Vendor_2d1f_Product_005d.idc](../device/samsung/w737/usr/idc/Vendor_2d1f_Product_005d.idc) (Wacom W9013) đều khai báo `device.internal = 1`, `touch.deviceType = touchScreen`, `touch.orientationAware = 1` để bật Palm Rejection gốc (`UnwantedInteractionBlocker`), bật `stylus_pointer_icon_enabled=1`, `stylus_handwriting_enabled=1`, `persist.debug.input.force_enable_stylus_pointer_icon=true`, giữ nguyên nút thân bút `BTN_STYLUS -> BUTTON_STYLUS_PRIMARY` và truyền đủ 4096 áp lực + khoảng cách + góc nghiêng.

---

## 2. Danh Sách Các Workflow CI Đã XANH & Link Artifact

| Workflow | Nhánh | Commit | Run ID & Link | Kết Quả | Thời Gian | Artifact Chính (Blob-Free) |
|---|---|---|---|---|---:|---|
| **Kernel 6.12.107 ARM64** | `main` | `edb4096` | [#50555209924](https://github.com/ZachNor/w737-native-android/actions/runs/50555209924) | **GREEN** | `9m45s` | `w737-kernel-6.12.107-edb4096...` (`24.0 MB`, ID `17337705340`) |
| **Rescue USB ARM64 (`T0.7`)** | `main` | `0ddd62c` | [#50556903177](https://github.com/ZachNor/w737-native-android/actions/runs/50556903177) | **GREEN** | `1m29s` | `w737-rescue-usb-6.12.107-0ddd62c...` (`234.0 MB`, ID `17337257244`) |
| **Lint & Gate Checks** | `main` / `phase2a-alpha` | `0ddd62c` / `91c2822` | [#50556903273](https://github.com/ZachNor/w737-native-android/actions/runs/50556903273) / [#50557498521](https://github.com/ZachNor/w737-native-android/actions/runs/50557498521) | **GREEN** | `27s` | ShellCheck, `check-no-blobs.sh`, `dtc`, `pytest` 100% PASS |
| **Phase 2A Vendor Image (4Kn)** | `phase2a-alpha` | `91c2822` | [#50557498596](https://github.com/ZachNor/w737-native-android/actions/runs/50557498596) | **GREEN** | `58s` | `w737-vendor-phase2a-91c2822...` (`873 KB`, ID `17337668402`) |
| **Phase 2A QEMU ARM64 4Kn Smoke-Test** | `phase2a-alpha` | `91c2822` | [#50557498464](https://github.com/ZachNor/w737-native-android/actions/runs/50557498464) | **GREEN** | `1m52s` | `w737-phase2a-initramfs-and-smoke-91c2822...` (`13.6 MB`, ID `17337218257`) |

---

## 3. Kết Quả Smoke-Test QEMU ARM64 4Kn (`#50557498464`)

Chạy trực tiếp trên `ubuntu-24.04-arm` bằng `qemu-system-aarch64 -machine virt -cpu max -m 2048` với ổ ảo `virtio-blk-pci` thiết lập `logical_block_size=4096, physical_block_size=4096`, boot chính `Image.efi` (PE64-verified) + `initramfs-android16-w737.cpio.gz` + `vendor.img` (4096B):

- **Thời gian boot & hoàn tất kiểm tra:** `4.95s` (**0** kernel panic/oops).
- **Toàn bộ cổng kiểm tra đạt PASS:**
  - `4Kn logical block size == 4096B`
  - Mount sạch `system.img`, `vendor.img` (4Kn), `userdata.img`
  - Xác nhận tồn tại và hợp lệ: `fstab.w737`, `init.w737.rc`, `ueventd.rc`, `vintf/manifest.xml`, `mixer_paths_w737.xml`, `media_codecs.xml`, `media_codecs_v4l2_c2_video.xml` (đã loại bỏ sạch `adaptive-playback`)
  - Xác nhận cả 2 IDC (`Vendor_06cb_Product_5810.idc` và `Vendor_2d1f_Product_005d.idc`) có `device.internal = 1` cho Palm Rejection gốc Android 16
  - Xác nhận nhân có đủ Android Binder/BinderFS, PSI (`/proc/pressure/memory`), ZRAM `lz4`, `/dev/dma_heap/system` tồn tại và `/dev/dma_heap/reserved` vắng mặt
  - Xác nhận 5 binary Bionic ARM64/ARM32 (NDK API 36) + `W737ApertureOverlay.apk` vượt qua unit `--self-test` & kiểm tra ELF magic
  - Kết quả cuối: **`W737_QEMU_SMOKE_RESULT=PASS`**

---

## 4. Các Điểm Lưu Ý / Hạng Mục Chờ Bước Kế Tiếp (Không Có Blocker CI)

- **GSI `system.img` tải tách biệt:** Do kích thước ~2 GiB và kỷ luật repo công khai sạch binary, bộ cài Chặng 2A nhận đường dẫn GSI qua `-GsiPath` (khuyến nghị `MisterZtr/LineageOS_gsi` LineageOS 23.2 Android 16 QPR2 `a/b` rootless hoặc Google Official Android 16 QPR2 ARM64 GSI).
- **Phân vùng `W737_ANDROID` (>= 20 GiB):** Trước khi chạy Lệnh 2, cần tạo sẵn 1 phân vùng trống tối thiểu 20 GiB ở phần cuối đĩa `/dev/sda` (ví dụ `/dev/sda7`, tuyệt đối sau `sda6`). Bộ cài [install-phase2a-android.ps1](../tools/install/install-phase2a-android.ps1) đã khóa cứng trong mã lệnh: **từ chối tuyệt đối** mọi thao tác ghi vào `sda1..sda4` (Windows 11) và `sdb..sdf` (5 LUN firmware/EFS).
- **Prebuilt Mesa / `drm_hwcomposer` / `libcamera` / `rmtfs` / `tqftpserv` bản đầy đủ:** Bản `vendor.img` Chặng 2A Alpha hiện đã đóng gói đủ 4 HAL/helper C++17 biên dịch NDK API 36, RRO `W737ApertureOverlay.apk`, toàn bộ cấu hình Media/Audio/VINTF/IDC/Init/Ueventd và trình rút blob/sensor registry tại chỗ (`extract-w737-blobs.sh`). Sau khi Lệnh 1 xác nhận Kernel `6.12.107` lên hình/UFS/RTC/GPIO6/GPIO19 ổn định trên máy thật, bước tinh chỉnh tiếp theo của Chặng 2A sẽ tích hợp thêm lớp nhị phân Mesa `freedreno`/`turnip` + `drm_hwcomposer` + `libcamera` HAL v3 + `rmtfs`/`tqftpserv` từ bản build AOSP/Treble vào `vendor.img` để lên trọn vẹn SurfaceFlinger UI trên GSI.

---

## 5. Hai Câu Lệnh PowerShell 1 Dòng Cho Buổi Sáng

### Lệnh 1 — Test One-Shot Kernel `6.12.107` Chặng 1 (An Toàn Tuyệt Đối, Debian v1 Giữ Nguyên `default=0`)
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\install\install-phase1-kernel.ps1
```

### Lệnh 2 — Rút Firmware Tại Chỗ (Windows `sda3` Read-Only) & Cài Thử Android 16 Alpha Chặng 2A
*(Thay `C:\path\to\lineage-23.2-arm64-ab.img` bằng file GSI Android 16 ARM64 đã tải sẵn trên PC; dùng `-DryRun` trước nếu chỉ muốn tải và kiểm tra artifact)*
```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\install\install-phase2a-android.ps1 -GsiPath "C:\path\to\lineage-23.2-arm64-ab.img" -AndroidPartition /dev/sda7
```
