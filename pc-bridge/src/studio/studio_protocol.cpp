#include "studio/studio_protocol.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstring>

namespace works::dreamteam::xiascreen::studio {

namespace {

void put_be16(std::byte* dst, std::uint16_t v) noexcept {
    dst[0] = static_cast<std::byte>((v >> 8U) & 0xFFU);
    dst[1] = static_cast<std::byte>(v & 0xFFU);
}

void put_be32(std::byte* dst, std::uint32_t v) noexcept {
    dst[0] = static_cast<std::byte>((v >> 24U) & 0xFFU);
    dst[1] = static_cast<std::byte>((v >> 16U) & 0xFFU);
    dst[2] = static_cast<std::byte>((v >> 8U) & 0xFFU);
    dst[3] = static_cast<std::byte>(v & 0xFFU);
}

void put_be64(std::byte* dst, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<std::byte>((v >> (56 - i * 8)) & 0xFFU);
    }
}

[[nodiscard]] std::uint16_t get_be16(const std::byte* src) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(src[0])) << 8U) |
        static_cast<std::uint16_t>(std::to_integer<std::uint8_t>(src[1])));
}

[[nodiscard]] std::uint32_t get_be32(const std::byte* src) noexcept {
    return (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(src[0])) << 24U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(src[1])) << 16U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(src[2])) << 8U) |
           static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(src[3]));
}

[[nodiscard]] std::uint64_t get_be64(const std::byte* src) noexcept {
    std::uint64_t out = 0;
    for (int i = 0; i < 8; ++i) {
        out = (out << 8U) | static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(src[i]));
    }
    return out;
}

[[nodiscard]] bool is_valid_frame_type(std::uint8_t raw) noexcept {
    switch (static_cast<StudioFrameType>(raw)) {
        case StudioFrameType::ControlJson:
        case StudioFrameType::PhoneWsEnvelope:
        case StudioFrameType::OverlayLayerRgba:
        case StudioFrameType::ExternalPcmAudio:
        case StudioFrameType::StatusJson:
        case StudioFrameType::PreviewFrame:
        case StudioFrameType::MonitorAudioPcm:
        case StudioFrameType::PhonePreviewFrame:
            return true;
    }
    return false;
}

[[nodiscard]] bool has_control_or_space(std::string_view text) noexcept {
    for (char ch : text) {
        const auto u = static_cast<unsigned char>(ch);
        if (u <= 0x20U || u == 0x7FU) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] std::optional<std::size_t> find_json_value_start(
    std::string_view json,
    std::string_view key) {
    std::string needle;
    needle.reserve(key.size() + 2U);
    needle.push_back('"');
    needle.append(key);
    needle.push_back('"');

    std::size_t pos = 0;
    while (pos < json.size()) {
        const std::size_t hit = json.find(needle, pos);
        if (hit == std::string_view::npos) {
            return std::nullopt;
        }
        // Verify we are not inside a string value by checking rough top-level/key colon syntax.
        std::size_t i = hit + needle.size();
        while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) {
            ++i;
        }
        if (i < json.size() && json[i] == ':') {
            ++i;
            while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) {
                ++i;
            }
            if (i < json.size()) {
                return i;
            }
        }
        pos = hit + needle.size();
    }
    return std::nullopt;
}

} // namespace

std::vector<std::byte> encode_studio_frame(
    StudioFrameType type,
    std::uint16_t flags,
    std::uint32_t seq,
    std::span<const std::byte> payload) {
    std::vector<std::byte> out(kStudioFrameHeaderBytes + payload.size());
    out[0] = static_cast<std::byte>(kStudioProtocolVersion);
    out[1] = static_cast<std::byte>(type);
    put_be16(out.data() + 2, flags);
    put_be32(out.data() + 4, seq);
    put_be32(out.data() + 8, static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + kStudioFrameHeaderBytes, payload.data(), payload.size());
    }
    return out;
}

