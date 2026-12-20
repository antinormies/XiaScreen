#include "adb/companion_reverse_manager.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace works::dreamteam::xiascreen::adb {
namespace {

struct RecordedCall {
    std::string op; // "setup_no_rebind", "list", "remove"
    std::string serial;
    std::uint16_t remote_port = 0;
    std::uint16_t local_port = 0;
};

class FakeReverseBackend final : public ReverseCommandBackend {
public:
    ReverseSetupStatus setup_tcp_reverse_no_rebind(
        std::string_view serial,
        std::uint16_t remote_port,
        std::uint16_t local_port,
        std::string& error_out) override {
        calls.push_back(RecordedCall{
            .op = "setup_no_rebind",
            .serial = std::string(serial),
            .remote_port = remote_port,
            .local_port = local_port,
        });
        const std::string key(serial);
        if (unreachable_serials[key]) {
            error_out = "adb: error: device '" + key + "' not found";
            return ReverseSetupStatus::Failed;
        }
        const std::string remote = "tcp:" + std::to_string(remote_port);
        const std::string local = "tcp:" + std::to_string(local_port);
        auto& table = device_mappings[key];
        if (table.contains(remote)) {
            error_out = "adb: error: cannot rebind existing socket";
            return ReverseSetupStatus::Conflict;
        }
        table[remote] = local;
        return ReverseSetupStatus::Mapped;
    }

    ReverseListResult list_reverses(std::string_view serial) override {
        calls.push_back(RecordedCall{
            .op = "list",
            .serial = std::string(serial),
        });
        const std::string key(serial);
        if (unreachable_serials[key]) {
            return ReverseListResult{
                .ok = false,
                .entries = {},
                .error = "adb: error: device '" + key + "' not found",
            };
        }
        ReverseListResult result;
        result.ok = true;
        for (const auto& [remote, local] : device_mappings[key]) {
            result.entries.push_back(AdbReverseEntry{
                .transport = "UsbFfs",
                .remote = remote,
                .local = local,
            });
        }
        return result;
    }

    bool remove_tcp_reverse(
        std::string_view serial,
        std::uint16_t remote_port,
        std::string& error_out) override {
        calls.push_back(RecordedCall{
            .op = "remove",
            .serial = std::string(serial),
            .remote_port = remote_port,
        });
        const std::string key(serial);
        if (unreachable_serials[key]) {
            error_out = "adb: error: device '" + key + "' not found";
            return false;
        }
        device_mappings[key].erase("tcp:" + std::to_string(remote_port));
        return true;
    }

    std::map<std::string, std::map<std::string, std::string>> device_mappings;
    std::map<std::string, bool> unreachable_serials;
    std::vector<RecordedCall> calls;
};

TEST(CompanionReverseManagerTest, ParsesReverseListOutputAcrossFormatsAndPlatformLineEndings) {
    const std::string output =
        "* daemon not running; starting now at tcp:5037\r\n"
        "* daemon started successfully\r\n"
        "UsbFfs tcp:18765 tcp:51234\r\n"
        "(reverse) localabstract:scrcpy_0123abcd tcp:42000\n"
        "host-19\ttcp:9000\ttcp:9001\n"
        "tcp:7777 tcp:8888\r\n"
        "malformed single token\n";

    const auto entries = parse_reverse_list_output(output);
    ASSERT_EQ(entries.size(), 4U);

    EXPECT_EQ(entries[0].transport, "UsbFfs");
    EXPECT_EQ(entries[0].remote, "tcp:18765");
    EXPECT_EQ(entries[0].local, "tcp:51234");

    EXPECT_EQ(entries[1].transport, "(reverse)");
    EXPECT_EQ(entries[1].remote, "localabstract:scrcpy_0123abcd");
    EXPECT_EQ(entries[1].local, "tcp:42000");

    EXPECT_EQ(entries[2].transport, "host-19");
    EXPECT_EQ(entries[2].remote, "tcp:9000");
    EXPECT_EQ(entries[2].local, "tcp:9001");

    EXPECT_TRUE(entries[3].transport.empty());
    EXPECT_EQ(entries[3].remote, "tcp:7777");
    EXPECT_EQ(entries[3].local, "tcp:8888");

    const auto found = find_reverse_mapping(entries, "tcp:18765");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->local, "tcp:51234");
    EXPECT_FALSE(find_reverse_mapping(entries, "tcp:9999").has_value());
}

TEST(CompanionReverseManagerTest, MapsWithNoRebindAndVerifiesOwnershipBeforeRemoval) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    CompanionReverseManager manager(std::move(backend), 18765U, 51234U);

    std::string detail;
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_TRUE(manager.has_owned_mapping());
    EXPECT_EQ(manager.owned_serial(), "DEV_USB_1");
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:51234");

    // Re-verifying the same active serial checks ownership without re-binding.
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::AlreadyOwned);

    // Cleanup must verify ownership with --list before calling --remove.
    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::Removed);
    EXPECT_FALSE(manager.has_owned_mapping());
    EXPECT_FALSE(fake->device_mappings["DEV_USB_1"].contains("tcp:18765"));

    ASSERT_EQ(fake->calls.size(), 2U);
    EXPECT_EQ(fake->calls[0].op, "list");
    EXPECT_EQ(fake->calls[0].serial, "DEV_USB_1");
    EXPECT_EQ(fake->calls[1].op, "remove");
    EXPECT_EQ(fake->calls[1].serial, "DEV_USB_1");
    EXPECT_EQ(fake->calls[1].remote_port, 18765U);

    // Second cleanup is a no-op with zero ADB calls.
    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::NoOwnedMapping);
    EXPECT_TRUE(fake->calls.empty());
}

