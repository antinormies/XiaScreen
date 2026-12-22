#include "direct/pairing_store.hpp"
#include "direct/tls_identity.hpp"
#include "status/companion_status.hpp"

#ifdef XIASCREEN_HAS_QRENCODE
#include <qrencode.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace works::dreamteam::xiascreen::direct {

namespace {

[[nodiscard]] std::int64_t now_epoch_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] std::string base64_encode_standard(std::string_view input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2U) / 3U) * 4U);
    std::size_t i = 0;
    while (i + 3U <= input.size()) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16U) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1U])) << 8U) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 2U]));
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 6U) & 0x3FU]);
        out.push_back(kAlphabet[v & 0x3FU]);
        i += 3U;
    }
    const std::size_t rem = input.size() - i;
    if (rem == 1U) {
        const std::uint32_t v = static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16U;
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2U) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i])) << 16U) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(input[i + 1U])) << 8U);
        out.push_back(kAlphabet[(v >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(v >> 6U) & 0x3FU]);
        out.push_back('=');
    }
    return out;
}

[[nodiscard]] bool is_usb_tether_iface_name(std::string_view name) noexcept {
    return name.starts_with("usb") ||
           name.starts_with("rndis") ||
           name.starts_with("ncm") ||
           name.starts_with("enx") ||
           (name.starts_with("enp") && name.find('u') != std::string_view::npos);
}

[[nodiscard]] bool is_private_lan_ipv4(std::uint32_t host_order_ip) noexcept {
    const std::uint8_t a = static_cast<std::uint8_t>((host_order_ip >> 24U) & 0xFFU);
    const std::uint8_t b = static_cast<std::uint8_t>((host_order_ip >> 16U) & 0xFFU);
    if (a == 10U) return true;
    if (a == 172U && b >= 16U && b <= 31U) return true;
    if (a == 192U && b == 168U) return true;
    return false;
}

[[nodiscard]] std::optional<std::string> extract_json_string(std::string_view obj, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t pos = obj.find(needle);
    if (pos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = obj.find(':', pos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    const std::size_t q1 = obj.find('"', colon + 1U);
    if (q1 == std::string_view::npos) return std::nullopt;
    std::string out;
    for (std::size_t i = q1 + 1U; i < obj.size(); ++i) {
        if (obj[i] == '\\' && i + 1U < obj.size()) {
            out.push_back(obj[++i]);
        } else if (obj[i] == '"') {
            return out;
        } else {
            out.push_back(obj[i]);
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::int64_t extract_json_int64(std::string_view obj, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t pos = obj.find(needle);
    if (pos == std::string_view::npos) return 0;
    const std::size_t colon = obj.find(':', pos + needle.size());
    if (colon == std::string_view::npos) return 0;
    std::size_t i = colon + 1U;
    while (i < obj.size() && (obj[i] == ' ' || obj[i] == '\t')) ++i;
    std::int64_t val = 0;
    while (i < obj.size() && obj[i] >= '0' && obj[i] <= '9') {
        val = val * 10 + (obj[i] - '0');
        ++i;
    }
    return val;
}

} // namespace

std::string compute_verify_code(
    std::string_view pc_cert_sha256_hex,
    std::string_view device_id,
    std::string_view client_nonce,
    std::string_view invite_token) {
    std::string lowered_fp(pc_cert_sha256_hex);
    for (char& ch : lowered_fp) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    const std::string input =
        "xiascreen-sas-v1:" + lowered_fp + ":" +
        std::string(device_id) + ":" +
        std::string(client_nonce) + ":" +
        std::string(invite_token);
    const std::string digest_hex = sha256_hex(input);
    if (digest_hex.size() < 8U) {
        return "000-000";
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        const char c = digest_hex[i];
        const std::uint32_t nibble = (c >= '0' && c <= '9')
                                         ? static_cast<std::uint32_t>(c - '0')
                                         : static_cast<std::uint32_t>(c - 'a' + 10);
        value = (value << 4U) | nibble;
    }
    const std::uint32_t code = value % 1000000U;
    std::array<char, 8> buf{};
    std::snprintf(buf.data(), buf.size(), "%03u-%03u", code / 1000U, code % 1000U);
    return std::string(buf.data());
}

std::string url_encode_component(std::string_view input) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size() * 3U);
    for (const unsigned char c : input) {
        const bool safe =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4U) & 0xFU]);
            out.push_back(kHex[c & 0xFU]);
        }
    }
    return out;
}

