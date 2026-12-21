#pragma once

#ifdef DEVILUTIONX_SFTP_SYNC
#include <string_view>

#include "save_sync/sftp_backend.hpp"

namespace devilution::save_sync {

Settings &GetSettings();
bool SaveSettings();
bool SavePassword(std::string_view password);
void ReloadPassword();
std::string_view StatusText();
std::string LastSuccessfulSync();

// These functions are called on the game's main thread only.
void UiSettings();
void PrepareSettings();
void RunManual(bool testOnly);
bool BeforeCharacterSelection();
void OnSaveCompleted(uint64_t errorsBefore);
void Poll();
void FlushBeforeExit();

} // namespace devilution::save_sync
#endif
