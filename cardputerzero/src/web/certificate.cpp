/* certificate.cpp -- the player's own certificate: nobody vouches for it, so
 * a browser asks once. SPDX-License-Identifier: MIT */
#include "http_server.h"

#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include "esp_log.h"

namespace web {
namespace {

/* Apple's limit for a server's is 825 days. */
constexpr long kDay = 24 * 60 * 60, kDays = 820, kRenewBefore = 14;

template <typename T, void (*F)(T*)> struct Freer { void operator()(T* p) const { F(p); } };
using Cert = std::unique_ptr<X509, Freer<X509, X509_free>>;
using Key = std::unique_ptr<EVP_PKEY, Freer<EVP_PKEY, EVP_PKEY_free>>;

Cert read(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return nullptr;
    Cert c(PEM_read_X509(f, nullptr, nullptr, nullptr));
    Key k(c ? PEM_read_PrivateKey(f, nullptr, nullptr, nullptr) : nullptr);
    std::fclose(f);
    return c && k && X509_check_private_key(c.get(), k.get()) == 1 ? std::move(c) : nullptr;
}

bool add(X509* c, int nid, const std::string& value) {
    X509V3_CTX x;
    X509V3_set_ctx_nodb(&x);
    X509V3_set_ctx(&x, c, c, nullptr, nullptr, 0);
    X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &x, nid, value.c_str());
    const bool ok = e && X509_add_ext(c, e, -1) == 1;
    X509_EXTENSION_free(e);
    return ok;
}

bool make(const std::string& path) {
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    std::string name;
    for (const char* p = host; *p; p++) if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-') name += *p;
    if (name.empty() || name.size() > 48) name = "cardputerzero";

    Key k(EVP_EC_gen("P-256"));
    Cert c(X509_new());
    if (!k || !c) return false;
    uint8_t serial[16];
    if (!random_bytes(serial, sizeof serial)) return false;
    serial[0] &= 0x7f;
    std::unique_ptr<BIGNUM, Freer<BIGNUM, BN_free>> n(BN_bin2bn(serial, sizeof serial, nullptr));
    X509_NAME* who = X509_get_subject_name(c.get());
    const std::string cn = "Defeatist on " + name;
    bool ok = n && BN_to_ASN1_INTEGER(n.get(), X509_get_serialNumber(c.get())) && X509_set_version(c.get(), X509_VERSION_3) == 1 &&
              X509_gmtime_adj(X509_getm_notBefore(c.get()), -kDay) && X509_gmtime_adj(X509_getm_notAfter(c.get()), kDays * kDay) &&
              X509_set_pubkey(c.get(), k.get()) == 1 &&
              X509_NAME_add_entry_by_txt(who, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(cn.c_str()), -1, -1, 0) == 1 &&
              X509_set_issuer_name(c.get(), who) == 1 && add(c.get(), NID_basic_constraints, "critical,CA:FALSE") &&
              add(c.get(), NID_key_usage, "critical,digitalSignature") && add(c.get(), NID_ext_key_usage, "serverAuth") &&
              add(c.get(), NID_subject_alt_name, "DNS:" + name + ",DNS:" + name + ".local") && X509_sign(c.get(), k.get(), EVP_sha256()) > 0;
    if (!ok) return false;

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".new";
    unlink(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    FILE* f = fd < 0 ? nullptr : fdopen(fd, "w");
    if (!f) return false;
    ok = PEM_write_X509(f, c.get()) == 1 && PEM_write_PrivateKey(f, k.get(), nullptr, nullptr, 0, nullptr, nullptr) == 1 &&
         std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (std::fclose(f) != 0 || !ok) return false;
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

} // namespace

bool certificate(const std::string& path, std::string& print) {
    Cert c = read(path);
    time_t soon = std::time(nullptr) + kRenewBefore * kDay;
    if (c && X509_cmp_time(X509_get0_notAfter(c.get()), &soon) < 0) c = nullptr;
    if (!c) {
        if (!make(path)) {
            ESP_LOGW("web", "%s cannot be made", path.c_str());
            return false;
        }
        c = read(path);
    }
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    if (!c || X509_digest(c.get(), EVP_sha256(), hash, &n) != 1) return false;
    print.clear();
    for (int i = 0; i < 8; i++) {
        char b[4];
        std::snprintf(b, sizeof b, i ? ":%02X" : "%02X", hash[i]);
        print += b;
    }
    return true;
}

bool random_bytes(uint8_t* out, size_t n) { return RAND_bytes(out, static_cast<int>(n)) == 1; }

bool sha256(const void* in, size_t n, uint8_t out[32]) {
    unsigned got = 0;
    return EVP_Digest(in, n, out, &got, EVP_sha256(), nullptr) == 1 && got == 32;
}

} // namespace web
