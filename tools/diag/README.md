# Remote Automated Diagnostics (`tools/diag/`)

Bộ công cụ trên PC Windows để agent **tự động** chạy probe và kéo log từ Galaxy Book 2 (`SM-W737PZ`) về thư mục tạm `out/diag/` (đã nằm trong `.gitignore`), không cần copy script hay lấy file `.tar.gz` thủ công.

## 3 Kênh chẩn đoán

1. **Kênh 1 — SSH Keyless (`Host w737`) vào Debian v1 / Linux cứu hộ:**
   - Chạy **đúng 1 lần** trên PC (nhập mật khẩu SSH của tablet 1 lần duy nhất):
     ```powershell
     powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\diag\setup-ssh-w737.ps1 -HostIp <IP_TABLET> -User <USER_SSH>
     ```
   - Từ đó về sau, agent tự gọi:
     - `.\tools\diag\run-probe-w737.ps1 -ExportReferenceDts`: tự đẩy `tools/phase05/w737-probe.sh` sang tablet, chạy chỉ-đọc, kéo gói kết quả về `out/diag/`, dọn sạch `/tmp` trên tablet, và xuất `docs/reference/v1-running.dts` (đã xóa seed/serial/MAC/UUID) + `docs/reference/v1-running.dtb.sha256`.
     - `.\tools\diag\run-backup-w737.ps1`: tự đẩy `tools/phase05/w737-backup.sh` sang tablet, sao lưu chỉ-đọc bảng GPT (`sda..sdf`), ảnh raw 5 LUN firmware/EFS (`sdb..sdf`, 348 MiB) và cấu hình/DTB `W737A_EFI` về `out/diag/backup/` (gitignored), rồi kiểm tra `SHA256SUMS` trên Windows.
     - `.\tools\diag\pull-logs-w737.ps1 -Mode ssh`: tự thu `dmesg`, `journalctl -k`, `/sys/fs/pstore/*` và `W737A_EFI:/w737-logs/*`.
2. **Kênh 2 — GRUB One-Shot Fallback khi test Kernel / Android (Phase 1 & 2):**
   - GRUB trên `W737A_EFI` luôn giữ Debian / Linux cứu hộ (có sẵn Wi-Fi + `sshd`) làm entry mặc định (`default=0`).
   - Bản test kernel/Android chỉ boot qua `next_entry` 1 lần trên `grubenv` 1024 B. Nếu panic hoặc treo màn hình, giữ nút nguồn reboot lại là máy tự quay về Linux cứu hộ để `pull-logs-w737.ps1` tự đọc `/sys/fs/pstore/*`.
3. **Kênh 3 — Early USB-C Gadget ADB + Wi-Fi ADB (bản Dev Phase 1 & 2):**
   - Bản dev bật USB gadget `ffs` (`adbd`) từ `init` sớm kèm `ro.adb.secure=0` (sẽ khóa ở Phase 3 `release-keys`).
   - `.\tools\diag\pull-logs-w737.ps1 -Mode adb` (hoặc `-Mode auto`) tự thu `logcat -b all -d`, `dmesg`, `getprop`, `/sys/fs/pstore` và `/data/tombstones`.

## Ranh giới an toàn

- **Tự động chạy:** chỉ các lệnh **chỉ-đọc / thu thập chẩn đoán** (`run-probe-w737.ps1`, `pull-logs-w737.ps1`, đọc sysfs/procfs/pstore/logcat).
- **Luôn dừng xin phép rõ ràng trước khi chạy:** mọi lệnh chia phân vùng, sửa/ghi đè bootloader (`grubenv`, `bcdedit`, ESP), ghi sysfs/NVRAM hoặc flash image.
