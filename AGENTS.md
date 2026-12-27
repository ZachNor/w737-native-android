# Project Invariants: Native UEFI Android for Samsung Galaxy Book 2 (SM-W737PZ)

## 1. Mục tiêu kiến trúc & Bảo toàn Windows 11
- Xây dựng **Native Bare-Metal Android (LineageOS-based, giao diện desktop đa cửa sổ kiểu Bliss OS)** boot trực tiếp qua `grub-arm64-efi` (standalone, không dùng shim) trên `SM-W737PZ` (SDM850, 4GB RAM, UFS `KLUDG4U1EA` 128GB, UEFI `P02AHF.005`).
- TUYỆT ĐỐI KHÔNG dùng container (Waydroid/LXC) hay daemon Python/bash chạy nền kiểu v1.
- **CẤM đụng vào các phân vùng Windows 11:** Giữ nguyên Windows ESP (`p1`) cùng cơ chế chainload `\EFI\w737android\BOOTAA64.EFI` (qua `bcdedit`) nhảy sang phân vùng `W737A_EFI` (512 MiB FAT32) và vùng trống dành cho Android (`W737_ANDROID`, tối thiểu 20 GiB). Phân vùng Windows chỉ được mount **read-only** (để trích blob lúc cài). Giữ khả năng boot môi trường Linux cứu hộ nhỏ (trên UFS hoặc USB Debian cứu hộ) để đọc `/sys/fs/pstore` khi debug kernel/init.
- Repo v1 `cutefish-w737-builder` chỉ được **đọc tham chiếu** ở đúng các dòng patch liệt kê trong `docs/W737_HARDWARE_FACTS.md` Mục 6. Không sửa, không chạy, không chép script bash/Python của v1.

