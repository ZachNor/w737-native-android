### TL;DR
- **Hoàn tất nâng cấp toàn bộ `vendor.img` (4Kn) Chặng 2A lên đủ bộ binary mã nguồn mở cho Android 16 GSI mà TUYỆT ĐỐI không chạm vào tablet và giữ Git 100% sạch blob:** 12 gói mã nguồn mở được ghim SHA-256 trong [sources-vendor.lock](../sources-vendor.lock) và biên dịch chéo sang ARM64 Bionic trên GitHub Actions.
- **Đóng gói đủ 28 ELF AArch64/ARM32 chuẩn Bionic vào `vendor.img` 4Kn mới (`128 MiB` ext4 / `43 MiB` payload / `11.34 MiB` `.zst`):** Bổ sung đầy đủ `libdrm 2.4.134`, `Mesa 25.3.6` (`freedreno` EGL/GLES/GBM + `turnip` Vulkan), `drm_hwcomposer` (`HWC3` AIDL V4), `libcamera 0.7.2` Android Camera HAL v3 (`simple` + `softISP`), `qrtr 1.2` + `rmtfs 1.3` + `tqftpserv 1.3`, và `hexagonrpc 0.5.0` (`hexagonrpcd`).
- **Tất cả các luồng GitHub Actions đều chạy XANH 100% và cả 2 lệnh `-DryRun` cục bộ đều PASS:** `Kernel 6.12.107 ARM64` (`#50622024338` trên `main` @ `18b2406` đã khóa đủ bộ AOSP `android-6.12` `netd`/`xtables`/`TC eBPF`/`XFRM`/`DMABUF_HEAPS_CMA=y`), `Lint & Gate Checks` (`#50622024257` `main`, `#50622046995` `phase2a-alpha`), `Phase 2A Vendor Image (4Kn)` (`#50622047001`), `Phase 2A QEMU ARM64 4Kn Smoke-Test` (`#50625557840` — boot trực tiếp `Image.efi` mới `#50622024338`); đã tải sẵn `LineageOS-23.2-20260524-GAPPS-EXT4-GSI.img` (`raw-ext4`, `4096 B`) + Rescue USB về `C:\Users\ASUS\Downloads\w737-gsi\` ngoài repo.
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
  - 4 HAL/helper C++17 (`android.hardware.lights-service.w737`, `android.hardware.sensors-service.w737` giữ nguyên `+ax,+ay,+az`, `w737-camera-vcm-ctl`, `libminigbm_gralloc_w737_fix.so` 64/32-bit), `W737ApertureOverlay.apk`, toàn bộ cấu hình Media (`adaptive-playback` đã gỡ sạch), Audio UCM2 -> `mixer_paths_w737.xml`, Native S Pen Android 16 IDC (`device.internal = 1` trên cả `06CB:5810` và `2D1F:005D`), và `CONFIG_DMABUF_HEAPS_CMA=y` (kèm `DMABUF_HEAPS_SYSTEM=y`) trong Kernel `6.12.107`.

---

## 2. Danh Sách Các Workflow CI Đã XANH & Link Artifact

| Workflow | Nhánh | Commit | Run ID & Link | Kết Quả | Thời Gian | Artifact Chính (Blob-Free) |
|---|---|---|---|---|---:|---|
| **Kernel 6.12.107 ARM64** | `main` | `18b2406` | [#50622024338](https://github.com/ZachNor/w737-native-android/actions/runs/50622024338) | **GREEN** | `34m07s` | `w737-kernel-6.12.107-18b2406...` (`26,240,523 B`, ID `17366240379`) |
| **Rescue USB ARM64 (`T0.7`)** | `main` | `0ddd62c` | [#50556903177](https://github.com/ZachNor/w737-native-android/actions/runs/50556903177) | **GREEN** | `1m29s` | `w737-rescue-usb-6.12.107-0ddd62c...` (`234.0 MB`, ID `17337257244`) |
| **Lint & Gate Checks (`main`)** | `main` | `18b2406` | [#50622024257](https://github.com/ZachNor/w737-native-android/actions/runs/50622024257) | **GREEN** | `24s` | Gate AOSP `android-6.12` `netd`/`xfrm`/`tc-bpf`, DTB `regulators-0`, PS 5.1 |
| **Lint & Gate Checks** | `phase2a-alpha` | `19e259e` | [#50622046995](https://github.com/ZachNor/w737-native-android/actions/runs/50622046995) | **GREEN** | `25s` | ShellCheck, `check-no-blobs.sh`, `sources*.lock`, `dtc`, `pytest` 100% PASS |
| **Phase 2A Vendor Image (4Kn)** | `phase2a-alpha` | `19e259e` | [#50622047001](https://github.com/ZachNor/w737-native-android/actions/runs/50622047001) | **GREEN** | `7m52s` | `w737-vendor-phase2a-19e259e...` (`11,888,652 B`, ID `17364747736`) |
| **Phase 2A QEMU ARM64 4Kn Smoke-Test** | `phase2a-alpha` | `19e259e` | [#50625557840](https://github.com/ZachNor/w737-native-android/actions/runs/50625557840) | **GREEN** | `6m50s` | `w737-phase2a-initramfs-and-smoke-19e259e...` (`13,652,942 B`, ID `17365752947`) |

---

## 3. Kết Quả Smoke-Test QEMU ARM64 4Kn (`#50625557840`) & Toàn Bộ Bản Vá Kernel `18b2406`

