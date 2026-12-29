**Tóm tắt chiều 29/12 (12:30-14:30)**
- **Rời mạng treo 3 giây: đã sửa.** 3,2 giây còn 0,26 giây, bài kẹt cũ vẫn 0 trên 10. Kernel hằng ngày là 14d64d9, mục lùi "Android 16 (Old Kernel)" là 42dbfdd.
- **WPA3: chạy và đang bật.** Nối hai lần vào điện thoại của bạn bằng SAE, có PMF, không lỗi. Mạng WPA2 ở nhà vẫn như cũ.
- **GPU ghép hình: tìm ra nguyên nhân, sửa được, nhưng pin không giảm rõ nên bỏ.** Chi tiết: `docs/GPU-GHEP-HINH.md`.
- **Máy đang chạy:** vendor 4d9c008, kernel 14d64d9. KHOI-PHUC-TABLET hiểu bản này. Thiết lập đã trả như cũ.
- **Chưa kiểm:** tốc độ thật trên WPA3, đổi khóa nhóm, modem có ngủ khi không có mạng quen không.

**Tóm tắt sáng 29/12 (07:10-08:10): kẹt Wi-Fi đã sửa tận gốc**
- **Nguyên nhân:** lần nối hỏng làm chip Wi-Fi giữ lại mọi lần nối sau. Đã đưa hai bản vá (bản v2 mới nhất) vào kernel, bỏ script tự chữa.
- **Trước và sau, 10 lần nối vào điểm phát vừa tắt:** kernel cũ kẹt 10, kernel mới kẹt 0 và tự về mạng nhà sau khoảng 5 giây.
- **Máy đang chạy:** vendor 4d9c008, kernel 42dbfdd. Mục lùi trong menu: "Android 16 (Old Kernel)". KHOI-PHUC-TABLET hiểu cả hai.
- **Hồi quy đạt:** Wi-Fi nhà, ngủ thức 10 phút, hai camera, video, màn hình. Cảm ứng bằng tay, bút thật và loa cần bạn thử.
- **Để sau:** tốc độ mạng WPA3; treo 3 giây khi rời mạng, có thể kèm tốn pin lúc ngủ. Chi tiết: `docs/DE-XUAT-KERNEL-WIFI.md`.

**Tóm tắt sáng 29/12 (04:48-06:35)**
- **Máy đang chạy 4d9c008**, cũng là bản khôi phục. Phần màn hình đã chốt. Âm lượng, độ sáng, tắt màn 10 phút như cũ.
- **Tự chữa Wi-Fi: CHƯA ĐẠT, không cài.** Phát hiện đúng sau 3 lần kẹt (13 giây) và có tắt bật Wi-Fi, nhưng chỉ 1 trên 3 lần về mạng trong 1 phút (37 giây), hai lần kia hơn 2 phút.
- **Lý do chậm:** khi màn hình tắt, Android không tự quét sau khi bật lại Wi-Fi. Cách sửa: cho dịch vụ tự ra lệnh quét. Chưa làm vì đã hết 3 bản build. Tới lúc đó, Wi-Fi kẹt thì tắt rồi bật bằng tay.
- **GPS:** ăng-ten thu được (3 vệ tinh khác nhau, mạnh nhất 36 dB-Hz), chưa có vị trí, chưa có giờ vệ tinh. Khóa định vị đã về cũ. Cần chạy app GPS test ngoài trời 5-10 phút.
- **Để sau:** Android luôn ghép hình bằng GPU, có thể đang tốn pin lúc sáng màn. Xong trễ vài phút vì tablet mất mạng trong bài thử.

1. **Tự ngủ (Deep sleep): BẬT.** Tắt bằng ô Deep sleep.
2. **ADB qua Wi-Fi: BẬT**, chỉ laptop này nối được. Mang đi thì nên tắt.
3. **Bộ nhớ Android: 20 GB**, trống khoảng 13 GB.
4. **Wi-Fi kẹt: đã sửa trong kernel.** Nếu vẫn gặp thì tắt 5 giây rồi bật lại. Lỡ vào Debian thì để yên 3 phút. Chi tiết: `HUONG-DAN.md`.
5. **Máy đang ở:** Android, vendor 4d9c008, kernel 14d64d9. KHOI-PHUC-TABLET nạp lại đúng bản này. Bản lùi: 74828c4.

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

### Đã đạt
- **Camera sau hết bị cắt khung.** Xem trước, ảnh và video cùng một góc nhìn đầy đủ. Vẫn 30 khung/giây, CPU khoảng 55-58°C (bản cũ 85°C sau 22 giây). Không cần dùng GPU.
- **Lấy nét nhanh hơn.** Từ mở app tới nét 1,0 đến 1,4 giây (trước 2,0 giây). Giới hạn an toàn của mô-tơ giữ nguyên.
- **Ảnh 16:9 dùng hết bề ngang cảm biến**, 3264x1836 thay vì 1920x1080.
- **Giữ bản chỉnh màu mới.** Màu đậm và thật hơn. Đổi lại nhiễu tăng chút, góc ảnh hơi ám nhẹ khi phòng tối. Số liệu là ước lượng vì không có bảng màu để đo.
- **SELinux: có chính sách thật.** Mỗi dịch vụ một miền riêng, ảnh vendor có nhãn đầy đủ. Bật enforcing 10 phút lúc đang chạy: Wi-Fi, Bluetooth, camera, quay video, giải mã, luồng âm thanh đều chạy, rồi máy tự về permissive.
- **Bộ canh mạng vẫn khởi động lại được máy khi enforcing**, sau đó mới boot enforcing một lần: lên mạng sau 68 giây.
- **Ô "Debian" trong cài đặt nhanh** vẫn chạy, cả khi enforcing.
- **KHOI-PHUC-TABLET** giờ nạp bản 95ffc7b.

### Hỏng rồi sửa trong đêm
- **Bảng nhãn ứng dụng SELinux sai một dòng** (lỗi của tôi) làm nhãn dữ liệu của mọi app bị ghi sai ở một lần boot. Nội dung dữ liệu không bị đụng; bản sau tự dán lại đúng, đã kiểm trên vài app.
- **Lần boot enforcing lộ một lỗi:** không có tiếng và app camera sập khi bắt đầu quay. Đã sửa và kiểm bằng cách khởi động lại dịch vụ lúc đang enforcing. **Chưa boot enforcing lại** vì bạn chỉ cho một lần.
- **Tablet tự reset một lần lúc 20:40:** bộ canh thứ hai của boot thử tưởng máy chết. Đã sửa; boot thường không dính.

### Chưa xong hoặc chưa thử
- **SELinux mặc định vẫn permissive.** Muốn bật hẳn thì cần thêm một lần boot enforcing có bạn đồng ý.
- **Mic tai nghe Bluetooth: đã viết và build, đang tắt, chưa thử lần nào.** Chưa biết chip có gửi tiếng theo đường này không.
- **Loa kêu thật:** chưa thử, đợi bạn. Đêm nay chỉ kiểm luồng âm thanh khi đang tắt tiếng.
- **Tự nối lại Wi-Fi sau khi mất mạng lúc ngủ:** chưa kiểm được.
- **USB-C xuất hình, GPS, LTE:** mới đọc mã, kế hoạch ở `docs/PLAN-USBC-GPS-LTE.md`.
- **Play Integrity:** không làm, là giới hạn đã biết.

### Cần tay bạn
| Việc | Mất bao lâu |
|---|---|
| Bật máy sáng nay, xem có vào thẳng Android không | 1 phút |
| Mở camera sau, xem góc rộng, lấy nét, màu có vừa ý không | 2 phút |
| Phát một bài nhạc qua loa | 1 phút |
| Thử mic tai nghe Bluetooth theo `HUONG-DAN.md` | 5 phút |
| Trả lời: có cho boot SELinux enforcing lần nữa không | 0 phút |

