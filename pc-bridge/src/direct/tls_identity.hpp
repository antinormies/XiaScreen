#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct ssl_ctx_st;
struct ssl_st;

namespace works::dreamteam::xiascreen::direct {

struct SslCtxDeleter {
    void operator()(ssl_ctx_st* ctx) const noexcept;
};
using SslCtxPtr = std::unique_ptr<ssl_ctx_st, SslCtxDeleter>;

struct SslDeleter {
    void operator()(ssl_st* ssl) const noexcept;
};
using SslPtr = std::unique_ptr<ssl_st, SslDeleter>;

// Utility cryptographic primitives backed by OpenSSL EVP/RAND.
[[nodiscard]] std::string sha256_hex(std::span<const std::byte> data);
[[nodiscard]] std::string sha256_hex(std::string_view text);
[[nodiscard]] std::string random_token_base64url(std::size_t num_bytes);
[[nodiscard]] std::string random_hex(std::size_t num_bytes);
[[nodiscard]] bool constant_time_equals(std::string_view a, std::string_view b) noexcept;
[[nodiscard]] std::string format_short_fingerprint(std::string_view sha256_hex_str);

// Persistent ECDSA P-256 + X.509v3 identity for XiaScreen PC TLS 1.3 receiver.
class DirectIdentity {
public:
    static std::optional<DirectIdentity> load_or_create(
        const std::filesystem::path& storage_dir,
        std::string& error_out);

    static std::optional<DirectIdentity> create_ephemeral(std::string& error_out);

    [[nodiscard]] const std::string& pc_id() const noexcept { return pc_id_; }
    [[nodiscard]] const std::string& cert_sha256_hex() const noexcept { return cert_sha256_hex_; }
    [[nodiscard]] const std::string& short_fingerprint() const noexcept { return short_fingerprint_; }
    [[nodiscard]] ssl_ctx_st* server_ssl_ctx() const noexcept { return server_ctx_.get(); }

    // Creates a TLS 1.3 client SSL_CTX for loopback verification (caller MUST verify peer cert SHA-256).
    [[nodiscard]] static SslCtxPtr create_tls13_client_ctx(std::string& error_out);

private:
    DirectIdentity() = default;

    std::string pc_id_;
    std::string cert_sha256_hex_;
    std::string short_fingerprint_;
    SslCtxPtr server_ctx_;
};

// Transport-agnostic OpenSSL memory-BIO TLS 1.3 engine.
// Identical TLS 1.3 encryption & pinning works over LAN TCP sockets AND USB AOA bulk endpoints.
class TlsSessionEngine {
public:
    enum class Role : std::uint8_t {
        Server,
        Client,
    };

    struct PumpResult {
        std::vector<std::byte> decrypted_plaintext;
        std::vector<std::byte> encrypted_to_send;
        bool handshake_just_completed = false;
        bool peer_closed = false;
        bool failed = false;
        std::string error;
    };

    // For Role::Client, expected_server_cert_sha256_hex MUST be non-empty (strict certificate pinning).
    [[nodiscard]] static std::unique_ptr<TlsSessionEngine> create(
        ssl_ctx_st* ctx,
        Role role,
        std::string expected_server_cert_sha256_hex,
        std::string& error_out);

    [[nodiscard]] PumpResult start_handshake();
    [[nodiscard]] PumpResult feed_encrypted(std::span<const std::byte> ciphertext);
    [[nodiscard]] PumpResult encrypt_plaintext(std::span<const std::byte> plaintext);
    [[nodiscard]] std::vector<std::byte> build_close_notify();

    [[nodiscard]] bool handshake_complete() const noexcept { return handshake_done_; }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] std::string tls_version() const;
    [[nodiscard]] std::string peer_cert_sha256_hex() const;

private:
    TlsSessionEngine(SslPtr ssl, Role role, std::string expected_pin);

    void drain_wbio(std::vector<std::byte>& out);
    void pump_state(PumpResult& res);
    [[nodiscard]] bool verify_pinned_server_cert(std::string& error_out);

    SslPtr ssl_;
    Role role_;
    std::string expected_pin_;
    bool handshake_done_ = false;
    bool failed_ = false;
};

} // namespace works::dreamteam::xiascreen::direct
