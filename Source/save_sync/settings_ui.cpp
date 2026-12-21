#include "save_sync/service.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <memory>
#include <string>
#include <vector>

#include "DiabloUI/diabloui.h"
#include "DiabloUI/scrollbar.h"
#include "DiabloUI/selok.h"
#include "DiabloUI/ui_item.h"
#include "save_sync/credentials.hpp"
#include "utils/language.h"
#include "utils/sdl_compat.h"
#include "utils/sdl_geometry.h"
#include "utils/str_cat.hpp"

namespace devilution::save_sync {
namespace {

enum class Action {
	Enable,
	Host,
	Port,
	Username,
	Password,
	Key,
	Directory,
	HostKey,
	Download,
	Upload,
	Test,
	Sync,
	Last,
	Status,
	Back,
};

bool finished = false;
bool accepted = false;
size_t selection = 0;

void Selected(size_t index)
{
	selection = index;
	accepted = true;
	finished = true;
}

void Escaped()
{
	accepted = false;
	finished = true;
}

void CleanUi()
{
	UiInitList_clear();
	ArtBackground = std::nullopt;
	ArtBackgroundWidescreen = std::nullopt;
}

void Message(std::string_view message)
{
	const std::string text(message);
	UiSelOkDialog(_("Save synchronization").data(), text.c_str(), false);
	UiInitList_clear();
}

std::optional<std::string> Edit(std::string_view title, std::string_view current, size_t limit, bool password = false)
{
	std::array<char, 1025> buffer {};
	std::copy_n(current.begin(), std::min(current.size(), limit), buffer.begin());
	std::vector<std::unique_ptr<UiItemBase>> items;
	UiLoadBlackBackground();
	UiAddBackground(&items);
	UiAddLogo(&items);
	const auto pos = GetUIRectangle().position;
	items.push_back(std::make_unique<UiArtText>(title.data(), MakeSdlRect(pos.x + 24, pos.y + 180, 592, 40),
	    UiFlags::FontSize24 | UiFlags::ColorUiSilver | UiFlags::AlignCenter));
	items.push_back(std::make_unique<UiEdit>(title, buffer.data(), limit, true,
	    MakeSdlRect(pos.x + 40, pos.y + 260, 560, 40), UiFlags::FontSize24 | UiFlags::ColorUiGold, password));
	items.push_back(std::make_unique<UiArtTextButton>(_("OK"), UiFocusNavigationSelect,
	    MakeSdlRect(pos.x + 110, pos.y + 410, 180, 35), UiFlags::FontSize30 | UiFlags::ColorUiGold | UiFlags::AlignCenter));
	items.push_back(std::make_unique<UiArtTextButton>(_("Cancel"), UiFocusNavigationEsc,
	    MakeSdlRect(pos.x + 350, pos.y + 410, 180, 35), UiFlags::FontSize30 | UiFlags::ColorUiGold | UiFlags::AlignCenter));
	finished = false;
	accepted = false;
	if (password)
		SetSecretInput(true);
	UiInitList(nullptr, Selected, Escaped, items);
	auto suppressSecretCopy = [password](SDL_Event &event) {
		return password && event.type == SDL_EVENT_KEY_DOWN
		    && (SDLC_EventKey(event) == SDLK_C || SDLC_EventKey(event) == SDLK_X);
	};
	while (!finished) {
		UiClearScreen();
		UiPollAndRender(std::optional<tl::function_ref<bool(SDL_Event &)>> { suppressSecretCopy });
	}
	CleanUi();
	if (password)
		SetSecretInput(false);
	std::optional<std::string> result;
	if (accepted)
		result = buffer.data();
	if (password) {
		volatile char *bytes = buffer.data();
		for (size_t i = 0; i < buffer.size(); ++i)
			bytes[i] = 0;
	}
	return result;
}

std::string SettingRow(std::string_view name, std::string_view value)
{
	// Long paths and fingerprints are editable in the separate input screen.
	size_t length = std::min<size_t>(value.size(), 25);
	while (length < value.size() && length != 0 && (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80)
		--length;
	const auto display = std::string(value.substr(0, length)) + (length < value.size() ? "..." : "");
	return StrCat(name, ": ", display);
}

std::string_view OnOff(bool value)
{
	return value ? _("On") : _("Off");
}

} // namespace

void UiSettings()
{
	PrepareSettings();
	auto &settings = GetSettings();
	size_t focus = 0;
	while (true) {
		Poll();
		std::vector<std::unique_ptr<UiListItem>> rows;
		std::vector<std::unique_ptr<UiItemBase>> items;
		const auto add = [&](Action action, std::string label) {
			rows.push_back(std::make_unique<UiListItem>(std::move(label), static_cast<int>(action), UiFlags::ColorUiGold));
		};
		add(Action::Enable, SettingRow(_("Enable save synchronization"), OnOff(settings.enabled)));
		add(Action::Host, SettingRow(_("SFTP server"), settings.host));
		add(Action::Port, SettingRow(_("Port"), std::to_string(settings.port)));
		add(Action::Username, SettingRow(_("Username"), settings.username));
		add(Action::Password, SettingRow(_("Password / key passphrase"), settings.password.empty() ? _("Not set") : _("Set")));
		add(Action::Key, SettingRow(_("SSH private key file"), settings.privateKey.empty() ? _("Not set") : _("Set")));
		add(Action::Directory, SettingRow(_("Server directory"), settings.directory));
		add(Action::HostKey, SettingRow(_("Trusted host key (SHA-256)"), settings.hostKey.empty() ? _("Not set") : _("Set")));
		add(Action::Download, SettingRow(_("Automatically download"), OnOff(settings.autoDownload)));
		add(Action::Upload, SettingRow(_("Automatically upload"), OnOff(settings.autoUpload)));
		add(Action::Test, std::string(_("Test connection")));
		add(Action::Sync, std::string(_("Synchronize now")));
		add(Action::Last, std::string(_("Last successful synchronization")));
		add(Action::Status, std::string(_("Synchronization status")));
		add(Action::Back, std::string(_("Previous Menu")));

		UiLoadBlackBackground();
		LoadScrollBar();
		UiAddBackground(&items);
		UiAddLogo(&items);
		const auto pos = GetUIRectangle().position;
		items.push_back(std::make_unique<UiArtText>(_("Save synchronization").data(), MakeSdlRect(pos.x + 24, pos.y + 161, 592, 35),
		    UiFlags::FontSize30 | UiFlags::ColorUiSilver | UiFlags::AlignCenter));
		items.push_back(std::make_unique<UiList>(rows, 8, pos.x + 35, pos.y + 205, 535, 26, UiFlags::FontSize24 | UiFlags::AlignCenter));
		items.push_back(std::make_unique<UiScrollbar>((*ArtScrollBarBackground)[0], (*ArtScrollBarThumb)[0],
		    *ArtScrollBarArrow, MakeSdlRect(pos.x + 580, pos.y + 205, 25, 208)));
		items.push_back(std::make_unique<UiArtText>(_("Conflicts stop automatic overwrites.").data(),
		    MakeSdlRect(pos.x + 24, pos.y + 432, 592, 35), UiFlags::FontSize12 | UiFlags::ColorUiSilver | UiFlags::AlignCenter));
		finished = false;
		accepted = false;
		UiInitList(nullptr, Selected, Escaped, items, true, nullptr, nullptr, focus);
		while (!finished) {
			UiClearScreen();
			UiPollAndRender();
		}
		CleanUi();
		UnloadScrollBar();
		if (!accepted || static_cast<Action>(rows[selection]->m_value) == Action::Back)
			return;
		focus = selection;
		const auto editField = [&](std::string &field, std::string_view name, size_t limit) {
			if (auto value = Edit(name, field, limit))
				field = std::move(*value);
		};
		switch (static_cast<Action>(rows[selection]->m_value)) {
		case Action::Enable:
			settings.enabled = !settings.enabled;
			break;
		case Action::Host:
			editField(settings.host, _("SFTP server"), 255);
			break;
		case Action::Port:
			if (auto value = Edit(_("Port"), std::to_string(settings.port), 5)) {
				unsigned int port;
				const auto parsed = std::from_chars(value->data(), value->data() + value->size(), port);
				if (parsed.ec == std::errc {} && parsed.ptr == value->data() + value->size() && port > 0 && port <= 65535)
					settings.port = static_cast<uint16_t>(port);
				else
					Message(_("Invalid SFTP port."));
			}
			break;
		case Action::Username:
			editField(settings.username, _("Username"), 255);
			break;
		case Action::Password:
			if (auto value = Edit(_("Password / key passphrase"), {}, 512, true)) {
				if (!SavePassword(*value))
					Message(_("Credential not saved securely. It is available for this session only."));
				std::fill(value->begin(), value->end(), '\0');
			}
			break;
		case Action::Key:
			editField(settings.privateKey, _("SSH private key file"), 1024);
			break;
		case Action::Directory:
			editField(settings.directory, _("Server directory"), 1024);
			break;
		case Action::HostKey:
			editField(settings.hostKey, _("Trusted host key (SHA-256)"), 64);
			break;
		case Action::Download:
			settings.autoDownload = !settings.autoDownload;
			break;
		case Action::Upload:
			settings.autoUpload = !settings.autoUpload;
			break;
		case Action::Test:
			RunManual(true);
			break;
		case Action::Sync:
			RunManual(false);
			break;
		case Action::Last:
			Message(LastSuccessfulSync());
			break;
		case Action::Status:
			Poll();
			Message(StatusText());
			break;
		default:
			break;
		}
		if (static_cast<Action>(rows[focus]->m_value) <= Action::Upload) {
			ReloadPassword();
			if (!SaveSettings())
				Message(_("Unable to read or write local save synchronization data."));
		}
	}
}

} // namespace devilution::save_sync
