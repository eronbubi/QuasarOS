// QuasarOS - update check ("There is a new QuasarOS version available") and installer.
#pragma once
#include <string>
#include <windows.h>

namespace q {
extern const wchar_t* kQuasarVersion;   // this build, e.g. "2.0.0"
// Asks GitHub for the latest release in the background; shows the card when it is newer.
void CheckForUpdates(bool userAsked);
// --apply-update <src> <dst> <pid>: waits for <pid>, copies the new files, starts QuasarOS.
int ApplyUpdate(const std::wstring& src, const std::wstring& dst, DWORD pid);
} // namespace q
