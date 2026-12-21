// QuasarOS - shell startup/shutdown, focus tracking, system events.
#include "shell.h"
#include "clipboard.h"
#include "tray.h"
#include "winarrange.h"
#include "switcher.h"
#include "windowfx.h"
#include "update.h"
#include <shellscalingapi.h>
#include "menubar.h"
#include "dock.h"
#include "system.h"
#include "snapshot.h"
#include "capture.h"
#include "island.h"
#include "voice.h"
#include "aisetup.h"
#include "qapps.h"
#include "quicklook.h"
#include "emoji.h"
#include "stage.h"
#include "setup.h"
#include <mmsystem.h>
#include <thread>
#pragma comment(lib, "winmm.lib")

namespace q { void HangWatchStop(); }
namespace q {
namespace keys { void Start(HWND); void Stop(); void SetAiKeys(bool on); }
// Quasar Intelligence (ai.h)
void AiWritingTools();
void AiToggleAssistant();
void AiCloseAll();
void AiOnGlobalClick(POINT p);
void TitlebarsStart();
void TitlebarsStop();
void TitlebarsOnEvent(DWORD ev, HWND h);
void TitlebarsFocusChanged();
void TitlebarsTick();
void SpotlightOnGlobalClick(POINT p);
void ControlCenterOnGlobalClick(POINT p);
void NotificationCenterOnGlobalClick(POINT p);
void StackOnGlobalClick(POINT p);
namespace style { void CustomizeOnGlobalClick(POINT p); void AutoTick(); }
void AreaShotStart();
void ExplorerRedirectOnShow(HWND h);
void SaveBootCache();
void ExplorerRedirectOnDestroy(HWND h);

FocusInfo focus;

static const UINT_PTR kClockTimer = 1001, kRefreshTimer = 1002, kGuardTimer = 1003, kIconTimer1 = 1004, kIconTimer2 = 1005,
                      kRevealTimer = 1006, kCornerTimer = 1007;
static const UINT WM_Q_FULLSCREEN = WM_APP + 11, WM_Q_MOUSEDOWN = WM_APP + 12;
static UINT g_taskbarCreated = 0;
static HWINEVENTHOOK g_hookFg = nullptr, g_hookObj = nullptr, g_hookMin = nullptr, g_hookCloak = nullptr, g_hookLoc = nullptr;
static NOTIFYICONDATAW g_tray{};
static bool g_started = false, g_stopped = false;
static bool g_barsHidden = false;
static int g_guardTicks = 0;
static bool g_suppressTbc = false;
// Full screen: the Dock and the menu bar come back while the pointer is at the screen edge.
static bool g_revealDock = false, g_revealMenu = false;
static int g_edge = 0;
static double g_edgeSince = 0, g_leaveDock = 0, g_leaveMenu = 0;
static double g_lastReserve = 0;
static bool g_systemApplied = false;

bool IsOwnWindow(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}

void SendChord(std::initializer_list<WORD> vks) {
    std::vector<INPUT> in;
    for (WORD v : vks) { INPUT i{}; i.type = INPUT_KEYBOARD; i.ki.wVk = v; in.push_back(i); }
    std::vector<WORD> rev(vks);
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) {
        INPUT i{}; i.type = INPUT_KEYBOARD; i.ki.wVk = *it; i.ki.dwFlags = KEYEVENTF_KEYUP; in.push_back(i);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

bool BarsHidden() { return g_barsHidden; }

// Only for windows the user put in full screen (green button) or that cover the screen while
// maximised; games and videos in real full screen are left alone.
static bool RevealAllowed() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (IsOwnWindow(fg)) return g_revealDock || g_revealMenu;   // a menu of the revealed bar
    HWND root = GetAncestor(fg, GA_ROOTOWNER);
    if (root) fg = root;
    return IsZoomed(fg) || arrange::IsFullScreen(fg);
}

static void RevealTick() {
    if (!g_barsHidden || !menubar || !dock) { KillTimer(g.mainWnd, kRevealTimer); return; }
    double now = NowSeconds();
    POINT p;
    GetCursorPos(&p);
    RECT m = g.monitor;
    bool onScreen = p.x >= m.left && p.x < m.right;
    int edge = !onScreen ? 0 : p.y <= m.top ? 1 : p.y >= m.bottom - 1 ? 2 : 0;
    if (edge && ((edge == 1 && !g_revealMenu) || (edge == 2 && !g_revealDock)) && RevealAllowed()) {
        if (g_edge != edge) { g_edge = edge; g_edgeSince = now; }
        else if (now - g_edgeSince > 0.25) {
            if (edge == 1) { g_revealMenu = true; g_leaveMenu = 0; menubar->show(true); }
            else { g_revealDock = true; g_leaveDock = 0; dock->show(true); }
            g_edge = 0;
        }
    } else if (!edge) g_edge = 0;
    bool menus = AnyPopupOpen();
    if (g_revealDock) {
        D2D1_RECT_F br = dock->barRect();
        bool inside = onScreen && p.y >= dock->y + (LONG)br.top - Si(24);
        if (inside || menus) g_leaveDock = 0;
        else if (g_leaveDock == 0) g_leaveDock = now;
        else if (now - g_leaveDock > 0.4) { g_revealDock = false; dock->show(false); }
    }
    if (g_revealMenu) {
        bool inside = onScreen && p.y < m.top + menubar->barHeight() + Si(10);
        if (inside || menus) g_leaveMenu = 0;
        else if (g_leaveMenu == 0) g_leaveMenu = now;
        else if (now - g_leaveMenu > 0.4) { g_revealMenu = false; menubar->closeMenus(); menubar->show(false); }
    }
}
void ShellSuppressTaskbarCreated(bool on) { g_suppressTbc = on; }

// ---- Hot corners (macOS): the pointer rests in a screen corner, an action runs. ----------
// Settings corner.tl / corner.tr / corner.bl / corner.br: 0 none, 1 Mission Control, 2 Apps,
// 3 desktop, 4 Spotlight, 5 Notification Center, 6 lock screen, 7 Quasar assistant, 8 DesktopAppy,
// 9 Quick Note (a new note in Notes).
static int g_corner[4] = {0, 0, 0, 3};
static int g_cornerAt = -1;
static double g_cornerSince = 0;
static bool g_cornerFired = false;

static void LoadCorners() {
    const wchar_t* keys[4] = {L"corner.tl", L"corner.tr", L"corner.bl", L"corner.br"};
    int defs[4] = {0, 0, 0, 3};   // bottom right: show the desktop (like Windows' corner)
    bool any = false;
    for (int i = 0; i < 4; ++i) { g_corner[i] = std::clamp(SettingI(keys[i], defs[i]), 0, 9); any |= g_corner[i] != 0; }
    if (any && !g.testMode) SetTimer(g.mainWnd, kCornerTimer, 80, nullptr);
    else KillTimer(g.mainWnd, kCornerTimer);
}

void ToggleNotificationCenter();
namespace macdesk { void Start(); void Stop(); void ApplySettings(); void Relayout(); void ToggleAppy(); }
namespace standby { void Tick(); void Hide(); }

static void CornerTick() {
    POINT p;
    GetCursorPos(&p);
    RECT m = g.monitor;
    int at = -1;
    if (p.x <= m.left && p.y <= m.top) at = 0;
    else if (p.x >= m.right - 1 && p.y <= m.top) at = 1;
    else if (p.x <= m.left && p.y >= m.bottom - 1) at = 2;
    else if (p.x >= m.right - 1 && p.y >= m.bottom - 1) at = 3;
    if (at != g_cornerAt) { g_cornerAt = at; g_cornerSince = NowSeconds(); g_cornerFired = false; return; }
    if (at < 0 || g_cornerFired || NowSeconds() - g_cornerSince < 0.25) return;
    // Not while a mouse button is down (dragging) and not over games or videos in full screen.
    if ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) return;
    HWND fg = GetForegroundWindow();
    if (fg && !IsOwnWindow(fg) && sys::IsFullscreenWindow(fg)) return;
    g_cornerFired = true;
    switch (g_corner[at]) {
    case 1: ToggleMission(); break;
    case 2: ToggleApps(); break;
    case 3: fx::ToggleShowDesktop(); break;
    case 4: ToggleSpotlight(); break;
    case 5: ToggleNotificationCenter(); break;
    case 6: LockWorkStation(); break;
    case 7: AiToggleAssistant(); break;
    case 8: macdesk::ToggleAppy(); break;
    case 9: qapps::Open(L"notes", L"*new"); break;
    default: break;
    }
}

