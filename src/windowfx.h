// QuasarOS - macOS window animations (Genie, app launch zoom, Show Desktop).
#pragma once
#include "shell.h"

namespace q::fx {
// Minimises the window with the Genie effect into its Dock icon. False: not possible, the caller
// minimises the normal way.
bool GenieMinimize(HWND h);
// Brings a window that was minimised with the Genie back out of the Dock. False: no picture.
bool GenieRestore(HWND h);
// An app was started from its Dock icon: its first window zooms out of the icon.
void ExpectLaunch(const std::wstring& key, const D2D1_RECT_F& iconScreen);
void OnWindowShown(HWND h);
void OnWindowDestroyed(HWND h);
// Win+D: every window flies to the screen edge; again: they come back.
void ToggleShowDesktop();
bool DesktopShown();
// Offscreen tests: one frame of an animation with a drawn test window ("genie", "genie-out", "zoom", "fly").
void DebugFrame(const std::wstring& kind, float progress);
} // namespace q::fx
