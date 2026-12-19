# w737-native-android

Clean-slate **Native Bare-Metal Android (LineageOS-based, desktop multi-window experience)** booting directly via UEFI and standalone `grub-arm64-efi` (no shim, no Waydroid/LXC container) on the **Samsung Galaxy Book 2 (`SM-W737PZ`)**, while keeping Windows 11 untouched in dual-boot.

## Target Hardware (`SM-W737PZ`)
- **SoC:** Qualcomm Snapdragon 850 (`SDM850`, `qcom,sdm845` family) — 4x Kryo 385 Silver + 4x Kryo 385 Gold (`AArch64` + `AArch32 EL0`), Adreno 630 GPU, Venus V4L2 video codec, 4 GB RAM
- **Storage:** Samsung `KLUDG4U1EA-B0C1` 128 GB UFS 2.1 — **4096-byte logical & physical sectors** across all 6 LUNs (LUN 0 = main storage; LUNs 1..5 = XBL/cdt/TZ/UEFI_BS_NV/Modem EFS)
- **UEFI:** `P02AHF.005.190624.WY.1542` — requires PE64 header patching (`tools/pe/w737-pe-patch.py`) and permanent `efi=noruntime`
- **Display / Input:** 2160x1440 AMOLED via TI SN65DSI86 (`3-002c`, `w737_bl`), Synaptics I2C-HID touchscreen (`11-0020`), Wacom W9013 S Pen (`15-0009`)

See [docs/W737_HARDWARE_FACTS.md](docs/W737_HARDWARE_FACTS.md) and [docs/PHASE05_LIVE_REPORT.md](docs/PHASE05_LIVE_REPORT.md) for live-verified hardware facts.

## Architecture & Build Strategy
- **4-Phase Roadmap:**
  1. **Phase 0.5:** Live read-only hardware probe, offline GPT/LUN 1..5 backup, sanitized reference DTS, CI foundation, and PE header patcher verification.
  2. **Phase 1:** Standalone Linux `6.12.107` kernel integrating `gb2-hw_1.1.9+valadis6` + `GalaxyBook2-Linux@9e2d524` + 6 clean Git delta patches + kernel/DT internalization of userspace quirks, then rebase to `android16-6.12`.
  3. **Phase 2A (Treble Modular):** Device vendor/ramdisk/4K-sector images paired with SHA-256-verified ARM64 Android 16 QPR2 GSIs (Google Official GSI + LineageOS 23.2 GSI).
  4. **Phase 2B & Phase 3:** Optional self-hosted full `system.img` build, desktop UX polish, `Widevine L3`, SELinux `enforcing`, and `release-keys`.
- **Cloud-Build on GitHub Actions:**
  - `ubuntu-24.04-arm` (pinned) for native ARM64 kernel, DTB, initramfs, rescue USB, lint, and QEMU 4Kn testing.
  - `ubuntu-24.04` (`x86_64`, pinned) for Soong / Android NDK / `lpmake` packaging jobs.

## Zero-Proprietary-Blob Policy
This public repository **never** contains proprietary firmware blobs (`*.mbn`, `*.elf`, `*.tlv`, `*.bin`), vendor sensor libraries/registries, ACDB, Widevine, binary `*.dtb`, kernel `*.ko`, or raw device logs/backups.
- Device-specific Qualcomm firmware blobs are extracted **read-only** on the tablet from its existing Windows 11 DriverStore partition at install time and verified against SHA-256 checksums.
- External open-source archives are pinned by URL and SHA-256 in [sources.lock](sources.lock).
- Every commit and full Git history are gated by [tools/ci/check-no-blobs.sh](tools/ci/check-no-blobs.sh) in [.github/workflows/lint.yml](.github/workflows/lint.yml).

## Repository Layout
- `docs/` — Verified hardware facts, v1 postmortem, Phase 0.5 live report, and sanitized text reference DTS (`docs/reference/v1-running.dts`)
- `tools/pe/` — Mandatory ARM64 UEFI PE header patcher & checker (`w737-pe-patch.py`)
- `tools/ci/` — Runner preflight and blob/secret/LF scanner (`preflight.sh`, `check-no-blobs.sh`)
- `tools/phase05/` — Read-only hardware probe and GPT/LUN 1..5 backup scripts
- `tools/diag/` — PC-side remote SSH/ADB diagnostic orchestration (`out/diag/` is gitignored)
- `tests/` — Unit tests (`pytest` / `unittest`)
