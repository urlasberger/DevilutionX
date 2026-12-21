#include "save_sync/service.hpp"

#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <thread>

#include "DiabloUI/diabloui.h"
#include "DiabloUI/selok.h"
#include "engine/demomode.h"
#include "game_mode.hpp"
#include "headless_mode.hpp"
#include "mpq/mpq_reader.hpp"
#include "mpq/mpq_writer.hpp"
#include "save_sync/credentials.hpp"
#include "utils/language.h"
#include "utils/paths.h"

namespace devilution::save_sync {
namespace {

namespace fs = std::filesystem;

fs::path SaveDirectory()
{
	const std::string &path = paths::PrefPath();
	return path.empty() ? fs::path(".") : fs::u8path(path);
}

fs::path StateDirectory()
{
	return SaveDirectory() / ".sftp-sync";
}

fs::path BaselinePath(const Settings &settings)
{
	return StateDirectory() / (EndpointId(settings) + ".baseline");
}

bool ValidateSave(const fs::path &path, std::string_view name)
{
	const auto utf8 = path.u8string();
	const std::string filename(utf8.begin(), utf8.end());
	auto archive = MpqArchive::Open(filename.c_str());
	if (!archive)
		return false;
	const auto readable = [&](std::string_view member) {
		const size_t size = archive->GetFileSize(member);
		if (size == 0 || size > MaxFileSize)
			return false;
		size_t length = 0;
		int32_t error = 0;
		const auto data = archive->ReadFile(member, length, error);
		return data != nullptr && error == 0 && length != 0;
	};
	if (name.starts_with("stash")) {
		const bool hasSingle = archive->HasFile("spstashitems");
		const bool hasMulti = archive->HasFile("mpstashitems");
		return (hasSingle || hasMulti) && (!hasSingle || readable("spstashitems")) && (!hasMulti || readable("mpstashitems"));
	}
	return readable("hero");
}

std::optional<Files> ReadGameSaves()
{
	const auto directory = SaveDirectory();
	auto files = ReadLocal(directory);
	if (files) {
		for (const auto &[name, bytes] : *files) {
			if (!ValidateSave(directory / name, name))
				return std::nullopt;
		}
	}
	return files;
}

struct State {
	Settings settings;
	std::thread worker;
	std::atomic<bool> cancel { false };
	std::atomic<bool> done { true };
	Files original;
	std::optional<Files> pending;
	Result result { Status::NoChanges, {}, {} };
	Status lastStatus = Status::NoChanges;
	bool testOnly = false;
	bool hasResult = false;
	std::string endpoint;
	std::string loadedEndpoint;

