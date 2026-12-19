# W737 Hardware Facts (Samsung Galaxy Book2 SM-W737PZ, sdm850-samsung-w737)

Source: cutefish-w737-builder @ 714f40b. Tags: [C] = CONFIRMED IN V1 (seen in live device logs), [I] = INFERRED / NEEDS LIVE CHECK (code or package only).

## 1. Platform
- SoC Snapdragon 850 (SDM850, sdm845 family), Adreno 630, Venus video, 4 GB RAM (~3.5 GiB usable) [C]
- UFS Samsung KLUDG4U1EA 128 GB, 4096-byte logical sectors [I]; UEFI P02AHF.005, boot menu F10 [I]
- Panel 2160x1440 AMOLED via TI SN65DSI86 eDP bridge (i2c 3-002c), backlight `w737_bl` [C]

## 2. Boot chain
- grub-mkstandalone arm64-efi, no shim -> `\EFI\BOOT\BOOTAA64.EFI`; kernel/initrd/DTB in `ESP:/w737-boot/` [C]
- Kernel: Debian 13 linux-image-arm64 6.12 [C]; optional rebuild `6.12.*-w737-dmabuf` (DMABUF_HEAPS=y, _SYSTEM=y, _CMA=y, PSI=y; checks BINDER, VIDEO_QCOM_VENUS) from .github/workflows/build-w737-kernel-dmabuf.yml [I: which one runs]
- DTBs: `w737-hotplug.dtb` (default), `w737-stock119.dtb` (safe), `w737-safe.dtb`, mainline `qcom/sdm850-samsung-w737.dtb` (reference) [C]
- cmdline (default, verbatim):
  `root=UUID=<root> rw rootwait nokaslr efi=noruntime clk_ignore_unused pd_ignore_unused regulator_ignore_unused module_blacklist=ipa,qcrypto mem_sleep_default=s2idle gb2entry=display systemd.mask=gb2-touch-power.service quiet loglevel=0 systemd.show_status=false vt.global_cursor_default=0 console=tty0`
  Safe: same core + `module_blacklist=ipa,qcrypto,gb2_usbc usbcore.autosuspend=-1 loglevel=7 ignore_loglevel systemd.debug-shell=1 gb2kmsg` with stock119 DTB.
- PE patch (mandatory, else UEFI hard power-off) - `w737-patch-vmlinuz-pe`, build-android-image.sh:1245-1289. Input must start `MZ` (gzip Image.gz decompressed first: w737-kernel-dmabuf.sh:169-180). `pe = u32 @0x3C`; require `"PE\0\0"` @pe, Machine u16 @pe+4 == 0xAA64, OptMagic u16 @pe+24 == 0x020B. Then:
  - u32 @pe+88 (CheckSum) = 0
  - u16 @pe+94 (DllCharacteristics) = 0  (clears ALL flags incl. NX_COMPAT 0x0100)
  - if u32 @pe+132 (NumberOfRvaAndSizes) > 4: u32,u32 @pe+168 (DataDirectory[4] Certificate VA,Size) = 0,0 (cert bytes not truncated)

## 3. UFS layout (w737-install-to-ufs, build-android-image.sh:2246-2477)
- p1 = Windows ESP (FAT32): holds chainloader `\EFI\w737android\BOOTAA64.EFI`, added via `bcdedit /copy {bootmgr}` + `{fwbootmgr} displayorder /addfirst` [C]
- Windows partitions untouched; user shrinks NTFS, largest free gap (>=20 GiB, 1 MiB aligned) gets:
  - `W737A_EFI` 512 MiB FAT32 (ef00), marker `/w737-android-ufs.marker`, `EFI/BOOT/grub.cfg`, `w737-boot/`, `W737_FIRMWARE/`
  - `W737_ANDROID` ext4 (8300), rest of gap
- GRUB menu: 0 Android (hotplug DTB), 1 Safe, 2 Windows (`chainloader /EFI/Microsoft/Boot/bootmgfw.efi`); one-shot `grubenv next_entry` [C]
- USB-boot images require Backup GPT relocated to disk end (copy-w737-firmware.ps1:84-96) [C]

