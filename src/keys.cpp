// QuasarOS - global keyboard/mouse hooks on their own thread.
//   Win (alone)        -> Apps (instead of the Start menu)
//   Alt+Space          -> Spotlight (Alt sits where Cmd sits on a Mac keyboard)
//   Win+Tab            -> Mission Control
//   Win+Shift+3 / 4    -> screenshot of the screen / an area
//   Ctrl+Alt+Shift+Q   -> quit QuasarOS (emergency exit, always works)
//   Right click on the desktop -> macOS desktop menu (Alt + right click keeps the Windows menu)
//   Ctrl+Alt+W         -> Quasar Intelligence Writing Tools
//   Ctrl, Ctrl         -> Quasar assistant (two quick Ctrl presses without other keys)
//   Alt+Tab            -> app switcher in the macOS style (Esc cancels, Q quits the app)
//   Alt+(key above Tab) -> next window of the app in front
#include "common.h"
#include "ai.h"
#include "island.h"
#include "system.h"
#include <thread>
#include <atomic>

namespace q::keys {

static HWND g_notify = nullptr;
static std::thread g_thread;
static DWORD g_threadId = 0;
static HHOOK g_kb = nullptr, g_mouse = nullptr;
static std::atomic<bool> g_winKeyApps{true};
static std::atomic<bool> g_deskMenu{true};
static bool g_rightSwallowed = false;

static bool g_winDown = false, g_winUsed = false, g_winSwallowed = false;
static bool g_altSpace = false;      // Alt+Space handled; mask the Alt release
static bool g_spaceSwallowed = false;
static bool g_quickLook = true, g_qlSwallowed = false, g_emojiKey = true;

// The space bar goes to Quick Look when an Explorer window's file list has the focus (not while
// renaming, typing in the address bar or the search box).
static bool ExplorerListFocused() {
    HWND fg = GetForegroundWindow();
    wchar_t cls[64] = L"";
    if (!fg || !GetClassNameW(fg, cls, 64) || wcscmp(cls, L"CabinetWClass") != 0) return false;
    GUITHREADINFO gi{sizeof(gi)};
    if (!GetGUIThreadInfo(GetWindowThreadProcessId(fg, nullptr), &gi) || !gi.hwndFocus) return false;
    if (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) return false;
    if (!GetClassNameW(gi.hwndFocus, cls, 64)) return false;
    return wcscmp(cls, L"DirectUIHWND") == 0;
}
static const WORD kMaskKey = 0xE8;   // unassigned virtual key used to mask lone Win/Alt releases
// Quasar Intelligence
static std::atomic<bool> g_aiKeys{true};
static bool g_altW = false, g_wSwallowed = false;
static CtrlTapDetector g_ctrlTap;
// App switcher
static std::atomic<bool> g_macSwitcher{true};
static bool g_switching = false;     // Alt+Tab handled: the switcher is open while Alt is down
static bool g_altGrave = false;      // Alt+(key above Tab) handled; mask the Alt release
static const DWORD kScanGrave = 0x29; // the key above Tab on every layout

static void SendMaskThen(WORD vk) {
    INPUT in[3]{};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = kMaskKey;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = kMaskKey; in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = vk; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_RMENU) in[2].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    SendInput(3, in, sizeof(INPUT));
}