	~State()
	{
		cancel.store(true);
		if (worker.joinable())
			worker.join();
	}
};

State &GetState()
{
	static State state;
	static const bool loaded = [&] {
		std::ifstream in(StateDirectory() / "settings", std::ios::binary);
		Settings settings;
		unsigned int port = 22;
		if (in >> settings.enabled >> settings.autoDownload >> settings.autoUpload
		    >> std::quoted(settings.host) >> port >> std::quoted(settings.username)
		    >> std::quoted(settings.directory) >> std::quoted(settings.hostKey) >> std::quoted(settings.privateKey)
		    && port > 0 && port <= 65535) {
			settings.port = static_cast<uint16_t>(port);
			state.settings = std::move(settings);
		}
		state.loadedEndpoint = EndpointId(state.settings);
		if (ValidSettings(state.settings)) {
			if (auto secret = LoadSecret(state.loadedEndpoint))
				state.settings.password = std::move(*secret);
		}
		return true;
	}();
	(void)loaded;
	return state;
}

bool InTestMode()
{
	return demo::IsRunning() || demo::IsRecording() || HeadlessMode;
}

std::string_view Message(Status status)
{
	switch (status) {
	case Status::Success:
		return _("Save synchronization successful.");
	case Status::NoChanges:
		return _("Save sets are identical.");
	case Status::Pending:
		return _("Save changes are pending.");
	case Status::Conflict:
		return _("Save conflict. Neither version was overwritten.");
	case Status::Cancelled:
		return _("Save synchronization cancelled.");
	case Status::LocalError:
		return _("Unable to read or write local save synchronization data.");
	case Status::ServerError:
		return _("SFTP connection or transfer failed.");
	case Status::HostKeyMismatch:
		return _("SSH host key does not match. Connection refused.");
	case Status::AuthenticationFailed:
		return _("SFTP authentication failed.");
	case Status::ConfigurationError:
		return _("Check the SFTP settings and trusted host key.");
	case Status::Locked:
		return _("SFTP directory locked or not writable.");
	case Status::IntegrityError:
		return _("Server snapshot failed integrity verification.");
	case Status::RecoveryRequired:
		return _("Save recovery required. See the synchronization documentation.");
	}
	return _("Save synchronization failed.");
}

void ShowStatus(Status status)
{
	const std::string message(Message(status));
	UiSelOkDialog(_("Save synchronization").data(), message.c_str(), false);
	UiInitList_clear();
}

bool Start(Files files, bool upload, bool download, bool testOnly)
{
	auto &state = GetState();
	if (state.worker.joinable())
		return false;
	if (RecoveryRequired(SaveDirectory()) && !testOnly) {
		state.lastStatus = Status::RecoveryRequired;
		state.hasResult = true;
		return false;
	}
	std::optional<Baseline> baseline;
	if (!testOnly && !ReadBaseline(BaselinePath(state.settings), baseline)) {
		state.lastStatus = Status::LocalError;
		state.hasResult = true;
		return false;
	}
	state.original = std::move(files);
	state.testOnly = testOnly;
	state.endpoint = EndpointId(state.settings);
	state.cancel.store(false);
	state.done.store(false);
	state.worker = std::thread([&state, settings = state.settings, baseline = std::move(baseline), upload, download, testOnly] {
		state.result = RunSftp(settings, state.original, baseline, upload, download, testOnly, state.cancel);
		state.done.store(true);
	});
	return true;
}

bool CaptureAndStart(bool upload, bool download, bool testOnly)
{
	auto &state = GetState();
	if (testOnly)
		return Start({}, false, false, true);
	auto files = ReadGameSaves();
	if (!files) {
		state.lastStatus = Status::LocalError;
		state.hasResult = true;
		return false;
	}
	return Start(std::move(*files), upload, download, false);
}

bool RecordSuccess()
{
	// A timestamp is for display only; never used in conflict decisions.
	return WriteStateFile(StateDirectory() / (GetState().endpoint + ".last"),
	    std::to_string(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())));
}

void Finish()
{
	auto &state = GetState();
	if (!state.worker.joinable() || !state.done.load())
		return;
	state.worker.join();
	auto result = std::move(state.result);
	if (state.cancel.load())
		result = { Status::Cancelled, {}, {} };
	if (state.endpoint != EndpointId(state.settings))
		result = { Status::Cancelled, {}, {} };
	if (result.download) {
		// Downloads are requested only from the main menu's modal dialog.
		// Cancellation leaves files untouched even if the transfer completed.
		result.status = Install(SaveDirectory(), state.original, *result.download, ValidateSave);
	}
	if ((result.status == Status::Success || result.status == Status::NoChanges) && result.baseline) {
		if (!WriteBaseline(BaselinePath(state.settings), *result.baseline) || !RecordSuccess())
			result.status = Status::LocalError;
	}
	state.original.clear();
	state.lastStatus = result.status;
	state.hasResult = true;
}

int Progress()
{
	return GetState().done.load() ? 100 : 50;
}

bool Wait()
{
	auto &state = GetState();
	if (!state.worker.joinable())
		return true;
	if (!state.done.load()) {
		UiInitList_clear();
	}
	if (!state.done.load() && !UiProgressDialog(Progress)) {
		state.cancel.store(true);
		state.lastStatus = Status::Cancelled;
		state.hasResult = true;
		return false;
	}
	Finish();
	return true;
}

bool IsFailure(Status status)
{
	return status != Status::Success && status != Status::NoChanges && status != Status::Pending;
}

} // namespace

Settings &GetSettings()
{
	return GetState().settings;
}

bool SaveSettings()
{
	const auto &settings = GetSettings();
	// Never include the password/passphrase in this file.
	std::ostringstream out;
	out << settings.enabled << ' ' << settings.autoDownload << ' ' << settings.autoUpload << '\n'
	    << std::quoted(settings.host) << ' ' << settings.port << ' ' << std::quoted(settings.username) << '\n'
	    << std::quoted(settings.directory) << '\n' << std::quoted(settings.hostKey) << '\n' << std::quoted(settings.privateKey) << '\n';
	return WriteStateFile(StateDirectory() / "settings", out.str());
}

