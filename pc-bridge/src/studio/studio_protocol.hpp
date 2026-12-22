#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::studio {

inline constexpr std::uint8_t kStudioProtocolVersion = 1;
inline constexpr std::size_t kStudioFrameHeaderBytes = 12;
inline constexpr std::size_t kStudioMaxJsonBytes = 64U * 1024U;
inline constexpr std::size_t kStudioMaxBinaryBytes = 16U * 1024U * 1024U;

enum class StudioFrameType : std::uint8_t {
    // Node -> C++ (stdin)
    ControlJson = 0x01,
    PhoneWsEnvelope = 0x02,
    OverlayLayerRgba = 0x03,
    ExternalPcmAudio = 0x04,

    // C++ -> Node (stdout)
    StatusJson = 0x11,
    PreviewFrame = 0x12,
    MonitorAudioPcm = 0x13,
    // Separate phone-capture preview stream (phone-only frames, never composited
    // into PreviewFrame / the Camera + Avatar program).
    PhonePreviewFrame = 0x14,
};

enum class OverlayLayerId : std::uint8_t {
    Background = 0,
    Camera = 1,
    Avatar = 2,
};

enum class ExternalAudioSourceId : std::uint8_t {
    Mic = 1,
    Tts = 2,
};

struct StudioFrame {
    StudioFrameType type = StudioFrameType::ControlJson;
    std::uint16_t flags = 0;
    std::uint32_t seq = 0;
    std::vector<std::byte> payload;
};

struct ParsedOverlayLayer {
    OverlayLayerId layer = OverlayLayerId::Background;
    std::uint8_t pixel_format = 0; // 0 = RGBA8888, 1 = BGRA8888
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::span<const std::byte> pixels;
};

struct ParsedExternalPcm {
    ExternalAudioSourceId source = ExternalAudioSourceId::Mic;
    std::uint8_t channels = 2;
    std::uint32_t sample_rate = 48000;
    std::int64_t pts_us = 0;
    std::span<const float> samples;
};

// Encodes one framed IPC message (12-byte big-endian header + payload).
[[nodiscard]] std::vector<std::byte> encode_studio_frame(
    StudioFrameType type,
    std::uint16_t flags,
    std::uint32_t seq,
    std::span<const std::byte> payload);

[[nodiscard]] std::vector<std::byte> encode_studio_json(
    StudioFrameType type,
    std::uint32_t seq,
    std::string_view json);

[[nodiscard]] std::vector<std::byte> encode_preview_frame_rgba(
    std::uint32_t seq,
    std::uint16_t width,
    std::uint16_t height,
    std::int64_t pts_us,
    std::span<const std::byte> rgba_pixels);

// Encodes a phone-only preview frame for the separate Phone Preview pane.
[[nodiscard]] std::vector<std::byte> encode_phone_preview_frame_rgba(
    std::uint32_t seq,
    std::uint16_t width,
    std::uint16_t height,
    std::int64_t pts_us,
    std::span<const std::byte> rgba_pixels);

[[nodiscard]] std::vector<std::byte> encode_monitor_audio_pcm(
    std::uint32_t seq,
    std::int64_t pts_us,
    std::span<const float> interleaved_stereo_48k);

[[nodiscard]] std::optional<ParsedOverlayLayer> parse_overlay_layer_payload(
    std::span<const std::byte> payload) noexcept;

[[nodiscard]] std::optional<ParsedExternalPcm> parse_external_pcm_payload(
    std::span<const std::byte> payload) noexcept;

// Incremental streaming decoder for framed stdio IPC.
class StudioFrameDecoder {
public:
    struct Result {
        std::vector<StudioFrame> frames;
        bool protocol_error = false;
        std::string error;
    };

    [[nodiscard]] Result feed(std::span<const std::byte> chunk);
    void reset() noexcept { buffer_.clear(); }

private:
    std::vector<std::byte> buffer_;
};

// Securely wipes secret buffers in memory using OPENSSL_cleanse.
void secure_zero(std::string& secret) noexcept;

// Redacts path/stream-key from RTMP/RTMPS URLs so secrets never leak to logs or UI.
[[nodiscard]] std::string redact_rtmp_url(std::string_view url);

// Scrubs any embedded rtmp:// or rtmps:// URL paths and explicit secret strings from log text.
[[nodiscard]] std::string redact_secrets_in_text(
    std::string_view text,
    std::span<const std::string> secrets);

// Validates ingest destination:
// - rtmps:// is always accepted (with valid non-empty host and clean stream key).
// - rtmp:// is rejected unless allow_loopback_rtmp==true AND host is loopback (127.0.0.1/localhost/[::1]).
struct ValidatedDestination {
    std::string scheme;     // "rtmps" or "rtmp"
    std::string host;
    bool is_tls = true;
    bool is_loopback = false;
    std::string redacted_url;
};

[[nodiscard]] bool validate_broadcast_destination(
    std::string_view base_url,
    std::string_view stream_key,
    bool allow_loopback_rtmp,
    ValidatedDestination& out,
    std::string& error_out);

// Minimal, safe JSON field helpers for studio control payloads (no external JSON dependency).
[[nodiscard]] std::optional<std::string> studio_json_string(std::string_view json, std::string_view key);
[[nodiscard]] std::optional<std::int64_t> studio_json_int(std::string_view json, std::string_view key);
[[nodiscard]] std::optional<double> studio_json_double(std::string_view json, std::string_view key);
[[nodiscard]] std::optional<bool> studio_json_bool(std::string_view json, std::string_view key);
[[nodiscard]] std::optional<std::string_view> studio_json_object(std::string_view json, std::string_view key);

} // namespace works::dreamteam::xiascreen::studio