## 4. Firmware (w737-firmware-sync, build-android-image.sh:940-1150)
Source: Windows `C:\Windows\System32\DriverStore\FileRepository\**` (NTFS mounted ro), staged in `ESP:/W737_FIRMWARE/`. All 11 -> `/lib/firmware/qcom/sdm850/samsung/w737/<same name>` [C]:
| Blob | Extra copy / role |
|---|---|
| qcadsp850.mbn | ADSP (audio) |
| qccdsp850.mbn | CDSP |
| qcdsp1v2850.mbn | modem DSP part [I] |
| qcdsp2850.mbn | modem DSP part [I] |
| qcdsp2850_nm.mbn | modem DSP no-modem variant [I] |
| qcslpi850.mbn | SLPI (sensors) |
| qcvss850.mbn | Venus video [I] |
| qcwdsp850.mbn | WLAN DSP [I] |
| wlanmdsp.mbn | also -> /lib/firmware/ath10k/WCN3990/hw1.0/wlanmdsp.mbn |
| ipa_fws.elf | IPA (ipa module blacklisted) |
| qcdxkmsuc850.mbn | also -> /lib/firmware/qcom/sdm845/a630_zap.mbn |
- a630_sqe.fw / a630_gmu.bin, ath10k board-2.bin, venus base fw: from Debian linux-firmware [I]

## 5. Devices
- GPU: freedreno FD630, Mesa 26.0.4 (Waydroid SurfaceFlinger) [C]
- Video: Venus V4L2 M2M /dev/video12 dec, /dev/video13 enc; clk 19.2 MHz idle -> 404 MHz under load after OPP patch [C]
- Wi-Fi: WCN3990 `ath10k_snoc`, phy0/wlan0; observed 2.4 GHz 11n, max 144 Mbps [C]
- Bluetooth: WCN3990 via `hci_uart`/`btqca` on UART `898000.serial` (power/control must be `on`); dual-mode, LE Audio UUIDs exposed [C]
- Audio: WCD934x codec + q6 ADSP, speaker works [C]; ALSA UCM2 `sdm845/SAMSUNGELECTRONICSCO.LTD.-GalaxyBook2-2.1-SM_W737YZSBTEL.conf` symlinked for PZ card name [I]
- Touch: `sec_ts`-type MT panel [I]; S Pen: Wacom W9013 (pressure, eraser) [I]; cover touchpad `hid-over-i2c 06CB:5810` [I]
- Keys: `pm8941_pwrkey`, `pm8941_resin` (vol-), `gb2-volup`, `Book2 Headset Jack`, `w737-tablet-switch` [I]
- Sensors: accel via SLPI SSC, QRTR service 400 (no IIO) [C: auto-rotate worked]; no ALS exposed [I]
- Cameras: rear s5k4h5yc + dw9807 VCM on a shared power rail (open VCM after first frame) [I]; front sensor unknown [I]
- Fingerprint Egis ET510 (needs QSEE; removed in V1) [I]
- USB-C x2 (node names in gb2-hw DTB): Samsung S2MM005 PD @0x33 (i2c@880000 port1, i2c@a90000 port0), NXP PTN36502 redriver @0x1a, QMP phy@88e8000; charger@9, battery@b [I]

