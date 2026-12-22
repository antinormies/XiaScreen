#include "studio/studio_audio_mixer.hpp"
#include "studio/studio_broadcast.hpp"
#include "studio/studio_compositor.hpp"
#include "studio/studio_engine.hpp"
#include "studio/studio_protocol.hpp"
#include "xiascreen/protocol/ws_wire.hpp"

#include <asio.hpp>
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

namespace works::dreamteam::xiascreen::studio {
namespace {

[[nodiscard]] bool wait_until(const std::function<bool()>& pred, std::chrono::milliseconds timeout = std::chrono::milliseconds{4000}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return pred();
}

// Finds an available ephemeral TCP port on loopback 127.0.0.1.
[[nodiscard]] std::uint16_t pick_loopback_port() {
    asio::io_context io;
    asio::ip::tcp::acceptor acc(io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    return acc.local_endpoint().port();
}

// Encodes N synthetic H.264 Annex-B frames (keyframe + deltas) using libx264 for isolated loopback testing.
[[nodiscard]] bool make_synthetic_h264_frames(
    int width,
    int height,
    int count,
    std::vector<std::byte>& sps_pps_out,
    std::vector<std::pair<bool, std::vector<std::byte>>>& packets_out) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!enc) return false;

    native::AvCodecContextPtr ctx(avcodec_alloc_context3(enc));
    if (!ctx) return false;
    ctx->width = width;
    ctx->height = height;
    ctx->time_base = AVRational{1, 60};
    ctx->framerate = AVRational{60, 1};
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->gop_size = 30;
    ctx->max_b_frames = 0;
    ctx->bit_rate = 1000000;
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "preset", "ultrafast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
    const int open_ret = avcodec_open2(ctx.get(), enc, &opts);
    av_dict_free(&opts);
    if (open_ret < 0) return false;

    native::AvFramePtr frame(av_frame_alloc());
    native::AvPacketPtr pkt(av_packet_alloc());
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = width;
    frame->height = height;
    if (av_frame_get_buffer(frame.get(), 32) < 0) return false;

