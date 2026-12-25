// SPDX-License-Identifier: Apache-2.0
// W737 replacement, not from AOSP. The original also declares C2AndroidMemoryUsage and for that needs
// <hardware/gralloc.h>, which the NDK does not have. C2Buffer.h itself needs only this type.
#ifndef ANDROID_C2BUFFER_H_
#define ANDROID_C2BUFFER_H_

#include <cutils/native_handle.h>

typedef ::native_handle_t C2Handle;

#endif  // ANDROID_C2BUFFER_H_
