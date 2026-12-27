**Tablet đang ở bản nào:** vendor b389990 (có camera, lấy nét, hai nút chuyển hệ), đang mở Android. Dùng được ngay: có.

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

## 27/12, 17:00-18:15
- **Đạt: lấy nét camera sau.** Quét một lần khi mở hoặc khi chạm, rồi giữ nguyên. Bốn lần liên tiếp dừng gần cùng một chỗ.
- **Đạt: đổi camera trước/sau** 10/10 lần, 0 lỗi. Trước đó hỏng vì cảm biến mất nguồn làm kẹt bus điều khiển; giờ giữ nguồn trong lúc app mở.
- **Đạt: thiết lập của app có tác dụng** (thu phóng, hướng ảnh, chất lượng). Trước đó Android 16 gửi một thẻ mới làm cả gói bị bỏ.
- **Đạt: quay video** 1920x1080.
- **Đạt: phơi sáng nhanh hơn**, sáng rõ sau 1-2 giây.
- **Đạt: KHOI-PHUC-TABLET ghi vendor thật** và đọc lại đúng; tự chép lại nếu mạng ngắt. Bản đích: b389990.
- **Việc kế tiếp:** chỉnh màu, thử GPU.
- **Cần tay bạn:** hướng hình khi cầm dọc; nút Windows rồi Restart phải về Android; tắt rồi bật phải vào Android.

## 27/12, 19:30, kết quả bạn thử tay
- **Đạt:** camera trước; quay video có tiếng.
- **Hỏng: camera sau bị cắt khung, nhìn hẹp.** Nguyên nhân: chế độ nhỏ của cảm biến chỉ lấy phần giữa. Sửa: luôn dùng chế độ đầy đủ rồi thu nhỏ.
- **Chưa ổn:** lấy nét hơi lâu.
- **Đang thử:** nút Windows, tắt rồi bật.
- **Đã build, chưa nạp:** 0df7eb0 (chỉnh màu).

## Đêm 27 rạng 28/12 (tự chạy, im lặng hoàn toàn)
- **Đạt: camera sau hết bị cắt khung.** Xem trước, ảnh và video cùng một góc nhìn đầy đủ. Vẫn 30 khung/giây, CPU khoảng 55°C (bản cũ 85°C sau 22 giây). Không cần dùng GPU.
- **Đạt: lấy nét nhanh hơn.** Từ mở app tới nét khoảng 1,4 giây (trước 2,0 giây), giới hạn an toàn của mô-tơ giữ nguyên.
- **Đạt: ảnh 16:9 dùng hết bề ngang cảm biến**, 3264x1836 thay vì 1920x1080.
- **Giữ: chỉnh màu mới.** Màu đậm và thật hơn; đổi lại nhiễu tăng chút và góc ảnh hơi ám nhẹ khi phòng tối. Số liệu là ước lượng, chưa có bảng màu để đo.
- **Mic tai nghe Bluetooth: đã viết, chưa thử, đang tắt.** Cần tai nghe của bạn.
- **USB-C xuất hình, GPS, LTE: có kế hoạch** ở `docs/PLAN-USBC-GPS-LTE.md`.
