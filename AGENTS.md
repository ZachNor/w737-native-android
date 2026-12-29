Đọc HANDOFF.md trước khi làm bất cứ gì. Không flash, reboot, ghi partition hay xóa file nếu tôi chưa duyệt từng việc.

# Luật cho agent: Android gốc trên Samsung Galaxy Book 2 (SM-W737PZ)

`HANDOFF.md` chỉ có trên laptop (`C:\Users\ASUS\w737-native-android\HANDOFF.md`, bản chép ở `Desktop\W737-BAN-GIAO`), không có trên GitHub.
Không thấy file đó thì dừng và hỏi. Mọi quyền "tự làm không cần hỏi" ghi trong tài liệu cũ (`CLAUDE.md`, `archive/`) đã hết hiệu lực.

## 1. Cách làm việc với tôi
- Trả lời bằng tiếng Việt, câu đầu nói kết quả, giải thích bằng lời thường.
- Mỗi lần xin duyệt: nói rõ việc gì, ghi vào đâu, đường lùi là gì. Tôi duyệt việc nào thì chỉ làm việc đó.
- Được tự làm không cần hỏi: đọc file, đọc log, lệnh chỉ đọc qua `adb` và `ssh`, xem trạng thái CI.
- Màn hình, âm thanh, cảm ứng, bút: chỉ ghi "đạt" sau khi tôi nhìn, nghe hoặc thử.
- Báo đúng sự thật: chưa đo thì ghi "chưa đo", hỏng thì đưa log. Không đoán nguyên nhân thành kết luận.
- Sửa cùng một lỗi hai lần chưa xong thì dừng, báo tôi. Không thêm `sleep`, vòng lặp khởi động lại hay script che lỗi.
- Đọc log có lọc, tối đa khoảng 80 dòng mỗi lần. Không quét cả repo.

## 2. Partition của tablet (ổ trong máy, LUN 0, sector 4096 byte)
| Số | Là gì | Được làm gì |
|---|---|---|
| 1-4 | Windows 11 | CẤM ghi. Chỉ mount chỉ đọc khi tôi đồng ý |
| 5 | ESP `W737A_EFI` (GRUB, kernel) | CẤM format. Chỉ thêm file trong `/w737-android/`, sửa `grub.cfg`, `grubenv` khi tôi duyệt |
| 6 | Debian `W737_ANDROID`, chứa cả dữ liệu Android | CẤM format, resize, ghi thô. File thường trong Debian thì được |
| 7 | Android `W737_A16` | Nơi duy nhất để nạp `vendor.img`, sau khi tôi duyệt |
- CẤM tuyệt đối: ghi GPT, `sgdisk`, `parted`, `fdisk`, `gdisk`, `wipefs`, `mkfs` lên ổ máy, đụng các LUN khác của UFS.
- `/srv/w737-data/userdata.img` trên partition 6 là TOÀN BỘ dữ liệu cá nhân Android. Không xóa, không ghi đè, không cài lại Debian.
- Tên `/dev/sdX` thay đổi giữa các lần khởi động. Luôn tìm qua `/sys/bus/scsi/devices/0:0:0:0/block` và nhãn, không gõ cứng `sda`.
- Không đổi kích thước hay chia ổ, trừ khi tôi viết đúng chữ "CHIA Ổ".

## 3. Khởi động
- GRUB: Debian luôn là mục đầu và mặc định (`set default=0`). Không đổi.
- `Android 16` = kernel hằng ngày, có màn chờ thay cho chữ. `Android 16 (Old Kernel)` = kernel lùi, chữ đầy đủ. Mã băm: xem HANDOFF.
- Màn chờ chỉ nằm trong initramfs riêng `initramfs-android16-splash-*`. Mục lùi, Debian và cứu hộ không dùng chung file đó.
- Mọi dòng `linux` phải giữ `efi=noruntime`. `grubenv` phải đúng 1024 byte.
- Boot thử chỉ bằng `next_entry` (một lần), qua mục có bộ canh (`w737.net_guard`), để máy tự về Debian nếu hỏng.
- Kernel và initramfs đi theo cặp. Không đổi một nửa.

