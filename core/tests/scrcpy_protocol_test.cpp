#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {
namespace {

void append_be32(std::vector<std::byte>& buf, std::uint32_t value) {
    std::array<std::byte, 4> tmp{};
    write_be32(tmp, value);
    buf.insert(buf.end(), tmp.begin(), tmp.end());
}

void append_be64(std::vector<std::byte>& buf, std::uint64_t value) {
    std::array<std::byte, 8> tmp{};
    write_be64(tmp, value);
    buf.insert(buf.end(), tmp.begin(), tmp.end());
}

TEST(ScrcpyProtocolTest, ParsesSessionAndMediaPacketsAcrossArbitraryChunkSplits) {
    std::vector<std::byte> wire;

    // 64-byte device metadata
    std::array<std::byte, kDeviceMetaLength> dev_meta{};
    const std::string name = "Infinix X6853";
    std::memcpy(dev_meta.data(), name.data(), name.size());
    wire.insert(wire.end(), dev_meta.begin(), dev_meta.end());

    // 4-byte codec id: H264
    append_be32(wire, static_cast<std::uint32_t>(CodecId::H264));

    // 12-byte session meta (1920x1080, client_resized = true)
    append_be32(wire, 0x80000001U);
    append_be32(wire, 1920U);
    append_be32(wire, 1080U);

    // 12-byte config packet (4-byte SPS)
    append_be64(wire, kPacketFlagConfig);
    append_be32(wire, 4U);
    const std::array<std::byte, 4> sps = {std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}};
    wire.insert(wire.end(), sps.begin(), sps.end());

    // 12-byte keyframe packet (PTS = 16667 us, 5-byte payload)
    append_be64(wire, kPacketFlagKeyFrame | 16667ULL);
    append_be32(wire, 5U);
    const std::array<std::byte, 5> idr = {
        std::byte{0x65}, std::byte{0x88}, std::byte{0x84}, std::byte{0x01}, std::byte{0xFF}};
    wire.insert(wire.end(), idr.begin(), idr.end());

    std::string got_name;
    CodecId got_codec = CodecId::Disabled;
    SessionMeta got_session{};
    std::vector<MediaPacketHeader> got_headers;
    std::vector<std::vector<std::byte>> got_payloads;
    std::string got_error;

    ScrcpyStreamDemuxer demuxer(
        StreamKind::Video,
        true,
        DemuxCallbacks{
            .on_device_meta = [&](std::string_view n) { got_name.assign(n); },
            .on_codec_header = [&](CodecId c) { got_codec = c; },
            .on_session_meta = [&](const SessionMeta& s) { got_session = s; },
            .on_media_packet =
                [&](const MediaPacketHeader& h, std::span<const std::byte> p) {
                    got_headers.push_back(h);
                    got_payloads.emplace_back(p.begin(), p.end());
                },
            .on_error = [&](std::string_view err) { got_error.assign(err); },
        });

    // Feed 3 bytes at a time to stress fragmentation across every header/payload boundary.
    for (std::size_t i = 0; i < wire.size(); i += 3U) {
        const std::size_t n = std::min<std::size_t>(3U, wire.size() - i);
        ASSERT_TRUE(demuxer.feed(std::span<const std::byte>{wire.data() + i, n}));
    }

    EXPECT_TRUE(got_error.empty());
    EXPECT_EQ(got_name, "Infinix X6853");
    EXPECT_EQ(got_codec, CodecId::H264);
    EXPECT_EQ(got_session.width, 1920U);
    EXPECT_EQ(got_session.height, 1080U);
    EXPECT_TRUE(got_session.client_resized);

    ASSERT_EQ(got_headers.size(), 2U);
    EXPECT_TRUE(got_headers[0].is_config);
    EXPECT_FALSE(got_headers[0].is_keyframe);
    EXPECT_EQ(got_headers[0].pts_us, 0ULL);
    EXPECT_EQ(got_payloads[0].size(), 4U);

    EXPECT_FALSE(got_headers[1].is_config);
    EXPECT_TRUE(got_headers[1].is_keyframe);
    EXPECT_EQ(got_headers[1].pts_us, 16667ULL);
    ASSERT_EQ(got_payloads[1].size(), 5U);
    EXPECT_EQ(got_payloads[1][0], std::byte{0x65});
}

TEST(ScrcpyProtocolTest, AudioDisabledCodecCodeStopsGracefullyWithoutError) {
    std::vector<std::byte> wire;
    append_be32(wire, static_cast<std::uint32_t>(CodecId::Disabled));

    bool got_error = false;
    CodecId got_codec = CodecId::Opus;

    ScrcpyStreamDemuxer demuxer(
        StreamKind::Audio,
        false,
        DemuxCallbacks{
            .on_device_meta = {},
            .on_codec_header = [&](CodecId c) { got_codec = c; },
            .on_session_meta = {},
            .on_media_packet = {},
            .on_error = [&](std::string_view) { got_error = true; },
        });

    EXPECT_FALSE(demuxer.feed(wire));
    EXPECT_TRUE(demuxer.stream_disabled());
    EXPECT_FALSE(demuxer.failed());
    EXPECT_FALSE(got_error);
    EXPECT_EQ(got_codec, CodecId::Disabled);
}

TEST(ScrcpyProtocolTest, RejectsOversizedMediaPayload) {
    std::vector<std::byte> wire;
    append_be32(wire, static_cast<std::uint32_t>(CodecId::H265));
    append_be64(wire, 1000ULL);
    append_be32(wire, kMaxMediaPayloadBytes + 1U);

    std::string err_msg;
    ScrcpyStreamDemuxer demuxer(
        StreamKind::Video,
        false,
        DemuxCallbacks{
            .on_device_meta = {},
            .on_codec_header = {},
            .on_session_meta = {},
            .on_media_packet = {},
            .on_error = [&](std::string_view e) { err_msg.assign(e); },
        });

    EXPECT_FALSE(demuxer.feed(wire));
    EXPECT_TRUE(demuxer.failed());
    EXPECT_FALSE(err_msg.empty());
}

} // namespace
} // namespace works::dreamteam::xiascreen::protocol