std::string build_pairing_uri(
    std::string_view host,
    std::uint16_t port,
    std::string_view cert_sha256_hex,
    std::string_view invite_token,
    std::string_view pc_name) {
    std::ostringstream oss;
    oss << "xiascreen://pair/v1?h=" << url_encode_component(host)
        << "&p=" << port
        << "&fp=" << url_encode_component(cert_sha256_hex)
        << "&t=" << url_encode_component(invite_token)
        << "&n=" << url_encode_component(pc_name);
    return oss.str();
}

bool has_qrencode_support() noexcept {
#ifdef XIASCREEN_HAS_QRENCODE
    return true;
#else
    return false;
#endif
}

std::string render_qr_terminal(std::string_view content) {
#ifdef XIASCREEN_HAS_QRENCODE
    const std::string null_term(content);
    QRcode* qr = QRcode_encodeString(null_term.c_str(), 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (!qr) {
        return {};
    }
    const int w = qr->width;
    constexpr int kQuiet = 2;
    auto is_dark = [&](int x, int y) -> bool {
        if (x < 0 || y < 0 || x >= w || y >= w) {
            return false;
        }
        return (qr->data[y * w + x] & 1U) != 0U;
    };

    std::string out;
    for (int y = -kQuiet; y < w + kQuiet; y += 2) {
        for (int x = -kQuiet; x < w + kQuiet; ++x) {
            const bool top = is_dark(x, y);
            const bool bot = (y + 1 < w + kQuiet) ? is_dark(x, y + 1) : false;
            // Inverted for light-on-dark terminals (dark modules = space, light border = white blocks).
            if (!top && !bot) {
                out.append("\xE2\x96\x88"); // FULL BLOCK
            } else if (!top && bot) {
                out.append("\xE2\x96\x80"); // UPPER HALF BLOCK
            } else if (top && !bot) {
                out.append("\xE2\x96\x84"); // LOWER HALF BLOCK
            } else {
                out.push_back(' ');
            }
        }
        out.push_back('\n');
    }
    QRcode_free(qr);
    return out;
#else
    (void)content;
    return {};
#endif
}

std::string render_qr_svg(std::string_view content) {
#ifdef XIASCREEN_HAS_QRENCODE
    const std::string null_term(content);
    QRcode* qr = QRcode_encodeString(null_term.c_str(), 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (!qr) {
        return {};
    }
    const int w = qr->width;
    constexpr int kQuiet = 4;
    const int total = w + kQuiet * 2;
    std::ostringstream oss;
    oss << R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 )" << total << ' ' << total
        << R"(" shape-rendering="crispEdges"><rect width=")" << total << R"(" height=")" << total
        << R"(" fill="#ffffff"/><path fill="#000000" d=")";
    for (int y = 0; y < w; ++y) {
        for (int x = 0; x < w; ++x) {
            if ((qr->data[y * w + x] & 1U) != 0U) {
                oss << 'M' << (x + kQuiet) << ' ' << (y + kQuiet) << "h1v1h-1z";
            }
        }
    }
    oss << R"("/></svg>)";
    QRcode_free(qr);
    return oss.str();
#else
    (void)content;
    return {};
#endif
}

std::string render_qr_svg_data_uri(std::string_view content) {
    const std::string svg = render_qr_svg(content);
    if (svg.empty()) {
        return {};
    }
    return "data:image/svg+xml;base64," + base64_encode_standard(svg);
}

