#include "xiascreen/protocol/direct_protocol.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {
namespace {

TEST(DirectProtocolTest, RoundTripsAllFrameTypesWithByteByByteChunking) {
    std::string got_json;
    DirectVideoConfig got_vcfg;
    std::uint64_t got_vpts = 0;
    bool got_vkey = false;
    std::vector<std::byte> got_vdata;
    DirectAudioConfig got_acfg;
    std::uint64_t got_apts = 0;
    std::vector<std::byte> got_adata;
    std::string got_err;

    DirectFrameDecoder decoder(DirectFrameCallbacks{
        .on_control_json = [&](std::string_view j) { got_json.assign(j); },
        .on_video_config = [&](const DirectVideoConfig& c) { got_vcfg = c; },
        .on_video_packet =
            [&](std::uint64_t pts, bool key, std::span<const std::byte> data) {
                got_vpts = pts;
                got_vkey = key;
                got_vdata.assign(data.begin(), data.end());
            },
        .on_audio_config = [&](const DirectAudioConfig& c) { got_acfg = c; },
        .on_audio_packet =
            [&](std::uint64_t pts, std::span<const std::byte> data) {
                got_apts = pts;
                got_adata.assign(data.begin(), data.end());
            },
        .on_error = [&](std::string_view e) { got_err.assign(e); },
    });

    const std::vector<std::byte> sps{std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x67}};
    const std::vector<std::byte> idr{std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x65}, std::byte{0xAA}};
    const std::vector<std::byte> opus_head(19, std::byte{0x4F});
    const std::vector<std::byte> opus_pkt{std::byte{0xF8}, std::byte{0x01}, std::byte{0x02}};

    std::vector<std::byte> wire;
    auto append = [&](const std::vector<std::byte>& f) { wire.insert(wire.end(), f.begin(), f.end()); };
    append(encode_direct_control_json(R"({"type":"ping","tsUs":42})"));
    append(encode_direct_video_config(CodecId::H264, 1920, 1080, sps));
    append(encode_direct_video_packet(16667ULL, true, idr));
    append(encode_direct_audio_config(CodecId::Opus, opus_head));
    append(encode_direct_audio_packet(20000ULL, opus_pkt));

    for (const std::byte b : wire) {
        ASSERT_TRUE(decoder.feed(std::span<const std::byte>{&b, 1}));
    }

    EXPECT_TRUE(got_err.empty());
    EXPECT_EQ(got_json, R"({"type":"ping","tsUs":42})");
    EXPECT_EQ(got_vcfg.codec, CodecId::H264);
    EXPECT_EQ(got_vcfg.width, 1920U);
    EXPECT_EQ(got_vcfg.height, 1080U);
    EXPECT_EQ(got_vcfg.config_bytes, sps);
    EXPECT_EQ(got_vpts, 16667ULL);
    EXPECT_TRUE(got_vkey);
    EXPECT_EQ(got_vdata, idr);
    EXPECT_EQ(got_acfg.codec, CodecId::Opus);
    EXPECT_EQ(got_acfg.config_bytes, opus_head);
    EXPECT_EQ(got_apts, 20000ULL);
    EXPECT_EQ(got_adata, opus_pkt);
}

TEST(DirectProtocolTest, RejectsInvalidVersionTypeAndOversizedControlFrames) {
    std::string err;
    DirectFrameDecoder bad_ver(DirectFrameCallbacks{.on_error = [&](std::string_view e) { err.assign(e); }});
    std::array<std::byte, 8> hdr{};
    hdr[0] = std::byte{0x02};
    hdr[1] = std::byte{0x01};
    EXPECT_FALSE(bad_ver.feed(hdr));
    EXPECT_FALSE(err.empty());

    err.clear();
    DirectFrameDecoder bad_type(DirectFrameCallbacks{.on_error = [&](std::string_view e) { err.assign(e); }});
    hdr[0] = std::byte{0x01};
    hdr[1] = std::byte{0x7F};
    EXPECT_FALSE(bad_type.feed(hdr));
    EXPECT_FALSE(err.empty());

    err.clear();
    DirectFrameDecoder huge_ctrl(DirectFrameCallbacks{.on_error = [&](std::string_view e) { err.assign(e); }});
    hdr[0] = std::byte{0x01};
    hdr[1] = std::byte{0x01};
    write_be32(std::span<std::byte, 4>{hdr.data() + 4, 4}, kDirectMaxControlPayloadBytes + 1U);
    EXPECT_FALSE(huge_ctrl.feed(hdr));
    EXPECT_FALSE(err.empty());
}

} // namespace
} // namespace works::dreamteam::xiascreen::protocol
