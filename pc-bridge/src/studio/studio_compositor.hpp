#pragma once

#include "native/ffmpeg_decoders.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

#ifdef XIASCREEN_HAS_STUDIO_SDL3
#include <SDL3/SDL.h>
#endif

namespace works::dreamteam::xiascreen::studio {

enum class LayerFit : std::uint8_t {
    Contain = 0, // Aspect-preserving fit inside box (letterbox/pillarbox)
    Cover = 1,   // Aspect-preserving fill with center crop
    Stretch = 2, // Fill box directly
};

struct LayerTransform {
    bool visible = true;
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;
    int z_index = 0;
    float opacity = 1.0f;
    LayerFit fit = LayerFit::Contain;
    bool mirror = false;
};

struct SceneConfig {
    LayerTransform background{.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 0, .opacity = 1.0f, .fit = LayerFit::Cover, .mirror = false};
    LayerTransform phone{.visible = true, .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f, .z_index = 10, .opacity = 1.0f, .fit = LayerFit::Contain, .mirror = false};
    LayerTransform camera{.visible = true, .x = 0.70f, .y = 0.62f, .w = 0.28f, .h = 0.35f, .z_index = 20, .opacity = 1.0f, .fit = LayerFit::Contain, .mirror = false};
    LayerTransform avatar{.visible = true, .x = 0.02f, .y = 0.60f, .w = 0.26f, .h = 0.38f, .z_index = 30, .opacity = 1.0f, .fit = LayerFit::Contain, .mirror = false};
    bool phone_offline_slate = true;
};

struct IntRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct LayerPlacement {
    IntRect src;
    IntRect dst;
};

// Pure aspect-ratio & crop math for any source orientation inside any destination box.
[[nodiscard]] LayerPlacement compute_layer_placement(
    int src_w,
    int src_h,
    int box_x,
    int box_y,
    int box_w,
    int box_h,
    LayerFit fit) noexcept;

enum class CompositorMode : std::uint8_t {
    Auto = 0,
    Gpu,
    Cpu,
};

struct ComposedFrame {
    int width = 0;
    int height = 0;
    std::int64_t pts_us = 0;
    // Populated only when produce_full_rgba == true (unit tests / full-res RGBA readback).
    std::vector<std::byte> rgba;
    // Tightly packed YUV420P planes for native H.264 encoder (direct YUV composition; zero full-frame RGBA roundtrip).
    native::AvFramePtr yuv420p;
};

// Multi-layer studio program compositor (Background, Phone, Camera cutout, Live2D avatar).
// - Latest-frame immutable snapshot design: phone updates move/refcount decoded AVFrames with ZERO pixel copy
//   or RGBA conversion on the decode thread; compose() snapshots pointers under a nanosecond lock and runs
//   entirely lock-free.
// - Broadcast YUV420P path composites directly in YUV space with cached pre-converted YUVA overlays
//   (static overlays incur zero per-frame scaling or colorspace work).
// - SDL3 GPU path owns init/use/destroy strictly on the render (main) thread and uses native SDL3 YUV
//   textures (NV12 / IYUV) rendered directly at preview resolution (e.g. 480x270) to avoid 1080p glReadPixels stalls.
class StudioCompositor {
public:
    explicit StudioCompositor(CompositorMode mode = CompositorMode::Auto);
    ~StudioCompositor();

    StudioCompositor(const StudioCompositor&) = delete;
    StudioCompositor& operator=(const StudioCompositor&) = delete;

    // Must be called on the thread that calls compose() (process main thread for SDL3 GPU).
    void init_render_thread();
    void shutdown_render_thread() noexcept;

    void configure(int program_width, int program_height);
    void set_scene(const SceneConfig& scene);
    [[nodiscard]] SceneConfig scene() const;

    // Zero-copy latest-frame phone update (moves owned decoded AVFrame directly; zero sws_scale on decode thread).
    void update_phone_avframe(native::AvFramePtr decoded_frame);
    // Clones refcounted AVFrame (wrapper for callers holding raw AVFrame*).
    void update_phone_frame(const AVFrame* decoded_frame);
    // Immediately clears any cached phone frame so a private screen never stays frozen on disconnect/stall.
    void clear_phone_frame();

    // Updates RGBA8888 or BGRA8888 overlay layer (0=background, 1=camera, 2=avatar) off-lock.
    void update_overlay_layer(
        std::uint8_t layer_id,
        int width,
        int height,
        bool is_bgra,
        std::span<const std::byte> pixels);
    void clear_overlay_layer(std::uint8_t layer_id);

