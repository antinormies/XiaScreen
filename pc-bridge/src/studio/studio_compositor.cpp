#include "studio/studio_compositor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavutil/imgutils.h>
}

namespace works::dreamteam::xiascreen::studio {

namespace {

[[nodiscard]] int clamp_even(int v, int lo, int hi) noexcept {
    const int c = std::clamp(v, lo, hi);
    return (c & ~1);
}

[[nodiscard]] std::uint8_t clamp_u8(int v, int lo, int hi) noexcept {
    return static_cast<std::uint8_t>(std::clamp(v, lo, hi));
}

// BT.709 MPEG-range RGB -> YUV conversion matching encoder colorspace/range.
[[nodiscard]] inline std::uint8_t rgb_to_y709(int r, int g, int b) noexcept {
    return clamp_u8(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8), 16, 235);
}

[[nodiscard]] inline std::uint8_t rgb_to_u709(int r, int g, int b) noexcept {
    return clamp_u8(128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8), 16, 240);
}

[[nodiscard]] inline std::uint8_t rgb_to_v709(int r, int g, int b) noexcept {
    return clamp_u8(128 + ((112 * r - 102 * g - 10 * b + 128) >> 8), 16, 240);
}

void fill_backdrop_rgba_fast(std::vector<std::byte>& dst_rgba, int w, int h) {
    const std::size_t row_bytes = static_cast<std::size_t>(w) * 4U;
    dst_rgba.resize(row_bytes * static_cast<std::size_t>(h));
    if (w <= 0 || h <= 0) {
        return;
    }
    auto* px = reinterpret_cast<std::uint8_t*>(dst_rgba.data());
    for (int x = 0; x < w; ++x) {
        px[x * 4 + 0] = 16U;
        px[x * 4 + 1] = 21U;
        px[x * 4 + 2] = 31U;
        px[x * 4 + 3] = 255U;
    }
    for (int y = 1; y < h; ++y) {
        std::memcpy(px + static_cast<std::size_t>(y) * row_bytes, px, row_bytes);
    }
}

void fill_backdrop_yuv420p_fast(AVFrame* dst, int w, int h) noexcept {
    // Dark studio backdrop (#10151F -> BT.709 Y=34, U=133, V=125).
    for (int y = 0; y < h; ++y) {
        std::memset(dst->data[0] + y * dst->linesize[0], 34, static_cast<std::size_t>(w));
    }
    const int hw = w / 2;
    const int hh = h / 2;
    for (int y = 0; y < hh; ++y) {
        std::memset(dst->data[1] + y * dst->linesize[1], 133, static_cast<std::size_t>(hw));
        std::memset(dst->data[2] + y * dst->linesize[2], 125, static_cast<std::size_t>(hw));
    }
}

void av_frame_shared_deleter(const AVFrame* f) noexcept {
    AVFrame* mut = const_cast<AVFrame*>(f);
    av_frame_free(&mut);
}

} // namespace

LayerPlacement compute_layer_placement(
    int src_w,
    int src_h,
    int box_x,
    int box_y,
    int box_w,
    int box_h,
    LayerFit fit) noexcept {
    LayerPlacement out{};
    if (src_w <= 0 || src_h <= 0 || box_w <= 0 || box_h <= 0) {
        return out;
    }

    if (fit == LayerFit::Stretch) {
        out.src = {0, 0, src_w, src_h};
        out.dst = {box_x, box_y, box_w, box_h};
        return out;
    }

    const double src_aspect = static_cast<double>(src_w) / static_cast<double>(src_h);
    const double box_aspect = static_cast<double>(box_w) / static_cast<double>(box_h);

    if (fit == LayerFit::Contain) {
        out.src = {0, 0, src_w, src_h};
        int dw = box_w;
        int dh = box_h;
        if (src_aspect > box_aspect) {
            dh = std::max(1, static_cast<int>(std::llround(static_cast<double>(box_w) / src_aspect)));
        } else {
            dw = std::max(1, static_cast<int>(std::llround(static_cast<double>(box_h) * src_aspect)));
        }
        out.dst = {
            box_x + (box_w - dw) / 2,
            box_y + (box_h - dh) / 2,
            dw,
            dh,
        };
        return out;
    }

    // Cover: crop source to match box aspect ratio, draw filling entire destination box.
    out.dst = {box_x, box_y, box_w, box_h};
    int cw = src_w;
    int ch = src_h;
    if (src_aspect > box_aspect) {
        cw = std::max(1, static_cast<int>(std::llround(static_cast<double>(src_h) * box_aspect)));
    } else {
        ch = std::max(1, static_cast<int>(std::llround(static_cast<double>(src_w) / box_aspect)));
    }
    out.src = {
        (src_w - cw) / 2,
        (src_h - ch) / 2,
        cw,
        ch,
    };
    return out;
}

StudioCompositor::StudioCompositor(CompositorMode mode) : mode_(mode) {}

StudioCompositor::~StudioCompositor() {
    shutdown_render_thread();
    for (auto& sc : cpu_scalers_) {
        if (sc.sws) {
            sws_freeContext(sc.sws);
            sc.sws = nullptr;
        }
    }
    if (phone_yuv_sws_) sws_freeContext(phone_yuv_sws_);
    if (phone_rgba_sws_) sws_freeContext(phone_rgba_sws_);
    if (yuv_sws_) sws_freeContext(yuv_sws_);
    if (preview_sws_) sws_freeContext(preview_sws_);
    if (preview_yuv_sws_) sws_freeContext(preview_yuv_sws_);
}

void StudioCompositor::set_backend_name(std::string name) {
    std::lock_guard<std::mutex> lock(backend_mutex_);
    backend_name_ = std::move(name);
}

std::string StudioCompositor::active_backend() const {
    std::lock_guard<std::mutex> lock(backend_mutex_);
    return backend_name_;
}

int StudioCompositor::program_width() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return program_w_;
}

int StudioCompositor::program_height() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return program_h_;
}

void StudioCompositor::init_render_thread() {
    if (render_thread_initialized_) {
        return;
    }
    render_thread_initialized_ = true;
    if (mode_ != CompositorMode::Cpu) {
        try_init_gpu_on_render_thread();
    } else {
        set_backend_name("cpu_swscale");
    }
}

void StudioCompositor::shutdown_render_thread() noexcept {
    shutdown_gpu_on_render_thread();
    render_thread_initialized_ = false;
}

void StudioCompositor::try_init_gpu_on_render_thread() {
#ifdef XIASCREEN_HAS_STUDIO_SDL3
    const char* env_driver = std::getenv("SDL_VIDEODRIVER");
    if (env_driver && std::string_view(env_driver) == "dummy") {
        set_backend_name("cpu_swscale");
        return;
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    const char* disp = std::getenv("DISPLAY");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    if ((!disp || disp[0] == '\0') && (!wayland || wayland[0] == '\0')) {
        set_backend_name("cpu_swscale");
        return;
    }
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        set_backend_name("cpu_swscale");
        return;
    }
    sdl_initialized_ = true;
    sdl_window_ = SDL_CreateWindow("XiaScreenStudioOffscreen", 64, 64, SDL_WINDOW_HIDDEN);
    if (!sdl_window_) {
        shutdown_gpu_on_render_thread();
        return;
    }
    sdl_renderer_ = SDL_CreateRenderer(sdl_window_, nullptr);
    if (!sdl_renderer_) {
        shutdown_gpu_on_render_thread();
        return;
    }
    const char* rname = SDL_GetRendererName(sdl_renderer_);
    if (!rname || std::string_view(rname) == "software") {
        shutdown_gpu_on_render_thread();
        return;
    }

    // Smoke-test render-target + readback on this render thread before advertising GPU readiness.
    SDL_Texture* probe_target = SDL_CreateTexture(
        sdl_renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 32, 32);
    if (!probe_target || !SDL_SetRenderTarget(sdl_renderer_, probe_target)) {
        if (probe_target) SDL_DestroyTexture(probe_target);
        shutdown_gpu_on_render_thread();
        return;
    }
    SDL_SetRenderDrawColor(sdl_renderer_, 16, 21, 31, 255);
    SDL_RenderClear(sdl_renderer_);
    SDL_Surface* read_surf = SDL_RenderReadPixels(sdl_renderer_, nullptr);
    SDL_SetRenderTarget(sdl_renderer_, nullptr);
    SDL_DestroyTexture(probe_target);
    if (!read_surf) {
        shutdown_gpu_on_render_thread();
        return;
    }
    SDL_DestroySurface(read_surf);

    gpu_ready_ = true;
    set_backend_name(std::string("gpu_sdl3_") + rname);
#else
    set_backend_name("cpu_swscale");
#endif
}

