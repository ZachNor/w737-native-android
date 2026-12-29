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

## Rời mạng treo 3 giây: đã sửa 29/12 (kernel 14d64d9)
- 0224: Tomas Paukrt, v3 1/5 ngày 23/12/2026. Chính Michael Auer đề nghị dùng bản này thay bản 1/2 của mình.
  https://lists.infradead.org/pipermail/ath10k/2026-December/017703.html
- 0225: Michael Auer, 2/2 ngày 10/12/2026, chưa có bản mới hơn. https://lkml.iu.edu/2612.1/08621.html
- Đo trên máy này (WLAN.HL.2.1-02690): rời mạng 3,2 giây còn 0,26 giây, `-110` 27 lần còn 0, bài kẹt vẫn 0 trên 10.
- Modem ngủ 184 trên 194 giây khi đang nối mạng. Khi không có mạng quen: chưa đo.

## WPA3: bit `mfp-support` trong `firmware-5.bin` (không đổi kernel)
- Danh sách thư: chạy tốt trên HL.2.0 (3 bản), HL.2.2.3 và HL.3.2; không ai báo lỗi. HL.2.1 chưa ai thử trước máy này.
- Trên máy này: firmware nhận, không sập; WPA2 giữ nguyên tốc độ, kẹt 0 trên 10, ngủ thức đạt; mạng lẫn lộn vẫn chọn WPA2.
- Bật, tắt trên Debian: `wpa3-fw.sh bat|tat|xem`. File gốc nằm cạnh bên, tên `firmware-5.bin.goc`.
- **Đạt, đang bật (29/12, 14:15-14:20):** nối hai lần vào điểm phát WPA3-Personal của điện thoại: `KEY_MGMT SAE`, `MFP: yes`, 866 Mbit/s, firmware không sập.
  Chưa đo tốc độ thật trên WPA3. File đang dùng trùng mã MD5 với file tác giả công bố (`7218bcce...`).
