#include "direct/tls_identity.hpp"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace works::dreamteam::xiascreen::direct {

namespace {

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;

struct X509Deleter {
    void operator()(X509* x) const noexcept { X509_free(x); }
};
using X509Ptr = std::unique_ptr<X509, X509Deleter>;

struct BioDeleter {
    void operator()(BIO* b) const noexcept { BIO_free(b); }
};
using BioPtr = std::unique_ptr<BIO, BioDeleter>;

struct EvpMdCtxDeleter {
    void operator()(EVP_MD_CTX* m) const noexcept { EVP_MD_CTX_free(m); }
};
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

struct X509NameDeleter {
    void operator()(X509_NAME* n) const noexcept { X509_NAME_free(n); }
};
using X509NamePtr = std::unique_ptr<X509_NAME, X509NameDeleter>;

[[nodiscard]] bool is_cert_currently_valid(const X509* cert) noexcept {
    if (!cert) return false;
    int days_before = 0;
    int secs_before = 0;
    if (ASN1_TIME_diff(&days_before, &secs_before, X509_get0_notBefore(cert), nullptr) != 1) {
        return false;
    }
    if (days_before < 0 || secs_before < 0) {
        return false; // notBefore is in the future
    }
    int days_after = 0;
    int secs_after = 0;
    if (ASN1_TIME_diff(&days_after, &secs_after, nullptr, X509_get0_notAfter(cert)) != 1) {
        return false;
    }
    return days_after > 0 || (days_after == 0 && secs_after > 0);
}

constexpr std::array<char, 16> kHex = {
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
};

[[nodiscard]] std::string bytes_to_hex(std::span<const unsigned char> bytes) {
    std::string out;
    out.reserve(bytes.size() * 2U);
    for (const unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4U) & 0xFU]);
        out.push_back(kHex[b & 0xFU]);
    }
    return out;
}

[[nodiscard]] std::string openssl_last_error() {
    const unsigned long err = ERR_get_error();
    if (err == 0UL) {
        return "OpenSSL error";
    }
    std::array<char, 256> buf{};
    ERR_error_string_n(err, buf.data(), buf.size());
    return std::string(buf.data());
}

[[nodiscard]] std::string base64url_encode(std::span<const unsigned char> input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((input.size() + 2U) / 3U) * 4U);
    std::size_t i = 0;
    while (i + 3U <= input.size()) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(input[i]) << 16U) |
            (static_cast<std::uint32_t>(input[i + 1U]) << 8U) |
            static_cast<std::uint32_t>(input[i + 2U]);
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 6U) & 0x3FU]);
        out.push_back(kAlphabet[v & 0x3FU]);
        i += 3U;
    }
    const std::size_t rem = input.size() - i;
    if (rem == 1U) {
        const std::uint32_t v = static_cast<std::uint32_t>(input[i]) << 16U;
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
    } else if (rem == 2U) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(input[i]) << 16U) |
            (static_cast<std::uint32_t>(input[i + 1U]) << 8U);
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 6U) & 0x3FU]);
    }
    return out;
}