// Notification area icons of other apps in the menu bar (tray.h).
static void StartTray() {
    if (g.testMode || !SettingI(L"menuExtras", 1)) return;
    tray::Start([] { if (menubar) menubar->trayChanged(); });
}

static void SetBarsHidden(bool hidden) {
    if (hidden == g_barsHidden) return;
    g_barsHidden = hidden;
    if (hidden) {
        HWND fg = GetForegroundWindow();
        HWND root = fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr;
        if (root) fg = root;
        wchar_t cls[64] = {};
        if (fg) GetClassNameW(fg, cls, 64);
        RECT r{};
        if (fg && FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(fg, &r);
        Log(L"bars hidden: fullscreen window %s (maximized %d, %d,%d-%d,%d)", cls, fg ? (int)IsZoomed(fg) : 0, r.left, r.top, r.right, r.bottom);
    } else Log(L"bars shown");
    if (menubar) menubar->show(!hidden);
    if (dock) dock->show(!hidden);
    IslandSetHidden(hidden);   // QuasarOS 2.0: Dynamic Island
    g_revealDock = g_revealMenu = false;
    g_edge = 0;
    if (hidden) SetTimer(g.mainWnd, kRevealTimer, 50, nullptr);
    else KillTimer(g.mainWnd, kRevealTimer);
}

static void UpdateFocus(HWND fg) {
    if (!fg) return;
    HWND settings = SettingsWindow();
    if (settings && fg == settings) {
        // The settings window is an app of its own (menu bar name, Dock icon).
        FocusInfo f;
        f.hwnd = fg;
        f.desktop = false;
        f.key = L"quasaros.settings";
        f.name = T(L"QuasarOS-Einstellungen", L"QuasarOS Settings");
        bool changed = f.hwnd != focus.hwnd || f.key != focus.key;
        focus = f;
        SetBarsHidden(false);
        if (changed && menubar) menubar->focusChanged();
        TitlebarsFocusChanged();
        return;
    }
    if (IsOwnWindow(fg)) return;
    HWND root = GetAncestor(fg, GA_ROOTOWNER);
    if (root) fg = root;
    wchar_t cls[64] = {};
    GetClassNameW(fg, cls, 64);
    bool desktop = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
                   !wcscmp(cls, L"Shell_SecondaryTrayWnd");
    FocusInfo f;
    f.hwnd = fg;
    f.desktop = desktop;
    if (!desktop) {
        f.key = apps::KeyForWindow(fg, &f.exe);
        if (const AppEntry* e = apps::ByKey(f.key)) f.name = e->name;
        else {
            std::wstring le = ToLower(f.exe);
            if (le.find(L"applicationframehost.exe") != std::wstring::npos) f.name = GetWindowTitle(fg);
            else if (!f.exe.empty()) f.name = FileDisplayName(f.exe);
            else f.name = GetWindowTitle(fg);
        }
        if (f.key == L"microsoft.windows.explorer") f.name = T(L"Explorer", L"Explorer");
    }
    bool changed = f.hwnd != focus.hwnd || f.key != focus.key || f.name != focus.name;
    focus = f;
    SetBarsHidden(!desktop && sys::IsFullscreenWindow(fg, true));
    if (changed && menubar) menubar->focusChanged();
    TitlebarsFocusChanged();
}

static bool CheckDisplayScale();
static const UINT_PTR kUpdateTimer = 0x5A02, kAiSetupTimer = 0x5A03;
static void StartShakeCursor();
static void ShakeCursorTick();
void RefreshDock() { SetTimer(g.mainWnd, kRefreshTimer, 120, nullptr); }

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD ev, HWND h, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !h) return;
    if (ev == EVENT_SYSTEM_FOREGROUND) { UpdateFocus(h); RefreshDock(); stage::OnForeground(h); return; }
    if (ev == EVENT_OBJECT_LOCATIONCHANGE) { TitlebarsOnEvent(ev, h); return; }
    if (ev == EVENT_OBJECT_DESTROY) { RefreshDock(); TitlebarsOnEvent(ev, h); ExplorerRedirectOnDestroy(h); fx::OnWindowDestroyed(h); stage::OnDestroyed(h); return; }
    if (IsOwnWindow(h)) return;
    if (GetAncestor(h, GA_ROOT) != h) return;
    if (ev == EVENT_OBJECT_SHOW) { ExplorerRedirectOnShow(h); fx::OnWindowShown(h); }
    RefreshDock();
    TitlebarsOnEvent(ev, h);
}