void StudioCompositor::shutdown_gpu_on_render_thread() noexcept {
#ifdef XIASCREEN_HAS_STUDIO_SDL3
    for (int i = 0; i < 4; ++i) {
        if (sdl_layer_tex_[i]) {
            SDL_DestroyTexture(sdl_layer_tex_[i]);
            sdl_layer_tex_[i] = nullptr;
        }
        sdl_layer_w_[i] = 0;
        sdl_layer_h_[i] = 0;
        sdl_layer_fmt_[i] = SDL_PIXELFORMAT_UNKNOWN;
        sdl_layer_gen_[i] = 0;
    }
    if (sdl_target_) {
        SDL_DestroyTexture(sdl_target_);
        sdl_target_ = nullptr;
    }
    sdl_target_w_ = 0;
    sdl_target_h_ = 0;
    if (sdl_renderer_) {
        SDL_DestroyRenderer(sdl_renderer_);
        sdl_renderer_ = nullptr;
    }
    if (sdl_window_) {
        SDL_DestroyWindow(sdl_window_);
        sdl_window_ = nullptr;
    }
    if (sdl_initialized_) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        sdl_initialized_ = false;
    }
    gpu_ready_ = false;
#endif
    set_backend_name("cpu_swscale");
}

void StudioCompositor::configure(int program_width, int program_height) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    program_w_ = clamp_even(program_width, 320, 3840);
    program_h_ = clamp_even(program_height, 240, 3840);
}

void StudioCompositor::set_scene(const SceneConfig& scene) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    scene_ = scene;
}

SceneConfig StudioCompositor::scene() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return scene_;
}

void StudioCompositor::update_phone_avframe(native::AvFramePtr decoded_frame) {
    if (!decoded_frame || decoded_frame->width <= 0 || decoded_frame->height <= 0) {
        return;
    }
    // Zero-copy refcounted handoff: ZERO pixel copy, ZERO sws_scale, ZERO RGBA allocation on decode thread!
    std::shared_ptr<const AVFrame> shared(decoded_frame.release(), &av_frame_shared_deleter);
    std::lock_guard<std::mutex> lock(state_mutex_);
    phone_av_ = std::move(shared);
    phone_gen_ = next_generation_++;
    has_phone_frame_ = true;
}

void StudioCompositor::update_phone_frame(const AVFrame* decoded_frame) {
    if (!decoded_frame || decoded_frame->width <= 0 || decoded_frame->height <= 0) {
        return;
    }
    native::AvFramePtr cloned(av_frame_clone(decoded_frame));
    if (!cloned) {
        return;
    }
    update_phone_avframe(std::move(cloned));
}

void StudioCompositor::clear_phone_frame() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    has_phone_frame_ = false;
    phone_av_.reset();
    phone_gen_ = next_generation_++;
}

