#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "save_sync/snapshot.hpp"

namespace devilution::save_sync {

struct Settings {
	bool enabled = false;
	bool autoDownload = true;
	bool autoUpload = true;
	std::string host;
	uint16_t port = 22;
	std::string username;
	std::string directory;
	std::string hostKey; // SHA-256, 64 lowercase hex characters
	std::string password; // session memory only; never serialized
	std::string privateKey; // optional local key file, password is its passphrase
};

bool ValidSettings(const Settings &settings);
std::string EndpointId(const Settings &settings);

// The caller owns cancellation and performs all network work off the UI thread.
Result RunSftp(const Settings &settings, const Files &local, const std::optional<Baseline> &baseline,
    bool upload, bool download, bool testOnly, const std::atomic<bool> &cancel);

} // namespace devilution::save_sync
