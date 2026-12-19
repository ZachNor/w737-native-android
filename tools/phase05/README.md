# Phase 0.5: chỉ đọc (read-only) probes

Hai script trong thư mục này **chỉ đọc** máy. Chúng không nạp module, không mount, không ghi sysfs/registry/BCD, không chép blob. Mọi file kết quả chỉ ghi vào thư mục output.
Kết quả có thông tin riêng của máy, nên đã nằm trong `.gitignore`. **Không commit kết quả lên repo public.**

| Script | Chạy ở đâu | Lệnh |
|---|---|---|
| `w737-probe.sh` | Tablet, Debian v1 (SSH) | `sudo bash w737-probe.sh` hoặc chạy tự động qua `tools/diag/run-probe-w737.ps1` |
| `w737-backup.sh` | Tablet, Debian v1 (SSH) | `sudo bash w737-backup.sh` hoặc chạy tự động qua `tools/diag/run-backup-w737.ps1` |
| `w737-winprobe.ps1` | Tablet, Windows 11, PowerShell **Administrator** (tùy chọn) | `powershell -NoProfile -ExecutionPolicy Bypass -File .\w737-winprobe.ps1` |

## Linux (`w737-probe.sh`)
1. `scp tools/phase05/w737-probe.sh <user>@<tablet>:~/`
2. `ssh <user>@<tablet> 'sudo bash ~/w737-probe.sh'`
3. `scp <user>@<tablet>:~/w737-probe-*.tar.gz .`, rồi gửi file `.tar.gz` này (hoặc nội dung `SUMMARY.txt` + `report.txt`).

Script này:
- Chạy **nguyên văn** one-liner ở Mục 8 của `docs/W737_HARDWARE_FACTS.md`.
- Bổ sung các phép đo chỉ-đọc để chốt những mục còn `[I]`:
  - sector logic của từng LUN UFS, `clkgate_enable`;
  - `ramoops@bfe00000` trong DT, `/proc/iomem` và pstore;
  - RTC và `allow-set-time`;
  - 32-bit EL0;
  - remoteproc/QRTR, hash firmware;
  - DTB đang chạy (`running.dtb`, dùng làm oracle cho `dt-compare` ở Phase 1);
  - control ALSA và UCM2 (cho việc chuyển sang TinyALSA).
- Từ chối ghi output lên vfat/NTFS (ESP và Windows), `/boot`, `/sys`, `/proc`, `/dev`, `/run`.
- Mặc định xóa địa chỉ MAC và serial khỏi file text. Dùng `--no-redact` nếu muốn giữ lại.

## Windows (`w737-winprobe.ps1`)
Script ghi lại:
- Model và phiên bản UEFI;
- trạng thái Secure Boot, Fast Startup, `RealTimeIsUniversal`;
- trạng thái BitLocker, chỉ gồm *loại* protector. Script **không đọc khóa khôi phục**: bạn tự lưu khóa bằng `manage-bde -protectors -get C:` ở nơi an toàn;
- sector logic/vật lý của đĩa và các vùng chưa cấp phát;
- `bcdedit /enum`;
- SHA-256, kích thước và `DriverVer` của 11 blob W737 trong DriverStore, cùng các blob ứng viên khác. Script chỉ hash, không chép.

Các hash này sẽ vào `sources.lock` để installer kiểm tra lúc trích blob từ Windows.
