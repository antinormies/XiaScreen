#include "xiascreen/protocol/ws_wire.hpp"

#include <array>
#include <cstring>

namespace works::dreamteam::xiascreen::protocol {

namespace {

constexpr std::string_view kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

[[nodiscard]] constexpr std::uint32_t rol32(std::uint32_t value, unsigned int bits) noexcept {
    return (value << bits) | (value >> (32U - bits));
}

// Minimal RFC 3174 SHA-1 used exclusively for RFC 6455 Sec-WebSocket-Accept handshakes.
[[nodiscard]] std::array<std::uint8_t, 20> sha1_digest(std::string_view input) {
    std::uint32_t h0 = 0x67452301U;
    std::uint32_t h1 = 0xEFCDAB89U;
    std::uint32_t h2 = 0x98BADCFEU;
    std::uint32_t h3 = 0x10325476U;
    std::uint32_t h4 = 0xC3D2E1F0U;

    const std::uint64_t bit_len = static_cast<std::uint64_t>(input.size()) * 8ULL;
    std::vector<std::uint8_t> msg(input.size());
    if (!input.empty()) {
        std::memcpy(msg.data(), input.data(), input.size());
    }
    msg.push_back(0x80U);
    while ((msg.size() % 64U) != 56U) {
        msg.push_back(0x00U);
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> static_cast<unsigned int>(shift)) & 0xFFULL));
    }

    std::array<std::uint32_t, 80> w{};
    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64U) {
        for (std::size_t i = 0; i < 16U; ++i) {
            const std::size_t j = chunk + i * 4U;
            w[i] = (static_cast<std::uint32_t>(msg[j]) << 24U) |
                   (static_cast<std::uint32_t>(msg[j + 1U]) << 16U) |
                   (static_cast<std::uint32_t>(msg[j + 2U]) << 8U) |
                   static_cast<std::uint32_t>(msg[j + 3U]);
        }
        for (std::size_t i = 16U; i < 80U; ++i) {
            w[i] = rol32(w[i - 3U] ^ w[i - 8U] ^ w[i - 14U] ^ w[i - 16U], 1U);
        }

        std::uint32_t a = h0;
        std::uint32_t b = h1;
        std::uint32_t c = h2;
        std::uint32_t d = h3;
        std::uint32_t e = h4;

        for (std::size_t i = 0; i < 80U; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20U) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40U) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60U) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            const std::uint32_t temp = rol32(a, 5U) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol32(b, 30U);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    const std::array<std::uint32_t, 5> state = {h0, h1, h2, h3, h4};
    std::array<std::uint8_t, 20> out{};
    for (std::size_t i = 0; i < 5U; ++i) {
        out[i * 4U] = static_cast<std::uint8_t>((state[i] >> 24U) & 0xFFU);
        out[i * 4U + 1U] = static_cast<std::uint8_t>((state[i] >> 16U) & 0xFFU);
        out[i * 4U + 2U] = static_cast<std::uint8_t>((state[i] >> 8U) & 0xFFU);
        out[i * 4U + 3U] = static_cast<std::uint8_t>(state[i] & 0xFFU);
    }
    return out;
}

