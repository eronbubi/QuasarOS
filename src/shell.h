// QuasarOS - shared shell state and actions used by the modules.
#pragma once
#include "layer.h"
#include "apps.h"

namespace q {

struct FocusInfo {
    HWND hwnd = nullptr;        // foreground app window (never a QuasarOS window)
    std::wstring key;           // app identity
    std::wstring name;          // app display name for the menu bar
    std::wstring exe;
    bool desktop = true;        // the desktop (no app) is focused
};
extern FocusInfo focus;

// Actions
void ToggleSpotlight();
void ToggleApps();
void ToggleMission();
void ToggleControlCenter(int anchorRightX);
void QuitQuasar();
// QuasarOS settings window. page: "" (last page), "general", "appearance", "glass", "desktop",
// "menubar", "wallpaper", "lockscreen", "keyboard".
void OpenSettings(const std::wstring& page = L"");
void CloseSettings();
bool SettingsOpen();
HWND SettingsWindow();
void DesktopMenuAt(POINT screenPt, bool fromUser = true);
void TitlebarsSetEnabled(bool on);
void SetSystemDarkMode(bool dark);
void SetAutostart(bool on);
bool AutostartEnabled();
// Re-reads settings.ini and applies every setting to the running shell.
void ApplySettingChange(const std::wstring& key);
void TakeScreenshot(bool area);
bool IsOwnWindow(HWND h);
bool BarsHidden();   // menu bar, Dock and island hidden for a fullscreen window
// QuasarOS's own "TaskbarCreated" broadcast (tray.cpp) must not restart the shell's taskbar handling.
void ShellSuppressTaskbarCreated(bool on);
void RefreshDock();

namespace desk {
void SetIconSize(int px);
void SetIconsVisible(bool on);
void QueryState(std::function<void(int iconSize, bool visible, bool ok)> cb);
// Desktop icon positions around changes of the reserved screen space (waits up to waitMs).
bool SaveIconPositions(int waitMs);
bool RestoreIconPositions(int waitMs);
int IconTool(const std::wstring& mode, const std::wstring& file);
}
namespace keys { void SetWinKeyOpensApps(bool on); void SetDesktopMenu(bool on); void SetMacSwitcher(bool on); void SetQuickLook(bool on); void SetEmojiKey(bool on); }

// Sends a key chord to the foreground app (keys are pressed in order and released in reverse).
void SendChord(std::initializer_list<WORD> vks);

// Draws small vector glyphs in the style of SF Symbols.
namespace glyph {
void Logo(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Search(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void ControlCenter(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Wifi(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, int bars);
void Battery(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float level, bool charging,
             bool lowPower = false);
void Speaker(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float level);
void Sun(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Moon(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void AppsGrid(ID2D1DeviceContext* dc, const D2D1_RECT_F& r);
void Play(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Pause(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Next(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, bool back);
}

} // namespace q
