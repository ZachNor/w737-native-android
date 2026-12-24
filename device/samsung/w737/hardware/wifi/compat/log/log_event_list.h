/* SPDX-License-Identifier: Apache-2.0 */
/* No-op event-log contexts; wpa_supplicant still reports TLS failures through wpa_printf. */
#pragma once

#include <android/log.h>
#include <stddef.h>
#include <stdint.h>

typedef void* android_log_context;

static inline android_log_context create_android_logger(uint32_t tag) {
    (void)tag;
    return NULL;
}
static inline int android_log_write_string8(android_log_context ctx, const char* value) {
    (void)ctx;
    (void)value;
    return 0;
}
static inline int android_log_write_list(android_log_context ctx, int id) {
    (void)ctx;
    (void)id;
    return 0;
}
static inline int android_log_destroy(android_log_context* ctx) {
    *ctx = NULL;
    return 0;
}