## 2. Nguồn sự thật phần cứng bắt buộc (`docs/`)
- Luôn đọc `docs/W737_HARDWARE_FACTS.md` và `docs/V1_POSTMORTEM.md` trước khi đề xuất bất kỳ thay đổi nào về kernel, DTB, phân vùng, firmware hoặc HAL.
- **4 bất biến phần cứng sống còn không được bỏ sót:**
  1. **PE Header Patch:** Mọi image kernel ARM64 biên dịch ra PHẢI qua bước vá PE header (`tools/pe/w737-pe-patch.py`) theo đúng offset `e_lfanew` trong `docs/W737_HARDWARE_FACTS.md` (xóa Certificate Directory, xóa toàn bộ `DllCharacteristics` và `CheckSum`), kèm cmdline bắt buộc (`efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto ...`). CI phải chạy `check` sau `patch` như một cổng chặn: image chưa vá thì không được xuất artifact. Mọi entry GRUB PHẢI giữ cố định `efi=noruntime` vĩnh viễn (hủy bỏ mọi thử nghiệm bỏ `efi=noruntime` do UEFI `P02AHF.005` đã xác nhận hỏng header bảng `EFI Memory Attributes`, `version -1347440721`).
  2. **UFS 4K Sector & Clkgate:** Ổ UFS `KLUDG4U1EA` dùng sector logic **4096 byte** (mọi image `ext4`/`erofs`/`f2fs`/FAT (`-S 4096`) và cấu hình `BoardConfig.mk` phải khớp block/sector 4096 B; không bao giờ `dd` nguyên ảnh đĩa lên UFS, chỉ tạo/ghi từng phân vùng trên thiết bị). Clock gating trên `1d84000.ufshc` phải được tắt **trong kernel** (quirk của `ufs-qcom` cho `samsung,w737`), không được dựa vào udev hay init.rc.
  3. **Nguồn Driver & DTB:** `gb2-hw_1.1.9+valadis6` (sha256 `63eaec29192d5880446e2741a838dd3885d7bf959e1b6c89126e9d69fc425b66`) có **8 module DKMS ghim vào Linux `6.12.107`**: `gb2-display` (fork `drm/msm` đã vá DSI 10nm PLL handoff + DPU gamma/PCC, fork `ti-sn65dsi86`, `panel-w737`), `gb2-venus`, `gb2-wifi` (ath10k `snoc`/`regd`), `gb2-audio` (q6afe/q6apm/q6asm/q6asm-dai + `sdm845.c`), `gb2-power` (thay bằng `gb2_usbc.c` + `gb2-charger.c` từ `GalaxyBook2-Linux@9e2d524`), `gb2-camera`, `gb2-ipa` (thử nghiệm, KHÔNG tích hợp), `gb2-fingerprint` (cần QSEE, KHÔNG tích hợp).
     - Phase 1 dựng trên đúng tag `v6.12.107`. Mỗi thành phần là một commit có trailer `Origin:` + sha256 nguồn. Phải chứng minh tree đã commit trùng với source gb2 sau khi trừ danh sách artifact DKMS (`TRACE_INCLUDE_PATH`, `drm_crtc_internal.h`, `rt5663.h`/`rl6231.h`, mọi `*.ko*`). Chỉ khi phần cứng đã ổn định mới rebase sang `android16-6.12`.
     - Delta v1 gồm đúng 6 bản vá: `USBCPATCH`, `USBCPAST`, `PATCH24BPP`, `PATCHVENUSLIVE`, `VBUSINJ`, `DTSPATCH`. **Bỏ** `PATCHVENUS60` (giống hệt `PATCHVENUSLIVE`) và `patch-gb2-charger.py` (fallback SDI 0/0 đã có sẵn trong `gb2-charger.c@9e2d524`).
     - DTS lấy từ `w737.dtb` của gb2 (sha256 `2411125260feef94605522dd3a2d908c9a02a0c30928b64668671a9cd83ad8e5`), có sẵn `ramoops@bfe00000` (1 MiB). Dùng vùng này cho pstore, không tự chọn địa chỉ mới, trừ khi Phase 0.5 chứng minh nó không an toàn. Biến thể `stock119`/`hotplug` là file `.dts` `#include` base. CẤM dùng script regex sửa mã DKMS hay DTS ở bất kỳ thời điểm nào (lúc runtime hay lúc build).
     - Đối chiếu DTB máy thật: Không commit `*.dtb` nhị phân. `running.dtb` thu từ probe được dịch ngược bằng `dtc -I dtb -O dts -s` ra `docs/reference/v1-running.dts` (đã xóa sạch serial/seed/MAC trong `/chosen` nếu có) kèm `docs/reference/v1-running.dtb.sha256` để CI diff bằng text.
  4. **Thay thế hoàn toàn `w737-hw-daemon` và hợp đồng userspace của gb2 bằng Native Android HAL / kernel / DT:**
     - Mọi chính sách userspace của gb2 (udev, modprobe.d, initramfs hook, daemon `gb2-*`) phải được liệt kê trong `docs/GB2_USERSPACE_CONTRACT.md` và chuyển thành patch kernel, property DT, dòng `init.rc` hoặc HAL. Không được để rơi mất mục nào.
     - Wi-Fi `WCN3990` (`ath10k_snoc`) + 11 blob Windows DriverStore giao thẳng cho Android `netd`/`wificond`. Cần MSS remoteproc + `rmtfs` + `tqftpserv`.
     - Bluetooth `btqca` trên `898000.serial` (giữ UART PM bật) nối thẳng vào Android Bluetooth HAL.
     - Audio `wcd934x` chuyển cấu hình UCM2 `SM_W737YZSBTEL` sang TinyALSA `mixer_paths` chuẩn của Android (1 tầng âm lượng duy nhất). `CONFIG_QCOM_PD_MAPPER=y`; SoundWire không được runtime-suspend.
     - Gia tốc kế xoay màn hình (`SLPI SSC QRTR service 400`): viết Native C/C++ Sensors HAL giao tiếp trực tiếp qua socket `AF_QIPCRTR`, cấm dùng script poll tốn CPU. Registry SSC phụ thuộc FastRPC (`hexagonrpcd`), cần xử lý trong HAL hoặc daemon vendor native.
     - Media/DRM: giữ `swcodec` hoạt động song song với `v4l2_codec2` của Venus; bỏ fingerprint HAL của Egis `ET510` (do thiếu QSEE/TEE); hướng tới chữ ký `release-keys` + `Widevine L3`. Không giả mạo fingerprint/keybox để lách Play Integrity.

## 3. Phạm vi sửa đổi, Hạ tầng Cloud-Build & Kỷ luật tài nguyên
- Chỉ làm việc trong repo này (series patch kernel, `device/samsung/w737`, `vendor/samsung/w737-firmware`, tooling). CẤM vá bẩn vào `frameworks/base` hay `system/core` của AOSP; SELinux bản hoàn thiện phải ở `enforcing`.
- **Repo GitHub đích là `ZachNor/w737-native-android` (Public).** Sau khi hoàn tất probe + backup Phase 0.5, mọi lần push phải vượt qua `tools/ci/check-no-blobs.sh` trên toàn bộ lịch sử Git để đảm bảo sạch blob và dữ liệu nhạy cảm.
- **CẤM commit bất kỳ binary blob độc quyền nào:** 11 blob Windows DriverStore, `*.mbn`/`*.mdt`/`*.b0?`/`*.elf`/`*.tlv`, thư viện/registry cảm biến (`libssc`, `libhexagonrpc`, `hexagonrpcd`, `sns_reg_config`), ACDB, Widevine, `*.ko*`, `*.deb`, `*.zip`, ảnh đĩa, GSI image. Phải khóa bằng `.gitignore` + một bước CI quét blob.
  - Blob được trích lúc cài đặt từ phân vùng Windows 11 trên UFS (mount ro), hoặc nạp từ nguồn ngoài có kiểm SHA-256 ghi trong `sources.lock`.
  - Artifact CI công khai không được chứa blob Windows hay blob độc quyền của gb2.
  - Log/probe thô của máy thật (có MAC, serial) không được commit.
