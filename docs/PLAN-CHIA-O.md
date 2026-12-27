# Chia lại ổ: Debian còn khoảng 8 GB, phần còn lại cho Android

Viết đêm 2026-12-27. **Chưa làm gì trên ổ thật.** Chỉ làm khi người dùng ngồi cạnh và nói "CHIA Ổ".

## 1. Đang có (đo đêm 2026-12-27)

| Phân vùng | Dùng cho | Kích thước | Đang dùng |
|---|---|---|---|
| 1-4 | Windows 11 | giữ nguyên | |
| 5 | ESP | 511 MB | 405 MB (có file kernel thử) |
| 6 | Debian | 29.561 MB | 12.381 MB |
| 7 | Android (`W737_A16`) | 15.948 MB | 13.162 MB |

Phân vùng 7 chứa `system.img` 3.287 MB, `vendor.img` 128 MB, `userdata.img` 11.520 MB (đã cấp 9.629 MB).

## 2. Làm gọn Debian: từ 12,4 GB xuống khoảng 2,7 GB

Đo lại và chạy khô (`apt-get -s`, không gỡ gì) đêm 2026-12-28.

| Phần | Bây giờ | Sau khi dọn |
|---|---|---|
| `/root` (47 bản sao lưu, nhật ký thử) | 6.944 MB | khoảng 350 MB: kernel đang chạy và một vendor lùi |
| `/var/tmp` (thư mục dựng cũ) | 2.223 MB | 0 |
| `/var/cache`, danh sách `apt` | 191 MB | 0 |
| `/usr` | 2.898 MB | khoảng 1.950 MB |
| `/boot` | 152 MB | 152 MB |

### Giữ
- Kernel đang chạy `6.12.118-w737-dmabuf` và bản lùi `6.12.118+deb13` (mục "Debian (stock kernel)" trong menu dùng nó, đủ
  driver Wi-Fi). Bản trước của kế hoạch này ghi bỏ nó: **sai**, bỏ thì mục menu đó hỏng.
- `gb2-hw`, `rmtfs`, `tqftpserv`, `qrtr-tools`, `firmware-qcom-soc`, `firmware-atheros`: thiếu một cái là mất Wi-Fi.
- NetworkManager, `wpasupplicant`, SSH và khóa, `sudo`, GRUB, `initramfs-tools`, `rsync`, `zstd`, công cụ sửa hệ thống file.
- `w737-boot`, `/usr/local/lib/w737-boot-choice.sh`, `w737-firewall`, `w737-firmware-sync`, `w737-button-daemon`,
  `gb2-modem` (Wi-Fi cần nó), `gb2-power-key`.
- `/root/w737-gpt-baseline.txt`, và chỗ trống cho một lần nạp (khoảng 0,5 GB). UUID không đổi.

### Bỏ
- Gói: `linux-headers-6.12.118+deb13-common`, `linux-headers-6.12.118-w737-dmabuf`, `clang`, `clang-19`, `lld-19`,
  `firmware-amd-graphics`, `mesa-vulkan-drivers`, `mesa-utils`, `cage`, `seatd`, `xwayland`, `libgtk-3-0t64`, `libqt6gui6`,
  `gstreamer1.0-plugins-good`, `libcamera-tools`, kèm `--auto-remove`. Chạy khô: 162 gói, 611 MB, **không gói nào phải giữ bị mất.**
- File `/usr/src/linux-source-6.12.tar.xz` (145 MB) và bốn thư mục `/lib/modules/6.12.107-*` (199 MB).
- Dịch vụ giao diện cũ: splash, kiosk, bảng điều khiển web, camera, tự xoay, tự chỉnh sáng, `w737-hw-daemon`. Tắt trước,
  khởi động lại, thấy Wi-Fi và SSH còn chạy rồi mới xóa file.
- Nhật ký và bản sao lưu cũ trong `/root`, đồ Waydroid sót: `w737-waydroid-launch`, `w737-waydroid-init`, `w737-android-kiosk`.

### Bẫy đã gặp
- **Không gỡ `linux-source-6.12`, `gcc-14` hay `cpp-14` bằng `apt`.** Chúng kéo theo `gb2-hw`, rồi `rmtfs` và `tqftpserv`, tức là
  mất Wi-Fi và SSH. Vì vậy trình biên dịch `gcc` ở lại, khoảng 150 MB. Vẫn dưới 4 GB.

## 3. Trình tự khi được phép

1. Chép ba ảnh `system.img`, `vendor.img`, `userdata.img` và thư mục `persist`, `firmware` sang PC, kiểm SHA-256.
2. Dọn Debian như mục 2, khởi động lại, kiểm mạng, SSH, `w737-boot`.
3. Thu hệ thống file của phân vùng 6. Nó là ổ gốc đang chạy, nên phải làm lúc chưa gắn ổ gốc, từ initramfs.
4. Ghi bảng phân vùng: cuối phân vùng 6 lùi lại, đầu phân vùng 7 dời lên. Số thứ tự, UUID và tên giữ nguyên.
5. Tạo lại hệ thống file phân vùng 7, chép ảnh về, kiểm SHA-256, rồi nới `userdata.img`.
6. Boot Android, kiểm app và file. Sau đó mới xóa bản sao trên PC.

Điểm nguy hiểm nhất là bước 3 và 4: mất điện hay treo ở đó thì Debian không lên. Windows và menu boot vẫn còn. Đường
lui khi đó là USB cứu hộ, nên phải **chuẩn bị và boot thử USB này trước**.

## 4. Điều phải kiểm trong script

- Tên ổ đổi được: khi cắm hub có đầu đọc thẻ, ổ trong máy là `sdb` chứ không phải `sda` (thấy đêm 2026-12-27). Chỉ dò
  qua địa chỉ `0:0:0:0`, rồi kiểm lại tổng số sector, nhãn và UUID của cả bảy phân vùng trước khi ghi.
- Rút hub và mọi thiết bị USB trước khi ghi.
- Pin trên 60 % và đang cắm sạc.
- Chạy thử trọn quy trình trên ảnh giả có cùng số sector, sector 4096 byte.

## 5. Còn thiếu

- **Chưa chạy thử trên ảnh giả.** Cài đặt quyền của phiên làm việc chặn mọi công cụ sửa bảng phân vùng, kể cả trên file ảnh.
  Tối thứ Hai người dùng tự mở quyền này.
- **USB cứu hộ:** ảnh đã dựng xong đêm 2026-12-28, **chưa boot thử trên tablet lần nào.** Xem `docs/USB-CUU-HO.md`.
- Khi boot từ USB, ổ trong máy có thể không còn ở địa chỉ `0:0:0:0`. Phải tìm nó qua bộ điều khiển `1d84000.ufshc` và số hiệu
  `KLUDG4U1EA`, rồi mới kiểm số sector, nhãn và UUID.
