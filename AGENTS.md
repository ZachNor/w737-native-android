# Project Invariants: Native UEFI Android for Samsung Galaxy Book 2 (SM-W737PZ)

## 1. Mục tiêu kiến trúc & Bảo toàn Windows 11
- Xây dựng **Native Bare-Metal Android (LineageOS-based, giao diện desktop đa cửa sổ kiểu Bliss OS)** boot trực tiếp qua `grub-arm64-efi` (standalone, không dùng shim) trên `SM-W737PZ` (SDM850, 4GB RAM, UFS `KLUDG4U1EA` 128GB, UEFI `P02AHF.005`).
- TUYỆT ĐỐI KHÔNG dùng container (Waydroid/LXC) hay daemon Python/bash chạy nền kiểu v1.
- **CẤM đụng vào các phân vùng Windows 11:** Giữ nguyên Windows ESP (`p1`) cùng cơ chế chainload `\EFI\w737android\BOOTAA64.EFI` (qua `bcdedit`) nhảy sang phân vùng `W737A_EFI` (512 MiB FAT32) và vùng trống dành cho Android (`W737_ANDROID`, tối thiểu 20 GiB). Phân vùng Windows chỉ được mount **read-only** (để trích blob lúc cài). Giữ khả năng boot môi trường Linux cứu hộ nhỏ (USB Debian cứu hộ) để đọc `/sys/fs/pstore` khi debug kernel/init.
- Repo v1 `cutefish-w737-builder` chỉ được **đọc tham chiếu** ở đúng các dòng patch liệt kê trong `docs/W737_HARDWARE_FACTS.md` Mục 6. Không sửa, không chạy, không chép script bash/Python của v1.

