# Xuất hình USB-C, GPS, LTE: đã đọc gì, thiếu gì, làm theo thứ tự nào

Viết đêm 2026-12-27, chỉ đọc mã, chưa build hay thử gì. "Chứng cứ" là thứ đã thấy trong mã hoặc trên máy; phần còn lại ghi rõ là chưa biết.

## 1. Xuất hình qua USB-C (DisplayPort Alt Mode): làm được trên giấy, cần kernel + DTB

Chỉ cổng 2 (`12-0033`, đi qua PHY kết hợp `88e8000`) có đường ra DisplayPort. Cổng 1 không có.

| Mảnh | Tình trạng | Chứng cứ |
|---|---|---|
| Bộ điều khiển DP `ae90000` | có trong DT, `status = "disabled"` | `docs/reference/v1-running.dts` |
| Nối DP với PHY kết hợp | có sẵn (port 0/1) | như trên |
| Chip đảo chiều PTN36502 | driver đã biết chế độ USB+DP và DP thuần, nhưng chưa ai gọi | `0008`, `PTN_MODE_USB_DP`, `PTN_MODE_DP` |
| Chip PD S2MM005 | driver **dừng alt mode mỗi khi có tin VDM** | `0008`, `gb2_s2m_altmode_stop()` |
| Báo có màn hình (HPD) | chưa có đường nào báo từ S2MM005 sang DRM | không có `drm_bridge` trong `gb2_usbc` |
| Phía Android | drm_hwcomposer đã xử lý đầu nối ngoài và cắm nóng | HANDOFF, mục khảo sát batch 2 |

Việc phải làm, theo thứ tự:
1. **Nghe trước, không đổi gì:** ghi lại VDM và thanh ghi trạng thái của S2MM005 khi cắm một bộ chuyển USB-C sang HDMI vào cổng 2. Dòng `IRQ msg=... vdm=...` đã có sẵn trong nhật ký kernel. Việc này cần tay người dùng và một bộ chuyển, không cần build. Nếu `vdm` luôn bằng 0 thì chip tự từ chối alt mode, phải tìm lệnh bật trong `EmuEC.sys`.
2. Driver `gb2_usbc`: thôi dừng alt mode ở cổng 2, đọc kiểu chân (C/D/E) và HPD, đặt PTN36502 sang USB+DP hoặc DP, rồi báo HPD bằng `drm_aux_hpd_bridge`.
3. DTB: bật `ae90000`, nối HPD, thêm `mode-switch` cho PHY kết hợp.
4. Rủi ro lớn nhất: bridge phụ đăng ký chậm làm **cả màn hình trong máy** không lên. Vì vậy chỉ thử bằng một mục GRUB dùng một lần, Debian vẫn mặc định, và phải nối cả SSH lẫn ADB qua Wi-Fi trước khi thử.

Ước lượng: một đợt kernel + DTB riêng. Cần người dùng duyệt vì phải ghi kernel và DTB.

## 2. GPS: khả thi nhất, chỉ cần vendor

- Chứng cứ: dịch vụ QMI số 16 (Location v2) có mặt trên modem đang chạy; HAL cảm biến của ta đã nói chuyện QMI qua QRTR theo cùng cách, không cần blob.
- Thiếu: HAL `android.hardware.gnss.IGnss` (AIDL) và phần cấp giờ, vị trí gần đúng cho modem.
- Các bước:
  1. Chương trình thử chỉ trong `/vendor/bin`: đăng ký sự kiện, bắt đầu phiên, in số vệ tinh và NMEA. Chạy ngoài trời khoảng 5 phút.
  2. Thấy vệ tinh thì viết HAL: bắt đầu/dừng, vị trí, danh sách vệ tinh, NMEA. Không làm AGNSS/SUPL ở bản đầu.
  3. Khai báo trong VINTF, thêm miền SELinux riêng, thêm feature `android.hardware.location.gps`.
- Chưa biết: ăng-ten GPS có nối vào modem không; modem có định vị khi không có SIM không. Bài thử ở bước 1 trả lời cả hai. Nếu 5 phút ngoài trời không thấy vệ tinh nào thì dừng, khỏi viết HAL.

Ước lượng: bước 1 một buổi; bước 2 và 3 khoảng hai buổi nữa nếu bước 1 đạt.

### Kết quả đo 28/12 trong nhà ở trường (đọc file lưu trên tablet, 29/12)
- Hai lần chạy: 13:51 dài 600 giây, 14:47 dài 146 giây. Cả hai không có vị trí, không có giờ từ vệ tinh.
- Lần 1: GPS số 8 (trung bình 28, cao nhất 35 dB-Hz) và GLONASS số 19 (31, cao nhất 36), nghe gần như liên tục cả 10 phút. App đếm theo GPS nên chỉ báo 1.
- Lần 2: GPS số 2 (23, cao nhất 27) và GPS số 8 (24, cao nhất 29).
- Ăng-ten: có nối và thu được, vì trong nhà mà có vệ tinh tới 36 dB-Hz. Độ nhạy đủ tốt hay chưa thì chỉ đo ngoài trời mới biết (mong đợi từ 4 vệ tinh trở lên, khoảng 35-45).
- Không có vị trí là bình thường: cần ít nhất 4 vệ tinh giải mã được, ở đây chỉ có 2.
- Ngoài trời (ước lượng, chưa đo): đứng yên chỗ thoáng, thường 1-3 phút; để 5 phút, tối đa 10 phút cho lần đầu.
- Dữ liệu hỗ trợ: không bắt buộc. Modem đã nhận giờ của máy; có thêm quỹ đạo tải từ mạng thì lần đầu nhanh hơn, nhất là chỗ khuất. Để sau.
- Google Maps còn thiếu: HAL `IGnss`, khai báo VINTF và feature `android.hardware.location.gps`, miền SELinux, và việc mở khóa định vị khi có app dùng rồi khóa lại.
- Khóa định vị: cả hai file ghi "engine lock is 4 again", không còn file chờ trả khóa. Đã về giá trị cũ.
- Bước tiếp: chạy app GPS test ngoài trời 5-10 phút; có vị trí thì mới viết HAL.

## 3. LTE: nên hoãn

- Chứng cứ: modem có các dịch vụ QMI cho mạng, SIM, tin nhắn, thoại (1, 2, 3, 5, 9, 11, 12).
- Rào cản thứ nhất, dữ liệu: gói tin LTE phải đi qua IPA. Driver IPA bị tắt có chủ ý (`module_blacklist=ipa`, `CONFIG_QCOM_IPA` tắt) vì tài liệu phần cứng ghi trình khởi động IPA không chạy trên máy này; bật sai có thể treo máy.
- Rào cản thứ hai, Android: cần viết mới nhiều giao diện `IRadio*` (AIDL). Không có bản mở nào nói QMI cho Android 16.
- Rào cản thứ ba, ngoài phần mềm: máy là bản cho nhà mạng Mỹ, phải so băng tần với nhà mạng ở Việt Nam.
- Bước rẻ nhất: lắp SIM, hỏi modem bằng lệnh chỉ đọc (có SIM không, băng tần nào, có sóng không). Chỉ làm tiếp nếu băng tần khớp.

Trong lúc chờ: Android đang khai có tính năng điện thoại dù không có HAL vô tuyến. Có thể gỡ khai báo đó để ứng dụng không tưởng máy gọi được; cần người dùng đồng ý vì ứng dụng nhìn thấy khác đi.

## Thứ tự đề nghị
GPS bước 1 -> xuất hình bước 1 (chỉ nghe) -> quyết định đợt kernel -> LTE bước rẻ nhất.
