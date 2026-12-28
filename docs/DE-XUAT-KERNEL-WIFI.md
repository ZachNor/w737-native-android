# Đề xuất sửa kernel: Wi-Fi "điếc chiều phát"

Chưa làm. Bản vendor đang cài chưa tự chữa được (mã ở 5863308 chưa đạt); đây là cách sửa tận gốc.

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