[[nodiscard]] bool generate_key_and_cert(EvpPkeyPtr& pkey_out, X509Ptr& cert_out, std::string& error_out) {
    EvpPkeyPtr pkey(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
    if (!pkey) {
        error_out = "Failed to generate ECDSA P-256 key: " + openssl_last_error();
        return false;
    }

    X509Ptr cert(X509_new());
    if (!cert) {
        error_out = "Failed to allocate X509 certificate";
        return false;
    }

    if (X509_set_version(cert.get(), 2L) != 1) {
        error_out = "Failed to set X509v3 version";
        return false;
    }

    std::array<unsigned char, 16> serial_bytes{};
    if (RAND_bytes(serial_bytes.data(), static_cast<int>(serial_bytes.size())) != 1) {
        error_out = "RAND_bytes failed for certificate serial";
        return false;
    }
    serial_bytes[0] &= 0x7FU;
    if (serial_bytes[0] == 0U) {
        serial_bytes[0] = 1U;
    }
    BIGNUM* bn = BN_bin2bn(serial_bytes.data(), static_cast<int>(serial_bytes.size()), nullptr);
    if (!bn) {
        error_out = "BN_bin2bn failed";
        return false;
    }
    ASN1_INTEGER* serial_asn1 = X509_get_serialNumber(cert.get());
    const bool serial_ok = BN_to_ASN1_INTEGER(bn, serial_asn1) != nullptr;
    BN_free(bn);
    if (!serial_ok) {
        error_out = "Failed to set certificate serial number";
        return false;
    }

    // Valid from 5 minutes in the past (clock skew tolerance) for 5 years.
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), -300L);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 5L * 365L * 24L * 3600L);

    if (X509_set_pubkey(cert.get(), pkey.get()) != 1) {
        error_out = "Failed to attach public key to X509 certificate";
        return false;
    }

    X509NamePtr subject(X509_NAME_new());
    if (!subject) {
        error_out = "Failed to allocate X509_NAME";
        return false;
    }
    X509_NAME_add_entry_by_txt(
        subject.get(),
        "CN",
        MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("works.dreamteam.xiascreen"),
        -1,
        -1,
        0);
    X509_NAME_add_entry_by_txt(
        subject.get(),
        "O",
        MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("XiaScreen Local Receiver"),
        -1,
        -1,
        0);
    if (X509_set_subject_name(cert.get(), subject.get()) != 1 ||
        X509_set_issuer_name(cert.get(), subject.get()) != 1) {
        error_out = "Failed to set certificate subject/issuer";
        return false;
    }

    X509V3_CTX ext_ctx{};
    X509V3_set_ctx_nodb(&ext_ctx);
    X509V3_set_ctx(&ext_ctx, cert.get(), cert.get(), nullptr, nullptr, 0);
    auto add_ext = [&](int nid, const char* val) -> bool {
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ext_ctx, nid, val);
        if (!ext) return false;
        const int ok = X509_add_ext(cert.get(), ext, -1);
        X509_EXTENSION_free(ext);
        return ok == 1;
    };
    if (!add_ext(NID_basic_constraints, "critical,CA:FALSE") ||
        !add_ext(NID_key_usage, "critical,digitalSignature") ||
        !add_ext(NID_ext_key_usage, "serverAuth")) {
        error_out = "Failed to add X509v3 extensions";
        return false;
    }

    if (X509_sign(cert.get(), pkey.get(), EVP_sha256()) <= 0) {
        error_out = "Failed to sign X509 certificate: " + openssl_last_error();
        return false;
    }

    pkey_out = std::move(pkey);
    cert_out = std::move(cert);
    return true;
}

[[nodiscard]] std::optional<std::string> x509_sha256_hex(const X509* cert) {
    if (!cert) {
        return std::nullopt;
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> md{};
    unsigned int md_len = 0;
    if (X509_digest(cert, EVP_sha256(), md.data(), &md_len) != 1 || md_len != 32U) {
        return std::nullopt;
    }
    return bytes_to_hex(std::span<const unsigned char>{md.data(), md_len});
}

[[nodiscard]] bool write_private_file(const std::filesystem::path& path, std::string_view content) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return false;
    }
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.close();
    if (!ofs) {
        return false;
    }
#ifndef _WIN32
    ::chmod(path.c_str(), 0600);
#endif
    return true;
}