static void AddTray() {
    if (g_tray.hIcon) DestroyIcon(g_tray.hIcon);
    g_tray = {};
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g.mainWnd;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_tray.uCallbackMessage = WM_Q_TRAY;
    g_tray.hIcon = sys::MakeLogoIcon(GetSystemMetrics(SM_CXSMICON));
    wcscpy_s(g_tray.szTip, L"QuasarOS");
    Shell_NotifyIconW(NIM_ADD, &g_tray);
}

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, T(L"QuasarOS-Einstellungen …", L"QuasarOS Settings…"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, T(L"QuasarOS beenden", L"Quit QuasarOS"));
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g.mainWnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g.mainWnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) OpenSettings();
    if (cmd == 2) QuitQuasar();
}

static std::thread g_applyThread;

// Handles waiting window messages, so QuasarOS never looks frozen while it starts up.
static void PumpPending() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); break; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static void ApplySystem() {
    if (g.testMode) { Log(L"test mode: no system changes"); return; }
    KeyFile st;
    st.load(g.dataDir + L"\\settings.ini");
    sys::PrepareBackup();
    desk::SaveIconPositions(2000);
    sys::HideTaskbar();
    PumpPending();
    sys::RegisterAppbars(menubar->barHeight(), dock->reservedHeight());
    // The Genie replaces Windows' own minimise animation.
    if (st.geti(L"windowAnimations", 1)) sys::DisableMinAnimate();
    g_systemApplied = true;
    // Explorer re-arranges the icons a moment after the work area changed: put them back then.
    SetTimer(g.mainWnd, kIconTimer1, 1200, nullptr);
    SetTimer(g.mainWnd, kIconTimer2, 4000, nullptr);
    // Pointers, wallpaper and lock screen picture can take many seconds right after sign-in
    // (the lock screen API took 9 s once): they run on their own thread.
    bool cursors = st.geti(L"cursors", 1) != 0, wallpaper = st.geti(L"wallpaper", 1) != 0, lock = st.geti(L"lockscreen", 0) != 0;
    g_applyThread = std::thread([cursors, wallpaper, lock] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (cursors) sys::ApplyCursors();
        if (wallpaper) sys::ApplyWallpaper();
        if (lock) sys::ApplyLockScreen();
        CoUninitialize();
        Log(L"system look applied");
    });
}