    for (int i = 0; i < count; ++i) {
        if (av_frame_make_writable(frame.get()) < 0) return false;
        // Distinct bright color pattern (Y=180, U=90, V=210 -> reddish/orange)
        for (int y = 0; y < height; ++y) {
            std::memset(frame->data[0] + y * frame->linesize[0], 180 + (i % 10), static_cast<std::size_t>(width));
        }
        for (int y = 0; y < height / 2; ++y) {
            std::memset(frame->data[1] + y * frame->linesize[1], 90, static_cast<std::size_t>(width / 2));
            std::memset(frame->data[2] + y * frame->linesize[2], 210, static_cast<std::size_t>(width / 2));
        }
        frame->pts = i;
        if (avcodec_send_frame(ctx.get(), frame.get()) < 0) return false;
        while (avcodec_receive_packet(ctx.get(), pkt.get()) == 0) {
            std::vector<std::byte> bytes(static_cast<std::size_t>(pkt->size));
            std::memcpy(bytes.data(), pkt->data, bytes.size());
            const bool is_key = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
            packets_out.emplace_back(is_key, std::move(bytes));
            av_packet_unref(pkt.get());
        }
    }
    avcodec_send_frame(ctx.get(), nullptr);
    while (avcodec_receive_packet(ctx.get(), pkt.get()) == 0) {
        std::vector<std::byte> bytes(static_cast<std::size_t>(pkt->size));
        std::memcpy(bytes.data(), pkt->data, bytes.size());
        const bool is_key = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
        packets_out.emplace_back(is_key, std::move(bytes));
        av_packet_unref(pkt.get());
    }
    sps_pps_out.clear(); // Annex-B in-band SPS/PPS already embedded on keyframes without GLOBAL_HEADER
    return !packets_out.empty();
}

TEST(StudioProtocolTest, RoundTripsFramesValidatesRtmpsAndRedactsSecrets) {
    // 1. Streaming frame round-trip across 1-byte and 7-byte chunk splits.
    auto f1 = encode_studio_json(StudioFrameType::ControlJson, 7U, R"({"type":"probe_capabilities"})");
    std::vector<std::byte> rgba(16U * 16U * 4U, std::byte{0x7A});
    auto f2 = encode_preview_frame_rgba(8U, 16U, 16U, 33333LL, rgba);
    auto f2b = encode_phone_preview_frame_rgba(10U, 16U, 16U, 44444LL, rgba);
    std::vector<float> pcm(64U, 0.25f);
    auto f3 = encode_monitor_audio_pcm(9U, 21333LL, pcm);

    std::vector<std::byte> wire;
    wire.insert(wire.end(), f1.begin(), f1.end());
    wire.insert(wire.end(), f2.begin(), f2.end());
    wire.insert(wire.end(), f2b.begin(), f2b.end());
    wire.insert(wire.end(), f3.begin(), f3.end());

    StudioFrameDecoder dec;
    std::vector<StudioFrame> out;
    for (std::size_t pos = 0; pos < wire.size(); pos += 7U) {
        const std::size_t n = std::min<std::size_t>(7U, wire.size() - pos);
        auto r = dec.feed(std::span<const std::byte>(wire.data() + pos, n));
        ASSERT_FALSE(r.protocol_error) << r.error;
        for (auto& fr : r.frames) out.push_back(std::move(fr));
    }
    ASSERT_EQ(out.size(), 4U);
    EXPECT_EQ(out[0].type, StudioFrameType::ControlJson);
    EXPECT_EQ(out[0].seq, 7U);
    EXPECT_EQ(out[1].type, StudioFrameType::PreviewFrame);
    EXPECT_EQ(out[1].seq, 8U);
    EXPECT_EQ(out[2].type, StudioFrameType::PhonePreviewFrame);
    EXPECT_EQ(out[2].seq, 10U);
    ASSERT_EQ(out[2].payload.size(), out[1].payload.size());
    EXPECT_TRUE(std::equal(
        out[2].payload.begin() + 16,
        out[2].payload.end(),
        out[1].payload.begin() + 16));
    EXPECT_EQ(out[3].type, StudioFrameType::MonitorAudioPcm);
    EXPECT_EQ(out[3].seq, 9U);

    // Reject bad protocol version.
    std::vector<std::byte> bad_ver(kStudioFrameHeaderBytes, std::byte{0});
    bad_ver[0] = std::byte{99};
    EXPECT_TRUE(dec.feed(bad_ver).protocol_error);

    // 2. Destination validation enforces RTMPS by default and restricts rtmp:// strictly to loopback opt-in.
    ValidatedDestination dest;
    std::string err;
    EXPECT_TRUE(validate_broadcast_destination("rtmps://a.rtmp.youtube.com/live2", "super-secret-key", false, dest, err));
    EXPECT_TRUE(dest.is_tls);
    EXPECT_FALSE(dest.is_loopback);
    EXPECT_EQ(dest.redacted_url, "rtmps://a.rtmp.youtube.com/<redacted>");
    EXPECT_EQ(dest.redacted_url.find("super-secret-key"), std::string::npos);

    EXPECT_FALSE(validate_broadcast_destination("rtmp://a.rtmp.youtube.com/live2", "key123", true, dest, err));
    EXPECT_FALSE(validate_broadcast_destination("rtmp://127.0.0.1:1935/live", "key123", false, dest, err));
    EXPECT_TRUE(validate_broadcast_destination("rtmp://127.0.0.1:1935/live", "key123", true, dest, err));
    EXPECT_FALSE(dest.is_tls);
    EXPECT_TRUE(dest.is_loopback);

    EXPECT_FALSE(validate_broadcast_destination("rtmps://example.com/live", "", false, dest, err));
    EXPECT_FALSE(validate_broadcast_destination("rtmps://example.com/live", "bad key", false, dest, err));
    EXPECT_FALSE(validate_broadcast_destination("http://127.0.0.1/live", "key123", true, dest, err));

    // 3. Redaction & secure_zero wipe secret memory.
    EXPECT_EQ(redact_rtmp_url("rtmps://live.twitch.tv/app/live_secret_token_999"), "rtmps://live.twitch.tv/<redacted>");
    std::string secret = "live_secret_token_999";
    secure_zero(secret);
    EXPECT_TRUE(secret.empty());
}

TEST(StudioCompositorTest, CompositesMultiLayerOrientationAndEnforcesImmediatePrivacySlate) {
    // Portrait phone (1080x2400) inside landscape 1920x1080 box with Contain preserves 9:20 aspect without stretching.
    const auto p_portrait = compute_layer_placement(1080, 2400, 0, 0, 1920, 1080, LayerFit::Contain);
    EXPECT_EQ(p_portrait.dst.h, 1080);
    EXPECT_EQ(p_portrait.dst.w, 486);
    EXPECT_EQ(p_portrait.dst.x, (1920 - 486) / 2);

    // Landscape phone (2400x1080) inside portrait 1080x1920 box with Contain fits width cleanly.
    const auto p_land = compute_layer_placement(2400, 1080, 0, 0, 1080, 1920, LayerFit::Contain);
    EXPECT_EQ(p_land.dst.w, 1080);
    EXPECT_EQ(p_land.dst.h, 486);
    EXPECT_EQ(p_land.dst.y, (1920 - 486) / 2);

    // Multi-layer CPU composition + immediate privacy slate verification.
    StudioCompositor comp(CompositorMode::Cpu);
    comp.configure(320, 180);

    SceneConfig scene;
    scene.background = {.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 0, .opacity = 1.0f, .fit = LayerFit::Cover};
    scene.phone = {.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 10, .opacity = 1.0f, .fit = LayerFit::Stretch};
    scene.camera = {.visible = true, .x = 0.5f, .y = 0.5f, .w = 0.5f, .h = 0.5f, .z_index = 20, .opacity = 1.0f, .fit = LayerFit::Stretch};
    scene.phone_offline_slate = true;
    comp.set_scene(scene);

    // Feed bright YUV420P phone frame (bright red/orange) and solid green camera overlay in bottom-right quadrant.
    native::AvFramePtr phone_yuv(av_frame_alloc());
    phone_yuv->format = AV_PIX_FMT_YUV420P;
    phone_yuv->width = 160;
    phone_yuv->height = 90;
    ASSERT_EQ(av_frame_get_buffer(phone_yuv.get(), 32), 0);
    for (int y = 0; y < 90; ++y) std::memset(phone_yuv->data[0] + y * phone_yuv->linesize[0], 120, 160);
    for (int y = 0; y < 45; ++y) {
        std::memset(phone_yuv->data[1] + y * phone_yuv->linesize[1], 60, 80);
        std::memset(phone_yuv->data[2] + y * phone_yuv->linesize[2], 235, 80);
    }
    comp.update_phone_frame(phone_yuv.get());

    std::vector<std::byte> green_cam(64U * 64U * 4U);
    for (std::size_t i = 0; i < 64U * 64U; ++i) {
        green_cam[i * 4U + 0U] = std::byte{10};
        green_cam[i * 4U + 1U] = std::byte{230};
        green_cam[i * 4U + 2U] = std::byte{20};
        green_cam[i * 4U + 3U] = std::byte{255};
    }
    comp.update_overlay_layer(1U, 64, 64, false, green_cam);

    ComposedFrame live_out;
    std::vector<std::byte> preview;
    ASSERT_TRUE(comp.compose(16667LL, /*phone_online=*/true, /*produce_yuv420p=*/true, live_out, 160, 90, &preview));
    ASSERT_TRUE(live_out.yuv420p != nullptr);
    EXPECT_EQ(preview.size(), 160U * 90U * 4U);

    // Top-left (20, 20) shows reddish phone frame (R >> B).
    const auto* px = reinterpret_cast<const std::uint8_t*>(live_out.rgba.data());
    const std::size_t tl = (20U * 320U + 20U) * 4U;
    EXPECT_GT(px[tl + 0U], 180U);
    EXPECT_LT(px[tl + 2U], 80U);

    // Bottom-right (260, 140) shows green camera overlay above phone layer (G >> R).
    const std::size_t br = (140U * 320U + 260U) * 4U;
    EXPECT_GT(px[br + 1U], 200U);
    EXPECT_LT(px[br + 0U], 40U);

    // Phone disconnect/offline -> immediate privacy slate replaces red phone pixels!
    comp.clear_phone_frame();
    ComposedFrame offline_out;
    ASSERT_TRUE(comp.compose(33333LL, /*phone_online=*/false, false, offline_out));
    const auto* opx = reinterpret_cast<const std::uint8_t*>(offline_out.rgba.data());
    EXPECT_EQ(opx[tl + 0U], 19U);
    EXPECT_EQ(opx[tl + 1U], 25U);
    EXPECT_EQ(opx[tl + 2U], 38U);
    // Camera overlay remains active even when phone is offline.
    EXPECT_GT(opx[br + 1U], 200U);
}

TEST(StudioAudioMixerTest, IndependentClockMixesProgramAndMonitorSeparatelyAndCapsBuffer) {
    StudioAudioMixer mixer;
    MixerConfig cfg;
    cfg.phone = {.gain = 0.5f, .muted = false, .monitor = true};
    cfg.mic = {.gain = 0.5f, .muted = false, .monitor = false}; // Mic goes to broadcast program, NOT monitor!
    cfg.tts = {.gain = 0.5f, .muted = false, .monitor = true};
    mixer.set_config(cfg);

    // Push 1024 stereo frames to phone (0.4), 1024 stereo frames to mic (0.4), 512 mono 24 kHz frames to TTS (0.2).
    std::vector<float> phone_pcm(1024U * 2U, 0.4f);
    std::vector<float> mic_pcm(1024U * 2U, 0.4f);
    std::vector<float> tts_24k_mono(512U, 0.2f);
    mixer.push_pcm(StudioAudioMixer::Source::Phone, phone_pcm, 2, 48000);
    mixer.push_pcm(StudioAudioMixer::Source::Mic, mic_pcm, 2, 48000);
    mixer.push_pcm(StudioAudioMixer::Source::Tts, tts_24k_mono, 1, 24000);

    std::vector<float> prog;
    std::vector<float> mon;
    const std::int64_t pts0 = mixer.mix_frame(prog, mon, 1024U);
    const std::int64_t pts1 = mixer.mix_frame(prog, mon, 1024U);
    EXPECT_EQ(pts0, 0LL);
    EXPECT_EQ(pts1, 21333LL);

    // Push fresh frame and inspect exact program vs monitor separation.
    mixer.push_pcm(StudioAudioMixer::Source::Phone, phone_pcm, 2, 48000);
    mixer.push_pcm(StudioAudioMixer::Source::Mic, mic_pcm, 2, 48000);
    (void)mixer.mix_frame(prog, mon, 1024U);
    // Program = 0.4*0.5 + 0.4*0.5 = 0.4; Monitor = 0.4*0.5 (mic monitor=false) = 0.2.
    EXPECT_NEAR(prog[10], 0.4f, 0.01f);
    EXPECT_NEAR(mon[10], 0.2f, 0.01f);

    // Pushing 2 seconds of audio caps strictly at ~250 ms without unbounded growth.
    std::vector<float> huge(48000U * 2U * 2U, 0.1f);
    mixer.push_pcm(StudioAudioMixer::Source::Phone, huge, 2, 48000);
    int non_silent_chunks = 0;
    for (int i = 0; i < 30; ++i) {
        (void)mixer.mix_frame(prog, mon, 1024U);
        if (std::fabs(prog[0]) > 0.01f) ++non_silent_chunks;
    }
    EXPECT_LE(non_silent_chunks, 13); // <= 12,000 / 1024 + 1 chunks (~250 ms)
}

TEST(StudioPipelineTest, EndToEndSyntheticPhoneDecodeComposeAndLocalLoopbackRtmpBroadcast) {
    const auto caps = probe_studio_capabilities();
    ASSERT_FALSE(caps.video_encoders.empty()) << "Expected at least libx264 H.264 encoder on host";
    ASSERT_FALSE(caps.audio_encoder.empty()) << "Expected AAC encoder on host";
    ASSERT_TRUE(caps.flv_muxer_supported);
    ASSERT_TRUE(caps.rtmps_supported);
    ASSERT_TRUE(caps.rtmp_supported);

    // 1. Start an isolated local loopback RTMP test listener (127.0.0.1, ephemeral port).
    const std::uint16_t rtmp_port = pick_loopback_port();
    const std::string listen_url = "rtmp://127.0.0.1:" + std::to_string(rtmp_port) + "/live/localtestkey";

    std::atomic<bool> listener_ready{false};
    std::atomic<bool> listener_stop{false};
    std::atomic<int> received_video_pkts{0};
    std::atomic<int> received_audio_pkts{0};
    std::atomic<bool> saw_h264_stream{false};
    std::atomic<bool> saw_aac_stream{false};
    std::atomic<bool> dts_monotonic{true};
    std::atomic<std::int64_t> first_video_dts_ms{-1};
    std::atomic<std::int64_t> first_audio_dts_ms{-1};
    std::atomic<std::int64_t> last_video_dts_ms{-1};
    std::atomic<std::int64_t> last_audio_dts_ms{-1};

    std::thread rtmp_listener([&]() {
        AVFormatContext* in_ctx = avformat_alloc_context();
        if (!in_ctx) return;
        struct InterruptState {
            std::atomic<bool>* stop;
            std::chrono::steady_clock::time_point deadline;
        } ist{&listener_stop, std::chrono::steady_clock::now() + std::chrono::seconds{8}};
        in_ctx->interrupt_callback.opaque = &ist;
        in_ctx->interrupt_callback.callback = [](void* p) -> int {
            auto* s = static_cast<InterruptState*>(p);
            return (s->stop->load() || std::chrono::steady_clock::now() >= s->deadline) ? 1 : 0;
        };

        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "listen", "1", 0);
        av_dict_set(&opts, "rtmp_listen", "1", 0);
        av_dict_set(&opts, "timeout", "6", 0);
        listener_ready.store(true, std::memory_order_release);

        if (avformat_open_input(&in_ctx, listen_url.c_str(), nullptr, &opts) == 0) {
            av_dict_free(&opts);
            in_ctx->probesize = 65536;
            in_ctx->max_analyze_duration = 500000;
            if (avformat_find_stream_info(in_ctx, nullptr) >= 0) {
                int v_idx = -1;
                int a_idx = -1;
                for (unsigned int i = 0; i < in_ctx->nb_streams; ++i) {
                    const auto cid = in_ctx->streams[i]->codecpar->codec_id;
                    if (cid == AV_CODEC_ID_H264) {
                        saw_h264_stream.store(true);
                        v_idx = static_cast<int>(i);
                    } else if (cid == AV_CODEC_ID_AAC) {
                        saw_aac_stream.store(true);
                        a_idx = static_cast<int>(i);
                    }
                }
                std::int64_t last_v_dts = AV_NOPTS_VALUE;
                std::int64_t last_a_dts = AV_NOPTS_VALUE;
                native::AvPacketPtr pkt(av_packet_alloc());
                while (!listener_stop.load() &&
                       av_read_frame(in_ctx, pkt.get()) == 0) {
                    if (pkt->stream_index == v_idx) {
                        if (last_v_dts != AV_NOPTS_VALUE && pkt->dts < last_v_dts) {
                            dts_monotonic.store(false);
                        }
                        if (pkt->dts != AV_NOPTS_VALUE) {
                            const auto dts_ms = av_rescale_q(pkt->dts, in_ctx->streams[v_idx]->time_base, AVRational{1, 1000});
                            if (first_video_dts_ms.load() < 0) first_video_dts_ms.store(dts_ms);
                            last_video_dts_ms.store(dts_ms);
                        }
                        last_v_dts = pkt->dts;
                        received_video_pkts.fetch_add(1);
                    } else if (pkt->stream_index == a_idx) {
                        if (last_a_dts != AV_NOPTS_VALUE && pkt->dts < last_a_dts) {
                            dts_monotonic.store(false);
                        }
                        if (pkt->dts != AV_NOPTS_VALUE) {
                            const auto dts_ms = av_rescale_q(pkt->dts, in_ctx->streams[a_idx]->time_base, AVRational{1, 1000});
                            if (first_audio_dts_ms.load() < 0) first_audio_dts_ms.store(dts_ms);
                            last_audio_dts_ms.store(dts_ms);
                        }
                        last_a_dts = pkt->dts;
                        received_audio_pkts.fetch_add(1);
                    }
                    av_packet_unref(pkt.get());
                }
            }
            avformat_close_input(&in_ctx);
        } else {
            av_dict_free(&opts);
            avformat_free_context(in_ctx);
        }
    });