[[nodiscard]] std::string base64_encode(std::span<const std::uint8_t> data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2U) / 3U) * 4U);

    std::size_t i = 0;
    while (i + 3U <= data.size()) {
        const std::uint32_t triple = (static_cast<std::uint32_t>(data[i]) << 16U) |
                                     (static_cast<std::uint32_t>(data[i + 1U]) << 8U) |
                                     static_cast<std::uint32_t>(data[i + 2U]);
        out.push_back(kAlphabet[(triple >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(triple >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(triple >> 6U) & 0x3FU]);
        out.push_back(kAlphabet[triple & 0x3FU]);
        i += 3U;
    }

    const std::size_t rem = data.size() - i;
    if (rem == 1U) {
        const std::uint32_t val = static_cast<std::uint32_t>(data[i]) << 16U;
        out.push_back(kAlphabet[(val >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(val >> 12U) & 0x3FU]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2U) {
        const std::uint32_t val = (static_cast<std::uint32_t>(data[i]) << 16U) |
                                  (static_cast<std::uint32_t>(data[i + 1U]) << 8U);
        out.push_back(kAlphabet[(val >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(val >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(val >> 6U) & 0x3FU]);
        out.push_back('=');
    }

    return out;
}

} // namespace

std::string compute_ws_accept_key(std::string_view sec_websocket_key) {
    std::string combined;
    combined.reserve(sec_websocket_key.size() + kWsGuid.size());
    combined.append(sec_websocket_key);
    combined.append(kWsGuid);
    const auto digest = sha1_digest(combined);
    return base64_encode(digest);
}

std::vector<std::byte> encode_ws_server_frame(WsOpcode opcode, std::span<const std::byte> payload) {
    const std::size_t len = payload.size();
    std::size_t header_len = 2U;
    if (len >= 126U && len <= 0xFFFFU) {
        header_len = 4U;
    } else if (len > 0xFFFFU) {
        header_len = 10U;
    }

    std::vector<std::byte> frame(header_len + len);
    frame[0] = static_cast<std::byte>(0x80U | (static_cast<std::uint8_t>(opcode) & 0x0FU));
    if (len < 126U) {
        frame[1] = static_cast<std::byte>(len);
    } else if (len <= 0xFFFFU) {
        frame[1] = static_cast<std::byte>(126U);
        write_be16(std::span<std::byte, 2>{frame.data() + 2, 2}, static_cast<std::uint16_t>(len));
    } else {
        frame[1] = static_cast<std::byte>(127U);
        write_be64(std::span<std::byte, 8>{frame.data() + 2, 8}, static_cast<std::uint64_t>(len));
    }

    if (len > 0U) {
        std::memcpy(frame.data() + header_len, payload.data(), len);
    }
    return frame;
}

std::vector<std::byte> encode_ws_text_frame(std::string_view text) {
    const auto bytes = std::as_bytes(std::span<const char>{text.data(), text.size()});
    return encode_ws_server_frame(WsOpcode::Text, bytes);
}

WsDecodeResult decode_ws_frame(std::span<const std::byte> buffer, std::size_t max_payload_bytes) {
    if (buffer.size() < 2U) {
        return {};
    }

    const auto b0 = std::to_integer<std::uint8_t>(buffer[0]);
    const auto b1 = std::to_integer<std::uint8_t>(buffer[1]);

    // RSV bits must be 0 when no extensions are negotiated.
    if ((b0 & 0x70U) != 0U) {
        return WsDecodeResult{.frame = std::nullopt, .bytes_consumed = 0, .protocol_error = true};
    }

    const bool fin = (b0 & 0x80U) != 0U;
    const auto opcode_raw = static_cast<std::uint8_t>(b0 & 0x0FU);
    const bool masked = (b1 & 0x80U) != 0U;
    std::uint64_t payload_len = static_cast<std::uint64_t>(b1 & 0x7FU);

    std::size_t pos = 2U;
    if (payload_len == 126U) {
        if (buffer.size() < pos + 2U) {
            return {};
        }
        payload_len = read_be16(std::span<const std::byte, 2>{buffer.data() + pos, 2});
        pos += 2U;
    } else if (payload_len == 127U) {
        if (buffer.size() < pos + 8U) {
            return {};
        }
        payload_len = read_be64(std::span<const std::byte, 8>{buffer.data() + pos, 8});
        if ((payload_len & (1ULL << 63U)) != 0ULL) {
            return WsDecodeResult{.frame = std::nullopt, .bytes_consumed = 0, .protocol_error = true};
        }
        pos += 8U;
    }

    if (payload_len > max_payload_bytes) {
        return WsDecodeResult{.frame = std::nullopt, .bytes_consumed = 0, .protocol_error = true};
    }

    std::array<std::byte, 4> mask_key{};
    if (masked) {
        if (buffer.size() < pos + 4U) {
            return {};
        }
        std::memcpy(mask_key.data(), buffer.data() + pos, 4U);
        pos += 4U;
    }

    const auto total_needed = pos + static_cast<std::size_t>(payload_len);
    if (buffer.size() < total_needed) {
        return {};
    }

    WsFrame frame;
    frame.fin = fin;
    frame.opcode = static_cast<WsOpcode>(opcode_raw);
    frame.payload.resize(static_cast<std::size_t>(payload_len));
    for (std::size_t i = 0; i < frame.payload.size(); ++i) {
        const std::byte raw = buffer[pos + i];
        frame.payload[i] = masked ? (raw ^ mask_key[i & 3U]) : raw;
    }

    return WsDecodeResult{
        .frame = std::move(frame),
        .bytes_consumed = total_needed,
        .protocol_error = false,
    };
}

std::vector<std::byte> build_media_envelope(
    WsMediaType type,
    std::uint8_t flags,
    std::uint64_t pts_us,
    std::uint64_t capture_wall_us,
    std::span<const std::byte> payload) {
    std::vector<std::byte> out(kWsMediaEnvelopeHeaderBytes + payload.size());
    out[0] = static_cast<std::byte>(type);
    out[1] = static_cast<std::byte>(flags);
    out[2] = std::byte{0};
    out[3] = std::byte{0};
    write_be64(std::span<std::byte, 8>{out.data() + 4, 8}, pts_us);
    write_be64(std::span<std::byte, 8>{out.data() + 12, 8}, capture_wall_us);
    if (!payload.empty()) {
        std::memcpy(out.data() + kWsMediaEnvelopeHeaderBytes, payload.data(), payload.size());
    }
    return out;
}

std::vector<std::byte> build_session_geometry_envelope(
    const SessionMeta& session,
    CodecId video_codec,
    CodecId audio_codec,
    std::uint64_t wall_us) {
    std::array<std::byte, 16> payload{};
    write_be32(std::span<std::byte, 4>{payload.data() + 0, 4}, session.width);
    write_be32(std::span<std::byte, 4>{payload.data() + 4, 4}, session.height);
    write_be32(std::span<std::byte, 4>{payload.data() + 8, 4}, static_cast<std::uint32_t>(video_codec));
    write_be32(std::span<std::byte, 4>{payload.data() + 12, 4}, static_cast<std::uint32_t>(audio_codec));

    const std::uint8_t flags = session.client_resized ? kWsFlagClientResized : 0U;
    return build_media_envelope(WsMediaType::SessionGeometry, flags, 0ULL, wall_us, payload);
}

} // namespace works::dreamteam::xiascreen::protocol
