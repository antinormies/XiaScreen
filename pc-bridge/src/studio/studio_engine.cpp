#include "studio/studio_engine.hpp"

#include "platform/platform.hpp"
#include "status/companion_status.hpp"
#include "xiascreen/protocol/ws_wire.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

extern "C" {
#include <libswscale/swscale.h>
}

namespace works::dreamteam::xiascreen::studio {

namespace {

struct SharedAvFrameDeleter {
    void operator()(const AVFrame* frame) const noexcept {
        if (frame) {
            AVFrame* mutable_frame = const_cast<AVFrame*>(frame);
            av_frame_free(&mutable_frame);
        }
    }
};

} // namespace

struct StudioEngine::PhonePreviewConverter {
    SwsContext* sws = nullptr;
    int src_w = 0;
    int src_h = 0;
    int src_fmt = -1;
    int dst_w = 0;
    int dst_h = 0;

    ~PhonePreviewConverter() {
        if (sws) {
            sws_freeContext(sws);
        }
    }

    bool convert(
        const AVFrame* src,
        int max_w,
        int max_h,
        std::vector<std::uint8_t>& out,
        int& out_w,
        int& out_h) {
        if (!src || src->width <= 0 || src->height <= 0 || max_w <= 0 || max_h <= 0) {
            return false;
        }
        const double scale = std::min(
            1.0,
            std::min(static_cast<double>(max_w) / src->width,
                     static_cast<double>(max_h) / src->height));
        const int dw = std::max(2, static_cast<int>(std::lround(src->width * scale)) & ~1);
        const int dh = std::max(2, static_cast<int>(std::lround(src->height * scale)) & ~1);
        const int fmt = src->format;
        if (!sws || src_w != src->width || src_h != src->height || src_fmt != fmt ||
            dst_w != dw || dst_h != dh) {
            if (sws) {
                sws_freeContext(sws);
            }
            sws = sws_getContext(
                src->width, src->height, static_cast<AVPixelFormat>(fmt),
                dw, dh, AV_PIX_FMT_RGBA,
                SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
            src_w = src->width;
            src_h = src->height;
            src_fmt = fmt;
            dst_w = dw;
            dst_h = dh;
            if (!sws) {
                return false;
            }
        }
        out.resize(static_cast<std::size_t>(dw) * static_cast<std::size_t>(dh) * 4U);
        std::uint8_t* dst_data[4] = {out.data(), nullptr, nullptr, nullptr};
        int dst_linesize[4] = {dw * 4, 0, 0, 0};
        if (sws_scale(sws, src->data, src->linesize, 0, src->height, dst_data, dst_linesize) <= 0) {
            return false;
        }
        out_w = dw;
        out_h = dh;
        return true;
    }
};

namespace {

[[nodiscard]] std::int64_t steady_now_us() noexcept {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] std::uint32_t read_be32(const std::byte* p) noexcept {
    return (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[0])) << 24U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[1])) << 16U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[2])) << 8U) |
           static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[3]));
}

[[nodiscard]] std::uint64_t read_be64(const std::byte* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8U) | static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(p[i]));
    }
    return v;
}

void parse_layer_transform_patch(std::string_view obj, LayerTransform& dst) {
    if (const auto v = studio_json_bool(obj, "visible"); v.has_value()) dst.visible = *v;
    if (const auto v = studio_json_double(obj, "x"); v.has_value()) dst.x = static_cast<float>(std::clamp(*v, -1.0, 2.0));
    if (const auto v = studio_json_double(obj, "y"); v.has_value()) dst.y = static_cast<float>(std::clamp(*v, -1.0, 2.0));
    if (const auto v = studio_json_double(obj, "w"); v.has_value()) dst.w = static_cast<float>(std::clamp(*v, 0.05, 3.0));
    if (const auto v = studio_json_double(obj, "h"); v.has_value()) dst.h = static_cast<float>(std::clamp(*v, 0.05, 3.0));
    if (const auto v = studio_json_int(obj, "zIndex"); v.has_value()) dst.z_index = static_cast<int>(*v);
    if (const auto v = studio_json_double(obj, "opacity"); v.has_value()) {
        dst.opacity = static_cast<float>(std::clamp(*v, 0.0, 1.0));
    }
    if (const auto v = studio_json_bool(obj, "mirror"); v.has_value()) dst.mirror = *v;
    if (const auto v = studio_json_string(obj, "fit"); v.has_value()) {
        if (*v == "contain") dst.fit = LayerFit::Contain;
        else if (*v == "cover") dst.fit = LayerFit::Cover;
        else if (*v == "stretch") dst.fit = LayerFit::Stretch;
    }
}

void parse_bus_patch(std::string_view obj, AudioBusSettings& dst) {
    if (const auto v = studio_json_double(obj, "gain"); v.has_value()) dst.gain = static_cast<float>(*v);
    if (const auto v = studio_json_bool(obj, "muted"); v.has_value()) dst.muted = *v;
    if (const auto v = studio_json_bool(obj, "monitor"); v.has_value()) dst.monitor = *v;
}

} // namespace

