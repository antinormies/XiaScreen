#pragma once

#include "adb/adb_client.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::adb {

// Strictly limited backend interface: exposes only --no-rebind setup, list, and remove.
// Never supports replacing an existing reverse mapping.
class ReverseCommandBackend {
public:
    virtual ~ReverseCommandBackend() = default;

    [[nodiscard]] virtual ReverseSetupStatus setup_tcp_reverse_no_rebind(
        std::string_view serial,
        std::uint16_t remote_port,
        std::uint16_t local_port,
        std::string& error_out) = 0;

    [[nodiscard]] virtual ReverseListResult list_reverses(std::string_view serial) = 0;

    [[nodiscard]] virtual bool remove_tcp_reverse(
        std::string_view serial,
        std::uint16_t remote_port,
        std::string& error_out) = 0;
};

class AdbReverseBackend final : public ReverseCommandBackend {
public:
    explicit AdbReverseBackend(std::filesystem::path adb_executable);

    [[nodiscard]] ReverseSetupStatus setup_tcp_reverse_no_rebind(
        std::string_view serial,
        std::uint16_t remote_port,
        std::uint16_t local_port,
        std::string& error_out) override;

    [[nodiscard]] ReverseListResult list_reverses(std::string_view serial) override;

    [[nodiscard]] bool remove_tcp_reverse(
        std::string_view serial,
        std::uint16_t remote_port,
        std::string& error_out) override;

private:
    AdbCommands adb_;
};

enum class ReverseAttachOutcome : std::uint8_t {
    Mapped,
    AlreadyOwned,
    ConflictSkipped,
    Failed,
};

enum class ReverseCleanupOutcome : std::uint8_t {
    NoOwnedMapping,
    Removed,
    AlreadyAbsent,
    OwnershipLostSkipped,
    DeviceUnreachable,
    RemoveFailed,
};

// Manages the phone-facing status reverse mapping (tcp:18765 -> tcp:<ephemeral PC status port>).
// Enforces non-destructive conflict handling, ownership verification before removal, and RAII cleanup.
class CompanionReverseManager {
public:
    CompanionReverseManager(
        std::unique_ptr<ReverseCommandBackend> backend,
        std::uint16_t remote_port,
        std::uint16_t local_port);

    ~CompanionReverseManager();

    CompanionReverseManager(const CompanionReverseManager&) = delete;
    CompanionReverseManager& operator=(const CompanionReverseManager&) = delete;
    CompanionReverseManager(CompanionReverseManager&&) = delete;
    CompanionReverseManager& operator=(CompanionReverseManager&&) = delete;

    [[nodiscard]] ReverseAttachOutcome attach_or_verify(
        std::string_view serial,
        std::string& detail_out);

    [[nodiscard]] ReverseCleanupOutcome cleanup_owned(std::string& detail_out);

    [[nodiscard]] bool has_owned_mapping() const noexcept { return owned_.has_value(); }
    [[nodiscard]] std::optional<std::string> owned_serial() const;
    [[nodiscard]] std::uint16_t remote_port() const noexcept { return remote_port_; }
    [[nodiscard]] std::uint16_t local_port() const noexcept { return local_port_; }

private:
    struct OwnedMapping {
        std::string serial;
        std::uint16_t local_port = 0;
    };

    [[nodiscard]] std::string remote_spec() const;
    [[nodiscard]] std::string local_spec(std::uint16_t port) const;

    std::unique_ptr<ReverseCommandBackend> backend_;
    std::uint16_t remote_port_ = 0;
    std::uint16_t local_port_ = 0;
    std::optional<OwnedMapping> owned_;
};

} // namespace works::dreamteam::xiascreen::adb
