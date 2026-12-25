# Evaluate the own Android.mk of wpa_supplicant or hostapd outside the AOSP build system and print the source
# list and defines it derives from android.config, so neither has to be copied by hand.
#
# Usage: make -s -f wpa-supplicant-vars.mk WPA_DIR=<source tree> [MODULE=hostapd] print-sources|print-cflags

.DEFAULT_GOAL := print-sources

MODULE ?= wpa_supplicant

my-dir = $(WPA_DIR)/$(MODULE)
CLEAR_VARS := /dev/null
BUILD_EXECUTABLE := /dev/null
BUILD_SHARED_LIBRARY := /dev/null
BUILD_STATIC_LIBRARY := /dev/null
PLATFORM_VERSION := 16
ifeq ($(MODULE),hostapd)
BOARD_HOSTAPD_DRIVER := NL80211
else
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
# android.config leaves this off, but AOSP's Android.bp enables it and the AIDL control
# interface calls the NAN USD functions unconditionally.
CONFIG_NAN_USD := y
endif

include $(WPA_DIR)/$(MODULE)/Android.mk

.PHONY: print-sources print-cflags
print-sources:
	$(info $(sort $(OBJS)))
	@:
# -Werror is dropped: this is third-party code built with a newer compiler than upstream uses.
print-cflags:
	$(info $(filter-out -Werror,$(L_CFLAGS)))
	@:
