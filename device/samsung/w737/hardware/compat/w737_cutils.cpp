// SPDX-License-Identifier: Apache-2.0
// Minimal Android libcutils runtime shim for /vendor/lib[64]/libcutils.so
// Supplies property_get*, native_handle_*, and atrace_* symbols needed by
// Mesa 25.3.6 (freedreno/turnip) and drm_hwcomposer HWC3 with ONLY libc.so.

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <unistd.h>

extern "C" {

typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[0];
} native_handle_t;

static constexpr int kMaxFds = 1024;
static constexpr int kMaxInts = 1024;

__attribute__((visibility("default")))
uint64_t atrace_enabled_tags = 0;

__attribute__((visibility("default")))
int atrace_is_ready = 1;

__attribute__((visibility("default")))
int property_get(const char* key, char* value, const char* default_value) {
    if (!value) {
        return 0;
    }
    int len = 0;
    if (key && key[0] != '\0') {
        len = __system_property_get(key, value);
    } else {
        value[0] = '\0';
    }
    if (len > 0) {
        return len;
    }
    if (default_value) {
        size_t dlen = strlen(default_value);
        if (dlen >= PROP_VALUE_MAX) {
            dlen = PROP_VALUE_MAX - 1;
        }
        memcpy(value, default_value, dlen);
        value[dlen] = '\0';
        return static_cast<int>(dlen);
    }
    value[0] = '\0';
    return 0;
}

__attribute__((visibility("default")))
int8_t property_get_bool(const char* key, int8_t default_value) {
    char buf[PROP_VALUE_MAX]{};
    const int len = property_get(key, buf, nullptr);
    if (len == 1) {
        if (buf[0] == '0' || buf[0] == 'n') return 0;
        if (buf[0] == '1' || buf[0] == 'y') return 1;
    } else if (len > 1) {
        if (strcmp(buf, "no") == 0 || strcmp(buf, "false") == 0 || strcmp(buf, "off") == 0) {
            return 0;
        }
        if (strcmp(buf, "yes") == 0 || strcmp(buf, "true") == 0 || strcmp(buf, "on") == 0) {
            return 1;
        }
    }
    return default_value;
}

__attribute__((visibility("default")))
int32_t property_get_int32(const char* key, int32_t default_value) {
    char buf[PROP_VALUE_MAX]{};
    if (property_get(key, buf, nullptr) <= 0) {
        return default_value;
    }
    errno = 0;
    char* end = nullptr;
    const long v = strtol(buf, &end, 0);
    if (errno != 0 || end == buf || *end != '\0' || v < INT32_MIN || v > INT32_MAX) {
        return default_value;
    }
    return static_cast<int32_t>(v);
}

__attribute__((visibility("default")))
int64_t property_get_int64(const char* key, int64_t default_value) {
    char buf[PROP_VALUE_MAX]{};
    if (property_get(key, buf, nullptr) <= 0) {
        return default_value;
    }
    errno = 0;
    char* end = nullptr;
    const long long v = strtoll(buf, &end, 0);
    if (errno != 0 || end == buf || *end != '\0') {
        return default_value;
    }
    return static_cast<int64_t>(v);
}

__attribute__((visibility("default")))
native_handle_t* native_handle_create(int numFds, int numInts) {
    if (numFds < 0 || numInts < 0 || numFds > kMaxFds || numInts > kMaxInts) {
        errno = EINVAL;
        return nullptr;
    }
    const size_t sz = sizeof(native_handle_t) + sizeof(int) * (static_cast<size_t>(numFds) + static_cast<size_t>(numInts));
    auto* h = static_cast<native_handle_t*>(malloc(sz));
    if (h) {
        h->version = static_cast<int>(sizeof(native_handle_t));
        h->numFds = numFds;
        h->numInts = numInts;
        memset(h->data, 0, sizeof(int) * (static_cast<size_t>(numFds) + static_cast<size_t>(numInts)));
    }
    return h;
}

__attribute__((visibility("default")))
int native_handle_close(const native_handle_t* h) {
    if (!h || h->version != static_cast<int>(sizeof(native_handle_t))) {
        return -EINVAL;
    }
    for (int i = 0; i < h->numFds; ++i) {
        if (h->data[i] >= 0) {
            close(h->data[i]);
        }
    }
    return 0;
}

__attribute__((visibility("default")))
int native_handle_delete(native_handle_t* h) {
    if (!h) {
        return 0;
    }
    if (h->version != static_cast<int>(sizeof(native_handle_t))) {
        return -EINVAL;
    }
    free(h);
    return 0;
}

__attribute__((visibility("default")))
native_handle_t* native_handle_clone(const native_handle_t* handle) {
    if (!handle || handle->version != static_cast<int>(sizeof(native_handle_t))) {
        return nullptr;
    }
    native_handle_t* clone = native_handle_create(handle->numFds, handle->numInts);
    if (!clone) {
        return nullptr;
    }
    for (int i = 0; i < handle->numFds; ++i) {
        clone->data[i] = -1;
    }
    for (int i = 0; i < handle->numFds; ++i) {
        if (handle->data[i] >= 0) {
            clone->data[i] = fcntl(handle->data[i], F_DUPFD_CLOEXEC, 0);
            if (clone->data[i] < 0) {
                native_handle_close(clone);
                native_handle_delete(clone);
                return nullptr;
            }
        }
    }
    if (handle->numInts > 0) {
        memcpy(&clone->data[handle->numFds], &handle->data[handle->numFds],
               sizeof(int) * static_cast<size_t>(handle->numInts));
    }
    return clone;
}

__attribute__((visibility("default")))
void atrace_init(void) {
    atrace_enabled_tags = 0;
    atrace_is_ready = 1;
}

__attribute__((visibility("default")))
void atrace_setup(void) {
    atrace_init();
}

__attribute__((visibility("default")))
uint64_t atrace_get_enabled_tags(void) {
    return 0;
}

__attribute__((visibility("default")))
void atrace_set_tracing_enabled(bool /*enabled*/) {}

__attribute__((visibility("default")))
void atrace_begin_body(const char* /*name*/) {}

__attribute__((visibility("default")))
void atrace_end_body(void) {}

__attribute__((visibility("default")))
void atrace_instant_body(const char* /*name*/) {}

__attribute__((visibility("default")))
void atrace_int_body(const char* /*name*/, int32_t /*value*/) {}

}  // extern "C"