void ReloadPassword()
{
	auto &state = GetState();
	const auto endpoint = EndpointId(state.settings);
	if (endpoint == state.loadedEndpoint)
		return;
	state.loadedEndpoint = endpoint;
	state.settings.password.clear();
	if (ValidSettings(state.settings)) {
		if (auto secret = LoadSecret(endpoint))
			state.settings.password = std::move(*secret);
	}
}

bool SavePassword(std::string_view password)
{
	auto &settings = GetSettings();
	settings.password = password;
	return ValidSettings(settings) && StoreSecret(EndpointId(settings), password);
}

std::string_view StatusText()
{
	const auto &state = GetState();
	if (state.worker.joinable() && !state.done.load())
		return _("Synchronizing saves...");
	if (!state.hasResult)
		return _("Not synchronized in this session");
	if (state.testOnly && state.lastStatus == Status::Success)
		return _("SFTP connection successful.");
	return Message(state.lastStatus);
}

std::string LastSuccessfulSync()
{
	std::ifstream in(StateDirectory() / (EndpointId(GetSettings()) + ".last"));
	std::time_t timestamp;
	if (!(in >> timestamp))
		return std::string(_("Never"));
	std::tm time {};
#ifdef _WIN32
	if (localtime_s(&time, &timestamp) != 0)
		return std::string(_("Never"));
#else
	if (localtime_r(&timestamp, &time) == nullptr)
		return std::string(_("Never"));
#endif
	std::ostringstream out;
	out << std::put_time(&time, "%Y-%m-%d %H:%M");
	return out.str();
}

bool BeforeCharacterSelection()
{
	if (InTestMode())
		return true;
	if (RecoveryRequired(SaveDirectory())) {
		ShowStatus(Status::RecoveryRequired);
		return false;
	}
	auto &state = GetState();
	if (!state.settings.enabled || (!state.settings.autoDownload && !state.settings.autoUpload))
		return true;
	if (!Wait())
		return true; // Cancellation permits normal offline play.
	state.pending.reset();
	if (CaptureAndStart(state.settings.autoUpload, state.settings.autoDownload, false))
		Wait();
	if (IsFailure(state.lastStatus) && state.lastStatus != Status::Cancelled)
		ShowStatus(state.lastStatus);
	return !RecoveryRequired(SaveDirectory());
}

void OnSaveCompleted(uint64_t errorsBefore)
{
	if (InTestMode())
		return;
	auto &state = GetState();
	if (!state.settings.enabled || !state.settings.autoUpload || RecoveryRequired(SaveDirectory()))
		return;
	if (MpqWriter::ErrorCount() != errorsBefore) {
		state.pending.reset();
		state.lastStatus = Status::LocalError;
		state.hasResult = true;
		return;
	}
	// Capture only on the main thread, after both MPQ writers have closed.
	// Keep at most one waiting immutable set, replacing it with newer saves.
	auto files = ReadGameSaves();
	if (!files) {
		state.lastStatus = Status::LocalError;
		state.hasResult = true;
		return;
	}
	state.pending = std::move(*files);
	Poll();
}

void Poll()
{
	if (InTestMode())
		return;
	auto &state = GetState();
	Finish();
	if (!state.worker.joinable() && state.pending && state.settings.enabled && state.settings.autoUpload) {
		auto files = std::move(*state.pending);
		state.pending.reset();
		Start(std::move(files), true, false, false);
	}
}

void FlushBeforeExit()
{
	if (InTestMode())
		return;
	auto &state = GetState();
	if (!state.settings.enabled)
		return;
	if (!Wait())
		return;
	Poll();
	if (!Wait())
		return;
	if (IsFailure(state.lastStatus) || state.lastStatus == Status::Pending)
		ShowStatus(state.lastStatus);
}

void PrepareSettings()
{
	if (Wait()) {
		Poll();
		Wait();
	}
	GetState().pending.reset();
}

void RunManual(bool testOnly)
{
	auto &state = GetState();
	if (!Wait())
		return;
	state.pending.reset();
	if (CaptureAndStart(true, true, testOnly) && !Wait())
		return;
	if (testOnly && state.lastStatus == Status::Success)
		UiSelOkDialog(_("Save synchronization").data(), _("SFTP connection successful.").data(), false);
	else
		ShowStatus(state.lastStatus);
}

} // namespace devilution::save_sync
