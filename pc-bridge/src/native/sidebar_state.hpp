#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::native {

// Session states reported by DirectReceiver / the native media sink:
// "idle" (listener on, waiting for phone), "connecting" (phone connected or
// pairing request), "streaming" (live video), "reconnecting", "disconnected"
// (listener off) and "error" (listener failed to open).

[[nodiscard]] inline bool is_listener_on(std::string_view state) noexcept {
    return state == "idle" || state == "connecting" || state == "streaming" || state == "reconnecting";
}

[[nodiscard]] inline bool is_pairing_message(std::string_view message) noexcept {
    return message.find("Pair request") != std::string_view::npos ||
           message.find("Code ") != std::string_view::npos;
}

// Order matches the native controls: Connect, Reconnect, Check connection, Disconnect.
// Connect only applies while the listener is off; Reconnect and Disconnect only
// apply while it is on; Check connection is always available.
[[nodiscard]] inline std::array<bool, 4> listener_control_states(
    std::string_view state,
    bool has_listener) noexcept {
    if (!has_listener) {
        return {false, false, false, false};
    }
    const bool on = is_listener_on(state);
    return {!on, on, true, on};
}

[[nodiscard]] inline bool listener_action_enabled(
    std::string_view state,
    std::size_t index,
    bool has_listener) noexcept {
    if (index >= 4U) {
        return false;
    }
    return listener_control_states(state, has_listener)[index];
}

[[nodiscard]] inline std::string ascii_upper(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    return out;
}

[[nodiscard]] inline std::string status_label(std::string_view state, std::string_view message) {
    if (state == "connecting" && is_pairing_message(message)) {
        return "PAIRING";
    }
    if (state == "streaming") {
        return "LIVE";
    }
    if (state == "connecting") {
        return "CONNECTING";
    }
    if (state == "reconnecting") {
        return "RECONNECTING";
    }
    if (state == "disconnected") {
        return "DISCONNECTED";
    }
    if (state == "error") {
        return "ERROR";
    }
    if (state.empty()) {
        return "WAITING";
    }
    if (state == "idle") {
        return "LISTENING";
    }
    return ascii_upper(state);
}

[[nodiscard]] inline std::string format_codec_label(std::string_view codec) {
    if (codec.empty()) {
        return "--";
    }
    const std::string upper = ascii_upper(codec);
    if (upper == "H264") {
        return "H.264";
    }
    if (upper == "H265" || upper == "HEVC") {
        return "H.265";
    }
    if (upper == "AV1") {
        return "AV1";
    }
    return upper;
}

[[nodiscard]] inline std::string format_decoder_label(std::string_view backend) {
    if (backend.empty() || backend == "pending" || backend == "none") {
        return "--";
    }
    if (backend == "vaapi") {
        return "VA-API";
    }
    if (backend == "d3d11va") {
        return "D3D11VA";
    }
    if (backend == "software" || backend == "sw") {
        return "FFmpeg SW";
    }
    if (backend == "error") {
        return "Unavailable";
    }
    return ascii_upper(backend);
}

[[nodiscard]] inline std::string format_renderer_label(std::string_view name) {
    if (name.empty()) {
        return "--";
    }
    if (name == "opengl") {
        return "OpenGL";
    }
    if (name == "opengles2") {
        return "OpenGL ES";
    }
    if (name == "vulkan") {
        return "Vulkan";
    }
    if (name == "direct3d11" || name == "d3d11") {
        return "Direct3D 11";
    }
    if (name == "direct3d12" || name == "d3d12") {
        return "Direct3D 12";
    }
    if (name == "metal") {
        return "Metal";
    }
    if (name == "software") {
        return "Software";
    }
    std::string out(name);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') {
        out[0] = static_cast<char>(out[0] - 'a' + 'A');
    }
    return out;
}

} // namespace works::dreamteam::xiascreen::native