    // Composites one program frame strictly on the render thread without holding state_mutex_ during work.
    // Set produce_full_rgba=false on the real-time 60 fps loop to bypass full-frame 1080p RGBA buffers completely.
    [[nodiscard]] bool compose(
        std::int64_t pts_us,
        bool phone_online,
        bool produce_yuv420p,
        ComposedFrame& out,
        int preview_w = 0,
        int preview_h = 0,
        std::vector<std::byte>* preview_rgba_out = nullptr,
        bool produce_full_rgba = true);

    [[nodiscard]] std::string active_backend() const;
    [[nodiscard]] int program_width() const noexcept;
    [[nodiscard]] int program_height() const noexcept;

private:
    struct RgbaSurface {
        int width = 0;
        int height = 0;
        std::vector<std::byte> rgba;
        std::uint64_t generation = 0;
    };

    struct FrameSnapshot {
        int program_w = 1920;
        int program_h = 1080;
        SceneConfig scene{};
        std::shared_ptr<const RgbaSurface> bg;
        std::shared_ptr<const AVFrame> phone_av;
        std::uint64_t phone_gen = 0;
        std::shared_ptr<const RgbaSurface> camera;
        std::shared_ptr<const RgbaSurface> avatar;
        bool has_phone_frame = false;
    };

    struct LayerCpuScaler {
        SwsContext* sws = nullptr;
        int src_w = 0;
        int src_h = 0;
        int dst_w = 0;
        int dst_h = 0;
        std::vector<std::uint8_t> scratch;
    };

    struct CachedYuvOverlay {
        std::uint64_t generation = 0;
        int src_x = 0;
        int src_y = 0;
        int src_w = 0;
        int src_h = 0;
        int dst_w = 0;
        int dst_h = 0;
        bool mirror = false;
        bool opaque_fill = false;
        bool all_opaque = false;
        bool all_transparent = false;
        std::vector<std::uint8_t> y;
        std::vector<std::uint8_t> u;
        std::vector<std::uint8_t> v;
        std::vector<std::uint8_t> a;    // full-res alpha (dst_w * dst_h)
        std::vector<std::uint8_t> a_uv; // half-res alpha ((dst_w/2) * (dst_h/2))
    };

    void set_backend_name(std::string name);
    void try_init_gpu_on_render_thread();
    void shutdown_gpu_on_render_thread() noexcept;

    // Direct YUV420P composition path (zero full-frame RGBA conversion).
    [[nodiscard]] bool compose_yuv420p_direct(
        const FrameSnapshot& snap,
        bool phone_online,
        std::int64_t pts_us,
        native::AvFramePtr& yuv_out);
    void blit_phone_to_yuv420p(
        const AVFrame* src,
        const LayerTransform& xf,
        AVFrame* dst_yuv,
        int dst_w,
        int dst_h);
    void draw_offline_slate_yuv420p(
        AVFrame* dst_yuv,
        int dst_w,
        int dst_h,
        const LayerTransform& xf);
    void blend_overlay_to_yuv420p(
        int cache_slot,
        const RgbaSurface& src,
        const LayerTransform& xf,
        bool opaque_fill,
        AVFrame* dst_yuv,
        int dst_w,
        int dst_h);

    // GPU SDL3 native YUV + RGBA target rendering (renders directly at target_w x target_h).
    [[nodiscard]] bool compose_gpu_target(
        const FrameSnapshot& snap,
        bool phone_online,
        int target_w,
        int target_h,
        std::vector<std::byte>& dst_rgba);

    // CPU RGBA fallback (used for full-res RGBA requests or preview-only CPU fallback).
    void ensure_phone_rgba_cache(const FrameSnapshot& snap);
    void compose_rgba_cpu(
        const FrameSnapshot& snap,
        bool phone_online,
        int target_w,
        int target_h,
        std::vector<std::byte>& dst_rgba);
    void blend_surface_cpu(
        int slot_idx,
        std::vector<std::byte>& dst_rgba,
        int dst_w,
        int dst_h,
        const RgbaSurface& src,
        const LayerTransform& transform,
        bool opaque_fill);
    void draw_offline_slate_cpu(
        std::vector<std::byte>& dst_rgba,
        int dst_w,
        int dst_h,
        const LayerTransform& transform);

