// SPDX-License-Identifier: Apache-2.0
// Fallback LL-NDK dynamic resolver for VINTF / platform binder symbols when compiling
// with public NDK stubs that omit AIBinder_markVintfStability, AServiceManager_*,
// ABinderProcess_*, or AParcel_markSensitive.

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_parcel_platform.h>
#include <android/binder_process.h>
#include <android/binder_status.h>
#include <cstdint>
#include <dlfcn.h>

namespace {

void* get_binder_ndk_handle() {
    static void* handle = []() -> void* {
        void* h = ::dlopen("libbinder_ndk.so", RTLD_NOW | RTLD_NOLOAD);
        if (!h) {
            h = ::dlopen("libbinder_ndk.so", RTLD_NOW);
        }
        return h;
    }();
    return handle;
}

}  // namespace

extern "C" {

void AIBinder_markVintfStability(AIBinder* binder) {
    using Fn = void (*)(AIBinder*);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "AIBinder_markVintfStability")) : nullptr;
    }();
    if (fn) {
        fn(binder);
    }
}

binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance) {
    using Fn = binder_status_t (*)(AIBinder*, const char*);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "AServiceManager_addService")) : nullptr;
    }();
    if (!fn) {
        return STATUS_UNKNOWN_ERROR;
    }
    return fn(binder, instance);
}

AIBinder* AServiceManager_checkService(const char* instance) {
    using Fn = AIBinder* (*)(const char*);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "AServiceManager_checkService")) : nullptr;
    }();
    return fn ? fn(instance) : nullptr;
}

bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads) {
    using Fn = bool (*)(uint32_t);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "ABinderProcess_setThreadPoolMaxThreadCount"))
                 : nullptr;
    }();
    return fn ? fn(numThreads) : false;
}

void ABinderProcess_startThreadPool(void) {
    using Fn = void (*)(void);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "ABinderProcess_startThreadPool")) : nullptr;
    }();
    if (fn) {
        fn();
    }
}

void ABinderProcess_joinThreadPool(void) {
    using Fn = void (*)(void);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "ABinderProcess_joinThreadPool")) : nullptr;
    }();
    if (fn) {
        fn();
    }
}

binder_status_t ABinderProcess_setupPolling(int* fd) {
    using Fn = binder_status_t (*)(int*);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "ABinderProcess_setupPolling")) : nullptr;
    }();
    if (!fn) {
        *fd = -1;
        return STATUS_UNKNOWN_ERROR;
    }
    return fn(fd);
}

binder_status_t ABinderProcess_handlePolledCommands(void) {
    using Fn = binder_status_t (*)(void);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "ABinderProcess_handlePolledCommands"))
                 : nullptr;
    }();
    return fn ? fn() : STATUS_UNKNOWN_ERROR;
}

void AParcel_markSensitive(const AParcel* parcel) {
    using Fn = void (*)(const AParcel*);
    static Fn fn = []() -> Fn {
        void* h = get_binder_ndk_handle();
        return h ? reinterpret_cast<Fn>(::dlsym(h, "AParcel_markSensitive")) : nullptr;
    }();
    if (fn) {
        fn(parcel);
    }
}

}  // extern "C"
