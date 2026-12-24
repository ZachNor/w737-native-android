# Evaluate wpa_supplicant's own Android.mk outside the AOSP build system and print the source
# list and defines it derives from android.config, so neither has to be copied by hand.
#
# Usage: make -s -f wpa-supplicant-vars.mk WPA_DIR=<source tree> print-sources|print-cflags

.DEFAULT_GOAL := print-sources

my-dir = $(WPA_DIR)/wpa_supplicant
CLEAR_VARS := /dev/null
BUILD_EXECUTABLE := /dev/null
BUILD_SHARED_LIBRARY := /dev/null
BUILD_STATIC_LIBRARY := /dev/null
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
PLATFORM_VERSION := 16
# android.config leaves this off, but AOSP's Android.bp enables it and the AIDL control
# interface calls the NAN USD functions unconditionally.
CONFIG_NAN_USD := y

include $(WPA_DIR)/wpa_supplicant/Android.mk

.PHONY: print-sources print-cflags
print-sources:
	$(info $(sort $(OBJS)))
	@:
# -Werror is dropped: this is third-party code built with a newer compiler than upstream uses.
print-cflags:
	$(info $(filter-out -Werror,$(L_CFLAGS)))
	@:
