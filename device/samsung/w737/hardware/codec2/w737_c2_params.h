// SPDX-License-Identifier: Apache-2.0
// Codec 2.0 parameters as they travel in android.hardware.media.c2 Params: AOSP's own types, plus packing.
// Include this in one translation unit per binary only: the AOSP headers define functions and variables.
#pragma once

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef __unused  // Bionic has it, glibc does not
#define __unused __attribute__((__unused__))
#define W737_DEFINED_UNUSED
#endif
#define __C2_GENERATE_GLOBAL_VARS__  // empty: the headers also define the field lists
#include <C2Component.h>
#include <C2Config.h>
#include <C2Param.h>
#ifdef W737_DEFINED_UNUSED
#undef __unused
#undef W737_DEFINED_UNUSED
#endif

// ---- What AOSP keeps outside the core headers ----

// Enums whose values have no names.
DEFINE_NO_NAMED_VALUES_FOR(C2BufferData::type_t)
DEFINE_NO_NAMED_VALUES_FOR(C2Config::profile_t)
DEFINE_NO_NAMED_VALUES_FOR(C2Config::level_t)

// Names of enum values, used only for descriptions ("API_FOO = (1U << 0)" becomes "api-foo").
std::vector<C2String> _C2EnumUtils::sanitizeEnumValueNames(const std::vector<C2StringLiteral> names,
                                                          C2StringLiteral prefix) {
    std::vector<C2String> out;
    for (const char* name : names) {
        if (prefix != nullptr && std::strncmp(name, prefix, std::strlen(prefix)) == 0) name += std::strlen(prefix);
        C2String s;
        for (; *name != '\0' && *name != ' ' && *name != '='; ++name) {
            s += *name == '_' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(*name)));
        }
        out.push_back(s);
    }
    return out;
}

// The AOSP classes name this struct as a friend; it reads their private members.
struct _C2ParamInspector {
    static uint32_t Offset(const C2FieldDescriptor& f) { return f._mFieldId._mOffset; }
    static uint32_t Size(const C2FieldDescriptor& f) { return f._mFieldId._mSize; }
    static uint32_t Offset(const C2ParamField& f) { return f._mFieldId._mOffset; }
    static uint32_t Size(const C2ParamField& f) { return f._mFieldId._mSize; }
};

namespace w737::codec2 {

// Status codes, in Status.status and as service specific errors. The framework casts the number it receives to
// c2_status_t (GetC2Status() in hal/client/client.cpp) and sends the same numbers back (GraphicBufferAllocator.cpp), so
// these are the values of C2.h. The constants in Status.aidl have the same names but other values: with its BAD_INDEX,
// -75, CCodecBufferChannel::start() gives up.
enum C2Status : int32_t {
    kC2Ok = C2_OK,
    kC2BadValue = C2_BAD_VALUE,
    kC2BadIndex = C2_BAD_INDEX,
    kC2CannotDo = C2_CANNOT_DO,
    kC2Duplicate = C2_DUPLICATE,
    kC2NotFound = C2_NOT_FOUND,
    kC2BadState = C2_BAD_STATE,
    kC2Blocking = C2_BLOCKING,
    kC2Canceled = C2_CANCELED,
    kC2NoMemory = C2_NO_MEMORY,
    kC2Refused = C2_REFUSED,
    kC2TimedOut = C2_TIMED_OUT,
    kC2Omitted = C2_OMITTED,
    kC2Corrupted = C2_CORRUPTED,
    kC2NoInit = C2_NO_INIT,
};
static_assert(kC2Ok == 0 && kC2BadValue == 22 && kC2BadIndex == 6);
static_assert(kC2NotFound == 2 && kC2BadState == 1 && kC2Blocking == 11 && kC2Canceled == 4);
static_assert(kC2NoMemory == 12 && kC2Omitted == 38 && kC2Corrupted == 14 && kC2TimedOut == 110);

// For the log, e.g. "BAD_STATE (1)".
inline std::string StatusText(int32_t status) {
    const char* name = "unknown";
    switch (status) {
        case kC2Ok:
            name = "OK";
            break;
        case kC2BadValue:
            name = "BAD_VALUE";
            break;
        case kC2BadIndex:
            name = "BAD_INDEX";
            break;
        case kC2CannotDo:
            name = "CANNOT_DO";
            break;
        case kC2Duplicate:
            name = "DUPLICATE";
            break;
        case kC2NotFound:
            name = "NOT_FOUND";
            break;
        case kC2BadState:
            name = "BAD_STATE";
            break;
        case kC2Blocking:
            name = "BLOCKING";
            break;
        case kC2Canceled:
            name = "CANCELED";
            break;
        case kC2NoMemory:
            name = "NO_MEMORY";
            break;
        case kC2Refused:
            name = "REFUSED";
            break;
        case kC2TimedOut:
            name = "TIMED_OUT";
            break;
        case kC2Omitted:
            name = "OMITTED";
            break;
        case kC2Corrupted:
            name = "CORRUPTED";
            break;
        case kC2NoInit:
            name = "NO_INIT";
            break;
        default:
            break;
    }
    return std::string(name) + " (" + std::to_string(status) + ")";
}

// C2PlatformAllocatorStore ids and C2BlockPool ids.
inline constexpr uint32_t kAllocatorIon = 16;
inline constexpr uint32_t kAllocatorGralloc = 17;
inline constexpr uint32_t kAllocatorBufferQueue = 18;
inline constexpr uint32_t kAllocatorBlob = 19;
inline constexpr uint32_t kAllocatorIgba = 20;
inline constexpr uint64_t kPoolBasicLinear = 0;
inline constexpr uint64_t kPoolBasicGraphic = 1;
inline constexpr uint64_t kPoolPlatformStart = 16;

// ---- Params.params: parameters one after the other, each padded to 8 bytes ----

using Blob = std::vector<uint8_t>;
inline constexpr size_t kParamHeaderSize = 8;  // C2Param: uint32 size, uint32 index

inline void AppendParam(Blob* blob, const void* param, size_t size) {
    const auto* p = static_cast<const uint8_t*>(param);
    blob->insert(blob->end(), p, p + size);
    blob->resize((blob->size() + 7) & ~static_cast<size_t>(7));
}
inline void AppendParam(Blob* blob, const C2Param& param) { AppendParam(blob, &param, param.size()); }

struct ParamView {
    uint32_t index = 0;
    const uint8_t* data = nullptr;  // starts with the header
    size_t size = 0;                // includes the header
};

// False if the blob is damaged, with the same rules as AOSP's parseParamsBlob().
inline bool ParseParams(const Blob& blob, std::vector<ParamView>* out) {
    out->clear();
    size_t pos = 0;
    while (blob.size() - pos >= kParamHeaderSize) {
        uint32_t header[2];
        std::memcpy(header, blob.data() + pos, sizeof(header));
        const size_t size = header[0];
        if (size < kParamHeaderSize || size > blob.size() - pos) return false;
        ParamView v;
        v.index = header[1];
        v.data = blob.data() + pos;
        v.size = size;
        out->push_back(v);
        const size_t padded = (size + 7) & ~static_cast<size_t>(7);
        if (padded > blob.size() - pos) return false;
        pos += padded;
    }
    return pos == blob.size();
}

// ---- Block.meta (C2Hal_RangeInfo and C2Hal_RectInfo in AOSP's BufferTypes.h) ----

inline constexpr uint32_t kRangeInfoIndex = 0xE0000000u;
inline constexpr uint32_t kRectInfoIndex = 0xE0000001u;

struct RangeInfo {
    uint32_t offset = 0;
    uint32_t length = 0;
};
struct RectInfo {
    uint32_t left = 0;
    uint32_t top = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

template <typename T>
Blob EncodeInfo(uint32_t index, const T& payload) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % 8 == 0);
    const uint32_t header[2] = {static_cast<uint32_t>(kParamHeaderSize + sizeof(T)), index};
    Blob blob(kParamHeaderSize + sizeof(T));
    std::memcpy(blob.data(), header, sizeof(header));
    std::memcpy(blob.data() + sizeof(header), &payload, sizeof(T));
    return blob;
}
inline Blob EncodeRange(const RangeInfo& r) { return EncodeInfo(kRangeInfoIndex, r); }
inline Blob EncodeRect(const RectInfo& r) { return EncodeInfo(kRectInfoIndex, r); }

