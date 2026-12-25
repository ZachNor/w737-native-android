# Cross-compilation Makefile for W737 Native Android 16 Vendor Binaries
# Targets: aarch64 Android Bionic (NDK clang++) + optional arm32 gralloc companion

CXX64 ?= aarch64-linux-android36-clang++
CXX32 ?= armv7a-linux-androideabi36-clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Werror -fPIE
LDFLAGS_BIN ?= -pie -static-libstdc++
LDFLAGS_SO ?= -shared -fPIC -static-libstdc++
OUT_DIR ?= out

.PHONY: all clean

all: \
	$(OUT_DIR)/bin/hw/android.hardware.lights-service.w737 \
	$(OUT_DIR)/bin/hw/android.hardware.sensors-service.w737 \
	$(OUT_DIR)/bin/hw/w737-camera-vcm-ctl \
	$(OUT_DIR)/lib64/libminigbm_gralloc_w737_fix.so \
	$(OUT_DIR)/lib/libminigbm_gralloc_w737_fix.so

$(OUT_DIR)/bin/hw/android.hardware.lights-service.w737: light/w737_light_service.cpp
	@mkdir -p $(dir $@)
	$(CXX64) $(CXXFLAGS) $< -o $@ $(LDFLAGS_BIN)

$(OUT_DIR)/bin/hw/android.hardware.sensors-service.w737: sensors/w737_sensors_service.cpp sensors/w737_ssc_probe.h
	@mkdir -p $(dir $@)
	$(CXX64) $(CXXFLAGS) $< -o $@ $(LDFLAGS_BIN) -llog

$(OUT_DIR)/bin/hw/w737-camera-vcm-ctl: camera/w737_camera_vcm_ctl.cpp
	@mkdir -p $(dir $@)
	$(CXX64) $(CXXFLAGS) $< -o $@ $(LDFLAGS_BIN)

$(OUT_DIR)/lib64/libminigbm_gralloc_w737_fix.so: gralloc/w737_minigbm_fix.cpp
	@mkdir -p $(dir $@)
	$(CXX64) -std=c++17 -O2 -Wall -Wextra -Werror -fPIC $< -o $@ $(LDFLAGS_SO)

$(OUT_DIR)/lib/libminigbm_gralloc_w737_fix.so: gralloc/w737_minigbm_fix.cpp
	@mkdir -p $(dir $@)
	$(CXX32) -std=c++17 -O2 -Wall -Wextra -Werror -fPIC $< -o $@ $(LDFLAGS_SO)

clean:
	rm -rf $(OUT_DIR)