## Đêm 27 rạng 28/12, đợt hai (từ 22:17)

### Đã đạt
- **Chấm khi bút lơ lửng.** Chấm nhỏ viền trắng ở đầu bút; ngón tay không hiện gì.
- **Nút bút = tẩy.** Giữ nút là tẩy, đã xóa được nét trong Markup. Bật sẵn; tắt bằng ô "Pen button" trong cài đặt nhanh.
- **Mic tai nghe, chiều phát.** Giả lập 10 phút, 12 kiểu, không thủng tiếng; cách cũ thủng ở cùng bài. Còn chờ bạn thử tai nghe thật.
- **Chống nháy.** Đèn nền không xuống dưới 60 % (mức 240 trên 400), dưới đó hình tự tối đi. Ứng dụng và ô "Anti-flicker" có công tắc và thanh chỉnh 40-100 %, hiệu lực ngay.
- **Tự cứu lúc bật màn** (kernel thử). Khi khởi động màn báo lỗi, máy tự tắt bật lại một lần rồi hết. Độ sáng đầu tiên gửi ngay, không còn chờ 1 giây.
- **Waydroid đã xóa.** 20 file của bạn khớp SHA-256 ở PC và Android (Download/Tu-Waydroid). Debian trống từ 1 GB lên 16 GB.
- **GPS.** Ứng dụng "GPS test" chạy, mở khóa rồi khóa lại đúng giá trị cũ, kể cả khi chương trình bị giết giữa chừng. Trong nhà chưa nghe được vệ tinh nào.
- **LTE, chỉ đọc.** Máy có B1, B3, B8, B28, B40, B41 và nhiều băng khác. Khe SIM không thấy SIM.

### Tìm ra nguyên nhân
- **Pin:** cắm sạc mà vẫn xả là do máy dừng sạc ở 96 % và chờ tụt xuống 94 %. Số nhảy 93 lên 100 là do chip đo pin tự báo đầy.
- **Camera phải thử lại trên kernel thử:** DisplayPort làm số bus đổi, quyền ghi sai chỗ. Đã sửa, 0 lỗi trong 10 lần.

### Chưa được
- **Xuất hình qua cổng 2 (DisplayPort): CHƯA ra hình.** Màn ngoài báo No Signal ở 1440p, 1080p, 720p và 640x480, cả hai chiều cắm. Báo cáo "đạt" trước đó của tôi là sai, vì chỉ dựa vào EDID và trạng thái của Android.
  - Đã tốt: hub nhận chế độ DP, đọc được EDID, đường truyền khóa đủ 2 làn, hub báo đã đồng bộ, cả hai chiều.
  - Đã sửa một lỗi thật (wide bus của chip đời mới) nhưng vẫn chưa có hình.
  - Bước kế: tối thứ Hai gỡ lỗi từ Debian, và bạn thử Windows với đúng hub, dây, màn này.

### Bỏ hoặc chưa làm
- **Nới /data: bỏ.** Đã ở mức tối đa 11,25 GB từ 26/12.
- **Chia ổ:** mới có kế hoạch (`docs/PLAN-CHIA-O.md`). Chưa thử trên ảnh giả vì cài đặt quyền chặn công cụ chia ổ.

## Đêm 28/12, 00:35-04:52

### Đã đạt
- **Bài ngủ dài 3 giờ 20 phút.** Ngủ thật khoảng 95 % thời gian, 103 lần ngủ được. Không treo, dậy đúng 04:45:06, Wi-Fi chạy ngay, 0 % mất gói, 0 lỗi sập.
- Có 33 lần chưa ngủ được ngay ("alarmtimer"); máy tự thử lại và ngủ tiếp.
- **Dò tính năng còn thiếu:** `docs/TINH-NANG-CON-THIEU.md`. Không có cảm biến ánh sáng; có cảm biến từ chưa dùng.
- **Chuẩn bị chia ổ:** `docs/PLAN-CHIA-O.md`, `docs/USB-CUU-HO.md`. Không ghi GPT.
- **Kế hoạch màn ngoài:** `docs/PLAN-DP-THU-HAI.md`. Màn ngoài vẫn CHƯA ra hình.

