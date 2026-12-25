# Chọn và nạp một deployment candidate

Một commit có đúng một `vendor.img`, do workflow **Phase 2A Vendor Image** tạo khi push. Ảnh chỉ được đề xuất nạp khi run đó có artifact `w737-deployment-candidate-<commit>`. Candidate chứng thực `vendor.img`, **không** chứng thực rằng ảnh chạy được trên máy: xem `scope` và `limits` trong file.

## 1. Kiểm candidate (mặc định, không đụng tablet)

```powershell
pwsh -File tools\install\install-phase2a-android.ps1 -Candidate <đường dẫn>\DEPLOYMENT-CANDIDATE.json
```

- Người vận hành phải chỉ định file. Công cụ không tìm run hay artifact mới nhất, và không dùng artifact khác khi artifact được chỉ định bị thiếu.
- Cần `gh auth login` và Python 3.14 trở lên (hoặc chương trình `zstd`). File được tải vào một thư mục mới dưới `out/install/`.
- Các kiểm tra, sai một mục là dừng:

| Nhóm | Nội dung |
|---|---|
| File candidate | `schema` 1, đúng các trường, branch `phase2a-alpha`, QEMU `PASS` trên đúng artifact và đúng ảnh |
| Run | Vendor Image và Lint: đúng repo, workflow, `push`, branch, commit, `success`; Lint phải là run mới nhất của commit |
| Ledger | Tag `ci/vendor-built/<commit>` ghi đúng run, artifact và hash |
| Artifact | Đúng một artifact vendor và một candidate cho commit; đúng run; ZIP SHA-256 |
| Nguồn gốc | File candidate trùng từng byte với bản CI đã công bố; `vendor-provenance.json` khớp |
| Ảnh | `SHA256SUMS` và SHA-256 của `vendor.img` sau giải nén |

**Không bấm "Re-run all jobs" trên một run Vendor Image đã có candidate, nhất là #77 (`7359b00`).** Guard từ chối build lại, nhưng run sẽ chuyển sang đỏ và sang attempt 2, và candidate đúng sẽ bị từ chối: chỉ attempt 1 được chấp nhận.

Vì vậy candidate sinh ra sau "Re-run failed jobs" (attempt 2 trở lên) cũng bị từ chối, dù pipeline vẫn tạo được: cần một commit mới. Run Lint thì được chạy lại.

Artifact trên GitHub hết hạn sau 30 ngày. Sau đó kiểm tra sẽ thất bại, kể cả khi còn bản lưu trên PC.

## 2. Ghi vào tablet (cần được duyệt riêng cho từng lần)

Tablet phải đang chạy Debian v1. Cần đủ cả bốn thứ: `-Apply`, SHA-256 đầy đủ, tên đích, và câu trả lời gõ tay.

```powershell
pwsh -File tools\install\install-phase2a-android.ps1 -Candidate <file> -Apply `
    -ConfirmVendorSha256 <sha256 của vendor.img> -ConfirmTarget W737_A16
```

`tools/install/stage-vendor-img.sh` chạy trên Debian:
1. Tìm LUN 0 theo HCTL `0:0:0:0` và phân vùng `W737_A16` theo label; chỉ chấp nhận đúng phân vùng 7.
2. Sao lưu `vendor.img` và `grubenv` vào `/root/w737-backup-pre-<commit>/`, kèm `SHA256SUMS`, và đối chiếu cả hai bản sao.
3. Giải nén sang file mới, kiểm SHA-256, rồi mới đổi tên thay file cũ; xóa cache và đọc lại. Lỗi trước khi đổi tên thì file mới bị xóa và ảnh cũ còn nguyên.

Nó không format, không ghi `/boot/efi`, không đặt GRUB one-shot và không reboot. Hai việc cuối là bước riêng.

**Quay lui:** chép `vendor.img` từ thư mục backup về `android/vendor.img` trên `W737_A16`, đối chiếu `SHA256SUMS`.

**Trạng thái:** phần ghi chưa từng chạy trên máy thật.

## 3. Bảo vệ tag ledger

`ci/vendor-claim/<commit>` và `ci/vendor-built/<commit>` do `github-actions[bot]` tạo qua `GITHUB_TOKEN` (`contents: write` chỉ ở hai job ledger). Repo có tag ruleset **30496274**, "Immutable vendor ledger tags (ci/vendor-*)":

| Thiết lập | Giá trị |
|---|---|
| Enforcement | Active |
| Bypass list | trống, kể cả owner |
| Target tags | `ci/vendor-*/**/*` |
| Rules | Restrict updates, Restrict deletions |

- Mẫu phải có phần sau dấu `/`: `*` không vượt qua `/`, nên `ci/vendor-*` một mình không phủ `ci/vendor-built/<commit>`.
- **Không** bật "Restrict creations": ledger chỉ tạo tag mới, nên không cần bypass cho workflow nào.
- Người quản trị repo vẫn có thể tắt chính ruleset. Vì vậy guard còn kiểm artifact và các run khác của commit.

Thiết lập lại bằng tay: Settings → Rules → Rulesets → New tag ruleset, điền theo bảng trên. Hoặc bằng `gh`:

```bash
gh api -X POST repos/ZachNor/w737-native-android/rulesets --input - <<'JSON'
{"name": "Immutable vendor ledger tags (ci/vendor-*)", "target": "tag", "enforcement": "active", "bypass_actors": [],
 "conditions": {"ref_name": {"include": ["refs/tags/ci/vendor-*/**/*"], "exclude": []}},
 "rules": [{"type": "deletion"}, {"type": "update"}]}
JSON
```

## 4. Giới hạn đã biết của ledger

Ngày 2026-12-25, `GITHUB_TOKEN` bị GitHub trả HTTP 403 khi tạo tag trên commit cũ `09f8cef`, sau khi commit mới hơn đã sửa file trong `.github/workflows/`. Lần chạy đầu, khi commit đó còn là đầu branch, thì tạo được. Tắt ruleset vẫn bị 403, nên ruleset không phải nguyên nhân. Nhiều khả năng là do token không có quyền với file workflow, nhưng GitHub không nói rõ.

Căn cứ: dữ liệu quyền trong tài liệu GitHub (`github/docs`, `server-to-server-permissions.json`) xếp `POST /repos/{owner}/{repo}/git/refs` vào cả `Contents: write` lẫn `Workflows: write`, và `GITHUB_TOKEN` không thể được cấp quyền `workflows`. Đây **vẫn là suy luận**: log chỉ có mã 403, không có response body.

`github-actions[bot]` tạo tag khi ruleset 30496274 đang bật thì chưa được chứng minh. Lần build thật kế tiếp sẽ tự kiểm chứng; nếu bị từ chối, pipeline dừng và không có candidate.

Hệ quả: **không push thay đổi workflow khi một Vendor Image đang chạy.** Nếu vẫn xảy ra, job ledger thất bại và không có candidate; phải push commit mới.
