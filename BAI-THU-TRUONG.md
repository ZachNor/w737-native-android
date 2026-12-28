# Bài thử Wi-Fi ở trường, 3 phút

Không gõ lệnh gì. Máy tự ghi lại. Làm lần lượt, mỗi bước chờ hết 20 giây rồi mới sang bước sau.

**Trước khi thử:** để màn sáng, đứng gần nơi có sóng mạnh. Tắt hotspot điện thoại.

## Phần A: mạng trường
1. Mở Cài đặt, Wi-Fi. **Tên mạng trường có hiện không?** Nhớ là có hay không, và mấy vạch.
2. Bấm vào, nhập mật khẩu. Chờ 20 giây. Nhớ đúng dòng chữ nó báo.
3. **Tắt Bluetooth**, bấm nối lại. Chờ 20 giây.
4. Tắt Wi-Fi 5 giây, bật lại, bấm nối lần cuối. Chờ 20 giây.

## Phần B: hotspot, chỉ khi A không được
5. Điện thoại **ngắt Wi-Fi trường**, bật hotspot bằng dữ liệu di động, băng tần **2,4 GHz**. Nối tablet vào.
6. Có mạng rồi thì cứ dùng bình thường.

## Bật Bluetooth lại, xong.

## Đọc giúp tôi
| Thấy gì | Nghĩa là |
|---|---|
| Bước 1 không hiện tên, điện thoại thì thấy | Kênh máy không quét được |
| Bước 2 hỏng, bước 3 được | Bluetooth làm nhiễu |
| Bước 3 hỏng, bước 4 được | Phần sóng bị kẹt, tắt bật là hết |
| Cả bốn đều hỏng, bước 5 được | Lỗi riêng với mạng trường, log sẽ nói rõ |

Về nhà mở laptop, nối tablet vào Wi-Fi nhà. Tự chép log: `adb pull /mnt/vendor/bootlogs/wifi`.
