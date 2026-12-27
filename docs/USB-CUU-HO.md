# USB cứu hộ

Dùng khi Debian trên tablet không lên nữa, nhất là lúc chia lại ổ. **Chưa boot thử trên tablet lần nào**; phải thử một lần
trước khi chia ổ.

## Ảnh

- Dựng bằng workflow `rescue-usb.yml`, lần chạy 52146275857, commit c0647a2. Kernel ghim trong `kernel-dist.lock`.
- Trên PC: `C:\Users\ASUS\w737-artifacts\usb-cuu-ho\w737-usb-cuu-ho.img`, 1,5 GB.
- SHA-256: `c2e29bf73e39c2ab2156642753b5fe12a7fe46f3e6b0c1cad403ddac45d894b2`

## Cần có

- Một USB từ 2 GB. **Mọi thứ trên USB sẽ mất.**
- Hub của bạn và một bàn phím USB. Ảnh không có firmware Wi-Fi vì đó là file bản quyền, nên phải gõ tại chỗ.
- Tablet cắm sạc, pin trên 60 %.

## Tạo USB (trên PC, khoảng 3 phút)

1. Cắm USB vào PC. Rút mọi ổ USB khác.
2. Mở Rufus hoặc balenaEtcher, chọn file ảnh ở trên. Rufus có hỏi thì chọn chế độ **DD**.
3. Kiểm lại đúng tên và dung lượng USB, rồi bấm ghi.
4. Windows báo "cần format ổ" thì bấm **Cancel**.

## Boot thử (khoảng 5 phút)

1. Cắm hub vào tablet, cắm USB và bàn phím vào hub.
2. Vào Windows, mở Settings, System, Recovery, Advanced startup, Restart now, rồi Use a device, chọn USB.
3. Hiện menu "W737 Rescue Linux" thì để nó tự chạy mục đầu.
4. Đăng nhập: tên `rescue`, mật khẩu `w737rescue`.
5. Gõ `lsblk`. Thấy ổ khoảng 119 GB có 7 phân vùng là đạt. Gõ `sudo poweroff`, rút USB.

Màn đen hoặc không thấy USB: giữ nút nguồn 15 giây, rút USB, bật lại. Tablet vào Debian như thường. USB này không ghi gì
lên ổ trong máy khi chỉ boot thử.

## Khi Debian hỏng thật

1. Boot USB như trên.
2. Kiểm hệ thống file của phân vùng 6, chế độ chỉ đọc trước: `sudo e2fsck -n /dev/disk/by-label/W737_ANDROID`.
3. Chụp màn hình kết quả gửi tôi. Chưa sửa gì khi chưa xem kết quả.

Windows 11 không phụ thuộc Debian và vẫn vào được từ menu boot.
