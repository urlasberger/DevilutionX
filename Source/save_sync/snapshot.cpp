#include "save_sync/snapshot.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <system_error>

#include <picosha2.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace devilution::save_sync {
namespace {

namespace fs = std::filesystem;
constexpr std::string_view Header = "DVL-SFTP-SNAPSHOT-1\n";
constexpr std::string_view GenerationPrefix = "snapshot-";
constexpr size_t GenerationDigits = 16;

bool HexHash(std::string_view text)
{
	return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	});
}

template <typename T>
bool ParseNumber(std::string_view text, T &number)
{
	const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
	return !text.empty() && result.ec == std::errc {} && result.ptr == text.data() + text.size();
}

std::optional<std::string_view> TakeLine(std::string_view &text)
{
	const size_t newline = text.find('\n');
	if (newline == std::string_view::npos)
		return std::nullopt;
	const auto line = text.substr(0, newline);
	text.remove_prefix(newline + 1);
	return line;
}

std::optional<uint64_t> GenerationNumber(std::string_view name)
{
	if (!name.starts_with(GenerationPrefix) || name.size() != GenerationPrefix.size() + GenerationDigits + 1 + 64
	    || name[GenerationPrefix.size() + GenerationDigits] != '-'
	    || !HexHash(name.substr(name.size() - 64)))
		return std::nullopt;
	uint64_t number = 0;
	if (!ParseNumber(name.substr(GenerationPrefix.size(), GenerationDigits), number) || number == 0)
		return std::nullopt;
	return number;
}

bool ContainsAll(const Hashes &files, const Hashes &previous)
{
	return std::all_of(previous.begin(), previous.end(), [&](const auto &entry) {
		return files.find(entry.first) != files.end();
	});
}

bool ReadFile(const fs::path &path, size_t limit, std::string &data)
{
	std::error_code ec;
	if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec)
		return false;
	const auto size = fs::file_size(path, ec);
	if (ec || size > limit)
		return false;
	std::ifstream input(path, std::ios::binary);
	if (!input)
		return false;
	data.resize(static_cast<size_t>(size));
	input.read(data.data(), static_cast<std::streamsize>(data.size()));
	return input && input.peek() == std::char_traits<char>::eof() && !input.bad();
}

bool SyncPath(const fs::path &path, bool directory = false)
{
#ifdef _WIN32
	if (directory)
		return true; // Directory handles do not support FlushFileBuffers on Windows.
	const HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE)
		return false;
	const bool success = FlushFileBuffers(handle) != FALSE;
	CloseHandle(handle);
	return success;
#else
	const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | (directory ? O_DIRECTORY : 0));
	if (fd < 0)
		return false;
	const bool success = fsync(fd) == 0;
	close(fd);
	return success;
#endif
}

bool WriteFile(const fs::path &path, std::string_view data)
{
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out)
		return false;
	out.write(data.data(), static_cast<std::streamsize>(data.size()));
	out.close();
	return static_cast<bool>(out) && SyncPath(path);
}

bool Replace(const fs::path &source, const fs::path &destination)
{
#ifdef _WIN32
	return MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
	std::error_code ec;
	fs::rename(source, destination, ec);
	return !ec;
#endif
}

bool EnsureDirectory(const fs::path &path)
{
	std::error_code ec;
	fs::create_directories(path, ec);
	return !ec && fs::is_directory(fs::symlink_status(path, ec)) && !ec;
}

bool Exists(const fs::path &path)
{
	std::error_code ec;
	const auto state = fs::symlink_status(path, ec);
	// An inaccessible path is not a safe candidate for writing.
	return fs::exists(state) || (ec && ec != std::errc::no_such_file_or_directory);
}

std::optional<fs::path> NewBackupDirectory(const fs::path &directory)
{
	const auto state = directory / ".sftp-sync";
	const auto root = state / "backups";
	if (!EnsureDirectory(state) || !EnsureDirectory(root))
		return std::nullopt;
	const auto timestamp = std::chrono::system_clock::now().time_since_epoch().count();
	for (int i = 0; i < 100; ++i) {
		const auto path = root / (std::to_string(timestamp) + "-" + std::to_string(i));
		std::error_code ec;
		if (fs::create_directory(path, ec))
			return path;
		if (ec)
			return std::nullopt;
	}
	return std::nullopt;
}

} // namespace

bool IsSaveName(std::string_view name)
{
	const size_t dot = name.find('.');
	if (dot == std::string_view::npos)
		return false;
	const auto extension = name.substr(dot);
	if (extension != ".sv" && extension != ".hsv")
		return false;
	const auto stem = name.substr(0, dot);
	if (stem == "stash" || stem == "stash_spawn")
		return true;
	for (const std::string_view prefix : { "single_", "multi_", "spawn_", "share_" }) {
		if (!stem.starts_with(prefix))
			continue;
		const auto number = stem.substr(prefix.size());
		return !number.empty() && number.size() <= 2 && number != "99" && (number.size() == 1 || number.front() != '0')
		    && std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; });
	}
	return false;
}

