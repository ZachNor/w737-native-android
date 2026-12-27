# Tính năng còn thiếu trên Android

Dò đêm 2026-12-28, **chỉ đọc**, không đổi gì trên máy. Bản đang chạy: vendor 8df65d4, kernel `g57d9ee8662b8`.
"Đã thấy" là đọc được trên máy. Chỗ nào suy ra thì ghi rõ là suy ra.

## Tóm tắt

| Tính năng | Tình trạng | Muốn có thì cần | Nên làm |
|---|---|---|---|
| Cảm biến ánh sáng | Chip cảm biến báo **không có** | không làm được | bỏ |
| Cảm biến từ (đóng nắp, bao da) | **Có trong máy, chưa dùng** | chỉ vendor | nên làm |
| Chế độ desktop trên màn trong | Android có sẵn, đang bị khóa cho màn trong | chỉ vendor, một dòng | nên làm trước |
| microSD | Khe được nhận, nghi chân báo thẻ bị ngược | bạn cắm thẻ thử; có thể cần DTB | thử trước |
| Mic 3.5 mm | Máy thấy giắc cắm, chưa có đường thu | chỉ vendor, cần tai nghe để thử | nên làm |
| Ổ USB | Đã đủ phần mềm, chưa thử bằng ổ thật | bạn cắm thử | thử |
| Ethernet USB | Kernel có driver nhưng không được nạp | initramfs | gộp lần thay kernel tới |
| Tai nghe USB-C, loa USB | Kernel tắt hẳn driver | kernel | gộp lần thay kernel tới |
| Đèn flash | Không có khai báo nào | nhìn mặt sau máy xem có đèn không | chờ bạn nhìn |
| Widevine L3 | Không có, kể cả ClearKey | thư viện đóng của Google | cần bạn quyết |

## 1. Cảm biến ánh sáng: không có

- Đã hỏi thẳng chip cảm biến (SLPI, dịch vụ 400) theo tên. `ambient_light`, `rgb`, `als`, `light`, `cct`, `color`,
  `proximity`, `uv`, `flicker`: đều trả lời 0 cảm biến.
- Chip chỉ có: gia tốc, con quay và nhiệt độ (LSM6DSM), la bàn (AK0991x), cảm biến từ (BU52053NVX), chế độ thiết bị.
- Bộ cấu hình cảm biến đang dùng cũng không có file nào cho cảm biến ánh sáng.
- Chỗ chưa chắc: chip chỉ báo những cảm biến nó được cấu hình. Một cảm biến nối riêng qua đường khác thì cách này không thấy.
- Vì vậy **tự chỉnh độ sáng theo ánh sáng phòng là không làm được** bằng phần cứng đã biết.

## 2. Cảm biến từ: phát hiện mới

- Chip báo có `hall`, ROHM BU52053NVX, sẵn sàng. Android chưa dùng.
- Dùng được cho: gập bàn phím bìa hay bao da có nam châm thì tắt màn, mở ra thì bật.
- Cách làm: HAL cảm biến đã nói chuyện với chip này, thêm một luồng "hall" và báo `SW_LID` như bàn phím laptop. Chỉ vendor.
- Chưa biết: nam châm nằm ở đâu, chiều nào là đóng. Cần bạn áp bìa vào một lần.

## 3. Chế độ desktop

- Đã thấy: cờ `enable_desktop_windowing_mode` bật, `config_isDesktopModeSupported = true`, cửa sổ tự do được khai báo.
- Bị khóa ở một chỗ: `config_canInternalDisplayHostDesktops = false`, nên hệ thống báo `isDefaultDisplayDesktopEligible=false`.
  Tức là desktop chỉ dành cho màn ngoài.
- Cách làm: thêm giá trị `true` cho mục đó vào `W737FrameworkOverlay`. Một dòng, chỉ vendor, lùi dễ. **Chưa thử.**
- Rủi ro: RAM 4 GB. `config_maxDesktopWindowingActiveTasks` là 0, nghĩa là không giới hạn số cửa sổ; nên đặt 4.

## 4. microSD

- Đã thấy: bộ điều khiển `8804000` chạy, `fstab` đã khai báo thẻ, có công cụ exFAT và NTFS.
- Điểm nghi: chân báo có thẻ (GPIO 126) đang ở mức thấp, mà DTB ghi mức thấp là "có thẻ". Kernel có gửi lệnh tới khe
  (13 ngắt) nhưng không thẻ nào trả lời.
