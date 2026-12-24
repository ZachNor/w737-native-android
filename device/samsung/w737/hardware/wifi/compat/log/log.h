/* SPDX-License-Identifier: Apache-2.0 */
/* Minimal liblog subset: the platform-only security event log is not in the NDK. */
#pragma once

#include <android/log.h>

#define android_errorWriteLog(tag, info) ((void)(tag), (void)(info), 0)
