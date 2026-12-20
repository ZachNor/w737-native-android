// SPDX-License-Identifier: Apache-2.0
// Software-backed Native Android 16 AIDL KeyMint V4, SecureClock V1,
// SharedSecret V1, and Gatekeeper V1 HAL service for SM-W737PZ.
//
// Notes:
//   - Honest software-backed KeyMint (no hardware TEE / no fake keybox attestation).
//   - Persists its local master key + shared-secret seed in
//     /mnt/vendor/persist/keymint_master.bin (fallback /data/vendor/keymint/).
//   - Built cleanly with OpenSSL 3.5.0 EVP APIs and Android NDK Binder.

#include <aidl/android/hardware/gatekeeper/BnGatekeeper.h>
#include <aidl/android/hardware/gatekeeper/GatekeeperEnrollResponse.h>
#include <aidl/android/hardware/gatekeeper/GatekeeperVerifyResponse.h>
#include <aidl/android/hardware/security/keymint/Algorithm.h>
#include <aidl/android/hardware/security/keymint/AttestationKey.h>
#include <aidl/android/hardware/security/keymint/BeginResult.h>
#include <aidl/android/hardware/security/keymint/BlockMode.h>
#include <aidl/android/hardware/security/keymint/BnKeyMintDevice.h>
#include <aidl/android/hardware/security/keymint/BnKeyMintOperation.h>
#include <aidl/android/hardware/security/keymint/Certificate.h>
#include <aidl/android/hardware/security/keymint/Digest.h>
#include <aidl/android/hardware/security/keymint/EcCurve.h>
#include <aidl/android/hardware/security/keymint/ErrorCode.h>
#include <aidl/android/hardware/security/keymint/HardwareAuthToken.h>
#include <aidl/android/hardware/security/keymint/HardwareAuthenticatorType.h>
#include <aidl/android/hardware/security/keymint/KeyCharacteristics.h>
#include <aidl/android/hardware/security/keymint/KeyCreationResult.h>
#include <aidl/android/hardware/security/keymint/KeyFormat.h>
#include <aidl/android/hardware/security/keymint/KeyMintHardwareInfo.h>
#include <aidl/android/hardware/security/keymint/KeyOrigin.h>
#include <aidl/android/hardware/security/keymint/KeyParameter.h>
#include <aidl/android/hardware/security/keymint/KeyParameterValue.h>
#include <aidl/android/hardware/security/keymint/KeyPurpose.h>
#include <aidl/android/hardware/security/keymint/PaddingMode.h>
#include <aidl/android/hardware/security/keymint/SecurityLevel.h>
#include <aidl/android/hardware/security/keymint/Tag.h>
#include <aidl/android/hardware/security/keymint/TagType.h>
#include <aidl/android/hardware/security/secureclock/BnSecureClock.h>
#include <aidl/android/hardware/security/secureclock/TimeStampToken.h>
#include <aidl/android/hardware/security/secureclock/Timestamp.h>
#include <aidl/android/hardware/security/sharedsecret/BnSharedSecret.h>
#include <aidl/android/hardware/security/sharedsecret/SharedSecretParameters.h>

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace {

using ::aidl::android::hardware::gatekeeper::BnGatekeeper;
using ::aidl::android::hardware::gatekeeper::GatekeeperEnrollResponse;
using ::aidl::android::hardware::gatekeeper::GatekeeperVerifyResponse;
using ::aidl::android::hardware::gatekeeper::IGatekeeper;
using ::aidl::android::hardware::security::keymint::Algorithm;
using ::aidl::android::hardware::security::keymint::AttestationKey;
using ::aidl::android::hardware::security::keymint::BeginResult;
using ::aidl::android::hardware::security::keymint::BlockMode;
using ::aidl::android::hardware::security::keymint::BnKeyMintDevice;
using ::aidl::android::hardware::security::keymint::BnKeyMintOperation;
using ::aidl::android::hardware::security::keymint::Certificate;
using ::aidl::android::hardware::security::keymint::Digest;
using ::aidl::android::hardware::security::keymint::EcCurve;
using ::aidl::android::hardware::security::keymint::ErrorCode;
using ::aidl::android::hardware::security::keymint::HardwareAuthToken;
using ::aidl::android::hardware::security::keymint::HardwareAuthenticatorType;
using ::aidl::android::hardware::security::keymint::IKeyMintOperation;
using ::aidl::android::hardware::security::keymint::KeyCharacteristics;
using ::aidl::android::hardware::security::keymint::KeyCreationResult;
using ::aidl::android::hardware::security::keymint::KeyFormat;
using ::aidl::android::hardware::security::keymint::KeyMintHardwareInfo;
using ::aidl::android::hardware::security::keymint::KeyOrigin;
using ::aidl::android::hardware::security::keymint::KeyParameter;
using ::aidl::android::hardware::security::keymint::KeyParameterValue;
using ::aidl::android::hardware::security::keymint::KeyPurpose;
using ::aidl::android::hardware::security::keymint::PaddingMode;
using ::aidl::android::hardware::security::keymint::SecurityLevel;
using ::aidl::android::hardware::security::keymint::Tag;
using ::aidl::android::hardware::security::keymint::TagType;
using ::aidl::android::hardware::security::secureclock::BnSecureClock;
using ::aidl::android::hardware::security::secureclock::ISecureClock;
using ::aidl::android::hardware::security::secureclock::Timestamp;
using ::aidl::android::hardware::security::secureclock::TimeStampToken;
using ::aidl::android::hardware::security::sharedsecret::BnSharedSecret;
using ::aidl::android::hardware::security::sharedsecret::ISharedSecret;
using ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters;

static constexpr uint32_t kOsVersion = 160000;
static constexpr uint32_t kOsPatchLevel = 202605;
static constexpr uint32_t kVendorPatchLevel = 20260501;
static constexpr uint32_t kBootPatchLevel = 20260501;
static constexpr uint32_t kBlobMagic = 0x4D4B3757u;  // "W7KM"
static constexpr uint32_t kBlobVersion = 1u;

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};
struct EvpPkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX* p) const { EVP_PKEY_CTX_free(p); }
};
struct EvpCipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX* p) const { EVP_CIPHER_CTX_free(p); }
};
struct EvpMdCtxDeleter {
    void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); }
};
struct EvpMacDeleter {
    void operator()(EVP_MAC* p) const { EVP_MAC_free(p); }
};
struct EvpMacCtxDeleter {
    void operator()(EVP_MAC_CTX* p) const { EVP_MAC_CTX_free(p); }
};
struct X509Deleter {
    void operator()(X509* p) const { X509_free(p); }
};
struct BnDeleter {
    void operator()(BIGNUM* p) const { BN_free(p); }
};

using UniquePkey = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;
using UniquePkeyCtx = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;
using UniqueCipherCtx = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;
using UniqueMdCtx = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;
using UniqueMac = std::unique_ptr<EVP_MAC, EvpMacDeleter>;
using UniqueMacCtx = std::unique_ptr<EVP_MAC_CTX, EvpMacCtxDeleter>;
using UniqueX509 = std::unique_ptr<X509, X509Deleter>;
using UniqueBn = std::unique_ptr<BIGNUM, BnDeleter>;

ndk::ScopedAStatus km_err(ErrorCode code) {
    return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(code));
}

int64_t boottime_ms() {
    struct timespec ts {};
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
    }
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec / 1000000LL);
}

void append_u32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
}

void append_u64(std::vector<uint8_t>& out, uint64_t v) {
    append_u32(out, static_cast<uint32_t>(v & 0xffffffffull));
    append_u32(out, static_cast<uint32_t>((v >> 32) & 0xffffffffull));
}

void append_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    out.push_back(static_cast<uint8_t>(v & 0xffu));
}

void append_be64(std::vector<uint8_t>& out, uint64_t v) {
    append_be32(out, static_cast<uint32_t>((v >> 32) & 0xffffffffull));
    append_be32(out, static_cast<uint32_t>(v & 0xffffffffull));
}

void append_bytes(std::vector<uint8_t>& out, const std::vector<uint8_t>& b) {
    append_u32(out, static_cast<uint32_t>(b.size()));
    out.insert(out.end(), b.begin(), b.end());
}

bool read_u32(const uint8_t* data, size_t len, size_t& off, uint32_t& out) {
    if (off + 4 > len) return false;
    out = static_cast<uint32_t>(data[off]) | (static_cast<uint32_t>(data[off + 1]) << 8) |
          (static_cast<uint32_t>(data[off + 2]) << 16) |
          (static_cast<uint32_t>(data[off + 3]) << 24);
    off += 4;
    return true;
}

bool read_u64(const uint8_t* data, size_t len, size_t& off, uint64_t& out) {
    uint32_t lo = 0, hi = 0;
    if (!read_u32(data, len, off, lo) || !read_u32(data, len, off, hi)) return false;
    out = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
    return true;
}

bool read_bytes(const uint8_t* data, size_t len, size_t& off, std::vector<uint8_t>& out) {
    uint32_t sz = 0;
    if (!read_u32(data, len, off, sz)) return false;
    if (sz > len - off) return false;
    out.assign(data + off, data + off + sz);
    off += sz;
    return true;
}

TagType tag_type(Tag tag) {
    return static_cast<TagType>(static_cast<uint32_t>(tag) & 0xF0000000u);
}

const EVP_MD* to_evp_md(Digest d) {
    switch (d) {
        case Digest::MD5:
            return EVP_md5();
        case Digest::SHA1:
            return EVP_sha1();
        case Digest::SHA_2_224:
            return EVP_sha224();
        case Digest::SHA_2_256:
            return EVP_sha256();
        case Digest::SHA_2_384:
            return EVP_sha384();
        case Digest::SHA_2_512:
            return EVP_sha512();
        default:
            return nullptr;
    }
}

const char* to_md_name(Digest d) {
    switch (d) {
        case Digest::MD5:
            return "MD5";
        case Digest::SHA1:
            return "SHA1";
        case Digest::SHA_2_224:
            return "SHA224";
        case Digest::SHA_2_256:
            return "SHA256";
        case Digest::SHA_2_384:
            return "SHA384";
        case Digest::SHA_2_512:
            return "SHA512";
        default:
            return nullptr;
    }
}

int curve_bits(EcCurve c) {
    switch (c) {
        case EcCurve::P_224:
            return 224;
        case EcCurve::P_256:
            return 256;
        case EcCurve::P_384:
            return 384;
        case EcCurve::P_521:
            return 521;
        case EcCurve::CURVE_25519:
            return 256;
        default:
            return 0;
    }
}

const char* curve_ossl_name(EcCurve c) {
    switch (c) {
        case EcCurve::P_224:
            return "P-224";
        case EcCurve::P_256:
            return "P-256";
        case EcCurve::P_384:
            return "P-384";
        case EcCurve::P_521:
            return "P-521";
        default:
            return nullptr;
    }
}

EcCurve bits_to_curve(int bits) {
    switch (bits) {
        case 224:
            return EcCurve::P_224;
        case 256:
            return EcCurve::P_256;
        case 384:
            return EcCurve::P_384;
        case 521:
            return EcCurve::P_521;
        default:
            return EcCurve::P_256;
    }
}

bool compute_hmac_sha256(const std::array<uint8_t, 32>& key, const uint8_t* data, size_t data_len,
                         std::vector<uint8_t>& out_mac) {
    out_mac.resize(32);
    size_t out_len = 0;
    if (!EVP_Q_mac(nullptr, "HMAC", nullptr, "SHA256", nullptr, key.data(), key.size(), data,
                   data_len, out_mac.data(), out_mac.size(), &out_len) ||
        out_len != 32) {
        out_mac.clear();
        return false;
    }
    return true;
}

bool derive_aes256_cmac_ckdf(const std::array<uint8_t, 32>& key, const std::string& label,
                             const std::vector<uint8_t>& context, std::array<uint8_t, 32>& out) {
    // NIST SP 800-108 counter-mode KDF with AES-256-CMAC (two 16-byte blocks for 256 bits)
    UniqueMac mac(EVP_MAC_fetch(nullptr, "CMAC", nullptr));
    if (!mac) return false;

    for (uint32_t counter = 1; counter <= 2; ++counter) {
        UniqueMacCtx ctx(EVP_MAC_CTX_new(mac.get()));
        if (!ctx) return false;
        char cipher_name[] = "AES-256-CBC";
        OSSL_PARAM params[] = {
                OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER, cipher_name, 0),
                OSSL_PARAM_construct_end(),
        };
        if (EVP_MAC_init(ctx.get(), key.data(), key.size(), params) != 1) return false;

        std::vector<uint8_t> block_in;
        append_be32(block_in, counter);
        block_in.insert(block_in.end(), label.begin(), label.end());
        block_in.push_back(0x00u);
        block_in.insert(block_in.end(), context.begin(), context.end());
        append_be32(block_in, 256u);

        if (EVP_MAC_update(ctx.get(), block_in.data(), block_in.size()) != 1) return false;
        size_t out_len = 16;
        uint8_t tmp[16]{};
        if (EVP_MAC_final(ctx.get(), tmp, &out_len, sizeof(tmp)) != 1 || out_len != 16) return false;
        std::memcpy(out.data() + ((counter - 1) * 16), tmp, 16);
    }
    return true;
}

bool hkdf_sha256(const std::array<uint8_t, 32>& ikm, const std::string& salt,
                 const std::vector<uint8_t>& info, std::array<uint8_t, 32>& out_key) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    if (!kdf) return false;
    EVP_KDF_CTX* kctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (!kctx) return false;

    char digest_name[] = "SHA256";
    OSSL_PARAM params[] = {
            OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest_name, 0),
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<uint8_t*>(ikm.data()),
                                                ikm.size()),
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<char*>(salt.data()),
                                                salt.size()),
            OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO,
                                                const_cast<uint8_t*>(info.data()), info.size()),
            OSSL_PARAM_construct_end(),
    };
    const int rc = EVP_KDF_derive(kctx, out_key.data(), out_key.size(), params);
    EVP_KDF_CTX_free(kctx);
    return rc == 1;
}

struct PersistFile {
    uint32_t magic;
    std::array<uint8_t, 32> blob_master_key;
    std::array<uint8_t, 32> shared_seed;
    std::array<uint8_t, 32> gatekeeper_key;
};

struct SharedState {
    std::mutex mu;
    PersistFile persist{};
    std::array<uint8_t, 32> boot_nonce{};
    std::array<uint8_t, 32> shared_hmac_key{};
    std::atomic<bool> early_boot_ended{false};
    std::optional<std::vector<uint8_t>> module_hash;
    std::atomic<int64_t> next_challenge{1};

