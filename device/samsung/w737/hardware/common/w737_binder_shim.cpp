// SPDX-License-Identifier: Apache-2.0
// Fallback LL-NDK dynamic resolver for VINTF binder symbols when compiling with
// public NDK stubs that omit AIBinder_markVintfStability or AServiceManager_addService.

#include <android/binder_ibinder.h>
#include <android/binder_status.h>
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

}  // extern "C"
