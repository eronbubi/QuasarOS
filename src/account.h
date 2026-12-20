// QuasarOS - QuasarOS Account (account.cpp): sign in, end-to-end encrypted sync of settings, Dock,
// widgets, notes, reminders and calendars between PCs.
#pragma once
#include "common.h"

namespace q::account {

void Open(const std::wstring& arg);
bool IsOpen();
void Close();
HWND Window();
void TestCmd(const std::wstring& cmd);

void Start();                  // shell start: loads the saved sign-in
void Tick();                   // every second (qapps::Tick): syncs after local changes and every minute
void Shutdown();
std::wstring Email();          // empty when signed out
std::wstring StatusText();     // "Synced at 14:05", "Syncing…", an error

} // namespace q::account
