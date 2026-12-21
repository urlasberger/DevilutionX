#include "save_sync/snapshot.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace devilution::save_sync {
namespace {

namespace fs = std::filesystem;

class MemoryBackend : public Backend {
public:
	Status Lock() override
	{
		if (failure != Status::Success)
			return failure;
		if (locked)
			return Status::Locked;
		locked = true;
		return Status::Success;
	}

	bool Unlock() override
	{
		locked = false;
		return true;
	}

	bool List(std::vector<std::string> &names) override
	{
		for (const auto &[name, data] : committed)
			names.push_back(name);
		return true;
	}

	bool Read(const std::string &name, std::string &bytes) override
	{
		const auto it = committed.find(name);
		if (it == committed.end())
			return false;
		bytes = it->second;
		if (interruptRead) {
			bytes.resize(bytes.size() / 2);
			return false;
		}
		if (corruptRead)
			bytes.back() ^= 1;
		return true;
	}

	bool Publish(const std::string &name, std::string_view bytes) override
	{
		if (interruptWrite) {
			temporary = std::string(bytes.substr(0, bytes.size() / 2));
			return false;
		}
		return committed.emplace(name, bytes).second;
	}

	std::map<std::string, std::string> committed;
	std::string temporary;
	Status failure = Status::Success;
	bool locked = false;
	bool interruptRead = false;
	bool interruptWrite = false;
	bool corruptRead = false;
};

const Files FirstSave {
	{ "single_0.sv", "test warrior" },
	{ "multi_1.hsv", "test hellfire multiplayer character" },
	{ "stash.sv", "test stash items" },
};

TEST(SaveSync, AllowedNamesAreStrict)
{
	for (const std::string_view name : { "single_0.sv", "multi_98.hsv", "spawn_1.sv", "share_2.sv", "stash.hsv", "stash_spawn.sv" })
		EXPECT_TRUE(IsSaveName(name)) << name;
	for (const std::string_view name : { "../single_0.sv", "single_00.sv", "multi_99.sv", "multi_100.sv", "demo_0_reference_single_0.sv",
	         "single_0.tmp", "single_1.mod", "diablo.ini", "DIABDAT.MPQ", "credentials", "stash.sv.exe", "C:\\stash.sv" })
		EXPECT_FALSE(IsSaveName(name)) << name;
}

TEST(SaveSync, SnapshotRoundTripAndIntegrity)
{
	EXPECT_EQ(Hash("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	Files files = FirstSave;
	files["single_0.sv"] = std::string("bytes\0\n", 7);
	auto bytes = EncodeSnapshot(files);
	ASSERT_TRUE(bytes);
	EXPECT_EQ(DecodeSnapshot(*bytes), files);
	bytes->back() ^= 1;
	EXPECT_FALSE(DecodeSnapshot(*bytes));
	EXPECT_FALSE(DecodeSnapshot("DVL-SFTP-SNAPSHOT-1\n../bad 1 invalid\nx"));
}

TEST(SaveSync, InitialUploadThenDownloadOnAnotherDevice)
{
	MemoryBackend backend;
	const auto upload = Synchronize(backend, FirstSave, {}, true, true);
	ASSERT_EQ(upload.status, Status::Success);
	ASSERT_TRUE(upload.baseline);
	EXPECT_EQ(backend.committed.size(), 1);
	const auto download = Synchronize(backend, {}, {}, true, true);
	ASSERT_EQ(download.status, Status::Success);
	ASSERT_TRUE(download.download);
	EXPECT_EQ(*download.download, FirstSave);
	EXPECT_EQ(download.baseline->generation, upload.baseline->generation);
	EXPECT_EQ(Synchronize(backend, FirstSave, upload.baseline, true, true).status, Status::NoChanges);
}

TEST(SaveSync, OfflineChangesAndSharedStashAreOneGeneration)
{
	MemoryBackend backend;
	const auto initial = Synchronize(backend, FirstSave, {}, true, true);
	ASSERT_TRUE(initial.baseline);
	Files changed = FirstSave;
	changed["single_0.sv"] = "hero acquired an item";
	changed["stash.sv"] = "item removed from stash";
	backend.failure = Status::ServerError;
	EXPECT_EQ(Synchronize(backend, changed, initial.baseline, true, false).status, Status::ServerError);
	EXPECT_EQ(backend.committed.size(), 1);
	backend.failure = Status::Success;
	const auto uploaded = Synchronize(backend, changed, initial.baseline, true, false);
	ASSERT_EQ(uploaded.status, Status::Success);
	EXPECT_EQ(backend.committed.size(), 2);
	const auto download = Synchronize(backend, FirstSave, initial.baseline, true, true);
	ASSERT_TRUE(download.download);
	EXPECT_EQ(*download.download, changed);
}

TEST(SaveSync, RemoteOnlyChangeCannotBeOverwrittenByUploadOnly)
{
	MemoryBackend backend;
	const auto initial = Synchronize(backend, FirstSave, {}, true, true);
	Files changed = FirstSave;
	changed["stash.sv"] = "new stash";
	ASSERT_EQ(Synchronize(backend, changed, initial.baseline, true, true).status, Status::Success);
	const auto result = Synchronize(backend, FirstSave, initial.baseline, true, false);
	EXPECT_EQ(result.status, Status::Pending);
	EXPECT_FALSE(result.baseline);
	EXPECT_EQ(backend.committed.size(), 2);
}

TEST(SaveSync, ConflictingDeviceChangesDoNotMergeEvenWhenDisjoint)
{
	MemoryBackend backend;
	const auto initial = Synchronize(backend, FirstSave, {}, true, true);
	Files a = FirstSave;
	Files b = FirstSave;
	a["single_0.sv"] = "device A";
	b["stash.sv"] = "device B";
	ASSERT_EQ(Synchronize(backend, a, initial.baseline, true, true).status, Status::Success);
	const auto conflict = Synchronize(backend, b, initial.baseline, true, true);
	EXPECT_EQ(conflict.status, Status::Conflict);
	EXPECT_FALSE(conflict.download);
	EXPECT_FALSE(conflict.baseline);
	EXPECT_EQ(backend.committed.size(), 2);
	EXPECT_EQ(Synchronize(backend, b, {}, true, true).status, Status::Conflict);
}

TEST(SaveSync, DeletionIsAlwaysProtected)
{
	MemoryBackend backend;
	const auto initial = Synchronize(backend, FirstSave, {}, true, true);
	Files removed = FirstSave;
	removed.erase("single_0.sv");
	EXPECT_EQ(Synchronize(backend, removed, initial.baseline, true, true).status, Status::Conflict);
	EXPECT_EQ(backend.committed.size(), 1);
	backend.committed.clear();
	EXPECT_EQ(Synchronize(backend, FirstSave, initial.baseline, true, true).status, Status::Conflict);
}

TEST(SaveSync, FailedTransferNeverPublishesOrInstalls)
{
	MemoryBackend backend;
	const auto initial = Synchronize(backend, FirstSave, {}, true, true);
	Files changed = FirstSave;
	changed["stash.sv"] = "changed";
	backend.interruptWrite = true;
	EXPECT_EQ(Synchronize(backend, changed, initial.baseline, true, true).status, Status::ServerError);
	EXPECT_FALSE(backend.temporary.empty());
	EXPECT_EQ(backend.committed.size(), 1);
	EXPECT_FALSE(backend.locked);
	backend.interruptWrite = false;
	backend.interruptRead = true;
	auto result = Synchronize(backend, {}, {}, true, true);
	EXPECT_EQ(result.status, Status::ServerError);
	EXPECT_FALSE(result.download);
	backend.interruptRead = false;
	backend.corruptRead = true;
	result = Synchronize(backend, {}, {}, true, true);
	EXPECT_EQ(result.status, Status::IntegrityError);
	EXPECT_FALSE(result.download);
}

TEST(SaveSync, LockPreventsConcurrentWriters)
{
	MemoryBackend backend;
	backend.locked = true;
	EXPECT_EQ(Synchronize(backend, FirstSave, {}, true, true).status, Status::Locked);
	EXPECT_TRUE(backend.locked);
	EXPECT_TRUE(backend.committed.empty());
}

TEST(SaveSync, BackendFailuresDoNotChangeLocalOrRemote)
{
	MemoryBackend backend;
	for (const auto failure : { Status::AuthenticationFailed, Status::HostKeyMismatch, Status::ServerError, Status::Cancelled }) {
		backend.failure = failure;
		const auto result = Synchronize(backend, FirstSave, {}, true, true);
		EXPECT_EQ(result.status, failure);
		EXPECT_FALSE(result.download);
		EXPECT_FALSE(result.baseline);
		EXPECT_TRUE(backend.committed.empty());
	}
}

class LocalSaveSyncTest : public testing::Test {
protected:
	void SetUp() override
	{
		const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto root = fs::temp_directory_path();
		for (int i = 0; i < 100; ++i) {
			const auto candidate = root / ("devilutionx-sftp-test-" + std::to_string(stamp) + "-" + std::to_string(i));
			std::error_code ec;
			if (fs::create_directory(candidate, ec)) {
				directory = candidate;
				return;
			}
		}
		FAIL() << "Unable to create isolated test directory";
	}

	void TearDown() override
	{
		if (!directory.empty()) {
			std::error_code ec;
			fs::remove_all(directory, ec);
		}
	}

	fs::path directory;
};

TEST_F(LocalSaveSyncTest, DownloadBacksUpOriginalAndPersistsBaseline)
{
	ASSERT_EQ(Install(directory, {}, FirstSave), Status::Success);
	EXPECT_EQ(ReadLocal(directory), FirstSave);
	Files changed = FirstSave;
	changed["stash.sv"] = "downloaded stash";
	ASSERT_EQ(Install(directory, FirstSave, changed), Status::Success);
	EXPECT_EQ(ReadLocal(directory), changed);
	bool found = false;
	for (const auto &entry : fs::directory_iterator(directory / ".sftp-sync" / "backups")) {
		if (ReadLocal(entry.path()) == FirstSave)
			found = true;
	}
	EXPECT_TRUE(found);
	const auto state = directory / ".sftp-sync" / "test.baseline";
	MemoryBackend backend;
	const auto result = Synchronize(backend, changed, {}, true, true);
	ASSERT_TRUE(result.baseline);
	ASSERT_TRUE(WriteBaseline(state, *result.baseline));
	std::optional<Baseline> loaded;
	ASSERT_TRUE(ReadBaseline(state, loaded));
	ASSERT_TRUE(loaded);
	EXPECT_EQ(loaded->generation, result.baseline->generation);
	EXPECT_EQ(loaded->hashes, result.baseline->hashes);
}

TEST_F(LocalSaveSyncTest, RestoreCompletePreviousSetFromBackup)
{
	ASSERT_EQ(Install(directory, {}, FirstSave), Status::Success);
	Files changed = FirstSave;
	changed["stash.sv"] = "new stash";
	changed["single_0.sv"] = "changed warrior";
	ASSERT_EQ(Install(directory, FirstSave, changed), Status::Success);
	std::optional<Files> restored;
	for (const auto &entry : fs::directory_iterator(directory / ".sftp-sync" / "backups")) {
		auto backup = ReadLocal(entry.path());
		if (backup == FirstSave) {
			restored = std::move(backup);
			break;
		}
	}
	ASSERT_TRUE(restored);
	ASSERT_EQ(Install(directory, changed, *restored), Status::Success);
	EXPECT_EQ(ReadLocal(directory), FirstSave);
}

TEST_F(LocalSaveSyncTest, LocalChangeSinceCaptureAndRecoveryMarkerPreventInstall)
{
	ASSERT_EQ(Install(directory, {}, FirstSave), Status::Success);
	std::ofstream(directory / "stash.sv", std::ios::binary | std::ios::trunc) << "local changes";
	const auto before = ReadLocal(directory);
	ASSERT_TRUE(before);
	EXPECT_EQ(Install(directory, FirstSave, FirstSave), Status::Conflict);
	EXPECT_EQ(ReadLocal(directory), before);
	ASSERT_TRUE(fs::create_directory(directory / ".sftp-sync" / "transaction"));
	EXPECT_TRUE(RecoveryRequired(directory));
	EXPECT_EQ(Install(directory, *before, FirstSave), Status::RecoveryRequired);
	EXPECT_EQ(ReadLocal(directory), before);
}

TEST_F(LocalSaveSyncTest, NonSaveFilesAreIgnoredAndNeverDeleted)
{
	std::ofstream(directory / "diablo.ini") << "test settings";
	std::ofstream(directory / "DIABDAT.MPQ") << "test data";
	std::ofstream(directory / "single_0.tmp") << "unfinished local save";
	ASSERT_EQ(Install(directory, {}, FirstSave), Status::Success);
	EXPECT_EQ(ReadLocal(directory), FirstSave);
	EXPECT_TRUE(fs::exists(directory / "diablo.ini"));
	EXPECT_TRUE(fs::exists(directory / "DIABDAT.MPQ"));
	EXPECT_TRUE(fs::exists(directory / "single_0.tmp"));
}

} // namespace
} // namespace devilution::save_sync