[[nodiscard]] bool save_pem_identity(
    const std::filesystem::path& key_path,
    const std::filesystem::path& cert_path,
    EVP_PKEY* pkey,
    X509* cert,
    std::string& error_out) {
    BioPtr key_bio(BIO_new(BIO_s_mem()));
    BioPtr cert_bio(BIO_new(BIO_s_mem()));
    if (!key_bio || !cert_bio) {
        error_out = "BIO_new failed";
        return false;
    }
    if (PEM_write_bio_PrivateKey(key_bio.get(), pkey, nullptr, nullptr, 0, nullptr, nullptr) != 1) {
        error_out = "Failed to serialize private key PEM";
        return false;
    }
    if (PEM_write_bio_X509(cert_bio.get(), cert) != 1) {
        error_out = "Failed to serialize certificate PEM";
        return false;
    }
    char* key_data = nullptr;
    const long key_len = BIO_get_mem_data(key_bio.get(), &key_data);
    char* cert_data = nullptr;
    const long cert_len = BIO_get_mem_data(cert_bio.get(), &cert_data);
    if (key_len <= 0 || cert_len <= 0 || !key_data || !cert_data) {
        error_out = "Empty PEM serialization";
        return false;
    }
    if (!write_private_file(key_path, std::string_view(key_data, static_cast<std::size_t>(key_len)))) {
        error_out = "Failed to save private key to " + key_path.string();
        return false;
    }
    std::ofstream cert_ofs(cert_path, std::ios::binary | std::ios::trunc);
    cert_ofs.write(cert_data, cert_len);
    cert_ofs.close();
    if (!cert_ofs) {
        error_out = "Failed to save certificate to " + cert_path.string();
        return false;
    }
    return true;
}

[[nodiscard]] bool load_pem_identity(
    const std::filesystem::path& key_path,
    const std::filesystem::path& cert_path,
    EvpPkeyPtr& pkey_out,
    X509Ptr& cert_out) {
    BioPtr key_bio(BIO_new_file(key_path.string().c_str(), "rb"));
    BioPtr cert_bio(BIO_new_file(cert_path.string().c_str(), "rb"));
    if (!key_bio || !cert_bio) {
        return false;
    }
    EvpPkeyPtr pkey(PEM_read_bio_PrivateKey(key_bio.get(), nullptr, nullptr, nullptr));
    X509Ptr cert(PEM_read_bio_X509(cert_bio.get(), nullptr, nullptr, nullptr));
    if (!pkey || !cert) {
        return false;
    }
    // Confirm the certificate matches the key and is not expired.
    if (X509_check_private_key(cert.get(), pkey.get()) != 1) {
        return false;
    }
    if (!is_cert_currently_valid(cert.get())) {
        return false;
    }
    pkey_out = std::move(pkey);
    cert_out = std::move(cert);
    return true;
}

[[nodiscard]] SslCtxPtr build_server_ssl_ctx(EVP_PKEY* pkey, X509* cert, std::string& error_out) {
    SslCtxPtr ctx(SSL_CTX_new(TLS_server_method()));
    if (!ctx) {
        error_out = "SSL_CTX_new(TLS_server_method) failed: " + openssl_last_error();
        return nullptr;
    }
    // Enforce TLS 1.3 exclusively (RFC 8446).
    if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1) {
        error_out = "Failed to enforce TLS 1.3 protocol version";
        return nullptr;
    }
    SSL_CTX_set_options(ctx.get(), SSL_OP_NO_COMPRESSION);
    if (SSL_CTX_use_certificate(ctx.get(), cert) != 1) {
        error_out = "SSL_CTX_use_certificate failed: " + openssl_last_error();
        return nullptr;
    }
    if (SSL_CTX_use_PrivateKey(ctx.get(), pkey) != 1) {
        error_out = "SSL_CTX_use_PrivateKey failed: " + openssl_last_error();
        return nullptr;
    }
    if (SSL_CTX_check_private_key(ctx.get()) != 1) {
        error_out = "SSL_CTX_check_private_key failed";
        return nullptr;
    }
    return ctx;
}

} // namespace

void SslCtxDeleter::operator()(ssl_ctx_st* ctx) const noexcept {
    SSL_CTX_free(ctx);
}

void SslDeleter::operator()(ssl_st* ssl) const noexcept {
    SSL_free(ssl);
}