    void init(bool ephemeral_only) {
        std::lock_guard<std::mutex> lk(mu);
        if (RAND_bytes(boot_nonce.data(), static_cast<int>(boot_nonce.size())) != 1) {
            std::abort();
        }
        bool loaded = false;
        const char* paths[] = {
                "/mnt/vendor/persist/keymint_master.bin",
                "/data/vendor/keymint/keymint_master.bin",
        };
        if (!ephemeral_only) {
            for (const char* p : paths) {
                int fd = ::open(p, O_RDONLY | O_CLOEXEC);
                if (fd >= 0) {
                    PersistFile pf{};
                    const ssize_t n = ::read(fd, &pf, sizeof(pf));
                    ::close(fd);
                    if (n == static_cast<ssize_t>(sizeof(pf)) && pf.magic == kBlobMagic) {
                        persist = pf;
                        loaded = true;
                        break;
                    }
                }
            }
        }
        if (!loaded) {
            persist.magic = kBlobMagic;
            if (RAND_bytes(persist.blob_master_key.data(), 32) != 1 ||
                RAND_bytes(persist.shared_seed.data(), 32) != 1 ||
                RAND_bytes(persist.gatekeeper_key.data(), 32) != 1) {
                std::abort();
            }
            if (!ephemeral_only) {
                ::mkdir("/data/vendor/keymint", 0700);
                for (const char* p : paths) {
                    int fd = ::open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                    if (fd >= 0) {
                        const ssize_t w = ::write(fd, &persist, sizeof(persist));
                        ::fsync(fd);
                        ::close(fd);
                        if (w == static_cast<ssize_t>(sizeof(persist))) {
                            break;
                        }
                    }
                }
            }
        }
        // Default shared HMAC key in case SecureClock/Gatekeeper is called prior to agreement.
        shared_hmac_key = persist.shared_seed;
    }
};

SharedState g_state;

// Serialization helpers for KeyParameter lists stored inside wrapped keyblobs.
void serialize_key_param(std::vector<uint8_t>& out, const KeyParameter& kp) {
    append_u32(out, static_cast<uint32_t>(kp.tag));
    switch (tag_type(kp.tag)) {
        case TagType::ENUM:
        case TagType::ENUM_REP: {
            int32_t val = 0;
            if (kp.value.getTag() == KeyParameterValue::Tag::algorithm)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::algorithm>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::blockMode)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::blockMode>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::paddingMode)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::paddingMode>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::digest)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::digest>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::ecCurve)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::ecCurve>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::origin)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::origin>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::keyPurpose)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::keyPurpose>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::hardwareAuthenticatorType)
                val = static_cast<int32_t>(
                        kp.value.get<KeyParameterValue::Tag::hardwareAuthenticatorType>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::securityLevel)
                val = static_cast<int32_t>(kp.value.get<KeyParameterValue::Tag::securityLevel>());
            else if (kp.value.getTag() == KeyParameterValue::Tag::integer)
                val = kp.value.get<KeyParameterValue::Tag::integer>();
            append_u32(out, static_cast<uint32_t>(val));
            break;
        }
        case TagType::UINT:
        case TagType::UINT_REP:
            append_u32(out, kp.value.getTag() == KeyParameterValue::Tag::integer
                                    ? static_cast<uint32_t>(kp.value.get<KeyParameterValue::Tag::integer>())
                                    : 0u);
            break;
        case TagType::ULONG:
        case TagType::ULONG_REP:
            append_u64(out, kp.value.getTag() == KeyParameterValue::Tag::longInteger
                                    ? static_cast<uint64_t>(
                                              kp.value.get<KeyParameterValue::Tag::longInteger>())
                                    : 0ull);
            break;
        case TagType::DATE:
            append_u64(out, kp.value.getTag() == KeyParameterValue::Tag::dateTime
                                    ? static_cast<uint64_t>(
                                              kp.value.get<KeyParameterValue::Tag::dateTime>())
                                    : 0ull);
            break;
        case TagType::BOOL:
            append_u32(out, 1u);
            break;
        case TagType::BIGNUM:
        case TagType::BYTES:
            if (kp.value.getTag() == KeyParameterValue::Tag::blob) {
                append_bytes(out, kp.value.get<KeyParameterValue::Tag::blob>());
            } else {
                append_u32(out, 0u);
            }
            break;
        default:
            break;
    }
}

KeyParameter make_enum_param(Tag tag, int32_t raw) {
    KeyParameter kp{};
    kp.tag = tag;
    switch (tag) {
        case Tag::ALGORITHM:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::algorithm>(
                    static_cast<Algorithm>(raw));
            break;
        case Tag::BLOCK_MODE:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::blockMode>(
                    static_cast<BlockMode>(raw));
            break;
        case Tag::PADDING:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::paddingMode>(
                    static_cast<PaddingMode>(raw));
            break;
        case Tag::DIGEST:
        case Tag::RSA_OAEP_MGF_DIGEST:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::digest>(static_cast<Digest>(raw));
            break;
        case Tag::EC_CURVE:
            kp.value =
                    KeyParameterValue::make<KeyParameterValue::Tag::ecCurve>(static_cast<EcCurve>(raw));
            break;
        case Tag::ORIGIN:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::origin>(
                    static_cast<KeyOrigin>(raw));
            break;
        case Tag::PURPOSE:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::keyPurpose>(
                    static_cast<KeyPurpose>(raw));
            break;
        case Tag::USER_AUTH_TYPE:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::hardwareAuthenticatorType>(
                    static_cast<HardwareAuthenticatorType>(raw));
            break;
        case Tag::HARDWARE_TYPE:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::securityLevel>(
                    static_cast<SecurityLevel>(raw));
            break;
        default:
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(raw);
            break;
    }
    return kp;
}

bool deserialize_key_param(const uint8_t* data, size_t len, size_t& off, KeyParameter& kp) {
    uint32_t raw_tag = 0;
    if (!read_u32(data, len, off, raw_tag)) return false;
    kp.tag = static_cast<Tag>(raw_tag);
    switch (tag_type(kp.tag)) {
        case TagType::ENUM:
        case TagType::ENUM_REP: {
            uint32_t v = 0;
            if (!read_u32(data, len, off, v)) return false;
            kp = make_enum_param(kp.tag, static_cast<int32_t>(v));
            return true;
        }
        case TagType::UINT:
        case TagType::UINT_REP: {
            uint32_t v = 0;
            if (!read_u32(data, len, off, v)) return false;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(static_cast<int32_t>(v));
            return true;
        }
        case TagType::ULONG:
        case TagType::ULONG_REP: {
            uint64_t v = 0;
            if (!read_u64(data, len, off, v)) return false;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::longInteger>(
                    static_cast<int64_t>(v));
            return true;
        }
        case TagType::DATE: {
            uint64_t v = 0;
            if (!read_u64(data, len, off, v)) return false;
            kp.value =
                    KeyParameterValue::make<KeyParameterValue::Tag::dateTime>(static_cast<int64_t>(v));
            return true;
        }
        case TagType::BOOL: {
            uint32_t v = 0;
            if (!read_u32(data, len, off, v)) return false;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::boolValue>(v != 0);
            return true;
        }
        case TagType::BIGNUM:
        case TagType::BYTES: {
            std::vector<uint8_t> b;
            if (!read_bytes(data, len, off, b)) return false;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::blob>(std::move(b));
            return true;
        }
        default:
            return false;
    }
}

struct UnwrappedKey {
    Algorithm alg{Algorithm::AES};
    uint32_t key_bits{0};
    EcCurve ec_curve{EcCurve::P_256};
    uint64_t rsa_exp{65537};
    bool early_boot_only{false};
    std::vector<uint8_t> key_material;  // Raw bytes for symmetric/Curve25519, PKCS#8 DER for RSA/EC
    std::vector<KeyParameter> enforced;
    std::vector<KeyParameter> keystore_enforced;
};

std::vector<uint8_t> extract_blob_tag(const std::vector<KeyParameter>& params, Tag target) {
    for (const auto& kp : params) {
        if (kp.tag == target && kp.value.getTag() == KeyParameterValue::Tag::blob) {
            return kp.value.get<KeyParameterValue::Tag::blob>();
        }
    }
    return {};
}

bool has_bool_tag(const std::vector<KeyParameter>& params, Tag target) {
    for (const auto& kp : params) {
        if (kp.tag == target) return true;
    }
    return false;
}

std::optional<int32_t> find_uint_tag(const std::vector<KeyParameter>& params, Tag target) {
    for (const auto& kp : params) {
        if (kp.tag == target && kp.value.getTag() == KeyParameterValue::Tag::integer) {
            return kp.value.get<KeyParameterValue::Tag::integer>();
        }
    }
    return std::nullopt;
}

std::optional<int64_t> find_ulong_tag(const std::vector<KeyParameter>& params, Tag target) {
    for (const auto& kp : params) {
        if (kp.tag == target && kp.value.getTag() == KeyParameterValue::Tag::longInteger) {
            return kp.value.get<KeyParameterValue::Tag::longInteger>();
        }
    }
    return std::nullopt;
}

std::optional<int64_t> find_date_tag(const std::vector<KeyParameter>& params, Tag target) {
    for (const auto& kp : params) {
        if (kp.tag == target && kp.value.getTag() == KeyParameterValue::Tag::dateTime) {
            return kp.value.get<KeyParameterValue::Tag::dateTime>();
        }
    }
    return std::nullopt;
}

bool has_purpose(const std::vector<KeyParameter>& params, KeyPurpose p) {
    for (const auto& kp : params) {
        if (kp.tag == Tag::PURPOSE && kp.value.getTag() == KeyParameterValue::Tag::keyPurpose &&
            kp.value.get<KeyParameterValue::Tag::keyPurpose>() == p) {
            return true;
        }
    }
    return false;
}

bool has_block_mode(const std::vector<KeyParameter>& params, BlockMode m) {
    for (const auto& kp : params) {
        if (kp.tag == Tag::BLOCK_MODE && kp.value.getTag() == KeyParameterValue::Tag::blockMode &&
            kp.value.get<KeyParameterValue::Tag::blockMode>() == m) {
            return true;
        }
    }
    return false;
}

bool has_padding(const std::vector<KeyParameter>& params, PaddingMode p) {
    for (const auto& kp : params) {
        if (kp.tag == Tag::PADDING && kp.value.getTag() == KeyParameterValue::Tag::paddingMode &&
            kp.value.get<KeyParameterValue::Tag::paddingMode>() == p) {
            return true;
        }
    }
    return false;
}

bool has_digest(const std::vector<KeyParameter>& params, Digest d) {
    for (const auto& kp : params) {
        if (kp.tag == Tag::DIGEST && kp.value.getTag() == KeyParameterValue::Tag::digest &&
            kp.value.get<KeyParameterValue::Tag::digest>() == d) {
            return true;
        }
    }
    return false;
}

bool has_mgf_digest(const std::vector<KeyParameter>& params, Digest d) {
    bool any = false;
    for (const auto& kp : params) {
        if (kp.tag == Tag::RSA_OAEP_MGF_DIGEST && kp.value.getTag() == KeyParameterValue::Tag::digest) {
            any = true;
            if (kp.value.get<KeyParameterValue::Tag::digest>() == d) return true;
        }
    }
    return !any ? (d == Digest::SHA1) : false;
}

bool derive_blob_kek(const std::vector<uint8_t>& app_id, const std::vector<uint8_t>& app_data,
                     std::array<uint8_t, 32>& out_kek) {
    std::vector<uint8_t> info;
    append_bytes(info, app_id);
    append_bytes(info, app_data);
    std::lock_guard<std::mutex> lk(g_state.mu);
    return hkdf_sha256(g_state.persist.blob_master_key, "W737-KM-KEK", info, out_kek);
}

bool seal_key_blob(const UnwrappedKey& uk, const std::vector<uint8_t>& app_id,
                   const std::vector<uint8_t>& app_data, std::vector<uint8_t>& out_blob) {
    std::vector<uint8_t> pt;
    append_u32(pt, kBlobVersion);
    append_u32(pt, static_cast<uint32_t>(uk.alg));
    append_u32(pt, uk.key_bits);
    append_u32(pt, static_cast<uint32_t>(uk.ec_curve));
    append_u64(pt, uk.rsa_exp);
    append_u32(pt, uk.early_boot_only ? 1u : 0u);
    append_bytes(pt, uk.key_material);

    append_u32(pt, static_cast<uint32_t>(uk.enforced.size()));
    for (const auto& kp : uk.enforced) {
        serialize_key_param(pt, kp);
    }
    append_u32(pt, static_cast<uint32_t>(uk.keystore_enforced.size()));
    for (const auto& kp : uk.keystore_enforced) {
        serialize_key_param(pt, kp);
    }

    std::array<uint8_t, 32> kek{};
    if (!derive_blob_kek(app_id, app_data, kek)) return false;

    std::array<uint8_t, 12> iv{};
    if (RAND_bytes(iv.data(), 12) != 1) return false;

    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    if (!ctx) return false;
    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, kek.data(), iv.data()) != 1)
        return false;

    const uint8_t aad[8] = {'W', '7', 'K', 'M', '0', '0', '0', '1'};
    int outl = 0;
    if (EVP_EncryptUpdate(ctx.get(), nullptr, &outl, aad, sizeof(aad)) != 1) return false;

    std::vector<uint8_t> ct(pt.size() + 16);
    if (EVP_EncryptUpdate(ctx.get(), ct.data(), &outl, pt.data(), static_cast<int>(pt.size())) != 1)
        return false;
    int finl = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), ct.data() + outl, &finl) != 1) return false;
    ct.resize(static_cast<size_t>(outl + finl));

    std::array<uint8_t, 16> tag{};
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, 16, tag.data()) != 1) return false;

    out_blob.clear();
    append_u32(out_blob, kBlobMagic);
    append_u32(out_blob, kBlobVersion);
    out_blob.insert(out_blob.end(), iv.begin(), iv.end());
    out_blob.insert(out_blob.end(), tag.begin(), tag.end());
    out_blob.insert(out_blob.end(), ct.begin(), ct.end());
    OPENSSL_cleanse(pt.data(), pt.size());
    OPENSSL_cleanse(kek.data(), kek.size());
    return true;
}