std::vector<std::byte> encode_studio_json(
    StudioFrameType type,
    std::uint32_t seq,
    std::string_view json) {
    const auto bytes = std::as_bytes(std::span<const char>(json.data(), json.size()));
    return encode_studio_frame(type, 0U, seq, bytes);
}

namespace {

[[nodiscard]] std::vector<std::byte> encode_preview_like_frame_rgba(
    StudioFrameType type,
    std::uint32_t seq,
    std::uint16_t width,
    std::uint16_t height,
    std::int64_t pts_us,
    std::span<const std::byte> rgba_pixels) {
    std::vector<std::byte> payload(16U + rgba_pixels.size());
    payload[0] = std::byte{0}; // RGBA8888
    payload[1] = std::byte{0};
    put_be16(payload.data() + 2, width);
    put_be16(payload.data() + 4, height);
    put_be16(payload.data() + 6, 0U);
    put_be64(payload.data() + 8, static_cast<std::uint64_t>(pts_us));
    if (!rgba_pixels.empty()) {
        std::memcpy(payload.data() + 16U, rgba_pixels.data(), rgba_pixels.size());
    }
    return encode_studio_frame(type, 0U, seq, payload);
}

} // namespace

std::vector<std::byte> encode_preview_frame_rgba(
    std::uint32_t seq,
    std::uint16_t width,
    std::uint16_t height,
    std::int64_t pts_us,
    std::span<const std::byte> rgba_pixels) {
    return encode_preview_like_frame_rgba(
        StudioFrameType::PreviewFrame, seq, width, height, pts_us, rgba_pixels);
}

std::vector<std::byte> encode_phone_preview_frame_rgba(
    std::uint32_t seq,
    std::uint16_t width,
    std::uint16_t height,
    std::int64_t pts_us,
    std::span<const std::byte> rgba_pixels) {
    return encode_preview_like_frame_rgba(
        StudioFrameType::PhonePreviewFrame, seq, width, height, pts_us, rgba_pixels);
}

std::vector<std::byte> encode_monitor_audio_pcm(
    std::uint32_t seq,
    std::int64_t pts_us,
    std::span<const float> interleaved_stereo_48k) {
    const std::size_t sample_bytes = interleaved_stereo_48k.size() * sizeof(float);
    std::vector<std::byte> payload(8U + sample_bytes);
    put_be64(payload.data(), static_cast<std::uint64_t>(pts_us));
    if (sample_bytes > 0U) {
        std::memcpy(payload.data() + 8U, interleaved_stereo_48k.data(), sample_bytes);
    }
    return encode_studio_frame(StudioFrameType::MonitorAudioPcm, 0U, seq, payload);
}

std::optional<ParsedOverlayLayer> parse_overlay_layer_payload(
    std::span<const std::byte> payload) noexcept {
    if (payload.size() < 8U) {
        return std::nullopt;
    }
    const auto layer_raw = std::to_integer<std::uint8_t>(payload[0]);
    if (layer_raw > static_cast<std::uint8_t>(OverlayLayerId::Avatar)) {
        return std::nullopt;
    }
    const auto fmt = std::to_integer<std::uint8_t>(payload[1]);
    if (fmt > 1U) {
        return std::nullopt;
    }
    const std::uint16_t width = get_be16(payload.data() + 2);
    const std::uint16_t height = get_be16(payload.data() + 4);
    if (width == 0U || height == 0U || width > 4096U || height > 4096U) {
        return std::nullopt;
    }
    const std::size_t expected = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
    if (payload.size() != 8U + expected) {
        return std::nullopt;
    }
    return ParsedOverlayLayer{
        .layer = static_cast<OverlayLayerId>(layer_raw),
        .pixel_format = fmt,
        .width = width,
        .height = height,
        .pixels = payload.subspan(8U, expected),
    };
}

