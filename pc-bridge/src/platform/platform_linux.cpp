#include "platform/platform.hpp"
#include "xiascreen/version.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <array>
#include <sstream>
#include <thread>

namespace works::dreamteam::xiascreen::platform {

namespace {

[[nodiscard]] bool is_executable_file(const std::filesystem::path& p) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) {
        return false;
    }
    return ::access(p.c_str(), X_OK) == 0;
}

[[nodiscard]] std::optional<std::filesystem::path> find_in_path(std::string_view exe_name) {
    const char* path_env = std::getenv("PATH");
    if (!path_env) {
        return std::nullopt;
    }
    std::stringstream ss(path_env);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) {
            continue;
        }
        const auto candidate = std::filesystem::path(dir) / exe_name;
        if (is_executable_file(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

} // namespace

struct PlatformRuntimeGuard::Impl {
    bool high_res = false;
};

PlatformRuntimeGuard::PlatformRuntimeGuard() : impl_(std::make_unique<Impl>()) {
    // Tighten Linux timer slack to 100 us for smooth 60fps pacing under laptop power profiles.
    if (::prctl(PR_SET_TIMERSLACK, 100000UL, 0, 0, 0) == 0) {
        impl_->high_res = true;
    }
    ::signal(SIGPIPE, SIG_IGN);
}

PlatformRuntimeGuard::~PlatformRuntimeGuard() = default;

std::string_view PlatformRuntimeGuard::os_name() const noexcept {
    return "linux";
}

bool PlatformRuntimeGuard::high_res_timer_active() const noexcept {
    return impl_ && impl_->high_res;
}

struct ChildProcess::Impl {
    pid_t pid = -1;
};

ChildProcess::ChildProcess() : impl_(std::make_unique<Impl>()) {}

ChildProcess::~ChildProcess() {
    terminate();
}

ChildProcess::ChildProcess(ChildProcess&&) noexcept = default;
ChildProcess& ChildProcess::operator=(ChildProcess&&) noexcept = default;

bool ChildProcess::start(const std::vector<std::string>& args) {
    terminate();
    if (args.empty()) {
        return false;
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1U);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t child = ::fork();
    if (child < 0) {
        return false;
    }
    if (child == 0) {
        // Ensure child dies cleanly if parent exits unexpectedly.
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                ::close(devnull);
            }
        }
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    impl_->pid = child;
    return true;
}

bool ChildProcess::is_running() const {
    if (!impl_ || impl_->pid <= 0) {
        return false;
    }
    int status = 0;
    const pid_t ret = ::waitpid(impl_->pid, &status, WNOHANG);
    if (ret == 0) {
        return true;
    }
    if (ret == impl_->pid) {
        impl_->pid = -1;
    }
    return false;
}

void ChildProcess::terminate() {
    if (!impl_ || impl_->pid <= 0) {
        return;
    }
    const pid_t pid = impl_->pid;
    impl_->pid = -1;

    ::kill(pid, SIGTERM);
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) {
            return;
        }
        sleep_precise(std::chrono::milliseconds{10});
    }
    ::kill(pid, SIGKILL);
    int status = 0;
    ::waitpid(pid, &status, 0);
}

std::uint64_t now_epoch_us() noexcept {
    const auto now = std::chrono::system_clock::now();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
}

void sleep_precise(std::chrono::microseconds duration) noexcept {
    if (duration.count() <= 0) {
        return;
    }
    const auto ns_total = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
    timespec req{};
    req.tv_sec = static_cast<time_t>(ns_total / 1000000000LL);
    req.tv_nsec = static_cast<long>(ns_total % 1000000000LL);
    timespec rem{};
    while (::clock_nanosleep(CLOCK_MONOTONIC, 0, &req, &rem) == EINTR) {
        req = rem;
    }
}

std::filesystem::path current_executable_dir() {
    std::array<char, 4096> buf{};
    const ssize_t len = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1U);
    if (len > 0) {
        buf[static_cast<std::size_t>(len)] = '\0';
        return std::filesystem::path(buf.data()).parent_path();
    }
    return std::filesystem::current_path();
}

std::filesystem::path default_config_dir() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / std::string(kAppId);
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".config" / std::string(kAppId);
    }
    return std::filesystem::current_path() / ".xiascreen";
}