std::string sha256_hex(std::span<const std::byte> data) {
    EvpMdCtxPtr md_ctx(EVP_MD_CTX_new());
    if (!md_ctx) {
        return {};
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_len = 0;
    if (EVP_DigestInit_ex(md_ctx.get(), EVP_sha256(), nullptr) != 1 ||
        EVP_DigestUpdate(md_ctx.get(), data.data(), data.size()) != 1 ||
        EVP_DigestFinal_ex(md_ctx.get(), digest.data(), &digest_len) != 1) {
        return {};
    }
    return bytes_to_hex(std::span<const unsigned char>{digest.data(), digest_len});
}

std::string sha256_hex(std::string_view text) {
    return sha256_hex(std::span<const std::byte>{
        reinterpret_cast<const std::byte*>(text.data()),
        text.size(),
    });
}

std::string random_token_base64url(std::size_t num_bytes) {
    std::vector<unsigned char> buf(num_bytes);
    if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
        return {};
    }
    return base64url_encode(buf);
}

std::string random_hex(std::size_t num_bytes) {
    std::vector<unsigned char> buf(num_bytes);
    if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
        return {};
    }
    return bytes_to_hex(buf);
}

bool constant_time_equals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    if (a.empty()) {
        return true;
    }
    return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::string format_short_fingerprint(std::string_view sha256_hex_str) {
    std::string upper;
    upper.reserve(19U);
    const std::size_t take = std::min<std::size_t>(16U, sha256_hex_str.size());
    for (std::size_t i = 0; i < take; ++i) {
        if (i > 0U && (i % 4U) == 0U) {
            upper.push_back('-');
        }
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(sha256_hex_str[i]))));
    }
    return upper;
}

std::optional<DirectIdentity> DirectIdentity::load_or_create(
    const std::filesystem::path& storage_dir,
    std::string& error_out) {
    std::error_code ec;
    std::filesystem::create_directories(storage_dir, ec);
    if (ec) {
        error_out = "Failed to create config directory " + storage_dir.string() + ": " + ec.message();
        return std::nullopt;
    }

    const auto key_path = storage_dir / "pc_identity.key";
    const auto cert_path = storage_dir / "pc_identity.crt";

    EvpPkeyPtr pkey;
    X509Ptr cert;
    if (!load_pem_identity(key_path, cert_path, pkey, cert)) {
        if (!generate_key_and_cert(pkey, cert, error_out)) {
            return std::nullopt;
        }
        if (!save_pem_identity(key_path, cert_path, pkey.get(), cert.get(), error_out)) {
            return std::nullopt;
        }
    }

    const auto fp = x509_sha256_hex(cert.get());
    if (!fp.has_value()) {
        error_out = "Failed to compute certificate SHA-256 fingerprint";
        return std::nullopt;
    }

    auto ctx = build_server_ssl_ctx(pkey.get(), cert.get(), error_out);
    if (!ctx) {
        return std::nullopt;
    }

    DirectIdentity identity;
    identity.cert_sha256_hex_ = *fp;
    identity.pc_id_ = fp->substr(0, 16U);
    identity.short_fingerprint_ = format_short_fingerprint(*fp);
    identity.server_ctx_ = std::move(ctx);
    return identity;
}

std::optional<DirectIdentity> DirectIdentity::create_ephemeral(std::string& error_out) {
    EvpPkeyPtr pkey;
    X509Ptr cert;
    if (!generate_key_and_cert(pkey, cert, error_out)) {
        return std::nullopt;
    }
    const auto fp = x509_sha256_hex(cert.get());
    if (!fp.has_value()) {
        error_out = "Failed to compute certificate SHA-256 fingerprint";
        return std::nullopt;
    }
    auto ctx = build_server_ssl_ctx(pkey.get(), cert.get(), error_out);
    if (!ctx) {
        return std::nullopt;
    }
    DirectIdentity identity;
    identity.cert_sha256_hex_ = *fp;
    identity.pc_id_ = fp->substr(0, 16U);
    identity.short_fingerprint_ = format_short_fingerprint(*fp);
    identity.server_ctx_ = std::move(ctx);
    return identity;
}