    [[nodiscard]] bool convert_rgba_to_yuv420p(
        const std::vector<std::byte>& rgba,
        int w,
        int h,
        std::int64_t pts_us,
        native::AvFramePtr& yuv_out);
    [[nodiscard]] bool convert_yuv420p_to_preview_rgba(
        const AVFrame* yuv,
        int dst_w,
        int dst_h,
        std::vector<std::byte>& dst_rgba);
    [[nodiscard]] bool scale_rgba_preview(
        const std::vector<std::byte>& src_rgba,
        int src_w,
        int src_h,
        int dst_w,
        int dst_h,
        std::vector<std::byte>& dst_rgba);

    CompositorMode mode_ = CompositorMode::Auto;

    mutable std::mutex backend_mutex_;
    std::string backend_name_{"cpu_swscale"};

    // Short-lived state lock: ONLY guards config + shared_ptr swaps (nanoseconds; never held during compose/scale).
    mutable std::mutex state_mutex_;
    int program_w_ = 1920;
    int program_h_ = 1080;
    SceneConfig scene_{};
    std::shared_ptr<const RgbaSurface> bg_layer_;
    std::shared_ptr<const AVFrame> phone_av_;
    std::uint64_t phone_gen_ = 0;
    std::shared_ptr<const RgbaSurface> camera_layer_;
    std::shared_ptr<const RgbaSurface> avatar_layer_;
    bool has_phone_frame_ = false;
    std::uint64_t next_generation_ = 1;

    // Render-thread-only resources (no mutex needed).
    bool render_thread_initialized_ = false;
    LayerCpuScaler cpu_scalers_[4]{};
    CachedYuvOverlay yuv_overlay_cache_[3]{}; // 0=bg, 1=camera, 2=avatar

    // Render-thread-only phone YUV scaling scratch (used only when phone needs resize/crop/format conversion).
    SwsContext* phone_yuv_sws_ = nullptr;
    int phone_yuv_sws_sw_ = 0;
    int phone_yuv_sws_sh_ = 0;
    int phone_yuv_sws_dw_ = 0;
    int phone_yuv_sws_dh_ = 0;
    AVPixelFormat phone_yuv_sws_fmt_ = AV_PIX_FMT_NONE;
    native::AvFramePtr phone_yuv_scratch_;
    int phone_yuv_scratch_w_ = 0;
    int phone_yuv_scratch_h_ = 0;

    // Render-thread-only cached phone RGBA fallback (used only when CPU RGBA path runs).
    SwsContext* phone_rgba_sws_ = nullptr;
    int phone_rgba_sws_w_ = 0;
    int phone_rgba_sws_h_ = 0;
    AVPixelFormat phone_rgba_sws_fmt_ = AV_PIX_FMT_NONE;
    RgbaSurface phone_rgba_cache_{};

    SwsContext* yuv_sws_ = nullptr;
    int yuv_sws_w_ = 0;
    int yuv_sws_h_ = 0;

    SwsContext* preview_sws_ = nullptr;
    int preview_sws_sw_ = 0;
    int preview_sws_sh_ = 0;
    int preview_sws_dw_ = 0;
    int preview_sws_dh_ = 0;

    SwsContext* preview_yuv_sws_ = nullptr;
    int preview_yuv_sws_sw_ = 0;
    int preview_yuv_sws_sh_ = 0;
    int preview_yuv_sws_dw_ = 0;
    int preview_yuv_sws_dh_ = 0;

#ifdef XIASCREEN_HAS_STUDIO_SDL3
    bool gpu_ready_ = false;
    bool sdl_initialized_ = false;
    SDL_Window* sdl_window_ = nullptr;
    SDL_Renderer* sdl_renderer_ = nullptr;
    SDL_Texture* sdl_target_ = nullptr;
    int sdl_target_w_ = 0;
    int sdl_target_h_ = 0;
    SDL_Texture* sdl_layer_tex_[4] = {nullptr, nullptr, nullptr, nullptr};
    int sdl_layer_w_[4] = {0, 0, 0, 0};
    int sdl_layer_h_[4] = {0, 0, 0, 0};
    SDL_PixelFormat sdl_layer_fmt_[4] = {SDL_PIXELFORMAT_UNKNOWN, SDL_PIXELFORMAT_UNKNOWN, SDL_PIXELFORMAT_UNKNOWN, SDL_PIXELFORMAT_UNKNOWN};
    std::uint64_t sdl_layer_gen_[4] = {0, 0, 0, 0};
#endif
};

} // namespace works::dreamteam::xiascreen::studio