static bool Down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static LRESULT CALLBACK KbProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(g_kb, code, wp, lp);
    auto* k = (KBDLLHOOKSTRUCT*)lp;
    if (k->flags & LLKHF_INJECTED) return CallNextHookEx(g_kb, code, wp, lp);
    bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    bool up = wp == WM_KEYUP || wp == WM_SYSKEYUP;
    // QuasarOS 2.0: volume keys go to the Dynamic Island (no Windows flyout), Caps Lock info.
    if (IslandKeyHook(k->vkCode, down, up)) return 1;
    DWORD vk = k->vkCode;
    bool isWin = vk == VK_LWIN || vk == VK_RWIN;
    bool isAlt = vk == VK_LMENU || vk == VK_RMENU;

    if (isWin) {
        if (down && !g_winDown) { g_winDown = true; g_winUsed = false; g_winSwallowed = false; }
        if (up) {
            bool lone = g_winDown && !g_winUsed;
            bool swallowed = g_winSwallowed;
            g_winDown = false;
            g_winSwallowed = false;
            if (lone && g_winKeyApps) {
                PostMessageW(g_notify, WM_Q_KEY, KA_APPS, 0);
                SendMaskThen((WORD)vk);
                return 1;
            }
            if (swallowed) {   // we ate the other key, so Windows would see a lone Win press
                SendMaskThen((WORD)vk);
                return 1;
            }
        }
        return CallNextHookEx(g_kb, code, wp, lp);
    }
    // Low-level hooks do not see input on the secure desktop (Win+L, UAC): a Win release there is
    // never seen. Trust the real key state before acting on a remembered Win press.
    if (g_winDown && !Down(VK_LWIN) && !Down(VK_RWIN)) { g_winDown = false; g_winSwallowed = false; g_winUsed = false; }
    if (down && g_winDown) g_winUsed = true;

    // Quasar Intelligence: Ctrl, Ctrl -> assistant; Ctrl+Alt+W -> Writing Tools
    if (g_aiKeys) {
        bool isCtrl = vk == VK_LCONTROL || vk == VK_RCONTROL;
        bool altGrCtrl = isCtrl && (k->scanCode & 0x200);   // the Ctrl that AltGr sends along
        if (isCtrl && !altGrCtrl) {
            if ((down || up) && g_ctrlTap.onCtrl(down, k->time)) PostMessageW(g_notify, WM_Q_KEY, KA_AI_ASSIST, 0);
        } else if (down && !altGrCtrl) {
            g_ctrlTap.onOther();
        }
        if (vk == 'W') {
            if (down && Down(VK_CONTROL) && Down(VK_MENU) && !Down(VK_SHIFT) && !g_winDown) {
                if (!g_wSwallowed) PostMessageW(g_notify, WM_Q_KEY, KA_AI_WRITE, 0);
                g_wSwallowed = true;
                g_altW = true;
                return 1;
            }
            if (up && g_wSwallowed) { g_wSwallowed = false; return 1; }
        }
        if (isAlt && up && g_altW) {
            g_altW = false;
            SendMaskThen((WORD)vk);   // keeps the app's menu from activating on Alt release
            return 1;
        }
    }

    // App switcher (Alt sits where Cmd sits on a Mac keyboard). Games and videos in real full
    // screen keep Windows' own Alt+Tab.
    if (g_macSwitcher && !g_winDown) {
        bool grave = k->scanCode == kScanGrave && !(k->flags & LLKHF_EXTENDED);
        if (vk == VK_TAB && down && Down(VK_MENU) && !Down(VK_CONTROL)) {
            if (!g_switching) {
                HWND fg = GetForegroundWindow();
                if (fg && sys::IsFullscreenWindow(fg)) return CallNextHookEx(g_kb, code, wp, lp);
            }
            g_switching = true;
            PostMessageW(g_notify, WM_Q_KEY, Down(VK_SHIFT) ? KA_SWITCH_PREV : KA_SWITCH_NEXT, 0);
            return 1;
        }
        if (g_switching) {
            if (!Down(VK_MENU) && !isAlt) {   // Alt went up where we could not see it
                g_switching = false;
                PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_COMMIT, 0);
                return CallNextHookEx(g_kb, code, wp, lp);
            }
            if (isAlt && up) {
                g_switching = false;
                PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_COMMIT, 0);
                SendMaskThen((WORD)vk);   // keeps the app's menu from activating on Alt release
                return 1;
            }
            if (vk == VK_TAB) return 1;
            if (vk == VK_ESCAPE) { if (down) { g_switching = false; PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_CANCEL, 0); g_altGrave = true; } return 1; }
            if (vk == VK_RIGHT) { if (down) PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_NEXT, 0); return 1; }
            if (vk == VK_LEFT || grave) { if (down) PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_PREV, 0); return 1; }
            if (vk == 'Q') { if (down) PostMessageW(g_notify, WM_Q_KEY, KA_SWITCH_QUIT, 0); return 1; }
            if (isAlt) return CallNextHookEx(g_kb, code, wp, lp);
            return 1;   // other keys do nothing while the switcher is open
        }
        if (grave && down && Down(VK_MENU) && !Down(VK_CONTROL) && !Down(VK_SHIFT)) {
            PostMessageW(g_notify, WM_Q_KEY, KA_CYCLE_WINDOWS, 0);
            g_altGrave = true;
            return 1;
        }
        if (grave && up && g_altGrave) return 1;
        if (isAlt && up && g_altGrave) {
            g_altGrave = false;
            SendMaskThen((WORD)vk);
            return 1;
        }
    }

    // Emergency exit. If the UI thread does not end QuasarOS within 12 s (for example because it
    // hangs), the process is ended here; the watchdog then puts Windows back.
    if (down && vk == 'Q' && Down(VK_CONTROL) && Down(VK_MENU) && Down(VK_SHIFT)) {
        PostMessageW(g_notify, WM_Q_KEY, KA_QUIT, 0);
        static std::atomic<bool> armed{false};
        if (!armed.exchange(true)) std::thread([] {
            Sleep(12000);
            Log(L"emergency exit: UI thread did not quit, ending the process");
            TerminateProcess(GetCurrentProcess(), 3);
        }).detach();
        return 1;
    }
    if (down && g_winDown && vk == VK_TAB && !Down(VK_MENU) && !Down(VK_CONTROL)) {
        PostMessageW(g_notify, WM_Q_KEY, KA_MISSION, 0);
        g_winSwallowed = true;
        return 1;
    }
    if (down && g_winDown && vk == 'D' && !Down(VK_MENU) && !Down(VK_CONTROL) && !Down(VK_SHIFT)) {
        PostMessageW(g_notify, WM_Q_KEY, KA_SHOWDESKTOP, 0);   // Show Desktop with the macOS animation
        g_winSwallowed = true;
        return 1;
    }
    if (down && g_winDown && Down(VK_SHIFT) && (vk == '3' || vk == '4')) {
        PostMessageW(g_notify, WM_Q_KEY, vk == '3' ? KA_SCREENSHOT_FULL : KA_SCREENSHOT_AREA, 0);
        g_winSwallowed = true;
        return 1;
    }
    // QuasarOS 3.0: Ctrl+Win+Space -> emoji picker
    if (vk == VK_SPACE && down && g_winDown && Down(VK_CONTROL) && g_emojiKey) {
        PostMessageW(g_notify, WM_Q_KEY, KA_EMOJI, 0);
        g_winSwallowed = true;
        g_winUsed = true;
        g_qlSwallowed = true;
        return 1;
    }
    // QuasarOS 3.0: space in an Explorer file list -> Quick Look
    if (vk == VK_SPACE && g_quickLook) {
        if (down && !Down(VK_MENU) && !Down(VK_CONTROL) && !Down(VK_SHIFT) && !g_winDown && ExplorerListFocused()) {
            if (!g_qlSwallowed) PostMessageW(g_notify, WM_Q_KEY, KA_QUICKLOOK, 0);
            g_qlSwallowed = true;
            return 1;
        }
        if (up && g_qlSwallowed) { g_qlSwallowed = false; return 1; }
    }
    // Alt+Space -> Spotlight
    if (vk == VK_SPACE) {
        if (down && Down(VK_MENU) && !Down(VK_CONTROL) && !g_winDown) {
            if (!g_spaceSwallowed) PostMessageW(g_notify, WM_Q_KEY, KA_SPOTLIGHT, 0);
            g_spaceSwallowed = true;
            g_altSpace = true;
            return 1;
        }
        if (up && g_spaceSwallowed) { g_spaceSwallowed = false; return 1; }
    }
    if (isAlt && up && g_altSpace) {
        g_altSpace = false;
        SendMaskThen((WORD)vk);   // keeps the app's menu from activating on Alt release
        return 1;
    }
    return CallNextHookEx(g_kb, code, wp, lp);
}

