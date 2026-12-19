#!/usr/bin/env bash
# check-config.sh - Gate check verifying mandatory W737 & Android 16 Kconfig options
# survived merge_config.sh + olddefconfig without silent downgrades.
#
# Usage: bash tools/kernel/check-config.sh <PATH_TO_.config>

set -euo pipefail
export LC_ALL=C

CFG="${1:-}"
if [ -z "$CFG" ] || [ ! -f "$CFG" ]; then
	printf 'check-config: ERROR: usage: %s <PATH_TO_.config>\n' "$0" >&2
	exit 2
fi

FAIL=0

req_val() {
	local sym="$1" want="$2"
	if ! grep -qx "${sym}=${want}" "$CFG"; then
		local got
		got="$(grep -E "^(# )?${sym}[= ]" "$CFG" | head -n 1 || true)"
		printf 'check-config: FAIL: expected %s=%s (got: %s)\n' "$sym" "$want" "${got:-<absent>}" >&2
		FAIL=1
	fi
}

req_unset() {
	local sym="$1"
	if grep -qE "^${sym}=(y|m)" "$CFG"; then
		local got
		got="$(grep -E "^${sym}=" "$CFG" | head -n 1 || true)"
		printf 'check-config: FAIL: %s must be disabled (got: %s)\n' "$sym" "$got" >&2
		FAIL=1
	fi
}

# --- Hard-disabled invariants ---
req_unset CONFIG_CRYPTO_DEV_QCE
req_unset CONFIG_QCOM_IPA
req_unset CONFIG_TYPEC_MUX_PTN36502
req_unset CONFIG_EFI_ZBOOT
req_unset CONFIG_DRM_SIMPLEDRM
req_unset CONFIG_ARM64_16K_PAGES
req_unset CONFIG_DMABUF_HEAPS_CMA

# --- Mandatory built-in (=y) hardware & Android 16 invariants ---
for sym in \
	CONFIG_ARCH_QCOM \
	CONFIG_ARM64_4K_PAGES \
	CONFIG_COMPAT \
	CONFIG_EFI \
	CONFIG_EFI_STUB \
	CONFIG_DRM \
	CONFIG_FB_EFI \
	CONFIG_FRAMEBUFFER_CONSOLE \
	CONFIG_I2C_QCOM_GENI \
	CONFIG_SCSI_UFSHCD \
	CONFIG_SCSI_UFSHCD_PLATFORM \
	CONFIG_SCSI_UFS_QCOM \
	CONFIG_PHY_QCOM_QMP \
	CONFIG_PHY_QCOM_QMP_UFS \
	CONFIG_PSTORE \
	CONFIG_PSTORE_RAM \
	CONFIG_PSTORE_CONSOLE \
	CONFIG_PSTORE_PMSG \
	CONFIG_RTC_DRV_PM8XXX \
	CONFIG_QRTR \
	CONFIG_QRTR_SMD \
	CONFIG_QCOM_PD_MAPPER \
	CONFIG_KEYBOARD_GPIO \
	CONFIG_INPUT_PM8941_PWRKEY \
	CONFIG_I2C_HID_OF \
	CONFIG_HID_MULTITOUCH \
	CONFIG_HID_WACOM \
	CONFIG_ANDROID_BINDER_IPC \
	CONFIG_ANDROID_BINDERFS \
	CONFIG_PSI \
	CONFIG_DMABUF_HEAPS \
	CONFIG_DMABUF_HEAPS_SYSTEM \
	CONFIG_SYNC_FILE \
	CONFIG_VIRTIO_BLK \
	CONFIG_SERIAL_AMBA_PL011_CONSOLE \
	CONFIG_EROFS_FS \
	CONFIG_EROFS_FS_ZIP \
	CONFIG_F2FS_FS \
	CONFIG_EXT4_FS \
	CONFIG_VFAT_FS \
	CONFIG_FS_ENCRYPTION \
	CONFIG_ZRAM \
	CONFIG_ZRAM_BACKEND_LZ4 \
	CONFIG_ZRAM_DEF_COMP_LZ4 \
	CONFIG_ZSMALLOC \
	CONFIG_SECURITY_SELINUX \
	CONFIG_USB_DWC3_QCOM \
	CONFIG_USB_GADGET \
	CONFIG_USB_CONFIGFS \
	CONFIG_USB_CONFIGFS_F_FS \
	CONFIG_TYPEC
do
	req_val "$sym" "y"
done

# --- Mandatory loadable modules (=m) ---
for sym in \
	CONFIG_DRM_MSM \
	CONFIG_DRM_TI_SN65DSI86 \
	CONFIG_DRM_PANEL_SIMPLE \
	CONFIG_DRM_PANEL_SAMSUNG_W737 \
	CONFIG_VIDEO_QCOM_VENUS \
	CONFIG_ATH10K_SNOC \
	CONFIG_BT_HCIUART \
	CONFIG_BT_QCA \
	CONFIG_SND_SOC_SDM845 \
	CONFIG_SND_SOC_WCD934X \
	CONFIG_SOUNDWIRE_QCOM \
	CONFIG_QCOM_Q6V5_PAS \
	CONFIG_QCOM_Q6V5_MSS \
	CONFIG_QCOM_FASTRPC \
	CONFIG_TYPEC_GB2_USBC \
	CONFIG_CHARGER_GB2 \
	CONFIG_BATTERY_SBS \
	CONFIG_VIDEO_QCOM_CAMSS \
	CONFIG_VIDEO_S5K4H5YC \
	CONFIG_VIDEO_S5K5E3YX \
	CONFIG_VIDEO_DW9807_VCM
do
	req_val "$sym" "m"
done

if [ "$FAIL" -ne 0 ]; then
	printf 'check-config: FAILED\n' >&2
	exit 1
fi

printf 'check-config: OK (all mandatory W737 & Android 16 Kconfig invariants verified)\n'