TEST(CompanionReverseManagerTest, HandlesConflictWithoutReplacingOrRemovingExternalMapping) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    fake->device_mappings["DEV_USB_1"]["tcp:18765"] = "tcp:9999";

    CompanionReverseManager manager(std::move(backend), 18765U, 51234U);

    std::string detail;
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::ConflictSkipped);
    EXPECT_FALSE(manager.has_owned_mapping());
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:9999");

    // Cleanup must never touch an unowned conflicting mapping.
    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::NoOwnedMapping);
    EXPECT_TRUE(fake->calls.empty());
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:9999");

    // Once the external tool releases tcp:18765, reattach recovers cleanly.
    fake->device_mappings["DEV_USB_1"].erase("tcp:18765");
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_TRUE(manager.has_owned_mapping());
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:51234");
}

TEST(CompanionReverseManagerTest, MatchingExternalMappingRemainsUnownedUntilSetupSucceeds) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    auto& mappings = fake->device_mappings["DEV_USB_1"];
    mappings["tcp:18765"] = "tcp:51234";
    CompanionReverseManager manager(std::move(backend), 18765U, 51234U);

    std::string detail;
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::ConflictSkipped);
    EXPECT_FALSE(manager.has_owned_mapping());
    ASSERT_EQ(fake->calls.size(), 2U);
    EXPECT_EQ(fake->calls[0].op, "setup_no_rebind");
    EXPECT_EQ(fake->calls[1].op, "list");

    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::NoOwnedMapping);
    EXPECT_TRUE(fake->calls.empty());
    ASSERT_TRUE(mappings.contains("tcp:18765"));
    EXPECT_EQ(mappings.at("tcp:18765"), "tcp:51234");

    mappings.erase("tcp:18765");
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::AlreadyOwned);
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::Removed);
    EXPECT_FALSE(mappings.contains("tcp:18765"));
}

TEST(CompanionReverseManagerTest, RefusesToRemoveIfExternalProcessReplacedOwnedMapping) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    CompanionReverseManager manager(std::move(backend), 18765U, 51234U);

    std::string detail;
    ASSERT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);

    // Simulate another process overwriting tcp:18765 externally.
    fake->device_mappings["DEV_USB_1"]["tcp:18765"] = "tcp:60000";

    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::OwnershipLostSkipped);
    EXPECT_FALSE(manager.has_owned_mapping());
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:60000");

    // Only --list was called; --remove was NOT called.
    ASSERT_EQ(fake->calls.size(), 1U);
    EXPECT_EQ(fake->calls[0].op, "list");
}

TEST(CompanionReverseManagerTest, CleansUpOnDeviceSwitchDisconnectAndRecoversOnReattachAndAdbdReset) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    CompanionReverseManager manager(std::move(backend), 18765U, 51234U);

    std::string detail;
    ASSERT_EQ(manager.attach_or_verify("192.168.1.42:5555", detail), ReverseAttachOutcome::Mapped);
    EXPECT_EQ(fake->device_mappings["192.168.1.42:5555"]["tcp:18765"], "tcp:51234");

    // Switching from Wi-Fi serial to USB serial verifies & removes old serial first.
    ASSERT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_FALSE(fake->device_mappings["192.168.1.42:5555"].contains("tcp:18765"));
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:51234");

    // Simulate adbd restart dropping the reverse while device stays selected.
    fake->device_mappings["DEV_USB_1"].erase("tcp:18765");
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:51234");

    // Simulate physical USB unplug (device unreachable on disconnect cleanup).
    fake->unreachable_serials["DEV_USB_1"] = true;
    fake->device_mappings["DEV_USB_1"].clear();
    fake->calls.clear();
    EXPECT_EQ(manager.cleanup_owned(detail), ReverseCleanupOutcome::DeviceUnreachable);
    EXPECT_FALSE(manager.has_owned_mapping());
    ASSERT_EQ(fake->calls.size(), 1U);
    EXPECT_EQ(fake->calls[0].op, "list");

    // Reattach same USB phone -> recovers mapping cleanly.
    fake->unreachable_serials["DEV_USB_1"] = false;
    EXPECT_EQ(manager.attach_or_verify("DEV_USB_1", detail), ReverseAttachOutcome::Mapped);
    EXPECT_EQ(fake->device_mappings["DEV_USB_1"]["tcp:18765"], "tcp:51234");
}

