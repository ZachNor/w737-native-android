// SPDX-License-Identifier: BSD-3-Clause
// Limitation: certificates stored in Android Keystore2 are not looked up, so certificate-based
// enterprise networks (EAP-TLS) are unsupported. WPA2-PSK, WPA3-SAE, OWE and open networks
// never reach this file.

#include "certificate_utils.h"

#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

namespace aidl::android::hardware::wifi::supplicant::certificate_utils {

namespace {

struct BioDeleter {
    void operator()(BIO* bio) const { BIO_free(bio); }
};
struct X509Deleter {
    void operator()(X509* cert) const { X509_free(cert); }
};

// wpa_supplicant only understands PEM. Input that is not DER X.509 is returned unchanged.
std::optional<std::vector<uint8_t>> derToPemOrPassthrough(const std::vector<uint8_t>& input) {
    std::unique_ptr<BIO, BioDeleter> pem(BIO_new(BIO_s_mem()));
    if (!pem) return std::nullopt;
    const unsigned char* cur = input.data();
    const unsigned char* const end = cur + input.size();
    while (cur < end) {
        std::unique_ptr<X509, X509Deleter> cert(
                d2i_X509(nullptr, &cur, static_cast<long>(end - cur)));
        if (!cert) return input;
        if (!PEM_write_bio_X509(pem.get(), cert.get())) return std::nullopt;
    }
    char* data = nullptr;
    const long len = BIO_get_mem_data(pem.get(), &data);
    if (len < 0 || (len > 0 && !data)) return std::nullopt;
    return std::vector<uint8_t>(data, data + len);
}

}  // namespace

std::optional<std::vector<uint8_t>> getCertificate(
        const std::string& alias,
        const std::shared_ptr<INonStandardCertCallback>& non_standard_callback) {
    if (!non_standard_callback) {
        wpa_printf(MSG_ERROR, "Certificate callback is not available");
        return std::nullopt;
    }
    std::vector<uint8_t> blob;
    const auto status = non_standard_callback->getBlob(alias, &blob);
    if (!status.isOk()) {
        wpa_printf(MSG_ERROR, "Certificate not found (Keystore2 lookup unsupported), code=%d",
                   status.getServiceSpecificError());
        return std::nullopt;
    }
    return derToPemOrPassthrough(blob);
}

std::optional<std::vector<std::string>> listAliases(
        const std::string& prefix,
        const std::shared_ptr<INonStandardCertCallback>& non_standard_callback) {
    if (!non_standard_callback) {
        wpa_printf(MSG_ERROR, "Certificate callback is not available");
        return std::nullopt;
    }
    std::vector<std::string> aliases;
    if (!non_standard_callback->listAliases(prefix, &aliases).isOk()) {
        wpa_printf(MSG_ERROR, "Unable to retrieve certificate aliases");
        return std::nullopt;
    }
    return aliases;
}

}  // namespace aidl::android::hardware::wifi::supplicant::certificate_utils