StudioEngine::StudioEngine(StudioEngineOptions opts, EmitFrameCallback emit_cb)
    : opts_(opts),
      emit_cb_(std::move(emit_cb)),
      compositor_(opts.compositor_mode),
      broadcaster_([this](BroadcastState st, std::string_view msg) {
          if (st == BroadcastState::Live) {
              broadcast_start_steady_us_.store(steady_now_us(), std::memory_order_release);
              broadcast_audio_samples_.store(0, std::memory_order_release);
              broadcast_clock_active_.store(true, std::memory_order_release);
          } else {
              // Never allow video or audio enqueueing while Connecting, Stopping, Idle, or Error.
              broadcast_clock_active_.store(false, std::memory_order_release);
          }
          std::ostringstream oss;
          oss << R"({"type":"broadcast_event","state":")" << to_string(st)
              << R"(","message":")" << status::escape_json_string(msg) << R"("})";
          emit_json(oss.str());
      }),
      capabilities_(probe_studio_capabilities()),
      phone_video_dec_(opts.hwdec_pref) {
    phone_preview_converter_ = std::make_unique<PhonePreviewConverter>();
    install_redacted_ffmpeg_log_callback();
    compositor_.configure(program_cfg_.width, program_cfg_.height);
}

StudioEngine::~StudioEngine() {
    stop();
}

void StudioEngine::init_compositor_on_current_thread() {
    compositor_.init_render_thread();
}

std::string StudioEngine::probe_capabilities_on_current_thread() {
    compositor_.init_render_thread();
    std::string out = build_capabilities_json();
    compositor_.shutdown_render_thread();
    return out;
}

void StudioEngine::run_on_current_thread() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    // Preserve any early request_stop() fired by stdin EOF or broken stdout before this call.

    // Initialize SDL3 GPU compositor strictly on the calling (main) thread before emitting capabilities.
    compositor_.init_render_thread();
    emit_json(build_capabilities_json());

    audio_thread_ = std::thread([this]() { audio_loop(); });
    video_loop_body();

    // Clean teardown on the same (main) thread.
    broadcaster_.stop();
    if (audio_thread_.joinable()) {
        audio_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(phone_mutex_);
        phone_video_dec_.close();
        phone_audio_dec_.close();
        phone_video_merger_.reset();
        clear_phone_preview_frame_locked();
    }
    compositor_.clear_phone_frame();
    compositor_.shutdown_render_thread();
    running_.store(false, std::memory_order_release);
}

void StudioEngine::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    stop_requested_.store(false, std::memory_order_release);
    video_thread_ = std::thread([this]() {
        compositor_.init_render_thread();
        emit_json(build_capabilities_json());
        video_loop_body();
        compositor_.shutdown_render_thread();
    });
    audio_thread_ = std::thread([this]() { audio_loop(); });
}

void StudioEngine::request_stop() {
    stop_requested_.store(true, std::memory_order_release);
}

void StudioEngine::stop() {
    stop_requested_.store(true, std::memory_order_release);
    broadcaster_.stop();
    if (video_thread_.joinable()) {
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.join();
    }
    if (running_.exchange(false, std::memory_order_acq_rel)) {
        {
            std::lock_guard<std::mutex> lock(phone_mutex_);
            phone_video_dec_.close();
            phone_audio_dec_.close();
            phone_video_merger_.reset();
            clear_phone_preview_frame_locked();
        }
        compositor_.clear_phone_frame();
    }
}

void StudioEngine::emit_json(std::string_view json) {
    if (!emit_cb_) {
        return;
    }
    const std::uint32_t seq = out_seq_.fetch_add(1U, std::memory_order_relaxed);
    emit_cb_(encode_studio_json(StudioFrameType::StatusJson, seq, json));
}

std::string StudioEngine::build_capabilities_json() const {
    const std::string comp_backend = compositor_.active_backend();
    std::ostringstream oss;
    oss << R"({"type":"capabilities","compositorBackend":")"
        << status::escape_json_string(comp_backend)
        << R"(","preferredVideoEncoder":")"
        << status::escape_json_string(capabilities_.preferred_video_encoder)
        << R"(","videoEncoders":[)";
    for (std::size_t i = 0; i < capabilities_.video_encoders.size(); ++i) {
        if (i > 0U) oss << ',';
        oss << '"' << status::escape_json_string(capabilities_.video_encoders[i]) << '"';
    }
    oss << R"(],"audioEncoder":")" << status::escape_json_string(capabilities_.audio_encoder)
        << R"(","rtmpsSupported":)" << (capabilities_.rtmps_supported ? "true" : "false")
        << R"(,"rtmpSupported":)" << (capabilities_.rtmp_supported ? "true" : "false")
        << R"(,"flvMuxerSupported":)" << (capabilities_.flv_muxer_supported ? "true" : "false")
        << R"(,"hwDecodeAvailable":)" << (capabilities_.hw_decode_available ? "true" : "false")
        << R"(,"hwDecodeBackend":")" << status::escape_json_string(capabilities_.hw_decode_backend)
        << R"(","broadcastReady":)" << (capabilities_.broadcast_ready ? "true" : "false")
        << "}";
    return oss.str();
}