std::optional<ParsedExternalPcm> parse_external_pcm_payload(
    std::span<const std::byte> payload) noexcept {
    if (payload.size() < 16U) {
        return std::nullopt;
    }
    const auto src_raw = std::to_integer<std::uint8_t>(payload[0]);
    if (src_raw != static_cast<std::uint8_t>(ExternalAudioSourceId::Mic) &&
        src_raw != static_cast<std::uint8_t>(ExternalAudioSourceId::Tts)) {
        return std::nullopt;
    }
    const auto channels = std::to_integer<std::uint8_t>(payload[1]);
    if (channels != 1U && channels != 2U) {
        return std::nullopt;
    }
    const std::uint32_t sample_rate = get_be32(payload.data() + 4);
    if (sample_rate < 8000U || sample_rate > 192000U) {
        return std::nullopt;
    }
    const auto pts_us = static_cast<std::int64_t>(get_be64(payload.data() + 8));
    const std::size_t data_bytes = payload.size() - 16U;
    if ((data_bytes % (sizeof(float) * channels)) != 0U) {
        return std::nullopt;
    }
    const std::size_t num_floats = data_bytes / sizeof(float);
    const auto* fptr = reinterpret_cast<const float*>(payload.data() + 16U);
    return ParsedExternalPcm{
        .source = static_cast<ExternalAudioSourceId>(src_raw),
        .channels = channels,
        .sample_rate = sample_rate,
        .pts_us = pts_us,
        .samples = std::span<const float>(fptr, num_floats),
    };
}

StudioFrameDecoder::Result StudioFrameDecoder::feed(std::span<const std::byte> chunk) {
    Result res;
    if (!chunk.empty()) {
        const std::size_t old_size = buffer_.size();
        buffer_.resize(old_size + chunk.size());
        std::memcpy(buffer_.data() + old_size, chunk.data(), chunk.size());
    }

    std::size_t offset = 0;
    while (buffer_.size() - offset >= kStudioFrameHeaderBytes) {
        const std::byte* hdr = buffer_.data() + offset;
        const auto version = std::to_integer<std::uint8_t>(hdr[0]);
        if (version != kStudioProtocolVersion) {
            res.protocol_error = true;
            res.error = "Unsupported studio protocol version";
            buffer_.clear();
            return res;
        }
        const auto type_raw = std::to_integer<std::uint8_t>(hdr[1]);
        if (!is_valid_frame_type(type_raw)) {
            res.protocol_error = true;
            res.error = "Unknown studio frame type";
            buffer_.clear();
            return res;
        }
        const auto type = static_cast<StudioFrameType>(type_raw);
        const std::uint16_t flags = get_be16(hdr + 2);
        const std::uint32_t seq = get_be32(hdr + 4);
        const std::uint32_t len = get_be32(hdr + 8);

        const std::size_t max_len =
            (type == StudioFrameType::ControlJson || type == StudioFrameType::StatusJson)
                ? kStudioMaxJsonBytes
                : kStudioMaxBinaryBytes;
        if (len > max_len) {
            res.protocol_error = true;
            res.error = "Studio frame payload exceeds limit";
            buffer_.clear();
            return res;
        }
        if (buffer_.size() - offset < kStudioFrameHeaderBytes + len) {
            break;
        }

        StudioFrame frame;
        frame.type = type;
        frame.flags = flags;
        frame.seq = seq;
        frame.payload.resize(len);
        if (len > 0U) {
            std::memcpy(frame.payload.data(), hdr + kStudioFrameHeaderBytes, len);
        }
        res.frames.push_back(std::move(frame));
        offset += kStudioFrameHeaderBytes + len;
    }

    if (offset > 0U) {
        if (offset >= buffer_.size()) {
            buffer_.clear();
        } else {
            buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(offset));
        }
    }
    return res;
}

void secure_zero(std::string& secret) noexcept {
    if (!secret.empty()) {
        OPENSSL_cleanse(secret.data(), secret.size());
    }
    secret.clear();
    secret.shrink_to_fit();
}

