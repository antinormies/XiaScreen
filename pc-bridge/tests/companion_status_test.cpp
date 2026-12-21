#include "status/companion_status.hpp"

#include <gtest/gtest.h>

#include <cctype>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>

namespace works::dreamteam::xiascreen::status {
namespace {

struct FlatJsonObject {
    std::unordered_map<std::string, std::string> string_fields;
    std::unordered_map<std::string, std::uint64_t> int_fields;
    std::set<std::string> all_keys;
};

[[nodiscard]] std::optional<FlatJsonObject> parse_flat_json_object(std::string_view json) {
    FlatJsonObject obj;
    std::size_t pos = 0;
    auto skip_ws = [&]() {
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            ++pos;
        }
    };
    auto parse_string = [&]() -> std::optional<std::string> {
        if (pos >= json.size() || json[pos] != '"') {
            return std::nullopt;
        }
        ++pos;
        std::string out;
        while (pos < json.size()) {
            const char ch = json[pos++];
            if (ch == '"') {
                return out;
            }
            if (ch == '\\') {
                if (pos >= json.size()) {
                    return std::nullopt;
                }
                const char esc = json[pos++];
                switch (esc) {
                    case '"':
                    case '\\':
                    case '/':
                        out.push_back(esc);
                        break;
                    case 'b':
                        out.push_back('\b');
                        break;
                    case 'f':
                        out.push_back('\f');
                        break;
                    case 'n':
                        out.push_back('\n');
                        break;
                    case 'r':
                        out.push_back('\r');
                        break;
                    case 't':
                        out.push_back('\t');
                        break;
                    default:
                        return std::nullopt;
                }
            } else {
                out.push_back(ch);
            }
        }
        return std::nullopt;
    };

    skip_ws();
    if (pos >= json.size() || json[pos] != '{') {
        return std::nullopt;
    }
    ++pos;
    skip_ws();
    if (pos < json.size() && json[pos] == '}') {
        ++pos;
        skip_ws();
        return pos == json.size() ? std::optional<FlatJsonObject>{std::move(obj)} : std::nullopt;
    }