// ---- Settings that apply while running ---------------------------------------------
void SetSystemDarkMode(bool dark) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        DWORD v = dark ? 0 : 1;
        RegSetValueExW(k, L"AppsUseLightTheme", 0, REG_DWORD, (BYTE*)&v, sizeof(v));
        RegSetValueExW(k, L"SystemUsesLightTheme", 0, REG_DWORD, (BYTE*)&v, sizeof(v));
        RegCloseKey(k);
    }
    DWORD_PTR r;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 200, &r);
}

// New UI language (already set with SetLanguage): every text, menu and clock is built again.
static void ApplyLanguage() {
    CloseAllPopups();
    if (focus.key == L"quasaros.settings") focus.name = T(L"QuasarOS-Einstellungen", L"QuasarOS Settings");
    else if (focus.key == L"microsoft.windows.explorer") focus.name = T(L"Explorer", L"Explorer");
    if (menubar) { menubar->tick(); menubar->focusChanged(); }
    if (dock) dock->refresh();
    for (Layer* l : shell.layers) l->invalidate();
}

void ApplySettingChange(const std::wstring& key) {
    if (key == L"language") {
        Log(L"setting language = %s", LangCode(g.lang));
        ApplyLanguage();
        return;
    }
    int v = SettingI(key.c_str(), 0);
    Log(L"setting %s = %d", key.c_str(), v);
    if (key == L"accent") {
        g.accent = std::clamp(v, 0, kAccentCount - 1);
        for (Layer* l : shell.layers) l->invalidate();
        return;
    }
    if (!g.shellRunning) return;
    if (key == L"titlebars") TitlebarsSetEnabled(v != 0);
    else if (key == L"winkey") keys::SetWinKeyOpensApps(v != 0);
    else if (key == L"deskmenu") keys::SetDesktopMenu(v != 0);
    else if (key.rfind(L"dock", 0) == 0) { if (dock) dock->applySettings(); }
    else if (key == L"filemanager") { if (dock) dock->refresh(); }
    else if (key.rfind(L"clock", 0) == 0) { if (menubar) menubar->applySettings(); }
    else if (key.rfind(L"island", 0) == 0) IslandApplySettings();   // QuasarOS 2.0: Dynamic Island
    else if (key == L"aiEnabled") { keys::SetAiKeys(v != 0); if (!v) AiCloseAll(); if (menubar) menubar->applySettings(); }
    else if (key == L"macAltTab") keys::SetMacSwitcher(v != 0);
    else if (key == L"quickLook") keys::SetQuickLook(v != 0);
    else if (key == L"stageManager") stage::Apply();
    else if (key == L"emojiKey") keys::SetEmojiKey(v != 0);
    else if (key == L"glassLive") capture.setLive(v != 0);
    else if (key == L"macDesktop" || key == L"deskStacks" || key == L"deskAppy") macdesk::ApplySettings();
    else if (key == L"appyDock") RefreshDock();
    else if (key == L"batteryPercent" || key == L"powerSave") { if (menubar) menubar->applySettings(); }
    else if (key.rfind(L"corner.", 0) == 0) LoadCorners();
    else if (key == L"menuExtras") {
        if (v && g_systemApplied) StartTray();
        else tray::Stop();
        if (menubar) menubar->trayChanged();
    }
    else if (key == L"captureVisible") {
        // Screenshots, recordings and screen sharing show QuasarOS (masked capture) or not.
        g.excludeFromCapture = v == 0;
        capture.setMasked(v != 0);
        for (Layer* l : shell.layers) l->setExcludedFromCapture(v == 0);
        if (v) capture.loadWallpaper();
        for (Layer* l : shell.layers) l->invalidate();
    }
    else if (!g_systemApplied) return;
    else if (key == L"cursors") { if (v) sys::ApplyCursors(); else sys::DisableCursors(); }
    else if (key == L"windowAnimations") { if (v) sys::DisableMinAnimate(); else sys::RestoreMinAnimate(); }
    else if (key == L"wallpaper") { if (v) sys::ApplyWallpaper(); else sys::DisableWallpaper(); }
    else if (key == L"wallpaperDynamic") {
        if (SettingI(L"wallpaper", 1)) sys::ApplyWallpaper();
        if (SettingI(L"lockscreen", 0)) sys::ApplyLockScreen();
    }
    else if (key == L"wallpaperPick") {
        // another QuasarOS picture: desktop and (when on) the lock screen
        if (SettingI(L"wallpaper", 1)) sys::ApplyWallpaper();
        if (SettingI(L"lockscreen", 0)) sys::ApplyLockScreen();
    }
    else if (key == L"lockscreen") {
        if (v) sys::ApplyLockScreen();
        else sys::DisableLockScreen();
        sys::SetSystemLockScreen(v != 0);   // the picture before sign-in (asks for admin rights)
    }
}