bool is_local_or_private_ipv4_string(std::string_view ip_str) noexcept {
    in_addr addr{};
    const std::string null_term(ip_str);
    if (::inet_pton(AF_INET, null_term.c_str(), &addr) != 1) {
        return false;
    }
    const std::uint32_t h = ntohl(addr.s_addr);
    const std::uint8_t a = static_cast<std::uint8_t>((h >> 24U) & 0xFFU);
    const std::uint16_t ab = static_cast<std::uint16_t>((h >> 16U) & 0xFFFFU);
    return a == 127U || ab == 0xA9FEU || is_private_lan_ipv4(h);
}

bool is_verified_usb_local_ipv4(std::string_view local_ip) noexcept {
    if (local_ip.empty()) {
        return false;
    }
#ifndef _WIN32
    ifaddrs* ifa_list = nullptr;
    if (::getifaddrs(&ifa_list) != 0 || !ifa_list) {
        return false;
    }
    bool verified = false;
    for (ifaddrs* ifa = ifa_list; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET || !ifa->ifa_name) continue;
        const auto* sin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);
        std::array<char, INET_ADDRSTRLEN> buf{};
        if (!::inet_ntop(AF_INET, &sin->sin_addr, buf.data(), buf.size())) continue;
        if (local_ip == std::string_view(buf.data())) {
            verified = is_usb_tether_iface_name(ifa->ifa_name);
            break;
        }
    }
    ::freeifaddrs(ifa_list);
    return verified;
#else
    (void)local_ip;
    return false;
#endif
}

std::vector<std::string> detect_local_lan_ipv4s() {
    std::vector<std::string> preferred;
    std::vector<std::string> others;
#ifndef _WIN32
    ifaddrs* ifa_list = nullptr;
    if (::getifaddrs(&ifa_list) == 0 && ifa_list) {
        for (ifaddrs* ifa = ifa_list; ifa != nullptr; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
            const auto* sin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);
            const std::uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
            if (((ip_h >> 24U) & 0xFFU) == 127U || ((ip_h >> 16U) & 0xFFFFU) == 0xA9FEU) continue;
            std::array<char, INET_ADDRSTRLEN> buf{};
            if (!::inet_ntop(AF_INET, &sin->sin_addr, buf.data(), buf.size())) continue;
            std::string ip_str(buf.data());
            const std::string_view ifname = ifa->ifa_name ? std::string_view(ifa->ifa_name) : std::string_view{};
            // Skip container virtual bridges when real LAN interfaces exist.
            const bool is_virtual =
                ifname.starts_with("docker") || ifname.starts_with("br-") ||
                ifname.starts_with("veth") || ifname.starts_with("virbr");
            if (!is_virtual && is_private_lan_ipv4(ip_h)) {
                preferred.push_back(std::move(ip_str));
            } else if (!is_virtual) {
                others.push_back(std::move(ip_str));
            }
        }
        ::freeifaddrs(ifa_list);
    }
#else
    ULONG buf_len = 15000;
    std::vector<unsigned char> buffer(buf_len);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    if (::GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, addrs, &buf_len) == NO_ERROR) {
        for (auto* adapter = addrs; adapter != nullptr; adapter = adapter->Next) {
            if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (auto* ua = adapter->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
                if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
                const auto* sin = reinterpret_cast<const sockaddr_in*>(ua->Address.lpSockaddr);
                const std::uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
                if (((ip_h >> 24U) & 0xFFU) == 127U || ((ip_h >> 16U) & 0xFFFFU) == 0xA9FEU) continue;
                std::array<char, INET_ADDRSTRLEN> buf{};
                if (::inet_ntop(AF_INET, &sin->sin_addr, buf.data(), buf.size())) {
                    if (is_private_lan_ipv4(ip_h)) preferred.emplace_back(buf.data());
                    else others.emplace_back(buf.data());
                }
            }
        }
    }
#endif
    preferred.insert(preferred.end(), others.begin(), others.end());
    return preferred;
}

