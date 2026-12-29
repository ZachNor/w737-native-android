# GPU ghép hình suốt: nguyên nhân, bản vá, vì sao không giữ (29/12/2026)

- **Nguyên nhân (đọc nguồn 3fc5c3d4bd và đo trên máy):** thanh trạng thái có dataspace `UNKNOWN`, các lớp khác `V0_SRGB`.
  drm_hwcomposer coi `kDefault`, BT.601, BT.709 là khác nhau, nên dồn cả khung sang GPU (`kNoPerPlaneColorspaceSupport`).
  Thêm nữa, `LayerData::colorspace` không có giá trị đầu.
- **Bản vá:** `docs/drm-hwcomposer-same-gamut.patch`, gộp hai bản upstream `80ba29b7` và `9618ba58`. Áp sau bản chống nháy. Đã build và chạy ở 9e722bd.
- **Kết quả:** khung GPU ghép 100 % còn 0 %, mọi lớp thành `DEVICE`, hệ số chống nháy trên CRTC vẫn đúng.
- **Dòng pin, độ sáng 128, hai lần đo trước và hai lần sau (mA):** đứng yên 458, 466 và 506, 477; vuốt 528, 524 và 530, 515;
  cuộn 450, 468 và 479, 483; video 706, 717 và 704, 693. Lần sau đo sớm hơn sau khi khởi động, nên số đứng yên và cuộn có thể hơi cao.
- **Quyết định của người dùng:** bỏ hẳn, vì pin không giảm rõ (video khoảng 2 %, đứng yên không giảm).
- **Chưa kiểm:** Night Light, xoay màn, PiP, camera, chuyển qua lại giữa GPU và DPU ở mức sáng thấp nhất.