template <typename T>
bool DecodeInfo(const Blob& blob, uint32_t index, T* out) {
    std::vector<ParamView> params;
    if (!ParseParams(blob, &params)) return false;
    for (const ParamView& p : params) {
        if (p.index != index || p.size != kParamHeaderSize + sizeof(T)) continue;
        std::memcpy(out, p.data + kParamHeaderSize, sizeof(T));
        return true;
    }
    return false;
}
inline bool DecodeRange(const Blob& blob, RangeInfo* out) { return DecodeInfo(blob, kRangeInfoIndex, out); }
inline bool DecodeRect(const Blob& blob, RectInfo* out) { return DecodeInfo(blob, kRectInfoIndex, out); }

// ---- Reflection, in a form that the Binder layer copies into parcels ----

struct FieldValues {
    enum class Kind { kEmpty, kRange, kValues };
    Kind kind = Kind::kEmpty;
    int64_t min = 0, max = 0, step = 0, num = 1, denom = 1;
    std::vector<int64_t> values;
};

// C2Value::Primitive is a union; the wire carries its 64 bits.
template <typename T>
int64_t PrimitiveBits(T value) {
    int64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(value));
    return bits;
}
template <typename T>
FieldValues RangeOf(T min, T max, T step) {
    FieldValues f;
    f.kind = FieldValues::Kind::kRange;
    f.min = PrimitiveBits(min);
    f.max = PrimitiveBits(max);
    f.step = PrimitiveBits(step);
    f.num = PrimitiveBits(static_cast<T>(1));
    f.denom = PrimitiveBits(static_cast<T>(1));
    return f;
}
inline FieldValues ValuesOf(const std::vector<uint32_t>& values) {
    FieldValues f;
    f.kind = FieldValues::Kind::kValues;
    f.values.assign(values.begin(), values.end());
    return f;
}

struct FieldInfo {
    uint32_t type = 0;
    uint32_t extent = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    std::string name;
    std::vector<std::pair<std::string, int64_t>> named_values;
};
struct StructInfo {
    uint32_t core_index = 0;
    std::vector<FieldInfo> fields;
};

inline StructInfo DescribeStruct(const C2StructDescriptor& descriptor) {
    StructInfo out;
    out.core_index = descriptor.coreIndex().coreIndex();
    for (const C2FieldDescriptor& f : descriptor) {
        FieldInfo i;
        i.type = static_cast<uint32_t>(f.type());
        i.extent = static_cast<uint32_t>(f.extent());
        i.offset = _C2ParamInspector::Offset(f);
        i.size = _C2ParamInspector::Size(f);
        i.name = f.name();
        const bool wide = i.size == 8;
        for (const auto& [name, value] : f.namedValues()) {
            i.named_values.emplace_back(name, wide ? PrimitiveBits(value.u64) : PrimitiveBits(value.u32));
        }
        out.fields.push_back(std::move(i));
    }
    return out;
}

}  // namespace w737::codec2