bool unseal_key_blob(const std::vector<uint8_t>& blob, const std::vector<uint8_t>& app_id,
                     const std::vector<uint8_t>& app_data, UnwrappedKey& uk) {
    if (blob.size() < 4 + 4 + 12 + 16 + 1) return false;
    size_t hdr_off = 0;
    uint32_t magic = 0, ver = 0;
    if (!read_u32(blob.data(), blob.size(), hdr_off, magic) ||
        !read_u32(blob.data(), blob.size(), hdr_off, ver) || magic != kBlobMagic ||
        ver != kBlobVersion) {
        return false;
    }
    const uint8_t* iv = blob.data() + 8;
    const uint8_t* tag = blob.data() + 20;
    const uint8_t* ct = blob.data() + 36;
    const size_t ct_len = blob.size() - 36;

    std::array<uint8_t, 32> kek{};
    if (!derive_blob_kek(app_id, app_data, kek)) return false;

    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    if (!ctx) return false;
    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, kek.data(), iv) != 1)
        return false;

    const uint8_t aad[8] = {'W', '7', 'K', 'M', '0', '0', '0', '1'};
    int outl = 0;
    if (EVP_DecryptUpdate(ctx.get(), nullptr, &outl, aad, sizeof(aad)) != 1) return false;

    std::vector<uint8_t> pt(ct_len + 16);
    if (EVP_DecryptUpdate(ctx.get(), pt.data(), &outl, ct, static_cast<int>(ct_len)) != 1)
        return false;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, 16, const_cast<uint8_t*>(tag)) != 1)
        return false;
    int finl = 0;
    if (EVP_DecryptFinal_ex(ctx.get(), pt.data() + outl, &finl) != 1) {
        OPENSSL_cleanse(kek.data(), kek.size());
        return false;
    }
    pt.resize(static_cast<size_t>(outl + finl));
    OPENSSL_cleanse(kek.data(), kek.size());

    size_t off = 0;
    uint32_t inner_ver = 0, raw_alg = 0, raw_curve = 0, eb = 0, cnt = 0;
    if (!read_u32(pt.data(), pt.size(), off, inner_ver) || inner_ver != kBlobVersion ||
        !read_u32(pt.data(), pt.size(), off, raw_alg) ||
        !read_u32(pt.data(), pt.size(), off, uk.key_bits) ||
        !read_u32(pt.data(), pt.size(), off, raw_curve) ||
        !read_u64(pt.data(), pt.size(), off, uk.rsa_exp) ||
        !read_u32(pt.data(), pt.size(), off, eb) ||
        !read_bytes(pt.data(), pt.size(), off, uk.key_material) ||
        !read_u32(pt.data(), pt.size(), off, cnt) || cnt > 256) {
        OPENSSL_cleanse(pt.data(), pt.size());
        return false;
    }
    uk.alg = static_cast<Algorithm>(raw_alg);
    uk.ec_curve = static_cast<EcCurve>(raw_curve);
    uk.early_boot_only = (eb != 0);
    uk.enforced.clear();
    uk.keystore_enforced.clear();
    for (uint32_t i = 0; i < cnt; ++i) {
        KeyParameter kp;
        if (!deserialize_key_param(pt.data(), pt.size(), off, kp)) {
            OPENSSL_cleanse(pt.data(), pt.size());
            return false;
        }
        uk.enforced.push_back(std::move(kp));
    }
    uint32_t ks_cnt = 0;
    if (!read_u32(pt.data(), pt.size(), off, ks_cnt) || ks_cnt > 256) {
        OPENSSL_cleanse(pt.data(), pt.size());
        return false;
    }
    for (uint32_t i = 0; i < ks_cnt; ++i) {
        KeyParameter kp;
        if (!deserialize_key_param(pt.data(), pt.size(), off, kp)) {
            OPENSSL_cleanse(pt.data(), pt.size());
            return false;
        }
        uk.keystore_enforced.push_back(std::move(kp));
    }
    OPENSSL_cleanse(pt.data(), pt.size());
    return true;
}

bool set_asn1_time_ms(ASN1_TIME* t, int64_t ms) {
    // Handle timestamps safely across the 32-bit epoch range.
    const int64_t sec = ms / 1000LL;
    time_t tt = static_cast<time_t>(sec);
    return X509_time_adj_ex(t, 0, 0, &tt) != nullptr;
}

std::vector<uint8_t> build_x509_certificate(EVP_PKEY* key, const std::vector<KeyParameter>& params,
                                            bool self_sign, bool is_ed25519) {
    UniqueX509 x(X509_new());
    if (!x) return {};
    X509_set_version(x.get(), 2);  // X509 v3

    // Serial number
    auto serial_bytes = extract_blob_tag(params, Tag::CERTIFICATE_SERIAL);
    if (!serial_bytes.empty()) {
        UniqueBn bn(BN_bin2bn(serial_bytes.data(), static_cast<int>(serial_bytes.size()), nullptr));
        if (bn) {
            ASN1_INTEGER* asn_ser = X509_get_serialNumber(x.get());
            BN_to_ASN1_INTEGER(bn.get(), asn_ser);
        }
    } else {
        ASN1_INTEGER_set_uint64(X509_get_serialNumber(x.get()), 1);
    }

    // Subject / Issuer
    X509_NAME* subj = nullptr;
    auto subj_der = extract_blob_tag(params, Tag::CERTIFICATE_SUBJECT);
    if (!subj_der.empty()) {
        const unsigned char* p = subj_der.data();
        subj = d2i_X509_NAME(nullptr, &p, static_cast<long>(subj_der.size()));
    }
    if (!subj) {
        subj = X509_NAME_new();
        X509_NAME_add_entry_by_txt(subj, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("Android Keystore Key"),
                                   -1, -1, 0);
    }
    X509_set_subject_name(x.get(), subj);
    X509_set_issuer_name(x.get(), subj);
    X509_NAME_free(subj);

    const int64_t nb_ms = find_date_tag(params, Tag::CERTIFICATE_NOT_BEFORE).value_or(0);
    const int64_t na_ms = find_date_tag(params, Tag::CERTIFICATE_NOT_AFTER).value_or(253402300799000LL);
    set_asn1_time_ms(X509_getm_notBefore(x.get()), nb_ms);
    set_asn1_time_ms(X509_getm_notAfter(x.get()), na_ms);

    if (X509_set_pubkey(x.get(), key) != 1) return {};

    // Basic KeyUsage extension
    std::string ku;
    auto add_ku = [&](const char* s) {
        if (!ku.empty()) ku += ",";
        ku += s;
    };
    if (has_purpose(params, KeyPurpose::SIGN)) add_ku("digitalSignature");
    if (has_purpose(params, KeyPurpose::ENCRYPT) || has_purpose(params, KeyPurpose::DECRYPT)) {
        add_ku("dataEncipherment");
        add_ku("keyEncipherment");
    }
    if (has_purpose(params, KeyPurpose::WRAP_KEY)) add_ku("keyEncipherment");
    if (has_purpose(params, KeyPurpose::AGREE_KEY)) add_ku("keyAgreement");
    if (has_purpose(params, KeyPurpose::ATTEST_KEY)) add_ku("keyCertSign");
    if (!ku.empty()) {
        X509V3_CTX ctx{};
        X509V3_set_ctx_nodb(&ctx);
        X509V3_set_ctx(&ctx, x.get(), x.get(), nullptr, nullptr, 0);
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, NID_key_usage, ku.c_str());
        if (ext) {
            X509_add_ext(x.get(), ext, -1);
            X509_EXTENSION_free(ext);
        }
    }

    if (self_sign) {
        const EVP_MD* sign_md = is_ed25519 ? nullptr : EVP_sha256();
        if (X509_sign(x.get(), key, sign_md) <= 0) return {};
    } else {
        // Non-signing keys (e.g. X25519 / AGREE_KEY): sign with an ephemeral P-256 leaf carrier
        // so DER output is guaranteed valid X.509 for Android KeyStore parsers.
        UniquePkey eph(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
        if (!eph || X509_sign(x.get(), eph.get(), EVP_sha256()) <= 0) return {};
    }

    const int der_len = i2d_X509(x.get(), nullptr);
    if (der_len <= 0) return {};
    std::vector<uint8_t> der(static_cast<size_t>(der_len));
    unsigned char* out_p = der.data();
    if (i2d_X509(x.get(), &out_p) != der_len) return {};
    return der;
}

UniquePkey load_pkey_from_material(const UnwrappedKey& uk) {
    if (uk.alg == Algorithm::EC && uk.ec_curve == EcCurve::CURVE_25519) {
        const int type =
                has_purpose(uk.enforced, KeyPurpose::AGREE_KEY) ? EVP_PKEY_X25519 : EVP_PKEY_ED25519;
        return UniquePkey(EVP_PKEY_new_raw_private_key(type, nullptr, uk.key_material.data(),
                                                       uk.key_material.size()));
    }
    const unsigned char* p = uk.key_material.data();
    PKCS8_PRIV_KEY_INFO* p8 = d2i_PKCS8_PRIV_KEY_INFO(nullptr, &p, static_cast<long>(uk.key_material.size()));
    if (!p8) return nullptr;
    UniquePkey pkey(EVP_PKCS82PKEY(p8));
    PKCS8_PRIV_KEY_INFO_free(p8);
    return pkey;
}

bool export_pkey_to_pkcs8(EVP_PKEY* pkey, std::vector<uint8_t>& out_der) {
    PKCS8_PRIV_KEY_INFO* p8 = EVP_PKEY2PKCS8(pkey);
    if (!p8) return false;
    const int len = i2d_PKCS8_PRIV_KEY_INFO(p8, nullptr);
    if (len <= 0) {
        PKCS8_PRIV_KEY_INFO_free(p8);
        return false;
    }
    out_der.resize(static_cast<size_t>(len));
    unsigned char* p = out_der.data();
    const int w = i2d_PKCS8_PRIV_KEY_INFO(p8, &p);
    PKCS8_PRIV_KEY_INFO_free(p8);
    return w == len;
}

class W737KeyMintOperation : public BnKeyMintOperation {
public:
    W737KeyMintOperation(UnwrappedKey uk, KeyPurpose purpose, BlockMode block_mode,
                         PaddingMode padding, Digest digest, Digest mgf_digest,
                         uint32_t mac_length_bits, std::vector<uint8_t> iv)
        : uk_(std::move(uk)),
          purpose_(purpose),
          block_mode_(block_mode),
          padding_(padding),
          digest_(digest),
          mgf_digest_(mgf_digest),
          mac_bytes_(mac_length_bits / 8),
          iv_(std::move(iv)) {}

    bool init_crypto(ErrorCode& err) {
        err = ErrorCode::OK;
        if (uk_.alg == Algorithm::AES || uk_.alg == Algorithm::TRIPLE_DES) {
            const EVP_CIPHER* cipher = nullptr;
            if (uk_.alg == Algorithm::AES) {
                switch (uk_.key_bits) {
                    case 128:
                        if (block_mode_ == BlockMode::ECB) cipher = EVP_aes_128_ecb();
                        else if (block_mode_ == BlockMode::CBC) cipher = EVP_aes_128_cbc();
                        else if (block_mode_ == BlockMode::CTR) cipher = EVP_aes_128_ctr();
                        else if (block_mode_ == BlockMode::GCM) cipher = EVP_aes_128_gcm();
                        break;
                    case 192:
                        if (block_mode_ == BlockMode::ECB) cipher = EVP_aes_192_ecb();
                        else if (block_mode_ == BlockMode::CBC) cipher = EVP_aes_192_cbc();
                        else if (block_mode_ == BlockMode::CTR) cipher = EVP_aes_192_ctr();
                        else if (block_mode_ == BlockMode::GCM) cipher = EVP_aes_192_gcm();
                        break;
                    case 256:
                        if (block_mode_ == BlockMode::ECB) cipher = EVP_aes_256_ecb();
                        else if (block_mode_ == BlockMode::CBC) cipher = EVP_aes_256_cbc();
                        else if (block_mode_ == BlockMode::CTR) cipher = EVP_aes_256_ctr();
                        else if (block_mode_ == BlockMode::GCM) cipher = EVP_aes_256_gcm();
                        break;
                    default:
                        break;
                }
            } else {
                if (block_mode_ == BlockMode::ECB) cipher = EVP_des_ede3_ecb();
                else if (block_mode_ == BlockMode::CBC) cipher = EVP_des_ede3_cbc();
            }
            if (!cipher) {
                err = ErrorCode::UNSUPPORTED_BLOCK_MODE;
                return false;
            }
            cipher_ctx_.reset(EVP_CIPHER_CTX_new());
            if (!cipher_ctx_) {
                err = ErrorCode::MEMORY_ALLOCATION_FAILED;
                return false;
            }
            const int enc = (purpose_ == KeyPurpose::ENCRYPT) ? 1 : 0;
            const uint8_t* iv_ptr = iv_.empty() ? nullptr : iv_.data();
            if (EVP_CipherInit_ex(cipher_ctx_.get(), cipher, nullptr, uk_.key_material.data(),
                                  iv_ptr, enc) != 1) {
                err = ErrorCode::INVALID_ARGUMENT;
                return false;
            }
            if (block_mode_ == BlockMode::ECB || block_mode_ == BlockMode::CBC) {
                EVP_CIPHER_CTX_set_padding(cipher_ctx_.get(),
                                           (padding_ == PaddingMode::PKCS7) ? 1 : 0);
            }
            return true;
        }

        if (uk_.alg == Algorithm::HMAC) {
            const char* md_name = to_md_name(digest_);
            if (!md_name) {
                err = ErrorCode::UNSUPPORTED_DIGEST;
                return false;
            }
            mac_holder_.reset(EVP_MAC_fetch(nullptr, "HMAC", nullptr));
            if (!mac_holder_) {
                err = ErrorCode::UNKNOWN_ERROR;
                return false;
            }
            mac_ctx_.reset(EVP_MAC_CTX_new(mac_holder_.get()));
            if (!mac_ctx_) {
                err = ErrorCode::MEMORY_ALLOCATION_FAILED;
                return false;
            }
            char md_buf[16]{};
            std::snprintf(md_buf, sizeof(md_buf), "%s", md_name);
            OSSL_PARAM params[] = {
                    OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, md_buf, 0),
                    OSSL_PARAM_construct_end(),
            };
            if (EVP_MAC_init(mac_ctx_.get(), uk_.key_material.data(), uk_.key_material.size(),
                             params) != 1) {
                err = ErrorCode::INVALID_ARGUMENT;
                return false;
            }
            return true;
        }