std::string StudioEngine::build_stats_json() const {
    StudioProgramConfig cfg;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cfg = program_cfg_;
    }
    const auto bstats = broadcaster_.stats();
    const auto levels = mixer_.levels();
    const std::string comp_backend = compositor_.active_backend();

    std::uint32_t pw = 0;
    std::uint32_t ph = 0;
    std::string pdec;
    std::string pstate;
    std::string ptrans;
    {
        std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(phone_mutex_));
        pw = phone_width_;
        ph = phone_height_;
        pdec = std::string(phone_video_dec_.active_backend());
        pstate = phone_state_str_;
        ptrans = phone_transport_str_;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    oss << R"({"type":"stats","programWidth":)" << cfg.width
        << R"(,"programHeight":)" << cfg.height
        << R"(,"programFps":)" << measured_program_fps_.load(std::memory_order_relaxed)
        << R"(,"programFrames":)" << program_frames_composed_.load(std::memory_order_relaxed)
        << R"(,"phoneWidth":)" << pw
        << R"(,"phoneHeight":)" << ph
        << R"(,"phoneFps":)" << measured_phone_fps_.load(std::memory_order_relaxed)
        << R"(,"phoneOnline":)" << (phone_online_.load(std::memory_order_acquire) ? "true" : "false")
        << R"(,"phoneState":")" << status::escape_json_string(pstate)
        << R"(","phoneTransport":")" << status::escape_json_string(ptrans)
        << R"(","phoneDecoder":")" << status::escape_json_string(pdec)
        << R"(","compositorBackend":")" << status::escape_json_string(comp_backend)
        << R"(","broadcastState":")" << to_string(bstats.state)
        << R"(","videoEncoder":")" << status::escape_json_string(bstats.video_encoder)
        << R"(","audioEncoder":")" << status::escape_json_string(bstats.audio_encoder)
        << R"(","broadcastBitrateKbps":)" << bstats.bitrate_kbps
        << R"(,"broadcastFramesSent":)" << bstats.video_frames_sent
        << R"(,"broadcastFramesDropped":)" << bstats.video_frames_dropped
        << R"(,"broadcastAudioFramesSent":)" << bstats.audio_frames_sent
        << R"(,"broadcastDurationSec":)" << bstats.duration_sec
        << R"(,"lastError":")" << status::escape_json_string(bstats.last_error)
        << std::setprecision(3)
        << R"(","audioLevels":{"phone":)" << levels.phone
        << R"(,"mic":)" << levels.mic
        << R"(,"tts":)" << levels.tts
        << R"(,"master":)" << levels.master << "}}";
    return oss.str();
}

