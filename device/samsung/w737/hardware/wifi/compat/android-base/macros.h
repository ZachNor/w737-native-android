// SPDX-License-Identifier: Apache-2.0
// Minimal libbase subset for building wpa_supplicant against the public NDK.
#pragma once

#define DISALLOW_COPY_AND_ASSIGN(TypeName) \
    TypeName(const TypeName&) = delete;    \
    void operator=(const TypeName&) = delete

#define FALLTHROUGH_INTENDED [[fallthrough]]