std::string default_pc_display_name() {
    std::array<char, 128> buf{};
#ifndef _WIN32
    if (::gethostname(buf.data(), buf.size() - 1U) == 0 && buf[0] != '\0') {
        return std::string(buf.data());
    }
#else
    DWORD len = static_cast<DWORD>(buf.size() - 1U);
    if (::GetComputerNameA(buf.data(), &len) && len > 0) {
        return std::string(buf.data(), len);
    }
#endif
    return "XiaScreen PC";
}

PairingStore::PairingStore(
    std::filesystem::path storage_file,
    std::string pc_id,
    std::string pc_name,
    std::string cert_sha256_hex,
    bool auto_approve_for_tests)
    : storage_file_(std::move(storage_file)),
      pc_id_(std::move(pc_id)),
      pc_name_(std::move(pc_name)),
      cert_sha256_hex_(std::move(cert_sha256_hex)),
      auto_approve_(auto_approve_for_tests) {
    std::lock_guard<std::mutex> lock(mutex_);
    load_from_disk_locked();
}

PairingInvitation PairingStore::create_invitation(
    std::string host,
    std::uint16_t port,
    std::chrono::seconds ttl,
    std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    PairingInvitation inv;
    inv.invite_id = random_hex(6U);
    inv.token = random_token_base64url(24U);
    inv.host = std::move(host);
    inv.port = port;
    inv.pc_name = pc_name_;
    inv.cert_sha256_hex = cert_sha256_hex_;
    inv.short_fingerprint = format_short_fingerprint(cert_sha256_hex_);
    inv.uri = build_pairing_uri(inv.host, inv.port, inv.cert_sha256_hex, inv.token, inv.pc_name);
    inv.created_at = now;
    inv.expires_at = now + ttl;
    inv.consumed = false;
    invitation_ = inv;
    return inv;
}

std::optional<PairingInvitation> PairingStore::active_invitation(
    std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!invitation_.has_value() || invitation_->consumed || now >= invitation_->expires_at) {
        return std::nullopt;
    }
    return invitation_;
}

bool PairingStore::consume_invitation_token(
    std::string_view token,
    std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!invitation_.has_value() || invitation_->consumed || now >= invitation_->expires_at) {
        return false;
    }
    if (!constant_time_equals(invitation_->token, token)) {
        return false;
    }
    invitation_->consumed = true;
    return true;
}

std::string PairingStore::submit_pending_pairing(
    std::string device_id,
    std::string device_name,
    std::string verify_code,
    bool remember,
    DecisionCallback on_decision,
    std::chrono::steady_clock::time_point now) {
    std::string request_id;
    std::string immediate_token;
    bool approved_immediately = false;
    bool rejected_queue_full = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        request_id = random_hex(8U);
        if (auto_approve_) {
            immediate_token = register_device_locked(device_id, device_name, remember, now);
            approved_immediately = true;
        } else if (pending_.size() >= kMaxPendingPairings) {
            rejected_queue_full = true;
        } else {
            pending_.push_back(PendingEntry{
                .request_id = request_id,
                .device_id = std::move(device_id),
                .device_name = std::move(device_name),
                .verify_code = std::move(verify_code),
                .remember = remember,
                .expires_at = now + kPendingApprovalTimeout,
                .callback = std::move(on_decision),
            });
        }
    }

    if (approved_immediately && on_decision) {
        on_decision(ApprovalDecision::Approved, std::move(immediate_token));
    } else if (rejected_queue_full && on_decision) {
        on_decision(ApprovalDecision::Rejected, {});
    }
    return request_id;
}

bool PairingStore::decide_pending_pairing(std::string_view request_id, bool approve) {
    DecisionCallback cb;
    std::string issued_token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = std::ranges::find_if(pending_, [&](const PendingEntry& e) {
            return e.request_id == request_id;
        });
        if (it == pending_.end()) {
            return false;
        }
        if (approve) {
            issued_token = register_device_locked(
                it->device_id, it->device_name, it->remember, std::chrono::steady_clock::now());
        }
        cb = std::move(it->callback);
        pending_.erase(it);
    }
    if (cb) {
        cb(approve ? ApprovalDecision::Approved : ApprovalDecision::Rejected, std::move(issued_token));
    }
    return true;
}