void StudioEngine::handle_input_frame(const StudioFrame& frame) {
    switch (frame.type) {
        case StudioFrameType::ControlJson: {
            const std::string_view text(
                reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
            handle_control_json(text);
            break;
        }
        case StudioFrameType::PhoneWsEnvelope:
            handle_phone_ws_envelope(frame.payload);
            break;
        case StudioFrameType::OverlayLayerRgba:
            handle_overlay_rgba(frame.seq, frame.payload);
            break;
        case StudioFrameType::ExternalPcmAudio:
            handle_external_pcm(frame.payload);
            break;
        default:
            break;
    }
}

void StudioEngine::handle_control_json(std::string_view json) {
    const auto type = studio_json_string(json, "type");
    if (!type.has_value()) {
        return;
    }

    if (*type == "probe_capabilities") {
        emit_json(build_capabilities_json());
        return;
    }

    if (*type == "preview_ack") {
        if (const auto seq = studio_json_int(json, "seq"); seq.has_value() && *seq > 0) {
            const auto u = static_cast<std::uint32_t>(*seq);
            std::uint32_t cur = preview_acked_seq_.load(std::memory_order_acquire);
            while (u > cur && !preview_acked_seq_.compare_exchange_weak(cur, u, std::memory_order_acq_rel)) {
            }
        }
        return;
    }

    if (*type == "phone_preview_ack") {
        if (const auto seq = studio_json_int(json, "seq"); seq.has_value() && *seq > 0) {
            const auto u = static_cast<std::uint32_t>(*seq);
            std::uint32_t cur = phone_preview_acked_seq_.load(std::memory_order_acquire);
            while (u > cur &&
                   !phone_preview_acked_seq_.compare_exchange_weak(cur, u, std::memory_order_acq_rel)) {
            }
        }
        return;
    }

    if (*type == "preview_attach") {
        // Explicit renderer attach/reattach handshake (boot or reload): clear any lost in-flight ACK debt.
        preview_acked_seq_.store(preview_sent_seq_.load(std::memory_order_acquire), std::memory_order_release);
        phone_preview_acked_seq_.store(
            phone_preview_sent_seq_.load(std::memory_order_acquire), std::memory_order_release);
        if (const auto en = studio_json_bool(json, "previewEnabled"); en.has_value()) {
            std::lock_guard<std::mutex> lock(config_mutex_);
            program_cfg_.preview_enabled = *en;
        }
        emit_json(build_stats_json());
        return;
    }

    if (*type == "configure_program") {
        StudioProgramConfig next;
        bool enable_changed_or_preview_configured = false;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            next = program_cfg_;
            if (const auto v = studio_json_int(json, "width"); v.has_value()) next.width = std::clamp(static_cast<int>(*v) & ~1, 320, 3840);
            if (const auto v = studio_json_int(json, "height"); v.has_value()) next.height = std::clamp(static_cast<int>(*v) & ~1, 240, 3840);
            if (const auto v = studio_json_int(json, "fps"); v.has_value()) next.fps = std::clamp(static_cast<int>(*v), 15, 60);
            const auto pv_w = studio_json_int(json, "previewWidth");
            const auto pv_h = studio_json_int(json, "previewHeight");
            if (pv_w.has_value()) next.preview_width = std::clamp(static_cast<int>(*pv_w) & ~1, 160, 1920);
            if (pv_h.has_value()) next.preview_height = std::clamp(static_cast<int>(*pv_h) & ~1, 90, 1080);
            if (const auto v = studio_json_int(json, "previewFps"); v.has_value()) next.preview_fps = std::clamp(static_cast<int>(*v), 5, 60);
            if (const auto v = studio_json_bool(json, "previewEnabled"); v.has_value()) {
                next.preview_enabled = *v;
                enable_changed_or_preview_configured = *v;
            } else if (pv_w.has_value() || pv_h.has_value()) {
                // Configuring explicit preview dimensions activates preview for callers that omit previewEnabled.
                next.preview_enabled = true;
                enable_changed_or_preview_configured = true;
            }
            if (const auto v = studio_json_bool(json, "programPreviewEnabled"); v.has_value()) {
                next.program_preview_enabled = *v;
            }
            if (const auto v = studio_json_bool(json, "monitorAudioEnabled"); v.has_value()) next.monitor_audio_enabled = *v;
            if (const auto v = studio_json_int(json, "videoBitrateKbps"); v.has_value()) next.video_bitrate_kbps = std::clamp(static_cast<int>(*v), 500, 25000);
            if (const auto v = studio_json_int(json, "phoneStaleTimeoutMs"); v.has_value()) {
                next.phone_stale_timeout_ms = std::clamp(static_cast<int>(*v), 500, 10000);
            }
            program_cfg_ = next;
        }
        if (enable_changed_or_preview_configured) {
            // Reset any lost pre-subscribe/pre-reload ACK debt whenever preview is (re)configured on.
            preview_acked_seq_.store(preview_sent_seq_.load(std::memory_order_acquire), std::memory_order_release);
            phone_preview_acked_seq_.store(
                phone_preview_sent_seq_.load(std::memory_order_acquire), std::memory_order_release);
        }
        compositor_.configure(next.width, next.height);
        emit_json(build_stats_json());
        return;
    }

    if (*type == "set_scene") {
        apply_scene_json(json);
        return;
    }

    if (*type == "set_mixer") {
        apply_mixer_json(json);
        return;
    }

    if (*type == "clear_layer") {
        const auto layer = studio_json_string(json, "layer").value_or("");
        if (layer == "background") compositor_.clear_overlay_layer(0U);
        else if (layer == "camera") compositor_.clear_overlay_layer(1U);
        else if (layer == "avatar") compositor_.clear_overlay_layer(2U);
        else if (layer == "phone") {
            phone_online_.store(false, std::memory_order_release);
            stale_keyframe_requested_.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(phone_mutex_);
                phone_video_merger_.require_keyframe();
                clear_phone_preview_frame_locked();
            }
            compositor_.clear_phone_frame();
            mixer_.clear_source(StudioAudioMixer::Source::Phone);
            emit_json(R"({"type":"phone_preview_clear"})");
        }
        return;
    }

    if (*type == "phone_state") {
        const std::string st = studio_json_string(json, "state").value_or("idle");
        const std::string tr = studio_json_string(json, "transport").value_or("");
        bool clear_video_frame = false;
        bool clear_audio_bus = false;
        {
            std::lock_guard<std::mutex> lock(phone_mutex_);
            const std::string prev_state = phone_state_str_;
            const bool was_online = phone_online_.load(std::memory_order_acquire);
            phone_state_str_ = st;
            phone_transport_str_ = tr;

            if (st == "connecting") {
                // DirectReceiver sends "connecting" on peer auth and repeats "connecting" right after
                // VideoConfig (before video frame 0). Preserve freshly cached SPS/PPS and open decoders
                // across repeated "connecting", while still blanking/resetting if transitioning away from live.
                const bool leaving_live_session = (prev_state == "streaming") || was_online;
                phone_online_.store(false, std::memory_order_release);
                stale_keyframe_requested_.store(false, std::memory_order_release);
                phone_video_merger_.require_keyframe();
                clear_video_frame = true;
                if (leaving_live_session) {
                    phone_video_merger_.reset();
                    phone_video_dec_.close();
                    phone_audio_dec_.close();
                    clear_audio_bus = true;
                }
            } else if (st != "streaming") {
                // Hard teardown/disconnect/reconnecting/idle/busy/error -> full privacy clear & reset.
                phone_online_.store(false, std::memory_order_release);
                stale_keyframe_requested_.store(false, std::memory_order_release);
                phone_video_merger_.reset();
                phone_video_merger_.require_keyframe();
                phone_video_dec_.close();
                phone_audio_dec_.close();
                clear_video_frame = true;
                clear_audio_bus = true;
            }
            if (clear_video_frame) {
                clear_phone_preview_frame_locked();
            }
        }
        if (clear_video_frame) {
            // Immediate privacy slate so a stale mobile screen is never left exposed on disconnect/reconnect.
            compositor_.clear_phone_frame();
            emit_json(R"({"type":"phone_preview_clear"})");
        }
        if (clear_audio_bus) {
            mixer_.clear_source(StudioAudioMixer::Source::Phone);
        }
        emit_json(build_stats_json());
        return;
    }

    if (*type == "start_broadcast") {
        StudioProgramConfig cfg;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            cfg = program_cfg_;
        }
        BroadcastConfig bcfg;
        bcfg.base_url = studio_json_string(json, "url").value_or("");
        bcfg.stream_key = studio_json_string(json, "streamKey").value_or("");
        bcfg.allow_loopback_rtmp = studio_json_bool(json, "allowLoopbackRtmp").value_or(false);
        bcfg.width = cfg.width;
        bcfg.height = cfg.height;
        bcfg.fps = cfg.fps;
        bcfg.video_bitrate_kbps = static_cast<int>(studio_json_int(json, "videoBitrateKbps").value_or(cfg.video_bitrate_kbps));
        bcfg.audio_bitrate_kbps = static_cast<int>(studio_json_int(json, "audioBitrateKbps").value_or(160));
        bcfg.keyframe_interval_sec = static_cast<int>(studio_json_int(json, "keyframeIntervalSec").value_or(2));
        bcfg.io_timeout_ms = static_cast<int>(studio_json_int(json, "ioTimeoutMs").value_or(5000));

        std::string err;
        if (!broadcaster_.start(std::move(bcfg), err)) {
            std::ostringstream oss;
            oss << R"({"type":"broadcast_event","state":"error","message":")"
                << status::escape_json_string(err) << R"("})";
            emit_json(oss.str());
        }
        return;
    }

    if (*type == "stop_broadcast") {
        const bool was_running = broadcaster_.is_running();
        broadcaster_.stop();
        if (!was_running) {
            emit_json(R"({"type":"broadcast_event","state":"idle","message":"Broadcast stopped"})");
        }
        return;
    }

    if (*type == "shutdown") {
        stop_requested_.store(true, std::memory_order_release);
        broadcaster_.stop();
        return;
    }
}

