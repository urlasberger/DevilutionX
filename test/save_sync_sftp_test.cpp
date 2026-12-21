#include "save_sync/sftp_backend.hpp"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

namespace devilution::save_sync {
namespace {

std::string Environment(const char *name)
{
	const char *value = std::getenv(name);
	return value != nullptr ? value : "";
}

// Opt in explicitly. The directory must be newly created and empty, with a
// test-only username. Never configure a real player's server directory here.
TEST(SaveSyncSftp, DisposableLocalServer)
{
	if (Environment("DVL_SFTP_TEST_ALLOW_WRITE") != "yes")
		GTEST_SKIP() << "Set DVL_SFTP_TEST_ALLOW_WRITE=yes for a disposable local SFTP server";
	Settings settings;
	settings.host = Environment("DVL_SFTP_TEST_HOST");
	settings.username = Environment("DVL_SFTP_TEST_USER");
	settings.directory = Environment("DVL_SFTP_TEST_DIRECTORY");
	settings.hostKey = Environment("DVL_SFTP_TEST_HOST_KEY");
	settings.password = Environment("DVL_SFTP_TEST_PASSWORD");
	const std::string port = Environment("DVL_SFTP_TEST_PORT");
	unsigned int parsedPort = 0;
	const auto parsed = std::from_chars(port.data(), port.data() + port.size(), parsedPort);
	ASSERT_TRUE(parsed.ec == std::errc {} && parsed.ptr == port.data() + port.size() && parsedPort > 0 && parsedPort <= 65535);
	settings.port = static_cast<uint16_t>(parsedPort);
	// The integration suite never accesses an external server.
	ASSERT_TRUE(settings.host == "127.0.0.1" || settings.host == "::1" || settings.host == "localhost");
	ASSERT_TRUE(settings.username.starts_with("dvl-test"));
	const auto slash = settings.directory.find_last_of('/');
	ASSERT_TRUE(slash != std::string::npos && std::string_view(settings.directory).substr(slash + 1).starts_with("devilutionx-sftp-test-"));
	ASSERT_TRUE(ValidSettings(settings));
	ASSERT_FALSE(settings.password.empty());

	std::atomic<bool> cancel { false };
	ASSERT_EQ(RunSftp(settings, {}, {}, false, false, true, cancel).status, Status::Success);
	Settings wrongPin = settings;
	wrongPin.hostKey.front() = wrongPin.hostKey.front() == '0' ? '1' : '0';
	EXPECT_EQ(RunSftp(wrongPin, {}, {}, false, false, true, cancel).status, Status::HostKeyMismatch);
	Settings wrongPassword = settings;
	wrongPassword.password += "-invalid-test-password";
	EXPECT_EQ(RunSftp(wrongPassword, {}, {}, false, false, true, cancel).status, Status::AuthenticationFailed);
	cancel.store(true);
	EXPECT_EQ(RunSftp(settings, {}, {}, false, false, true, cancel).status, Status::Cancelled);
	cancel.store(false);

	const auto empty = RunSftp(settings, {}, {}, false, true, false, cancel);
	ASSERT_EQ(empty.status, Status::NoChanges) << "Use a fresh empty test directory";
	ASSERT_TRUE(empty.baseline && empty.baseline->generation.empty());
	const Files files { { "single_0.sv", "disposable test hero" }, { "stash.sv", "disposable test stash" } };
	const auto upload = RunSftp(settings, files, empty.baseline, true, true, false, cancel);
	ASSERT_EQ(upload.status, Status::Success);
	ASSERT_TRUE(upload.baseline);
	const auto download = RunSftp(settings, {}, {}, true, true, false, cancel);
	ASSERT_EQ(download.status, Status::Success);
	ASSERT_TRUE(download.download);
	EXPECT_EQ(*download.download, files);

	Files changed = files;
	changed["single_0.sv"] = "disposable changed hero";
	ASSERT_EQ(RunSftp(settings, changed, upload.baseline, true, true, false, cancel).status, Status::Success);
	Files conflict = files;
	conflict["stash.sv"] = "disposable conflict";
	EXPECT_EQ(RunSftp(settings, conflict, upload.baseline, true, true, false, cancel).status, Status::Conflict);
	// No cleanup of files: leave test generations for inspection. The test
	// administrator may remove the explicitly disposable directory afterward.
}

} // namespace
} // namespace devilution::save_sync
