#include "platform/platform.hpp"
#include "studio/studio_broadcast.hpp"
#include "studio/studio_engine.hpp"
#include "studio/studio_protocol.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace {

std::atomic<bool> g_sig_stop{false};

void signal_handler(int) {
    g_sig_stop.store(true, std::memory_order_release);
}

// Bounded stdout frame writer thread so slow Electron UI never stalls C++ audio/video threads.
// Always joins cleanly on stop() even after broken-pipe fwrite/fflush failure (zero std::terminate).
class StdoutFrameWriter {
public:
    static constexpr std::size_t kMaxQueuedBytes = 12U * 1024U * 1024U;

    explicit StdoutFrameWriter(std::function<void()> on_broken_pipe = {})
        : on_broken_pipe_(std::move(on_broken_pipe)) {
        thread_ = std::thread([this]() { run(); });
    }

    ~StdoutFrameWriter() {
        stop();
    }

    void enqueue(std::vector<std::byte> frame) {
        if (frame.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) return;
        // Drop oldest frames if stdout pipe backs up, preferring to evict preview frames before status JSON.
        while (queued_bytes_ + frame.size() > kMaxQueuedBytes && !queue_.empty()) {
            auto victim = queue_.begin();
            for (auto it = queue_.begin(); it != queue_.end(); ++it) {
                if (it->size() >= 2U &&
                    static_cast<std::uint8_t>((*it)[1]) ==
                        static_cast<std::uint8_t>(works::dreamteam::xiascreen::studio::StudioFrameType::PreviewFrame)) {
                    victim = it;
                    break;
                }
            }
            queued_bytes_ -= victim->size();
            queue_.erase(victim);
        }
        queued_bytes_ += frame.size();
        queue_.push_back(std::move(frame));
        cv_.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
        }
        cv_.notify_all();
        // Always join even if run() already set stopped_ = true on write/fflush error.
        if (thread_.joinable()) {
            thread_.join();
        }
    }

private:
    void run() {
        while (true) {
            std::vector<std::byte> next;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&]() { return stopped_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stopped_) break;
                    continue;
                }
                next = std::move(queue_.front());
                queued_bytes_ -= next.size();
                queue_.pop_front();
            }
            const std::size_t written = std::fwrite(next.data(), 1U, next.size(), stdout);
            const int flush_rc = std::fflush(stdout);
            if (written != next.size() || flush_rc != 0 || std::ferror(stdout) != 0) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    stopped_ = true;
                    queue_.clear();
                    queued_bytes_ = 0;
                }
                if (on_broken_pipe_) {
                    on_broken_pipe_();
                }
                break;
            }
        }
    }

    std::function<void()> on_broken_pipe_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::vector<std::byte>> queue_;
    std::size_t queued_bytes_ = 0;
    bool stopped_ = false;
    std::thread thread_;
};

void print_help() {
    std::cerr
        << "xiascreen-studio (works.dreamteam.xiascreen)\n"
        << "Native C++20 studio media pipeline helper (stdin/stdout framed binary IPC; zero secrets in argv).\n\n"
        << "Usage: xiascreen-studio [options]\n"
        << "  --compositor <auto|gpu|cpu>             Compositor backend preference (default: auto)\n"
        << "  --hwdec <auto|vaapi|d3d11va|software>   Phone video decoder preference (default: auto)\n"
        << "  --probe                                 Print JSON capabilities to stdout and exit\n"
        << "  -h, --help                              Show this help\n";
}

} // namespace

int main(int argc, char** argv) {
    using namespace works::dreamteam::xiascreen;

    studio::install_redacted_ffmpeg_log_callback();

    studio::StudioEngineOptions opts;
    bool probe_only = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            print_help();
            return 0;
        }
        if (arg == "--probe") {
            probe_only = true;
            continue;
        }
        if (arg == "--compositor" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v == "gpu") opts.compositor_mode = studio::CompositorMode::Gpu;
            else if (v == "cpu") opts.compositor_mode = studio::CompositorMode::Cpu;
            else opts.compositor_mode = studio::CompositorMode::Auto;
            continue;
        }
        if (arg == "--hwdec" && i + 1 < argc) {
            native::HwDecPreference pref = native::HwDecPreference::Auto;
            if (native::parse_hwdec_preference(argv[++i], pref)) {
                opts.hwdec_pref = pref;
            }
            continue;
        }
        std::cerr << "[xiascreen-studio] Unknown option: " << arg << "\n";
        return 2;
    }

    if (probe_only) {
        studio::StudioEngine engine(opts, {});
        std::cout << engine.probe_capabilities_on_current_thread() << "\n";
        return 0;
    }

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    platform::PlatformRuntimeGuard runtime_guard;
    std::atomic<studio::StudioEngine*> engine_ptr{nullptr};
    std::atomic<bool> pipe_broken{false};

    StdoutFrameWriter writer([&]() {
        pipe_broken.store(true, std::memory_order_release);
        if (auto* ep = engine_ptr.load(std::memory_order_acquire)) {
            ep->request_stop();
        }
    });

    studio::StudioEngine engine(opts, [&](std::vector<std::byte> frame) {
        writer.enqueue(std::move(frame));
    });
    engine_ptr.store(&engine, std::memory_order_release);
    if (pipe_broken.load(std::memory_order_acquire)) {
        engine.request_stop();
    }

    // Initialize SDL3 GPU compositor on main() BEFORE spawning stdin_thread so early stats/probe report the real GPU backend.
    engine.init_compositor_on_current_thread();

    // Handle stdin binary IPC on a dedicated worker thread so main() owns ALL SDL3 GPU init/render/destroy.
    std::thread stdin_thread([&]() {
        studio::StudioFrameDecoder decoder;
        std::array<std::byte, 65536> buf{};

        while (!g_sig_stop.load(std::memory_order_acquire) && !engine.stop_requested()) {
#ifndef _WIN32
            pollfd pfd{};
            pfd.fd = STDIN_FILENO;
            pfd.events = POLLIN;
            const int prc = ::poll(&pfd, 1, 50);
            if (prc == 0) {
                continue;
            }
            if (prc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
                break;
            }
            if ((pfd.revents & POLLIN) == 0 && (pfd.revents & POLLHUP) != 0) {
                break;
            }
            const ssize_t n = ::read(STDIN_FILENO, buf.data(), buf.size());
#else
            const int n = _read(_fileno(stdin), buf.data(), static_cast<unsigned int>(buf.size()));
#endif
            if (n <= 0) {
                break; // Parent closed stdin pipe -> stop broadcast and exit cleanly.
            }
            auto decoded = decoder.feed(std::span<const std::byte>(buf.data(), static_cast<std::size_t>(n)));
            if (decoded.protocol_error) {
                std::cerr << "[xiascreen-studio] Protocol error: " << decoded.error << "\n";
                break;
            }
            for (const auto& frame : decoded.frames) {
                engine.handle_input_frame(frame);
                if (engine.stop_requested()) {
                    break;
                }
            }
        }
        engine.request_stop();
    });

    // Run SDL3 GPU init, 60 Hz video compositing, and SDL3 teardown strictly on the process main thread!
    engine.run_on_current_thread();
    engine.request_stop();

    if (stdin_thread.joinable()) {
        stdin_thread.join();
    }
    writer.stop();
    engine_ptr.store(nullptr, std::memory_order_release);
    return 0;
}