void StudioEngine::apply_scene_json(std::string_view json) {
    SceneConfig sc = compositor_.scene();
    if (const auto v = studio_json_bool(json, "phoneOfflineSlate"); v.has_value()) {
        sc.phone_offline_slate = *v;
    }
    const std::string_view layers_scope = studio_json_object(json, "layers").value_or(json);
    if (const auto obj = studio_json_object(layers_scope, "background"); obj.has_value()) {
        parse_layer_transform_patch(*obj, sc.background);
    }
    if (const auto obj = studio_json_object(layers_scope, "phone"); obj.has_value()) {
        parse_layer_transform_patch(*obj, sc.phone);
    }
    if (const auto obj = studio_json_object(layers_scope, "camera"); obj.has_value()) {
        parse_layer_transform_patch(*obj, sc.camera);
    }
    if (const auto obj = studio_json_object(layers_scope, "avatar"); obj.has_value()) {
        parse_layer_transform_patch(*obj, sc.avatar);
    }
    compositor_.set_scene(sc);
}

void StudioEngine::apply_mixer_json(std::string_view json) {
    MixerConfig mc = mixer_.config();
    if (const auto obj = studio_json_object(json, "phone"); obj.has_value()) parse_bus_patch(*obj, mc.phone);
    if (const auto obj = studio_json_object(json, "mic"); obj.has_value()) parse_bus_patch(*obj, mc.mic);
    if (const auto obj = studio_json_object(json, "tts"); obj.has_value()) parse_bus_patch(*obj, mc.tts);
    if (const auto obj = studio_json_object(json, "master"); obj.has_value()) {
        if (const auto v = studio_json_double(*obj, "gain"); v.has_value()) mc.master_gain = static_cast<float>(*v);
        if (const auto v = studio_json_bool(*obj, "muted"); v.has_value()) mc.master_muted = *v;
    }
    mixer_.set_config(mc);
}