std::optional<std::filesystem::path> find_adb_executable() {
    if (const auto from_path = find_in_path("adb"); from_path.has_value()) {
        return from_path;
    }
    const auto exe_adb = current_executable_dir() / "adb";
    if (is_executable_file(exe_adb)) {
        return exe_adb;
    }
    for (const char* env_var : {"ANDROID_HOME", "ANDROID_SDK_ROOT"}) {
        if (const char* sdk = std::getenv(env_var); sdk && *sdk) {
            const auto candidate = std::filesystem::path(sdk) / "platform-tools" / "adb";
            if (is_executable_file(candidate)) {
                return candidate;
            }
        }
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        const auto candidate = std::filesystem::path(home) / "Android" / "Sdk" / "platform-tools" / "adb";
        if (is_executable_file(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> find_scrcpy_server_jar(
    const std::optional<std::filesystem::path>& explicit_override) {
    std::error_code ec;
    if (explicit_override.has_value()) {
        if (std::filesystem::is_regular_file(*explicit_override, ec)) {
            return *explicit_override;
        }
        return std::nullopt;
    }

    const auto exe_dir = current_executable_dir();
    const auto cwd = std::filesystem::current_path(ec);
    const std::vector<std::filesystem::path> candidates = {
        exe_dir / "scrcpy-server",
        exe_dir / "scrcpy-server.jar",
        exe_dir.parent_path() / "scrcpy" / "scrcpy-server",
        exe_dir.parent_path().parent_path() / "scrcpy" / "scrcpy-server",
        cwd / "build" / "scrcpy" / "scrcpy-server",
        cwd / "scrcpy-server",
        "/usr/share/scrcpy/scrcpy-server",
        "/usr/local/share/scrcpy/scrcpy-server",
    };

    for (const auto& c : candidates) {
        if (!c.empty() && std::filesystem::is_regular_file(c, ec)) {
            return c;
        }
    }
    return std::nullopt;
}

CommandResult run_command_capture(
    const std::vector<std::string>& args,
    std::chrono::milliseconds timeout) {
    if (args.empty()) {
        return {};
    }

    int pipe_fds[2] = {-1, -1};
    if (::pipe(pipe_fds) != 0) {
        return {};
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1U);
    for (const auto& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t child = ::fork();
    if (child < 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return {};
    }

    if (child == 0) {
        ::close(pipe_fds[0]);
        ::dup2(pipe_fds[1], STDOUT_FILENO);
        ::dup2(pipe_fds[1], STDERR_FILENO);
        ::close(pipe_fds[1]);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) {
                ::close(devnull);
            }
        }
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    ::close(pipe_fds[1]);
    const int flags = ::fcntl(pipe_fds[0], F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);
    }

    CommandResult res;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<char, 4096> buf{};
    bool eof = false;

    while (!eof) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            ::kill(child, SIGKILL);
            break;
        }
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        pollfd pfd{};
        pfd.fd = pipe_fds[0];
        pfd.events = POLLIN;
        const int ready = ::poll(&pfd, 1, static_cast<int>(std::min<long long>(rem_ms, 200)));
        if (ready > 0) {
            const ssize_t n = ::read(pipe_fds[0], buf.data(), buf.size());
            if (n > 0) {
                res.output.append(buf.data(), static_cast<std::size_t>(n));
            } else if (n == 0) {
                eof = true;
            }
        }
    }

    ::close(pipe_fds[0]);
    int status = 0;
    ::waitpid(child, &status, 0);
    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else {
        res.exit_code = -1;
    }
    return res;
}

std::vector<DoctorCheck> run_platform_doctor(
    const std::optional<std::filesystem::path>& explicit_server_jar) {
    std::vector<DoctorCheck> checks;

    checks.push_back(DoctorCheck{
        .name = "app_identity",
        .ok = true,
        .detail = std::string(kAppId) + " (Linux)",
    });

    const auto t0 = std::chrono::steady_clock::now();
    sleep_precise(std::chrono::milliseconds{2});
    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    checks.push_back(DoctorCheck{
        .name = "high_res_timer",
        .ok = elapsed_us < 10000,
        .detail = "clock_nanosleep(2ms) woke in " + std::to_string(elapsed_us) + " us",
    });

    const auto adb = find_adb_executable();
    checks.push_back(DoctorCheck{
        .name = "adb_binary",
        .ok = adb.has_value(),
        .detail = adb.has_value() ? adb->string() : "adb not found in PATH or ANDROID_HOME/platform-tools",
    });

    const auto jar = find_scrcpy_server_jar(explicit_server_jar);
    checks.push_back(DoctorCheck{
        .name = "scrcpy_server_v5_1",
        .ok = jar.has_value(),
        .detail = jar.has_value()
                      ? jar->string()
                      : "scrcpy-server missing (run scripts/build-scrcpy-server.sh)",
    });

    std::error_code ec;
    const bool has_udev =
        std::filesystem::exists("/etc/udev/rules.d/51-android.rules", ec) ||
        std::filesystem::exists("/usr/lib/udev/rules.d/51-android.rules", ec);
    checks.push_back(DoctorCheck{
        .name = "linux_android_udev",
        .ok = true, // Advisory: adb may already work via plugdev/uaccess rules
        .detail = has_udev
                      ? "51-android.rules detected"
                      : "51-android.rules not found (usually fine if systemd-udev uaccess handles your phone)",
    });

    return checks;
}

} // namespace works::dreamteam::xiascreen::platform
