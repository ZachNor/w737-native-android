// SPDX-License-Identifier: Apache-2.0
// Included before everything else when the AIDL NDK headers are compiled for the build host.

#pragma once

#include <assert.h>
#include <stdlib.h>

#define __ANDROID_API__ 10000
#define __INTRODUCED_IN(...)
#define __DEPRECATED_IN(...)
#define __REMOVED_IN(...)
// bionic has other parameters than glibc
#define __assert(file, line, message) ::abort()