void StudioEngine::handle_phone_ws_envelope(std::span<const std::byte> envelope) {
    if (envelope.size() < protocol::kWsMediaEnvelopeHeaderBytes || envelope.size() > kStudioMaxBinaryBytes) {
        return;
    }
    const auto type = static_cast<protocol::WsMediaType>(std::to_integer<std::uint8_t>(envelope[0]));
    const auto flags = std::to_integer<std::uint8_t>(envelope[1]);
    const auto pts_us = static_cast<std::int64_t>(read_be64(envelope.data() + 4));
    const auto payload = envelope.subspan(protocol::kWsMediaEnvelopeHeaderBytes);

    bool request_keyframe = false;

    {
        std::lock_guard<std::mutex> lock(phone_mutex_);
        if (type == protocol::WsMediaType::SessionGeometry) {
            if (payload.size() < 16U) {
                return;
            }
            const std::uint32_t w = read_be32(payload.data());
            const std::uint32_t h = read_be32(payload.data() + 4);
            const auto vcodec = static_cast<protocol::CodecId>(read_be32(payload.data() + 8));
            const auto acodec = static_cast<protocol::CodecId>(read_be32(payload.data() + 12));

            const bool video_changed =
                (w != phone_width_ || h != phone_height_ || vcodec != phone_video_codec_);
            if (video_changed || !phone_video_dec_.is_open()) {
                phone_width_ = w;
                phone_height_ = h;
                phone_video_codec_ = vcodec;
                if (video_changed) {
                    phone_video_merger_.reset();
                } else {
                    phone_video_merger_.require_keyframe();
                }
                std::string err;
                (void)phone_video_dec_.open(vcodec, w, h, err);
            }
            if (acodec != phone_audio_codec_) {
                phone_audio_codec_ = acodec;
                phone_audio_dec_.close();
                if (acodec == protocol::CodecId::Disabled) {
                    mixer_.clear_source(StudioAudioMixer::Source::Phone);
                }
            }
            return;
        }

        if (type == protocol::WsMediaType::Video) {
            const bool is_config = (flags & protocol::kWsFlagConfig) != 0U;
            const bool is_key = (flags & protocol::kWsFlagKeyFrame) != 0U;
            std::vector<std::byte> au;
            if (!phone_video_merger_.prepare(is_config, is_key, payload, au)) {
                return;
            }
            if (!phone_video_dec_.is_open()) {
                std::string err;
                const auto fallback_codec =
                    (phone_video_codec_ == protocol::CodecId::Disabled) ? protocol::CodecId::H264 : phone_video_codec_;
                if (!phone_video_dec_.open(
                        fallback_codec,
                        phone_width_ ? phone_width_ : 1920U,
                        phone_height_ ? phone_height_ : 1080U,
                        err)) {
                    return;
                }
            }
            std::vector<native::DecodedVideoFrame> decoded;
            std::string dec_err;
            if (!phone_video_dec_.decode_into(au, pts_us, is_key, decoded, dec_err)) {
                // Discard dependent deltas until a fresh config + IDR arrives.
                phone_video_merger_.require_keyframe();
                request_keyframe = true;
            } else {
                const std::int64_t now_us = steady_now_us();
                for (auto& df : decoded) {
                    if (df.frame) {
                        phone_width_ = static_cast<std::uint32_t>(df.width);
                        phone_height_ = static_cast<std::uint32_t>(df.height);
                        native::AvFramePtr preview_clone(av_frame_clone(df.frame.get()));
                        compositor_.update_phone_avframe(std::move(df.frame));
                        if (preview_clone) {
                            phone_preview_frame_ = std::shared_ptr<const AVFrame>(
                                preview_clone.release(), SharedAvFrameDeleter{});
                            ++phone_preview_frame_gen_;
                        }
                        last_phone_video_steady_us_.store(now_us, std::memory_order_release);
                        stale_keyframe_requested_.store(false, std::memory_order_release);
                        phone_online_.store(true, std::memory_order_release);
                        phone_state_str_ = "streaming";
                        phone_frames_decoded_.fetch_add(1ULL, std::memory_order_relaxed);
                    }
                }
            }
        } else if (type == protocol::WsMediaType::Audio) {
            const bool is_config = (flags & protocol::kWsFlagConfig) != 0U;
            if (is_config) {
                std::string err;
                const auto acodec =
                    (phone_audio_codec_ == protocol::CodecId::Disabled) ? protocol::CodecId::Opus : phone_audio_codec_;
                (void)phone_audio_dec_.open(acodec, payload, err);
                return;
            }
            if (!phone_audio_dec_.is_open()) {
                return;
            }
            std::vector<float> pcm;
            bool has_signal = false;
            std::string err;
            if (phone_audio_dec_.decode(payload, pts_us, pcm, has_signal, err) && !pcm.empty()) {
                mixer_.push_pcm(
                    StudioAudioMixer::Source::Phone,
                    pcm,
                    native::NativeAudioDecoder::kOutputChannels,
                    native::NativeAudioDecoder::kOutputSampleRate);
            }
        }
    }

    if (request_keyframe) {
        emit_json(R"({"type":"request_phone_keyframe"})");
    }
}

void StudioEngine::handle_overlay_rgba(std::uint32_t seq, std::span<const std::byte> payload) {
    const auto parsed = parse_overlay_layer_payload(payload);
    if (!parsed.has_value()) {
        return;
    }
    compositor_.update_overlay_layer(
        static_cast<std::uint8_t>(parsed->layer),
        parsed->width,
        parsed->height,
        parsed->pixel_format == 1U,
        parsed->pixels);

    if (seq > 0U) {
        std::ostringstream oss;
        oss << R"({"type":"layer_ack","layer":)" << static_cast<int>(parsed->layer)
            << R"(,"seq":)" << seq << "}";
        emit_json(oss.str());
    }
}

void StudioEngine::handle_external_pcm(std::span<const std::byte> payload) {
    const auto parsed = parse_external_pcm_payload(payload);
    if (!parsed.has_value()) {
        return;
    }
    const auto src = (parsed->source == ExternalAudioSourceId::Mic)
                         ? StudioAudioMixer::Source::Mic
                         : StudioAudioMixer::Source::Tts;
    mixer_.push_pcm(src, parsed->samples, parsed->channels, static_cast<int>(parsed->sample_rate));
}