Chạy trên `ubuntu-24.04-arm` bằng `qemu-system-aarch64 -machine virt -cpu max -m 2048` với ổ ảo `virtio-blk-pci` (`logical_block_size=4096, physical_block_size=4096`), boot `Image.efi` mới nhất (`#50622024338`) + `initramfs-android16-w737.cpio.gz` + `vendor.img` (128 MiB 4Kn):

- **Bản vá AOSP `android-6.12` + `netd` & 6 lỗi thực tế trong `Kernel 6.12.107` (`#50622024338`):**
  - **`netd` (`iptables-restore` / `RouteController` / `Clatd` / `Xfrm`):** bật `=y` built-in đầy đủ nhóm `IP_NF_MATCH_{RPFILTER,AH,ECN,TTL}` / `IP_NF_SECURITY` / `IP_NF_TARGET_*`, `IP6_NF_MATCH_{RPFILTER,AH,EUI64,FRAG,HL,IPV6HEADER,MH,OPTS,RT,SRH}` / `IP6_NF_SECURITY` / `IP6_NF_TARGET_HL`, Xtables matches/targets (`PKTTYPE`, `STATISTIC`, `ESP`, `HASHLIMIT`, `HELPER`, `PHYSDEV`, `RECENT`, `TIME`, `SECMARK`, `CONNSECMARK`, `DSCP`, `HL`, `AUDIT`, `NETMAP`, `TEE`), `NET_SCH_INGRESS=y`, `NET_CLS_BPF=y`, `NET_ACT_BPF=y`, `BPF_EVENTS=y`, `BPF_STREAM_PARSER=y`, `IP_ADVANCED_ROUTER=y`, `IP_MULTIPLE_TABLES=y`, `IPV6_MULTIPLE_TABLES=y`, `IPV6_ROUTER_PREF=y`, `IPV6_OPTIMISTIC_DAD=y`, `INET{,6}_{AH,ESP,IPCOMP,XFRM_TUNNEL}=y`, `XFRM_{SUB_POLICY,STATISTICS,MIGRATE,INTERFACE,ESPINTCP}=y`, `SECURITY_NETWORK_XFRM=y`, `IPV6_TUNNEL=y`, `INET6_TUNNEL=y`, `NET_UDP_TUNNEL=y`, `DUMMY=y`, `WIREGUARD=y`, toàn bộ helper `NF_CONNTRACK_*` + `NF_NAT_*`, và `CONFIG_DMABUF_HEAPS_CMA=y`.
  - **Giữ nguyên toàn bộ 6 bản vá phần cứng trước đó:** thứ tự `regulators-0` (`smps3`/`smps5` trước `ldo14` + gate `[4/4]`), `nf_tables`/`iptables`, `QCOM_TZMEM_MODE_GENERIC=y`, `FB_SIMPLE=y`, `ARM_QCOM_CPUFREQ_HW=y` (tắt `CPUFREQ_DT`), và `ssh.exe` poll + `zstd` preflight trong hai bộ cài PS1.

