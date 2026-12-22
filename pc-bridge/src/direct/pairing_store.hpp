#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::direct {

inline constexpr std::uint16_t kDefaultDirectTlsPort = 18766;
inline constexpr std::chrono::seconds kDefaultInvitationTtl{120};
inline constexpr std::chrono::seconds kPendingApprovalTimeout{60};
inline constexpr std::chrono::seconds kSessionOnlyUnusedTtl{120};
inline constexpr std::chrono::seconds kSessionOnlyReconnectGrace{15};
inline constexpr std::size_t kMaxPendingPairings = 4U;

struct PairingInvitation {
    std::string invite_id; // Non-secret identifier for UI/logs
    std::string token;     // Single-use secret token (never logged!)
    std::string uri;       // xiascreen://pair/v1?...
    std::string host;
    std::uint16_t port = 0;
    std::string pc_name;
    std::string cert_sha256_hex;
    std::string short_fingerprint;
    std::chrono::steady_clock::time_point created_at{};
    std::chrono::steady_clock::time_point expires_at{};
    bool consumed = false;
};

struct PendingPairingInfo {
    std::string request_id;
    std::string device_id;
    std::string device_name;
    std::string verify_code; // Mutual 6-digit SAS code "XXX-XXX"
    bool remember = false;
    std::int64_t remaining_seconds = 0;
};

struct PairedDeviceInfo {
    std::string device_id;
    std::string device_name;
    bool persistent = true;
    std::int64_t paired_epoch_s = 0;
};

enum class ApprovalDecision : std::uint8_t {
    Approved,
    Rejected,
    Expired,
};

// Mutual 6-digit verification code computed identically on Android and PC.
[[nodiscard]] std::string compute_verify_code(
    std::string_view pc_cert_sha256_hex,
    std::string_view device_id,
    std::string_view client_nonce,
    std::string_view invite_token);

[[nodiscard]] std::string url_encode_component(std::string_view input);

// Builds a single-use pairing URI bound to the PC's TLS certificate fingerprint.
[[nodiscard]] std::string build_pairing_uri(
    std::string_view host,
    std::uint16_t port,
    std::string_view cert_sha256_hex,
    std::string_view invite_token,
    std::string_view pc_name);

// Renders a scannable QR code (UTF-8 half-block terminal art, SVG, and base64 data URI via libqrencode).
[[nodiscard]] std::string render_qr_terminal(std::string_view content);
[[nodiscard]] std::string render_qr_svg(std::string_view content);
[[nodiscard]] std::string render_qr_svg_data_uri(std::string_view content);
[[nodiscard]] bool has_qrencode_support() noexcept;

// Local network classification helpers.
[[nodiscard]] bool is_local_or_private_ipv4_string(std::string_view ip_str) noexcept;
[[nodiscard]] bool is_verified_usb_local_ipv4(std::string_view local_ip) noexcept;

// Detects local non-loopback LAN IPv4 addresses for advertising in pairing invitations.
[[nodiscard]] std::vector<std::string> detect_local_lan_ipv4s();
[[nodiscard]] std::string default_pc_display_name();

class PairingStore {
public:
    PairingStore(
        std::filesystem::path storage_file,
        std::string pc_id,
        std::string pc_name,
        std::string cert_sha256_hex,
        bool auto_approve_for_tests = false);

    // Issues a fresh short-lived, single-use invitation (replacing any prior unused one).
    [[nodiscard]] PairingInvitation create_invitation(
        std::string host,
        std::uint16_t port,
        std::chrono::seconds ttl = kDefaultInvitationTtl,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    // Returns current active unused non-expired invitation, if any.
    [[nodiscard]] std::optional<PairingInvitation> active_invitation(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    // Atomically validates and consumes the active single-use invitation token.
    // Returns true ONLY once for a matching, unexpired token.
    [[nodiscard]] bool consume_invitation_token(
        std::string_view token,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    // Starts a pending PC-side approval request; callback is invoked when PC approves/rejects/expires.
    using DecisionCallback = std::function<void(ApprovalDecision, std::string device_token)>;
    [[nodiscard]] std::string submit_pending_pairing(
        std::string device_id,
        std::string device_name,
        std::string verify_code,
        bool remember,
        DecisionCallback on_decision,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    [[nodiscard]] bool decide_pending_pairing(std::string_view request_id, bool approve);
    void expire_stale_pending(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    [[nodiscard]] std::vector<PendingPairingInfo> list_pending(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    // Constant-time verification of a paired device's authentication token (persistent or unexpired session-only).
    [[nodiscard]] std::optional<PairedDeviceInfo> authenticate_device(
        std::string_view device_id,
        std::string_view device_token,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    // Marks a session-only grant active while a live authenticated stream is connected so it does not
    // expire mid-stream; persistent devices are unaffected.
    void mark_session_only_active(std::string_view device_id);

    // Starts a short bounded reconnect grace window on an unexpected mid-stream disconnect so a brief
    // network interruption can resume on the same authorized peer before automatic expiry.
    void begin_session_only_reconnect_grace(
        std::string_view device_id,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
        std::chrono::seconds grace = kSessionOnlyReconnectGrace);

    // Immediately revokes a session-only device token upon explicit Stop/Disconnect/Forget (0s grace).
    void revoke_session_only_device(std::string_view device_id);

    [[nodiscard]] std::vector<PairedDeviceInfo> list_paired_devices() const;
    [[nodiscard]] bool forget_device(std::string_view device_id);
    void forget_all();
    // Reconnect keeps existing grants within their original deadlines. Disconnect revokes them.
    void cancel_listener_pairings(bool reconnecting);

    [[nodiscard]] const std::string& pc_id() const noexcept { return pc_id_; }
    [[nodiscard]] const std::string& pc_name() const noexcept { return pc_name_; }
    [[nodiscard]] const std::string& cert_sha256_hex() const noexcept { return cert_sha256_hex_; }

private:
    struct StoredDevice {
        std::string device_id;
        std::string device_name;
        std::string token_sha256_hex;
        bool persistent = true;
        bool session_active = false;
        std::int64_t paired_epoch_s = 0;
        std::chrono::steady_clock::time_point session_only_expires_at{};
    };

    struct PendingEntry {
        std::string request_id;
        std::string device_id;
        std::string device_name;
        std::string verify_code;
        bool remember = false;
        std::chrono::steady_clock::time_point expires_at{};
        DecisionCallback callback;
    };

    void load_from_disk_locked();
    void save_to_disk_locked() const;
    [[nodiscard]] std::string register_device_locked(
        const std::string& device_id,
        const std::string& device_name,
        bool persistent,
        std::chrono::steady_clock::time_point now);

    std::filesystem::path storage_file_;
    std::string pc_id_;
    std::string pc_name_;
    std::string cert_sha256_hex_;
    bool auto_approve_ = false;

    mutable std::mutex mutex_;
    std::optional<PairingInvitation> invitation_;
    std::vector<PendingEntry> pending_;
    std::vector<StoredDevice> devices_;
};

} // namespace works::dreamteam::xiascreen::direct
