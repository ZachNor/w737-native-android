/* SPDX-License-Identifier: Apache-2.0 */
/* Minimal libcutils subset: look up a socket that init created for this service. */
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>

static inline int android_get_control_socket(const char* name) {
    char key[128];
    const int len = snprintf(key, sizeof(key), "ANDROID_SOCKET_%s", name);
    if (len < 0 || (size_t)len >= sizeof(key)) return -1;
    /* init replaces every non-alphanumeric character of the name with '_'. */
    for (char* p = key; *p; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))) {
            *p = '_';
        }
    }
    const char* val = getenv(key);
    if (!val || !*val) return -1;
    char* end = NULL;
    errno = 0;
    const long fd = strtol(val, &end, 10);
    if (errno || *end || fd < 0 || fd > 0x7fffffffL) return -1;
    return fcntl((int)fd, F_GETFD) < 0 ? -1 : (int)fd;
}
