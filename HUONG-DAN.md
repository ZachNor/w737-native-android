# Hướng dẫn dùng tablet W737

Viết để bạn tự lo được một mình. Mỗi mục làm từ trên xuống, xong bước nào ổn thì dừng.

## 1. Bật máy
- Bấm nguồn là vào thẳng Android.
- Tắt hoặc khởi động lại ngay trong phút đầu cũng không sao, lần sau vẫn vào Android.
- Menu lúc khởi động chỉ bàn phím rời dùng được. Cứ để máy tự chọn.

## 2. Máy lỡ vào Debian
Hay gặp khi Android bị cắt ngang lúc đang khởi động (hết pin, giữ nút nguồn).
1. **Để yên 3 phút, đừng bấm gì.** Máy tự khởi động lại vào Android. Không cần mạng, không cần bàn phím.
2. Chưa về: bấm nút nguồn cho tắt, bật lại, rồi để yên 3 phút nữa.
3. Máy chỉ tự về **tối đa 2 lần liền**. Quá hai lần nghĩa là Android không lên nổi: sang mục 5.
4. Muốn về ngay: cắm bàn phím rời hoặc SSH từ điện thoại, đăng nhập, gõ `sudo w737-boot android`.

Máy **không** tự về nếu bạn đã chọn Debian bằng ô cài đặt nhanh, có bàn phím rời, hoặc có người đang nối SSH.

## 3. Chuyển hệ điều hành
Vuốt cài đặt nhanh, bấm ô **Windows** hoặc **Debian**, rồi **Restart**.
- Từ Windows: Restart là về Android.
- Từ Debian: `sudo w737-boot android`.

## 4. Wi-Fi ở trường không vào được
Ngày 28/12 lỗi nằm ở phần sóng, không phải mật khẩu. Khởi động lại máy là vào được.
1. Tắt Wi-Fi 5 giây rồi bật lại, thử lại một lần.
2. Chưa được: **khởi động lại tablet**, để màn sáng, chờ 1 phút.
3. Chưa được: vào mạng đó, chọn **Forget**, nhập lại mật khẩu.
4. Vẫn chưa được: phát hotspot từ điện thoại bằng **dữ liệu di động**, băng tần **2,4 GHz**, để điện thoại sát tablet.

Máy tự ghi lại mỗi lần bị từ chối, bạn không phải làm gì. Khi về nhà, chép ra PC:

`adb pull /mnt/vendor/bootlogs/wifi`

Trong thư mục đó, mỗi file `fail-...txt` là một lần hỏng: lý do, kênh, kiểu bảo mật và các mạng xung quanh. Có tên mạng nhưng không có mật khẩu.
Đừng đăng lên chỗ công khai.

## 5. Android hỏng, phải khôi phục
Cần laptop ở nhà, cùng Wi-Fi. Dữ liệu của bạn giữ nguyên.
1. Bấm đúp **KHOI-PHUC-TABLET** trên màn hình laptop. Nó nạp lại bản Android ổn gần nhất.
2. Báo KHÔNG THẤY TABLET: giữ nút nguồn 15 giây cho tắt hẳn, bật lại, chờ 1 phút, bấm đúp lần nữa. Nên bấm trong vòng 3 phút, trước khi
   Debian tự về Android.
3. Không có laptop: vẫn dùng được Windows trên tablet. Vào Debian rồi `sudo w737-boot windows`.

## 6. Pin
- Bật ô **Deep sleep** trong cài đặt nhanh. Máy ngủ sâu 10 phút sau khi tắt màn, chỉ khi không cắm sạc.
- Màn sáng tốn khoảng 9-12 % mỗi giờ. Tắt màn mà không ngủ tốn khoảng 5 % mỗi giờ.
- Sạc dừng ở 96 % là bình thường.
- Tắt màn khi không dùng là cách tiết kiệm nhiều nhất.

## 7. Bật lại ADB qua Wi-Fi
Settings, About tablet, bấm **Build number** 7 lần, rồi System, Developer options, bật **USB debugging**.
Ra ngoài thì nên tắt. Bật cũng chỉ laptop này nối được, máy lạ phải được bạn đồng ý trên màn hình.

## 8. Mic tai nghe Bluetooth (đang tắt)
Từ laptop, khi `adb` đã nối: `adb shell setprop persist.vendor.w737.bt_call 1`, rồi khởi động lại tablet. Tắt: đặt lại `0`, khởi động lại.
