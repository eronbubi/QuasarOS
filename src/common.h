// QuasarOS - shared includes, helpers and global state.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite_1.h>
#include <dcomp.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <functional>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

using Microsoft::WRL::ComPtr;

// Private window messages used across modules.
enum : UINT {
    WM_Q_FRAME = WM_APP + 1,      // desktop capture produced a new frame
    WM_Q_TRAY = WM_APP + 2,       // tray icon callback
    WM_Q_KEY = WM_APP + 3,        // keyboard hook action (wParam = action id)
    WM_Q_WINEVENT = WM_APP + 4,   // deferred window event processing
    WM_Q_QUIT = WM_APP + 5,       // clean shutdown request
    WM_Q_CALL = WM_APP + 6,       // run a std::function on the UI thread (lParam = heap pointer)
    WM_Q_DESKMENU = WM_APP + 7,   // right click on the desktop (wParam = x, lParam = y)
    WM_Q_OPENSETTINGS = WM_APP + 8, // another instance asks the shell to show the settings
};

// Keyboard actions posted by the low-level hook thread.
enum KeyAction : int {
    KA_SPOTLIGHT = 1,
    KA_APPS = 2,
    KA_MISSION = 3,
    KA_QUIT = 4,
    KA_SCREENSHOT_FULL = 5,
    KA_SCREENSHOT_AREA = 6,
    KA_SHOWDESKTOP = 7,
    KA_SHAKECURSOR = 8,
    // Quasar Intelligence (ai.h)
    KA_AI_WRITE = 20,             // Ctrl+Alt+W: Writing Tools
    KA_AI_ASSIST = 21,            // Ctrl pressed twice: assistant
};

namespace q {

// ---- Global state -------------------------------------------------------
struct Globals {
    HINSTANCE inst = nullptr;
    HWND mainWnd = nullptr;        // hidden message window
    bool german = true;            // UI language
    bool dark = false;             // system dark mode
    float scale = 1.0f;            // DPI scale of the primary monitor
    RECT monitor{};                // primary monitor rect (physical pixels)
    std::wstring exeDir;           // folder of QuasarOS.exe
    std::wstring dataDir;          // %LOCALAPPDATA%\QuasarOS
    bool testMode = false;         // --test: no system changes
    bool excludeFromCapture = true;
    int accent = 0;                // macOS accent colour index (see Accent())
    bool shellRunning = false;     // the shell (menu bar, Dock, system changes) is active
    bool autostart = false;        // QuasarOS starts at sign-in (cached for shutdown)
    bool restartRequested = false; // start a fresh QuasarOS after this one quit (GPU reset, new resolution)
    bool headless = false;         // --headless: layers render offscreen only, nothing is shown or focused
};
extern Globals g;

// ---- Small helpers ------------------------------------------------------
inline float S(float v) { return v * g.scale; }   // design px -> physical px
inline int Si(float v) { return (int)std::lround(v * g.scale); }

inline const wchar_t* T(const wchar_t* de, const wchar_t* en) { return g.german ? de : en; }

void Log(const wchar_t* fmt, ...);
// Guards every load-change-save of backup.ini (UI thread, apply thread, settings).
std::recursive_mutex& BackupMutex();
// Quit cleanly and start a fresh QuasarOS (lost graphics device, new resolution or scaling).
void RequestRestart(const wchar_t* why);
std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);
std::wstring ToLower(std::wstring s);

// Simple ini-style key/value file (UTF-8).
class KeyFile {
public:
    bool load(const std::wstring& path);
    bool save(const std::wstring& path) const;
    std::wstring get(const std::wstring& k, const std::wstring& def = L"") const;
    float getf(const std::wstring& k, float def) const;
    int geti(const std::wstring& k, int def) const;
    void set(const std::wstring& k, const std::wstring& v);
    void setf(const std::wstring& k, float v);
    void seti(const std::wstring& k, int v);
    bool has(const std::wstring& k) const { return kv.count(k) != 0; }
    void erase(const std::wstring& k) { kv.erase(k); }
    std::map<std::wstring, std::wstring> kv;
};

inline D2D1_COLOR_F Rgba(float r, float g_, float b, float a = 1.0f) { return D2D1::ColorF(r, g_, b, a); }
inline D2D1_COLOR_F Hex(uint32_t rgb, float a = 1.0f) {
    return D2D1::ColorF(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, a);
}

inline bool PtIn(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
inline D2D1_RECT_F RectF(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + w, y + h); }

// macOS accent colours: blue, purple, pink, red, orange, yellow, green, graphite.
constexpr int kAccentCount = 8;
uint32_t AccentRgb(int index, bool dark);
inline D2D1_COLOR_F Accent(float a = 1.0f) { return Hex(AccentRgb(g.accent, g.dark), a); }

// Runs f on the UI thread (posted, returns immediately).
void PostToMain(std::function<void()> f);
// Runs f on a new background thread. sta = single-threaded apartment with OLE and a message
// loop that keeps running while the thread owns visible windows (shell dialogs, property sheets).
void RunInBackground(std::function<void()> f, bool sta = false);

std::wstring SettingsPath();
int SettingI(const wchar_t* key, int def);
void SetSettingI(const wchar_t* key, int v);

double NowSeconds();
bool IsDarkModeSystem();
bool IsWindowCloaked(HWND h);
std::wstring GetWindowExePath(HWND h);
std::wstring GetWindowTitle(HWND h);
std::wstring FileDisplayName(const std::wstring& path);

} // namespace q
