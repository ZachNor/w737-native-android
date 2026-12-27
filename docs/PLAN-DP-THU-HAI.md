# Màn hình ngoài: kế hoạch tối thứ Hai 28/12

**Tình trạng: chưa có hình.** Màn ngoài báo No Signal ở 1440p, 1080p, 720p, 640x480, cả hai chiều cắm.

## Đã chắc

- Đường truyền khóa đủ hai làn ở 5,4 Gbit/s, đầu nhận báo đồng bộ (`0x202 = 77`, `0x205 = 01`), giống nhau ở mọi mức.
- Kiểu chân, chiều cắm, HPD, EDID, wide bus: đã loại.
- `0x005 = 15`: hub có bộ chuyển DP sang HDMI. "Đồng bộ" ở trên là phía DP của bộ chuyển, **không phải** phía HDMI tới màn.

## Manh mối mới (đọc lại nhật ký lần boot 4)

- Ở 640x480, khối hiển thị **không có nhịp khung hình suốt 12 giây**: 164 lần `vblank timeout`, từ giây 144,3 tới 156,7. Mỗi lần
  chờ 50 ms mà không thấy khung nào, trong khi 60 Hz là 16,7 ms.
- Ở các mức khác không có lỗi này, tức là có nhịp, nhưng nhật ký không cho biết nhịp đó có đúng 60 Hz không.
- Nghĩa là xung điểm ảnh có lúc sai hẳn hoặc đứng. Đây là dấu hiệu, **chưa phải kết luận**: tần số tính trên giấy thì đúng ở
  mọi mức (ví dụ 640x480 là 7/375 của 1350 MHz).

## So với kernel mới hơn

- Phần bật luồng hình của 6.12 và 6.16 gần như chỉ khác tên hàm. Hai chỗ khác thật: 6.12 bật đường truyền trước khi cấu hình,
  và 6.16 biết huấn luyện qua bộ lặp (LTTPR).
- Bản vá "dispcc-sdm845: Enable parents for pixel clocks" chỉ sửa xung màn trong, và 6.12.107 **đã có**. Không phải lời giải.
- Trong nhánh chính, xung điểm ảnh của DP trên SDM845 không có bản sửa nào kể từ 2019.

## Thứ tự làm

| Bước | Làm gì | Đọc ra |
|---|---|---|
| 0 | Bạn mở **Windows** với đúng hub, dây, màn này, 2 phút | Không có hình thì lỗi ở hub hay dây, dừng tại đây |
| 1 | Boot "Debian (DP Test)" một lần. `modetest -M msm -s <DP-1>:1920x1080 -v` | In ra số khung hình thật mỗi giây. **Khác 60 là xung sai** |
| 2 | Lặp bước 1 với 2560x1440, 1280x720, 640x480 | Tỉ lệ sai có giống nhau không |
| 3 | `do-dp.py` lúc màn đang bật: M, N, bộ chia, MVID, NVID, MSA | Thanh ghi có khớp điều đã đặt không |
| 4 | Xung sai: sửa bộ chia hoặc thứ tự bật ở `dispcc` và PHY | Một bản kernel |
| 5 | Xung đúng 60: nghi phía HDMI của bộ chuyển. Đọc `0x080`-`0x083`, `0x201`, `0x500`, `0x2002`-`0x200f`, `0x3050` | Bộ chuyển đang đòi gì |
| 6 | Chưa ra: thử thứ tự bật đường truyền như 6.16, rồi tắt downspread, rồi 8 bpc cố định | Mỗi lần một thay đổi |

## Phải biết trước

- **Bước 5 cần kernel mới.** Kernel thử hiện tại tắt `CONFIG_DRM_DISPLAY_DP_AUX_CHARDEV`, nên từ Debian không đọc được các ô
  DPCD đó. Nên bật tùy chọn này ngay trong bản kernel kế tiếp, dù bước 4 ra sao.
- `do-dp.py` (trên PC, `w737-vp9-test/dp`) chỉ đọc, **chưa chạy thử trên máy.** Nó tự dừng khi màn ngoài đang tắt, vì đọc thanh ghi
  lúc mất xung có thể treo máy.
- Không đọc `dri/*/DP-1/msm_dp_test_*`: làm kernel lỗi.
- Cần bạn đồng ý trước khi boot, vì đã hết số lần thử DP được duyệt.
- Dừng nếu quá 60 phút hoặc màn trong bị ảnh hưởng.
