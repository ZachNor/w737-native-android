/*
 * Copyright (C) 2026 ZachNor / w737-native-android
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#if defined(__has_include_next) && __has_include_next(<android/binder_manager.h>)
#include_next <android/binder_manager.h>
#else
#include <android/binder_ibinder.h>
#include <android/binder_status.h>

#ifdef __cplusplus
extern "C" {
#endif

binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
AIBinder* AServiceManager_checkService(const char* instance);

#ifdef __cplusplus
}
#endif
#endif
