#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace devilution::save_sync {

using Files = std::map<std::string, std::string>;
using Hashes = std::map<std::string, std::string>;

constexpr size_t MaxFileSize = 64 * 1024 * 1024;
constexpr size_t MaxSnapshotSize = 256 * 1024 * 1024;

enum class Status {
	Success,
	NoChanges,
	Pending,
	Conflict,
	Cancelled,
	LocalError,
	ServerError,
	HostKeyMismatch,
	AuthenticationFailed,
	ConfigurationError,
	Locked,
	IntegrityError,
	RecoveryRequired,
};

// Only stock Diablo, Hellfire and shareware save names, never arbitrary paths.
bool IsSaveName(std::string_view name);
std::string Hash(std::string_view bytes);
Hashes FileHashes(const Files &files);
std::optional<std::string> EncodeSnapshot(const Files &files);
std::optional<Files> DecodeSnapshot(std::string_view bytes);
std::optional<Files> ReadLocal(const std::filesystem::path &directory);

struct Baseline {
	std::string generation;
	Hashes hashes;
};

struct Result {
	Status status;
	std::optional<Files> download;
	std::optional<Baseline> baseline;
};

// All names passed to the backend are generated internally, relative to a
// dedicated server directory. Publish must not replace an existing generation.
class Backend {
public:
	virtual ~Backend() = default;
	virtual Status Lock() = 0;
	virtual bool Unlock() = 0;
	virtual bool List(std::vector<std::string> &names) = 0;
	virtual bool Read(const std::string &name, std::string &bytes) = 0;
	virtual bool Publish(const std::string &name, std::string_view bytes) = 0;
};

Result Synchronize(Backend &backend, const Files &local, const std::optional<Baseline> &baseline, bool upload, bool download);
bool ReadBaseline(const std::filesystem::path &path, std::optional<Baseline> &baseline);
bool WriteBaseline(const std::filesystem::path &path, const Baseline &baseline);
bool WriteStateFile(const std::filesystem::path &path, std::string_view bytes);

// Never called by the network thread. Checks that the complete local set has
// not changed since capture. The backup and recovery marker precede replacement.
using SaveValidator = bool (*)(const std::filesystem::path &path, std::string_view name);
Status Install(const std::filesystem::path &directory, const Files &original, const Files &download, SaveValidator validate = nullptr);
bool RecoveryRequired(const std::filesystem::path &directory);

} // namespace devilution::save_sync