static void Relayout() {
    HMONITOR prim = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(prim, &mi);
    g.monitor = mi.rcMonitor;
    RECT m = g.monitor;
    if (menubar) { menubar->setBounds(m.left, m.top, m.right - m.left, menubar->barHeight()); menubar->focusChanged(); }
    if (dock) {
        int H = dock->h;
        dock->setBounds(m.left, m.bottom - H, m.right - m.left, H);
        dock->refresh();
    }
    if (g_systemApplied) sys::RegisterAppbars(menubar->barHeight(), dock->reservedHeight());
}

bool StartShell() {
    // The app list (all Start menu apps) takes a long time right after sign-in: it loads in the
    // background and the Dock/menu bar update when it is there.
    apps::LoadAllAsync([] {
        RefreshDock();
        if (menubar) menubar->focusChanged();
    });
    menubar = new MenuBar();
    dock = new Dock();
    double t0 = NowSeconds();
    if (!menubar->init()) return false;
    double t1 = NowSeconds();
    PumpPending();
    if (!dock->init()) return false;
    Log(L"menu bar %.2f s, Dock %.2f s", t1 - t0, NowSeconds() - t1);
    PumpPending();
    shell.add(menubar);
    shell.add(dock);
    ApplySystem();
    // The watchdog comes right after the first change to Windows: if QuasarOS is closed from now
    // on (crash, "not responding"), the taskbar and everything else come back.
    if (!g.testMode) sys::StartWatchdog();
    PumpPending();
    UpdateFocus(GetForegroundWindow());

    g_hookFg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    g_hookObj = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    g_hookMin = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    g_hookCloak = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    g_hookLoc = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, WinEventProc, 0, 0,
                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    keys::Start(g.mainWnd);
    {
        KeyFile st;
        st.load(g.dataDir + L"\\settings.ini");
        keys::SetWinKeyOpensApps(st.geti(L"winkey", 1) != 0);
        keys::SetDesktopMenu(st.geti(L"deskmenu", 1) != 0);
        keys::SetAiKeys(st.geti(L"aiEnabled", 1) != 0);
        keys::SetMacSwitcher(st.geti(L"macAltTab", 1) != 0);
        keys::SetQuickLook(st.geti(L"quickLook", 1) != 0);
        keys::SetEmojiKey(st.geti(L"emojiKey", 1) != 0);
    }
    stage::Apply();   // 3.0: Stage Manager, when it was on
    SetTimer(g.mainWnd, 0x5E70, 2500, nullptr);   // 3.0: the Setup Assistant (or what is new) a moment after the start
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    AddTray();
    if (g_systemApplied) StartTray();
    SetTimer(g.mainWnd, kClockTimer, 1000, nullptr);
    SetTimer(g.mainWnd, kGuardTimer, 200, nullptr);
    LoadCorners();
    SetTimer(g.mainWnd, kUpdateTimer, 30 * 1000, nullptr);   // first update check, then every 30 minutes
    SetTimer(g.mainWnd, kAiSetupTimer, 12 * 1000, nullptr);  // first start of a new version: set up Quasar Intelligence
    PumpPending();
    TitlebarsStart();
    macdesk::Start();   // QuasarOS 2.2: the Mac desktop (Explorer's icons are hidden meanwhile)
    clip::Start(g.mainWnd);   // QuasarOS 2.5: clipboard history for Spotlight (memory only)
    IslandStart();   // QuasarOS 2.0: Dynamic Island (after the menu bar, so it stays above it)
    g_started = true;
    g.shellRunning = true;
    g.autostart = AutostartEnabled();   // cached: Task Scheduler is not asked while Windows shuts down
    Log(L"shell started");
    return true;
}