// True if the point is on the desktop (its icon view or the wallpaper window), not on an icon's
// rename box or any other window.
static bool IsDesktopAt(POINT pt) {
    HWND h = WindowFromPoint(pt);
    wchar_t cls[32];
    for (int i = 0; i < 4 && h; ++i) {
        if (!GetClassNameW(h, cls, 32)) return false;
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return true;
        if (wcscmp(cls, L"SysListView32") && wcscmp(cls, L"SHELLDLL_DefView")) return false;
        h = GetParent(h);
    }
    return false;
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        auto* m = (MSLLHOOKSTRUCT*)lp;
        bool injected = (m->flags & LLMHF_INJECTED) != 0;
        if (wp == WM_RBUTTONDOWN && !injected && g_deskMenu && !Down(VK_MENU) && IsDesktopAt(m->pt)) {
            g_rightSwallowed = true;
            PostMessageW(g_notify, WM_Q_DESKMENU, (WPARAM)m->pt.x, (LPARAM)m->pt.y);
            return 1;
        }
        if (wp == WM_RBUTTONUP && !injected && g_rightSwallowed) {
            g_rightSwallowed = false;
            return 1;
        }
        if (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN)
            PostMessageW(g_notify, WM_APP + 12, (WPARAM)m->pt.x, (LPARAM)m->pt.y);
        if (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN || wp == WM_MOUSEWHEEL)
            g_ctrlTap.onOther();   // Ctrl+click / Ctrl+wheel are not a double tap
        // Shake to find the pointer (macOS): several quick, wide left-right swings in a row.
        // A swing ends only when the pointer has come back a real distance from its farthest
        // point (hysteresis), so jitter and small corrections during a normal move never count,
        // and every counted swing goes the other way than the one before.
        if (wp == WM_MOUSEMOVE && !injected) {
            static LONG anchor = 0, ext = 0;
            static DWORD anchorT = 0, extT = 0, firstSwing = 0, lastShake = 0;
            static int dir = 0, swings = 0;
            static const LONG scale = (LONG)GetDpiForSystem();
            const LONG minAmp = 170 * scale / 96;    // width of one swing
            const LONG back = 24 * scale / 96;       // how far back counts as turning around
            DWORD t = m->time;
            LONG x = m->pt.x;
            // Not while dragging or while a game holds the pointer.
            bool busy = (GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000;
            if (!busy) {
                RECT clip{}, virt{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN), 0, 0};
                virt.right = virt.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
                virt.bottom = virt.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
                if (GetClipCursor(&clip) && (clip.right - clip.left < virt.right - virt.left || clip.bottom - clip.top < virt.bottom - virt.top))
                    busy = true;
            }
            if (busy || t - extT > 400) {   // paused or busy: start over from here
                anchor = ext = x; anchorT = extT = t; dir = 0; swings = 0;
            } else if (dir == 0) {
                if (std::abs(x - anchor) > back) { dir = x > anchor ? 1 : -1; ext = x; extT = t; }
            } else if ((dir > 0 && x >= ext) || (dir < 0 && x <= ext)) {
                ext = x; extT = t;   // still going the same way
            } else if (std::abs(x - ext) > back) {   // turned around
                LONG amp = std::abs(ext - anchor);
                DWORD dur = extT - anchorT;
                if (amp >= minAmp && dur <= 300) {
                    if (swings == 0 || t - firstSwing > 1200) { swings = 0; firstSwing = anchorT; }
                    ++swings;
                } else {
                    swings = 0;
                }
                anchor = ext; anchorT = extT;
                ext = x; extT = t;
                dir = -dir;
            }
            if (swings >= 6 && t - firstSwing <= 1200 && t - lastShake > 1500) {
                lastShake = t;
                swings = 0;
                PostMessageW(g_notify, WM_Q_KEY, KA_SHAKECURSOR, 0);
            }
        }
    }
    return CallNextHookEx(g_mouse, code, wp, lp);
}

void Start(HWND notify) {
    g_notify = notify;
    std::atomic<bool> ready{false};
    g_thread = std::thread([&ready] {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS hooks");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        g_threadId = GetCurrentThreadId();
        g_kb = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, GetModuleHandleW(nullptr), 0);
        g_mouse = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
        if (!g_kb || !g_mouse) Log(L"hooks: install failed %u", GetLastError());
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);
        ready = true;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (g_kb) UnhookWindowsHookEx(g_kb);
        if (g_mouse) UnhookWindowsHookEx(g_mouse);
        g_kb = g_mouse = nullptr;
    });
    while (!ready) Sleep(1);
}

void Stop() {
    if (g_threadId) PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
    if (g_thread.joinable()) g_thread.join();
    g_threadId = 0;
}

void SetWinKeyOpensApps(bool on) { g_winKeyApps = on; }
void SetDesktopMenu(bool on) { g_deskMenu = on; }
void SetMacSwitcher(bool on) { g_macSwitcher = on; }
void SetQuickLook(bool on) { g_quickLook = on; }
void SetEmojiKey(bool on) { g_emojiKey = on; }
void SetAiKeys(bool on) { g_aiKeys = on; }

} // namespace q::keys
