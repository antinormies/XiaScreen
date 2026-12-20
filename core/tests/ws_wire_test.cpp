#include "xiascreen/protocol/ws_wire.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <string>

namespace works::dreamteam::xiascreen::protocol {
namespace {

TEST(WsWireTest, ComputesRfc6455HandshakeAcceptKeyExactVector) {
    // Official RFC 6455 Section 1.3 vector
    EXPECT_EQ(compute_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST(WsWireTest, EncodesAndDecodesServerFramesAcrossAllLengthTiers) {
    for (const std::size_t len : {std::size_t{0}, std::size_t{12}, std::size_t{300}, std::size_t{70000}}) {
        std::vector<std::byte> payload(len);
        for (std::size_t i = 0; i < len; ++i) {
            payload[i] = static_cast<std::byte>(i & 0xFFU);
        }

        const auto encoded = encode_ws_server_frame(WsOpcode::Binary, payload);
        const auto decoded = decode_ws_frame(encoded, 128U * 1024U);
        ASSERT_FALSE(decoded.protocol_error);
        ASSERT_TRUE(decoded.frame.has_value());
        EXPECT_EQ(decoded.bytes_consumed, encoded.size());
        EXPECT_EQ(decoded.frame->opcode, WsOpcode::Binary);
        EXPECT_EQ(decoded.frame->payload, payload);
    }
}

TEST(WsWireTest, DecodesMaskedClientTextFrame) {
    const std::string text = "hello-xiascreen";
    const std::array<std::byte, 4> mask = {
        std::byte{0x37}, std::byte{0xFA}, std::byte{0x21}, std::byte{0x3D}};

    std::vector<std::byte> wire;
    wire.push_back(std::byte{0x81}); // FIN + Text
    wire.push_back(static_cast<std::byte>(0x80U | text.size()));
    wire.insert(wire.end(), mask.begin(), mask.end());
    for (std::size_t i = 0; i < text.size(); ++i) {
        wire.push_back(static_cast<std::byte>(text[i]) ^ mask[i & 3U]);
    }

    // Truncated prefix must request more data without error
    const auto partial = decode_ws_frame(std::span<const std::byte>{wire.data(), wire.size() - 2U});
    EXPECT_FALSE(partial.protocol_error);
    EXPECT_FALSE(partial.frame.has_value());
    EXPECT_EQ(partial.bytes_consumed, 0U);

    // Full frame decodes cleanly
    const auto full = decode_ws_frame(wire);
    ASSERT_FALSE(full.protocol_error);
    ASSERT_TRUE(full.frame.has_value());
    EXPECT_EQ(full.bytes_consumed, wire.size());
    EXPECT_EQ(full.frame->opcode, WsOpcode::Text);
    const std::string decoded_text(
        reinterpret_cast<const char*>(full.frame->payload.data()),
        full.frame->payload.size());
    EXPECT_EQ(decoded_text, text);
}

TEST(WsWireTest, BuildsMediaAndSessionGeometryEnvelopes) {
    const SessionMeta session{.width = 1920, .height = 1080, .client_resized = true};
    const auto geo = build_session_geometry_envelope(session, CodecId::H264, CodecId::Opus, 987654ULL);
    ASSERT_EQ(geo.size(), kWsMediaEnvelopeHeaderBytes + 16U);
    EXPECT_EQ(std::to_integer<std::uint8_t>(geo[0]), static_cast<std::uint8_t>(WsMediaType::SessionGeometry));
    EXPECT_EQ(std::to_integer<std::uint8_t>(geo[1]), kWsFlagClientResized);
    EXPECT_EQ(read_be64(std::span<const std::byte, 8>{geo.data() + 12, 8}), 987654ULL);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{geo.data() + 20, 4}), 1920U);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{geo.data() + 24, 4}), 1080U);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{geo.data() + 28, 4}), static_cast<std::uint32_t>(CodecId::H264));
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{geo.data() + 32, 4}), static_cast<std::uint32_t>(CodecId::Opus));
}

} // namespace
} // namespace works::dreamteam::xiascreen::protocol