- **Máy cục bộ (Windows, Ryzen 9 7940HX, ~15 GB RAM, ~125 GB trống):** chỉ giữ repo mã nguồn (vài chục MB), dùng `git` + `gh` CLI để điều phối CI, tải artifact và dùng `tools/diag/` để chẩn đoán tablet từ xa. **KHÔNG cài WSL2, KHÔNG giữ cây build kernel/AOSP cục bộ.**
- **Build chạy trên GitHub Actions, label ghim cứng:**
  - `runs-on: ubuntu-24.04-arm` cho mọi job native ARM64: kernel 6.12, DTB, initramfs, USB cứu hộ (debootstrap native), test QEMU 4Kn.
  - `runs-on: ubuntu-24.04` (`x86_64`) cho các job cần host tool `linux-x86` (Soong/AOSP, Android NDK, `lpmake` prebuilt, đóng gói `vendor.img`), kèm một job spike đo thử đĩa, RAM và thời gian trước khi bắt đầu Phase 2A.
  - CẤM `ubuntu-latest`, `ubuntu-26.04` (giới hạn tmpfs `/tmp` khoảng 6.3–7.8 GB).
  - Mọi job phải in `df -h`/`free -h` lúc bắt đầu, dừng sớm nếu dưới ngưỡng dung lượng khai báo, đặt `timeout-minutes`, và ghim action bằng commit SHA.
- **Phase 2A (Treble Modular Build):** tự build device images (`vendor.img`, `vendor_ramdisk`, kernel/modules 4Kn) rồi ghép trong CI/installer với GSI ARM64 tải kèm kiểm tra SHA-256: **Google Official Android 16 QPR2 ARM64 GSI** (chuẩn kiểm tra Treble HAL) và **`MisterZtr/LineageOS_gsi`** (LineageOS 23.2 / Android 16 QPR2 `a/b` rootless `ext4`/`erofs`). **Phase 2B** (build full `system.img` từ nguồn) chỉ chạy trên self-hosted runner tạm thời (VM cloud ≥512 GB SSD) gắn vào chính workflow của repo này. Trên runner AOSP: luôn `SOONG_JAVA_HEAP_SIZE=8G`, `-j` không vượt quá số vCPU (tối đa 8–10).
- **Máy Đích (4GB RAM):** Bắt buộc bật `zram` (50-60% RAM, `lz4`), tinh chỉnh `lmkd` và khóa suspend sâu nếu GMU Adreno 630 chưa vượt qua bài test resume thực tế.

## 4. Chống vòng lặp vá lỗi (2-Strike Rule) & Kỷ luật script
- Mọi chẩn đoán phải dựa trên log thật (`/sys/fs/pstore`, `dmesg`, `logcat`, `tombstones`, log CI). Các mục gắn nhãn `[I]` hoặc `UNVERIFIED` trong `docs/W737_HARDWARE_FACTS.md` phải được xác minh trên máy thật trước khi đóng cứng thành giả định thiết kế.
- CẤM thêm `sleep` vô căn cứ, restart loop che crash hoặc script chồng script. Quá 2 vòng sửa cùng một lỗi chưa dứt thì DỪNG NGAY để rà lại kiến trúc tầng đó.
- Script là file thật trong repo (không giấu code trong heredoc), phải qua `shellcheck` trong CI. Script probe phải chỉ-đọc: không `modprobe`, không `mount`, không ghi sysfs, chỉ ghi vào thư mục output.