TEST(CompanionReverseManagerTest, DestructorCleansUpOwnedMappingAutomatically) {
    auto backend = std::make_unique<FakeReverseBackend>();
    auto* fake = backend.get();
    bool removed_in_dtor = false;

    class ObservingBackend final : public ReverseCommandBackend {
    public:
        ObservingBackend(FakeReverseBackend* inner, bool* removed_flag)
            : inner_(inner), removed_flag_(removed_flag) {}

        ReverseSetupStatus setup_tcp_reverse_no_rebind(
            std::string_view serial,
            std::uint16_t remote_port,
            std::uint16_t local_port,
            std::string& error_out) override {
            return inner_->setup_tcp_reverse_no_rebind(serial, remote_port, local_port, error_out);
        }

        ReverseListResult list_reverses(std::string_view serial) override {
            return inner_->list_reverses(serial);
        }

        bool remove_tcp_reverse(
            std::string_view serial,
            std::uint16_t remote_port,
            std::string& error_out) override {
            const bool ok = inner_->remove_tcp_reverse(serial, remote_port, error_out);
            if (ok) {
                *removed_flag_ = true;
            }
            return ok;
        }

    private:
        FakeReverseBackend* inner_;
        bool* removed_flag_;
    };

    {
        CompanionReverseManager manager(
            std::make_unique<ObservingBackend>(fake, &removed_in_dtor),
            18765U,
            51234U);
        std::string detail;
        ASSERT_EQ(manager.attach_or_verify("DEV_SHUTDOWN", detail), ReverseAttachOutcome::Mapped);
    }

    EXPECT_TRUE(removed_in_dtor);
    EXPECT_FALSE(fake->device_mappings["DEV_SHUTDOWN"].contains("tcp:18765"));
}

#ifndef _WIN32
TEST(CompanionReverseManagerTest, AdbCommandsInvokesExactNoRebindListAndRemoveCliArgs) {
    const auto unique_tag = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / ("xiascreen_fake_adb_" + unique_tag);
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::create_directories(tmp_dir, ec)) << ec.message();

    struct CleanupGuard {
        std::filesystem::path dir;
        ~CleanupGuard() {
            std::error_code rm_ec;
            std::filesystem::remove_all(dir, rm_ec);
        }
    } cleanup{tmp_dir};

    const std::filesystem::path fake_adb = tmp_dir / "fake_adb.sh";
    const std::filesystem::path log_file = tmp_dir / "invocations.log";
    const std::filesystem::path conflict_flag = tmp_dir / "conflict.flag";

    {
        std::ofstream script(fake_adb);
        ASSERT_TRUE(script.is_open());
        script << "#!/bin/sh\n"
               << "printf '%s\\n' \"$*\" >> \"" << log_file.string() << "\"\n"
               << "if [ \"$4\" = \"--no-rebind\" ]; then\n"
               << "  if [ -f \"" << conflict_flag.string() << "\" ]; then\n"
               << "    echo 'adb: error: cannot rebind existing socket' >&2\n"
               << "    exit 1\n"
               << "  fi\n"
               << "  exit 0\n"
               << "fi\n"
               << "if [ \"$4\" = \"--list\" ]; then\n"
               << "  printf 'UsbFfs tcp:18765 tcp:54321\\n'\n"
               << "  exit 0\n"
               << "fi\n"
               << "if [ \"$4\" = \"--remove\" ]; then\n"
               << "  exit 0\n"
               << "fi\n"
               << "exit 1\n";
    }
    ASSERT_EQ(::chmod(fake_adb.c_str(), 0755), 0);

    const AdbCommands adb_cmds(fake_adb);
    std::string err;
    EXPECT_EQ(
        adb_cmds.setup_tcp_reverse_no_rebind("SER_TEST", 18765U, 54321U, err),
        ReverseSetupStatus::Mapped);

    const auto listed = adb_cmds.list_reverses("SER_TEST");
    ASSERT_TRUE(listed.ok);
    ASSERT_EQ(listed.entries.size(), 1U);
    EXPECT_EQ(listed.entries[0].remote, "tcp:18765");
    EXPECT_EQ(listed.entries[0].local, "tcp:54321");

    EXPECT_TRUE(adb_cmds.remove_tcp_reverse("SER_TEST", 18765U, err));

    // Verify conflict exit path maps to ReverseSetupStatus::Conflict.
    {
        std::ofstream flag(conflict_flag);
        flag << "1\n";
    }
    EXPECT_EQ(
        adb_cmds.setup_tcp_reverse_no_rebind("SER_TEST", 18765U, 54321U, err),
        ReverseSetupStatus::Conflict);

    std::ifstream in(log_file);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
    }
    ASSERT_EQ(lines.size(), 4U);
    EXPECT_EQ(lines[0], "-s SER_TEST reverse --no-rebind tcp:18765 tcp:54321");
    EXPECT_EQ(lines[1], "-s SER_TEST reverse --list");
    EXPECT_EQ(lines[2], "-s SER_TEST reverse --remove tcp:18765");
    EXPECT_EQ(lines[3], "-s SER_TEST reverse --no-rebind tcp:18765 tcp:54321");
}
#endif

} // namespace
} // namespace works::dreamteam::xiascreen::adb