void StopShell(bool endingSession) {
    if (!g_started || g_stopped) return;
    HangWatchStop();   // stopping blocks the UI thread for seconds on purpose
    g_stopped = true;
    VoiceShutdown();   // QuasarOS 2.0: the assistant's voice worker
    qapps::Shutdown();   // 3.0: Screen Time and the built-in apps save what is pending
    stage::Shutdown();   // 3.0: windows waiting at the side come back
    g.shellRunning = false;
    Log(L"shell stopping");
    CloseSettings();
    TitlebarsStop();
    clip::Stop();
    standby::Hide();
    macdesk::Stop();
    keys::Stop();
    IslandStop();
    for (HWINEVENTHOOK* h : {&g_hookFg, &g_hookObj, &g_hookMin, &g_hookCloak, &g_hookLoc})
        if (*h) { UnhookWinEvent(*h); *h = nullptr; }
    KillTimer(g.mainWnd, kClockTimer);
    KillTimer(g.mainWnd, kGuardTimer);
    KillTimer(g.mainWnd, kRevealTimer);
    KillTimer(g.mainWnd, kCornerTimer);
    Shell_NotifyIconW(NIM_DELETE, &g_tray);
    tray::Stop();   // Explorer already has every icon (each message was passed on)
    if (menubar) menubar->show(false);
    if (dock) dock->show(false);
    if (g_applyThread.joinable()) g_applyThread.join();
    if (g_systemApplied) {
        bool icons = desk::SaveIconPositions(1500);
        sys::UnregisterAppbars();
        if (icons) {
            Sleep(800);   // Explorer re-arranges after the work area grows
            desk::RestoreIconPositions(1500);
        }
        if (endingSession && g.autostart) sys::KeepLookForNextSession();
        else sys::RestoreAll();
        g_systemApplied = false;
    }
    sys::StopWatchdog();
}

void QuitQuasar() { PostMessageW(g.mainWnd, WM_Q_QUIT, 0, 0); }

// ---- Shake to find the pointer -------------------------------------------------------
static const UINT_PTR kShakeTimer = 0x5A01;
static double g_shakeStart = 0;

static void StartShakeCursor() {
    if (!SettingI(L"shakeCursor", 1)) return;
    g_shakeStart = NowSeconds();
    SetTimer(g.mainWnd, kShakeTimer, 25, nullptr);
}

static void ShakeCursorTick() {
    double t = NowSeconds() - g_shakeStart;
    // Grows quickly to 3.2x, stays a moment, shrinks back.
    float k;
    if (t < 0.18) k = 1.0f + 2.2f * (float)(t / 0.18);
    else if (t < 0.75) k = 3.2f;
    else if (t < 1.1) k = 3.2f - 2.2f * (float)((t - 0.75) / 0.35);
    else {
        KillTimer(g.mainWnd, kShakeTimer);
        if (SettingI(L"cursors", 1) && g_systemApplied) sys::SetArrowScale(1.0f);
        else sys::RestoreCursors();
        return;
    }
    static float last = 0;
    if (std::fabs(k - last) > 0.12f || k == 3.2f) { sys::SetArrowScale(k); last = k; }
}

// A lost graphics device (driver update, driver reset) or a new resolution or scaling: QuasarOS
// quits cleanly and starts again, which rebuilds every layer, the glass and the capture.
void RequestRestart(const wchar_t* why) {
    if (g.restartRequested) return;
    g.restartRequested = true;
    Log(L"restart requested: %s", why);
    QuitQuasar();
}

static bool CheckDisplayScale() {
    if (!g_started || g.restartRequested) return false;
    HMONITOR prim = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(prim, &mi);
    UINT dx = 96, dy = 96;
    GetDpiForMonitor(prim, MDT_EFFECTIVE_DPI, &dx, &dy);
    int w = mi.rcMonitor.right - mi.rcMonitor.left, h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    bool sizeChanged = w != g.monitor.right - g.monitor.left || h != g.monitor.bottom - g.monitor.top;
    bool dpiChanged = std::fabs(dx / 96.0f - g.scale) > 0.01f;
    if (sizeChanged || dpiChanged) { RequestRestart(L"display size or scaling changed"); return true; }
    return false;
}