    while (pos < json.size()) {
        skip_ws();
        const auto key = parse_string();
        if (!key.has_value() || obj.all_keys.contains(*key)) {
            return std::nullopt;
        }
        skip_ws();
        if (pos >= json.size() || json[pos] != ':') {
            return std::nullopt;
        }
        ++pos;
        skip_ws();
        if (pos >= json.size()) {
            return std::nullopt;
        }
        if (json[pos] == '"') {
            const auto val = parse_string();
            if (!val.has_value()) {
                return std::nullopt;
            }
            obj.all_keys.insert(*key);
            obj.string_fields.emplace(*key, *val);
        } else if (std::isdigit(static_cast<unsigned char>(json[pos]))) {
            std::uint64_t val = 0;
            while (pos < json.size() && std::isdigit(static_cast<unsigned char>(json[pos]))) {
                val = val * 10ULL + static_cast<std::uint64_t>(json[pos] - '0');
                ++pos;
            }
            obj.all_keys.insert(*key);
            obj.int_fields.emplace(*key, val);
        } else {
            return std::nullopt;
        }

        skip_ws();
        if (pos < json.size() && json[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < json.size() && json[pos] == '}') {
            ++pos;
            skip_ws();
            return pos == json.size() ? std::optional<FlatJsonObject>{std::move(obj)} : std::nullopt;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

TEST(CompanionStatusTest, SerializesExactContractKeysWithoutSensitiveFields) {
    session::SessionMetrics metrics;
    metrics.device_name = "SecretPixel9Pro";
    metrics.width = 1920;
    metrics.height = 1080;
    metrics.video_codec = protocol::CodecId::H264;
    metrics.audio_codec = protocol::CodecId::Opus;
    metrics.video_frames = 420;
    metrics.video_bytes = 9876543ULL;
    metrics.audio_packets = 350;
    metrics.audio_bytes = 84000ULL;

    const std::string serial = "R5CT12345SENSITIVE";
    const std::string session_id = generate_opaque_session_id();
    const auto snapshot = build_companion_status_snapshot(
        watchdog::SessionState::Streaming,
        serial,
        session_id,
        metrics,
        2U);
    const std::string json = serialize_companion_status_json(snapshot);

    // Must never leak serial, device name, or control/health-only keys.
    EXPECT_EQ(json.find(serial), std::string::npos);
    EXPECT_EQ(json.find("SecretPixel9Pro"), std::string::npos);
    EXPECT_EQ(json.find("\"serial\""), std::string::npos);
    EXPECT_EQ(json.find("\"deviceName\""), std::string::npos);
    EXPECT_EQ(json.find("\"message\""), std::string::npos);
    EXPECT_EQ(json.find("\"os\""), std::string::npos);
    EXPECT_EQ(json.find("\"ok\""), std::string::npos);

    const auto parsed = parse_flat_json_object(json);
    ASSERT_TRUE(parsed.has_value()) << json;

    const std::set<std::string> expected_keys = {
        "appId",
        "sessionId",
        "state",
        "transport",
        "width",
        "height",
        "videoFrames",
        "videoBytes",
        "audioPackets",
        "audioBytes",
        "clients",
        "videoCodec",
        "audioCodec",
    };
    EXPECT_EQ(parsed->all_keys, expected_keys);

    EXPECT_EQ(parsed->string_fields.at("appId"), "works.dreamteam.xiascreen");
    EXPECT_EQ(parsed->string_fields.at("sessionId"), session_id);
    EXPECT_EQ(parsed->string_fields.at("state"), "streaming");
    EXPECT_EQ(parsed->string_fields.at("transport"), "usb");
    EXPECT_EQ(parsed->string_fields.at("videoCodec"), "h264");
    EXPECT_EQ(parsed->string_fields.at("audioCodec"), "opus");

    EXPECT_EQ(parsed->int_fields.at("width"), 1920ULL);
    EXPECT_EQ(parsed->int_fields.at("height"), 1080ULL);
    EXPECT_EQ(parsed->int_fields.at("videoFrames"), 420ULL);
    EXPECT_EQ(parsed->int_fields.at("videoBytes"), 9876543ULL);
    EXPECT_EQ(parsed->int_fields.at("audioPackets"), 350ULL);
    EXPECT_EQ(parsed->int_fields.at("audioBytes"), 84000ULL);
    EXPECT_EQ(parsed->int_fields.at("clients"), 2ULL);
}

TEST(CompanionStatusTest, OptionalControlsReportSourceAndPresetIndependentlyOfActualSize) {
    CompanionStatusSnapshot snapshot;
    snapshot.width = 720;
    snapshot.height = 1624;
    snapshot.controls = ControlStatus{
        session::StreamControls({1080, 2436, {144}}, false, {}), {"720", 90}, 1920, 60, "applying"};
    const std::string json = serialize_companion_status_json(snapshot);
    EXPECT_NE(json.find(R"("width":720,"height":1624)"), std::string::npos);
    EXPECT_NE(json.find(R"("controls":{"sourceWidth":1080,"sourceHeight":2436,"autoSize":1920,"autoFps":60,)"),
              std::string::npos);
    EXPECT_TRUE(json.ends_with(R"("quality":"720","fps":90,"change":"applying",)"
                               R"("qualities":["auto","native","360","480","720","1080"],"rates":[24,30,60,90,120,144]}})"));
}

TEST(CompanionStatusTest, SessionIdsAreOpaqueUniqueAndLowercaseHex) {
    std::set<std::string> seen;
    for (int i = 0; i < 64; ++i) {
        const std::string id = generate_opaque_session_id();
        EXPECT_EQ(id.size(), 24U);
        for (const char ch : id) {
            EXPECT_TRUE((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')) << id;
        }
        EXPECT_TRUE(seen.insert(id).second);
    }
}

TEST(CompanionStatusTest, NeverReportsStreamingBeforeVideoFramesArrive) {
    session::SessionMetrics metrics;
    metrics.width = 1920;
    metrics.height = 1080;
    metrics.video_codec = protocol::CodecId::H264;
    metrics.audio_codec = protocol::CodecId::Opus;
    metrics.video_frames = 0;
    metrics.video_bytes = 64; // e.g. SPS/PPS config bytes only
    metrics.audio_packets = 12;
    metrics.audio_bytes = 2400;

    const auto before_frames = build_companion_status_snapshot(
        watchdog::SessionState::Streaming,
        "USB123",
        "sess-a",
        metrics,
        1U);
    EXPECT_EQ(before_frames.state, watchdog::SessionState::Connecting);
    EXPECT_EQ(before_frames.video_frames, 0U);

    metrics.video_frames = 1;
    const auto after_first_frame = build_companion_status_snapshot(
        watchdog::SessionState::Streaming,
        "USB123",
        "sess-a",
        metrics,
        1U);
    EXPECT_EQ(after_first_frame.state, watchdog::SessionState::Streaming);
    EXPECT_EQ(after_first_frame.video_frames, 1U);
}

TEST(CompanionStatusTest, WirelessDebuggingServiceNamesReportWifi) {
    EXPECT_EQ(transport_for_serial("adb-ABC-123._adb-tls-connect._tcp"), "wifi");
    EXPECT_EQ(transport_for_serial("adb-ABC-123._adb-tls-connect._tcp.local."), "wifi");
    EXPECT_EQ(transport_for_serial("adb-ABC-123"), "usb");
}

TEST(CompanionStatusTest, CoversIdleReconnectingWifiTransportAndDisabledAudio) {
    const auto idle = build_companion_status_snapshot(
        watchdog::SessionState::Idle,
        "",
        "stale-session",
        std::nullopt,
        0U);
    EXPECT_EQ(idle.state, watchdog::SessionState::Idle);
    EXPECT_TRUE(idle.session_id.empty());
    EXPECT_TRUE(idle.transport.empty());
    EXPECT_EQ(idle.width, 0U);
    EXPECT_EQ(idle.height, 0U);
    EXPECT_TRUE(idle.video_codec.empty());
    EXPECT_TRUE(idle.audio_codec.empty());

    const auto reconnecting = build_companion_status_snapshot(
        watchdog::SessionState::Reconnecting,
        "192.168.1.77:5555",
        "stale-session",
        std::nullopt,
        1U);
    EXPECT_EQ(reconnecting.state, watchdog::SessionState::Reconnecting);
    EXPECT_TRUE(reconnecting.session_id.empty());
    EXPECT_EQ(reconnecting.transport, "wifi");
    EXPECT_EQ(reconnecting.clients, 1U);
    EXPECT_EQ(serialize_companion_status_json(reconnecting).find("192.168.1.77"), std::string::npos);

    session::SessionMetrics no_audio;
    no_audio.width = 1280;
    no_audio.height = 720;
    no_audio.video_codec = protocol::CodecId::H265;
    no_audio.audio_codec = protocol::CodecId::Disabled;
    no_audio.video_frames = 5;
    no_audio.video_bytes = 12000;

    const auto disabled_audio = build_companion_status_snapshot(
        watchdog::SessionState::Streaming,
        "192.168.1.77:5555",
        "sess-no-audio",
        no_audio,
        0U);
    EXPECT_EQ(disabled_audio.transport, "wifi");
    EXPECT_EQ(disabled_audio.video_codec, "h265");
    EXPECT_EQ(disabled_audio.audio_codec, "disabled");
    EXPECT_EQ(disabled_audio.audio_packets, 0U);
    EXPECT_EQ(disabled_audio.audio_bytes, 0U);

    session::SessionMetrics pending_audio;
    pending_audio.video_codec = protocol::CodecId::H264;
    pending_audio.audio_codec = std::nullopt;
    const auto connecting_pending = build_companion_status_snapshot(
        watchdog::SessionState::Connecting,
        "USB999",
        "sess-pending",
        pending_audio,
        0U);
    EXPECT_EQ(connecting_pending.video_codec, "h264");
    EXPECT_TRUE(connecting_pending.audio_codec.empty());
}

} // namespace
} // namespace works::dreamteam::xiascreen::status