    struct ThreadCleanup {
        std::atomic<bool>& stop;
        std::thread& t;
        ~ThreadCleanup() {
            stop.store(true);
            if (t.joinable()) t.join();
        }
    } listener_guard{listener_stop, rtmp_listener};

    ASSERT_TRUE(wait_until([&]() { return listener_ready.load(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds{100});

    // 2. Start StudioEngine in CPU mode, feed synthetic compressed H.264 phone envelopes + camera overlay + mic PCM.
    std::mutex out_mutex;
    std::atomic<int> preview_count{0};
    std::atomic<int> layer_ack_count{0};
    std::atomic<bool> leaked_secret{false};
    std::atomic<bool> broadcast_went_live{false};
    StudioFrameDecoder out_dec;

    StudioEngine engine(
        StudioEngineOptions{
            .compositor_mode = CompositorMode::Cpu,
            .hwdec_pref = native::HwDecPreference::Software,
        },
        [&](std::vector<std::byte> raw) {
            std::lock_guard<std::mutex> lock(out_mutex);
            auto decoded = out_dec.feed(raw);
            for (const auto& f : decoded.frames) {
                if (f.type == StudioFrameType::PreviewFrame) {
                    preview_count.fetch_add(1);
                } else if (f.type == StudioFrameType::StatusJson) {
                    const std::string text(reinterpret_cast<const char*>(f.payload.data()), f.payload.size());
                    if (text.find("localtestkey") != std::string::npos) {
                        leaked_secret.store(true);
                    }
                    if (text.find(R"("type":"layer_ack")") != std::string::npos) {
                        layer_ack_count.fetch_add(1);
                    }
                    if (text.find(R"("state":"live")") != std::string::npos) {
                        broadcast_went_live.store(true);
                    }
                }
            }
        });
    engine.start();

    auto send_json = [&](std::string_view j) {
        StudioFrame f;
        f.type = StudioFrameType::ControlJson;
        f.payload.assign(
            reinterpret_cast<const std::byte*>(j.data()),
            reinterpret_cast<const std::byte*>(j.data()) + j.size());
        engine.handle_input_frame(f);
    };

    // Configure lightweight 640x360 @ 30fps for fast CI execution while verifying full encode+mux+preview flow.
    send_json(R"({"type":"configure_program","width":640,"height":360,"fps":30,"previewWidth":320,"previewHeight":180,"previewFps":15,"videoBitrateKbps":1500})");

    // Feed synthetic H.264 phone stream envelopes.
    std::vector<std::byte> sps;
    std::vector<std::pair<bool, std::vector<std::byte>>> h264_pkts;
    ASSERT_TRUE(make_synthetic_h264_frames(320, 180, 8, sps, h264_pkts));

    protocol::SessionMeta meta{.width = 320, .height = 180, .client_resized = false};
    auto geom = protocol::build_session_geometry_envelope(meta, protocol::CodecId::H264, protocol::CodecId::Disabled, 1000ULL);
    {
        StudioFrame gf{.type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = 1, .payload = std::move(geom)};
        engine.handle_input_frame(gf);
    }
    for (std::size_t i = 0; i < h264_pkts.size(); ++i) {
        const std::uint8_t flags = h264_pkts[i].first ? protocol::kWsFlagKeyFrame : 0U;
        auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Video, flags, static_cast<std::uint64_t>(i * 16667ULL), 2000ULL, h264_pkts[i].second);
        StudioFrame vf{.type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = static_cast<std::uint32_t>(i + 2), .payload = std::move(env)};
        engine.handle_input_frame(vf);
    }

    // Feed one camera RGBA overlay frame and verify layer_ack.
    {
        std::vector<std::byte> ov(8U + 32U * 32U * 4U, std::byte{0xCC});
        ov[0] = std::byte{1}; // Camera
        ov[1] = std::byte{0}; // RGBA
        ov[2] = std::byte{0}; ov[3] = std::byte{32};
        ov[4] = std::byte{0}; ov[5] = std::byte{32};
        ov[6] = std::byte{0}; ov[7] = std::byte{0};
        StudioFrame of{.type = StudioFrameType::OverlayLayerRgba, .flags = 0, .seq = 42, .payload = std::move(ov)};
        engine.handle_input_frame(of);
    }

    EXPECT_TRUE(wait_until([&]() { return layer_ack_count.load() >= 1 && preview_count.load() >= 1; }));

    // 3. Start loopback RTMP broadcast and verify local RTMP listener receives H.264 + AAC with monotonic DTS!
    send_json(
        R"({"type":"start_broadcast","url":"rtmp://127.0.0.1:)" + std::to_string(rtmp_port) +
        R"(/live","streamKey":"localtestkey","allowLoopbackRtmp":true,"videoBitrateKbps":1500,"audioBitrateKbps":128})");

    ASSERT_TRUE(wait_until([&]() { return broadcast_went_live.load(); }, std::chrono::milliseconds{4000}));
    ASSERT_TRUE(wait_until(
        [&]() { return received_video_pkts.load() >= 10 && received_audio_pkts.load() >= 5; },
        std::chrono::milliseconds{5000}));

    EXPECT_TRUE(saw_h264_stream.load());
    EXPECT_TRUE(saw_aac_stream.load());
    EXPECT_TRUE(dts_monotonic.load());
    EXPECT_FALSE(leaked_secret.load());
    // Verify timestamps start near 0 (never poisoned by steady_clock uptime during Connecting) and A/V sync stays tight.
    EXPECT_GE(first_video_dts_ms.load(), 0);
    EXPECT_LT(first_video_dts_ms.load(), 1000);
    EXPECT_GE(first_audio_dts_ms.load(), 0);
    EXPECT_LT(first_audio_dts_ms.load(), 1000);
    EXPECT_LT(std::llabs(last_video_dts_ms.load() - last_audio_dts_ms.load()), 500);

    // 4. Phone disconnect triggers immediate offline state, and stop_broadcast stops cleanly & promptly.
    send_json(R"({"type":"phone_state","state":"disconnected","transport":"wifi"})");
    EXPECT_NE(engine.build_stats_json().find(R"("phoneOnline":false)"), std::string::npos);

    const auto stop_t0 = std::chrono::steady_clock::now();
    send_json(R"({"type":"stop_broadcast"})");
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stop_t0).count();
    EXPECT_LT(stop_ms, 2000);
    EXPECT_EQ(engine.broadcast_stats().state, BroadcastState::Idle);