void TakeScreenshot(bool area) {
    if (area) { AreaShotStart(); return; }
    std::wstring p = DefaultScreenshotPath();
    bool ok;
    { IslandShotScope noIsland; ok = TakeSnapshot(p); }   // the island is not part of the picture
    if (ok) {
        PlaySoundW(L"SystemAsterisk", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
        Log(L"screenshot %s", p.c_str());
        PlayUiSound(UiSound::Shutter);
        IslandScreenshot(p);
    }
}

bool ShellHandleMessage(HWND h, UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    if (!g_started) return false;
    if (g_taskbarCreated && msg == g_taskbarCreated) {
        if (g_suppressTbc) return true;   // our own broadcast for the menu bar icons
        AddTray();
        if (g_systemApplied) {
            // A new Explorer knows nothing about our appbars: register them again from scratch.
            sys::HideTaskbar();
            sys::UnregisterAppbars();
            sys::RegisterAppbars(menubar->barHeight(), dock->reservedHeight());
        }
        // The new Explorer's taskbar window may be in front of ours now: start over, so the apps
        // send their icons to the menu bar again.
        if (tray::Running()) {
            tray::Stop();
            StartTray();
            if (menubar) menubar->trayChanged();
        }
        return true;
    }
    switch (msg) {
    case WM_TIMER:
        if (wp == 0x4E30) { KillTimer(h, 0x4E30); emoji::SendPending(); return true; }   // emoji picker (emoji.cpp)
        if (wp == 0x5E70) { KillTimer(h, 0x5E70); setup::MaybeShowAtStart(); return true; }
        if (wp == kClockTimer) {
            if (menubar) menubar->tick();
            style::AutoTick();
            standby::Tick();
            qapps::Tick();
            CheckDisplayScale();
            if (capture.masked()) capture.loadWallpaper();   // reloads only when it changed
            // Live-reload the glass look when the settings window saves it.
            static FILETIME lastGlass{};
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (GetFileAttributesExW((g.dataDir + L"\\glass.ini").c_str(), GetFileExInfoStandard, &fa) &&
                CompareFileTime(&fa.ftLastWriteTime, &lastGlass) != 0) {
                bool first = lastGlass.dwLowDateTime == 0 && lastGlass.dwHighDateTime == 0;
                lastGlass = fa.ftLastWriteTime;
                if (!first) {
                    glassParams.load();
                    for (Layer* l : shell.layers) l->invalidate();
                }
            }
            return true;
        }
        if (wp == kGuardTimer) {
            if (g_systemApplied) sys::KeepTaskbarHidden();
            // Re-check fullscreen all the time, not only on focus changes: windows change size
            // (e.g. when the reserved screen space appears after sign-in).
            HWND fg = GetForegroundWindow();
            if (fg && (!IsOwnWindow(fg) || fg == SettingsWindow())) {
                HWND root = GetAncestor(fg, GA_ROOTOWNER);
                if (root) fg = root;
                wchar_t cls[64] = {};
                GetClassNameW(fg, cls, 64);
                bool desk = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd");
                bool fs = !desk && sys::IsFullscreenWindow(fg, true);
                if (fs != g_barsHidden) SetBarsHidden(fs);
            }
            // The space of the bars can get lost (Explorer forgot the appbars, another program reset
            // the work area): windows would then maximize behind the menu bar and the Dock.
            if (g_systemApplied && ++g_guardTicks % 25 == 0 && !sys::WorkAreaReserved() && NowSeconds() - g_lastReserve > 30) {
                g_lastReserve = NowSeconds();
                RECT wa{};
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
                Log(L"work area %d,%d-%d,%d lost the space of the bars, reserving it again", wa.left, wa.top, wa.right, wa.bottom);
                sys::UnregisterAppbars();
                sys::RegisterAppbars(menubar->barHeight(), dock->reservedHeight());
                SetTimer(g.mainWnd, kIconTimer1, 1200, nullptr);
                SetTimer(g.mainWnd, kIconTimer2, 4000, nullptr);
            }
            TitlebarsTick();
            return true;
        }
        if (wp == kShakeTimer) { ShakeCursorTick(); return true; }
        if (wp == kRevealTimer) { RevealTick(); return true; }
        if (wp == kCornerTimer) { CornerTick(); return true; }
        if (wp == 0x5A10) { switcher::ShowNow(); return true; }   // app switcher: Alt is still down
        if (wp == kAiSetupTimer) { KillTimer(h, kAiSetupTimer); AiSetupMaybeOffer(); return true; }
        if (wp == kUpdateTimer) {
            // Every 30 minutes: 48 requests a day stay far below GitHub's limit of 60 per hour,
            // and a version the user put off with "Later" is not shown again automatically.
            SetTimer(h, kUpdateTimer, 30 * 60 * 1000, nullptr);
            if (!g.testMode) CheckForUpdates(false);
            return true;
        }
        if (wp == kIconTimer1 || wp == kIconTimer2) {
            KillTimer(h, wp);
            desk::RestoreIconPositions(0);
            return true;
        }
        if (wp == kRefreshTimer) {
            KillTimer(h, kRefreshTimer);
            if (dock) dock->refresh();
            return true;
        }
        return false;
    case WM_Q_KEY:
        switch ((int)wp) {
        case KA_SPOTLIGHT: ToggleSpotlight(); break;
        case KA_APPS: ToggleApps(); break;
        case KA_MISSION: ToggleMission(); break;
        case KA_QUIT: QuitQuasar(); break;
        case KA_SCREENSHOT_FULL: TakeScreenshot(false); break;
        case KA_SCREENSHOT_AREA: TakeScreenshot(true); break;
        case KA_SHOWDESKTOP: fx::ToggleShowDesktop(); break;
        case KA_SHAKECURSOR: StartShakeCursor(); break;
        case KA_AI_WRITE: AiWritingTools(); break;
        case KA_AI_ASSIST: AiToggleAssistant(); break;
        case KA_SWITCH_NEXT: switcher::Next(); break;
        case KA_SWITCH_PREV: switcher::Prev(); break;
        case KA_SWITCH_COMMIT: switcher::Commit(); break;
        case KA_SWITCH_CANCEL: switcher::Cancel(); break;
        case KA_SWITCH_QUIT: switcher::QuitSelected(); break;
        case KA_CYCLE_WINDOWS: switcher::CycleWindows(); break;
        case KA_QUICKLOOK: quicklook::ShowExplorerSelection(); break;
        case KA_EMOJI: emoji::Toggle(); break;
        }
        return true;
    case WM_Q_MOUSEDOWN: {
        POINT p{(LONG)wp, (LONG)lp};
        PopupsOnGlobalClick(p);
        SpotlightOnGlobalClick(p);
        ControlCenterOnGlobalClick(p);
        NotificationCenterOnGlobalClick(p);
        StackOnGlobalClick(p);
        style::CustomizeOnGlobalClick(p);
        IslandOnGlobalClick(p);
        AiOnGlobalClick(p);
        return true;
    }
    case WM_Q_DESKMENU: {
        POINT p{(LONG)(int)wp, (LONG)(int)lp};
        PopupsOnGlobalClick(p);
        SpotlightOnGlobalClick(p);
        ControlCenterOnGlobalClick(p);
        NotificationCenterOnGlobalClick(p);
        StackOnGlobalClick(p);
        style::CustomizeOnGlobalClick(p);
        DesktopMenuAt(p);
        return true;
    }
    case WM_CLIPBOARDUPDATE:
        clip::OnUpdate();
        return true;
    case WM_POWERBROADCAST:
        // After sleep the next check could be up to 30 minutes away: check a minute after waking
        // up (the network needs a moment).
        if (wp == PBT_APMRESUMEAUTOMATIC) SetTimer(g.mainWnd, kUpdateTimer, 60 * 1000, nullptr);
        return false;
    case WM_Q_FULLSCREEN:
        if (HWND fg = GetForegroundWindow(); fg && !IsOwnWindow(fg)) {
            HWND root = GetAncestor(fg, GA_ROOTOWNER);
            SetBarsHidden(wp != 0 && sys::IsFullscreenWindow(root ? root : fg, true));
        }
        return true;
    case WM_Q_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) TrayMenu();
        return true;
    case WM_SETTINGCHANGE:
        if (lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) {
            bool d = IsDarkModeSystem();
            if (d != g.dark) {
                g.dark = d;
                ClearIconCache();
                for (Layer* l : shell.layers) l->invalidate();
                // The QuasarOS wallpaper has a light and a dark version.
                if (g_systemApplied && SettingI(L"wallpaper", 1)) std::thread([] {
                    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                    sys::ApplyWallpaper();
                    CoUninitialize();
                }).detach();
            }
        }
        return false;
    case WM_DISPLAYCHANGE:
        if (!CheckDisplayScale()) Relayout();
        return false;
    case WM_QUERYENDSESSION:
        result = TRUE;
        return true;
    case WM_ENDSESSION:
        if (wp) {
            // ENDSESSION_CLOSEAPP: only this app is closed (installer, Restart Manager), the session
            // goes on: put everything back and end, like a normal quit.
            bool closeApp = (lp & ENDSESSION_CLOSEAPP) != 0;
            StopShell(!closeApp);
            if (closeApp) PostMessageW(g.mainWnd, WM_Q_QUIT, 0, 0);
        }
        return true;
    }
    return false;
}

} // namespace q