### Chưa chắc hoặc chưa thử
- **Lần khởi động cuối lúc 04:50 không xác nhận được** vì ADB đã tắt cùng lúc. Trước đó cờ tự nhớ đã đọc lại đúng (`android_ok=1`, tự nhớ bật).
- USB cứu hộ chưa boot thử trên tablet.
- Độ sáng còn để mức thấp của ban đêm; kéo thanh sáng lên khi cần.

### Dọn laptop, 05:06
- **Trống từ 177,1 GB lên 178,9 GB.** Xóa hẳn 35 thư mục build cũ, 1,8 GB; mã của cả 35 đều đã trên git. Thùng rác của bạn không bị đụng.
- **Giữ, đã khớp SHA-256:** vendor 8df65d4 (đang chạy) và 95ffc7b (bản lùi), kernel 73e8b90 (đang chạy), 921b646 (bản lùi) và e826be9 (thử màn ngoài tối thứ Hai), bản đích của KHOI-PHUC-TABLET.
- File thử `dp-*` trên ESP của tablet còn lại, vì tối thứ Hai cần.

| Lớn nhất còn lại | MB | Ghi chú |
|---|---|---|
| `w737-artifacts/backup-userdata` | 3.301 | ảnh dữ liệu Android cũ, không dựng lại được. Bạn quyết |
| `w737-native-android` | 3.287 | thư mục dự án; phần `out` tôi không được đọc nên để nguyên |
| `w737-artifacts/usb-cuu-ho` | 1.754 | ảnh USB cứu hộ |
| `w737-artifacts/tu-waydroid` | 641 | file cá nhân của bạn |
| `w737-vp9-test/camera` | 166 | ảnh thử camera |
| `w737-vp9-test/but` | 115 | thử bút |
| `w737-vp9-test/stage-b` | 105 | đo cũ |
| `w737-vp9-test/batch1` | 84 | đo cũ |
| kernel e826be9, 921b646, 73e8b90 | 72 mỗi bản | giữ |
| `w737-vp9-test/batch3-sleep` | 64 | nhật ký ngủ |

## Đêm 29/12, sau ngày tablet đi học

### Vì sao tự vào Debian
Máy chỉ ghi "Android chạy tốt" sau khi chạy khoảng một phút. Chưa kịp ghi thì lần sau vào Debian.

| Lúc (28/12) | Chuyện gì |
|---|---|
| 04:47 | Cờ trống: Android lên lúc tự nhớ còn tắt, bật tự nhớ sau đó không ghi bù. Lỗi của tôi |
| khoảng 06:48 | Android bị cắt ở giây 35 sau khi bật. Không có dấu lỗi kernel; không phân biệt được treo hay giữ nút nguồn |
| khoảng 06:55 | Debian lên ba lần liền; lần ba chạy 21 phút, bạn vào bằng SSH từ điện thoại |
| khoảng 09:30 | Android tắt đúng cách chỉ 41 giây sau khi bật |
| 13:35 | Vì vậy lại vào Debian |

**Đã sửa và thử trên máy:**
- Khởi động lại ở giây 40-45 với cờ trống: về thẳng Android. **Đạt.**
- Android bị cắt giữa lúc boot, rồi Debian không có Wi-Fi, không ai chạm: tự về Android sau 5 phút. **Đạt.** Cắt bằng lệnh ở giây 18, chưa phải rút nguồn thật.
- Chọn Debian bằng ô: Debian ở lại. **Đạt.**
- Giới hạn tự về 2 lần: đã thử phần tính toán trên file giả, chưa thử trọn trên máy.

