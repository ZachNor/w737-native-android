/*
 * Copyright (C) 2026 ZachNor / w737-native-android
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#if defined(__has_include_next) && __has_include_next(<android/binder_stability.h>)
#include_next <android/binder_stability.h>
#else
#include <android/binder_ibinder.h>

#ifdef __cplusplus
extern "C" {
#endif

void AIBinder_markVintfStability(AIBinder* binder);

#ifdef __cplusplus
}
#endif
#endif