SslCtxPtr DirectIdentity::create_tls13_client_ctx(std::string& error_out) {
    SslCtxPtr ctx(SSL_CTX_new(TLS_client_method()));
    if (!ctx) {
        error_out = "SSL_CTX_new(TLS_client_method) failed";
        return nullptr;
    }
    if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1) {
        error_out = "Failed to enforce TLS 1.3 on client context";
        return nullptr;
    }
    // Peer certificate is verified via exact SHA-256 pinning in TlsSessionEngine (never trust-all).
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_NONE, nullptr);
    return ctx;
}

std::unique_ptr<TlsSessionEngine> TlsSessionEngine::create(
    ssl_ctx_st* ctx,
    Role role,
    std::string expected_server_cert_sha256_hex,
    std::string& error_out) {
    if (!ctx) {
        error_out = "Null SSL_CTX";
        return nullptr;
    }
    if (role == Role::Client && expected_server_cert_sha256_hex.size() != 64U) {
        error_out = "TLS client requires a 64-hex-char pinned server certificate SHA-256";
        return nullptr;
    }

    SslPtr ssl(SSL_new(ctx));
    if (!ssl) {
        error_out = "SSL_new failed: " + openssl_last_error();
        return nullptr;
    }

    BIO* rbio = BIO_new(BIO_s_mem());
    BIO* wbio = BIO_new(BIO_s_mem());
    if (!rbio || !wbio) {
        BIO_free(rbio);
        BIO_free(wbio);
        error_out = "BIO_new(BIO_s_mem) failed";
        return nullptr;
    }
    // SSL takes ownership of rbio and wbio.
    SSL_set_bio(ssl.get(), rbio, wbio);
    if (role == Role::Server) {
        SSL_set_accept_state(ssl.get());
    } else {
        SSL_set_connect_state(ssl.get());
    }

    // Normalize expected pin to lowercase hex.
    for (char& ch : expected_server_cert_sha256_hex) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }

    return std::unique_ptr<TlsSessionEngine>(
        new TlsSessionEngine(std::move(ssl), role, std::move(expected_server_cert_sha256_hex)));
}

TlsSessionEngine::TlsSessionEngine(SslPtr ssl, Role role, std::string expected_pin)
    : ssl_(std::move(ssl)), role_(role), expected_pin_(std::move(expected_pin)) {}

void TlsSessionEngine::drain_wbio(std::vector<std::byte>& out) {
    BIO* wbio = SSL_get_wbio(ssl_.get());
    if (!wbio) {
        return;
    }
    std::array<std::byte, 16384> tmp{};
    while (true) {
        const int pending = BIO_pending(wbio);
        if (pending <= 0) {
            break;
        }
        const int n = BIO_read(wbio, tmp.data(), static_cast<int>(tmp.size()));
        if (n <= 0) {
            break;
        }
        out.insert(out.end(), tmp.begin(), tmp.begin() + n);
    }
}

bool TlsSessionEngine::verify_pinned_server_cert(std::string& error_out) {
    if (role_ != Role::Client) {
        return true;
    }
    X509Ptr peer(SSL_get1_peer_certificate(ssl_.get()));
    if (!peer) {
        error_out = "Server presented no certificate";
        return false;
    }
    const auto actual_fp = x509_sha256_hex(peer.get());
    if (!actual_fp.has_value()) {
        error_out = "Failed to digest peer certificate";
        return false;
    }
    if (!constant_time_equals(*actual_fp, expected_pin_)) {
        error_out = "Pinned certificate fingerprint mismatch";
        return false;
    }
    if (!is_cert_currently_valid(peer.get())) {
        error_out = "Peer certificate is expired or not yet valid";
        return false;
    }
    return true;
}