## 2. Nguồn sự thật phần cứng bắt buộc (`docs/`)
- Luôn đọc `docs/W737_HARDWARE_FACTS.md` và `docs/V1_POSTMORTEM.md` trước khi đề xuất bất kỳ thay đổi nào về kernel, DTB, phân vùng, firmware hoặc HAL.
- **4 bất biến phần cứng sống còn không được bỏ sót:**
  1. **PE Header Patch:** Mọi image kernel ARM64 biên dịch ra PHẢI qua bước vá PE header theo đúng offset `e_lfanew` trong `docs/W737_HARDWARE_FACTS.md` (xóa Certificate Directory, xóa toàn bộ `DllCharacteristics` và `CheckSum`), kèm cmdline bắt buộc (`efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto ...`). CI phải chạy `check` sau `patch` như một cổng chặn: image chưa vá thì không được xuất artifact. Entry GRUB **mặc định** luôn giữ `efi=noruntime`. Thử nghiệm bỏ cờ này chỉ được làm ở entry phụ, không mặc định.
  2. **UFS 4K Sector & Clkgate:** Ổ UFS `KLUDG4U1EA` dùng sector logic **4096 byte** (mọi image `ext4`/`erofs`/`f2fs`/FAT (`-S 4096`) và cấu hình `BoardConfig.mk` phải khớp block/sector 4096 B; không bao giờ `dd` nguyên ảnh đĩa lên UFS, chỉ tạo/ghi từng phân vùng trên thiết bị). Clock gating trên `1d84000.ufshc` phải được tắt **trong kernel** (quirk của `ufs-qcom` cho `samsung,w737`), không được dựa vào udev hay init.rc.
  3. **Nguồn Driver & DTB:** `gb2-hw_1.1.9+valadis6` (sha256 `63eaec29192d5880446e2741a838dd3885d7bf959e1b6c89126e9d69fc425b66`) có **8 module DKMS ghim vào Linux `6.12.107`**: `gb2-display` (fork `drm/msm` đã vá DSI 10nm PLL handoff + DPU gamma/PCC, fork `ti-sn65dsi86`, `panel-w737`), `gb2-venus`, `gb2-wifi` (ath10k `snoc`/`regd`), `gb2-audio` (q6afe/q6apm/q6asm/q6asm-dai + `sdm845.c`), `gb2-power` (thay bằng `gb2_usbc.c` + `gb2-charger.c` từ `GalaxyBook2-Linux@9e2d524`), `gb2-camera`, `gb2-ipa` (thử nghiệm, KHÔNG tích hợp), `gb2-fingerprint` (cần QSEE, KHÔNG tích hợp).
     - Phase 1 dựng trên đúng tag `v6.12.107`. Mỗi thành phần là một commit có trailer `Origin:` + sha256 nguồn. Phải chứng minh tree đã commit trùng với source gb2 sau khi trừ danh sách artifact DKMS (`TRACE_INCLUDE_PATH`, `drm_crtc_internal.h`, `rt5663.h`/`rl6231.h`, mọi `*.ko*`). Chỉ khi phần cứng đã ổn định mới rebase sang `android16-6.12`.
     - Delta v1 gồm đúng 6 bản vá: `USBCPATCH`, `USBCPAST`, `PATCH24BPP`, `PATCHVENUSLIVE`, `VBUSINJ`, `DTSPATCH`. **Bỏ** `PATCHVENUS60` (giống hệt `PATCHVENUSLIVE`) và `patch-gb2-charger.py` (fallback SDI 0/0 đã có sẵn trong `gb2-charger.c@9e2d524`).
     - DTS lấy từ `w737.dtb` của gb2 (sha256 `2411125260feef94605522dd3a2d908c9a02a0c30928b64668671a9cd83ad8e5`), có sẵn `ramoops@bfe00000` (1 MiB). Dùng vùng này cho pstore, không tự chọn địa chỉ mới, trừ khi Phase 0.5 chứng minh nó không an toàn. Biến thể `stock119`/`hotplug` là file `.dts` `#include` base. CẤM dùng script regex sửa mã DKMS hay DTS ở bất kỳ thời điểm nào (lúc runtime hay lúc build).
  4. **Thay thế hoàn toàn `w737-hw-daemon` và hợp đồng userspace của gb2 bằng Native Android HAL / kernel / DT:**
     - Mọi chính sách userspace của gb2 (udev, modprobe.d, initramfs hook, daemon `gb2-*`) phải được liệt kê trong `docs/GB2_USERSPACE_CONTRACT.md` và chuyển thành patch kernel, property DT, dòng `init.rc` hoặc HAL. Không được để rơi mất mục nào.
     - Wi-Fi `WCN3990` (`ath10k_snoc`) + 11 blob Windows DriverStore giao thẳng cho Android `netd`/`wificond`. Cần MSS remoteproc + `rmtfs` + `tqftpserv`.
     - Bluetooth `btqca` trên `898000.serial` (giữ UART PM bật) nối thẳng vào Android Bluetooth HAL.
     - Audio `wcd934x` chuyển cấu hình UCM2 `SM_W737YZSBTEL` sang TinyALSA `mixer_paths` chuẩn của Android (1 tầng âm lượng duy nhất). `CONFIG_QCOM_PD_MAPPER=y`; SoundWire không được runtime-suspend.
     - Gia tốc kế xoay màn hình (`SLPI SSC QRTR service 400`): viết Native C/C++ Sensors HAL giao tiếp trực tiếp qua socket `AF_QIPCRTR`, cấm dùng script poll tốn CPU. Registry SSC phụ thuộc FastRPC (`hexagonrpcd`), cần xử lý trong HAL hoặc daemon vendor native.
     - Media/DRM: giữ `swcodec` hoạt động song song với `v4l2_codec2` của Venus; bỏ fingerprint HAL của Egis `ET510` (do thiếu QSEE/TEE); hướng tới chữ ký `release-keys` + `Widevine L3`. Không giả mạo fingerprint/keybox để lách Play Integrity.

