#include "adb/companion_reverse_manager.hpp"

#include <utility>

namespace works::dreamteam::xiascreen::adb {

AdbReverseBackend::AdbReverseBackend(std::filesystem::path adb_executable)
    : adb_(std::move(adb_executable)) {}

ReverseSetupStatus AdbReverseBackend::setup_tcp_reverse_no_rebind(
    std::string_view serial,
    std::uint16_t remote_port,
    std::uint16_t local_port,
    std::string& error_out) {
    return adb_.setup_tcp_reverse_no_rebind(serial, remote_port, local_port, error_out);
}

ReverseListResult AdbReverseBackend::list_reverses(std::string_view serial) {
    return adb_.list_reverses(serial);
}

bool AdbReverseBackend::remove_tcp_reverse(
    std::string_view serial,
    std::uint16_t remote_port,
    std::string& error_out) {
    return adb_.remove_tcp_reverse(serial, remote_port, error_out);
}

CompanionReverseManager::CompanionReverseManager(
    std::unique_ptr<ReverseCommandBackend> backend,
    std::uint16_t remote_port,
    std::uint16_t local_port)
    : backend_(std::move(backend)),
      remote_port_(remote_port),
      local_port_(local_port) {}

CompanionReverseManager::~CompanionReverseManager() {
    std::string ignored;
    (void)cleanup_owned(ignored);
}

std::optional<std::string> CompanionReverseManager::owned_serial() const {
    if (!owned_.has_value()) {
        return std::nullopt;
    }
    return owned_->serial;
}

std::string CompanionReverseManager::remote_spec() const {
    return "tcp:" + std::to_string(remote_port_);
}

std::string CompanionReverseManager::local_spec(std::uint16_t port) const {
    return "tcp:" + std::to_string(port);
}

ReverseAttachOutcome CompanionReverseManager::attach_or_verify(
    std::string_view serial,
    std::string& detail_out) {
    detail_out.clear();
    if (!backend_ || serial.empty() || remote_port_ == 0U || local_port_ == 0U) {
        detail_out = "Invalid reverse manager configuration";
        return ReverseAttachOutcome::Failed;
    }

    // Switching devices: always verify and remove the previous device's owned mapping first.
    if (owned_.has_value() && owned_->serial != serial) {
        std::string cleanup_detail;
        (void)cleanup_owned(cleanup_detail);
    }

    const std::string expected_remote = remote_spec();
    const std::string expected_local = local_spec(local_port_);

    // If we believe we already own this serial's mapping, verify it is still intact before re-mapping.
    if (owned_.has_value() && owned_->serial == serial && owned_->local_port == local_port_) {
        const auto list_res = backend_->list_reverses(serial);
        if (list_res.ok) {
            const auto existing = find_reverse_mapping(list_res.entries, expected_remote);
            if (existing.has_value()) {
                if (existing->local == expected_local) {
                    return ReverseAttachOutcome::AlreadyOwned;
                }
                // External replacement detected: relinquish ownership and never overwrite.
                owned_.reset();
                detail_out = "Existing mapping " + existing->remote + " -> " + existing->local +
                             " belongs to another endpoint";
                return ReverseAttachOutcome::ConflictSkipped;
            }
            // Mapping disappeared (for example adbd restarted); fall through to re-create with --no-rebind.
            owned_.reset();
        } else {
            owned_.reset();
        }
    }

    std::string setup_err;
    const auto status =
        backend_->setup_tcp_reverse_no_rebind(serial, remote_port_, local_port_, setup_err);
    if (status == ReverseSetupStatus::Mapped) {
        owned_ = OwnedMapping{
            .serial = std::string(serial),
            .local_port = local_port_,
        };
        return ReverseAttachOutcome::Mapped;
    }

    // A matching endpoint after a failed setup does not establish ownership.
    const auto list_res = backend_->list_reverses(serial);
    if (list_res.ok) {
        const auto existing = find_reverse_mapping(list_res.entries, expected_remote);
        if (existing.has_value()) {
            owned_.reset();
            detail_out = "Existing mapping " + existing->remote + " -> " + existing->local +
                         " was not created by this bridge";
            return ReverseAttachOutcome::ConflictSkipped;
        }
    }

    owned_.reset();
    detail_out = setup_err;
    if (status == ReverseSetupStatus::Conflict) {
        return ReverseAttachOutcome::ConflictSkipped;
    }
    return ReverseAttachOutcome::Failed;
}

ReverseCleanupOutcome CompanionReverseManager::cleanup_owned(std::string& detail_out) {
    detail_out.clear();
    if (!owned_.has_value()) {
        return ReverseCleanupOutcome::NoOwnedMapping;
    }

    const OwnedMapping mapping = *owned_;
    owned_.reset();

    if (!backend_) {
        return ReverseCleanupOutcome::NoOwnedMapping;
    }

    // Mandatory ownership check before removing tcp:18765.
    const auto list_res = backend_->list_reverses(mapping.serial);
    if (!list_res.ok) {
        detail_out = list_res.error;
        return ReverseCleanupOutcome::DeviceUnreachable;
    }

    const std::string expected_remote = remote_spec();
    const std::string expected_local = local_spec(mapping.local_port);
    const auto existing = find_reverse_mapping(list_res.entries, expected_remote);
    if (!existing.has_value()) {
        return ReverseCleanupOutcome::AlreadyAbsent;
    }

    if (existing->local != expected_local) {
        detail_out = "Refusing to remove mapping " + existing->remote + " -> " + existing->local +
                     " (expected " + expected_local + ")";
        return ReverseCleanupOutcome::OwnershipLostSkipped;
    }

    std::string remove_err;
    if (!backend_->remove_tcp_reverse(mapping.serial, remote_port_, remove_err)) {
        detail_out = remove_err;
        return ReverseCleanupOutcome::RemoveFailed;
    }

    return ReverseCleanupOutcome::Removed;
}

} // namespace works::dreamteam::xiascreen::adb