void PairingStore::expire_stale_pending(std::chrono::steady_clock::time_point now) {
    std::vector<DecisionCallback> expired_cbs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = pending_.begin();
        while (it != pending_.end()) {
            if (now >= it->expires_at) {
                expired_cbs.push_back(std::move(it->callback));
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        // Expire inactive session-only trust grants once unused TTL or brief reconnect grace elapses.
        std::erase_if(devices_, [&](const StoredDevice& d) {
            return !d.persistent && !d.session_active && now >= d.session_only_expires_at;
        });
    }
    for (auto& cb : expired_cbs) {
        if (cb) {
            cb(ApprovalDecision::Expired, {});
        }
    }
}

std::vector<PendingPairingInfo> PairingStore::list_pending(
    std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PendingPairingInfo> out;
    for (const auto& e : pending_) {
        if (now >= e.expires_at) continue;
        const auto rem = std::chrono::duration_cast<std::chrono::seconds>(e.expires_at - now).count();
        out.push_back(PendingPairingInfo{
            .request_id = e.request_id,
            .device_id = e.device_id,
            .device_name = e.device_name,
            .verify_code = e.verify_code,
            .remember = e.remember,
            .remaining_seconds = rem,
        });
    }
    return out;
}

std::optional<PairedDeviceInfo> PairingStore::authenticate_device(
    std::string_view device_id,
    std::string_view device_token,
    std::chrono::steady_clock::time_point now) const {
    if (device_id.empty() || device_token.empty()) {
        return std::nullopt;
    }
    const std::string token_hash = sha256_hex(device_token);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& dev : devices_) {
        if (!dev.persistent && !dev.session_active && now >= dev.session_only_expires_at) {
            continue;
        }
        if (dev.device_id == device_id && constant_time_equals(dev.token_sha256_hex, token_hash)) {
            return PairedDeviceInfo{
                .device_id = dev.device_id,
                .device_name = dev.device_name,
                .persistent = dev.persistent,
                .paired_epoch_s = dev.paired_epoch_s,
            };
        }
    }
    return std::nullopt;
}

void PairingStore::mark_session_only_active(std::string_view device_id) {
    if (device_id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& d : devices_) {
        if (!d.persistent && d.device_id == device_id) {
            d.session_active = true;
        }
    }
}

void PairingStore::begin_session_only_reconnect_grace(
    std::string_view device_id,
    std::chrono::steady_clock::time_point now,
    std::chrono::seconds grace) {
    if (device_id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& d : devices_) {
        if (!d.persistent && d.device_id == device_id) {
            d.session_active = false;
            d.session_only_expires_at = now + grace;
        }
    }
}

void PairingStore::revoke_session_only_device(std::string_view device_id) {
    if (device_id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(devices_, [&](const StoredDevice& d) {
        return !d.persistent && d.device_id == device_id;
    });
}

std::vector<PairedDeviceInfo> PairingStore::list_paired_devices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PairedDeviceInfo> out;
    out.reserve(devices_.size());
    for (const auto& d : devices_) {
        out.push_back(PairedDeviceInfo{
            .device_id = d.device_id,
            .device_name = d.device_name,
            .persistent = d.persistent,
            .paired_epoch_s = d.paired_epoch_s,
        });
    }
    return out;
}

bool PairingStore::forget_device(std::string_view device_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t before = devices_.size();
    std::erase_if(devices_, [&](const StoredDevice& d) { return d.device_id == device_id; });
    if (devices_.size() != before) {
        save_to_disk_locked();
        return true;
    }
    return false;
}

