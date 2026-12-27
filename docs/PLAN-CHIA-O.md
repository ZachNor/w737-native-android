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

## 2. Làm gọn Debian: từ 12,4 GB xuống khoảng 2 GB

| Phần | Bây giờ | Sau khi dọn |
|---|---|---|
| `/root` (bản sao lưu vendor, kernel cũ) | 6.925 MB | kernel đang chạy + một bản lùi, khoảng 200 MB |
| `/var/tmp` (thư mục dựng cũ) | khoảng 2.200 MB | 0 |
| `/usr` | 2.898 MB | khoảng 1.500 MB: bỏ trình biên dịch, mã nguồn kernel, header, firmware AMD, thư viện đồ họa |
| kernel `6.12.118+deb13` | khoảng 175 MB | bỏ; giữ `6.12.118-w737-dmabuf` và một bản lùi |

Phải giữ: kernel đang chạy và một bản lùi, firmware Qualcomm và ath10k, NetworkManager, SSH bằng khóa, GRUB, `w737-boot`,
công cụ sửa hệ thống file, script nạp vendor.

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
  Người dùng phải mở quyền này thì mới thử được.
- Phần cuối yêu cầu 4b của người dùng bị cắt giữa chừng, đang chờ gửi lại.
- USB cứu hộ: có workflow `rescue-usb.yml`, chưa kiểm lần gần đây.