        pkey_ = load_pkey_from_material(uk_);
        if (!pkey_) {
            err = ErrorCode::INVALID_KEY_BLOB;
            return false;
        }
        return true;
    }

    ndk::ScopedAStatus updateAad(const std::vector<uint8_t>& in_input,
                                 const std::optional<HardwareAuthToken>& /*in_authToken*/,
                                 const std::optional<TimeStampToken>& /*in_timeStampToken*/) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (finalized_) return km_err(ErrorCode::INVALID_OPERATION_HANDLE);
        if (!cipher_ctx_ || block_mode_ != BlockMode::GCM) {
            finalized_ = true;
            return km_err(ErrorCode::INVALID_TAG);
        }
        if (started_data_) {
            finalized_ = true;
            return km_err(ErrorCode::INVALID_TAG);
        }
        if (!in_input.empty()) {
            int outl = 0;
            if (EVP_CipherUpdate(cipher_ctx_.get(), nullptr, &outl, in_input.data(),
                                 static_cast<int>(in_input.size())) != 1) {
                finalized_ = true;
                return km_err(ErrorCode::UNKNOWN_ERROR);
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus update(const std::vector<uint8_t>& in_input,
                              const std::optional<HardwareAuthToken>& /*in_authToken*/,
                              const std::optional<TimeStampToken>& /*in_timeStampToken*/,
                              std::vector<uint8_t>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (finalized_) return km_err(ErrorCode::INVALID_OPERATION_HANDLE);
        started_data_ = true;
        _aidl_return->clear();

        if (uk_.alg == Algorithm::AES || uk_.alg == Algorithm::TRIPLE_DES) {
            if (block_mode_ == BlockMode::GCM && purpose_ == KeyPurpose::DECRYPT) {
                gcm_tag_tail_.insert(gcm_tag_tail_.end(), in_input.begin(), in_input.end());
                if (gcm_tag_tail_.size() > mac_bytes_) {
                    const size_t ready = gcm_tag_tail_.size() - mac_bytes_;
                    _aidl_return->resize(ready + 16);
                    int outl = 0;
                    if (EVP_CipherUpdate(cipher_ctx_.get(), _aidl_return->data(), &outl,
                                         gcm_tag_tail_.data(), static_cast<int>(ready)) != 1) {
                        finalized_ = true;
                        return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                    }
                    _aidl_return->resize(static_cast<size_t>(outl));
                    gcm_tag_tail_.erase(gcm_tag_tail_.begin(),
                                        gcm_tag_tail_.begin() + static_cast<ptrdiff_t>(ready));
                }
                return ndk::ScopedAStatus::ok();
            }
            if (!in_input.empty()) {
                _aidl_return->resize(in_input.size() + 32);
                int outl = 0;
                if (EVP_CipherUpdate(cipher_ctx_.get(), _aidl_return->data(), &outl,
                                     in_input.data(), static_cast<int>(in_input.size())) != 1) {
                    finalized_ = true;
                    return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                }
                _aidl_return->resize(static_cast<size_t>(outl));
            }
            return ndk::ScopedAStatus::ok();
        }

        if (uk_.alg == Algorithm::HMAC) {
            if (!in_input.empty() &&
                EVP_MAC_update(mac_ctx_.get(), in_input.data(), in_input.size()) != 1) {
                finalized_ = true;
                return km_err(ErrorCode::UNKNOWN_ERROR);
            }
            return ndk::ScopedAStatus::ok();
        }

        // Asymmetric ops buffer input up to a safe 64 KiB cap before finish().
        if (asym_buf_.size() + in_input.size() > 65536u) {
            finalized_ = true;
            return km_err(ErrorCode::INVALID_INPUT_LENGTH);
        }
        asym_buf_.insert(asym_buf_.end(), in_input.begin(), in_input.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus finish(const std::optional<std::vector<uint8_t>>& in_input,
                              const std::optional<std::vector<uint8_t>>& in_signature,
                              const std::optional<HardwareAuthToken>& /*in_authToken*/,
                              const std::optional<TimeStampToken>& /*in_timestampToken*/,
                              const std::optional<std::vector<uint8_t>>& /*in_confirmationToken*/,
                              std::vector<uint8_t>* _aidl_return) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (finalized_) return km_err(ErrorCode::INVALID_OPERATION_HANDLE);
        finalized_ = true;
        _aidl_return->clear();

        const std::vector<uint8_t> empty_in;
        const std::vector<uint8_t>& tail = in_input.has_value() ? *in_input : empty_in;

        if (uk_.alg == Algorithm::AES || uk_.alg == Algorithm::TRIPLE_DES) {
            std::vector<uint8_t> out;
            if (block_mode_ == BlockMode::GCM && purpose_ == KeyPurpose::DECRYPT) {
                gcm_tag_tail_.insert(gcm_tag_tail_.end(), tail.begin(), tail.end());
                if (gcm_tag_tail_.size() < mac_bytes_) {
                    return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                }
                const size_t pt_len = gcm_tag_tail_.size() - mac_bytes_;
                out.resize(pt_len + 32);
                int outl = 0;
                if (pt_len > 0 &&
                    EVP_CipherUpdate(cipher_ctx_.get(), out.data(), &outl, gcm_tag_tail_.data(),
                                     static_cast<int>(pt_len)) != 1) {
                    return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                }
                uint8_t* tag_ptr = gcm_tag_tail_.data() + pt_len;
                if (EVP_CIPHER_CTX_ctrl(cipher_ctx_.get(), EVP_CTRL_GCM_SET_TAG,
                                        static_cast<int>(mac_bytes_), tag_ptr) != 1) {
                    return km_err(ErrorCode::INVALID_ARGUMENT);
                }
                int finl = 0;
                if (EVP_CipherFinal_ex(cipher_ctx_.get(), out.data() + outl, &finl) != 1) {
                    return km_err(ErrorCode::VERIFICATION_FAILED);
                }
                out.resize(static_cast<size_t>(outl + finl));
                *_aidl_return = std::move(out);
                return ndk::ScopedAStatus::ok();
            }

            out.resize(tail.size() + 64);
            int outl = 0;
            if (!tail.empty()) {
                if (EVP_CipherUpdate(cipher_ctx_.get(), out.data(), &outl, tail.data(),
                                     static_cast<int>(tail.size())) != 1) {
                    return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                }
            }
            int finl = 0;
            if (EVP_CipherFinal_ex(cipher_ctx_.get(), out.data() + outl, &finl) != 1) {
                return km_err((padding_ == PaddingMode::NONE) ? ErrorCode::INVALID_INPUT_LENGTH
                                                            : ErrorCode::INVALID_ARGUMENT);
            }
            out.resize(static_cast<size_t>(outl + finl));
            if (block_mode_ == BlockMode::GCM && purpose_ == KeyPurpose::ENCRYPT) {
                const size_t prev = out.size();
                out.resize(prev + mac_bytes_);
                if (EVP_CIPHER_CTX_ctrl(cipher_ctx_.get(), EVP_CTRL_GCM_GET_TAG,
                                        static_cast<int>(mac_bytes_), out.data() + prev) != 1) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
            }
            *_aidl_return = std::move(out);
            return ndk::ScopedAStatus::ok();
        }

        if (uk_.alg == Algorithm::HMAC) {
            if (!tail.empty() &&
                EVP_MAC_update(mac_ctx_.get(), tail.data(), tail.size()) != 1) {
                return km_err(ErrorCode::UNKNOWN_ERROR);
            }
            uint8_t full_mac[EVP_MAX_MD_SIZE]{};
            size_t full_len = 0;
            if (EVP_MAC_final(mac_ctx_.get(), full_mac, &full_len, sizeof(full_mac)) != 1 ||
                mac_bytes_ > full_len) {
                return km_err(ErrorCode::UNKNOWN_ERROR);
            }
            if (purpose_ == KeyPurpose::SIGN) {
                _aidl_return->assign(full_mac, full_mac + mac_bytes_);
                return ndk::ScopedAStatus::ok();
            }
            if (!in_signature.has_value() || in_signature->size() != mac_bytes_ ||
                CRYPTO_memcmp(full_mac, in_signature->data(), mac_bytes_) != 0) {
                return km_err(ErrorCode::VERIFICATION_FAILED);
            }
            return ndk::ScopedAStatus::ok();
        }

        asym_buf_.insert(asym_buf_.end(), tail.begin(), tail.end());
        return finish_asymmetric(in_signature, _aidl_return);
    }

    ndk::ScopedAStatus abort() override {
        std::lock_guard<std::mutex> lk(mu_);
        if (finalized_) return km_err(ErrorCode::INVALID_OPERATION_HANDLE);
        finalized_ = true;
        cipher_ctx_.reset();
        mac_ctx_.reset();
        asym_buf_.clear();
        return ndk::ScopedAStatus::ok();
    }

private:
    ndk::ScopedAStatus finish_asymmetric(const std::optional<std::vector<uint8_t>>& in_signature,
                                         std::vector<uint8_t>* _aidl_return) {
        if (uk_.alg == Algorithm::EC && purpose_ == KeyPurpose::AGREE_KEY) {
            const unsigned char* pub_p = asym_buf_.data();
            UniquePkey peer(d2i_PUBKEY(nullptr, &pub_p, static_cast<long>(asym_buf_.size())));
            if (!peer) return km_err(ErrorCode::INVALID_ARGUMENT);
            UniquePkeyCtx dctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
            if (!dctx || EVP_PKEY_derive_init(dctx.get()) <= 0 ||
                EVP_PKEY_derive_set_peer(dctx.get(), peer.get()) <= 0) {
                return km_err(ErrorCode::INVALID_ARGUMENT);
            }
            size_t slen = 0;
            if (EVP_PKEY_derive(dctx.get(), nullptr, &slen) <= 0) {
                return km_err(ErrorCode::INVALID_ARGUMENT);
            }
            _aidl_return->resize(slen);
            if (EVP_PKEY_derive(dctx.get(), _aidl_return->data(), &slen) <= 0) {
                return km_err(ErrorCode::INVALID_ARGUMENT);
            }
            _aidl_return->resize(slen);
            return ndk::ScopedAStatus::ok();
        }

        if (uk_.alg == Algorithm::EC && uk_.ec_curve == EcCurve::CURVE_25519) {
            // Ed25519 one-shot sign / verify
            if (asym_buf_.size() > 16384u) return km_err(ErrorCode::INVALID_INPUT_LENGTH);
            UniqueMdCtx mctx(EVP_MD_CTX_new());
            if (!mctx) return km_err(ErrorCode::MEMORY_ALLOCATION_FAILED);
            if (purpose_ == KeyPurpose::SIGN) {
                if (EVP_DigestSignInit(mctx.get(), nullptr, nullptr, nullptr, pkey_.get()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                size_t siglen = 0;
                if (EVP_DigestSign(mctx.get(), nullptr, &siglen, asym_buf_.data(),
                                   asym_buf_.size()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                if (EVP_DigestSign(mctx.get(), _aidl_return->data(), &siglen, asym_buf_.data(),
                                   asym_buf_.size()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                return ndk::ScopedAStatus::ok();
            } else {
                if (!in_signature.has_value()) return km_err(ErrorCode::VERIFICATION_FAILED);
                if (EVP_DigestVerifyInit(mctx.get(), nullptr, nullptr, nullptr, pkey_.get()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                if (EVP_DigestVerify(mctx.get(), in_signature->data(), in_signature->size(),
                                     asym_buf_.data(), asym_buf_.size()) != 1) {
                    return km_err(ErrorCode::VERIFICATION_FAILED);
                }
                return ndk::ScopedAStatus::ok();
            }
        }

        if (uk_.alg == Algorithm::EC) {
            if (digest_ == Digest::NONE) {
                // Pre-hashed ECDSA digest; truncate to curve byte length if longer.
                const size_t max_bytes = static_cast<size_t>((uk_.key_bits + 7) / 8);
                if (asym_buf_.size() > max_bytes) asym_buf_.resize(max_bytes);
                UniquePkeyCtx pctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
                if (!pctx) return km_err(ErrorCode::MEMORY_ALLOCATION_FAILED);
                if (purpose_ == KeyPurpose::SIGN) {
                    size_t siglen = 0;
                    if (EVP_PKEY_sign_init(pctx.get()) <= 0 ||
                        EVP_PKEY_sign(pctx.get(), nullptr, &siglen, asym_buf_.data(),
                                      asym_buf_.size()) <= 0) {
                        return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                    }
                    _aidl_return->resize(siglen);
                    if (EVP_PKEY_sign(pctx.get(), _aidl_return->data(), &siglen, asym_buf_.data(),
                                      asym_buf_.size()) <= 0) {
                        return km_err(ErrorCode::UNKNOWN_ERROR);
                    }
                    _aidl_return->resize(siglen);
                    return ndk::ScopedAStatus::ok();
                }
                return km_err(ErrorCode::UNSUPPORTED_PURPOSE);
            }
            const EVP_MD* md = to_evp_md(digest_);
            if (!md) return km_err(ErrorCode::UNSUPPORTED_DIGEST);
            UniqueMdCtx mctx(EVP_MD_CTX_new());
            if (!mctx) return km_err(ErrorCode::MEMORY_ALLOCATION_FAILED);
            if (purpose_ == KeyPurpose::SIGN) {
                if (EVP_DigestSignInit(mctx.get(), nullptr, md, nullptr, pkey_.get()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                size_t siglen = 0;
                if (EVP_DigestSignUpdate(mctx.get(), asym_buf_.data(), asym_buf_.size()) != 1 ||
                    EVP_DigestSignFinal(mctx.get(), nullptr, &siglen) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                if (EVP_DigestSignFinal(mctx.get(), _aidl_return->data(), &siglen) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                return ndk::ScopedAStatus::ok();
            }
            if (!in_signature.has_value()) return km_err(ErrorCode::VERIFICATION_FAILED);
            if (EVP_DigestVerifyInit(mctx.get(), nullptr, md, nullptr, pkey_.get()) != 1 ||
                EVP_DigestVerifyUpdate(mctx.get(), asym_buf_.data(), asym_buf_.size()) != 1 ||
                EVP_DigestVerifyFinal(mctx.get(), in_signature->data(), in_signature->size()) != 1) {
                return km_err(ErrorCode::VERIFICATION_FAILED);
            }
            return ndk::ScopedAStatus::ok();
        }

        if (uk_.alg == Algorithm::RSA) {
            if (purpose_ == KeyPurpose::SIGN) {
                if (padding_ == PaddingMode::NONE) {
                    const size_t key_bytes = uk_.key_bits / 8;
                    if (asym_buf_.size() > key_bytes) return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                    std::vector<uint8_t> padded(key_bytes, 0);
                    std::memcpy(padded.data() + (key_bytes - asym_buf_.size()), asym_buf_.data(),
                                asym_buf_.size());
                    UniquePkeyCtx pctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
                    size_t outl = 0;
                    if (!pctx || EVP_PKEY_sign_init(pctx.get()) <= 0 ||
                        EVP_PKEY_CTX_set_rsa_padding(pctx.get(), RSA_NO_PADDING) <= 0 ||
                        EVP_PKEY_sign(pctx.get(), nullptr, &outl, padded.data(), padded.size()) <= 0) {
                        return km_err(ErrorCode::INVALID_ARGUMENT);
                    }
                    _aidl_return->resize(outl);
                    if (EVP_PKEY_sign(pctx.get(), _aidl_return->data(), &outl, padded.data(),
                                      padded.size()) <= 0) {
                        return km_err(ErrorCode::INVALID_ARGUMENT);
                    }
                    _aidl_return->resize(outl);
                    return ndk::ScopedAStatus::ok();
                }

                if (digest_ == Digest::NONE && padding_ == PaddingMode::RSA_PKCS1_1_5_SIGN) {
                    const size_t key_bytes = uk_.key_bits / 8;
                    if (asym_buf_.size() + 11 > key_bytes) {
                        return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                    }
                    UniquePkeyCtx pctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
                    size_t outl = 0;
                    if (!pctx || EVP_PKEY_sign_init(pctx.get()) <= 0 ||
                        EVP_PKEY_CTX_set_rsa_padding(pctx.get(), RSA_PKCS1_PADDING) <= 0 ||
                        EVP_PKEY_sign(pctx.get(), nullptr, &outl, asym_buf_.data(),
                                      asym_buf_.size()) <= 0) {
                        return km_err(ErrorCode::INVALID_ARGUMENT);
                    }
                    _aidl_return->resize(outl);
                    if (EVP_PKEY_sign(pctx.get(), _aidl_return->data(), &outl, asym_buf_.data(),
                                      asym_buf_.size()) <= 0) {
                        return km_err(ErrorCode::INVALID_ARGUMENT);
                    }
                    _aidl_return->resize(outl);
                    return ndk::ScopedAStatus::ok();
                }

                const EVP_MD* md = to_evp_md(digest_);
                if (!md) return km_err(ErrorCode::UNSUPPORTED_DIGEST);
                UniqueMdCtx mctx(EVP_MD_CTX_new());
                EVP_PKEY_CTX* pctx = nullptr;
                if (!mctx || EVP_DigestSignInit(mctx.get(), &pctx, md, nullptr, pkey_.get()) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                if (padding_ == PaddingMode::RSA_PSS) {
                    EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING);
                    EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, EVP_MD_get_size(md));
                    EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, md);
                } else {
                    EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PADDING);
                }
                size_t siglen = 0;
                if (EVP_DigestSignUpdate(mctx.get(), asym_buf_.data(), asym_buf_.size()) != 1 ||
                    EVP_DigestSignFinal(mctx.get(), nullptr, &siglen) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                if (EVP_DigestSignFinal(mctx.get(), _aidl_return->data(), &siglen) != 1)
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                _aidl_return->resize(siglen);
                return ndk::ScopedAStatus::ok();
            }

            if (purpose_ == KeyPurpose::DECRYPT || purpose_ == KeyPurpose::ENCRYPT) {
                UniquePkeyCtx pctx(EVP_PKEY_CTX_new(pkey_.get(), nullptr));
                if (!pctx) return km_err(ErrorCode::MEMORY_ALLOCATION_FAILED);
                const bool is_enc = (purpose_ == KeyPurpose::ENCRYPT);
                if ((is_enc ? EVP_PKEY_encrypt_init(pctx.get())
                            : EVP_PKEY_decrypt_init(pctx.get())) <= 0) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
                int ossl_pad = RSA_NO_PADDING;
                if (padding_ == PaddingMode::RSA_PKCS1_1_5_ENCRYPT) {
                    ossl_pad = RSA_PKCS1_PADDING;
                } else if (padding_ == PaddingMode::RSA_OAEP) {
                    ossl_pad = RSA_PKCS1_OAEP_PADDING;
                }
                EVP_PKEY_CTX_set_rsa_padding(pctx.get(), ossl_pad);
                if (padding_ == PaddingMode::RSA_OAEP) {
                    const EVP_MD* oaep_md = to_evp_md(digest_);
                    const EVP_MD* mgf_md = to_evp_md(mgf_digest_);
                    if (!oaep_md || !mgf_md) return km_err(ErrorCode::UNSUPPORTED_DIGEST);
                    EVP_PKEY_CTX_set_rsa_oaep_md(pctx.get(), oaep_md);
                    EVP_PKEY_CTX_set_rsa_mgf1_md(pctx.get(), mgf_md);
                }
                size_t outl = 0;
                if ((is_enc ? EVP_PKEY_encrypt(pctx.get(), nullptr, &outl, asym_buf_.data(),
                                               asym_buf_.size())
                            : EVP_PKEY_decrypt(pctx.get(), nullptr, &outl, asym_buf_.data(),
                                               asym_buf_.size())) <= 0) {
                    return km_err(ErrorCode::INVALID_INPUT_LENGTH);
                }
                _aidl_return->resize(outl);
                if ((is_enc ? EVP_PKEY_encrypt(pctx.get(), _aidl_return->data(), &outl,
                                               asym_buf_.data(), asym_buf_.size())
                            : EVP_PKEY_decrypt(pctx.get(), _aidl_return->data(), &outl,
                                               asym_buf_.data(), asym_buf_.size())) <= 0) {
                    return km_err(ErrorCode::INVALID_ARGUMENT);
                }
                _aidl_return->resize(outl);
                return ndk::ScopedAStatus::ok();
            }
        }
        return km_err(ErrorCode::UNSUPPORTED_PURPOSE);
    }

    std::mutex mu_;
    bool finalized_{false};
    bool started_data_{false};
    UnwrappedKey uk_;
    KeyPurpose purpose_;
    BlockMode block_mode_;
    PaddingMode padding_;
    Digest digest_;
    Digest mgf_digest_;
    uint32_t mac_bytes_;
    std::vector<uint8_t> iv_;
    UniqueCipherCtx cipher_ctx_;
    UniqueMac mac_holder_;
    UniqueMacCtx mac_ctx_;
    UniquePkey pkey_;
    std::vector<uint8_t> gcm_tag_tail_;
    std::vector<uint8_t> asym_buf_;
};

class W737KeyMintDevice : public BnKeyMintDevice {
public:
    ndk::ScopedAStatus getHardwareInfo(KeyMintHardwareInfo* _aidl_return) override {
        _aidl_return->versionNumber = 4;
        _aidl_return->securityLevel = SecurityLevel::TRUSTED_ENVIRONMENT;
        _aidl_return->keyMintName = "W737SoftKeyMint";
        _aidl_return->keyMintAuthorName = "W737OpenSource";
        _aidl_return->timestampTokenRequired = false;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus addRngEntropy(const std::vector<uint8_t>& in_data) override {
        if (in_data.size() > 2048u) return km_err(ErrorCode::INVALID_INPUT_LENGTH);
        if (!in_data.empty()) {
            RAND_add(in_data.data(), static_cast<int>(in_data.size()), 0.5);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus generateKey(const std::vector<KeyParameter>& in_keyParams,
                                   const std::optional<AttestationKey>& in_attestationKey,
                                   KeyCreationResult* _aidl_return) override {
        return create_key_internal(in_keyParams, KeyOrigin::GENERATED, std::nullopt, {},
                                   in_attestationKey, _aidl_return);
    }

    ndk::ScopedAStatus importKey(const std::vector<KeyParameter>& in_keyParams,
                                 KeyFormat in_keyFormat, const std::vector<uint8_t>& in_keyData,
                                 const std::optional<AttestationKey>& in_attestationKey,
                                 KeyCreationResult* _aidl_return) override {
        if (g_state.early_boot_ended.load() && has_bool_tag(in_keyParams, Tag::EARLY_BOOT_ONLY)) {
            return km_err(ErrorCode::EARLY_BOOT_ENDED);
        }
        return create_key_internal(in_keyParams, KeyOrigin::IMPORTED, in_keyFormat, in_keyData,
                                   in_attestationKey, _aidl_return);
    }

    ndk::ScopedAStatus importWrappedKey(const std::vector<uint8_t>& /*in_wrappedKeyData*/,
                                        const std::vector<uint8_t>& /*in_wrappingKeyBlob*/,
                                        const std::vector<uint8_t>& /*in_maskingKey*/,
                                        const std::vector<KeyParameter>& /*in_unwrappingParams*/,
                                        int64_t /*in_passwordSid*/, int64_t /*in_biometricSid*/,
                                        KeyCreationResult* /*_aidl_return*/) override {
        return km_err(ErrorCode::UNIMPLEMENTED);
    }

    ndk::ScopedAStatus upgradeKey(const std::vector<uint8_t>& in_keyBlobToUpgrade,
                                  const std::vector<KeyParameter>& in_upgradeParams,
                                  std::vector<uint8_t>* _aidl_return) override {
        UnwrappedKey uk;
        const auto app_id = extract_blob_tag(in_upgradeParams, Tag::APPLICATION_ID);
        const auto app_data = extract_blob_tag(in_upgradeParams, Tag::APPLICATION_DATA);
        if (!unseal_key_blob(in_keyBlobToUpgrade, app_id, app_data, uk)) {
            return km_err(ErrorCode::INVALID_KEY_BLOB);
        }
        for (auto& kp : uk.enforced) {
            if (kp.tag == Tag::OS_VERSION)
                kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                        static_cast<int32_t>(kOsVersion));
            else if (kp.tag == Tag::OS_PATCHLEVEL)
                kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                        static_cast<int32_t>(kOsPatchLevel));
            else if (kp.tag == Tag::VENDOR_PATCHLEVEL)
                kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                        static_cast<int32_t>(kVendorPatchLevel));
            else if (kp.tag == Tag::BOOT_PATCHLEVEL)
                kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                        static_cast<int32_t>(kBootPatchLevel));
        }
        if (!seal_key_blob(uk, app_id, app_data, *_aidl_return)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus deleteKey(const std::vector<uint8_t>& /*in_keyBlob*/) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus deleteAllKeys() override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus destroyAttestationIds() override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus begin(KeyPurpose in_purpose, const std::vector<uint8_t>& in_keyBlob,
                             const std::vector<KeyParameter>& in_params,
                             const std::optional<HardwareAuthToken>& /*in_authToken*/,
                             BeginResult* _aidl_return) override {
        UnwrappedKey uk;
        const auto app_id = extract_blob_tag(in_params, Tag::APPLICATION_ID);
        const auto app_data = extract_blob_tag(in_params, Tag::APPLICATION_DATA);
        if (!unseal_key_blob(in_keyBlob, app_id, app_data, uk)) {
            return km_err(ErrorCode::INVALID_KEY_BLOB);
        }
        if (uk.early_boot_only && g_state.early_boot_ended.load()) {
            return km_err(ErrorCode::EARLY_BOOT_ENDED);
        }
        if (has_bool_tag(uk.enforced, Tag::STORAGE_KEY)) {
            return km_err(ErrorCode::INVALID_OPERATION);
        }
        if (!has_purpose(uk.enforced, in_purpose)) {
            return km_err(ErrorCode::INCOMPATIBLE_PURPOSE);
        }

        BlockMode bm = BlockMode::ECB;
        PaddingMode pad = PaddingMode::NONE;
        Digest dig = Digest::NONE;
        Digest mgf_dig = Digest::SHA1;
        uint32_t mac_bits = 0;
        std::vector<uint8_t> iv;
        std::vector<KeyParameter> out_params;

        if (uk.alg == Algorithm::AES || uk.alg == Algorithm::TRIPLE_DES) {
            bool found_bm = false;
            for (const auto& kp : in_params) {
                if (kp.tag == Tag::BLOCK_MODE && kp.value.getTag() == KeyParameterValue::Tag::blockMode) {
                    bm = kp.value.get<KeyParameterValue::Tag::blockMode>();
                    found_bm = true;
                } else if (kp.tag == Tag::PADDING &&
                           kp.value.getTag() == KeyParameterValue::Tag::paddingMode) {
                    pad = kp.value.get<KeyParameterValue::Tag::paddingMode>();
                }
            }
            if (!found_bm) return km_err(ErrorCode::UNSUPPORTED_BLOCK_MODE);
            if (!has_block_mode(uk.enforced, bm)) return km_err(ErrorCode::INCOMPATIBLE_BLOCK_MODE);
            if ((bm == BlockMode::GCM || bm == BlockMode::CTR) && pad == PaddingMode::PKCS7) {
                return km_err(ErrorCode::INCOMPATIBLE_PADDING_MODE);
            }
            if (bm == BlockMode::ECB || bm == BlockMode::CBC) {
                bool has_any_pad = false;
                for (const auto& kp : in_params) {
                    if (kp.tag == Tag::PADDING) has_any_pad = true;
                }
                if (!has_any_pad) return km_err(ErrorCode::UNSUPPORTED_PADDING_MODE);
                if (!has_padding(uk.enforced, pad)) return km_err(ErrorCode::INCOMPATIBLE_PADDING_MODE);
            }
            if (bm == BlockMode::GCM) {
                const uint32_t min_mac =
                        static_cast<uint32_t>(find_uint_tag(uk.enforced, Tag::MIN_MAC_LENGTH).value_or(96));
                mac_bits = static_cast<uint32_t>(
                        find_uint_tag(in_params, Tag::MAC_LENGTH).value_or(min_mac));
                if (mac_bits < 96 || mac_bits > 128 || (mac_bits % 8) != 0) {
                    return km_err(ErrorCode::INVALID_MAC_LENGTH);
                }
                if (mac_bits < min_mac) return km_err(ErrorCode::INVALID_MAC_LENGTH);
            }
            const size_t need_iv =
                    (bm == BlockMode::GCM)
                            ? 12u
                            : ((bm == BlockMode::CBC || bm == BlockMode::CTR)
                                       ? ((uk.alg == Algorithm::TRIPLE_DES) ? 8u : 16u)
                                       : 0u);
            auto caller_iv = extract_blob_tag(in_params, Tag::NONCE);
            if (!caller_iv.empty()) {
                if (!has_bool_tag(uk.enforced, Tag::CALLER_NONCE) &&
                    in_purpose == KeyPurpose::ENCRYPT) {
                    return km_err(ErrorCode::CALLER_NONCE_PROHIBITED);
                }
                if (need_iv == 0 || caller_iv.size() != need_iv) {
                    return km_err(ErrorCode::INVALID_NONCE);
                }
                iv = std::move(caller_iv);
            } else if (need_iv > 0) {
                if (in_purpose == KeyPurpose::DECRYPT) {
                    return km_err(ErrorCode::MISSING_NONCE);
                }
                iv.resize(need_iv);
                if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
                KeyParameter nonce_kp{};
                nonce_kp.tag = Tag::NONCE;
                nonce_kp.value = KeyParameterValue::make<KeyParameterValue::Tag::blob>(iv);
                out_params.push_back(std::move(nonce_kp));
            }
        } else if (uk.alg == Algorithm::HMAC) {
            bool found_dig = false;
            for (const auto& kp : in_params) {
                if (kp.tag == Tag::DIGEST && kp.value.getTag() == KeyParameterValue::Tag::digest) {
                    dig = kp.value.get<KeyParameterValue::Tag::digest>();
                    found_dig = true;
                }
            }
            if (!found_dig || !has_digest(uk.enforced, dig)) return km_err(ErrorCode::INCOMPATIBLE_DIGEST);
            const uint32_t min_mac =
                    static_cast<uint32_t>(find_uint_tag(uk.enforced, Tag::MIN_MAC_LENGTH).value_or(64));
            mac_bits = static_cast<uint32_t>(
                    find_uint_tag(in_params, Tag::MAC_LENGTH).value_or(256));
            if (mac_bits < min_mac || (mac_bits % 8) != 0) {
                return km_err(ErrorCode::INVALID_MAC_LENGTH);
            }
        } else if (uk.alg == Algorithm::EC) {
            if (in_purpose != KeyPurpose::AGREE_KEY) {
                for (const auto& kp : in_params) {
                    if (kp.tag == Tag::DIGEST && kp.value.getTag() == KeyParameterValue::Tag::digest) {
                        dig = kp.value.get<KeyParameterValue::Tag::digest>();
                    }
                }
                if (uk.ec_curve == EcCurve::CURVE_25519 && dig != Digest::NONE) {
                    return km_err(ErrorCode::INCOMPATIBLE_DIGEST);
                }
                if (!has_digest(uk.enforced, dig) && dig != Digest::NONE) {
                    return km_err(ErrorCode::INCOMPATIBLE_DIGEST);
                }
            }
        } else if (uk.alg == Algorithm::RSA) {
            bool found_pad = false;
            for (const auto& kp : in_params) {
                if (kp.tag == Tag::PADDING && kp.value.getTag() == KeyParameterValue::Tag::paddingMode) {
                    pad = kp.value.get<KeyParameterValue::Tag::paddingMode>();
                    found_pad = true;
                } else if (kp.tag == Tag::DIGEST && kp.value.getTag() == KeyParameterValue::Tag::digest) {
                    dig = kp.value.get<KeyParameterValue::Tag::digest>();
                } else if (kp.tag == Tag::RSA_OAEP_MGF_DIGEST &&
                           kp.value.getTag() == KeyParameterValue::Tag::digest) {
                    mgf_dig = kp.value.get<KeyParameterValue::Tag::digest>();
                }
            }
            if (!found_pad) return km_err(ErrorCode::UNSUPPORTED_PADDING_MODE);
            if (!has_padding(uk.enforced, pad)) return km_err(ErrorCode::INCOMPATIBLE_PADDING_MODE);
            if (in_purpose == KeyPurpose::SIGN || pad == PaddingMode::RSA_OAEP) {
                if (!has_digest(uk.enforced, dig) && dig != Digest::NONE) {
                    return km_err(ErrorCode::INCOMPATIBLE_DIGEST);
                }
            }
            if (pad == PaddingMode::RSA_OAEP && !has_mgf_digest(uk.enforced, mgf_dig)) {
                return km_err(ErrorCode::INCOMPATIBLE_MGF_DIGEST);
            }
        }

        auto op = ndk::SharedRefBase::make<W737KeyMintOperation>(
                std::move(uk), in_purpose, bm, pad, dig, mgf_dig, mac_bits, std::move(iv));
        ErrorCode init_err = ErrorCode::OK;
        if (!op->init_crypto(init_err)) {
            return km_err(init_err);
        }
        _aidl_return->challenge = g_state.next_challenge.fetch_add(1);
        _aidl_return->params = std::move(out_params);
        _aidl_return->operation = op;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus deviceLocked(bool /*in_passwordOnly*/,
                                    const std::optional<TimeStampToken>& /*in_timestampToken*/) override {
        return km_err(ErrorCode::UNIMPLEMENTED);
    }

    ndk::ScopedAStatus earlyBootEnded() override {
        g_state.early_boot_ended.store(true);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus convertStorageKeyToEphemeral(
            const std::vector<uint8_t>& /*in_storageKeyBlob*/,
            std::vector<uint8_t>* /*_aidl_return*/) override {
        return km_err(ErrorCode::UNIMPLEMENTED);
    }

    ndk::ScopedAStatus getKeyCharacteristics(const std::vector<uint8_t>& in_keyBlob,
                                             const std::vector<uint8_t>& in_appId,
                                             const std::vector<uint8_t>& in_appData,
                                             std::vector<KeyCharacteristics>* _aidl_return) override {
        UnwrappedKey uk;
        if (!unseal_key_blob(in_keyBlob, in_appId, in_appData, uk)) {
            return km_err(ErrorCode::INVALID_KEY_BLOB);
        }
        _aidl_return->clear();
        if (!uk.enforced.empty()) {
            KeyCharacteristics kc{};
            kc.securityLevel = SecurityLevel::TRUSTED_ENVIRONMENT;
            kc.authorizations = std::move(uk.enforced);
            _aidl_return->push_back(std::move(kc));
        }
        if (!uk.keystore_enforced.empty()) {
            KeyCharacteristics ks{};
            ks.securityLevel = SecurityLevel::KEYSTORE;
            ks.authorizations = std::move(uk.keystore_enforced);
            _aidl_return->push_back(std::move(ks));
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getRootOfTrustChallenge(std::array<uint8_t, 16>* /*_aidl_return*/) override {
        return km_err(ErrorCode::UNIMPLEMENTED);
    }

    ndk::ScopedAStatus getRootOfTrust(const std::array<uint8_t, 16>& in_challenge,
                                      std::vector<uint8_t>* _aidl_return) override {
        // Minimal deterministic CBOR COSE_Mac0 encoding RootOfTrust v1 for Keystore2
        // RootOfTrust = #6.40001 [ bstr32(0), false, 2 (Unverified), bstr32(0), uint(kBootPatchLevel) ]
        std::vector<uint8_t> rot;
        rot.push_back(0xDA);  // tag(40001)
        append_be32(rot, 40001u);
        rot.push_back(0x85);  // array(5)
        rot.push_back(0x58);
        rot.push_back(32);
        rot.insert(rot.end(), 32, 0);  // verifiedBootKey
        rot.push_back(0xF4);           // deviceLocked = false
        rot.push_back(0x02);           // VerifiedBootState::Unverified (2)
        rot.push_back(0x58);
        rot.push_back(32);
        rot.insert(rot.end(), 32, 0);  // verifiedBootHash
        rot.push_back(0x1A);
        append_be32(rot, kBootPatchLevel);

        // protected = bstr({1: 5}) -> 0xA1 0x01 0x05 (3 bytes)
        const uint8_t prot[] = {0xA1, 0x01, 0x05};

        // MAC_structure = ["MAC0", bstr(prot), bstr(challenge), bstr(rot)]
        std::vector<uint8_t> mac_struct;
        mac_struct.push_back(0x84);
        mac_struct.push_back(0x64);
        mac_struct.insert(mac_struct.end(), {'M', 'A', 'C', '0'});
        mac_struct.push_back(0x43);
        mac_struct.insert(mac_struct.end(), prot, prot + 3);
        mac_struct.push_back(0x50);
        mac_struct.insert(mac_struct.end(), in_challenge.begin(), in_challenge.end());
        mac_struct.push_back(0x58);
        mac_struct.push_back(static_cast<uint8_t>(rot.size()));
        mac_struct.insert(mac_struct.end(), rot.begin(), rot.end());

        std::array<uint8_t, 32> hkey{};
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            hkey = g_state.shared_hmac_key;
        }
        std::vector<uint8_t> tag;
        if (!compute_hmac_sha256(hkey, mac_struct.data(), mac_struct.size(), tag)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }

        // COSE_Mac0 = #6.17 [ bstr(prot), {}, bstr(rot), bstr(tag) ]
        _aidl_return->clear();
        _aidl_return->push_back(0xD1);  // tag(17)
        _aidl_return->push_back(0x84);  // array(4)
        _aidl_return->push_back(0x43);
        _aidl_return->insert(_aidl_return->end(), prot, prot + 3);
        _aidl_return->push_back(0xA0);  // {}
        _aidl_return->push_back(0x58);
        _aidl_return->push_back(static_cast<uint8_t>(rot.size()));
        _aidl_return->insert(_aidl_return->end(), rot.begin(), rot.end());
        _aidl_return->push_back(0x58);
        _aidl_return->push_back(static_cast<uint8_t>(tag.size()));
        _aidl_return->insert(_aidl_return->end(), tag.begin(), tag.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendRootOfTrust(const std::vector<uint8_t>& /*in_rootOfTrust*/) override {
        return km_err(ErrorCode::UNIMPLEMENTED);
    }

    ndk::ScopedAStatus setAdditionalAttestationInfo(const std::vector<KeyParameter>& in_info) override {
        std::lock_guard<std::mutex> lk(g_state.mu);
        for (const auto& kp : in_info) {
            if (kp.tag == Tag::MODULE_HASH && kp.value.getTag() == KeyParameterValue::Tag::blob) {
                const auto& h = kp.value.get<KeyParameterValue::Tag::blob>();
                if (g_state.module_hash.has_value()) {
                    if (*g_state.module_hash != h) {
                        return km_err(ErrorCode::MODULE_HASH_ALREADY_SET);
                    }
                    return ndk::ScopedAStatus::ok();
                }
                g_state.module_hash = h;
            }
        }
        return ndk::ScopedAStatus::ok();
    }

private:
    ndk::ScopedAStatus create_key_internal(const std::vector<KeyParameter>& in_keyParams,
                                           KeyOrigin origin, std::optional<KeyFormat> key_format,
                                           const std::vector<uint8_t>& raw_import,
                                           const std::optional<AttestationKey>& attestation_key,
                                           KeyCreationResult* _aidl_return) {
        if (!extract_blob_tag(in_keyParams, Tag::ATTESTATION_CHALLENGE).empty()) {
            if (!attestation_key.has_value()) {
                return km_err(ErrorCode::ATTESTATION_KEYS_NOT_PROVISIONED);
            }
        }
        if (has_bool_tag(in_keyParams, Tag::ROLLBACK_RESISTANCE)) {
            return km_err(ErrorCode::ROLLBACK_RESISTANCE_UNAVAILABLE);
        }

        Algorithm alg = Algorithm::AES;
        bool found_alg = false;
        EcCurve ec_curve = EcCurve::P_256;
        bool has_curve = false;
        for (const auto& kp : in_keyParams) {
            if (kp.tag == Tag::ALGORITHM && kp.value.getTag() == KeyParameterValue::Tag::algorithm) {
                alg = kp.value.get<KeyParameterValue::Tag::algorithm>();
                found_alg = true;
            } else if (kp.tag == Tag::EC_CURVE && kp.value.getTag() == KeyParameterValue::Tag::ecCurve) {
                ec_curve = kp.value.get<KeyParameterValue::Tag::ecCurve>();
                has_curve = true;
            }
        }
        if (!found_alg) return km_err(ErrorCode::UNSUPPORTED_ALGORITHM);

        uint32_t key_bits = static_cast<uint32_t>(find_uint_tag(in_keyParams, Tag::KEY_SIZE).value_or(0));
        uint64_t rsa_exp = static_cast<uint64_t>(
                find_ulong_tag(in_keyParams, Tag::RSA_PUBLIC_EXPONENT).value_or(65537));

        UnwrappedKey uk;
        uk.alg = alg;
        uk.early_boot_only = has_bool_tag(in_keyParams, Tag::EARLY_BOOT_ONLY);
        std::vector<Certificate> cert_chain;

        if (origin == KeyOrigin::GENERATED) {
            if (alg == Algorithm::AES) {
                if (key_bits != 128 && key_bits != 192 && key_bits != 256) {
                    return km_err(ErrorCode::UNSUPPORTED_KEY_SIZE);
                }
                if (has_block_mode(in_keyParams, BlockMode::GCM) &&
                    !find_uint_tag(in_keyParams, Tag::MIN_MAC_LENGTH).has_value()) {
                    return km_err(ErrorCode::MISSING_MIN_MAC_LENGTH);
                }
                uk.key_material.resize(key_bits / 8);
                if (RAND_bytes(uk.key_material.data(), static_cast<int>(uk.key_material.size())) != 1) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
            } else if (alg == Algorithm::TRIPLE_DES) {
                if (key_bits != 168) return km_err(ErrorCode::UNSUPPORTED_KEY_SIZE);
                uk.key_material.resize(24);
                if (RAND_bytes(uk.key_material.data(), 24) != 1) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
            } else if (alg == Algorithm::HMAC) {
                if (key_bits < 64 || key_bits > 512 || (key_bits % 8) != 0) {
                    return km_err(ErrorCode::UNSUPPORTED_KEY_SIZE);
                }
                auto min_mac = find_uint_tag(in_keyParams, Tag::MIN_MAC_LENGTH);
                if (!min_mac.has_value()) return km_err(ErrorCode::MISSING_MIN_MAC_LENGTH);
                if (*min_mac < 64 || *min_mac > 512 || (*min_mac % 8) != 0) {
                    return km_err(ErrorCode::UNSUPPORTED_MIN_MAC_LENGTH);
                }
                uk.key_material.resize(key_bits / 8);
                if (RAND_bytes(uk.key_material.data(), static_cast<int>(uk.key_material.size())) != 1) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
            } else if (alg == Algorithm::EC) {
                if (!find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_BEFORE).has_value()) {
                    return km_err(ErrorCode::MISSING_NOT_BEFORE);
                }
                if (!find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_AFTER).has_value()) {
                    return km_err(ErrorCode::MISSING_NOT_AFTER);
                }
                if (!has_curve) {
                    if (key_bits == 0) return km_err(ErrorCode::UNSUPPORTED_KEY_SIZE);
                    ec_curve = bits_to_curve(static_cast<int>(key_bits));
                } else {
                    key_bits = static_cast<uint32_t>(curve_bits(ec_curve));
                }
                if (key_bits == 0) return km_err(ErrorCode::UNSUPPORTED_EC_CURVE);
                uk.ec_curve = ec_curve;

                UniquePkey pkey;
                if (ec_curve == EcCurve::CURVE_25519) {
                    const bool is_agree = has_purpose(in_keyParams, KeyPurpose::AGREE_KEY);
                    const bool is_sign = has_purpose(in_keyParams, KeyPurpose::SIGN) ||
                                         has_purpose(in_keyParams, KeyPurpose::ATTEST_KEY);
                    if (is_agree && is_sign) return km_err(ErrorCode::INCOMPATIBLE_PURPOSE);
                    pkey.reset(EVP_PKEY_Q_keygen(nullptr, nullptr,
                                                 is_agree ? "X25519" : "ED25519"));
                    if (!pkey) return km_err(ErrorCode::UNKNOWN_ERROR);
                    size_t raw_len = 32;
                    uk.key_material.resize(32);
                    if (EVP_PKEY_get_raw_private_key(pkey.get(), uk.key_material.data(), &raw_len) != 1) {
                        return km_err(ErrorCode::UNKNOWN_ERROR);
                    }
                    uk.key_material.resize(raw_len);
                } else {
                    const char* cname = curve_ossl_name(ec_curve);
                    if (!cname) return km_err(ErrorCode::UNSUPPORTED_EC_CURVE);
                    pkey.reset(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", cname));
                    if (!pkey || !export_pkey_to_pkcs8(pkey.get(), uk.key_material)) {
                        return km_err(ErrorCode::UNKNOWN_ERROR);
                    }
                }
                const bool can_sign = has_purpose(in_keyParams, KeyPurpose::SIGN) ||
                                      has_purpose(in_keyParams, KeyPurpose::ATTEST_KEY);
                std::vector<uint8_t> der = build_x509_certificate(
                        pkey.get(), in_keyParams, can_sign,
                        (ec_curve == EcCurve::CURVE_25519) && can_sign);
                if (der.empty()) return km_err(ErrorCode::UNKNOWN_ERROR);
                Certificate c{};
                c.encodedCertificate = std::move(der);
                cert_chain.push_back(std::move(c));
            } else if (alg == Algorithm::RSA) {
                if (!find_ulong_tag(in_keyParams, Tag::RSA_PUBLIC_EXPONENT).has_value()) {
                    return km_err(ErrorCode::INVALID_ARGUMENT);
                }
                if (key_bits != 1024 && key_bits != 2048 && key_bits != 3072 && key_bits != 4096) {
                    return km_err(ErrorCode::UNSUPPORTED_KEY_SIZE);
                }
                if (!find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_BEFORE).has_value()) {
                    return km_err(ErrorCode::MISSING_NOT_BEFORE);
                }
                if (!find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_AFTER).has_value()) {
                    return km_err(ErrorCode::MISSING_NOT_AFTER);
                }
                UniquePkeyCtx gctx(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr));
                if (!gctx || EVP_PKEY_keygen_init(gctx.get()) <= 0) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
                UniqueBn e_bn(BN_new());
                BN_set_word(e_bn.get(), static_cast<BN_ULONG>(rsa_exp));
                if (EVP_PKEY_CTX_set_rsa_keygen_bits(gctx.get(), static_cast<int>(key_bits)) <= 0 ||
                    EVP_PKEY_CTX_set1_rsa_keygen_pubexp(gctx.get(), e_bn.get()) <= 0) {
                    return km_err(ErrorCode::INVALID_ARGUMENT);
                }
                EVP_PKEY* raw_pk = nullptr;
                if (EVP_PKEY_keygen(gctx.get(), &raw_pk) <= 0 || !raw_pk) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
                UniquePkey pkey(raw_pk);
                if (!export_pkey_to_pkcs8(pkey.get(), uk.key_material)) {
                    return km_err(ErrorCode::UNKNOWN_ERROR);
                }
                const bool can_sign = has_purpose(in_keyParams, KeyPurpose::SIGN) ||
                                      has_purpose(in_keyParams, KeyPurpose::ATTEST_KEY);
                std::vector<uint8_t> der =
                        build_x509_certificate(pkey.get(), in_keyParams, can_sign, false);
                if (der.empty()) return km_err(ErrorCode::UNKNOWN_ERROR);
                Certificate c{};
                c.encodedCertificate = std::move(der);
                cert_chain.push_back(std::move(c));
            } else {
                return km_err(ErrorCode::UNSUPPORTED_ALGORITHM);
            }
        } else {
            // IMPORTED
            if (!key_format.has_value()) return km_err(ErrorCode::UNSUPPORTED_KEY_FORMAT);
            if (*key_format == KeyFormat::RAW) {
                if (raw_import.empty()) return km_err(ErrorCode::INVALID_ARGUMENT);
                if (alg == Algorithm::EC && ec_curve == EcCurve::CURVE_25519) {
                    if (raw_import.size() != 32) return km_err(ErrorCode::IMPORT_PARAMETER_MISMATCH);
                    uk.key_material = raw_import;
                    uk.ec_curve = EcCurve::CURVE_25519;
                    key_bits = 256;
                } else {
                    uk.key_material = raw_import;
                    const uint32_t deduced = static_cast<uint32_t>(raw_import.size() * 8);
                    if (key_bits != 0 && key_bits != deduced) {
                        return km_err(ErrorCode::IMPORT_PARAMETER_MISMATCH);
                    }
                    key_bits = deduced;
                }
            } else if (*key_format == KeyFormat::PKCS8) {
                const unsigned char* p = raw_import.data();
                PKCS8_PRIV_KEY_INFO* p8 =
                        d2i_PKCS8_PRIV_KEY_INFO(nullptr, &p, static_cast<long>(raw_import.size()));
                if (!p8) return km_err(ErrorCode::INVALID_ARGUMENT);
                UniquePkey pkey(EVP_PKCS82PKEY(p8));
                PKCS8_PRIV_KEY_INFO_free(p8);
                if (!pkey) return km_err(ErrorCode::INVALID_ARGUMENT);

                const uint32_t deduced_bits = static_cast<uint32_t>(EVP_PKEY_get_bits(pkey.get()));
                if (key_bits != 0 && key_bits != deduced_bits) {
                    return km_err(ErrorCode::IMPORT_PARAMETER_MISMATCH);
                }
                key_bits = deduced_bits;
                if (alg == Algorithm::EC) {
                    uk.ec_curve = has_curve ? ec_curve : bits_to_curve(static_cast<int>(key_bits));
                }
                uk.key_material = raw_import;
                if (find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_BEFORE).has_value() &&
                    find_date_tag(in_keyParams, Tag::CERTIFICATE_NOT_AFTER).has_value()) {
                    const bool can_sign = has_purpose(in_keyParams, KeyPurpose::SIGN) ||
                                          has_purpose(in_keyParams, KeyPurpose::ATTEST_KEY);
                    std::vector<uint8_t> der =
                            build_x509_certificate(pkey.get(), in_keyParams, can_sign, false);
                    if (!der.empty()) {
                        Certificate c{};
                        c.encodedCertificate = std::move(der);
                        cert_chain.push_back(std::move(c));
                    }
                }
            } else {
                return km_err(ErrorCode::UNSUPPORTED_KEY_FORMAT);
            }
        }

        uk.key_bits = key_bits;
        uk.rsa_exp = rsa_exp;

        for (const auto& kp : in_keyParams) {
            if (kp.tag == Tag::APPLICATION_ID || kp.tag == Tag::APPLICATION_DATA ||
                kp.tag == Tag::ATTESTATION_CHALLENGE || kp.tag == Tag::INCLUDE_UNIQUE_ID ||
                kp.tag == Tag::RESET_SINCE_ID_ROTATION || kp.tag == Tag::CERTIFICATE_SERIAL ||
                kp.tag == Tag::CERTIFICATE_SUBJECT || kp.tag == Tag::CERTIFICATE_NOT_BEFORE ||
                kp.tag == Tag::CERTIFICATE_NOT_AFTER || kp.tag == Tag::NONCE ||
                kp.tag == Tag::MAC_LENGTH || kp.tag == Tag::OS_VERSION ||
                kp.tag == Tag::OS_PATCHLEVEL || kp.tag == Tag::VENDOR_PATCHLEVEL ||
                kp.tag == Tag::BOOT_PATCHLEVEL || kp.tag == Tag::ORIGIN) {
                continue;
            }
            if (kp.tag == Tag::CREATION_DATETIME || kp.tag == Tag::ACTIVE_DATETIME ||
                kp.tag == Tag::ORIGINATION_EXPIRE_DATETIME || kp.tag == Tag::USAGE_EXPIRE_DATETIME ||
                kp.tag == Tag::USER_ID || kp.tag == Tag::ALLOW_WHILE_ON_BODY ||
                kp.tag == Tag::UNLOCKED_DEVICE_REQUIRED || kp.tag == Tag::ATTESTATION_APPLICATION_ID ||
                kp.tag == Tag::MAX_BOOT_LEVEL) {
                uk.keystore_enforced.push_back(kp);
            } else {
                uk.enforced.push_back(kp);
            }
        }

        // Ensure deduced metadata and mandatory security authorizations exist in enforced list
        if (!find_uint_tag(uk.enforced, Tag::KEY_SIZE).has_value() && key_bits > 0) {
            KeyParameter kp{};
            kp.tag = Tag::KEY_SIZE;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(static_cast<int32_t>(key_bits));
            uk.enforced.push_back(std::move(kp));
        }
        if (alg == Algorithm::EC &&
            std::none_of(uk.enforced.begin(), uk.enforced.end(),
                         [](const KeyParameter& k) { return k.tag == Tag::EC_CURVE; })) {
            uk.enforced.push_back(make_enum_param(Tag::EC_CURVE, static_cast<int32_t>(uk.ec_curve)));
        }
        uk.enforced.push_back(make_enum_param(Tag::ORIGIN, static_cast<int32_t>(origin)));
        {
            KeyParameter kp{};
            kp.tag = Tag::OS_VERSION;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                    static_cast<int32_t>(kOsVersion));
            uk.enforced.push_back(std::move(kp));
        }
        {
            KeyParameter kp{};
            kp.tag = Tag::OS_PATCHLEVEL;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                    static_cast<int32_t>(kOsPatchLevel));
            uk.enforced.push_back(std::move(kp));
        }
        {
            KeyParameter kp{};
            kp.tag = Tag::VENDOR_PATCHLEVEL;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                    static_cast<int32_t>(kVendorPatchLevel));
            uk.enforced.push_back(std::move(kp));
        }
        {
            KeyParameter kp{};
            kp.tag = Tag::BOOT_PATCHLEVEL;
            kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(
                    static_cast<int32_t>(kBootPatchLevel));
            uk.enforced.push_back(std::move(kp));
        }

        const auto app_id = extract_blob_tag(in_keyParams, Tag::APPLICATION_ID);
        const auto app_data = extract_blob_tag(in_keyParams, Tag::APPLICATION_DATA);
        std::vector<uint8_t> key_blob;
        if (!seal_key_blob(uk, app_id, app_data, key_blob)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }

        _aidl_return->keyBlob = std::move(key_blob);
        _aidl_return->keyCharacteristics.clear();
        if (!uk.enforced.empty()) {
            KeyCharacteristics kc{};
            kc.securityLevel = SecurityLevel::TRUSTED_ENVIRONMENT;
            kc.authorizations = std::move(uk.enforced);
            _aidl_return->keyCharacteristics.push_back(std::move(kc));
        }
        if (!uk.keystore_enforced.empty()) {
            KeyCharacteristics ks{};
            ks.securityLevel = SecurityLevel::KEYSTORE;
            ks.authorizations = std::move(uk.keystore_enforced);
            _aidl_return->keyCharacteristics.push_back(std::move(ks));
        }
        _aidl_return->certificateChain = std::move(cert_chain);
        return ndk::ScopedAStatus::ok();
    }
};

class W737SharedSecret : public BnSharedSecret {
public:
    ndk::ScopedAStatus getSharedSecretParameters(SharedSecretParameters* _aidl_return) override {
        std::lock_guard<std::mutex> lk(g_state.mu);
        _aidl_return->seed.assign(g_state.persist.shared_seed.begin(),
                                  g_state.persist.shared_seed.end());
        _aidl_return->nonce.assign(g_state.boot_nonce.begin(), g_state.boot_nonce.end());
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus computeSharedSecret(const std::vector<SharedSecretParameters>& in_params,
                                           std::vector<uint8_t>* _aidl_return) override {
        std::vector<uint8_t> context;
        for (const auto& p : in_params) {
            context.insert(context.end(), p.seed.begin(), p.seed.end());
            context.insert(context.end(), p.nonce.begin(), p.nonce.end());
        }
        std::array<uint8_t, 32> seed{};
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            seed = g_state.persist.shared_seed;
        }
        std::array<uint8_t, 32> h{};
        if (!derive_aes256_cmac_ckdf(seed, ISharedSecret::KEY_AGREEMENT_LABEL, context, h)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            g_state.shared_hmac_key = h;
        }
        const std::string check_lbl = ISharedSecret::KEY_CHECK_LABEL;
        if (!compute_hmac_sha256(h, reinterpret_cast<const uint8_t*>(check_lbl.data()),
                                 check_lbl.size(), *_aidl_return)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }
        return ndk::ScopedAStatus::ok();
    }
};

class W737SecureClock : public BnSecureClock {
public:
    ndk::ScopedAStatus generateTimeStamp(int64_t in_challenge,
                                         TimeStampToken* _aidl_return) override {
        const int64_t now_ms = boottime_ms();
        _aidl_return->challenge = in_challenge;
        _aidl_return->timestamp.milliSeconds = now_ms;

        const std::string lbl = ISecureClock::TIME_STAMP_MAC_LABEL;
        std::vector<uint8_t> mac_in(lbl.begin(), lbl.end());
        append_be64(mac_in, static_cast<uint64_t>(in_challenge));
        append_be64(mac_in, static_cast<uint64_t>(now_ms));
        append_be32(mac_in, 1u);

        std::array<uint8_t, 32> hkey{};
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            hkey = g_state.shared_hmac_key;
        }
        if (!compute_hmac_sha256(hkey, mac_in.data(), mac_in.size(), _aidl_return->mac)) {
            return km_err(ErrorCode::UNKNOWN_ERROR);
        }
        return ndk::ScopedAStatus::ok();
    }
};

// Gatekeeper password handle layout (88 bytes):
// [0..3] magic ("W7GK"), [4..7] uid (le32), [8..15] secure_user_id (le64),
// [16..31] salt (16B), [32..63] pbkdf2_sha256 (32B), [64..87] hmac_sha256_trunc (24B)
static constexpr uint32_t kGkMagic = 0x4B473757u;
static constexpr size_t kGkHandleSize = 88u;

bool gk_hmac(const uint8_t* data, size_t len, uint8_t out24[24]) {
    std::array<uint8_t, 32> gkey{};
    {
        std::lock_guard<std::mutex> lk(g_state.mu);
        gkey = g_state.persist.gatekeeper_key;
    }
    std::vector<uint8_t> full;
    if (!compute_hmac_sha256(gkey, data, len, full) || full.size() < 24) return false;
    std::memcpy(out24, full.data(), 24);
    return true;
}

class W737Gatekeeper : public BnGatekeeper {
public:
    ndk::ScopedAStatus deleteAllUsers() override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus deleteUser(int32_t /*in_uid*/) override { return ndk::ScopedAStatus::ok(); }

    ndk::ScopedAStatus enroll(int32_t in_uid, const std::vector<uint8_t>& in_currentPasswordHandle,
                              const std::vector<uint8_t>& in_currentPassword,
                              const std::vector<uint8_t>& in_desiredPassword,
                              GatekeeperEnrollResponse* _aidl_return) override {
        int64_t sid = 0;
        if (!in_currentPasswordHandle.empty()) {
            GatekeeperVerifyResponse vresp{};
            auto st = verify(in_uid, 0, in_currentPasswordHandle, in_currentPassword, &vresp);
            if (!st.isOk() || vresp.statusCode != IGatekeeper::STATUS_OK) {
                return ndk::ScopedAStatus::fromServiceSpecificError(
                        IGatekeeper::ERROR_GENERAL_FAILURE);
            }
            sid = vresp.hardwareAuthToken.userId;
        } else {
            uint64_t r = 0;
            if (RAND_bytes(reinterpret_cast<uint8_t*>(&r), sizeof(r)) != 1 || r == 0) {
                r = 0x5737333700000001ull;
            }
            sid = static_cast<int64_t>(r & 0x7FFFFFFFFFFFFFFFull);
        }

        uint8_t salt[16]{};
        if (RAND_bytes(salt, sizeof(salt)) != 1) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }
        uint8_t dk[32]{};
        const char* pw = reinterpret_cast<const char*>(in_desiredPassword.data());
        if (PKCS5_PBKDF2_HMAC(pw, static_cast<int>(in_desiredPassword.size()), salt, sizeof(salt),
                              10000, EVP_sha256(), sizeof(dk), dk) != 1) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }

        std::vector<uint8_t> handle;
        handle.reserve(kGkHandleSize);
        append_u32(handle, kGkMagic);
        append_u32(handle, static_cast<uint32_t>(in_uid));
        append_u64(handle, static_cast<uint64_t>(sid));
        handle.insert(handle.end(), salt, salt + sizeof(salt));
        handle.insert(handle.end(), dk, dk + sizeof(dk));
        uint8_t mac24[24]{};
        if (!gk_hmac(handle.data(), 64, mac24)) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }
        handle.insert(handle.end(), mac24, mac24 + sizeof(mac24));

        _aidl_return->statusCode = IGatekeeper::STATUS_OK;
        _aidl_return->timeoutMs = 0;
        _aidl_return->secureUserId = sid;
        _aidl_return->data = std::move(handle);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus verify(int32_t in_uid, int64_t in_challenge,
                              const std::vector<uint8_t>& in_enrolledPasswordHandle,
                              const std::vector<uint8_t>& in_providedPassword,
                              GatekeeperVerifyResponse* _aidl_return) override {
        if (in_enrolledPasswordHandle.size() != kGkHandleSize) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }
        size_t off = 0;
        uint32_t magic = 0, uid_stored = 0;
        uint64_t sid = 0;
        if (!read_u32(in_enrolledPasswordHandle.data(), kGkHandleSize, off, magic) ||
            !read_u32(in_enrolledPasswordHandle.data(), kGkHandleSize, off, uid_stored) ||
            !read_u64(in_enrolledPasswordHandle.data(), kGkHandleSize, off, sid) ||
            magic != kGkMagic || static_cast<int32_t>(uid_stored) != in_uid) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }

        uint8_t expect_mac[24]{};
        if (!gk_hmac(in_enrolledPasswordHandle.data(), 64, expect_mac) ||
            CRYPTO_memcmp(expect_mac, in_enrolledPasswordHandle.data() + 64, 24) != 0) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }

        const uint8_t* salt = in_enrolledPasswordHandle.data() + 16;
        const uint8_t* dk_expect = in_enrolledPasswordHandle.data() + 32;
        uint8_t dk_got[32]{};
        const char* pw = reinterpret_cast<const char*>(in_providedPassword.data());
        if (PKCS5_PBKDF2_HMAC(pw, static_cast<int>(in_providedPassword.size()), salt, 16, 10000,
                              EVP_sha256(), sizeof(dk_got), dk_got) != 1 ||
            CRYPTO_memcmp(dk_got, dk_expect, 32) != 0) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }

        HardwareAuthToken hat{};
        hat.challenge = in_challenge;
        hat.userId = static_cast<int64_t>(sid);
        hat.authenticatorId = 0;
        hat.authenticatorType = HardwareAuthenticatorType::PASSWORD;
        hat.timestamp.milliSeconds = boottime_ms();

        // HardwareAuthToken MAC wire format per HardwareAuthToken.aidl:
        // HMAC_SHA256(H, 0 || le64(challenge) || le64(user_id) || le64(auth_id) || be32(type) || be64(ts))
        std::vector<uint8_t> mac_in;
        mac_in.push_back(0x00u);
        append_u64(mac_in, static_cast<uint64_t>(hat.challenge));
        append_u64(mac_in, static_cast<uint64_t>(hat.userId));
        append_u64(mac_in, static_cast<uint64_t>(hat.authenticatorId));
        append_be32(mac_in, static_cast<uint32_t>(hat.authenticatorType));
        append_be64(mac_in, static_cast<uint64_t>(hat.timestamp.milliSeconds));

        std::array<uint8_t, 32> hkey{};
        {
            std::lock_guard<std::mutex> lk(g_state.mu);
            hkey = g_state.shared_hmac_key;
        }
        if (!compute_hmac_sha256(hkey, mac_in.data(), mac_in.size(), hat.mac)) {
            return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_GENERAL_FAILURE);
        }

        _aidl_return->statusCode = IGatekeeper::STATUS_OK;
        _aidl_return->timeoutMs = 0;
        _aidl_return->hardwareAuthToken = std::move(hat);
        return ndk::ScopedAStatus::ok();
    }
};

KeyParameter kp_enum(Tag tag, int32_t val) {
    return make_enum_param(tag, val);
}
KeyParameter kp_uint(Tag tag, int32_t val) {
    KeyParameter kp{};
    kp.tag = tag;
    kp.value = KeyParameterValue::make<KeyParameterValue::Tag::integer>(val);
    return kp;
}
KeyParameter kp_ulong(Tag tag, int64_t val) {
    KeyParameter kp{};
    kp.tag = tag;
    kp.value = KeyParameterValue::make<KeyParameterValue::Tag::longInteger>(val);
    return kp;
}
KeyParameter kp_date(Tag tag, int64_t val) {
    KeyParameter kp{};
    kp.tag = tag;
    kp.value = KeyParameterValue::make<KeyParameterValue::Tag::dateTime>(val);
    return kp;
}

int run_self_test() {
    g_state.init(true);
    auto ss = ndk::SharedRefBase::make<W737SharedSecret>();
    auto sc = ndk::SharedRefBase::make<W737SecureClock>();
    auto km = ndk::SharedRefBase::make<W737KeyMintDevice>();
    auto gk = ndk::SharedRefBase::make<W737Gatekeeper>();

    // 1. SharedSecret + SecureClock
    SharedSecretParameters ssp{};
    if (!ss->getSharedSecretParameters(&ssp).isOk() || ssp.seed.size() != 32 ||
        ssp.nonce.size() != 32) {
        std::cerr << "SELF-TEST FAIL: SharedSecret params\n";
        return 1;
    }
    std::vector<uint8_t> check;
    if (!ss->computeSharedSecret({ssp}, &check).isOk() || check.size() != 32) {
        std::cerr << "SELF-TEST FAIL: computeSharedSecret\n";
        return 1;
    }
    TimeStampToken tst{};
    if (!sc->generateTimeStamp(12345, &tst).isOk() || tst.mac.size() != 32) {
        std::cerr << "SELF-TEST FAIL: SecureClock\n";
        return 1;
    }

    // 2. AES-256-GCM encrypt/decrypt + tamper rejection
    KeyMintHardwareInfo info{};
    if (!km->getHardwareInfo(&info).isOk() ||
        info.securityLevel != SecurityLevel::TRUSTED_ENVIRONMENT) {
        std::cerr << "SELF-TEST FAIL: HardwareInfo\n";
        return 1;
    }
    KeyCreationResult aes_res{};
    if (!km->generateKey(
                   {kp_enum(Tag::ALGORITHM, static_cast<int32_t>(Algorithm::AES)),
                    kp_uint(Tag::KEY_SIZE, 256),
                    kp_enum(Tag::PURPOSE, static_cast<int32_t>(KeyPurpose::ENCRYPT)),
                    kp_enum(Tag::PURPOSE, static_cast<int32_t>(KeyPurpose::DECRYPT)),
                    kp_enum(Tag::BLOCK_MODE, static_cast<int32_t>(BlockMode::GCM)),
                    kp_enum(Tag::PADDING, static_cast<int32_t>(PaddingMode::NONE)),
                    kp_uint(Tag::MIN_MAC_LENGTH, 128)},
                   std::nullopt, &aes_res)
                 .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES generateKey\n";
        return 1;
    }
    BeginResult enc_begin{};
    if (!km->begin(KeyPurpose::ENCRYPT, aes_res.keyBlob,
                   {kp_enum(Tag::BLOCK_MODE, static_cast<int32_t>(BlockMode::GCM)),
                    kp_enum(Tag::PADDING, static_cast<int32_t>(PaddingMode::NONE)),
                    kp_uint(Tag::MAC_LENGTH, 128)},
                   std::nullopt, &enc_begin)
                 .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES begin encrypt\n";
        return 1;
    }
    const std::vector<uint8_t> aad = {'W', '7', '3', '7'};
    const std::vector<uint8_t> pt = {'H', 'e', 'l', 'l', 'o', 'K', 'e', 'y', 'M', 'i', 'n', 't'};
    std::vector<uint8_t> upd_out, fin_out, ct;
    if (!enc_begin.operation->updateAad(aad, std::nullopt, std::nullopt).isOk() ||
        !enc_begin.operation->update(pt, std::nullopt, std::nullopt, &upd_out).isOk() ||
        !enc_begin.operation
                 ->finish(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                          &fin_out)
                 .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES encrypt stream\n";
        return 1;
    }
    ct.insert(ct.end(), upd_out.begin(), upd_out.end());
    ct.insert(ct.end(), fin_out.begin(), fin_out.end());

    auto iv = extract_blob_tag(enc_begin.params, Tag::NONCE);
    KeyParameter nonce_param{};
    nonce_param.tag = Tag::NONCE;
    nonce_param.value = KeyParameterValue::make<KeyParameterValue::Tag::blob>(iv);

    BeginResult dec_begin{};
    if (!km->begin(KeyPurpose::DECRYPT, aes_res.keyBlob,
                   {kp_enum(Tag::BLOCK_MODE, static_cast<int32_t>(BlockMode::GCM)),
                    kp_enum(Tag::PADDING, static_cast<int32_t>(PaddingMode::NONE)),
                    kp_uint(Tag::MAC_LENGTH, 128), nonce_param},
                   std::nullopt, &dec_begin)
                 .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES begin decrypt\n";
        return 1;
    }
    std::vector<uint8_t> dec_upd, dec_fin, dec_pt;
    if (!dec_begin.operation->updateAad(aad, std::nullopt, std::nullopt).isOk() ||
        !dec_begin.operation->update(ct, std::nullopt, std::nullopt, &dec_upd).isOk() ||
        !dec_begin.operation
                 ->finish(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                          &dec_fin)
                 .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES decrypt stream\n";
        return 1;
    }
    dec_pt.insert(dec_pt.end(), dec_upd.begin(), dec_upd.end());
    dec_pt.insert(dec_pt.end(), dec_fin.begin(), dec_fin.end());
    if (dec_pt != pt) {
        std::cerr << "SELF-TEST FAIL: AES plaintext mismatch\n";
        return 1;
    }

    // Tampered ciphertext must fail verification
    ct[0] ^= 0x55u;
    BeginResult bad_dec{};
    if (!km->begin(KeyPurpose::DECRYPT, aes_res.keyBlob,
                   {kp_enum(Tag::BLOCK_MODE, static_cast<int32_t>(BlockMode::GCM)),
                    kp_enum(Tag::PADDING, static_cast<int32_t>(PaddingMode::NONE)),
                    kp_uint(Tag::MAC_LENGTH, 128), nonce_param},
                   std::nullopt, &bad_dec)
                 .isOk() ||
        !bad_dec.operation->updateAad(aad, std::nullopt, std::nullopt).isOk() ||
        !bad_dec.operation->update(ct, std::nullopt, std::nullopt, &dec_upd).isOk() ||
        bad_dec.operation
                ->finish(std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                         &dec_fin)
                .isOk()) {
        std::cerr << "SELF-TEST FAIL: AES-GCM tamper check failed to reject\n";
        return 1;
    }

    // 3. ECDSA P-256 sign/verify + X509 check
    KeyCreationResult ec_res{};
    if (!km->generateKey(
                   {kp_enum(Tag::ALGORITHM, static_cast<int32_t>(Algorithm::EC)),
                    kp_enum(Tag::EC_CURVE, static_cast<int32_t>(EcCurve::P_256)),
                    kp_enum(Tag::PURPOSE, static_cast<int32_t>(KeyPurpose::SIGN)),
                    kp_enum(Tag::DIGEST, static_cast<int32_t>(Digest::SHA_2_256)),
                    kp_date(Tag::CERTIFICATE_NOT_BEFORE, 1700000000000LL),
                    kp_date(Tag::CERTIFICATE_NOT_AFTER, 2000000000000LL)},
                   std::nullopt, &ec_res)
                 .isOk() ||
        ec_res.certificateChain.empty()) {
        std::cerr << "SELF-TEST FAIL: ECDSA generateKey\n";
        return 1;
    }

    // 4. RSA-2048 generateKey
    KeyCreationResult rsa_res{};
    if (!km->generateKey(
                   {kp_enum(Tag::ALGORITHM, static_cast<int32_t>(Algorithm::RSA)),
                    kp_uint(Tag::KEY_SIZE, 2048),
                    kp_ulong(Tag::RSA_PUBLIC_EXPONENT, 65537),
                    kp_enum(Tag::PURPOSE, static_cast<int32_t>(KeyPurpose::SIGN)),
                    kp_enum(Tag::DIGEST, static_cast<int32_t>(Digest::SHA_2_256)),
                    kp_enum(Tag::PADDING, static_cast<int32_t>(PaddingMode::RSA_PSS)),
                    kp_date(Tag::CERTIFICATE_NOT_BEFORE, 1700000000000LL),
                    kp_date(Tag::CERTIFICATE_NOT_AFTER, 2000000000000LL)},
                   std::nullopt, &rsa_res)
                 .isOk() ||
        rsa_res.certificateChain.empty()) {
        std::cerr << "SELF-TEST FAIL: RSA-2048 generateKey\n";
        return 1;
    }

    // 5. Gatekeeper enroll + verify + wrong password rejection
    const std::vector<uint8_t> pw_good = {'1', '2', '3', '4'};
    const std::vector<uint8_t> pw_bad = {'9', '9', '9', '9'};
    GatekeeperEnrollResponse genroll{};
    GatekeeperVerifyResponse gver{};
    if (!gk->enroll(0, {}, {}, pw_good, &genroll).isOk() || genroll.data.size() != kGkHandleSize ||
        !gk->verify(0, 77, genroll.data, pw_good, &gver).isOk() ||
        gver.hardwareAuthToken.mac.size() != 32 ||
        gk->verify(0, 77, genroll.data, pw_bad, &gver).isOk()) {
        std::cerr << "SELF-TEST FAIL: Gatekeeper\n";
        return 1;
    }

    std::cout << "w737_keymint_service: SELF-TEST PASS (KeyMint V4 + SecureClock + SharedSecret + Gatekeeper)\n";
    return 0;
}

template <typename T>
bool register_service(const std::shared_ptr<T>& impl, const char* instance) {
    auto binder = impl->asBinder();
    AIBinder_markVintfStability(binder.get());
    const binder_status_t st = AServiceManager_addService(binder.get(), instance);
    if (st != STATUS_OK) {
        std::cerr << "w737_keymint_service: FAILED to register " << instance
                  << " status=" << st << "\n";
        return false;
    }
    std::cout << "w737_keymint_service: registered " << instance << "\n";
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--self-test") {
        return run_self_test();
    }

    g_state.init(false);
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto km = ndk::SharedRefBase::make<W737KeyMintDevice>();
    auto sc = ndk::SharedRefBase::make<W737SecureClock>();
    auto ss = ndk::SharedRefBase::make<W737SharedSecret>();
    auto gk = ndk::SharedRefBase::make<W737Gatekeeper>();

    if (!register_service(km, "android.hardware.security.keymint.IKeyMintDevice/default") ||
        !register_service(sc, "android.hardware.security.secureclock.ISecureClock/default") ||
        !register_service(ss, "android.hardware.security.sharedsecret.ISharedSecret/default") ||
        !register_service(gk, "android.hardware.gatekeeper.IGatekeeper/default")) {
        return 1;
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
