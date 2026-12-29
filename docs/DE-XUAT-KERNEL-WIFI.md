# Đề xuất sửa kernel: Wi-Fi "điếc chiều phát"

29/12: tìm ra gốc và đưa bản vá 0222, 0223 vào kernel (xem cuối file). Script tự chữa đã gỡ.

- **Hiện tượng:** quét vẫn thấy mạng, nhưng khung xác thực gửi đi không có trả lời và firmware không báo đã phát (3 lần, khoảng 3 giây).
  Hỏng với mọi mạng cho tới khi `wlan0` hạ xuống rồi lên lại.
- **Lúc bắt đầu:** máy rời một mạng đúng lúc lượt quét đang chạy. Nhật ký có "Scan aborted" và `failed to install key ... -110` cùng lúc.
- **Hướng sửa, thử lần lượt trong ath10k:**
  1. Trước khi gỡ khóa và rời mạng, chờ lượt quét kết thúc hẳn (`scan.completed`), không chỉ gửi lệnh hủy.
  2. Tìm vì sao gỡ khóa luôn hết hạn 3 giây trên WCN3990. Nếu firmware không trả lời lệnh này thì đừng chờ.
  3. Khi 3 khung quản lý liền không có báo cáo đã phát, tự gọi khởi động lại firmware (`ath10k_core_start_recovery`).
- **Cách tái hiện (29/12, 6 trên 7 lần):** nối vào một điểm phát vừa bị tắt. Xác thực không có trả lời, sau đó mạng nhà cũng không trả lời.
  Chỉ nối trong lúc đang quét, điểm phát vẫn bật: 0 trên 17 lần. Vậy nên xem kỹ đường xác thực tới điểm phát đã mất trước.
- **Cần:** một bản kernel riêng, người dùng duyệt.

## Gốc lỗi và bản vá (Shunsuke Nagashima, v2 ngày 09/12/2026)
- Lần nối hỏng trước khi vdev lên: ath10k gửi STOP nhưng không gửi DOWN, firmware WCN3990 giữ luôn khung xác thực của các lần nối sau.
- 0222 (v2 1/2): không gửi DOWN khi vdev chưa lên. 0223 (v2 2/2): gửi DOWN sau STOP. Mã giống hệt v2, chỉ đổi ngữ cảnh cho 6.12.107.
- Phản hồi tới 12/12: Michael Auer thử tốt trên OnePlus 6 (cũng SDM845). Chưa thấy ai chê, cũng chưa thấy được nhận vào ath-next.
- Nguồn: https://lkml.iu.edu/2612.1/03795.html

## Đề xuất riêng, CHƯA làm
- **WPA3 (PMF):** bản v1 1/3 "set the PMF peer flag on WCN3990" đã bị tác giả rút. Cách thay thế là bật bit `mfp-support` trong `firmware-5.bin`.
  Thiếu nó, mạng WPA3 5 GHz chậm khoảng 10 lần theo tác giả. Cần đo trên một điểm phát WPA3 trước.
- **Rời mạng treo 3 giây và tốn pin khi ngủ:** Michael Auer, 10/12/2026, "WCN3990 station disconnect fixes" (https://lkml.iu.edu/2612.1/08619.html).
  Máy này cũng có lỗi 3 giây (`failed to install key ... -110`). Sau khi rời mạng, OnePlus 6 tốn 100-270 mA lúc ngủ thay vì 20 mA. Đặt lên trên v2.
