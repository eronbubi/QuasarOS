// QuasarOS - the notification area icons of other apps (Discord, Steam, OneDrive, ...) in the
// menu bar, like the menu bar extras on macOS.
//
// The Windows taskbar is hidden while QuasarOS runs, and with it the notification area. Apps
// send their icons with Shell_NotifyIcon to the first window of class "Shell_TrayWnd". QuasarOS
// puts a hidden window of that class in front of Explorer's (the way Cairo Shell and RetroBar
// do it), keeps a list of the icons and passes every message on to Explorer, so Explorer stays
// complete and takes over again when QuasarOS quits. All other messages for the taskbar (appbars)
// go straight to Explorer.
#pragma once
#include "common.h"

namespace q::tray {

struct Icon {
    HWND hwnd = nullptr;          // the app's window that gets the callback messages
    UINT uid = 0;
    GUID guid{};
    bool hasGuid = false;
    UINT callback = 0;            // the app's callback message (0: none)
    HICON icon = nullptr;         // own copy
    std::wstring tip;
    UINT version = 0;             // NOTIFYICON_VERSION_4 changes the callback parameters
    DWORD pid = 0;
    uint64_t serial = 0;          // changes whenever the picture changes
};

// Main thread. onChange runs (on the main thread) whenever the visible icons change.
bool Start(std::function<void()> onChange);
void Stop();
bool Running();
// The icons to show: not hidden, not QuasarOS's own, in the order they were added.
std::vector<Icon> Visible();
// Forwards a click on an icon to its app. button: 0 left, 1 right. at: screen point of the icon.
void Click(const Icon& ic, POINT at, int button, bool doubleClick);
// The pointer rests on an icon (apps show hover effects or their own tooltips).
void Hover(const Icon& ic, POINT at);
// Where an icon is drawn (screen rect), for apps that ask (Shell_NotifyIconGetRect).
void SetIconRect(const Icon& ic, const RECT& r);
// Explorer's own taskbar window (never QuasarOS's).
HWND ExplorerTray();

} // namespace q::tray
