// QuasarOS - the built-in apps (3.0): Notes, Reminders, Calculator, Activity Monitor, Calendar,
// Screen Time and the QuasarOS Account. They appear in Launchpad, Spotlight and the Dock like
// installed apps: AppEntry::launch and ::iconPath are "quasaros:<id>".
#pragma once
#include "apps.h"

namespace q::qapps {

std::vector<AppEntry> Entries();             // for apps::All()
bool Has(const std::wstring& key);           // key = quasaros.<id>
std::wstring KeyFor(const std::wstring& id); // notes -> quasaros.notes
std::wstring IdForName(const std::wstring& name);   // "Kalender", "Calendar" or the name in the UI language -> calendar
std::wstring NameOf(const std::wstring& id);         // the app's name in the UI language
void Open(const std::wstring& id, const std::wstring& arg = L"");
bool IsOpen(const std::wstring& key);
void Close(const std::wstring& key);
HWND Window(const std::wstring& key);
std::vector<AppEntry> Running();             // open built-in apps (Dock)
void DrawIcon(ID2D1DeviceContext* dc, const std::wstring& id, const D2D1_RECT_F& r, float opacity = 1.0f);
void TestCmd(const std::wstring& cmd);       // headless.cpp: "app <id> [args]"
void Tick();                                 // every second (shell clock): alerts, Screen Time, sync
int Badge(const std::wstring& iconPath);     // the number on an app's Dock icon (0: none); "quasaros:reminders" ...
void Shutdown();                             // the shell stops: save what is pending

} // namespace q::qapps

// Small helpers for the apps' own files in the data folder (one record per line, tab separated).
namespace q::store {
std::wstring Esc(const std::wstring& s);     // \ -> \\, tab -> \t, newline -> \n
std::wstring Unesc(const std::wstring& s);
std::vector<std::wstring> Split(const std::wstring& line, wchar_t sep = L'\t');
std::vector<std::wstring> ReadLines(const std::wstring& path);
bool WriteLines(const std::wstring& path, const std::vector<std::wstring>& lines);   // atomic
std::wstring NewId();                        // random 16 hex chars
double Now();                                // seconds since 1970 (UTC)
std::wstring Path(const wchar_t* name);      // g.dataDir\name
SYSTEMTIME ToLocal(double epoch);
double FromLocal(const SYSTEMTIME& st);
std::wstring TimeText(double epoch);         // 14:05 (local format)
std::wstring ShortDate(double epoch);        // today: time, yesterday, weekday this week, else the short date
std::wstring LongDate(double epoch, bool withTime);   // 20 December 2026 at 21:14 (local format)
std::wstring DayKey(double epoch);           // 2026-12-20 (local day)
// Change counter: bumped whenever an app saves (the cloud sync watches it).
void Touched(const wchar_t* what);
int Generation();
}