std::string redact_rtmp_url(std::string_view url) {
    const std::size_t sep = url.find("://");
    if (sep == std::string_view::npos) {
        return "<redacted>";
    }
    const std::string scheme = to_lower_ascii(url.substr(0, sep));
    const std::string_view rest = url.substr(sep + 3U);
    const std::size_t slash = rest.find('/');
    const std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    // Strip any userinfo@ prefix if present.
    const std::size_t at = authority.rfind('@');
    const std::string_view hostport = (at == std::string_view::npos) ? authority : authority.substr(at + 1U);
    if (hostport.empty()) {
        return scheme + "://<redacted>";
    }
    return scheme + "://" + std::string(hostport) + "/<redacted>";
}

std::string redact_secrets_in_text(
    std::string_view text,
    std::span<const std::string> secrets) {
    std::string out(text);

    // 1. Redact every rtmp:// or rtmps:// URL path (case-insensitive scheme match).
    std::size_t pos = 0;
    while (pos < out.size()) {
        std::size_t hit = std::string::npos;
        std::size_t scheme_len = 0;
        for (std::size_t i = pos; i + 7U <= out.size(); ++i) {
            const auto c0 = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
            if (c0 != 'r') continue;
            const std::string sub = to_lower_ascii(std::string_view(out).substr(i, std::min<std::size_t>(8U, out.size() - i)));
            if (sub.starts_with("rtmps://")) {
                hit = i;
                scheme_len = 8U;
                break;
            }
            if (sub.starts_with("rtmp://")) {
                hit = i;
                scheme_len = 7U;
                break;
            }
        }
        if (hit == std::string::npos) {
            break;
        }
        std::size_t end = hit + scheme_len;
        while (end < out.size()) {
            const unsigned char u = static_cast<unsigned char>(out[end]);
            if (u <= 0x20U || out[end] == '"' || out[end] == '\'' || out[end] == ')' ||
                out[end] == ']' || out[end] == '>' || out[end] == ',') {
                break;
            }
            ++end;
        }
        // Strip trailing punctuation like '.' or ':' from log sentences ("Error opening rtmps://...: Input/output error")
        while (end > hit + scheme_len && (out[end - 1U] == '.' || out[end - 1U] == ':' || out[end - 1U] == ';')) {
            --end;
        }
        const std::string replacement = redact_rtmp_url(std::string_view(out).substr(hit, end - hit));
        out.replace(hit, end - hit, replacement);
        pos = hit + replacement.size();
    }

    // 2. Replace any explicit active secret strings directly.
    for (const auto& secret : secrets) {
        if (secret.size() < 4U) {
            continue;
        }
        std::size_t s_pos = 0;
        while ((s_pos = out.find(secret, s_pos)) != std::string::npos) {
            out.replace(s_pos, secret.size(), "<redacted>");
            s_pos += 10U;
        }
    }
    return out;
}