std::string Hash(std::string_view bytes)
{
	return picosha2::hash256_hex_string(bytes.begin(), bytes.end());
}

Hashes FileHashes(const Files &files)
{
	Hashes hashes;
	for (const auto &[name, data] : files)
		hashes.emplace(name, Hash(data));
	return hashes;
}

std::optional<std::string> EncodeSnapshot(const Files &files)
{
	std::string bytes(Header);
	for (const auto &[name, data] : files) {
		if (!IsSaveName(name) || data.empty() || data.size() > MaxFileSize)
			return std::nullopt;
		const std::string line = name + " " + std::to_string(data.size()) + " " + Hash(data) + "\n";
		if (bytes.size() + line.size() + data.size() > MaxSnapshotSize)
			return std::nullopt;
		bytes += line;
		bytes += data;
	}
	return bytes;
}

std::optional<Files> DecodeSnapshot(std::string_view bytes)
{
	if (bytes.size() > MaxSnapshotSize || !bytes.starts_with(Header))
		return std::nullopt;
	bytes.remove_prefix(Header.size());
	Files files;
	while (!bytes.empty()) {
		const auto line = TakeLine(bytes);
		if (!line)
			return std::nullopt;
		const size_t first = line->find(' ');
		const size_t last = line->rfind(' ');
		if (first == std::string_view::npos || first == last)
			return std::nullopt;
		const auto name = line->substr(0, first);
		const auto hash = line->substr(last + 1);
		size_t length = 0;
		if (!IsSaveName(name) || !HexHash(hash) || !ParseNumber(line->substr(first + 1, last - first - 1), length)
		    || length == 0 || length > MaxFileSize || length > bytes.size())
			return std::nullopt;
		const auto data = bytes.substr(0, length);
		if (Hash(data) != hash || !files.emplace(name, data).second)
			return std::nullopt;
		bytes.remove_prefix(length);
	}
	return files;
}

std::optional<Files> ReadLocal(const fs::path &directory)
{
	Files files;
	std::error_code ec;
	size_t total = Header.size();
	fs::directory_iterator it(directory, ec);
	if (ec)
		return std::nullopt;
	for (const fs::directory_iterator end; it != end; it.increment(ec)) {
		if (ec)
			return std::nullopt;
		const auto &entry = *it;
		const auto name = entry.path().filename().u8string();
		const std::string filename(name.begin(), name.end());
		if (!IsSaveName(filename))
			continue;
		std::string bytes;
		if (!ReadFile(entry.path(), MaxFileSize, bytes) || bytes.empty())
			return std::nullopt;
		total += bytes.size() + 128;
		if (total > MaxSnapshotSize)
			return std::nullopt;
		files.emplace(filename, std::move(bytes));
	}
	if (ec)
		return std::nullopt;
	return files;
}

Result Synchronize(Backend &backend, const Files &local, const std::optional<Baseline> &baseline, bool upload, bool download)
{
	const Status lock = backend.Lock();
	if (lock != Status::Success)
		return { lock, {}, {} };

	Result result = [&]() -> Result {
		std::vector<std::string> names;
		if (!backend.List(names))
			return { Status::ServerError, {}, {} };
		std::string latest;
		std::map<uint64_t, std::string> seen;
		uint64_t generation = 0;
		for (const auto &name : names) {
			if (!name.starts_with(GenerationPrefix))
				continue;
			const auto number = GenerationNumber(name);
			if (!number || !seen.emplace(*number, name).second)
				return { Status::IntegrityError, {}, {} };
			if (*number > generation) {
				generation = *number;
				latest = name;
			}
		}

		Files remote;
		if (!latest.empty()) {
			std::string bytes;
			if (!backend.Read(latest, bytes))
				return { Status::ServerError, {}, {} };
			if (Hash(bytes) != latest.substr(latest.size() - 64))
				return { Status::IntegrityError, {}, {} };
			auto decoded = DecodeSnapshot(bytes);
			if (!decoded)
				return { Status::IntegrityError, {}, {} };
			remote = std::move(*decoded);
		}

		const auto localHashes = FileHashes(local);
		const auto remoteHashes = FileHashes(remote);
		if (baseline) {
			const auto previousGeneration = GenerationNumber(baseline->generation);
			if ((!baseline->generation.empty() && (!previousGeneration || *previousGeneration > generation
			                                           || (*previousGeneration == generation && baseline->generation != latest)))
			    || !ContainsAll(localHashes, baseline->hashes) || !ContainsAll(remoteHashes, baseline->hashes))
				return { Status::Conflict, {}, {} };
		}
		if (localHashes == remoteHashes)
			return { Status::NoChanges, {}, Baseline { latest, localHashes } };

		const bool localChanged = baseline ? localHashes != baseline->hashes : !local.empty();
		const bool remoteChanged = baseline ? remoteHashes != baseline->hashes : !remote.empty();
		// Treat the entire collection as one unit. Independent slot changes can
		// still be related by stash transfers; do not silently merge them.
		if (localChanged && remoteChanged)
			return { Status::Conflict, {}, {} };
		if (remoteChanged) {
			if (!download)
				return { Status::Pending, {}, {} };
			return { Status::Success, std::move(remote), Baseline { latest, remoteHashes } };
		}
		if (!upload)
			return { Status::Pending, {}, {} };
		if (!ContainsAll(localHashes, remoteHashes))
			return { Status::Conflict, {}, {} };

		auto bytes = EncodeSnapshot(local);
		if (!bytes || generation >= 9999999999999999ULL)
			return { Status::LocalError, {}, {} };
		std::string digits = std::to_string(generation + 1);
		digits.insert(0, GenerationDigits - digits.size(), '0');
		const std::string next = std::string(GenerationPrefix) + digits + "-" + Hash(*bytes);
		if (!backend.Publish(next, *bytes))
			return { Status::ServerError, {}, {} };
		return { Status::Success, {}, Baseline { next, localHashes } };
	}();

	if (!backend.Unlock() && (result.status == Status::Success || result.status == Status::NoChanges))
		return { Status::Locked, {}, {} };
	return result;
}

