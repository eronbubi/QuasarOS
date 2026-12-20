// QuasarOS - changes to Windows itself, always backed up first and fully reversible.
// Rule: whenever QuasarOS is not running, Windows looks exactly as before.
#pragma once
#include "common.h"

namespace q::sys {
// Windows' own minimise animation (replaced by the Genie). Not written to the user profile:
// it comes back at the next sign-in in any case.
void DisableMinAnimate();
void SetArrowScale(float k);   // big pointer while "shake to find" runs
void RestoreMinAnimate();

// Restores whatever a previous (crashed) run left behind, then records the current state.
void PrepareBackup();
// Restores every change listed in backup.ini and deletes it. Safe to call more than once.
void RestoreAll();
bool HasPendingBackup();
// Windows is shutting down or signing out and QuasarOS starts again at sign-in: restore only
// the session things (taskbar, reserved space, pointers) and keep wallpaper and lock screen,
// so the lock screen and the desktop already look like macOS before QuasarOS runs.
void KeepLookForNextSession();

// Windows taskbar
void HideTaskbar();
void KeepTaskbarHidden();       // called periodically; Explorer sometimes shows it again
void ShowTaskbar();

// Reserved screen space for the menu bar (top) and the Dock (bottom).
void RegisterAppbars(int topHeight, int bottomHeight);
void UnregisterAppbars();
void OnAppbarMessage(HWND h, WPARAM wp, LPARAM lp);

// macOS-style mouse pointers (session only, never written to the registry).
void ApplyCursors();
void RestoreCursors();

// Own wallpaper in a macOS 27 style (only if the current wallpaper is a plain picture).
void ApplyWallpaper();
void RestoreWallpaper();

// Lock screen picture (Windows API). Off unless enabled in settings.
bool ApplyLockScreen();
void RestoreLockScreen();

// Switching single features off while the shell runs: restore and forget the backup entry.
void DisableCursors();
void DisableWallpaper();
void DisableLockScreen();
// Paths for the wallpaper previews in the settings.
std::wstring QuasarWallpaperFile(int pick = -1);   // -1: the chosen one (setting wallpaperPick)
int QuasarWallpaperCount();
int DynamicSlot();                 // 3.0 dynamic wallpaper: 0 dawn, 1 morning, 2 day, 3 evening, 4 night
std::wstring OriginalWallpaperPath();

// Lock screen before sign-in (all users): Windows only shows a machine-wide picture there.
// Needs administrator rights: SetSystemLockScreen starts QuasarOS elevated (UAC prompt).
void SetSystemLockScreen(bool on);
int RunSystemLockScreen(const std::wstring& arg);   // the elevated part: picture path or "off"

// Watchdog: a second process that restores everything if the shell dies.
void StartWatchdog();
void StopWatchdog();

// App icon drawn at runtime (tray, windows).
HICON MakeLogoIcon(int size);

// Fullscreen detection. A window counts when it covers the whole monitor and is not maximized.
// With maximizedToo a maximized window that covers the whole monitor counts as well (used for
// hiding the bars, which would otherwise sit on top of it).
// The Mac desktop hides Explorer's own desktop icons; noted in backup.ini so they come back even
// after a crash.
void NoteDesktopIconsHidden(bool on);
void ShowExplorerDesktopIcons();
bool IsFullscreenWindow(HWND h, bool maximizedToo = false);

// False when the work area no longer keeps the space of the menu bar and the Dock free.
bool WorkAreaReserved();

} // namespace q::sys