## 3. Phạm vi sửa đổi, Hạ tầng Cloud-Build & Kỷ luật tài nguyên
- Chỉ làm việc trong repo này (series patch kernel, `device/samsung/w737`, `vendor/samsung/w737-firmware`, tooling). CẤM vá bẩn vào `frameworks/base` hay `system/core` của AOSP; SELinux bản hoàn thiện phải ở `enforcing`.
- **Repo GitHub là Public. CẤM commit bất kỳ binary blob độc quyền nào:** 11 blob Windows DriverStore, `*.mbn`/`*.mdt`/`*.b0?`/`*.elf`/`*.tlv`, thư viện/registry cảm biến (`libssc`, `libhexagonrpc`, `hexagonrpcd`, `sns_reg_config`), ACDB, Widevine, `*.ko*`, `*.deb`, `*.zip`, ảnh đĩa. Phải khóa bằng `.gitignore` + một bước CI quét blob.
  - Blob được trích lúc cài đặt từ phân vùng Windows 11 trên UFS (mount ro), hoặc nạp từ nguồn ngoài có kiểm SHA-256 ghi trong `sources.lock`.
  - Artifact CI công khai không được chứa blob Windows hay blob độc quyền của gb2.
  - Log/probe của máy thật (có MAC, serial) không được commit.
- **Máy cục bộ (Windows, Ryzen 9 7940HX, ~15 GB RAM, ~125 GB trống):** chỉ giữ repo mã nguồn (vài chục MB), dùng `git` + `gh` CLI để điều phối CI, đọc log và tải artifact. **KHÔNG cài WSL2, KHÔNG giữ cây build kernel/AOSP cục bộ.**
- **Build chạy trên GitHub Actions, label ghim cứng:**
  - `runs-on: ubuntu-24.04-arm` cho mọi job native ARM64: kernel 6.12, DTB, initramfs, USB cứu hộ (debootstrap native), test QEMU 4Kn.
  - Job nào cần host tool chỉ có bản `linux-x86` (Soong/AOSP, NDK, `lpmake` prebuilt) thì dùng `runs-on: ubuntu-24.04` (x86_64). Lý do: AOSP không hỗ trợ host ARM64.
  - CẤM `ubuntu-latest`, `ubuntu-26.04` (giới hạn tmpfs `/tmp` khoảng 6.3–7.8 GB).
  - Mọi job phải in `df -h`/`free -h` lúc bắt đầu, dừng sớm nếu dưới ngưỡng dung lượng khai báo, đặt `timeout-minutes`, và ghim action bằng commit SHA.
- **Phase 2A** (device images + GSI ARM64 dựng sẵn) phải vừa trần GitHub-hosted runner. **Phase 2B** (build full `system.img`) chỉ chạy trên self-hosted runner tạm thời (VM cloud ≥512 GB SSD) gắn vào chính workflow của repo này. Trên runner AOSP: luôn `SOONG_JAVA_HEAP_SIZE=8G`, `-j` không vượt quá số vCPU (tối đa 8–10).
- **Máy Đích (4GB RAM):** Bắt buộc bật `zram` (50-60% RAM, `lz4`), tinh chỉnh `lmkd` và khóa suspend sâu nếu GMU Adreno 630 chưa vượt qua bài test resume thực tế.

## 4. Chống vòng lặp vá lỗi (2-Strike Rule) & Kỷ luật script
- Mọi chẩn đoán phải dựa trên log thật (`/sys/fs/pstore`, `dmesg`, `logcat`, `tombstones`, log CI). Các mục gắn nhãn `[I]` hoặc `UNVERIFIED` trong `docs/W737_HARDWARE_FACTS.md` phải được xác minh trên máy thật trước khi đóng cứng thành giả định thiết kế.
- CẤM thêm `sleep` vô căn cứ, restart loop che crash hoặc script chồng script. Quá 2 vòng sửa cùng một lỗi chưa dứt thì DỪNG NGAY để rà lại kiến trúc tầng đó.
- Script là file thật trong repo (không giấu code trong heredoc), phải qua `shellcheck` trong CI. Script probe phải chỉ-đọc: không `modprobe`, không `mount`, không ghi sysfs, chỉ ghi vào thư mục output. Mọi thử nghiệm trên máy thật mà có thể treo máy đều phải chạy qua entry GRUB một lần (`next_entry`).
