# Hướng dẫn dùng tablet W737

## Bật máy
- Khi tự nhớ đang bật: bấm nguồn là vào thẳng Android.
- Nếu Android không chạy ổn, lần bật sau máy tự vào Debian. Đó là đường an toàn, không phải lỗi.
- Trong menu lúc khởi động (5 giây) chỉ bàn phím rời dùng được. Cứ để máy tự chọn.

## Chuyển hệ điều hành
Kéo bảng cài đặt nhanh xuống, bấm ô **Windows** hoặc **Debian**, rồi **Restart**.
- Từ Windows: chỉ cần Restart, máy về Android.
- Từ Debian: gõ `sudo w737-boot android`.

## Máy hỏng thì làm gì
1. Bấm đúp **KHOI-PHUC-TABLET** trên màn hình PC. Nó nạp lại bản Android ổn gần nhất, dữ liệu của bạn giữ nguyên.
2. Nếu báo KHÔNG THẤY TABLET: giữ nút nguồn 15 giây cho tắt hẳn, bật lại, chờ 1 phút, bấm đúp lần nữa.

## Bật thử mic tai nghe Bluetooth (đang tắt)
Từ PC, khi tablet ở Android và `adb` đã nối:
1. `adb shell setprop persist.vendor.w737.bt_call 1`, rồi khởi động lại tablet.
2. Nối tai nghe, mở app ghi âm hoặc gọi thử qua mạng, nói vào tai nghe.
3. Tắt đi: đặt lại `0`, rồi khởi động lại.
