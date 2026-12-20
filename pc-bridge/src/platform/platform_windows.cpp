#include "platform/platform.hpp"
#include "xiascreen/version.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <avrt.h>
#include <shobjidl.h>
#include <timeapi.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <sstream>
#include <thread>

namespace works::dreamteam::xiascreen::platform {

namespace {

[[nodiscard]] std::string quote_win_arg(std::string_view arg) {
    if (arg.empty()) {
        return "\"\"";
    }
    if (arg.find_first_of(" \t\n\v\"") == std::string_view::npos) {
        return std::string(arg);
    }
    std::string out = "\"";
    std::size_t backslashes = 0;
    for (const char c : arg) {
        if (c == '\\') {
            ++backslashes;
        } else if (c == '"') {
            out.append(backslashes * 2U + 1U, '\\');
            out.push_back('"');
            backslashes = 0;
        } else {
            out.append(backslashes, '\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2U, '\\');
    out.push_back('"');
    return out;
}

[[nodiscard]] std::string build_command_line(const std::vector<std::string>& args) {
    std::string cmd;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0U) {
            cmd.push_back(' ');
        }
        cmd.append(quote_win_arg(args[i]));
    }
    return cmd;
}

[[nodiscard]] std::optional<std::string> get_env_var(const char* name) {
    char* raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw) {
        return std::nullopt;
    }
    std::string val(raw);
    std::free(raw);
    if (val.empty()) {
        return std::nullopt;
    }
    return val;
}

[[nodiscard]] std::optional<std::filesystem::path> find_in_path(std::string_view exe_name) {
    const auto path_env = get_env_var("PATH");
    if (!path_env.has_value()) {
        return std::nullopt;
    }
    std::stringstream ss(*path_env);
    std::string dir;
    std::error_code ec;
    while (std::getline(ss, dir, ';')) {
        if (dir.empty()) {
            continue;
        }
        const auto candidate = std::filesystem::path(dir) / exe_name;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return std::nullopt;
}

} // namespace

struct PlatformRuntimeGuard::Impl {
    HANDLE mmcss_handle = nullptr;
    bool high_res_timer = false;
    bool timer_period_set = false;
};

PlatformRuntimeGuard::PlatformRuntimeGuard() : impl_(std::make_unique<Impl>()) {
    // Set unified Windows AppUserModelID: works.dreamteam.xiascreen
    ::SetCurrentProcessExplicitAppUserModelID(L"works.dreamteam.xiascreen");

    // Prevent Windows idle sleep while XiaScreen is actively listening.
    ::SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);

    // Register with Windows MMCSS ("Games") to prevent background scheduler starvation.
    DWORD task_index = 0;
    impl_->mmcss_handle = ::AvSetMmThreadCharacteristicsW(L"Games", &task_index);

    // Probe Windows 10 1803+ high-resolution waitable timer; fallback to timeBeginPeriod(1).
    HANDLE probe = ::CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (probe != nullptr) {
        ::CloseHandle(probe);
        impl_->high_res_timer = true;
    } else if (::timeBeginPeriod(1) == TIMERR_NOERROR) {
        impl_->timer_period_set = true;
        impl_->high_res_timer = true;
    }
}

PlatformRuntimeGuard::~PlatformRuntimeGuard() {
    if (!impl_) {
        return;
    }
    if (impl_->timer_period_set) {
        ::timeEndPeriod(1);
    }
    if (impl_->mmcss_handle != nullptr) {
        ::AvRevertMmThreadCharacteristics(impl_->mmcss_handle);
    }
    ::SetThreadExecutionState(ES_CONTINUOUS);
}

std::string_view PlatformRuntimeGuard::os_name() const noexcept {
    return "windows";
}

bool PlatformRuntimeGuard::high_res_timer_active() const noexcept {
    return impl_ && impl_->high_res_timer;
}

struct ChildProcess::Impl {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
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

    HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }

    std::string cmd = build_command_line(args);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessA(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    if (!ok) {
        if (job != nullptr) {
            ::CloseHandle(job);
        }
        return false;
    }

    if (job != nullptr) {
        ::AssignProcessToJobObject(job, pi.hProcess);
    }
    ::CloseHandle(pi.hThread);

    impl_->process = pi.hProcess;
    impl_->job = job;
    return true;
}

bool ChildProcess::is_running() const {
    if (!impl_ || impl_->process == nullptr) {
        return false;
    }
    const DWORD wait_res = ::WaitForSingleObject(impl_->process, 0);
    return wait_res == WAIT_TIMEOUT;
}

void ChildProcess::terminate() {
    if (!impl_) {
        return;
    }
    if (impl_->job != nullptr) {
        ::CloseHandle(impl_->job); // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE cleans up child tree
        impl_->job = nullptr;
    }
    if (impl_->process != nullptr) {
        ::TerminateProcess(impl_->process, 0);
        ::WaitForSingleObject(impl_->process, 500);
        ::CloseHandle(impl_->process);
        impl_->process = nullptr;
    }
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
    HANDLE timer = ::CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (timer != nullptr) {
        LARGE_INTEGER due{};
        // Negative value means relative time in 100-nanosecond intervals.
        due.QuadPart = -static_cast<LONGLONG>(duration.count()) * 10LL;
        if (::SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
            ::WaitForSingleObject(timer, INFINITE);
        }
        ::CloseHandle(timer);
        return;
    }
    std::this_thread::sleep_for(duration);
}

std::filesystem::path current_executable_dir() {
    std::array<wchar_t, 4096> buf{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len > 0 && len < buf.size()) {
        return std::filesystem::path(buf.data()).parent_path();
    }
    return std::filesystem::current_path();
}

std::filesystem::path default_config_dir() {
    if (const auto local_app_data = get_env_var("LOCALAPPDATA"); local_app_data.has_value()) {
        return std::filesystem::path(*local_app_data) / std::string(kAppId);
    }
    return current_executable_dir() / ".xiascreen";
}

std::optional<std::filesystem::path> find_adb_executable() {
    std::error_code ec;
    const auto exe_adb = current_executable_dir() / "adb.exe";
    if (std::filesystem::is_regular_file(exe_adb, ec)) {
        return exe_adb;
    }
    if (const auto from_path = find_in_path("adb.exe"); from_path.has_value()) {
        return from_path;
    }
    for (const char* env_var : {"ANDROID_HOME", "ANDROID_SDK_ROOT"}) {
        if (const auto sdk = get_env_var(env_var); sdk.has_value()) {
            const auto candidate = std::filesystem::path(*sdk) / "platform-tools" / "adb.exe";
            if (std::filesystem::is_regular_file(candidate, ec)) {
                return candidate;
            }
        }
    }
    if (const auto local_app_data = get_env_var("LOCALAPPDATA"); local_app_data.has_value()) {
        const auto candidate =
            std::filesystem::path(*local_app_data) / "Android" / "Sdk" / "platform-tools" / "adb.exe";
        if (std::filesystem::is_regular_file(candidate, ec)) {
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

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!::CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return {};
    }
    ::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    std::string cmd = build_command_line(args);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessA(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);

    ::CloseHandle(write_pipe);
    if (!ok) {
        ::CloseHandle(read_pipe);
        return {};
    }

    CommandResult res;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<char, 4096> buf{};

    while (true) {
        DWORD avail = 0;
        if (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD read_bytes = 0;
            const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
            if (::ReadFile(read_pipe, buf.data(), to_read, &read_bytes, nullptr) && read_bytes > 0) {
                res.output.append(buf.data(), read_bytes);
                continue;
            }
        }
        const DWORD wait_res = ::WaitForSingleObject(pi.hProcess, 20);
        if (wait_res == WAIT_OBJECT_0) {
            // Drain any remaining buffered bytes after exit.
            while (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD read_bytes = 0;
                const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
                if (!::ReadFile(read_pipe, buf.data(), to_read, &read_bytes, nullptr) || read_bytes == 0) {
                    break;
                }
                res.output.append(buf.data(), read_bytes);
            }
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            ::TerminateProcess(pi.hProcess, 1);
            break;
        }
    }

    DWORD exit_code = 1;
    if (::GetExitCodeProcess(pi.hProcess, &exit_code)) {
        res.exit_code = static_cast<int>(exit_code);
    }
    ::CloseHandle(read_pipe);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return res;
}

std::vector<DoctorCheck> run_platform_doctor(
    const std::optional<std::filesystem::path>& explicit_server_jar) {
    std::vector<DoctorCheck> checks;

    checks.push_back(DoctorCheck{
        .name = "app_identity",
        .ok = true,
        .detail = std::string(kAppId) + " (Windows AUMID)",
    });

    const auto t0 = std::chrono::steady_clock::now();
    sleep_precise(std::chrono::milliseconds{2});
    const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
    checks.push_back(DoctorCheck{
        .name = "high_res_timer",
        .ok = elapsed_us < 12000,
        .detail = "CreateWaitableTimerEx(2ms) woke in " + std::to_string(elapsed_us) + " us",
    });

    const auto adb = find_adb_executable();
    checks.push_back(DoctorCheck{
        .name = "adb_binary",
        .ok = adb.has_value(),
        .detail = adb.has_value() ? adb->string() : "adb.exe not found in PATH or Android SDK platform-tools",
    });

    const auto jar = find_scrcpy_server_jar(explicit_server_jar);
    checks.push_back(DoctorCheck{
        .name = "scrcpy_server_v5_1",
        .ok = jar.has_value(),
        .detail = jar.has_value()
                      ? jar->string()
                      : "scrcpy-server missing (place next to xiascreen.exe or pass --server-jar)",
    });

    checks.push_back(DoctorCheck{
        .name = "windows_usb_driver_policy",
        .ok = true,
        .detail = "Uses standard OEM WHQL ADB + inbox usbncm.sys (no custom WinUSB/Zadig replacement)",
    });

    return checks;
}

} // namespace works::dreamteam::xiascreen::platform
