# Project Invariants: Native UEFI Android for Samsung Galaxy Book 2 (SM-W737PZ)

## 1. Mục tiêu kiến trúc & Bảo toàn Windows 11
- Xây dựng **Native Bare-Metal Android (LineageOS-based, giao diện desktop đa cửa sổ kiểu Bliss OS)** boot trực tiếp qua `grub-arm64-efi` (standalone, không dùng shim) trên `SM-W737PZ` (SDM850, 4GB RAM, UFS `KLUDG4U1EA` 128GB, UEFI `P02AHF.005`).
- TUYỆT ĐỐI KHÔNG dùng container (Waydroid/LXC) hay daemon Python/bash chạy nền kiểu v1.
- **CẤM đụng vào các phân vùng Windows 11:** Giữ nguyên Windows ESP (`p1`) cùng cơ chế chainload `\EFI\w737android\BOOTAA64.EFI` (qua `bcdedit`) nhảy sang phân vùng `W737A_EFI` (512 MiB FAT32) và vùng trống dành cho Android (`W737_ANDROID`, tối thiểu 20 GiB). Giữ khả năng boot môi trường Linux cứu hộ nhỏ (từ USB hoặc phân vùng riêng) để đọc `/sys/fs/pstore` khi debug kernel/init.

## 2. Nguồn sự thật phần cứng bắt buộc (`docs/`)
- Luôn đọc `docs/W737_HARDWARE_FACTS.md` và `docs/V1_POSTMORTEM.md` trước khi đề xuất bất kỳ thay đổi nào về kernel, DTB, phân vùng, firmware hoặc HAL.
- **4 bất biến phần cứng sống còn không được bỏ sót:**
  1. **PE Header Patch:** Mọi image kernel ARM64 biên dịch ra PHẢI qua bước vá PE header theo đúng offset `e_lfanew` trong `docs/W737_HARDWARE_FACTS.md` (xóa Certificate Directory, xóa toàn bộ `DllCharacteristics` và `CheckSum`), kèm cmdline bắt buộc (`efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto ...`).
  2. **UFS 4K Sector & Clkgate:** Ổ UFS `KLUDG4U1EA` dùng sector logic **4096 byte** (mọi image `ext4`/`erofs`/`f2fs` và cấu hình `BoardConfig.mk` phải khớp block/sector 4096 B) và phải tắt clock gating trên `1d84000.ufshc` để tránh hỏng dữ liệu ngầm.
  3. **Nguồn Driver & DTB:** Tích hợp chính quy mã C từ `gb2-hw_1.1.9+valadis6` / `GalaxyBook2-Linux@9e2d524` (`gb2-display` 24bpp cho `ti-sn65dsi86`, `gb2-power`/`gb2_usbc` + `gb2-charger` SDI fallback, `gb2-venus`) và `w737-hotplug` DTS kèm 6 bản vá đã định vị trong `docs/W737_HARDWARE_FACTS.md` thẳng vào cây Kernel 6.12 — CẤM dùng script tự sửa mã DKMS bằng regex lúc runtime.
  4. **Thay thế hoàn toàn `w737-hw-daemon` bằng Native Android HAL:**
     - Wi-Fi `WCN3990` (`ath10k_snoc`) + 11 blob Windows DriverStore giao thẳng cho Android `netd`/`wificond`.
     - Bluetooth `btqca` trên `898000.serial` (giữ UART PM bật) nối thẳng vào Android Bluetooth HAL.
     - Audio `wcd934x` chuyển cấu hình UCM2 `SM_W737YZSBTEL` sang TinyALSA `mixer_paths` chuẩn của Android (1 tầng âm lượng duy nhất).
     - Gia tốc kế xoay màn hình (`SLPI SSC QRTR service 400`): viết Native C/C++ Sensors HAL giao tiếp trực tiếp qua socket `AF_QIPCRTR`, cấm dùng script poll tốn CPU.
     - Media/DRM: giữ `swcodec` hoạt động song song với `v4l2_codec2` của Venus; bỏ fingerprint HAL của Egis `ET510` (do thiếu QSEE/TEE); hướng tới chữ ký `release-keys` + `Widevine L3`.

## 3. Phạm vi sửa đổi & Kỷ luật tài nguyên
- Chỉ làm việc trong repo kernel thiết bị, `device/samsung/w737` và `vendor/samsung/w737-firmware`. CẤM vá bẩn vào `frameworks/base` hay `system/core` của AOSP; SELinux bản hoàn thiện phải ở `enforcing`.
- **Máy Build (Ryzen 9 7940HX, 16GB RAM):** Trước khi build AOSP phải xác nhận phân vùng Linux `ext4` trống tối thiểu 350GB + swap NVMe 48-64GB; luôn giới hạn `SOONG_JAVA_HEAP_SIZE=8G` và `-j8` đến `-j10`.
- **Máy Đích (4GB RAM):** Bắt buộc bật `zram` (50-60% RAM, `lz4`), tinh chỉnh `lmkd` và khóa suspend sâu nếu GMU Adreno 630 chưa vượt qua bài test resume thực tế.

## 4. Chống vòng lặp vá lỗi (2-Strike Rule)
- Mọi chẩn đoán phải dựa trên log thật (`/sys/fs/pstore`, `dmesg`, `logcat`, `tombstones`). Các mục gắn nhãn `[I]` hoặc `UNVERIFIED` trong `docs/W737_HARDWARE_FACTS.md` phải được xác minh trên máy thật trước khi đóng cứng thành giả định thiết kế.
- CẤM thêm `sleep` vô căn cứ, restart loop che crash hoặc script chồng script. Quá 2 vòng sửa cùng một lỗi chưa dứt thì DỪNG NGAY để rà lại kiến trúc tầng đó.