## 5. Kiến trúc Tự Chẩn Đoán Từ Xa (Zero-Manual-Log-Hunting) & Ranh giới an toàn
- PC Windows và Galaxy Book 2 nằm chung mạng LAN Wi-Fi và có thể nối cáp USB-C trực tiếp. Agent phải dùng bộ công cụ `tools/diag/` trên PC để **tự động** đẩy probe, chạy lệnh chỉ-đọc và kéo log về `out/diag/` (gitignored) — không bắt người dùng tự copy script, gõ lệnh lấy log hay kéo `.tar.gz` thủ công:
  1. **Kênh 1 (SSH Keyless vào Debian v1 / Linux cứu hộ):** Thiết lập một lần bằng `tools/diag/setup-ssh-w737.ps1` (tạo SSH key trên PC, đẩy sang tablet, lưu alias `Host w737` vào `~/.ssh/config`). Sau khi nối thông, agent tự gọi `ssh w737`, `tools/diag/run-probe-w737.ps1` và `tools/diag/pull-logs-w737.ps1` để quét phần cứng và thu log.
  2. **Kênh 2 (GRUB One-Shot Fallback khi test Kernel/Android):** Ở Phase 1 & 2, GRUB trên `W737A_EFI` luôn giữ Debian/Linux cứu hộ (có sẵn Wi-Fi + `sshd`) làm entry mặc định (`default=0`), và chỉ dùng one-shot `next_entry` trên `grubenv` 1024B FAT32 (sau khi đã kiểm chứng `save_env`) để boot thử kernel/Android mới đúng 1 lần. Nếu bản test panic/treo màn hình, người dùng chỉ cần giữ nút nguồn reboot lại là máy tự vào Linux cứu hộ để agent tự SSH vào đọc `/sys/fs/pstore/*`.
  3. **Kênh 3 (Early USB-C Gadget ADB + Wi-Fi ADB cho bản Dev Android):** Ở các bản build dev Phase 1/2 (khóa lại ở Phase 3 `release-keys`), cấu hình sẵn USB gadget `ffs` (`adbd`) chạy từ `init` sớm nhất kèm `ro.adb.secure=0` (hoặc nạp `~/.android/adbkey.pub` cục bộ lúc cài bản dev) và ADB TCP/IP nội bộ để agent tự thu `adb logcat -b all -d`, `adb shell dmesg`, `/data/tombstones` từ PC.
- **Ranh giới an toàn bắt buộc:** Agent được tự động chạy các lệnh **chỉ-đọc / thu thập chẩn đoán** qua `ssh w737` và `adb`; riêng các lệnh **chia phân vùng, sửa/ghi đè bootloader, ghi sysfs/NVRAM hoặc flash image** LUÔN PHẢI dừng lại xin phép người dùng rõ ràng trước khi chạy.
- **Phân vùng (người dùng, 2026-12-27):** cấm format, resize hay ghi thô phân vùng 1–6 và GPT. Ngoại lệ: file trong `/w737-android/` trên ESP, chỉ khi người dùng duyệt. Ghi file thường trong Debian thì được. Vòng vendor-only trong `CLAUDE.md` được tự flash phân vùng 7, reboot và boot một lần.

### 5.1 Quyền thường trực: đọc driver/firmware Windows (người dùng, 2026-12-26; áp dụng cho mọi phiên)
- Khi cần firmware, file hiệu chuẩn (Wi-Fi, camera, GPS, âm thanh, modem...) hay tài nguyên tham khảo từ Windows, agent được tự lấy, **không cần xin phép lại**:
  1. Tìm trước trong bản sao trên PC: `C:\Users\ASUS\w737-artifacts\win-driver-backup\` (có `SHA256SUMS`).
  2. Nguồn chính: repo GitHub `https://github.com/ljhholer/Samsung-Galaxy-Book-2-Hardware-Drivers`; chỉ tải file/thư mục cần về thư mục trên, bằng Bash (`git clone --depth 1`, sparse-checkout hoặc `curl`). KHÔNG dùng công cụ `add_repo` (nó đòi quyền push).
  3. Dự phòng, CHỈ KHI file không có, không lấy được hoặc không khớp SM-W737PZ ở nguồn trên: mount phân vùng Windows từ Debian ở chế độ **CHỈ ĐỌC TUYỆT ĐỐI** (`mount -o ro` hoặc `ntfs-3g -o ro,norecover`, đi qua `losetup -r`), chép đúng file cần, rồi umount ngay. Không sao lưu toàn bộ DriverStore.
- Vẫn khóa cứng: KHÔNG ghi/sửa bất cứ gì trên phân vùng Windows (không `ntfsfix`, không `remove_hiberfile`), không format, resize hay ghi thô partition 1–6 hay GPT, KHÔNG commit blob bản quyền vào repo.

### 5.2 Giữ màn hình sáng khi debug trên Android (người dùng, 2026-12-26; áp dụng cho mọi phiên)
- Trừ khi đang chủ đích test sleep / deep sleep / B2: suốt đợt debug giữ màn hình luôn bật và không để hạ xuống mức sáng thấp.
- Máy có lúc chạy pin nên không chỉ dùng `svc power stayon true` (chỉ có tác dụng khi cắm sạc). Lưu giá trị cũ rồi đặt tạm: `settings put system screen_off_timeout 1800000`, `settings put system screen_brightness_mode 0`, `settings put system screen_brightness 120`.
- Xong đợt debug phải khôi phục đúng các giá trị ban đầu.

## 6. Luật giao tiếp TL;DR
- Ở đầu **MỌI** câu trả lời gửi người dùng, luôn mở đầu bằng mục `### TL;DR` (tối đa 3–4 gạch đầu dòng bằng ngôn ngữ đời thường, dễ hiểu, giải thích gọn vừa đổi/làm cái gì và tại sao) trước khi đi vào chi tiết kỹ thuật.