bool ReadBaseline(const fs::path &path, std::optional<Baseline> &baseline)
{
	baseline.reset();
	if (!Exists(path))
		return true;
	std::string bytes;
	if (!ReadFile(path, 128 * 1024, bytes))
		return false;
	std::string_view remaining(bytes);
	const auto generation = TakeLine(remaining);
	if (!generation || (!generation->empty() && !GenerationNumber(*generation)))
		return false;
	Baseline parsed { std::string(*generation), {} };
	while (!remaining.empty()) {
		const auto line = TakeLine(remaining);
		if (!line)
			return false;
		const auto space = line->find(' ');
		if (space == std::string_view::npos)
			return false;
		const auto name = line->substr(0, space);
		const auto hash = line->substr(space + 1);
		if (!IsSaveName(name) || !HexHash(hash) || !parsed.hashes.emplace(name, hash).second)
			return false;
	}
	baseline = std::move(parsed);
	return true;
}

bool WriteBaseline(const fs::path &path, const Baseline &baseline)
{
	std::string bytes = baseline.generation + "\n";
	for (const auto &[name, hash] : baseline.hashes)
		bytes += name + " " + hash + "\n";
	return WriteStateFile(path, bytes);
}

bool WriteStateFile(const fs::path &path, std::string_view bytes)
{
	if (!EnsureDirectory(path.parent_path()))
		return false;
	auto temporary = path;
	temporary += ".new";
	if (Exists(temporary))
		return false;
	return WriteFile(temporary, bytes) && Replace(temporary, path) && SyncPath(path.parent_path(), true);
}

bool RecoveryRequired(const fs::path &directory)
{
	return Exists(directory / ".sftp-sync" / "transaction");
}

Status Install(const fs::path &directory, const Files &original, const Files &download, SaveValidator validate)
{
	if (RecoveryRequired(directory))
		return Status::RecoveryRequired;
	const auto current = ReadLocal(directory);
	if (!current || *current != original)
		return Status::Conflict;
	if (!ContainsAll(FileHashes(download), FileHashes(original)))
		return Status::Conflict;
	const auto backup = NewBackupDirectory(directory);
	if (!backup)
		return Status::LocalError;
	for (const auto &[name, data] : original) {
		if (!WriteFile(*backup / name, data))
			return Status::LocalError;
	}
	const auto incoming = *backup / "incoming";
	if (!EnsureDirectory(incoming))
		return Status::LocalError;
	for (const auto &[name, data] : download) {
		if (!IsSaveName(name) || !WriteFile(incoming / name, data))
			return Status::LocalError;
		std::string verify;
		if (!ReadFile(incoming / name, MaxFileSize, verify) || verify != data || (validate != nullptr && !validate(incoming / name, name)))
			return Status::IntegrityError;
	}
	if (!SyncPath(incoming, true) || !SyncPath(*backup, true) || !SyncPath(backup->parent_path(), true))
		return Status::LocalError;
	// Recheck after staging: the caller may have another local process writing saves.
	const auto beforeInstall = ReadLocal(directory);
	if (!beforeInstall || *beforeInstall != original)
		return Status::Conflict;
	const auto transaction = directory / ".sftp-sync" / "transaction";
	std::error_code ec;
	if (!fs::create_directory(transaction, ec))
		return Status::RecoveryRequired;
	if (!WriteFile(transaction / "backup.txt", backup->filename().string())
	    || !SyncPath(transaction, true) || !SyncPath(transaction.parent_path(), true))
		return Status::RecoveryRequired;
	// The transaction marker is retained until every replace succeeds.
	// A crash or I/O error leaves the original set intact in backups/.
	for (const auto &[name, data] : download) {
		if (!Replace(incoming / name, directory / name))
			return Status::RecoveryRequired;
	}
	if (!SyncPath(directory, true) || !SyncPath(incoming, true))
		return Status::RecoveryRequired;
	fs::remove(transaction / "backup.txt", ec);
	if (ec || !fs::remove(transaction, ec) || !SyncPath(transaction.parent_path(), true))
		return Status::RecoveryRequired;
	fs::remove(incoming, ec);
	return Status::Success;
}

} // namespace devilution::save_sync
