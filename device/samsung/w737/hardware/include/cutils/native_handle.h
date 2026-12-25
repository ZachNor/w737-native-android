/*
 * Copyright (C) 2026 ZachNor / w737-native-android
 * SPDX-License-Identifier: Apache-2.0
 *
 * Header-only Android native_handle_t helpers for SP-HAL IMapper V5.
 * Avoids linking libcutils.so so mapper.w737.so stays strictly LL-NDK clean
 * inside the Android 16 sphal linker namespace.
 */

#pragma once

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>
#include <unistd.h>

__BEGIN_DECLS

typedef struct native_handle {
    int version; /* sizeof(native_handle_t) */
    int numFds;  /* number of file-descriptors at &data[0] */
    int numInts; /* number of ints at &data[numFds] */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wzero-length-array"
#endif
    int data[0]; /* numFds + numInts ints */
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
} native_handle_t;

typedef const native_handle_t* buffer_handle_t;

#define NATIVE_HANDLE_MAX_FDS 1024
#define NATIVE_HANDLE_MAX_INTS 1024

static inline native_handle_t* native_handle_init(char* storage, int numFds, int numInts) {
    native_handle_t* h = (native_handle_t*)storage;
    h->version = (int)sizeof(native_handle_t);
    h->numFds = numFds;
    h->numInts = numInts;
    return h;
}

static inline native_handle_t* native_handle_create(int numFds, int numInts) {
    if (numFds < 0 || numInts < 0 || numFds > NATIVE_HANDLE_MAX_FDS ||
        numInts > NATIVE_HANDLE_MAX_INTS) {
        errno = EINVAL;
        return NULL;
    }
    size_t mallocSize =
        sizeof(native_handle_t) + (sizeof(int) * ((size_t)numFds + (size_t)numInts));
    native_handle_t* h = (native_handle_t*)malloc(mallocSize);
    if (h != NULL) {
        h->version = (int)sizeof(native_handle_t);
        h->numFds = numFds;
        h->numInts = numInts;
        memset(h->data, 0, sizeof(int) * ((size_t)numFds + (size_t)numInts));
    }
    return h;
}

static inline int native_handle_close(const native_handle_t* h) {
    if (h == NULL || h->version != (int)sizeof(native_handle_t)) {
        return -EINVAL;
    }
    for (int i = 0; i < h->numFds; ++i) {
        if (h->data[i] >= 0) {
            close(h->data[i]);
        }
    }
    return 0;
}

static inline int native_handle_delete(native_handle_t* h) {
    if (h == NULL) {
        return 0;
    }
    if (h->version != (int)sizeof(native_handle_t)) {
        return -EINVAL;
    }
    free(h);
    return 0;
}

static inline native_handle_t* native_handle_clone(const native_handle_t* handle) {
    if (handle == NULL || handle->version != (int)sizeof(native_handle_t)) {
        return NULL;
    }
    native_handle_t* clone = native_handle_create(handle->numFds, handle->numInts);
    if (clone == NULL) {
        return NULL;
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
                return NULL;
            }
        }
    }
    if (handle->numInts > 0) {
        memcpy(&clone->data[handle->numFds], &handle->data[handle->numFds],
               sizeof(int) * (size_t)handle->numInts);
    }
    return clone;
}

__END_DECLS
