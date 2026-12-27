**Tablet đang ở bản nào:** vendor 63696e6 (có camera), đang mở Android. Dùng được ngay: có.

# Báo cáo (mới nhất ở dưới)

## 27/12, 15:00-16:00
- **Đạt:** flash vendor 62ced32 (sửa Wi-Fi), đọc lại đúng SHA-256. Đường lùi về e96ce3c đã chạy khô trên phân vùng thật.
- **Đạt:** camera sau và trước ra ảnh thô trên Debian; mô-tơ lấy nét làm ảnh rõ gấp 2,3 lần. Ảnh chỉ ở `C:\Users\ASUS\w737-vp9-test\camera`.
- **Bài 15 phút, phần ngủ: đạt.** 16 lần ngủ thật, không treo, không lỗi cảm ứng, Wi-Fi giữ nguyên.
- **Bài 15 phút, phần ngắt Wi-Fi: không hợp lệ.** Lệnh ngắt bị kernel từ chối nên chưa thử được việc tự nối lại. Chờ bài 75 phút.
- **Hồi quy 62ced32: đạt** (Wi-Fi, loa, giải mã và mã hóa video, 0 lỗi sập).
- **Đang chạy:** build dịch vụ camera Android (3eb5361).

## 27/12, 16:00-16:55
- **Đạt: camera chạy trong Android.** Android thấy 2 camera; app Camera xem trước khoảng 30 khung/giây, chụp ảnh 3264x2448, đổi trước/sau được, 0 lỗi sập. Dịch vụ dùng khoảng 1,6 nhân CPU khi xem trước.
- **Còn thiếu ở camera:** chưa lấy nét (camera sau mờ khi chụp gần), phơi sáng tăng chậm vài giây, chưa chỉnh màu.
- **Đạt: menu boot** Debian (mặc định), Android 16, Windows 11. Giới hạn đã biết: trong GRUB chỉ bàn phím dùng được, phím âm lượng, nút nguồn và cảm ứng thì không.
- **Đạt: tự nhớ hệ điều hành** qua phân vùng 7. Có cờ thì vào Android, mất cờ thì về Debian. Công tắc: `w737-boot auto-on` / `auto-off`.
- **Đạt: KHOI-PHUC-TABLET** bấm thử được; phần ghi vendor chưa phải chạy thật.
- **Chưa kiểm được:** tự nối lại Wi-Fi sau khi mất mạng lúc ngủ. Phần ngủ đã dừng.
- **Giới hạn đã biết:** Play Integrity không làm.