## 6. Kernel-side sources to port (NOT in this repo)
- C sources come from `gb2-hw_1.1.9+valadis6_arm64` .deb (sha256 63eaec29...25b66, URL in build-android-image.sh:23-24) -> `/usr/src/gb2-{display,power,venus}-1.0/`, plus Valadis2701/GalaxyBook2-Linux @9e2d524 `dkms/gb2-power-1.0/{usbc/gb2_usbc.c,charger/gb2-charger.c}`.
- In-repo patchers (apply on top):
  - gb2-power usbc: USBCPATCH build-android-image.sh:296 (port1 consumer release before provider_switch, -EPROBE_DEFER for typec switch/mux, probe log); USBCPAST w737-system-boost.sh:291 (GB2_POLL_MS=100, pd_retry>=5)
  - gb2-power charger: scripts/patch-gb2-charger.py (SDI gauge 0/0 -> charger defaults)
  - gb2-display: PATCH24BPP w737-display-24bpp.sh:81 (`sn65/ti-sn65dsi86.c` bpc==0 -> 24 bpp)
  - gb2-venus: PATCHVENUSLIVE w737-native-hal.sh:3241 / PATCHVENUS60 w737-waydroid-a16.sh:436 (`vdec.c` default 60 fps; `pm_helpers.c` vpp_freq floor 533 MHz if >489600 MB/s, 380 MHz if >244800; decoder BW mbs*=2)
- DTS: no .dts in repo. Generated from gb2-hw `/usr/lib/gb2-hw/dtbs/w737.dtb` via dtc: VBUSINJ build-android-image.sh:412 (stock119 = add `regulator-boot-on` to regulator-vbus-port1); DTSPATCH build-android-image.sh:431-893 (= w737-enable-usbc-hotplug.sh:55-528): usb-c-connector + vbus regulators for both S2MM005, PTN36502 endpoint, QMP phy port@0, battery/charger, dwc3 nodes.
- SLPI accel protocol (w737-autorotate.sh:11-265 probe, :293-301 consts): AF_QIPCRTR=42 DGRAM, service 400 (node/port from `qrtr-lookup`). QMI req = `<B flags=0 H txn H msg=0x0020 H len>` + TLV 0x01 `<H pblen>`+protobuf + TLV 0x10 `<u8 1>`; indications flags=0x04, msg 0x21/0x22, payload in TLV 0x02. Protobuf req: f1{f1 fixed64 suid_low, f2 suid_high}, f2 fixed32 msg_id, f3{f1=1,f2=0}, f4{f2 inner, f3=0}. Lookup SUID 0xABAB..AB/0xABAB..AB, msg 512 with inner `f1="accel", f3=1`; resp 768; enable msg 513 inner f1 float Hz (5.0); data msg 1025 (m/s^2); disable 10.

## 7. Quirks
- UFS: `1d84000.ufshc` needs `power/control=on`, `clkgate_enable=0` (udev + initramfs) else silent corruption [I: gb2-hw policy, not reproduced]
- Suspend/s2idle: Adreno GMU hangs on resume -> lid = lock only [I: per gb2-hw notes]
- `efi=noruntime` always set => no EFI runtime services, no rtc-efi, no EFI var writes [C]
- RTC: "SDM850 firmware blocks Linux RTC writes" = UNVERIFIED hypothesis. Fact: host booted with efi=noruntime + LocalRTC=yes, clock drifted (apt `Not live until`) [C]
- No TEE/keybox: Widevine L3 only [C]; stock Venus OPP too low for 1440p60 [C]; v4l2_codec2 adaptive-playback DRC -> EBUSY [C]
- `ipa`, `qcrypto` must be blacklisted [I: reason]

## 8. Live check (read-only one-liner)
```
sudo sh -c 'uname -a; cat /proc/cmdline; tr -d "\0" </proc/device-tree/model; echo; lsblk -o NAME,SIZE,LOG-SEC,FSTYPE,PARTLABEL,MODEL; timedatectl; hwclock -r --verbose 2>&1 | tail -n 4; ls /sys/class/rtc; cat /sys/class/rtc/rtc*/name; dmesg | grep -iE "rtc|efi:|ufshcd|ath10k|venus|adreno|a6xx|remoteproc|q6v5" | tail -n 40; ls -l /lib/firmware/qcom/sdm850/samsung/w737 /lib/firmware/ath10k/WCN3990/hw1.0 /lib/firmware/qcom/sdm845; grep -H . /sys/class/remoteproc/*/name /sys/class/remoteproc/*/state; qrtr-lookup; grep "^N:" /proc/bus/input/devices; aplay -l'
```