- **Thời gian boot & hoàn tất kiểm tra:** `6.59s` (**0** kernel panic/oops, poweroff sạch tại `6.64s`).
- **Toàn bộ cổng kiểm tra đạt PASS:**
  - `4Kn logical block size == 4096B`, mount sạch `system.img`, `vendor.img` (4Kn), `userdata.img`
  - Hợp lệ toàn bộ cấu hình: `fstab.w737`, `init.w737.rc`, `ueventd.rc`, `vintf/manifest.xml`, `hwc3-drm.rc`, `hwc3-drm.xml`, `mixer_paths_w737.xml`, `media_codecs.xml`, `media_codecs_v4l2_c2_video.xml` (đã loại bỏ `adaptive-playback`), và `device.internal = 1` trên cả 2 IDC cảm ứng & S Pen
  - Xác nhận nhân có Android Binder/BinderFS, PSI (`/proc/pressure/memory`), ZRAM `lz4`, `/dev/dma_heap/system` sẵn sàng (CMA heap `CONFIG_DMABUF_HEAPS_CMA=y` bật)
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

### Lệnh 2 — Nạp `vendor.img` Mới Lên `W737_A16` (`part 7`)
Quy trình hai nhịp. Nhịp 1: code, push, CI xanh (Vendor Image kèm QEMU, và Lint), tải `vendor.img` về `out/diag/<commit>/`. Nhịp 2, sau khi người dùng duyệt: backup, `scp`, kiểm SHA-256 (`tools/install/stage-vendor-img.sh`), đặt GRUB one-shot, test trên máy. Mã cài lần đầu (GSI, kernel, initramfs) nằm trong lịch sử Git, commit `4411d1a`.

---

## 6. Trạng Thái Trên Máy Thật: `05a0fc8` PASS (2026-12-24)

- **WebView 64-bit — PASS:** `/data` cũ còn ghi `com.android.webview` là `armeabi-v7a` từ trước khi chuyển sang `zygote64`, nên renderer không khởi động được. `ro.vendor.build.fingerprint` trong `build.prop` làm `PackageManager` xác định lại ABI thành `arm64-v8a`. Tăng số phiên bản trong fingerprint mỗi khi đổi cấu hình ABI/zygote.
- **Loa — PASS:** phát qua TinyALSA `hw:0,0`, 0 underrun trong mọi phiên (gồm hơn 2 phút YouTube), không bụp. PCM đóng khi `standby` để hai chip WSA881x tự ngủ; dừng rồi phát tiếp hoạt động bình thường.
- **Âm lượng:** đường cong nhạc trên loa được nâng ở quãng thấp, mức tối đa vẫn 0 dB. Gain đọc lại khớp `asound.state` của Debian (`RX7/RX8 = 84`, `PA Volume = 8`).
- **Khôi phục:** trên Debian, `/root/w737-backup-pre-05a0fc8/` giữ `vendor.img` bản `de34894`, `/root/w737-backup-pre-20b4fad/` giữ bản `29375ac`.
- **Chưa có ở bản này:** micro (xem mục 7), tai nghe 3.5 mm, Bluetooth HAL.

---

## 7. Trạng Thái Trên Máy Thật: `ef5df6d` — Microphone PASS (2026-12-24)