## 4. Quy trình bắt buộc khi thay đổi máy
1. Nêu kế hoạch và đường lùi, chờ tôi duyệt.
2. CI xanh. Tải artifact về PC, kiểm `SHA256SUMS`.
3. Kiểm mã băm của file cần sửa có thật sự ĐỔI so với bản đang chạy. Không đổi thì không nạp.
4. Sao lưu cái sắp thay (kernel, initramfs, `grub.cfg`, `grubenv`, hoặc bản `vendor.img` trên PC) kèm `SHA256SUMS`, đọc lại kiểm.
5. File kernel mới dùng TÊN RIÊNG, không ghi đè bản cũ. Ghi ra file `.new`, so từng byte, rồi mới đổi tên.
6. Boot thử một lần qua mục có bộ canh. Treo hoặc lặp khởi động thì về bản cũ và dừng.
7. So trước và sau bằng cùng một bài đo. Không đạt thì trả bản cũ.
8. Đạt mới đặt làm bản hằng ngày, giữ bản trước làm mục lùi, cập nhật `KHOI-PHUC-TABLET` và HANDOFF.
- Pin trên 40 % khi ghi kernel, initramfs hoặc DTB; dưới mức đó thì cắm sạc.
- Thiết lập đã đổi để thử (độ sáng, tắt màn, âm lượng, tự kết nối Wi-Fi) phải trả lại như cũ.

## 5. Cấm khác
- Không `adb root`, không `rtcwake`, không giả mạo Play Integrity, vân tay hệ thống hay keybox.
- Không tự bật Deep sleep bằng lệnh; tôi bật bằng ô cài đặt nhanh.
- Lệnh nào bị cấm hoặc bị chặn thì không đi đường vòng bằng script hay công cụ khác; báo tôi.
- Phần màn hình và chống nháy đã chốt ở vendor 4d9c008: không sửa. Việc cho DPU ghép hình thay GPU đã bỏ hẳn, xem `docs/GPU-GHEP-HINH.md`.
- Không đăng xuất, không gỡ quyền tài khoản nào. Không dừng tiến trình không phải do mình tạo.
- Không cài toolchain, NDK, SDK, WSL hay máy ảo trên laptop. Mọi thứ biên dịch trên GitHub Actions.

## 6. Repo CÔNG KHAI: `ZachNor/w737-native-android`, nhánh làm việc `phase2a-alpha`
- Không commit hay push: tên Wi-Fi, mật khẩu, địa chỉ MAC, số máy, tọa độ, ảnh, log thô, khóa, `HANDOFF.md`, `archive/`.
- Không commit file nhị phân bản quyền: firmware (`*.mbn`, `*.bin`...), driver Windows, `*.so`, `*.ko`, ảnh đĩa, `*.efi`, Widevine.
- Trước mỗi lần push: `bash tools/ci/check-no-blobs.sh` phải in `OK (clean index and history)`.
- Không viết lại lịch sử, không force push. Không mở pull request khi tôi chưa bảo.
- Không để URL có token trong remote; đăng nhập đã nằm trong GitHub CLI của laptop.
- Push đụng `device/` hoặc `tools/phase2a/` là CI tự dựng một bản vendor. Không bấm chạy thêm bằng tay. Kernel thì phải bấm tay.

## 7. Bất biến kỹ thuật
- Image kernel ARM64 phải qua `tools/pe/w737-pe-patch.py`; CI kiểm lại, chưa vá thì không xuất.
- Tham số bắt buộc: `efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto`. Không bật IPA.
- Kernel ghim ở Linux 6.12.107, giữ bản vá 0213 (`bea242c21187`). Mỗi bản vá có dòng `Origin:`, áp không được lệch (fuzz 0).
- `0214`-`0221` (DisplayPort, màn hình) đang bị chú thích trong `kernel/patches/series`: không thuộc kernel hằng ngày.
- Tắt clock gating của UFS nằm trong kernel, không chuyển sang init hay udev.
- Không sửa DTS bằng regex lúc build hay lúc chạy. Không commit `*.dtb`.
- Thêm bản vá cho lớp thirdparty (Mesa, libcamera, drm_hwcomposer) thì phải thêm tên nó vào `layer_hash()` trong
  `tools/phase2a/build-vendor-layer.sh`, nếu không CI dùng lại bản cũ trong cache.
- Trước khi đổi kernel, DTB, firmware hay HAL: đọc `docs/W737_HARDWARE_FACTS.md` và `docs/V1_POSTMORTEM.md`.