void StudioEngine::clear_phone_preview_frame_locked() {
    phone_preview_frame_.reset();
    ++phone_preview_frame_gen_;
}

void StudioEngine::check_phone_stale_privacy(std::int64_t now_us, int stale_timeout_ms) {
    if (!phone_online_.load(std::memory_order_acquire)) {
        return;
    }
    const std::int64_t last_us = last_phone_video_steady_us_.load(std::memory_order_acquire);
    if (last_us <= 0) {
        return;
    }
    const std::int64_t idle_us = now_us - last_us;
    const std::int64_t hard_cutoff_us = static_cast<std::int64_t>(std::clamp(stale_timeout_ms, 500, 10000)) * 1000LL;
    const std::int64_t soft_probe_us = hard_cutoff_us / 2LL;

    // Stage 1: Request a fresh IDR keyframe halfway to cutoff so healthy static screens stay live without blanking.
    if (idle_us >= soft_probe_us && !stale_keyframe_requested_.exchange(true, std::memory_order_acq_rel)) {
        emit_json(R"({"type":"request_phone_keyframe"})");
    }

    // Stage 2: Hard bounded privacy cutoff — clear stale phone frame immediately so private screen never lingers.
    if (idle_us >= hard_cutoff_us) {
        phone_online_.store(false, std::memory_order_release);
        stale_keyframe_requested_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(phone_mutex_);
            phone_state_str_ = "stale";
            phone_video_merger_.require_keyframe();
            clear_phone_preview_frame_locked();
        }
        compositor_.clear_phone_frame();
        mixer_.clear_source(StudioAudioMixer::Source::Phone);
        emit_json(R"({"type":"phone_preview_clear"})");
        emit_json(R"({"type":"request_phone_keyframe"})");
        emit_json(build_stats_json());
    }
}

void StudioEngine::video_loop_body() {
    auto tick_anchor = std::chrono::steady_clock::now();
    std::int64_t tick_idx = 0;
    int last_fps = 0;
    auto last_stats_tp = tick_anchor;
    auto last_preview_tp = tick_anchor;
    auto last_phone_preview_tp = tick_anchor;
    std::uint64_t last_phone_preview_gen = 0;
    std::uint64_t last_composed_count = 0;
    std::uint64_t last_phone_count = 0;
    ComposedFrame composed;
    std::vector<std::byte> preview_rgba;
    std::vector<std::uint8_t> phone_preview_rgba;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        StudioProgramConfig cfg;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            cfg = program_cfg_;
        }
        const int target_fps = std::max(15, cfg.fps);
        const auto now = std::chrono::steady_clock::now();
        if (target_fps != last_fps) {
            tick_anchor = now;
            tick_idx = 0;
            last_fps = target_fps;
        }
        const std::int64_t now_us = steady_now_us();

        // Enforce bounded privacy cutoff when phone video input stops without explicit disconnect.
        check_phone_stale_privacy(now_us, cfg.phone_stale_timeout_ms);

        // Strictly gate broadcast video on BOTH broadcaster_.is_live() AND anchored broadcast_clock_active_.
        const bool want_broadcast =
            broadcaster_.is_live() && broadcast_clock_active_.load(std::memory_order_acquire);
        // Strict 1-in-flight preview window prevents slow Electron renderers/IPC from ever building backlog.
        const bool preview_due =
            cfg.preview_enabled && cfg.program_preview_enabled &&
            (now - last_preview_tp >= std::chrono::microseconds(1000000 / std::max(5, cfg.preview_fps))) &&
            (preview_sent_seq_.load(std::memory_order_acquire) == preview_acked_seq_.load(std::memory_order_acquire));

        std::int64_t frame_pts_us = 0;
        if (want_broadcast) {
            frame_pts_us = std::max<std::int64_t>(0, now_us - broadcast_start_steady_us_.load(std::memory_order_acquire));
        } else {
            frame_pts_us = now_us;
        }

        if (want_broadcast || preview_due) {
            const int pw = preview_due ? cfg.preview_width : 0;
            const int ph = preview_due ? cfg.preview_height : 0;
            // produce_full_rgba=false -> direct YUV420P broadcast + preview-sized SDL3 GPU YUV target!
            if (compositor_.compose(
                    frame_pts_us,
                    phone_online_.load(std::memory_order_acquire),
                    want_broadcast,
                    composed,
                    pw,
                    ph,
                    preview_due ? &preview_rgba : nullptr,
                    /*produce_full_rgba=*/false)) {
                program_frames_composed_.fetch_add(1ULL, std::memory_order_relaxed);
                if (want_broadcast && composed.yuv420p &&
                    broadcaster_.is_live() && broadcast_clock_active_.load(std::memory_order_acquire)) {
                    broadcaster_.push_video_yuv420p(std::move(composed.yuv420p), frame_pts_us);
                }
                if (preview_due && !preview_rgba.empty() && emit_cb_) {
                    const std::uint32_t pseq = preview_sent_seq_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
                    emit_cb_(encode_preview_frame_rgba(
                        pseq,
                        static_cast<std::uint16_t>(pw),
                        static_cast<std::uint16_t>(ph),
                        frame_pts_us,
                        preview_rgba));
                    last_preview_tp = now;
                }
            }
        }

        // Separate phone-only preview stream for the Phone Preview pane. It deliberately
        // bypasses the program compositor so the phone is never part of the Camera + Avatar frame.
        const bool phone_preview_due =
            cfg.preview_enabled &&
            (now - last_phone_preview_tp >= std::chrono::microseconds(1000000 / std::max(5, cfg.preview_fps))) &&
            (phone_preview_sent_seq_.load(std::memory_order_acquire) ==
             phone_preview_acked_seq_.load(std::memory_order_acquire));
        if (phone_preview_due && phone_preview_converter_) {
            std::shared_ptr<const AVFrame> phone_frame;
            std::uint64_t phone_gen = 0;
            {
                std::lock_guard<std::mutex> lock(phone_mutex_);
                phone_frame = phone_preview_frame_;
                phone_gen = phone_preview_frame_gen_;
            }
            if (phone_frame && phone_gen != last_phone_preview_gen &&
                phone_online_.load(std::memory_order_acquire)) {
                int out_w = 0;
                int out_h = 0;
                if (phone_preview_converter_->convert(
                        phone_frame.get(),
                        std::max(160, cfg.preview_width),
                        std::max(90, cfg.preview_height),
                        phone_preview_rgba,
                        out_w,
                        out_h) &&
                    emit_cb_) {
                    const std::uint32_t phone_seq =
                        phone_preview_sent_seq_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
                    const std::span<const std::byte> bytes(
                        reinterpret_cast<const std::byte*>(phone_preview_rgba.data()),
                        phone_preview_rgba.size());
                    emit_cb_(encode_phone_preview_frame_rgba(
                        phone_seq,
                        static_cast<std::uint16_t>(out_w),
                        static_cast<std::uint16_t>(out_h),
                        now_us,
                        bytes));
                    last_phone_preview_gen = phone_gen;
                    last_phone_preview_tp = now;
                }
            }
        }

        const auto stats_dt = std::chrono::duration<double>(now - last_stats_tp).count();
        if (stats_dt >= 0.5) {
            const auto c_now = program_frames_composed_.load(std::memory_order_relaxed);
            const auto p_now = phone_frames_decoded_.load(std::memory_order_relaxed);
            measured_program_fps_.store(static_cast<double>(c_now - last_composed_count) / stats_dt, std::memory_order_relaxed);
            measured_phone_fps_.store(static_cast<double>(p_now - last_phone_count) / stats_dt, std::memory_order_relaxed);
            last_composed_count = c_now;
            last_phone_count = p_now;
            last_stats_tp = now;
            emit_json(build_stats_json());
        }

        ++tick_idx;
        const auto next_tick =
            tick_anchor + std::chrono::microseconds((tick_idx * 1000000LL) / target_fps);
        const auto after = std::chrono::steady_clock::now();
        if (next_tick < after) {
            if (after - next_tick > std::chrono::milliseconds{100}) {
                tick_anchor = after;
                tick_idx = 0;
            }
        } else {
            const auto sleep_us = std::chrono::duration_cast<std::chrono::microseconds>(next_tick - after);
            platform::sleep_precise(sleep_us);
        }
    }
}

