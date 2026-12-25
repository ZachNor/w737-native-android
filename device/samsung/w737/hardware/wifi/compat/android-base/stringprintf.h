// SPDX-License-Identifier: Apache-2.0
// Minimal libbase subset for building hostapd against the public NDK.
#pragma once

#include <stdarg.h>
#include <stdio.h>

#include <string>

namespace android::base {

__attribute__((format(printf, 1, 2))) inline std::string StringPrintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list measure;
    va_copy(measure, ap);
    const int size = vsnprintf(nullptr, 0, fmt, measure);
    va_end(measure);
    std::string out;
    if (size > 0) {
        out.resize(static_cast<size_t>(size));
        vsnprintf(out.data(), out.size() + 1, fmt, ap);
    }
    va_end(ap);
    return out;
}

}  // namespace android::base