    listener_stop.store(true);
    engine.stop();
}

TEST(StudioPipelineTest, Synthetic1080p60CompositorAndBroadcastTarget) {
    const auto caps = probe_studio_capabilities();
    ASSERT_FALSE(caps.video_encoders.empty());
    ASSERT_TRUE(caps.flv_muxer_supported);
    ASSERT_TRUE(caps.rtmp_supported);

    // Verify 1920x1080 composition cleanly with multi-layer phone + PiP camera + PiP avatar overlays.
    StudioCompositor comp(CompositorMode::Cpu);
    comp.configure(1920, 1080);
    SceneConfig scene{};
    comp.set_scene(scene);

    native::AvFramePtr phone_frame(av_frame_alloc());
    ASSERT_NE(phone_frame, nullptr);
    phone_frame->format = AV_PIX_FMT_YUV420P;
    phone_frame->width = 1920;
    phone_frame->height = 1080;
    ASSERT_EQ(av_frame_get_buffer(phone_frame.get(), 32), 0);
    std::memset(phone_frame->data[0], 180, static_cast<std::size_t>(phone_frame->linesize[0]) * 1080U);
    std::memset(phone_frame->data[1], 100, static_cast<std::size_t>(phone_frame->linesize[1]) * 540U);
    std::memset(phone_frame->data[2], 150, static_cast<std::size_t>(phone_frame->linesize[2]) * 540U);

    comp.update_phone_frame(phone_frame.get());
    std::vector<std::byte> pip_rgba(320U * 180U * 4U, std::byte{200});
    comp.update_overlay_layer(static_cast<std::uint8_t>(OverlayLayerId::Camera), 320, 180, false, pip_rgba);
    std::vector<std::byte> av_rgba(240U * 240U * 4U, std::byte{160});
    comp.update_overlay_layer(static_cast<std::uint8_t>(OverlayLayerId::Avatar), 240, 240, false, av_rgba);

    // Confirm 1080p60 broadcaster opens, encodes, and streams real H.264+AAC packets over loopback RTMP cleanly.
    const std::uint16_t rtmp_port = pick_loopback_port();
    const std::string listen_url = "rtmp://127.0.0.1:" + std::to_string(rtmp_port) + "/live/target1080p60key";

    std::atomic<bool> listener_ready{false};
    std::atomic<bool> listener_stop{false};
    std::atomic<int> video_pkts{0};
    std::atomic<int> audio_pkts{0};
    std::atomic<int> stream_w{0};
    std::atomic<int> stream_h{0};

    std::thread rtmp_listener([&]() {
        AVFormatContext* in_ctx = avformat_alloc_context();
        if (!in_ctx) return;
        struct InterruptState {
            std::atomic<bool>* stop;
            std::chrono::steady_clock::time_point deadline;
        } ist{&listener_stop, std::chrono::steady_clock::now() + std::chrono::seconds{8}};
        in_ctx->interrupt_callback.opaque = &ist;
        in_ctx->interrupt_callback.callback = [](void* p) -> int {
            auto* s = static_cast<InterruptState*>(p);
            return (s->stop->load() || std::chrono::steady_clock::now() >= s->deadline) ? 1 : 0;
        };

        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "listen", "1", 0);
        av_dict_set(&opts, "rtmp_listen", "1", 0);
        av_dict_set(&opts, "timeout", "6", 0);
        listener_ready.store(true, std::memory_order_release);

        if (avformat_open_input(&in_ctx, listen_url.c_str(), nullptr, &opts) == 0) {
            av_dict_free(&opts);
            in_ctx->probesize = 65536;
            in_ctx->max_analyze_duration = 500000;
            if (avformat_find_stream_info(in_ctx, nullptr) >= 0) {
                int v_idx = -1;
                int a_idx = -1;
                for (unsigned int i = 0; i < in_ctx->nb_streams; ++i) {
                    if (in_ctx->streams[i]->codecpar->codec_id == AV_CODEC_ID_H264) {
                        v_idx = static_cast<int>(i);
                        stream_w.store(in_ctx->streams[i]->codecpar->width);
                        stream_h.store(in_ctx->streams[i]->codecpar->height);
                    } else if (in_ctx->streams[i]->codecpar->codec_id == AV_CODEC_ID_AAC) {
                        a_idx = static_cast<int>(i);
                    }
                }
                native::AvPacketPtr pkt(av_packet_alloc());
                while (!listener_stop.load() &&
                       av_read_frame(in_ctx, pkt.get()) == 0) {
                    if (pkt->stream_index == v_idx) video_pkts.fetch_add(1);
                    else if (pkt->stream_index == a_idx) audio_pkts.fetch_add(1);
                    av_packet_unref(pkt.get());
                }
            }
            avformat_close_input(&in_ctx);
        } else {
            av_dict_free(&opts);
            avformat_free_context(in_ctx);
        }
    });

    struct Guard {
        std::atomic<bool>& stop;
        std::thread& t;
        ~Guard() {
            stop.store(true);
            if (t.joinable()) t.join();
        }
    } guard{listener_stop, rtmp_listener};

    ASSERT_TRUE(wait_until([&]() { return listener_ready.load(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds{100});

    StudioBroadcaster bc([](BroadcastState, std::string_view) {});
    BroadcastConfig bcfg;
    bcfg.base_url = "rtmp://127.0.0.1:" + std::to_string(rtmp_port) + "/live";
    bcfg.stream_key = "target1080p60key";
    bcfg.allow_loopback_rtmp = true;
    bcfg.width = 1920;
    bcfg.height = 1080;
    bcfg.fps = 60;
    bcfg.video_bitrate_kbps = 6000;
    bcfg.audio_bitrate_kbps = 160;
    bcfg.keyframe_interval_sec = 2;
    std::string err;
    ASSERT_TRUE(bc.start(bcfg, err)) << err;
    ASSERT_TRUE(wait_until([&]() { return bc.stats().state == BroadcastState::Live; }, std::chrono::milliseconds{4000}));

    std::vector<float> audio_chunk(1024U * 2U, 0.05f);
    const auto stream_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    int v_idx_frame = 0;
    int a_idx_frame = 0;
    while (std::chrono::steady_clock::now() < stream_deadline &&
           (video_pkts.load() < 12 || audio_pkts.load() < 6)) {
        ComposedFrame composed;
        const std::int64_t v_pts_us = static_cast<std::int64_t>(v_idx_frame) * 16667LL;
        ASSERT_TRUE(comp.compose(v_pts_us, true, true, composed));
        ASSERT_NE(composed.yuv420p, nullptr);
        bc.push_video_yuv420p(std::move(composed.yuv420p), v_pts_us);
        ++v_idx_frame;
        if (v_idx_frame % 2 == 1) {
            bc.push_audio_pcm_48k_stereo(audio_chunk, static_cast<std::int64_t>(a_idx_frame) * 21333LL);
            ++a_idx_frame;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{12});
    }

    EXPECT_GE(video_pkts.load(), 12);
    EXPECT_GE(audio_pkts.load(), 6);
    EXPECT_EQ(stream_w.load(), 1920);
    EXPECT_EQ(stream_h.load(), 1080);

    bc.stop();
    EXPECT_EQ(bc.stats().state, BroadcastState::Idle);
    listener_stop.store(true);
}

TEST(StudioPipelineTest, RtmpsVerifiesServerCertAndHostnameAndRedactsFfmpegLogs) {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    const auto caps = probe_studio_capabilities();
    ASSERT_TRUE(caps.rtmps_supported);

    // Generate an ephemeral self-signed EC P-256 cert with mismatched CN ("wrong.example.test").
    EVP_PKEY* raw_pkey = EVP_EC_gen("prime256v1");
    ASSERT_NE(raw_pkey, nullptr);
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(raw_pkey, &EVP_PKEY_free);

    X509* raw_cert = X509_new();
    ASSERT_NE(raw_cert, nullptr);
    std::unique_ptr<X509, decltype(&X509_free)> cert(raw_cert, &X509_free);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
    X509_gmtime_adj(X509_get_notBefore(cert.get()), -60);
    X509_gmtime_adj(X509_get_notAfter(cert.get()), 3600);
    X509_set_pubkey(cert.get(), pkey.get());
    X509_NAME* raw_name = X509_NAME_new();
    ASSERT_NE(raw_name, nullptr);
    std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)> name(raw_name, &X509_NAME_free);
    ASSERT_EQ(
        X509_NAME_add_entry_by_txt(
            name.get(), "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("wrong.example.test"), -1, -1, 0),
        1);
    ASSERT_EQ(X509_set_subject_name(cert.get(), name.get()), 1);
    ASSERT_EQ(X509_set_issuer_name(cert.get(), name.get()), 1);
    ASSERT_GT(X509_sign(cert.get(), pkey.get(), EVP_sha256()), 0);

    // Write cert PEM to a temporary file under system temp for CA-trust hostname-mismatch check.
    const auto ca_path =
        std::filesystem::temp_directory_path() /
        ("xiascreen_test_ca_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pem");
    {
        FILE* f = std::fopen(ca_path.string().c_str(), "wb");
        ASSERT_NE(f, nullptr);
        ASSERT_EQ(PEM_write_X509(f, cert.get()), 1);
        std::fclose(f);
    }
    struct FileCleanup {
        std::filesystem::path p;
        ~FileCleanup() {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    } ca_cleanup{ca_path};

    SSL_CTX* raw_sctx = SSL_CTX_new(TLS_server_method());
    ASSERT_NE(raw_sctx, nullptr);
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> sctx(raw_sctx, &SSL_CTX_free);
    ASSERT_EQ(SSL_CTX_use_certificate(sctx.get(), cert.get()), 1);
    ASSERT_EQ(SSL_CTX_use_PrivateKey(sctx.get(), pkey.get()), 1);

    // Start a real loopback TLS server accepting 2 handshakes (untrusted cert, then trusted CA + wrong hostname).
    asio::io_context io;
    asio::ip::tcp::acceptor acc(io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t tls_port = acc.local_endpoint().port();
    std::atomic<bool> stop_srv{false};
    std::thread srv_thread([&]() {
        for (int attempt = 0; attempt < 2 && !stop_srv.load(); ++attempt) {
            asio::error_code ec;
            asio::ip::tcp::socket sock(io);
            acc.accept(sock, ec);
            if (ec) break;
            SSL* ssl = SSL_new(sctx.get());
            if (!ssl) continue;
            SSL_set_fd(ssl, static_cast<int>(sock.native_handle()));
            (void)SSL_accept(ssl);
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
    });
    struct SrvGuard {
        std::atomic<bool>& stop;
        asio::ip::tcp::acceptor& acc;
        std::thread& t;
        ~SrvGuard() {
            stop.store(true);
            asio::error_code ec;
            acc.close(ec);
            if (t.joinable()) t.join();
        }
    } srv_guard{stop_srv, acc, srv_thread};

    const std::string secret_key = "SUPER_SECRET_RTMPS_KEY_4242";
    std::atomic<bool> leaked_in_ffmpeg_log{false};
    std::atomic<bool> leaked_in_events{false};
    set_ffmpeg_log_observer_for_test([&](std::string_view line) {
        if (line.find(secret_key) != std::string_view::npos) {
            leaked_in_ffmpeg_log.store(true);
        }
    });
    struct ObsCleanup {
        ~ObsCleanup() { set_ffmpeg_log_observer_for_test({}); }
    } obs_cleanup;

    auto run_attempt = [&](const std::string& ca_file) {
        std::atomic<bool> failed{false};
        StudioBroadcaster bc([&](BroadcastState st, std::string_view msg) {
            if (msg.find(secret_key) != std::string_view::npos) {
                leaked_in_events.store(true);
            }
            if (st == BroadcastState::Error) {
                failed.store(true);
            }
        });
        BroadcastConfig cfg;
        cfg.base_url = "rtmps://127.0.0.1:" + std::to_string(tls_port) + "/live";
        cfg.stream_key = secret_key;
        cfg.allow_loopback_rtmp = false;
        cfg.width = 640;
        cfg.height = 360;
        cfg.fps = 30;
        cfg.video_bitrate_kbps = 1200;
        cfg.audio_bitrate_kbps = 128;
        cfg.keyframe_interval_sec = 2;
        cfg.io_timeout_ms = 3000;
        cfg.ca_file = ca_file;
        std::string err;
        EXPECT_TRUE(bc.start(std::move(cfg), err)) << err;
        EXPECT_TRUE(wait_until([&]() { return failed.load(); }, std::chrono::milliseconds{4000}));
        EXPECT_EQ(bc.stats().last_error.find(secret_key), std::string::npos);
        bc.stop();
    };

    // Case 1: Untrusted self-signed server certificate must be rejected.
    run_attempt("");
    // Case 2: Trusted CA certificate with mismatched hostname ("wrong.example.test" != "127.0.0.1") must be rejected.
    run_attempt(ca_path.string());

    EXPECT_FALSE(leaked_in_ffmpeg_log.load());
    EXPECT_FALSE(leaked_in_events.load());
}

TEST(StudioPipelineTest, PhoneStaleCutoffClearsPrivateFrameAndStaticRepeatFramesStayLive) {
    std::mutex out_mutex;
    std::atomic<int> keyframe_requests{0};
    std::atomic<bool> saw_phone_online_true{false};
    std::atomic<bool> saw_phone_stale_false{false};
    std::vector<std::byte> latest_preview_rgba;
    int latest_preview_w = 0;
    int latest_preview_h = 0;
    std::atomic<std::uint32_t> latest_preview_seq{0};
    StudioFrameDecoder out_dec;

    StudioEngine engine(
        StudioEngineOptions{
            .compositor_mode = CompositorMode::Cpu,
            .hwdec_pref = native::HwDecPreference::Software,
        },
        [&](std::vector<std::byte> raw) {
            std::lock_guard<std::mutex> lock(out_mutex);
            auto decoded = out_dec.feed(raw);
            for (const auto& f : decoded.frames) {
                if (f.type == StudioFrameType::PreviewFrame && f.payload.size() > 16U) {
                    latest_preview_w =
                        (static_cast<int>(std::to_integer<std::uint8_t>(f.payload[2])) << 8) |
                        static_cast<int>(std::to_integer<std::uint8_t>(f.payload[3]));
                    latest_preview_h =
                        (static_cast<int>(std::to_integer<std::uint8_t>(f.payload[4])) << 8) |
                        static_cast<int>(std::to_integer<std::uint8_t>(f.payload[5]));
                    latest_preview_rgba.assign(f.payload.begin() + 16, f.payload.end());
                    latest_preview_seq.store(f.seq, std::memory_order_release);
                } else if (f.type == StudioFrameType::StatusJson) {
                    const std::string text(reinterpret_cast<const char*>(f.payload.data()), f.payload.size());
                    if (text.find(R"("type":"request_phone_keyframe")") != std::string::npos) {
                        keyframe_requests.fetch_add(1);
                    }
                    if (text.find(R"("phoneOnline":true)") != std::string::npos) {
                        saw_phone_online_true.store(true);
                    }
                    if (text.find(R"("phoneOnline":false)") != std::string::npos &&
                        text.find(R"("phoneState":"stale")") != std::string::npos) {
                        saw_phone_stale_false.store(true);
                    }
                }
            }
        });
    engine.start();

    auto send_json = [&](std::string_view j) {
        StudioFrame f;
        f.type = StudioFrameType::ControlJson;
        f.payload.assign(
            reinterpret_cast<const std::byte*>(j.data()),
            reinterpret_cast<const std::byte*>(j.data()) + j.size());
        engine.handle_input_frame(f);
    };
    auto ack_preview = [&]() {
        const auto seq = latest_preview_seq.load(std::memory_order_acquire);
        if (seq > 0U) {
            send_json(R"({"type":"preview_ack","seq":)" + std::to_string(seq) + "}");
        }
    };

    // Short 700 ms stale timeout so test executes fast and deterministically.
    send_json(R"({"type":"configure_program","width":320,"height":180,"fps":30,"previewWidth":160,"previewHeight":90,"previewFps":20,"phoneStaleTimeoutMs":700})");

    std::vector<std::byte> sps;
    std::vector<std::pair<bool, std::vector<std::byte>>> h264_pkts;
    ASSERT_TRUE(make_synthetic_h264_frames(320, 180, 6, sps, h264_pkts));
    ASSERT_GE(h264_pkts.size(), 2U);
    ASSERT_TRUE(h264_pkts[0].first); // IDR keyframe

    protocol::SessionMeta meta{.width = 320, .height = 180, .client_resized = false};
    auto geom = protocol::build_session_geometry_envelope(meta, protocol::CodecId::H264, protocol::CodecId::Disabled, 1000ULL);
    engine.handle_input_frame(StudioFrame{.type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = 1, .payload = std::move(geom)});

    auto push_pkt = [&](std::size_t idx, std::uint64_t pts_us) {
        const std::uint8_t flags = h264_pkts[idx].first ? protocol::kWsFlagKeyFrame : 0U;
        auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Video, flags, pts_us, 2000ULL, h264_pkts[idx].second);
        engine.handle_input_frame(StudioFrame{.type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = 2, .payload = std::move(env)});
    };

    // 1. Feed initial IDR + delta -> phoneOnline becomes true and center preview pixel is bright (reddish/orange).
    push_pkt(0, 0);
    push_pkt(1, 33333);
    ASSERT_TRUE(wait_until([&]() {
        ack_preview();
        return saw_phone_online_true.load() && latest_preview_seq.load() > 0U;
    }));

    // 2. Simulate healthy static screen emitting repeat IDR frames every 200 ms for 900 ms (> 700 ms timeout).
    for (int i = 0; i < 4; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
        push_pkt(0, static_cast<std::uint64_t>(i + 2) * 200000ULL);
        ack_preview();
        EXPECT_NE(engine.build_stats_json().find(R"("phoneOnline":true)"), std::string::npos);
    }

    auto sample_center_r = [&]() -> int {
        std::lock_guard<std::mutex> lock(out_mutex);
        if (latest_preview_w <= 0 || latest_preview_h <= 0 || latest_preview_rgba.empty()) return -1;
        const std::size_t off =
            (static_cast<std::size_t>(latest_preview_h / 2) * static_cast<std::size_t>(latest_preview_w) +
             static_cast<std::size_t>(latest_preview_w / 2)) * 4U;
        return static_cast<int>(std::to_integer<std::uint8_t>(latest_preview_rgba[off]));
    };
    EXPECT_GT(sample_center_r(), 150) << "Expected bright synthetic phone pixels while live";

    // 3. Stop all phone input without sending explicit disconnect -> must request keyframe then clear to privacy slate!
    ASSERT_TRUE(wait_until([&]() {
        ack_preview();
        return saw_phone_stale_false.load();
    }, std::chrono::milliseconds{2500}));
    EXPECT_GE(keyframe_requests.load(), 1);

    // Wait for a fresh preview frame emitted AFTER stale cutoff and verify old bright phone frame is GONE (dark slate #131926).
    const std::uint32_t seq_at_stale = latest_preview_seq.load();
    ASSERT_TRUE(wait_until([&]() {
        ack_preview();
        return latest_preview_seq.load() > seq_at_stale + 1U;
    }, std::chrono::milliseconds{1500}));
    EXPECT_LT(sample_center_r(), 40) << "Old private phone frame must be cleared to dark slate after stale cutoff";

    // 4. Stray dependent delta (non-IDR) while stale must NOT resurrect phoneOnline or flash old frame.
    push_pkt(1, 900000ULL);
    EXPECT_NE(engine.build_stats_json().find(R"("phoneOnline":false)"), std::string::npos);

    // 5. Fresh IDR recovers cleanly back to phoneOnline == true.
    push_pkt(0, 950000ULL);
    EXPECT_NE(engine.build_stats_json().find(R"("phoneOnline":true)"), std::string::npos);

    engine.stop();
}

TEST(StudioPipelineTest, MainThreadGpuCompositorStaysOnGpuWhenAvailableAndRendersCleanly) {
    // Runs on the GTest main thread so SDL3 GPU init, render, readback, and teardown all share one owning thread.
    StudioCompositor comp(CompositorMode::Auto);
    comp.configure(320, 180);
    comp.init_render_thread();
    const std::string initial_backend = comp.active_backend();

    SceneConfig sc{};
    sc.phone = {.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 10, .opacity = 1.0f, .fit = LayerFit::Stretch};
    sc.phone_offline_slate = true;
    comp.set_scene(sc);

    native::AvFramePtr phone_frame(av_frame_alloc());
    ASSERT_NE(phone_frame, nullptr);
    phone_frame->format = AV_PIX_FMT_YUV420P;
    phone_frame->width = 320;
    phone_frame->height = 180;
    ASSERT_EQ(av_frame_get_buffer(phone_frame.get(), 32), 0);
    std::memset(phone_frame->data[0], 220, static_cast<std::size_t>(phone_frame->linesize[0]) * 180U);
    std::memset(phone_frame->data[1], 128, static_cast<std::size_t>(phone_frame->linesize[1]) * 90U);
    std::memset(phone_frame->data[2], 128, static_cast<std::size_t>(phone_frame->linesize[2]) * 90U);
    comp.update_phone_frame(phone_frame.get());

    ComposedFrame out;
    std::vector<std::byte> preview;
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(comp.compose(i * 16667LL, true, false, out, 160, 90, &preview));
    }

    // Critical regression check: if GPU initialized on main thread, it must NOT silently demote to cpu_swscale!
    if (initial_backend.starts_with("gpu_sdl3_")) {
        EXPECT_EQ(comp.active_backend(), initial_backend);
    }

    // Bright phone center pixel when online, dark slate pixel immediately after clear_phone_frame().
    const std::size_t center_off = (90U * 320U + 160U) * 4U;
    EXPECT_GT(std::to_integer<std::uint8_t>(out.rgba[center_off]), 180U);

    comp.clear_phone_frame();
    ASSERT_TRUE(comp.compose(100000LL, false, false, out, 160, 90, &preview));
    EXPECT_LT(std::to_integer<std::uint8_t>(out.rgba[center_off]), 40U);

    comp.shutdown_render_thread();
}

TEST(StudioPipelineTest, DirectYuv1080p60WithNv12AndThreeStaticOverlaysSustains60FpsWithoutGpuDemotion) {
    // Reproduces QA workload: 1920x1080 NV12 phone frames + 3 static 80x80 overlays + 480x270@12 preview.
    StudioCompositor comp(CompositorMode::Auto);
    comp.configure(1920, 1080);
    comp.init_render_thread();
    const std::string initial_backend = comp.active_backend();

    SceneConfig sc{};
    sc.background = {.visible = true, .x = 0.0f, .y = 0.0f, .w = 80.0f / 1920.0f, .h = 80.0f / 1080.0f, .z_index = 15, .opacity = 1.0f, .fit = LayerFit::Stretch};
    sc.phone = {.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 10, .opacity = 1.0f, .fit = LayerFit::Contain};
    sc.camera = {.visible = true, .x = 0.5f, .y = 0.0f, .w = 80.0f / 1920.0f, .h = 80.0f / 1080.0f, .z_index = 20, .opacity = 1.0f, .fit = LayerFit::Stretch};
    sc.avatar = {.visible = true, .x = 0.9f, .y = 0.9f, .w = 80.0f / 1920.0f, .h = 80.0f / 1080.0f, .z_index = 30, .opacity = 1.0f, .fit = LayerFit::Stretch};
    sc.phone_offline_slate = true;
    comp.set_scene(sc);

    // 3 static 80x80 opaque bright overlays (green, blue, red).
    auto make_overlay = [](std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        std::vector<std::byte> px(80U * 80U * 4U);
        for (std::size_t i = 0; i < 80U * 80U; ++i) {
            px[i * 4U + 0U] = std::byte{r};
            px[i * 4U + 1U] = std::byte{g};
            px[i * 4U + 2U] = std::byte{b};
            px[i * 4U + 3U] = std::byte{255};
        }
        return px;
    };
    comp.update_overlay_layer(0U, 80, 80, false, make_overlay(30, 220, 40));
    comp.update_overlay_layer(1U, 80, 80, false, make_overlay(40, 80, 230));
    comp.update_overlay_layer(2U, 80, 80, false, make_overlay(235, 45, 45));

    // Create a 1920x1080 NV12 phone frame (simulating VA-API decoded surface transferred to NV12).
    native::AvFramePtr nv12(av_frame_alloc());
    ASSERT_NE(nv12, nullptr);
    nv12->format = AV_PIX_FMT_NV12;
    nv12->width = 1920;
    nv12->height = 1080;
    ASSERT_EQ(av_frame_get_buffer(nv12.get(), 32), 0);
    std::memset(nv12->data[0], 190, static_cast<std::size_t>(nv12->linesize[0]) * 1080U);
    std::memset(nv12->data[1], 128, static_cast<std::size_t>(nv12->linesize[1]) * 540U);
    comp.update_phone_avframe(std::move(nv12));

    ComposedFrame out;
    std::vector<std::byte> preview;
    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kFrames = 120;
    int previews_produced = 0;
    for (int i = 0; i < kFrames; ++i) {
        const bool do_preview = (i % 5 == 0); // 12 fps preview at 60 fps program rate
        ASSERT_TRUE(comp.compose(
            static_cast<std::int64_t>(i) * 16667LL,
            true,
            true,
            out,
            do_preview ? 480 : 0,
            do_preview ? 270 : 0,
            do_preview ? &preview : nullptr,
            /*produce_full_rgba=*/false));
        ASSERT_NE(out.yuv420p, nullptr);
        EXPECT_EQ(out.yuv420p->width, 1920);
        EXPECT_EQ(out.yuv420p->height, 1080);
        if (do_preview) {
            ASSERT_EQ(preview.size(), 480U * 270U * 4U);
            ++previews_produced;
        }
    }
    const double elapsed_sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double achieved_fps = static_cast<double>(kFrames) / std::max(0.001, elapsed_sec);

    // Must preserve GPU backend (no silent demotion) and comfortably exceed 60 fps composition budget.
    if (initial_backend.starts_with("gpu_sdl3_")) {
        EXPECT_EQ(comp.active_backend(), initial_backend);
    }
    EXPECT_EQ(previews_produced, 24);
    EXPECT_GT(achieved_fps, 60.0) << "1080p direct-YUV compose achieved only " << achieved_fps << " fps";

    // Center phone pixel has bright Y ~ 190, while overlay #2 at (0.9*1920=1728, 0.9*1080=972) has red Y ~ 82.
    const std::uint8_t center_y = out.yuv420p->data[0][540 * out.yuv420p->linesize[0] + 960];
    const std::uint8_t ov2_y = out.yuv420p->data[0][990 * out.yuv420p->linesize[0] + 1750];
    EXPECT_NEAR(center_y, 190, 2);
    EXPECT_LT(ov2_y, 120);

    // Clearing phone immediately drops center Y to dark privacy slate (~37).
    comp.clear_phone_frame();
    ASSERT_TRUE(comp.compose(2000000LL, false, true, out, 0, 0, nullptr, /*produce_full_rgba=*/false));
    const std::uint8_t slate_y = out.yuv420p->data[0][540 * out.yuv420p->linesize[0] + 960];
    EXPECT_LT(slate_y, 50);

    comp.shutdown_render_thread();
}

TEST(StudioPipelineTest, IntegratedDirectOrderWithRepeatedConnectingDecodesFirstIdrWithoutRotation) {
    // Reproduce exact DirectReceiver -> WebSocket wire ordering on a fixed-landscape session:
    //   idle -> connecting -> geometry(video) -> video-config(SPS/PPS) -> REPEATED connecting
    //   -> geometry(video+audio) -> audio-config(OpusHead) -> slice-only IDR (NO inline SPS/PPS!)
    //   -> streaming -> delta frames + audio -> disconnect (immediate privacy blank).
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    ASSERT_NE(enc, nullptr);

    native::AvCodecContextPtr vctx(avcodec_alloc_context3(enc));
    ASSERT_NE(vctx, nullptr);
    vctx->width = 640;
    vctx->height = 360;
    vctx->time_base = AVRational{1, 60};
    vctx->framerate = AVRational{60, 1};
    vctx->pix_fmt = AV_PIX_FMT_YUV420P;
    vctx->gop_size = 60;
    vctx->max_b_frames = 0;
    vctx->bit_rate = 1200000;
    // Request out-of-band extradata (SPS/PPS) so IDR packets themselves carry ONLY slices — matching Android MediaCodec!
    vctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    AVDictionary* vopts = nullptr;
    av_dict_set(&vopts, "preset", "ultrafast", 0);
    av_dict_set(&vopts, "tune", "zerolatency", 0);
    av_dict_set(&vopts, "repeat-headers", "0", 0);
    ASSERT_EQ(avcodec_open2(vctx.get(), enc, &vopts), 0);
    av_dict_free(&vopts);

    // Convert extradata (or extract SPS/PPS) to Annex-B config packet.
    // Encode with Annex-B mode and split out SPS/PPS vs IDR slice cleanly so IDR has ZERO inline SPS/PPS.
    std::vector<std::byte> raw_sps_pps;
    std::vector<std::pair<bool, std::vector<std::byte>>> annexb_pkts;
    ASSERT_TRUE(make_synthetic_h264_frames(640, 360, 8, raw_sps_pps, annexb_pkts));
    ASSERT_GE(annexb_pkts.size(), 4U);
    ASSERT_TRUE(annexb_pkts[0].first);

    // Split annexb_pkts[0] into pure config (NAL types 7=SPS, 8=PPS) and pure IDR slice (NAL type 5).
    const auto& first_au = annexb_pkts[0].second;
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i + 3U < first_au.size(); ++i) {
        const auto b0 = std::to_integer<std::uint8_t>(first_au[i]);
        const auto b1 = std::to_integer<std::uint8_t>(first_au[i + 1U]);
        const auto b2 = std::to_integer<std::uint8_t>(first_au[i + 2U]);
        const auto b3 = std::to_integer<std::uint8_t>(first_au[i + 3U]);
        if (b0 == 0U && b1 == 0U && b2 == 0U && b3 == 1U) {
            starts.push_back(i);
            i += 3U;
        } else if (b0 == 0U && b1 == 0U && b2 == 1U) {
            starts.push_back(i);
            i += 2U;
        }
    }
    std::vector<std::byte> video_config_annexb;
    std::vector<std::byte> slice_only_idr;
    for (std::size_t k = 0; k < starts.size(); ++k) {
        const std::size_t s = starts[k];
        const std::size_t e = (k + 1U < starts.size()) ? starts[k + 1U] : first_au.size();
        const std::size_t hdr_len = (std::to_integer<std::uint8_t>(first_au[s + 2U]) == 1U) ? 3U : 4U;
        if (s + hdr_len >= e) continue;
        const std::uint8_t nal_type = std::to_integer<std::uint8_t>(first_au[s + hdr_len]) & 0x1FU;
        if (nal_type == 7U || nal_type == 8U) {
            video_config_annexb.insert(video_config_annexb.end(), first_au.begin() + static_cast<std::ptrdiff_t>(s), first_au.begin() + static_cast<std::ptrdiff_t>(e));
        } else if (nal_type == 5U) {
            slice_only_idr.insert(slice_only_idr.end(), first_au.begin() + static_cast<std::ptrdiff_t>(s), first_au.begin() + static_cast<std::ptrdiff_t>(e));
        }
    }
    ASSERT_FALSE(video_config_annexb.empty()) << "Expected separate SPS/PPS NALs";
    ASSERT_FALSE(slice_only_idr.empty()) << "Expected slice-only IDR NAL";

    // Build a valid 19-byte RFC 7845 OpusHead audio config packet (48 kHz stereo).
    const std::array<std::uint8_t, 19> opus_head_raw = {
        'O', 'p', 'u', 's', 'H', 'e', 'a', 'd',
        1, 2, 0x38, 0x01, 0x80, 0xBB, 0x00, 0x00, 0, 0, 0};
    std::vector<std::byte> opus_head(opus_head_raw.size());
    std::memcpy(opus_head.data(), opus_head_raw.data(), opus_head_raw.size());

    StudioEngine engine(
        StudioEngineOptions{
            .compositor_mode = CompositorMode::Cpu,
            .hwdec_pref = native::HwDecPreference::Software,
        },
        [](std::vector<std::byte>) {});
    engine.start();

    auto send_json = [&](std::string_view j) {
        StudioFrame f;
        f.type = StudioFrameType::ControlJson;
        f.payload.assign(
            reinterpret_cast<const std::byte*>(j.data()),
            reinterpret_cast<const std::byte*>(j.data()) + j.size());
        engine.handle_input_frame(f);
    };
    std::uint32_t seq = 1;
    auto send_env = [&](std::vector<std::byte> env) {
        engine.handle_input_frame(StudioFrame{
            .type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = seq++, .payload = std::move(env)});
    };

    // Exact DirectReceiver sequence (fixed 640x360 landscape, ZERO orientation changes!):
    send_json(R"({"type":"phone_state","state":"idle","transport":""})");
    send_json(R"({"type":"phone_state","state":"connecting","transport":"wifi"})");

    protocol::SessionMeta meta{.width = 640, .height = 360, .client_resized = false};
    send_env(protocol::build_session_geometry_envelope(meta, protocol::CodecId::H264, protocol::CodecId::Disabled, 1000ULL));
    send_env(protocol::build_media_envelope(protocol::WsMediaType::Video, protocol::kWsFlagConfig, 0ULL, 1001ULL, video_config_annexb));

    // Critical step: repeated "connecting" emitted by DirectReceiver::on_video_config -> publish_status_locked!
    send_json(R"({"type":"phone_state","state":"connecting","transport":"wifi"})");

    // AudioConfig emits second geometry (same 640x360 H264 + Opus) + OpusHead config.
    send_env(protocol::build_session_geometry_envelope(meta, protocol::CodecId::H264, protocol::CodecId::Opus, 1002ULL));
    send_env(protocol::build_media_envelope(protocol::WsMediaType::Audio, protocol::kWsFlagConfig, 0ULL, 1003ULL, opus_head));

    // Now the FIRST IDR arrives with ONLY slice NALs (no inline SPS/PPS) — must decode immediately!
    send_env(protocol::build_media_envelope(protocol::WsMediaType::Video, protocol::kWsFlagKeyFrame, 0ULL, 1004ULL, slice_only_idr));
    send_json(R"({"type":"phone_state","state":"streaming","transport":"wifi"})");

    for (std::size_t i = 1; i < annexb_pkts.size(); ++i) {
        send_env(protocol::build_media_envelope(
            protocol::WsMediaType::Video, 0U, static_cast<std::uint64_t>(i * 16667ULL), 1005ULL + i, annexb_pkts[i].second));
    }

    const std::string live_stats = engine.build_stats_json();
    EXPECT_NE(live_stats.find(R"("phoneOnline":true)"), std::string::npos) << live_stats;
    EXPECT_NE(live_stats.find(R"("phoneWidth":640)"), std::string::npos) << live_stats;
    EXPECT_NE(live_stats.find(R"("phoneHeight":360)"), std::string::npos) << live_stats;

    // Transitioning AWAY from streaming -> connecting (session restart) or disconnected MUST immediately blank!
    send_json(R"({"type":"phone_state","state":"connecting","transport":"wifi"})");
    EXPECT_NE(engine.build_stats_json().find(R"("phoneOnline":false)"), std::string::npos);

    engine.stop();
}

TEST(StudioPipelineTest, PreviewDisabledUntilConfiguredAndReattachRecoversLostAck) {
    std::mutex out_mutex;
    std::atomic<int> preview_count{0};
    StudioFrameDecoder out_dec;

    StudioEngine engine(
        StudioEngineOptions{
            .compositor_mode = CompositorMode::Cpu,
            .hwdec_pref = native::HwDecPreference::Software,
        },
        [&](std::vector<std::byte> raw) {
            std::lock_guard<std::mutex> lock(out_mutex);
            auto decoded = out_dec.feed(raw);
            for (const auto& f : decoded.frames) {
                if (f.type == StudioFrameType::PreviewFrame) {
                    preview_count.fetch_add(1);
                }
            }
        });
    engine.start();

    auto send_json = [&](std::string_view j) {
        StudioFrame f;
        f.type = StudioFrameType::ControlJson;
        f.payload.assign(
            reinterpret_cast<const std::byte*>(j.data()),
            reinterpret_cast<const std::byte*>(j.data()) + j.size());
        engine.handle_input_frame(f);
    };

    // 1. Before configure_program / preview_attach, ZERO preview frames are emitted (prevents pre-subscribe ACK deadlock).
    std::this_thread::sleep_for(std::chrono::milliseconds{180});
    EXPECT_EQ(preview_count.load(), 0);

    // 2. Enabling preview emits exactly 1 in-flight frame and pauses until ACKed (never floods slow IPC).
    send_json(R"({"type":"configure_program","width":320,"height":180,"fps":30,"previewWidth":160,"previewHeight":90,"previewFps":30,"previewEnabled":true})");
    ASSERT_TRUE(wait_until([&]() { return preview_count.load() >= 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    EXPECT_EQ(preview_count.load(), 1);

    // 3. Renderer reload / reattach handshake clears lost ACK debt and immediately resumes preview frames!
    send_json(R"({"type":"preview_attach","previewEnabled":true})");
    ASSERT_TRUE(wait_until([&]() { return preview_count.load() >= 2; }));

    engine.stop();
}

TEST(StudioPipelineTest, PhonePreviewIsSeparateFromCameraAvatarProgram) {
    std::mutex out_mutex;
    std::atomic<int> phone_preview_count{0};
    std::atomic<int> program_preview_count{0};
    std::vector<std::byte> phone_payload;
    std::vector<std::byte> program_payload;
    StudioFrameDecoder out_dec;

    StudioEngine engine(
        StudioEngineOptions{
            .compositor_mode = CompositorMode::Cpu,
            .hwdec_pref = native::HwDecPreference::Software,
        },
        [&](std::vector<std::byte> raw) {
            std::lock_guard<std::mutex> lock(out_mutex);
            auto decoded = out_dec.feed(raw);
            for (const auto& f : decoded.frames) {
                if (f.type == StudioFrameType::PhonePreviewFrame) {
                    phone_payload = f.payload;
                    phone_preview_count.fetch_add(1);
                } else if (f.type == StudioFrameType::PreviewFrame) {
                    program_payload = f.payload;
                    program_preview_count.fetch_add(1);
                }
            }
        });
    engine.start();

    auto send_json = [&](std::string_view j) {
        StudioFrame f;
        f.type = StudioFrameType::ControlJson;
        f.payload.assign(
            reinterpret_cast<const std::byte*>(j.data()),
            reinterpret_cast<const std::byte*>(j.data()) + j.size());
        engine.handle_input_frame(f);
    };

    send_json(R"({"type":"configure_program","width":320,"height":180,"fps":30,"previewWidth":160,"previewHeight":90,"previewFps":30,"previewEnabled":true})");
    // Studio runtime always keeps the phone layer out of the Camera + Avatar program scene.
    send_json(R"({"type":"set_scene","phoneOfflineSlate":false,"layers":{"phone":{"visible":false}}})");

    std::vector<std::byte> sps;
    std::vector<std::pair<bool, std::vector<std::byte>>> h264_pkts;
    ASSERT_TRUE(make_synthetic_h264_frames(320, 180, 8, sps, h264_pkts));
    protocol::SessionMeta meta{.width = 320, .height = 180, .client_resized = false};
    auto geom = protocol::build_session_geometry_envelope(
        meta, protocol::CodecId::H264, protocol::CodecId::Disabled, 1000ULL);
    engine.handle_input_frame(StudioFrame{
        .type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = 1, .payload = std::move(geom)});
    for (std::size_t i = 0; i < h264_pkts.size(); ++i) {
        const std::uint8_t flags = h264_pkts[i].first ? protocol::kWsFlagKeyFrame : 0U;
        auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Video, flags, static_cast<std::uint64_t>(i * 16667ULL), 2000ULL,
            h264_pkts[i].second);
        engine.handle_input_frame(StudioFrame{
            .type = StudioFrameType::PhoneWsEnvelope, .flags = 0, .seq = static_cast<std::uint32_t>(i + 2),
            .payload = std::move(env)});
    }

    ASSERT_TRUE(wait_until([&]() { return phone_preview_count.load() >= 1; }, std::chrono::milliseconds{4000}));
    // Reattach clears the one-in-flight program preview ACK debt and forces a fresh
    // Camera + Avatar preview frame after the phone decoder has already produced frames.
    const int before = program_preview_count.load();
    send_json(R"({"type":"preview_attach","previewEnabled":true})");
    ASSERT_TRUE(wait_until(
        [&]() { return program_preview_count.load() > before; }, std::chrono::milliseconds{2000}));

    auto parse_preview = [](const std::vector<std::byte>& payload) {
        struct Preview {
            int width = 0;
            int height = 0;
            std::array<int, 3> center_rgb{};
        } out;
        if (payload.size() < 16U) return out;
        out.width = (static_cast<int>(std::to_integer<std::uint8_t>(payload[2])) << 8) |
                    static_cast<int>(std::to_integer<std::uint8_t>(payload[3]));
        out.height = (static_cast<int>(std::to_integer<std::uint8_t>(payload[4])) << 8) |
                     static_cast<int>(std::to_integer<std::uint8_t>(payload[5]));
        if (out.width <= 0 || out.height <= 0) return out;
        const std::size_t pixel_count = static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height);
        if (payload.size() < 16U + pixel_count * 4U) return out;
        const std::size_t idx = (static_cast<std::size_t>(out.height / 2) * static_cast<std::size_t>(out.width) +
                                 static_cast<std::size_t>(out.width / 2)) * 4U + 16U;
        for (int c = 0; c < 3; ++c) {
            out.center_rgb[c] = std::to_integer<std::uint8_t>(payload[idx + static_cast<std::size_t>(c)]);
        }
        return out;
    };

    std::vector<std::byte> phone_copy;
    std::vector<std::byte> program_copy;
    {
        std::lock_guard<std::mutex> lock(out_mutex);
        phone_copy = phone_payload;
        program_copy = program_payload;
    }
    const auto phone_prev = parse_preview(phone_copy);
    const auto program_prev = parse_preview(program_copy);
    EXPECT_EQ(phone_prev.width, 160);
    EXPECT_EQ(phone_prev.height, 90);
    EXPECT_GT(phone_prev.center_rgb[0] + phone_prev.center_rgb[1] + phone_prev.center_rgb[2], 120);
    EXPECT_EQ(program_prev.width, 160);
    EXPECT_EQ(program_prev.height, 90);
    // Phone pixels must never leak into the Camera + Avatar program preview.
    EXPECT_LT(program_prev.center_rgb[0], 60) << "Program preview unexpectedly contains phone pixels";

    engine.stop();
}

} // namespace
} // namespace works::dreamteam::xiascreen::studio