void StudioCompositor::update_overlay_layer(
    std::uint8_t layer_id,
    int width,
    int height,
    bool is_bgra,
    std::span<const std::byte> pixels) {
    if (width <= 0 || height <= 0 || layer_id > 2U) {
        return;
    }
    const std::size_t expected = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
    if (pixels.size() < expected) {
        return;
    }

    auto next = std::make_shared<RgbaSurface>();
    next->width = width;
    next->height = height;
    next->rgba.resize(expected);
    if (!is_bgra) {
        std::memcpy(next->rgba.data(), pixels.data(), expected);
    } else {
        const auto* src = reinterpret_cast<const std::uint8_t*>(pixels.data());
        auto* dst = reinterpret_cast<std::uint8_t*>(next->rgba.data());
        for (std::size_t i = 0; i < expected; i += 4U) {
            dst[i + 0U] = src[i + 2U];
            dst[i + 1U] = src[i + 1U];
            dst[i + 2U] = src[i + 0U];
            dst[i + 3U] = src[i + 3U];
        }
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    next->generation = next_generation_++;
    if (layer_id == 0U) bg_layer_ = std::move(next);
    else if (layer_id == 1U) camera_layer_ = std::move(next);
    else if (layer_id == 2U) avatar_layer_ = std::move(next);
}

void StudioCompositor::clear_overlay_layer(std::uint8_t layer_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (layer_id == 0U) bg_layer_.reset();
    else if (layer_id == 1U) camera_layer_.reset();
    else if (layer_id == 2U) avatar_layer_.reset();
    else return;
    ++next_generation_;
}

// ---------- Direct YUV420P Program Composition (zero full-frame 1080p RGBA!) ----------

void StudioCompositor::blit_phone_to_yuv420p(
    const AVFrame* src,
    const LayerTransform& xf,
    AVFrame* dst_yuv,
    int dst_w,
    int dst_h) {
    if (!src || !xf.visible || xf.opacity <= 0.001f || src->width <= 0 || src->height <= 0) {
        return;
    }
    const int bx = static_cast<int>(std::llround(xf.x * static_cast<float>(dst_w)));
    const int by = static_cast<int>(std::llround(xf.y * static_cast<float>(dst_h)));
    const int bw = std::max(2, static_cast<int>(std::llround(xf.w * static_cast<float>(dst_w))));
    const int bh = std::max(2, static_cast<int>(std::llround(xf.h * static_cast<float>(dst_h))));
    const LayerPlacement p = compute_layer_placement(src->width, src->height, bx, by, bw, bh, xf.fit);
    if (p.dst.w < 2 || p.dst.h < 2 || p.src.w < 2 || p.src.h < 2) {
        return;
    }

    const auto src_fmt = static_cast<AVPixelFormat>(src->format);
    const bool is_420p = (src_fmt == AV_PIX_FMT_YUV420P || src_fmt == AV_PIX_FMT_YUVJ420P);
    const bool is_nv12 = (src_fmt == AV_PIX_FMT_NV12);

    // Align placement to even pixel coordinates for clean 4:2:0 chroma alignment.
    const int sx_off = p.src.x & ~1;
    const int sy_off = p.src.y & ~1;
    const int sw_even = std::max(2, std::min(p.src.w & ~1, (src->width - sx_off) & ~1));
    const int sh_even = std::max(2, std::min(p.src.h & ~1, (src->height - sy_off) & ~1));
    const int dx_pos = p.dst.x & ~1;
    const int dy_pos = p.dst.y & ~1;
    const int dw_even = std::max(2, p.dst.w & ~1);
    const int dh_even = std::max(2, p.dst.h & ~1);

    const int x0 = std::max(0, dx_pos) & ~1;
    const int y0 = std::max(0, dy_pos) & ~1;
    const int x1 = std::min(dst_w, dx_pos + dw_even) & ~1;
    const int y1 = std::min(dst_h, dy_pos + dh_even) & ~1;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    const int vis_w = x1 - x0;
    const int vis_h = y1 - y0;
    const int vis_off_x = x0 - dx_pos;
    const int vis_off_y = y0 - dy_pos;
    const bool exact_1to1 = (sw_even == dw_even && sh_even == dh_even);
    const bool opaque = (xf.opacity >= 0.999f);

    // Fastest zero-conversion 1:1 unmirrored opaque path (e.g. 1920x1080 phone -> 1920x1080 broadcast!).
    if (exact_1to1 && opaque && !xf.mirror && (is_420p || is_nv12)) {
        const int src_x0 = sx_off + vis_off_x;
        const int src_y0 = sy_off + vis_off_y;
        const int copy_w = std::min(vis_w, src->width - src_x0) & ~1;
        const int copy_h = std::min(vis_h, src->height - src_y0) & ~1;
        if (copy_w <= 0 || copy_h <= 0) return;

        // Luma plane direct row memcpy.
        for (int y = 0; y < copy_h; ++y) {
            std::memcpy(
                dst_yuv->data[0] + (y0 + y) * dst_yuv->linesize[0] + x0,
                src->data[0] + (src_y0 + y) * src->linesize[0] + src_x0,
                static_cast<std::size_t>(copy_w));
        }
        const int cx0 = x0 >> 1;
        const int cy0 = y0 >> 1;
        const int scx0 = src_x0 >> 1;
        const int scy0 = src_y0 >> 1;
        const int cw = copy_w >> 1;
        const int ch = copy_h >> 1;
        if (is_420p) {
            for (int y = 0; y < ch; ++y) {
                std::memcpy(
                    dst_yuv->data[1] + (cy0 + y) * dst_yuv->linesize[1] + cx0,
                    src->data[1] + (scy0 + y) * src->linesize[1] + scx0,
                    static_cast<std::size_t>(cw));
                std::memcpy(
                    dst_yuv->data[2] + (cy0 + y) * dst_yuv->linesize[2] + cx0,
                    src->data[2] + (scy0 + y) * src->linesize[2] + scx0,
                    static_cast<std::size_t>(cw));
            }
        } else {
            // NV12 interleaved UV -> planar U & V (VA-API zero-RGBA fast deinterleave).
            for (int y = 0; y < ch; ++y) {
                const std::uint8_t* uv = src->data[1] + (scy0 + y) * src->linesize[1] + scx0 * 2;
                std::uint8_t* du = dst_yuv->data[1] + (cy0 + y) * dst_yuv->linesize[1] + cx0;
                std::uint8_t* dv = dst_yuv->data[2] + (cy0 + y) * dst_yuv->linesize[2] + cx0;
                for (int x = 0; x < cw; ++x) {
                    du[x] = uv[x * 2];
                    dv[x] = uv[x * 2 + 1];
                }
            }
        }
        return;
    }

    // General scaled/cropped/mirrored YUV path via cached sws_scale directly into YUV420P scratch.
    if (!phone_yuv_sws_ || phone_yuv_sws_sw_ != sw_even || phone_yuv_sws_sh_ != sh_even ||
        phone_yuv_sws_dw_ != dw_even || phone_yuv_sws_dh_ != dh_even || phone_yuv_sws_fmt_ != src_fmt) {
        if (phone_yuv_sws_) sws_freeContext(phone_yuv_sws_);
        phone_yuv_sws_ = sws_getContext(
            sw_even, sh_even, src_fmt,
            dw_even, dh_even, AV_PIX_FMT_YUV420P,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        phone_yuv_sws_sw_ = sw_even;
        phone_yuv_sws_sh_ = sh_even;
        phone_yuv_sws_dw_ = dw_even;
        phone_yuv_sws_dh_ = dh_even;
        phone_yuv_sws_fmt_ = src_fmt;
    }
    if (!phone_yuv_sws_) {
        return;
    }

    if (!phone_yuv_scratch_ || phone_yuv_scratch_w_ != dw_even || phone_yuv_scratch_h_ != dh_even) {
        phone_yuv_scratch_.reset(av_frame_alloc());
        if (!phone_yuv_scratch_) return;
        phone_yuv_scratch_->format = AV_PIX_FMT_YUV420P;
        phone_yuv_scratch_->width = dw_even;
        phone_yuv_scratch_->height = dh_even;
        if (av_frame_get_buffer(phone_yuv_scratch_.get(), 32) < 0) {
            phone_yuv_scratch_.reset();
            return;
        }
        phone_yuv_scratch_w_ = dw_even;
        phone_yuv_scratch_h_ = dh_even;
    }

    // Build cropped plane pointers for YUV420P / NV12 / packed sources.
    const uint8_t* src_planes[4] = {nullptr, nullptr, nullptr, nullptr};
    int src_strides[4] = {src->linesize[0], src->linesize[1], src->linesize[2], src->linesize[3]};
    if (is_420p) {
        src_planes[0] = src->data[0] + sy_off * src->linesize[0] + sx_off;
        src_planes[1] = src->data[1] + (sy_off >> 1) * src->linesize[1] + (sx_off >> 1);
        src_planes[2] = src->data[2] + (sy_off >> 1) * src->linesize[2] + (sx_off >> 1);
    } else if (is_nv12) {
        src_planes[0] = src->data[0] + sy_off * src->linesize[0] + sx_off;
        src_planes[1] = src->data[1] + (sy_off >> 1) * src->linesize[1] + sx_off;
    } else {
        // Fallback: uncropped plane base for uncommon pixel formats.
        for (int i = 0; i < 4; ++i) src_planes[i] = src->data[i];
    }

    sws_scale(
        phone_yuv_sws_,
        src_planes,
        src_strides,
        0,
        sh_even,
        phone_yuv_scratch_->data,
        phone_yuv_scratch_->linesize);

    const std::uint32_t op256 = static_cast<std::uint32_t>(std::lround(std::clamp(xf.opacity, 0.0f, 1.0f) * 256.0f));
    if (op256 >= 255U && !xf.mirror) {
        for (int y = 0; y < vis_h; ++y) {
            std::memcpy(
                dst_yuv->data[0] + (y0 + y) * dst_yuv->linesize[0] + x0,
                phone_yuv_scratch_->data[0] + (vis_off_y + y) * phone_yuv_scratch_->linesize[0] + vis_off_x,
                static_cast<std::size_t>(vis_w));
        }
        const int cw = vis_w >> 1;
        const int ch = vis_h >> 1;
        const int cx0 = x0 >> 1;
        const int cy0 = y0 >> 1;
        const int scx = vis_off_x >> 1;
        const int scy = vis_off_y >> 1;
        for (int y = 0; y < ch; ++y) {
            std::memcpy(
                dst_yuv->data[1] + (cy0 + y) * dst_yuv->linesize[1] + cx0,
                phone_yuv_scratch_->data[1] + (scy + y) * phone_yuv_scratch_->linesize[1] + scx,
                static_cast<std::size_t>(cw));
            std::memcpy(
                dst_yuv->data[2] + (cy0 + y) * dst_yuv->linesize[2] + cx0,
                phone_yuv_scratch_->data[2] + (scy + y) * phone_yuv_scratch_->linesize[2] + scx,
                static_cast<std::size_t>(cw));
        }
        return;
    }

    const std::uint32_t inv = 256U - op256;
    for (int y = 0; y < vis_h; ++y) {
        const std::uint8_t* sy_row = phone_yuv_scratch_->data[0] + (vis_off_y + y) * phone_yuv_scratch_->linesize[0];
        std::uint8_t* dy_row = dst_yuv->data[0] + (y0 + y) * dst_yuv->linesize[0] + x0;
        for (int x = 0; x < vis_w; ++x) {
            const int sx = xf.mirror ? (dw_even - 1 - (vis_off_x + x)) : (vis_off_x + x);
            dy_row[x] = (op256 >= 255U)
                            ? sy_row[sx]
                            : static_cast<std::uint8_t>((sy_row[sx] * op256 + dy_row[x] * inv + 128U) >> 8U);
        }
    }
    const int cw = vis_w >> 1;
    const int ch = vis_h >> 1;
    const int dhw = dw_even >> 1;
    for (int y = 0; y < ch; ++y) {
        const std::uint8_t* su_row = phone_yuv_scratch_->data[1] + ((vis_off_y >> 1) + y) * phone_yuv_scratch_->linesize[1];
        const std::uint8_t* sv_row = phone_yuv_scratch_->data[2] + ((vis_off_y >> 1) + y) * phone_yuv_scratch_->linesize[2];
        std::uint8_t* du_row = dst_yuv->data[1] + ((y0 >> 1) + y) * dst_yuv->linesize[1] + (x0 >> 1);
        std::uint8_t* dv_row = dst_yuv->data[2] + ((y0 >> 1) + y) * dst_yuv->linesize[2] + (x0 >> 1);
        for (int x = 0; x < cw; ++x) {
            const int sx = xf.mirror ? (dhw - 1 - ((vis_off_x >> 1) + x)) : ((vis_off_x >> 1) + x);
            du_row[x] = (op256 >= 255U)
                            ? su_row[sx]
                            : static_cast<std::uint8_t>((su_row[sx] * op256 + du_row[x] * inv + 128U) >> 8U);
            dv_row[x] = (op256 >= 255U)
                            ? sv_row[sx]
                            : static_cast<std::uint8_t>((sv_row[sx] * op256 + dv_row[x] * inv + 128U) >> 8U);
        }
    }
}

void StudioCompositor::draw_offline_slate_yuv420p(
    AVFrame* dst_yuv,
    int dst_w,
    int dst_h,
    const LayerTransform& xf) {
    if (!xf.visible) {
        return;
    }
    const int bx = static_cast<int>(std::llround(xf.x * static_cast<float>(dst_w)));
    const int by = static_cast<int>(std::llround(xf.y * static_cast<float>(dst_h)));
    const int bw = std::max(2, static_cast<int>(std::llround(xf.w * static_cast<float>(dst_w))));
    const int bh = std::max(2, static_cast<int>(std::llround(xf.h * static_cast<float>(dst_h))));

    const int x0 = std::max(0, bx) & ~1;
    const int y0 = std::max(0, by) & ~1;
    const int x1 = std::min(dst_w, bx + bw) & ~1;
    const int y1 = std::min(dst_h, by + bh) & ~1;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    const int vis_w = x1 - x0;

    // Interior #131926 -> Y=37, U=135, V=124; border #2E3D59 -> Y=67, U=143, V=119.
    for (int y = y0; y < y1; ++y) {
        const bool border_y = (y - by) < 3 || (by + bh - 1 - y) < 3;
        std::uint8_t* yrow = dst_yuv->data[0] + y * dst_yuv->linesize[0] + x0;
        if (border_y) {
            std::memset(yrow, 67, static_cast<std::size_t>(vis_w));
        } else {
            std::memset(yrow, 37, static_cast<std::size_t>(vis_w));
            for (int x = x0; x < std::min(x1, bx + 3); ++x) yrow[x - x0] = 67U;
            for (int x = std::max(x0, bx + bw - 3); x < x1; ++x) yrow[x - x0] = 67U;
        }
    }
    const int cx0 = x0 >> 1;
    const int cy0 = y0 >> 1;
    const int cx1 = x1 >> 1;
    const int cy1 = y1 >> 1;
    const int cw = cx1 - cx0;
    for (int cy = cy0; cy < cy1; ++cy) {
        const bool border_y = (cy * 2 - by) < 3 || (by + bh - 1 - cy * 2) < 3;
        std::memset(dst_yuv->data[1] + cy * dst_yuv->linesize[1] + cx0, border_y ? 143 : 135, static_cast<std::size_t>(cw));
        std::memset(dst_yuv->data[2] + cy * dst_yuv->linesize[2] + cx0, border_y ? 119 : 124, static_cast<std::size_t>(cw));
    }
}

void StudioCompositor::blend_overlay_to_yuv420p(
    int cache_slot,
    const RgbaSurface& src,
    const LayerTransform& xf,
    bool opaque_fill,
    AVFrame* dst_yuv,
    int dst_w,
    int dst_h) {
    if (!xf.visible || src.width <= 0 || src.height <= 0 || src.rgba.empty() || xf.opacity <= 0.001f) {
        return;
    }

    const int bx = static_cast<int>(std::llround(xf.x * static_cast<float>(dst_w)));
    const int by = static_cast<int>(std::llround(xf.y * static_cast<float>(dst_h)));
    const int bw = std::max(2, static_cast<int>(std::llround(xf.w * static_cast<float>(dst_w))));
    const int bh = std::max(2, static_cast<int>(std::llround(xf.h * static_cast<float>(dst_h))));
    const LayerPlacement p = compute_layer_placement(src.width, src.height, bx, by, bw, bh, xf.fit);
    const int ow = std::max(2, p.dst.w & ~1);
    const int oh = std::max(2, p.dst.h & ~1);
    const int dx_pos = p.dst.x & ~1;
    const int dy_pos = p.dst.y & ~1;

    const int x0 = std::max(0, dx_pos) & ~1;
    const int y0 = std::max(0, dy_pos) & ~1;
    const int x1 = std::min(dst_w, dx_pos + ow) & ~1;
    const int y1 = std::min(dst_h, dy_pos + oh) & ~1;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    auto& cache = yuv_overlay_cache_[cache_slot];
    const bool cache_hit =
        cache.generation == src.generation &&
        cache.src_x == p.src.x && cache.src_y == p.src.y &&
        cache.src_w == p.src.w && cache.src_h == p.src.h &&
        cache.dst_w == ow && cache.dst_h == oh &&
        cache.mirror == xf.mirror && cache.opaque_fill == opaque_fill;

    if (!cache_hit) {
        // Scale RGBA once (or zero-copy 1:1) and pre-convert into cached BT.709 YUVA planes.
        const std::uint8_t* rgba_ptr = nullptr;
        int rgba_stride_px = 0;

        if (p.src.w == ow && p.src.h == oh) {
            rgba_ptr = reinterpret_cast<const std::uint8_t*>(src.rgba.data()) +
                       (static_cast<std::size_t>(p.src.y) * static_cast<std::size_t>(src.width) +
                        static_cast<std::size_t>(p.src.x)) *
                           4U;
            rgba_stride_px = src.width;
        } else {
            auto& scaler = cpu_scalers_[cache_slot & 3];
            if (!scaler.sws || scaler.src_w != p.src.w || scaler.src_h != p.src.h ||
                scaler.dst_w != ow || scaler.dst_h != oh) {
                if (scaler.sws) sws_freeContext(scaler.sws);
                scaler.sws = sws_getContext(
                    p.src.w, p.src.h, AV_PIX_FMT_RGBA,
                    ow, oh, AV_PIX_FMT_RGBA,
                    SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                scaler.src_w = p.src.w;
                scaler.src_h = p.src.h;
                scaler.dst_w = ow;
                scaler.dst_h = oh;
            }
            if (!scaler.sws) return;
            const std::size_t need = static_cast<std::size_t>(ow) * static_cast<std::size_t>(oh) * 4U;
            if (scaler.scratch.size() < need) scaler.scratch.resize(need);
            const std::uint8_t* sb = reinterpret_cast<const std::uint8_t*>(src.rgba.data()) +
                                     (static_cast<std::size_t>(p.src.y) * static_cast<std::size_t>(src.width) +
                                      static_cast<std::size_t>(p.src.x)) *
                                         4U;
            const uint8_t* sp[4] = {sb, nullptr, nullptr, nullptr};
            int ss[4] = {src.width * 4, 0, 0, 0};
            uint8_t* dp[4] = {scaler.scratch.data(), nullptr, nullptr, nullptr};
            int ds[4] = {ow * 4, 0, 0, 0};
            sws_scale(scaler.sws, sp, ss, 0, p.src.h, dp, ds);
            rgba_ptr = scaler.scratch.data();
            rgba_stride_px = ow;
        }

        const std::size_t npix = static_cast<std::size_t>(ow) * static_cast<std::size_t>(oh);
        const std::size_t nc = static_cast<std::size_t>(ow / 2) * static_cast<std::size_t>(oh / 2);
        cache.y.resize(npix);
        cache.u.resize(nc);
        cache.v.resize(nc);
        cache.a.resize(npix);
        cache.a_uv.resize(nc);

        bool all_opaque = true;
        bool all_transparent = true;

        for (int y = 0; y < oh; ++y) {
            const std::uint8_t* srow = rgba_ptr + static_cast<std::size_t>(y) * static_cast<std::size_t>(rgba_stride_px) * 4U;
            std::uint8_t* yrow = cache.y.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(ow);
            std::uint8_t* arow = cache.a.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(ow);
            for (int x = 0; x < ow; ++x) {
                const int sx = xf.mirror ? (ow - 1 - x) : x;
                const std::uint8_t* px = srow + static_cast<std::size_t>(sx) * 4U;
                const std::uint8_t alpha = opaque_fill ? 255U : px[3];
                yrow[x] = rgb_to_y709(px[0], px[1], px[2]);
                arow[x] = alpha;
                if (alpha < 255U) all_opaque = false;
                if (alpha > 0U) all_transparent = false;
            }
        }

        const int chw = ow >> 1;
        const int chh = oh >> 1;
        for (int cy = 0; cy < chh; ++cy) {
            const std::uint8_t* r0 = rgba_ptr + static_cast<std::size_t>(cy * 2) * static_cast<std::size_t>(rgba_stride_px) * 4U;
            const std::uint8_t* r1 = rgba_ptr + static_cast<std::size_t>(cy * 2 + 1) * static_cast<std::size_t>(rgba_stride_px) * 4U;
            std::uint8_t* urow = cache.u.data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(chw);
            std::uint8_t* vrow = cache.v.data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(chw);
            std::uint8_t* auvrow = cache.a_uv.data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(chw);
            for (int cx = 0; cx < chw; ++cx) {
                const int sx0 = xf.mirror ? (ow - 1 - (cx * 2)) : (cx * 2);
                const int sx1 = xf.mirror ? (ow - 1 - (cx * 2 + 1)) : (cx * 2 + 1);
                const std::uint8_t* p00 = r0 + static_cast<std::size_t>(sx0) * 4U;
                const std::uint8_t* p01 = r0 + static_cast<std::size_t>(sx1) * 4U;
                const std::uint8_t* p10 = r1 + static_cast<std::size_t>(sx0) * 4U;
                const std::uint8_t* p11 = r1 + static_cast<std::size_t>(sx1) * 4U;
                const int r = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
                const int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
                const int b = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
                urow[cx] = rgb_to_u709(r, g, b);
                vrow[cx] = rgb_to_v709(r, g, b);
                auvrow[cx] = opaque_fill
                                 ? 255U
                                 : static_cast<std::uint8_t>((p00[3] + p01[3] + p10[3] + p11[3] + 2) >> 2);
            }
        }

        cache.generation = src.generation;
        cache.src_x = p.src.x;
        cache.src_y = p.src.y;
        cache.src_w = p.src.w;
        cache.src_h = p.src.h;
        cache.dst_w = ow;
        cache.dst_h = oh;
        cache.mirror = xf.mirror;
        cache.opaque_fill = opaque_fill;
        cache.all_opaque = all_opaque;
        cache.all_transparent = all_transparent;
    }

    if (cache.all_transparent) {
        return;
    }

    const int vis_w = x1 - x0;
    const int vis_h = y1 - y0;
    const int ox = x0 - dx_pos;
    const int oy = y0 - dy_pos;
    const std::uint32_t op256 = static_cast<std::uint32_t>(std::lround(std::clamp(xf.opacity, 0.0f, 1.0f) * 256.0f));

    if (cache.all_opaque && op256 >= 255U) {
        // Ultra-fast opaque row memcpy directly into YUV420P planes.
        for (int y = 0; y < vis_h; ++y) {
            std::memcpy(
                dst_yuv->data[0] + (y0 + y) * dst_yuv->linesize[0] + x0,
                cache.y.data() + static_cast<std::size_t>(oy + y) * static_cast<std::size_t>(ow) + static_cast<std::size_t>(ox),
                static_cast<std::size_t>(vis_w));
        }
        const int cw = vis_w >> 1;
        const int ch = vis_h >> 1;
        const int chw = ow >> 1;
        const int cx0 = x0 >> 1;
        const int cy0 = y0 >> 1;
        const int cox = ox >> 1;
        const int coy = oy >> 1;
        for (int cy = 0; cy < ch; ++cy) {
            const std::size_t soff = static_cast<std::size_t>(coy + cy) * static_cast<std::size_t>(chw) + static_cast<std::size_t>(cox);
            std::memcpy(dst_yuv->data[1] + (cy0 + cy) * dst_yuv->linesize[1] + cx0, cache.u.data() + soff, static_cast<std::size_t>(cw));
            std::memcpy(dst_yuv->data[2] + (cy0 + cy) * dst_yuv->linesize[2] + cx0, cache.v.data() + soff, static_cast<std::size_t>(cw));
        }
        return;
    }

    // Alpha-blended YUV overlay (touches ONLY the overlay bounding box!).
    for (int y = 0; y < vis_h; ++y) {
        const std::size_t soff = static_cast<std::size_t>(oy + y) * static_cast<std::size_t>(ow) + static_cast<std::size_t>(ox);
        const std::uint8_t* sy = cache.y.data() + soff;
        const std::uint8_t* sa_row = cache.a.data() + soff;
        std::uint8_t* dy = dst_yuv->data[0] + (y0 + y) * dst_yuv->linesize[0] + x0;
        for (int x = 0; x < vis_w; ++x) {
            const std::uint32_t a = (static_cast<std::uint32_t>(sa_row[x]) * op256) >> 8U;
            if (a == 0U) continue;
            if (a >= 255U) {
                dy[x] = sy[x];
            } else {
                const std::uint32_t inv = 256U - a;
                dy[x] = static_cast<std::uint8_t>((sy[x] * a + dy[x] * inv + 128U) >> 8U);
            }
        }
    }

    const int cw = vis_w >> 1;
    const int ch = vis_h >> 1;
    const int chw = ow >> 1;
    const int cx0 = x0 >> 1;
    const int cy0 = y0 >> 1;
    const int cox = ox >> 1;
    const int coy = oy >> 1;
    for (int cy = 0; cy < ch; ++cy) {
        const std::size_t soff = static_cast<std::size_t>(coy + cy) * static_cast<std::size_t>(chw) + static_cast<std::size_t>(cox);
        const std::uint8_t* su = cache.u.data() + soff;
        const std::uint8_t* sv = cache.v.data() + soff;
        const std::uint8_t* sau = cache.a_uv.data() + soff;
        std::uint8_t* du = dst_yuv->data[1] + (cy0 + cy) * dst_yuv->linesize[1] + cx0;
        std::uint8_t* dv = dst_yuv->data[2] + (cy0 + cy) * dst_yuv->linesize[2] + cx0;
        for (int cx = 0; cx < cw; ++cx) {
            const std::uint32_t a = (static_cast<std::uint32_t>(sau[cx]) * op256) >> 8U;
            if (a == 0U) continue;
            if (a >= 255U) {
                du[cx] = su[cx];
                dv[cx] = sv[cx];
            } else {
                const std::uint32_t inv = 256U - a;
                du[cx] = static_cast<std::uint8_t>((su[cx] * a + du[cx] * inv + 128U) >> 8U);
                dv[cx] = static_cast<std::uint8_t>((sv[cx] * a + dv[cx] * inv + 128U) >> 8U);
            }
        }
    }
}

bool StudioCompositor::compose_yuv420p_direct(
    const FrameSnapshot& snap,
    bool phone_online,
    std::int64_t pts_us,
    native::AvFramePtr& yuv_out) {
    native::AvFramePtr frame(av_frame_alloc());
    if (!frame) return false;
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = snap.program_w;
    frame->height = snap.program_h;
    frame->pts = pts_us;
    frame->colorspace = AVCOL_SPC_BT709;
    frame->color_range = AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(frame.get(), 32) < 0) {
        return false;
    }

    struct LayerEntry {
        int cache_slot; // 0=bg, 1=camera, 2=avatar, -1=phone
        const RgbaSurface* rgba;
        const LayerTransform* xf;
        bool is_phone;
        bool opaque;
    };
    std::array<LayerEntry, 4> layers = {{
        {0, snap.bg.get(), &snap.scene.background, false, true},
        {-1, nullptr, &snap.scene.phone, true, true},
        {1, snap.camera.get(), &snap.scene.camera, false, false},
        {2, snap.avatar.get(), &snap.scene.avatar, false, false},
    }};
    std::stable_sort(layers.begin(), layers.end(), [](const LayerEntry& a, const LayerEntry& b) {
        return a.xf->z_index < b.xf->z_index;
    });

    // Skip backdrop memset when a full-canvas opaque layer already fills every pixel.
    bool full_covered = false;
    for (const auto& item : layers) {
        if (!item.opaque || !item.xf->visible || item.xf->opacity < 0.999f) continue;
        if (item.xf->x <= 0.0001f && item.xf->y <= 0.0001f &&
            item.xf->x + item.xf->w >= 0.9999f && item.xf->y + item.xf->h >= 0.9999f) {
            if (item.is_phone) {
                if (phone_online && snap.has_phone_frame && snap.phone_av) {
                    const LayerPlacement p = compute_layer_placement(
                        snap.phone_av->width, snap.phone_av->height, 0, 0, snap.program_w, snap.program_h, item.xf->fit);
                    if (p.dst.x <= 0 && p.dst.y <= 0 && p.dst.w >= snap.program_w && p.dst.h >= snap.program_h) {
                        full_covered = true;
                        break;
                    }
                } else if (snap.scene.phone_offline_slate) {
                    full_covered = true;
                    break;
                }
            } else if (item.rgba && item.xf->fit != LayerFit::Contain) {
                full_covered = true;
                break;
            }
        }
    }
    if (!full_covered) {
        fill_backdrop_yuv420p_fast(frame.get(), snap.program_w, snap.program_h);
    }

    for (const auto& item : layers) {
        if (item.is_phone) {
            if (phone_online && snap.has_phone_frame && snap.phone_av) {
                blit_phone_to_yuv420p(snap.phone_av.get(), *item.xf, frame.get(), snap.program_w, snap.program_h);
            } else if (snap.scene.phone_offline_slate) {
                draw_offline_slate_yuv420p(frame.get(), snap.program_w, snap.program_h, *item.xf);
            }
        } else if (item.rgba) {
            blend_overlay_to_yuv420p(
                item.cache_slot, *item.rgba, *item.xf, item.opaque, frame.get(), snap.program_w, snap.program_h);
        }
    }

    yuv_out = std::move(frame);
    return true;
}

// ---------- SDL3 GPU Target Compositor (Native YUV Phone Textures + Cached Overlay Textures) ----------

bool StudioCompositor::compose_gpu_target(
    const FrameSnapshot& snap,
    bool phone_online,
    int target_w,
    int target_h,
    std::vector<std::byte>& dst_rgba) {
#ifdef XIASCREEN_HAS_STUDIO_SDL3
    if (!gpu_ready_ || !sdl_renderer_ || target_w <= 0 || target_h <= 0) {
        return false;
    }
    SDL_PumpEvents();

    if (!sdl_target_ || sdl_target_w_ != target_w || sdl_target_h_ != target_h) {
        if (sdl_target_) {
            SDL_DestroyTexture(sdl_target_);
            sdl_target_ = nullptr;
        }
        sdl_target_ = SDL_CreateTexture(
            sdl_renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, target_w, target_h);
        if (!sdl_target_) {
            shutdown_gpu_on_render_thread();
            return false;
        }
        sdl_target_w_ = target_w;
        sdl_target_h_ = target_h;
    }

    if (!SDL_SetRenderTarget(sdl_renderer_, sdl_target_)) {
        shutdown_gpu_on_render_thread();
        return false;
    }
    SDL_SetRenderDrawColor(sdl_renderer_, 16, 21, 31, 255);
    SDL_RenderClear(sdl_renderer_);

    struct LayerSlot {
        int id;
        const RgbaSurface* rgba;
        const LayerTransform* xf;
        bool is_phone;
    };
    std::array<LayerSlot, 4> slots = {{
        {0, snap.bg.get(), &snap.scene.background, false},
        {1, nullptr, &snap.scene.phone, true},
        {2, snap.camera.get(), &snap.scene.camera, false},
        {3, snap.avatar.get(), &snap.scene.avatar, false},
    }};
    std::stable_sort(slots.begin(), slots.end(), [](const LayerSlot& a, const LayerSlot& b) {
        return a.xf->z_index < b.xf->z_index;
    });

    for (const auto& slot : slots) {
        if (!slot.xf->visible || slot.xf->opacity <= 0.001f) {
            continue;
        }
        const int bx = static_cast<int>(std::llround(slot.xf->x * static_cast<float>(target_w)));
        const int by = static_cast<int>(std::llround(slot.xf->y * static_cast<float>(target_h)));
        const int bw = std::max(1, static_cast<int>(std::llround(slot.xf->w * static_cast<float>(target_w))));
        const int bh = std::max(1, static_cast<int>(std::llround(slot.xf->h * static_cast<float>(target_h))));

        if (slot.is_phone) {
            if (!phone_online || !snap.has_phone_frame || !snap.phone_av) {
                if (snap.scene.phone_offline_slate) {
                    SDL_FRect r{static_cast<float>(bx), static_cast<float>(by), static_cast<float>(bw), static_cast<float>(bh)};
                    SDL_SetRenderDrawColor(sdl_renderer_, 19, 25, 38, 255);
                    SDL_RenderFillRect(sdl_renderer_, &r);
                    SDL_SetRenderDrawColor(sdl_renderer_, 46, 61, 89, 255);
                    SDL_RenderRect(sdl_renderer_, &r);
                }
                continue;
            }

            const AVFrame* av = snap.phone_av.get();
            const int idx = 1;
            const auto av_fmt = static_cast<AVPixelFormat>(av->format);
            SDL_PixelFormat desired_fmt = SDL_PIXELFORMAT_RGBA32;
            if (av_fmt == AV_PIX_FMT_NV12) {
                desired_fmt = SDL_PIXELFORMAT_NV12;
            } else if (av_fmt == AV_PIX_FMT_YUV420P || av_fmt == AV_PIX_FMT_YUVJ420P) {
                desired_fmt = SDL_PIXELFORMAT_IYUV;
            }

            if (!sdl_layer_tex_[idx] || sdl_layer_w_[idx] != av->width || sdl_layer_h_[idx] != av->height ||
                sdl_layer_fmt_[idx] != desired_fmt) {
                if (sdl_layer_tex_[idx]) SDL_DestroyTexture(sdl_layer_tex_[idx]);
                sdl_layer_tex_[idx] = SDL_CreateTexture(
                    sdl_renderer_, desired_fmt, SDL_TEXTUREACCESS_STREAMING, av->width, av->height);
                if (!sdl_layer_tex_[idx] && desired_fmt != SDL_PIXELFORMAT_RGBA32) {
                    // Driver fallback: retry with RGBA32 texture if native YUV texture unsupported.
                    desired_fmt = SDL_PIXELFORMAT_RGBA32;
                    sdl_layer_tex_[idx] = SDL_CreateTexture(
                        sdl_renderer_, desired_fmt, SDL_TEXTUREACCESS_STREAMING, av->width, av->height);
                }
                if (!sdl_layer_tex_[idx]) {
                    shutdown_gpu_on_render_thread();
                    return false;
                }
                SDL_SetTextureScaleMode(sdl_layer_tex_[idx], SDL_SCALEMODE_LINEAR);
                sdl_layer_w_[idx] = av->width;
                sdl_layer_h_[idx] = av->height;
                sdl_layer_fmt_[idx] = desired_fmt;
                sdl_layer_gen_[idx] = 0;
            }

            if (sdl_layer_gen_[idx] != snap.phone_gen) {
                bool uploaded = false;
                if (sdl_layer_fmt_[idx] == SDL_PIXELFORMAT_NV12) {
                    uploaded = SDL_UpdateNVTexture(
                        sdl_layer_tex_[idx], nullptr, av->data[0], av->linesize[0], av->data[1], av->linesize[1]);
                } else if (sdl_layer_fmt_[idx] == SDL_PIXELFORMAT_IYUV) {
                    uploaded = SDL_UpdateYUVTexture(
                        sdl_layer_tex_[idx],
                        nullptr,
                        av->data[0], av->linesize[0],
                        av->data[1], av->linesize[1],
                        av->data[2], av->linesize[2]);
                } else {
                    ensure_phone_rgba_cache(snap);
                    if (!phone_rgba_cache_.rgba.empty()) {
                        uploaded = SDL_UpdateTexture(
                            sdl_layer_tex_[idx], nullptr, phone_rgba_cache_.rgba.data(), av->width * 4);
                    }
                }
                if (!uploaded) {
                    shutdown_gpu_on_render_thread();
                    return false;
                }
                sdl_layer_gen_[idx] = snap.phone_gen;
            }

            const LayerPlacement p = compute_layer_placement(av->width, av->height, bx, by, bw, bh, slot.xf->fit);
            SDL_FRect sr{static_cast<float>(p.src.x), static_cast<float>(p.src.y), static_cast<float>(p.src.w), static_cast<float>(p.src.h)};
            SDL_FRect dr{static_cast<float>(p.dst.x), static_cast<float>(p.dst.y), static_cast<float>(p.dst.w), static_cast<float>(p.dst.h)};
            const float op = std::clamp(slot.xf->opacity, 0.0f, 1.0f);
            SDL_SetTextureBlendMode(sdl_layer_tex_[idx], op >= 0.999f ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
            SDL_SetTextureAlphaModFloat(sdl_layer_tex_[idx], op);
            const SDL_FlipMode flip = slot.xf->mirror ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
            SDL_RenderTextureRotated(sdl_renderer_, sdl_layer_tex_[idx], &sr, &dr, 0.0, nullptr, flip);
            continue;
        }

        if (!slot.rgba || slot.rgba->width <= 0 || slot.rgba->height <= 0 || slot.rgba->rgba.empty()) {
            continue;
        }

        const int idx = slot.id;
        if (!sdl_layer_tex_[idx] || sdl_layer_w_[idx] != slot.rgba->width || sdl_layer_h_[idx] != slot.rgba->height ||
            sdl_layer_fmt_[idx] != SDL_PIXELFORMAT_RGBA32) {
            if (sdl_layer_tex_[idx]) SDL_DestroyTexture(sdl_layer_tex_[idx]);
            sdl_layer_tex_[idx] = SDL_CreateTexture(
                sdl_renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                slot.rgba->width, slot.rgba->height);
            if (!sdl_layer_tex_[idx]) {
                shutdown_gpu_on_render_thread();
                return false;
            }
            SDL_SetTextureBlendMode(sdl_layer_tex_[idx], SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(sdl_layer_tex_[idx], SDL_SCALEMODE_LINEAR);
            sdl_layer_w_[idx] = slot.rgba->width;
            sdl_layer_h_[idx] = slot.rgba->height;
            sdl_layer_fmt_[idx] = SDL_PIXELFORMAT_RGBA32;
            sdl_layer_gen_[idx] = 0;
        }
        if (sdl_layer_gen_[idx] != slot.rgba->generation) {
            SDL_UpdateTexture(sdl_layer_tex_[idx], nullptr, slot.rgba->rgba.data(), slot.rgba->width * 4);
            sdl_layer_gen_[idx] = slot.rgba->generation;
        }

        const LayerPlacement p = compute_layer_placement(
            slot.rgba->width, slot.rgba->height, bx, by, bw, bh, slot.xf->fit);
        SDL_FRect sr{static_cast<float>(p.src.x), static_cast<float>(p.src.y), static_cast<float>(p.src.w), static_cast<float>(p.src.h)};
        SDL_FRect dr{static_cast<float>(p.dst.x), static_cast<float>(p.dst.y), static_cast<float>(p.dst.w), static_cast<float>(p.dst.h)};
        SDL_SetTextureAlphaModFloat(sdl_layer_tex_[idx], std::clamp(slot.xf->opacity, 0.0f, 1.0f));
        const SDL_FlipMode flip = slot.xf->mirror ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
        SDL_RenderTextureRotated(sdl_renderer_, sdl_layer_tex_[idx], &sr, &dr, 0.0, nullptr, flip);
    }

    SDL_Surface* surf = SDL_RenderReadPixels(sdl_renderer_, nullptr);
    SDL_SetRenderTarget(sdl_renderer_, nullptr);
    if (!surf) {
        shutdown_gpu_on_render_thread();
        return false;
    }

    SDL_Surface* rgba_surf = surf;
    if (surf->format != SDL_PIXELFORMAT_RGBA32) {
        rgba_surf = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(surf);
        if (!rgba_surf) {
            shutdown_gpu_on_render_thread();
            return false;
        }
    }
    dst_rgba.resize(static_cast<std::size_t>(target_w) * static_cast<std::size_t>(target_h) * 4U);
    const std::size_t row_bytes = static_cast<std::size_t>(target_w) * 4U;
    for (int y = 0; y < target_h; ++y) {
        std::memcpy(
            dst_rgba.data() + static_cast<std::size_t>(y) * row_bytes,
            static_cast<const std::uint8_t*>(rgba_surf->pixels) +
                static_cast<std::size_t>(y) * static_cast<std::size_t>(rgba_surf->pitch),
            row_bytes);
    }
    SDL_DestroySurface(rgba_surf);
    return true;
#else
    (void)snap;
    (void)phone_online;
    (void)target_w;
    (void)target_h;
    (void)dst_rgba;
    return false;
#endif
}

// ---------- CPU RGBA Fallback ----------

void StudioCompositor::ensure_phone_rgba_cache(const FrameSnapshot& snap) {
    if (!snap.phone_av || !snap.has_phone_frame) {
        phone_rgba_cache_.width = 0;
        phone_rgba_cache_.height = 0;
        phone_rgba_cache_.rgba.clear();
        phone_rgba_cache_.generation = 0;
        return;
    }
    if (phone_rgba_cache_.generation == snap.phone_gen && !phone_rgba_cache_.rgba.empty()) {
        return;
    }
    const AVFrame* av = snap.phone_av.get();
    const auto fmt = static_cast<AVPixelFormat>(av->format);
    if (!phone_rgba_sws_ || phone_rgba_sws_w_ != av->width || phone_rgba_sws_h_ != av->height ||
        phone_rgba_sws_fmt_ != fmt) {
        if (phone_rgba_sws_) sws_freeContext(phone_rgba_sws_);
        phone_rgba_sws_ = sws_getContext(
            av->width, av->height, fmt,
            av->width, av->height, AV_PIX_FMT_RGBA,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        phone_rgba_sws_w_ = av->width;
        phone_rgba_sws_h_ = av->height;
        phone_rgba_sws_fmt_ = fmt;
    }
    if (!phone_rgba_sws_) return;
    phone_rgba_cache_.width = av->width;
    phone_rgba_cache_.height = av->height;
    phone_rgba_cache_.rgba.resize(static_cast<std::size_t>(av->width) * static_cast<std::size_t>(av->height) * 4U);
    uint8_t* dp[4] = {reinterpret_cast<uint8_t*>(phone_rgba_cache_.rgba.data()), nullptr, nullptr, nullptr};
    int ds[4] = {av->width * 4, 0, 0, 0};
    sws_scale(phone_rgba_sws_, av->data, av->linesize, 0, av->height, dp, ds);
    phone_rgba_cache_.generation = snap.phone_gen;
}

void StudioCompositor::blend_surface_cpu(
    int slot_idx,
    std::vector<std::byte>& dst_rgba,
    int dst_w,
    int dst_h,
    const RgbaSurface& src,
    const LayerTransform& transform,
    bool opaque_fill) {
    if (!transform.visible || src.width <= 0 || src.height <= 0 || src.rgba.empty()) {
        return;
    }
    const float opacity = std::clamp(transform.opacity, 0.0f, 1.0f);
    if (opacity <= 0.001f) {
        return;
    }

    const int box_x = static_cast<int>(std::llround(transform.x * static_cast<float>(dst_w)));
    const int box_y = static_cast<int>(std::llround(transform.y * static_cast<float>(dst_h)));
    const int box_w = std::max(1, static_cast<int>(std::llround(transform.w * static_cast<float>(dst_w))));
    const int box_h = std::max(1, static_cast<int>(std::llround(transform.h * static_cast<float>(dst_h))));
    const LayerPlacement p = compute_layer_placement(src.width, src.height, box_x, box_y, box_w, box_h, transform.fit);
    if (p.dst.w <= 0 || p.dst.h <= 0 || p.src.w <= 0 || p.src.h <= 0) {
        return;
    }

    const int x0 = std::max(0, p.dst.x);
    const int y0 = std::max(0, p.dst.y);
    const int x1 = std::min(dst_w, p.dst.x + p.dst.w);
    const int y1 = std::min(dst_h, p.dst.y + p.dst.h);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    const std::uint8_t* sample_base = nullptr;
    int sample_stride_px = 0;

    if (p.src.w == p.dst.w && p.src.h == p.dst.h) {
        sample_base = reinterpret_cast<const std::uint8_t*>(src.rgba.data()) +
                      (static_cast<std::size_t>(p.src.y) * static_cast<std::size_t>(src.width) +
                       static_cast<std::size_t>(p.src.x)) *
                          4U;
        sample_stride_px = src.width;
    } else {
        auto& scaler = cpu_scalers_[slot_idx & 3];
        if (!scaler.sws || scaler.src_w != p.src.w || scaler.src_h != p.src.h ||
            scaler.dst_w != p.dst.w || scaler.dst_h != p.dst.h) {
            if (scaler.sws) sws_freeContext(scaler.sws);
            scaler.sws = sws_getContext(
                p.src.w, p.src.h, AV_PIX_FMT_RGBA,
                p.dst.w, p.dst.h, AV_PIX_FMT_RGBA,
                SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
            scaler.src_w = p.src.w;
            scaler.src_h = p.src.h;
            scaler.dst_w = p.dst.w;
            scaler.dst_h = p.dst.h;
        }
        if (!scaler.sws) return;
        const std::size_t need_bytes = static_cast<std::size_t>(p.dst.w) * static_cast<std::size_t>(p.dst.h) * 4U;
        if (scaler.scratch.size() < need_bytes) scaler.scratch.resize(need_bytes);
        const std::uint8_t* src_base = reinterpret_cast<const std::uint8_t*>(src.rgba.data()) +
                                       (static_cast<std::size_t>(p.src.y) * static_cast<std::size_t>(src.width) +
                                        static_cast<std::size_t>(p.src.x)) *
                                           4U;
        const uint8_t* src_planes[4] = {src_base, nullptr, nullptr, nullptr};
        int src_strides[4] = {src.width * 4, 0, 0, 0};
        uint8_t* dst_planes[4] = {scaler.scratch.data(), nullptr, nullptr, nullptr};
        int dst_strides[4] = {p.dst.w * 4, 0, 0, 0};
        sws_scale(scaler.sws, src_planes, src_strides, 0, p.src.h, dst_planes, dst_strides);
        sample_base = scaler.scratch.data();
        sample_stride_px = p.dst.w;
    }

    auto* out = reinterpret_cast<std::uint8_t*>(dst_rgba.data());
    const std::uint32_t op256 = static_cast<std::uint32_t>(std::lround(opacity * 256.0f));

    if (opaque_fill && op256 >= 255U && !transform.mirror) {
        const std::size_t copy_bytes = static_cast<std::size_t>(x1 - x0) * 4U;
        const int sx0 = x0 - p.dst.x;
        for (int y = y0; y < y1; ++y) {
            const int sy = y - p.dst.y;
            const std::uint8_t* srow = sample_base +
                                       (static_cast<std::size_t>(sy) * static_cast<std::size_t>(sample_stride_px) +
                                        static_cast<std::size_t>(sx0)) *
                                           4U;
            std::uint8_t* drow = out +
                                 (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) +
                                  static_cast<std::size_t>(x0)) *
                                     4U;
            std::memcpy(drow, srow, copy_bytes);
        }
        return;
    }

    for (int y = y0; y < y1; ++y) {
        const int sy = y - p.dst.y;
        const std::uint8_t* srow = sample_base + static_cast<std::size_t>(sy) * static_cast<std::size_t>(sample_stride_px) * 4U;
        std::uint8_t* drow = out + static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) * 4U;

        for (int x = x0; x < x1; ++x) {
            const int sx = transform.mirror ? (p.dst.w - 1 - (x - p.dst.x)) : (x - p.dst.x);
            const std::uint8_t* sp = srow + static_cast<std::size_t>(sx) * 4U;
            std::uint8_t* dp = drow + static_cast<std::size_t>(x) * 4U;

            const std::uint32_t sa = opaque_fill ? op256 : ((static_cast<std::uint32_t>(sp[3]) * op256) >> 8U);
            if (sa == 0U) continue;
            if (sa >= 255U) {
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = 255U;
            } else {
                const std::uint32_t inv = 256U - sa;
                dp[0] = static_cast<std::uint8_t>((sp[0] * sa + dp[0] * inv + 128U) >> 8U);
                dp[1] = static_cast<std::uint8_t>((sp[1] * sa + dp[1] * inv + 128U) >> 8U);
                dp[2] = static_cast<std::uint8_t>((sp[2] * sa + dp[2] * inv + 128U) >> 8U);
                dp[3] = 255U;
            }
        }
    }
}

void StudioCompositor::draw_offline_slate_cpu(
    std::vector<std::byte>& dst_rgba,
    int dst_w,
    int dst_h,
    const LayerTransform& transform) {
    if (!transform.visible) return;
    const int bx = static_cast<int>(std::llround(transform.x * static_cast<float>(dst_w)));
    const int by = static_cast<int>(std::llround(transform.y * static_cast<float>(dst_h)));
    const int bw = std::max(1, static_cast<int>(std::llround(transform.w * static_cast<float>(dst_w))));
    const int bh = std::max(1, static_cast<int>(std::llround(transform.h * static_cast<float>(dst_h))));

    const int x0 = std::max(0, bx);
    const int y0 = std::max(0, by);
    const int x1 = std::min(dst_w, bx + bw);
    const int y1 = std::min(dst_h, by + bh);
    if (x0 >= x1 || y0 >= y1) return;
    auto* out = reinterpret_cast<std::uint8_t*>(dst_rgba.data());

    for (int y = y0; y < y1; ++y) {
        const bool border_y = (y - by) < 3 || (by + bh - 1 - y) < 3;
        std::uint8_t* drow = out + static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) * 4U;
        for (int x = x0; x < x1; ++x) {
            const bool border = border_y || (x - bx) < 3 || (bx + bw - 1 - x) < 3;
            std::uint8_t* dp = drow + static_cast<std::size_t>(x) * 4U;
            if (border) {
                dp[0] = 46U; dp[1] = 61U; dp[2] = 89U; dp[3] = 255U;
            } else {
                dp[0] = 19U; dp[1] = 25U; dp[2] = 38U; dp[3] = 255U;
            }
        }
    }
}

void StudioCompositor::compose_rgba_cpu(
    const FrameSnapshot& snap,
    bool phone_online,
    int target_w,
    int target_h,
    std::vector<std::byte>& dst_rgba) {
    if (phone_online && snap.has_phone_frame && snap.phone_av) {
        ensure_phone_rgba_cache(snap);
    }

    struct LayerItem {
        int slot_idx;
        const RgbaSurface* surf;
        const LayerTransform* xf;
        bool is_phone;
        bool opaque;
    };
    std::array<LayerItem, 4> layers = {{
        {0, snap.bg.get(), &snap.scene.background, false, true},
        {1, &phone_rgba_cache_, &snap.scene.phone, true, true},
        {2, snap.camera.get(), &snap.scene.camera, false, false},
        {3, snap.avatar.get(), &snap.scene.avatar, false, false},
    }};
    std::stable_sort(layers.begin(), layers.end(), [](const LayerItem& a, const LayerItem& b) {
        return a.xf->z_index < b.xf->z_index;
    });

    fill_backdrop_rgba_fast(dst_rgba, target_w, target_h);

    for (const auto& item : layers) {
        if (item.is_phone) {
            if (phone_online && snap.has_phone_frame && snap.phone_av && !phone_rgba_cache_.rgba.empty()) {
                blend_surface_cpu(item.slot_idx, dst_rgba, target_w, target_h, *item.surf, *item.xf, true);
            } else if (snap.scene.phone_offline_slate) {
                draw_offline_slate_cpu(dst_rgba, target_w, target_h, *item.xf);
            }
        } else if (item.surf) {
            blend_surface_cpu(item.slot_idx, dst_rgba, target_w, target_h, *item.surf, *item.xf, item.opaque);
        }
    }
}

bool StudioCompositor::convert_rgba_to_yuv420p(
    const std::vector<std::byte>& rgba,
    int w,
    int h,
    std::int64_t pts_us,
    native::AvFramePtr& yuv_out) {
    if (!yuv_sws_ || yuv_sws_w_ != w || yuv_sws_h_ != h) {
        if (yuv_sws_) sws_freeContext(yuv_sws_);
        yuv_sws_ = sws_getContext(
            w, h, AV_PIX_FMT_RGBA,
            w, h, AV_PIX_FMT_YUV420P,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        yuv_sws_w_ = w;
        yuv_sws_h_ = h;
    }
    if (!yuv_sws_) return false;

    native::AvFramePtr frame(av_frame_alloc());
    if (!frame) return false;
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = w;
    frame->height = h;
    frame->pts = pts_us;
    frame->colorspace = AVCOL_SPC_BT709;
    frame->color_range = AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(frame.get(), 32) < 0) return false;

    const uint8_t* src_planes[4] = {reinterpret_cast<const uint8_t*>(rgba.data()), nullptr, nullptr, nullptr};
    int src_strides[4] = {w * 4, 0, 0, 0};
    sws_scale(yuv_sws_, src_planes, src_strides, 0, h, frame->data, frame->linesize);
    yuv_out = std::move(frame);
    return true;
}

bool StudioCompositor::convert_yuv420p_to_preview_rgba(
    const AVFrame* yuv,
    int dst_w,
    int dst_h,
    std::vector<std::byte>& dst_rgba) {
    if (!yuv || dst_w <= 0 || dst_h <= 0) return false;
    if (!preview_yuv_sws_ || preview_yuv_sws_sw_ != yuv->width || preview_yuv_sws_sh_ != yuv->height ||
        preview_yuv_sws_dw_ != dst_w || preview_yuv_sws_dh_ != dst_h) {
        if (preview_yuv_sws_) sws_freeContext(preview_yuv_sws_);
        preview_yuv_sws_ = sws_getContext(
            yuv->width, yuv->height, static_cast<AVPixelFormat>(yuv->format),
            dst_w, dst_h, AV_PIX_FMT_RGBA,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        preview_yuv_sws_sw_ = yuv->width;
        preview_yuv_sws_sh_ = yuv->height;
        preview_yuv_sws_dw_ = dst_w;
        preview_yuv_sws_dh_ = dst_h;
    }
    if (!preview_yuv_sws_) return false;
    dst_rgba.resize(static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4U);
    uint8_t* dp[4] = {reinterpret_cast<uint8_t*>(dst_rgba.data()), nullptr, nullptr, nullptr};
    int ds[4] = {dst_w * 4, 0, 0, 0};
    sws_scale(preview_yuv_sws_, yuv->data, yuv->linesize, 0, yuv->height, dp, ds);
    return true;
}

bool StudioCompositor::scale_rgba_preview(
    const std::vector<std::byte>& src_rgba,
    int src_w,
    int src_h,
    int dst_w,
    int dst_h,
    std::vector<std::byte>& dst_rgba) {
    if (dst_w <= 0 || dst_h <= 0) return false;
    if (dst_w == src_w && dst_h == src_h) {
        dst_rgba = src_rgba;
        return true;
    }
    if (!preview_sws_ || preview_sws_sw_ != src_w || preview_sws_sh_ != src_h ||
        preview_sws_dw_ != dst_w || preview_sws_dh_ != dst_h) {
        if (preview_sws_) sws_freeContext(preview_sws_);
        preview_sws_ = sws_getContext(
            src_w, src_h, AV_PIX_FMT_RGBA,
            dst_w, dst_h, AV_PIX_FMT_RGBA,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        preview_sws_sw_ = src_w;
        preview_sws_sh_ = src_h;
        preview_sws_dw_ = dst_w;
        preview_sws_dh_ = dst_h;
    }
    if (!preview_sws_) return false;
    dst_rgba.resize(static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4U);
    const uint8_t* src_planes[4] = {reinterpret_cast<const uint8_t*>(src_rgba.data()), nullptr, nullptr, nullptr};
    int src_strides[4] = {src_w * 4, 0, 0, 0};
    uint8_t* dst_planes[4] = {reinterpret_cast<uint8_t*>(dst_rgba.data()), nullptr, nullptr, nullptr};
    int dst_strides[4] = {dst_w * 4, 0, 0, 0};
    sws_scale(preview_sws_, src_planes, src_strides, 0, src_h, dst_planes, dst_strides);
    return true;
}

bool StudioCompositor::compose(
    std::int64_t pts_us,
    bool phone_online,
    bool produce_yuv420p,
    ComposedFrame& out,
    int preview_w,
    int preview_h,
    std::vector<std::byte>* preview_rgba_out,
    bool produce_full_rgba) {
    if (!render_thread_initialized_) {
        init_render_thread();
    }

    // Snapshot immutable shared_ptrs & scene under a nanosecond lock, then release before any work!
    FrameSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        snap.program_w = program_w_;
        snap.program_h = program_h_;
        snap.scene = scene_;
        snap.bg = bg_layer_;
        snap.phone_av = phone_av_;
        snap.phone_gen = phone_gen_;
        snap.camera = camera_layer_;
        snap.avatar = avatar_layer_;
        snap.has_phone_frame = has_phone_frame_;
    }

    out.width = snap.program_w;
    out.height = snap.program_h;
    out.pts_us = pts_us;
    out.yuv420p.reset();

    if (!produce_full_rgba) {
        // Real-time 1080p60 fast path: ZERO full-frame 1080p RGBA conversion or GPU 1080p glReadPixels!
        if (produce_yuv420p) {
            if (!compose_yuv420p_direct(snap, phone_online, pts_us, out.yuv420p)) {
                return false;
            }
        }
        if (preview_rgba_out && preview_w > 0 && preview_h > 0) {
            bool preview_ok = false;
            if (mode_ != CompositorMode::Cpu) {
                preview_ok = compose_gpu_target(snap, phone_online, preview_w, preview_h, *preview_rgba_out);
            }
            if (!preview_ok) {
                if (out.yuv420p) {
                    preview_ok = convert_yuv420p_to_preview_rgba(out.yuv420p.get(), preview_w, preview_h, *preview_rgba_out);
                } else {
                    compose_rgba_cpu(snap, phone_online, preview_w, preview_h, *preview_rgba_out);
                    preview_ok = true;
                }
            }
            if (!preview_ok) return false;
        }
        return true;
    }

    // Full-resolution RGBA path (unit tests inspecting out.rgba directly).
    bool used_gpu = false;
    if (mode_ != CompositorMode::Cpu) {
        used_gpu = compose_gpu_target(snap, phone_online, snap.program_w, snap.program_h, out.rgba);
    }
    if (!used_gpu) {
        compose_rgba_cpu(snap, phone_online, snap.program_w, snap.program_h, out.rgba);
    }
    if (produce_yuv420p) {
        if (!compose_yuv420p_direct(snap, phone_online, pts_us, out.yuv420p)) {
            if (!convert_rgba_to_yuv420p(out.rgba, snap.program_w, snap.program_h, pts_us, out.yuv420p)) {
                return false;
            }
        }
    }
    if (preview_rgba_out && preview_w > 0 && preview_h > 0) {
        (void)scale_rgba_preview(out.rgba, snap.program_w, snap.program_h, preview_w, preview_h, *preview_rgba_out);
    }
    return true;
}

} // namespace works::dreamteam::xiascreen::studio