void PairingStore::cancel_listener_pairings(bool reconnecting) {
    std::vector<PendingEntry> cancelled;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        invitation_.reset();
        cancelled.swap(pending_);
        if (reconnecting) {
            for (auto& device : devices_) {
                if (!device.persistent && device.session_active) {
                    device.session_active = false;
                    device.session_only_expires_at = std::chrono::steady_clock::now() + kSessionOnlyReconnectGrace;
                }
            }
        } else {
            std::erase_if(devices_, [](const StoredDevice& d) { return !d.persistent; });
        }
    }
    for (auto& entry : cancelled) {
        if (entry.callback) entry.callback(ApprovalDecision::Rejected, {});
    }
}

void PairingStore::forget_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    devices_.clear();
    save_to_disk_locked();
}

std::string PairingStore::register_device_locked(
    const std::string& device_id,
    const std::string& device_name,
    bool persistent,
    std::chrono::steady_clock::time_point now) {
    const std::string raw_token = random_token_base64url(32U);
    const std::string token_hash = sha256_hex(raw_token);
    bool removed_persistent = false;
    for (const auto& d : devices_) {
        if (d.device_id == device_id && d.persistent) {
            removed_persistent = true;
            break;
        }
    }
    std::erase_if(devices_, [&](const StoredDevice& d) { return d.device_id == device_id; });
    devices_.push_back(StoredDevice{
        .device_id = device_id,
        .device_name = device_name,
        .token_sha256_hex = token_hash,
        .persistent = persistent,
        .paired_epoch_s = now_epoch_seconds(),
        .session_only_expires_at = persistent ? std::chrono::steady_clock::time_point{} : (now + kSessionOnlyUnusedTtl),
    });
    // Always sync disk when a persistent entry was added OR replaced by a session-only grant
    // so an older persistent credential can never resurrect after restart.
    if (persistent || removed_persistent) {
        save_to_disk_locked();
    }
    return raw_token;
}

void PairingStore::load_from_disk_locked() {
    if (storage_file_.empty()) {
        return;
    }
    std::ifstream ifs(storage_file_);
    if (!ifs) {
        return;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string content = oss.str();
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t open = content.find('{', pos);
        if (open == std::string::npos) break;
        const std::size_t close = content.find('}', open + 1U);
        if (close == std::string::npos) break;
        const std::string_view obj(content.data() + open, close - open + 1U);
        const auto id = extract_json_string(obj, "deviceId");
        const auto name = extract_json_string(obj, "deviceName");
        const auto hash = extract_json_string(obj, "tokenSha256");
        const auto epoch = extract_json_int64(obj, "pairedEpochS");
        if (id && !id->empty() && hash && hash->size() == 64U) {
            devices_.push_back(StoredDevice{
                .device_id = *id,
                .device_name = name.value_or("Android Phone"),
                .token_sha256_hex = *hash,
                .persistent = true,
                .paired_epoch_s = epoch,
            });
        }
        pos = close + 1U;
    }
}

void PairingStore::save_to_disk_locked() const {
    if (storage_file_.empty()) {
        return;
    }
    std::error_code ec;
    if (storage_file_.has_parent_path()) {
        std::filesystem::create_directories(storage_file_.parent_path(), ec);
    }
    std::ostringstream oss;
    oss << "[\n";
    bool first = true;
    for (const auto& d : devices_) {
        if (!d.persistent) continue;
        if (!first) oss << ",\n";
        first = false;
        oss << R"(  {"deviceId":")" << status::escape_json_string(d.device_id)
            << R"(","deviceName":")" << status::escape_json_string(d.device_name)
            << R"(","tokenSha256":")" << status::escape_json_string(d.token_sha256_hex)
            << R"(","pairedEpochS":)" << d.paired_epoch_s << "}";
    }
    oss << "\n]\n";

    std::ofstream ofs(storage_file_, std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    const std::string payload = oss.str();
    ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    ofs.close();
#ifndef _WIN32
    ::chmod(storage_file_.c_str(), 0600);
#endif
}

} // namespace works::dreamteam::xiascreen::direct