void TlsSessionEngine::pump_state(PumpResult& res) {
    if (failed_) {
        res.failed = true;
        return;
    }

    if (!handshake_done_) {
        const int ret = SSL_do_handshake(ssl_.get());
        drain_wbio(res.encrypted_to_send);
        if (ret == 1) {
            std::string pin_err;
            if (!verify_pinned_server_cert(pin_err)) {
                failed_ = true;
                res.failed = true;
                res.error = pin_err;
                return;
            }
            handshake_done_ = true;
            res.handshake_just_completed = true;
        } else {
            const int ssl_err = SSL_get_error(ssl_.get(), ret);
            if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
                failed_ = true;
                res.failed = true;
                res.error = "TLS 1.3 handshake failed: " + openssl_last_error();
                return;
            }
            return;
        }
    }

    std::array<std::byte, 16384> plain_buf{};
    while (true) {
        const int n = SSL_read(ssl_.get(), plain_buf.data(), static_cast<int>(plain_buf.size()));
        if (n > 0) {
            res.decrypted_plaintext.insert(res.decrypted_plaintext.end(), plain_buf.begin(), plain_buf.begin() + n);
            continue;
        }
        const int ssl_err = SSL_get_error(ssl_.get(), n);
        if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) {
            break;
        }
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            res.peer_closed = true;
            break;
        }
        failed_ = true;
        res.failed = true;
        res.error = "TLS read failed: " + openssl_last_error();
        break;
    }
    drain_wbio(res.encrypted_to_send);
}

TlsSessionEngine::PumpResult TlsSessionEngine::start_handshake() {
    PumpResult res;
    pump_state(res);
    return res;
}

TlsSessionEngine::PumpResult TlsSessionEngine::feed_encrypted(std::span<const std::byte> ciphertext) {
    PumpResult res;
    if (failed_) {
        res.failed = true;
        return res;
    }
    if (!ciphertext.empty()) {
        BIO* rbio = SSL_get_rbio(ssl_.get());
        const int written = BIO_write(rbio, ciphertext.data(), static_cast<int>(ciphertext.size()));
        if (written != static_cast<int>(ciphertext.size())) {
            failed_ = true;
            res.failed = true;
            res.error = "BIO_write failed";
            return res;
        }
    }
    pump_state(res);
    return res;
}

TlsSessionEngine::PumpResult TlsSessionEngine::encrypt_plaintext(std::span<const std::byte> plaintext) {
    PumpResult res;
    if (failed_ || !handshake_done_) {
        res.failed = true;
        res.error = "TLS handshake not complete";
        return res;
    }
    std::size_t offset = 0;
    while (offset < plaintext.size()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(plaintext.size() - offset, 16384U));
        const int n = SSL_write(ssl_.get(), plaintext.data() + offset, chunk);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
            drain_wbio(res.encrypted_to_send);
        } else {
            const int ssl_err = SSL_get_error(ssl_.get(), n);
            if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ) {
                drain_wbio(res.encrypted_to_send);
                continue;
            }
            failed_ = true;
            res.failed = true;
            res.error = "TLS write failed: " + openssl_last_error();
            return res;
        }
    }
    return res;
}

std::vector<std::byte> TlsSessionEngine::build_close_notify() {
    std::vector<std::byte> out;
    if (!ssl_ || failed_) {
        return out;
    }
    (void)SSL_shutdown(ssl_.get());
    drain_wbio(out);
    return out;
}

std::string TlsSessionEngine::tls_version() const {
    if (!ssl_) {
        return {};
    }
    const char* v = SSL_get_version(ssl_.get());
    return v ? std::string(v) : std::string{};
}

std::string TlsSessionEngine::peer_cert_sha256_hex() const {
    if (!ssl_) {
        return {};
    }
    X509Ptr peer(SSL_get1_peer_certificate(ssl_.get()));
    const auto fp = x509_sha256_hex(peer.get());
    return fp.value_or(std::string{});
}

} // namespace works::dreamteam::xiascreen::direct
