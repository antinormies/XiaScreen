#include "status/companion_status.hpp"
#include "adb/adb_client.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <mutex>
#include <random>

namespace works::dreamteam::xiascreen::status {

namespace {

constexpr std::array<char, 16> kHexDigits = {
    '0', '1', '2', '3', '4', '5', '6', '7',
    '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
};

void append_hex_u64(std::string& out, std::uint64_t value, std::size_t width_chars) {
    for (std::size_t i = width_chars; i > 0U; --i) {
        const unsigned int shift = static_cast<unsigned int>((i - 1U) * 4U);
        out.push_back(kHexDigits[static_cast<std::size_t>((value >> shift) & 0xFU)]);
    }
}

template <typename UnsignedInt>
void append_uint(std::string& out, UnsignedInt value) {
    std::array<char, 32> buf{};
    const auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    if (ec == std::errc{}) {
        out.append(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
    } else {
        out.push_back('0');
    }
}

[[nodiscard]] std::uint64_t next_random_u64() {
    static std::mutex rng_mutex;
    static std::mt19937_64 rng = []() {
        std::random_device rd;
        const auto time_seed = static_cast<std::uint64_t>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count());
        std::seed_seq seq{
            rd(),
            rd(),
            static_cast<std::uint32_t>(time_seed & 0xFFFFFFFFULL),
            static_cast<std::uint32_t>(time_seed >> 32U),
        };
        return std::mt19937_64(seq);
    }();

    std::lock_guard<std::mutex> lock(rng_mutex);
    return rng();
}

} // namespace

std::string generate_opaque_session_id() {
    static std::atomic<std::uint64_t> sequence{0};
    const std::uint64_t seq = sequence.fetch_add(1U, std::memory_order_relaxed) + 1U;
    const std::uint64_t nonce = next_random_u64();

    std::string id;
    id.reserve(24U);
    append_hex_u64(id, seq, 8U);
    append_hex_u64(id, nonce, 16U);
    return id;
}

std::string_view transport_for_serial(std::string_view serial) noexcept {
    if (serial.empty()) {
        return "";
    }
    return adb::is_wireless_serial(serial) ? "wifi" : "usb";
}

std::string_view codec_to_status_string(std::optional<protocol::CodecId> codec) noexcept {
    if (!codec.has_value()) {
        return "";
    }
    return protocol::codec_name(*codec);
}

std::string escape_json_string(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 8U);
    for (const char ch : raw) {
        const auto uc = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"':
                out.append("\\\"");
                break;
            case '\\':
                out.append("\\\\");
                break;
            case '\b':
                out.append("\\b");
                break;
            case '\f':
                out.append("\\f");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            default:
                if (uc < 0x20U) {
                    out.append("\\u00");
                    out.push_back(kHexDigits[(uc >> 4U) & 0xFU]);
                    out.push_back(kHexDigits[uc & 0xFU]);
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

CompanionStatusSnapshot build_companion_status_snapshot(
    watchdog::SessionState state,
    std::string_view active_serial,
    std::string_view session_id,
    const std::optional<session::SessionMetrics>& metrics,
    std::size_t clients) {
    CompanionStatusSnapshot snapshot;
    snapshot.app_id.assign(kAppId);
    snapshot.clients = clients;

    if (state == watchdog::SessionState::Idle) {
        snapshot.state = watchdog::SessionState::Idle;
        return snapshot;
    }

    snapshot.transport.assign(transport_for_serial(active_serial));

    if (state == watchdog::SessionState::Reconnecting || !metrics.has_value()) {
        snapshot.state = (state == watchdog::SessionState::Streaming)
                             ? watchdog::SessionState::Connecting
                             : state;
        return snapshot;
    }

    // Never report streaming before at least one non-config video frame has arrived.
    if (state == watchdog::SessionState::Streaming && metrics->video_frames == 0U) {
        snapshot.state = watchdog::SessionState::Connecting;
    } else {
        snapshot.state = state;
    }

    snapshot.session_id.assign(session_id);
    snapshot.width = metrics->width;
    snapshot.height = metrics->height;
    snapshot.video_frames = metrics->video_frames;
    snapshot.video_bytes = metrics->video_bytes;
    snapshot.audio_packets = metrics->audio_packets;
    snapshot.audio_bytes = metrics->audio_bytes;
    snapshot.video_codec.assign(codec_to_status_string(metrics->video_codec));
    snapshot.audio_codec.assign(codec_to_status_string(metrics->audio_codec));
    return snapshot;
}

std::string serialize_companion_status_json(const CompanionStatusSnapshot& snapshot) {
    std::string json;
    json.reserve(288U);
    json.append(R"({"appId":")");
    json.append(escape_json_string(snapshot.app_id));
    json.append(R"(","sessionId":")");
    json.append(escape_json_string(snapshot.session_id));
    json.append(R"(","state":")");
    json.append(watchdog::to_string(snapshot.state));
    json.append(R"(","transport":")");
    json.append(escape_json_string(snapshot.transport));
    json.append(R"(","width":)");
    append_uint(json, snapshot.width);
    json.append(R"(,"height":)");
    append_uint(json, snapshot.height);
    json.append(R"(,"videoFrames":)");
    append_uint(json, snapshot.video_frames);
    json.append(R"(,"videoBytes":)");
    append_uint(json, snapshot.video_bytes);
    json.append(R"(,"audioPackets":)");
    append_uint(json, snapshot.audio_packets);
    json.append(R"(,"audioBytes":)");
    append_uint(json, snapshot.audio_bytes);
    json.append(R"(,"clients":)");
    append_uint(json, snapshot.clients);
    json.append(R"(,"videoCodec":")");
    json.append(escape_json_string(snapshot.video_codec));
    json.append(R"(","audioCodec":")");
    json.append(escape_json_string(snapshot.audio_codec));
    json.push_back('"');
    if (snapshot.controls) {
        const auto& c = *snapshot.controls;
        const auto& display = c.capabilities.display();
        json.append(R"(,"controls":{"sourceWidth":)");
        append_uint(json, display.width);
        json.append(R"(,"sourceHeight":)");
        append_uint(json, display.height);
        json.append(R"(,"autoSize":)");
        append_uint(json, c.auto_size);
        json.append(R"(,"autoFps":)");
        append_uint(json, c.auto_fps);
        json.append(R"(,"quality":")").append(escape_json_string(c.selected.quality));
        json.append(R"(","fps":)");
        append_uint(json, c.selected.fps);
        json.append(R"(,"change":")").append(escape_json_string(c.change));
        json.append(R"(","qualities":[)");
        for (const auto& choice : c.capabilities.qualities()) {
            if (json.back() != '[') json.push_back(',');
            json.push_back('"');
            json.append(escape_json_string(choice));
            json.push_back('"');
        }
        json.append(R"(],"rates":[)");
        for (const auto rate : c.capabilities.rates()) {
            if (json.back() != '[') json.push_back(',');
            append_uint(json, rate);
        }
        json.append("]}");
    }
    json.push_back('}');
    return json;
}

} // namespace works::dreamteam::xiascreen::status