void StudioEngine::audio_loop() {
    constexpr auto kAudioStep = std::chrono::microseconds{21333}; // 1024 samples / 48000 Hz
    auto next_tick = std::chrono::steady_clock::now();
    std::vector<float> program_pcm;
    std::vector<float> monitor_pcm;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        const std::int64_t mixer_pts_us = mixer_.mix_frame(program_pcm, monitor_pcm, StudioAudioMixer::kFrameSamples);

        if (broadcaster_.is_live() && broadcast_clock_active_.load(std::memory_order_acquire)) {
            const std::uint64_t sample_idx =
                broadcast_audio_samples_.fetch_add(StudioAudioMixer::kFrameSamples, std::memory_order_acq_rel);
            const auto b_pts_us = static_cast<std::int64_t>((sample_idx * 1000000ULL) / StudioAudioMixer::kSampleRate);
            broadcaster_.push_audio_pcm_48k_stereo(program_pcm, b_pts_us);
        }

        bool send_monitor = false;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            send_monitor = program_cfg_.monitor_audio_enabled;
        }
        if (send_monitor && emit_cb_) {
            bool non_zero = false;
            for (std::size_t i = 0; i < monitor_pcm.size(); i += 8U) {
                if (std::fabs(monitor_pcm[i]) > 0.0005f) {
                    non_zero = true;
                    break;
                }
            }
            if (non_zero) {
                const std::uint32_t seq = out_seq_.fetch_add(1U, std::memory_order_relaxed);
                emit_cb_(encode_monitor_audio_pcm(seq, mixer_pts_us, monitor_pcm));
            }
        }

        next_tick += kAudioStep;
        const auto after = std::chrono::steady_clock::now();
        if (next_tick < after) {
            next_tick = after;
        } else {
            const auto sleep_us = std::chrono::duration_cast<std::chrono::microseconds>(next_tick - after);
            platform::sleep_precise(sleep_us);
        }
    }
}

} // namespace works::dreamteam::xiascreen::studio
