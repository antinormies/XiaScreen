#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::platform {

struct DoctorCheck {
    std::string name;
    bool ok = false;
    std::string detail;
};

struct CommandResult {
    int exit_code = -1;
    std::string output;
};

// RAII runtime guard: configures OS-specific high-res timing, scheduler class, and sleep prevention.
class PlatformRuntimeGuard {
public:
    PlatformRuntimeGuard();
    ~PlatformRuntimeGuard();

    PlatformRuntimeGuard(const PlatformRuntimeGuard&) = delete;
    PlatformRuntimeGuard& operator=(const PlatformRuntimeGuard&) = delete;

    [[nodiscard]] std::string_view os_name() const noexcept;
    [[nodiscard]] bool high_res_timer_active() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// RAII child process wrapper (prevents orphaned adb/scrcpy processes on Linux and Windows).
class ChildProcess {
public:
    ChildProcess();
    ~ChildProcess();

    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;
    ChildProcess(ChildProcess&&) noexcept;
    ChildProcess& operator=(ChildProcess&&) noexcept;

    [[nodiscard]] bool start(const std::vector<std::string>& args);
    [[nodiscard]] bool is_running() const;
    void terminate();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::uint64_t now_epoch_us() noexcept;
void sleep_precise(std::chrono::microseconds duration) noexcept;

[[nodiscard]] std::filesystem::path current_executable_dir();
[[nodiscard]] std::filesystem::path default_config_dir();
[[nodiscard]] std::optional<std::filesystem::path> find_adb_executable();
[[nodiscard]] std::optional<std::filesystem::path> find_scrcpy_server_jar(
    const std::optional<std::filesystem::path>& explicit_override);

[[nodiscard]] CommandResult run_command_capture(
    const std::vector<std::string>& args,
    std::chrono::milliseconds timeout = std::chrono::milliseconds{10000});

[[nodiscard]] std::vector<DoctorCheck> run_platform_doctor(
    const std::optional<std::filesystem::path>& explicit_server_jar);

} // namespace works::dreamteam::xiascreen::platform