- **Microphone — PASS:** thu qua TinyALSA `hw:0,1`, 48 kHz/2 kênh. 18/18 lần đóng/mở sạch (`close_ms` 13–52), 0 timeout `0x10bcd`, 0 period lặp, 0 overrun. Mono/16 kHz và mic mute đúng. Nghe thử giọng nói: rõ, đúng nhịp.
- **Không cần keep-alive:** PCM thu đóng khi app dừng thu và ADSP không kẹt trên kernel `6.12.107`.
- **Full-duplex — PASS:** loa 0 underrun, dừng bên nào trước cũng được.
- **Lỗi đã sửa:** `pcm_state()` của TinyALSA 2.0.0 ghi `appl_ptr` cũ vào kernel, làm mic trả về một period lặp mãi ở `d0fcef8`. Bản vá áp lúc build, theo nhánh `master` của TinyALSA.
- **Đã sửa ở `3783c54` (mục 8):** một tiếng pop ngay đầu bản thu, và mic trái clip nhẹ ở `DEC0 = 100`.
- **Khôi phục:** trên Debian, `/root/w737-backup-pre-ef5df6d/` giữ `d0fcef8` (mic lỗi, đừng dùng), `/root/w737-backup-pre-d0fcef8/` giữ `05a0fc8` (bản PASS trước đó), `/root/w737-backup-pre-20b4fad/` giữ `29375ac`.
- **Tai nghe 3,5 mm:** xem mục 8.

## 8. Trạng Thái Trên Máy Thật: `3783c54` — Toàn Bộ Audio Có Dây PASS (2026-12-24)

- **Loa — PASS:** 0 underrun, đủ 6 gain đọc lại đúng, PCM đóng sạch, hai chip WSA881x tự ngủ khi hết phát.
- **Microphone — PASS:** HAL xóa 100 ms đầu rồi fade-in 20 ms, nên hết tiếng pop. `DEC0 = 96`, `DEC1 = 100`, 0 clip, 0 overrun. Vẫn dùng mic trong máy khi cắm headset TRRS.
- **Tai nghe 3,5 mm — PASS (nghe thử thật):** rõ, cân bằng hai bên, không có tiếng bụp. Cắm/rút khi đang phát chuyển đúng giữa loa và tai nghe, không kêu cùng lúc. Gain `RX1`/`RX2` = 74 (-10 dB).
- **Cách nhận jack:** overlay `org.w737.overlay.framework` (ký v3 bằng khóa test công khai của AOSP) bật `config_useDevInputEventForAudioJack`.
- **Chuyển tuyến:** đóng PCM, tắt đường cũ và đọc lại, rồi mới bật đường mới. Nếu tắt lỗi thì im lặng. Âm mà Android muốn phát ra cả hai, như báo thức, chỉ ra loa.
- **Cần theo dõi:** một lần đóng mic mất 488 ms khi tai nghe mở cùng lúc (thường dưới 60 ms); không kẹt. Khi chuyển tuyến, dòng log `PCM closed` ghi tên đường mới thay vì đường vừa đóng.
- **Khôi phục:** trên Debian, `/root/w737-backup-pre-3783c54/` giữ `ef5df6d` (bản PASS trước đó), `/root/w737-backup-pre-d0fcef8/` giữ `05a0fc8`, `/root/w737-backup-pre-20b4fad/` giữ `29375ac`. `/root/w737-backup-pre-ef5df6d/` giữ `d0fcef8` (mic lỗi, đừng dùng).
- **Chưa có ở bản này:** mic của headset, Bluetooth HAL (xem mục 9).

## 9. Trạng Thái Trên Máy Thật: `dced8b2` + `a5cf573` — Bluetooth Chặng 1 PASS (2026-12-24)

**Bản đang chạy:**

| Thành phần | Bản | SHA-256 |
|---|---|---|
| `vendor.img` | `dced8b2` (fingerprint `PHASE2A/1`) | `b0e6006039a3a60741d5b13ba3e558474df2c1d38f4501e19cc6200f1e0032bc` |
| `initramfs` | `a5cf573` | `30d1144cbc216caf645e8f6cc807993262fcf84505a6ffd52db863945559d71a` |
| Kernel/DTB | `6.12.107-w737-v2-gd8fafa67fbac` | không đổi |

Debian vẫn là mục GRUB mặc định; vào Android 16 bằng one-shot.