### Wi-Fi ở trường
**Đã chắc:**
- Không phải sai mật khẩu. 18 lần thử hỏng (07:21-07:26 và 13:46-13:47), hầu hết dừng ở bước xác thực sau khoảng 3 giây, trước khi mật khẩu được dùng tới.
- Lần khởi động lại lúc 13:48 thì vào được trong 0,5 giây.
- Kênh 5 GHz không bị khóa trên Android, kể cả 100-144.

**Chưa chứng minh được:**
- **WPA3:** firmware Wi-Fi không khai báo tính năng mà WPA3 cần, và Android không tự lùi về WPA2. Bản mới luôn dùng WPA2 ở mạng WPA2/WPA3 lẫn lộn. Đây là phòng ngừa; laptop không phát được WPA3 để thử.
- **Công suất:** hotspot điện thoại báo mức công suất sai, máy tự hạ về 0 dBm. Thử 0 dBm ở nhà với sóng tốt thì vẫn vào mạng, nên chưa kết luận.
- Vì sao firmware không trả lời. Tắt bật Wi-Fi có chữa được không cũng chưa rõ.

**Đã thêm:**
- Log giữ 8 lần khởi động (trước đây xóa mỗi lần bật máy), log Wi-Fi riêng, và báo cáo tự động mỗi lần bị từ chối. Đã thử với mật khẩu sai: có báo cáo, không lộ mật khẩu.
- Màn tắt mà mất Wi-Fi: máy tự nối lại (thử: 44 giây). Bản cũ 38 phút vẫn không nối.

### AP thử
Laptop phát WPA2 ở 2,4 và 5 GHz, tablet vào được cả hai. Mạng nhà không bị đụng, cài đặt hotspot của laptop đã trả như cũ.

### Hồi quy bản f110bf0
Wi-Fi, giải mã và mã hóa video, luồng âm thanh, đổi camera 10 lần: đạt, không có lỗi sập. **Chưa thử:** loa nghe bằng tai.

### Khi bạn lên trường
Không vào được Wi-Fi thì cứ thử vài lần, khởi động lại, rồi về nhà chép `/mnt/vendor/bootlogs/wifi`. Lần này sẽ có đủ bằng chứng.

## Đêm 29/12, đợt hai

- **Đạt: /data từ 11 lên 20 GB**, không sửa bảng phân vùng. App, file, đăng nhập còn đủ; boot 4 lần, ngủ thức được. Mất ảnh dữ liệu thì máy về Debian.
- **Đạt: Debian gọn** từ 12,5 GB còn 2,9 GB, Wi-Fi, SSH và công cụ cứu máy còn đủ.
- **Đạt: địa chỉ Wi-Fi cố định**, là địa chỉ gốc của máy. Trước đó Android đổi mỗi lần khởi động, còn Debian dùng nhầm địa chỉ của máy khác.
- **Đã tái hiện lỗi Wi-Fi ở nhà:** nối mạng đúng lúc đang quét thì phần sóng có thể kẹt, mọi mạng đều hỏng. Một lần kẹt 14 phút, tắt bật Wi-Fi thì nối lại sau 1,3 giây.
- **Đã sửa:** trước đây tắt Wi-Fi không tắt hẳn phần sóng nên tắt bật vô ích. Giờ tắt là tắt hẳn.
- **Hỏng: tự chữa khi kẹt.** Đổi kênh 5 lần thì nối được 4; lần 5 bị kẹt mà phần tự chữa không chạy, do tôi viết sai. Đã quay về bản trước.
- **Chưa biết:** vì sao chưa vào được mạng trường lần nào. Bài thử: `BAI-THU-TRUONG.md`.
- **Chưa thử:** loa bằng tai, chạy KHOI-PHUC-TABLET từ đầu tới cuối với chỗ dữ liệu mới, USB cứu hộ.
- **Chống nháy: đã sửa theo số đo, chờ bạn nhìn.** Trước đây kéo sáng xuống thấp thì hình không tối thêm, vì phần làm tối bị bỏ khi GPU ghép hình. Giờ hình tối dần từ 100 % xuống 15 %, ba màu giảm đều.