- Hai khả năng: khe đang trống và DTB ghi **ngược chiều**, hoặc có thẻ trong khe mà không đọc được.
- Nếu ngược chiều thì lúc cắm thẻ vào, máy lại tưởng vừa rút thẻ, và thẻ không bao giờ lên. Sửa ở DTB.
- Thử: bạn nhìn khe có thẻ không, rồi cắm một thẻ. Tôi đọc chân đó trước và sau. Không format, không ghi gì.

## 5. Mic trên tai nghe 3.5 mm

- Đã thấy: máy có công tắc giắc cắm, phân biệt được tai nghe có mic (`SW_MICROPHONE_INSERT`).
- `mixer_paths_w737.xml` đã có đường `headset-mic`, nhưng HAL âm thanh chưa có cổng thu cho nó. Cắm tai nghe có mic thì
  máy vẫn thu bằng mic của tablet.
- Cách làm: thêm một cổng thu `IN_HEADSET` nối dây và đổi đường khi cắm. Chỉ vendor. Cần tai nghe dây có mic để thử.

## 6. Ổ USB

- Đã thấy: driver ổ USB có sẵn trong kernel, `fstab` khai báo cả hai cổng, có FAT và exFAT.
- Đầu đọc thẻ trong hub của bạn được Android nhận thành hai ổ (chưa có thẻ), nên đường đi tới lớp lưu trữ là thông.
- Chưa thử bằng ổ có dữ liệu. NTFS: driver nhanh của kernel không được nạp; đường chậm hơn có công cụ nhưng chưa thử.
- UAS tắt, nên SSD USB sẽ chậm hơn mức tối đa. Không ảnh hưởng USB thường.

## 7. Ethernet qua USB

- Đã thấy: Android sẵn sàng, chờ giao diện tên `eth` hoặc `usb`. Kernel có driver cho chip Realtek và ASIX.
- Các driver đó là module, và trên Android này không có gì tự nạp module khi cắm thiết bị. Nên cắm vào sẽ không lên mạng.
- Cách làm: thêm `r8152`, `ax88179_178a`, `asix`, `cdc_ether`, `cdc_ncm` vào danh sách nạp của initramfs.
- Hub hiện tại của bạn không có cổng mạng; nó chỉ hiện đầu đọc thẻ.

## 8. Âm thanh USB

- `CONFIG_SND_USB_AUDIO` tắt. Tai nghe USB-C loại có chip riêng, loa USB, micro USB đều sẽ câm.
- Cần kernel mới và một phần HAL. Nếu làm thì gộp với lần thay kernel cho màn hình.

## 9. Đèn flash

- Không có nút nào trong DTB, kernel tắt lớp đèn flash, camera báo `Has a flash unit: false`.
- Chưa biết máy có đèn thật hay không. Nhìn cạnh ống kính sau: không có chấm đèn thì bỏ hẳn mục này.

## 10. Widevine L3

- Android không có dịch vụ DRM nào, kể cả ClearKey là loại mã nguồn mở.
- Hệ quả: Netflix và các dịch vụ tương tự không phát được, hoặc báo lỗi thiết bị.
- ClearKey thêm được từ mã nguồn AOSP, nhưng hầu như không app nào cần.
- Widevine L3 là thư viện đóng của Google. Không đưa lên git được, và nguồn lấy phải hợp lệ. Có chạy cũng chỉ khoảng 480p.
  **Cần bạn quyết định có làm hay không.**

## 11. Thấy thêm khi dò

- **Dữ liệu người dùng không mã hóa** (`ro.crypto.state = unencrypted`). Ai lấy được máy hoặc vào được Debian là đọc được hết.
  Bật mã hóa thường phải xóa trắng `/data`, nên nếu muốn thì quyết trước khi dùng lâu dài.
- Hệ thống khai là có điện thoại, SIM và nhắn tin dù chưa có modem. Vài app có thể hiểu nhầm. Tắt được bằng vendor.
- Định vị cho app thường chưa có, chỉ có ứng dụng GPS test.
- Không có rung.

## Thứ tự đề xuất

1. Một bản vendor: desktop màn trong, cảm biến từ, mic 3.5 mm, thôi khai có điện thoại.
2. Bạn thử tay: thẻ microSD, ổ USB, nhìn đèn flash.
3. Lần thay kernel tới, gộp: âm thanh USB, UAS, Ethernet, chân báo thẻ microSD nếu đúng là ngược.
4. Cần bạn quyết: Widevine, mã hóa dữ liệu.