- **Bluetooth HAL (`09879b2`) — PASS:** AIDL `IBluetoothHci/default` v1. Dùng MAC gốc từ DPP, lưu bền vững tại `/mnt/vendor/persist/bluetooth/bdaddr`. ACL giới hạn ở 1023 byte. Bật/tắt 10/10 lần sạch.
- **Thiết bị Bluetooth — PASS:** chuột BLE (HOGP) và tay cầm PS4 DualShock 4 (Classic HID) chạy song song, tự nối lại; ghép được điện thoại Android mà không rớt thiết bị nào. 0 crash, 0 `Frame reassembly failed`.
- **Mic khi Bluetooth hoạt động — PASS:** `hw:0,1` thu 0 overrun, `close_ms` 159, không có timeout `0x10bcd`.
- **Chống kẹt boot animation (bắt buộc) — PASS:** tay cầm đã ghép tự nối ở giây 35,4, boot xong ở giây 40,3 (tính từ lúc kernel chạy). MAC giữ nguyên sau reboot.
- **`tmpfs /dev` (`a5cf573`) — PASS:** `/dev` được bàn giao dạng `tmpfs` như AOSP trước `switch_root`, nên `EventHub` không còn bị `Permission denied` với thiết bị cắm nóng. QEMU CI có thêm lượt boot kiểm tra bước bàn giao này.
- **Health HAL (`ab401e0`, `dced8b2`) — PASS:** bản trước lấy pin tay cầm (5%) làm pin máy và làm Android tắt nguồn. Nay bỏ qua mọi `power_supply` có `scope=Device`, và `batteryCapacityLevel` luôn là `UNSUPPORTED` để Android tự quyết định theo % pin thật. Đã thử lại với tay cầm 5%: máy không tắt.

**Khôi phục (trên Debian):**
- `/root/w737-backup-pre-dced8b2/`: `vendor.img` bản `09879b2`. Bản này còn lỗi tắt máy khi nối tay cầm yếu pin.
- `/root/w737-backup-pre-a5cf573/`: `initramfs` trước `a5cf573`. Bản này còn lỗi quyền của thiết bị cắm nóng.
- `/root/w737-backup-pre-09879b2/`: `vendor.img` bản `3783c54` (audio có dây PASS, chưa có Bluetooth).

**Còn mở:**
- **Hạn chót 04/01/2027:** artifact kernel của CI run `50835357437` hết hạn. Sau đó workflow QEMU/initramfs không tải được module; phải lưu bản sao hoặc build lại kernel trước ngày này.
- Pin máy ở vùng 0–5% chưa thử thực tế.
- Loa mở lại chậm khoảng 0,35–0,4 giây sau khi nghỉ (ước tính từ log). Có lần mất tiếng 2–3 giây đầu của quảng cáo trong trình duyệt, chưa rõ nguyên nhân; kiểm lại cùng Venus/Codec2.
- ADB qua mDNS đôi lúc nhận máy muộn sau khi có Wi-Fi, chưa rõ nguyên nhân.
- SELinux vẫn permissive.

**Việc kế tiếp:**
1. Đo `logcat` chỉ-đọc 2 phút với APK TikTok và TV360, kết hợp khảo sát nhanh phần cứng **Camera** (`CAMSS`/V4L2) xem kernel hiện tại đã nhận cảm biến tới đâu.
2. Lưu/ghim lại bộ artifact kernel CI (`50835357437`) trước hạn chót `04/01/2027`.
3. Các HAL lõi còn lại: Sensors (tự động xoay), Venus/Codec2, Bluetooth Audio Chặng 2 (A2DP/HFP — bắt buộc lặp lại bài test chống kẹt boot animation), và **Camera**.
4. Các mảng phần cứng mở rộng: Vân tay, Wi-Fi 5 GHz, USB-C/microSD, S Pen, 4G LTE/GPS, Deep Sleep.
5. Pha khóa nền & tương thích app: SELinux Enforcing (đã gom sơ bộ 61 nhóm `avc: denied`, danh sách chưa đầy đủ), GMS, Widevine L3, Play Integrity; sau khi ổn định mới đảo GRUB mặc định sang Android 16.