bool validate_broadcast_destination(
    std::string_view base_url,
    std::string_view stream_key,
    bool allow_loopback_rtmp,
    ValidatedDestination& out,
    std::string& error_out) {
    out = ValidatedDestination{};
    if (base_url.empty() || base_url.size() > 512U) {
        error_out = "Broadcast URL is empty or too long";
        return false;
    }
    if (has_control_or_space(base_url)) {
        error_out = "Broadcast URL must not contain spaces or control characters";
        return false;
    }
    if (stream_key.empty() || stream_key.size() > 512U) {
        error_out = "Stream key is empty or too long";
        return false;
    }
    if (has_control_or_space(stream_key)) {
        error_out = "Stream key must not contain spaces or control characters";
        return false;
    }

    const std::size_t sep = base_url.find("://");
    if (sep == std::string_view::npos) {
        error_out = "Broadcast URL must start with rtmps://";
        return false;
    }
    const std::string scheme = to_lower_ascii(base_url.substr(0, sep));
    if (scheme != "rtmps" && scheme != "rtmp") {
        error_out = "Only rtmps:// (or loopback rtmp:// for local testing) is supported";
        return false;
    }

    const std::string_view rest = base_url.substr(sep + 3U);
    const std::size_t slash = rest.find('/');
    const std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        error_out = "Invalid ingest host authority";
        return false;
    }

    std::string host;
    if (authority.front() == '[') {
        const std::size_t rb = authority.find(']');
        if (rb == std::string_view::npos || rb <= 1U) {
            error_out = "Malformed IPv6 host in broadcast URL";
            return false;
        }
        host = to_lower_ascii(authority.substr(0, rb + 1U));
    } else {
        const std::size_t colon = authority.find(':');
        host = to_lower_ascii((colon == std::string_view::npos) ? authority : authority.substr(0, colon));
    }
    if (host.empty()) {
        error_out = "Missing host in broadcast URL";
        return false;
    }

    const bool is_loopback = (host == "127.0.0.1" || host == "localhost" || host == "[::1]");
    if (scheme == "rtmp" && (!allow_loopback_rtmp || !is_loopback)) {
        error_out = "Unencrypted rtmp:// is disabled for non-loopback hosts; use rtmps://";
        return false;
    }

    out.scheme = scheme;
    out.host = host;
    out.is_tls = (scheme == "rtmps");
    out.is_loopback = is_loopback;
    out.redacted_url = redact_rtmp_url(base_url);
    return true;
}

std::optional<std::string> studio_json_string(std::string_view json, std::string_view key) {
    const auto start = find_json_value_start(json, key);
    if (!start.has_value() || json[*start] != '"') {
        return std::nullopt;
    }
    std::string out;
    for (std::size_t i = *start + 1U; i < json.size(); ++i) {
        const char ch = json[i];
        if (ch == '\\' && i + 1U < json.size()) {
            const char esc = json[++i];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(esc); break;
            }
        } else if (ch == '"') {
            return out;
        } else {
            out.push_back(ch);
        }
    }
    return std::nullopt;
}

std::optional<std::int64_t> studio_json_int(std::string_view json, std::string_view key) {
    const auto start = find_json_value_start(json, key);
    if (!start.has_value()) {
        return std::nullopt;
    }
    std::int64_t val = 0;
    const auto* begin = json.data() + *start;
    const auto* end = json.data() + json.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr == begin) {
        return std::nullopt;
    }
    return val;
}

std::optional<double> studio_json_double(std::string_view json, std::string_view key) {
    const auto start = find_json_value_start(json, key);
    if (!start.has_value()) {
        return std::nullopt;
    }
    double val = 0.0;
    const auto* begin = json.data() + *start;
    const auto* end = json.data() + json.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr == begin) {
        return std::nullopt;
    }
    return val;
}

std::optional<bool> studio_json_bool(std::string_view json, std::string_view key) {
    const auto start = find_json_value_start(json, key);
    if (!start.has_value()) {
        return std::nullopt;
    }
    const std::string_view tail = json.substr(*start);
    if (tail.starts_with("true")) {
        return true;
    }
    if (tail.starts_with("false")) {
        return false;
    }
    return std::nullopt;
}

std::optional<std::string_view> studio_json_object(std::string_view json, std::string_view key) {
    const auto start = find_json_value_start(json, key);
    if (!start.has_value() || json[*start] != '{') {
        return std::nullopt;
    }
    int depth = 0;
    bool in_str = false;
    for (std::size_t i = *start; i < json.size(); ++i) {
        const char ch = json[i];
        if (in_str) {
            if (ch == '\\' && i + 1U < json.size()) {
                ++i;
            } else if (ch == '"') {
                in_str = false;
            }
            continue;
        }
        if (ch == '"') {
            in_str = true;
        } else if (ch == '{') {
            ++depth;
        } else if (ch == '}') {
            --depth;
            if (depth == 0) {
                return json.substr(*start, i - *start + 1U);
            }
        }
    }
    return std::nullopt;
}

} // namespace works::dreamteam::xiascreen::studio
