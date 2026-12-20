// QuasarOS - notification area icons of other apps in the menu bar (see tray.h).
#include "tray.h"
#include "island.h"
#include "shell.h"

namespace q::tray {

namespace {

// What Shell_NotifyIcon sends with WM_COPYDATA (dwData 1). Handles are 32 bits wide.
struct NotifyIconData32 {
    DWORD cbSize;
    DWORD hWnd;
    UINT uID;
    UINT uFlags;
    UINT uCallbackMessage;
    DWORD hIcon;
    WCHAR szTip[128];
    DWORD dwState;
    DWORD dwStateMask;
    WCHAR szInfo[256];
    UINT uTimeoutOrVersion;
    WCHAR szInfoTitle[64];
    DWORD dwInfoFlags;
    GUID guidItem;
    DWORD hBalloonIcon;
};
struct ShellTrayData {
    DWORD dwSignature;
    DWORD dwMessage;
    NotifyIconData32 nid;
};
// Shell_NotifyIconGetRect (dwData 3).
struct NotifyIconIdentifier {
    DWORD dwMagic;
    DWORD dwMessage;   // 1: top-left, 2: bottom-right
    DWORD cbSize;
    DWORD dwPadding;
    DWORD hWnd;
    UINT uID;
    GUID guidItem;
};

struct Entry {
    Icon icon;
    bool hidden = false;
    RECT rect{};
};

const UINT_PTR kTopTimer = 1, kChangeTimer = 2;
HWND g_wnd = nullptr;
std::vector<Entry> g_icons;
std::function<void()> g_onChange;
uint64_t g_serial = 0;
bool g_changePending = false;

HWND H(DWORD h) { return (HWND)(LONG_PTR)(LONG)h; }   // 32-bit handles are sign-extended

bool SameGuid(const GUID& a, const GUID& b) { return memcmp(&a, &b, sizeof(GUID)) == 0; }

Entry* Find(HWND hwnd, UINT uid, const GUID* guid) {
    for (auto& e : g_icons) {
        if (guid) { if (e.icon.hasGuid && SameGuid(e.icon.guid, *guid)) return &e; }
        else if (e.icon.hwnd == hwnd && e.icon.uid == uid) return &e;
    }
    return nullptr;
}

void Changed() {
    if (g_changePending || !g_wnd) return;
    g_changePending = true;
    SetTimer(g_wnd, kChangeTimer, 40, nullptr);   // icons that animate change many times a second
}

void Remove(std::vector<Entry>::iterator it) {
    if (it->icon.icon) DestroyIcon(it->icon.icon);
    g_icons.erase(it);
}

void Post(const Icon& ic, UINT msg, POINT at) {
    if (!ic.callback || !IsWindow(ic.hwnd)) return;
    WPARAM wp;
    LPARAM lp;
    if (ic.version >= NOTIFYICON_VERSION_4) {
        wp = MAKEWPARAM((WORD)(short)at.x, (WORD)(short)at.y);
        lp = MAKELPARAM(msg, ic.uid);
    } else {
        wp = ic.uid;
        lp = msg;
    }
    PostMessageW(ic.hwnd, ic.callback, wp, lp);
}

void Balloon(const Entry& e, const NotifyIconData32& n) {
    std::wstring text(n.szInfo, wcsnlen(n.szInfo, 256));
    if (text.empty()) return;
    std::wstring title(n.szInfoTitle, wcsnlen(n.szInfoTitle, 64));
    std::wstring exe;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.icon.pid)) {
        wchar_t buf[MAX_PATH] = {};
        DWORD sz = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, buf, &sz)) exe = buf;
        CloseHandle(p);
    }
    std::wstring app = exe.empty() ? e.icon.tip : FileDisplayName(exe);
    if (app.empty()) app = title;
    Icon ic = e.icon;
    IslandNotify(app, title, text, exe, [ic] {
        AllowSetForegroundWindow(ic.pid);
        Post(ic, NIN_BALLOONUSERCLICK, POINT{0, 0});
    });
}

BOOL HandleIcon(const ShellTrayData& d) {
    const NotifyIconData32& n = d.nid;
    HWND hwnd = H(n.hWnd);
    bool byGuid = (n.uFlags & NIF_GUID) != 0;
    Entry* e = Find(hwnd, n.uID, byGuid ? &n.guidItem : nullptr);
    switch (d.dwMessage) {
    case NIM_DELETE:
        for (auto it = g_icons.begin(); it != g_icons.end(); ++it)
            if (&*it == e) { Remove(it); Changed(); return TRUE; }
        return FALSE;
    case NIM_SETVERSION:
        if (!e) return FALSE;
        e->icon.version = n.uTimeoutOrVersion;
        return TRUE;
    case NIM_SETFOCUS:
        return e != nullptr;
    case NIM_ADD:
    case NIM_MODIFY:
        break;
    default:
        return FALSE;
    }
    if (!e) {
        if (d.dwMessage == NIM_MODIFY) return FALSE;
        g_icons.push_back(Entry{});
        e = &g_icons.back();
        e->icon.hwnd = hwnd;
        e->icon.uid = n.uID;
        if (byGuid) { e->icon.guid = n.guidItem; e->icon.hasGuid = true; }
        GetWindowThreadProcessId(hwnd, &e->icon.pid);
    }
    if (hwnd) e->icon.hwnd = hwnd;
    if (n.uFlags & NIF_MESSAGE) e->icon.callback = n.uCallbackMessage;
    if (n.uFlags & NIF_ICON) {
        if (e->icon.icon) DestroyIcon(e->icon.icon);
        e->icon.icon = n.hIcon ? CopyIcon((HICON)H(n.hIcon)) : nullptr;
        e->icon.serial = ++g_serial;
    }
    if (n.uFlags & NIF_TIP) e->icon.tip.assign(n.szTip, wcsnlen(n.szTip, 128));
    if ((n.uFlags & NIF_STATE) && (n.dwStateMask & NIS_HIDDEN)) e->hidden = (n.dwState & NIS_HIDDEN) != 0;
    if (n.uFlags & NIF_INFO) Balloon(*e, n);
    Changed();
    return TRUE;
}

LRESULT Forward(UINT msg, WPARAM wp, LPARAM lp) {
    HWND ex = ExplorerTray();
    if (!ex) return 0;
    DWORD_PTR res = 0;
    SendMessageTimeoutW(ex, msg, wp, lp, SMTO_ABORTIFHUNG, 2000, &res);
    return (LRESULT)res;
}

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COPYDATA: {
        auto* cds = (const COPYDATASTRUCT*)lp;
        if (cds && cds->lpData) {
            if (cds->dwData == 1 && cds->cbData >= offsetof(ShellTrayData, nid) + offsetof(NotifyIconData32, szInfo)) {
                ShellTrayData d{};
                memcpy(&d, cds->lpData, std::min<size_t>(cds->cbData, sizeof(d)));
                if (d.dwSignature == 0x34753423) {
                    BOOL ok = HandleIcon(d);
                    Forward(msg, wp, lp);   // Explorer keeps the full list for when QuasarOS quits
                    return ok;
                }
            }
            if (cds->dwData == 3 && cds->cbData >= sizeof(NotifyIconIdentifier)) {
                NotifyIconIdentifier id{};
                memcpy(&id, cds->lpData, sizeof(id));
                static const GUID none{};
                Entry* e = !SameGuid(id.guidItem, none) ? Find(nullptr, 0, &id.guidItem) : Find(H(id.hWnd), id.uID, nullptr);
                if (e && !IsRectEmpty(&e->rect))
                    return id.dwMessage == 1 ? MAKELPARAM(e->rect.left, e->rect.top) : MAKELPARAM(e->rect.right, e->rect.bottom);
            }
        }
        return Forward(msg, wp, lp);
    }
    case WM_TIMER:
        if (wp == kTopTimer) {
            // Stay in front of Explorer's taskbar window: Shell_NotifyIcon talks to the first one.
            SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            // Apps that ended without removing their icons.
            bool gone = false;
            for (auto it = g_icons.begin(); it != g_icons.end();) {
                if (!IsWindow(it->icon.hwnd)) { if (it->icon.icon) DestroyIcon(it->icon.icon); it = g_icons.erase(it); gone = true; }
                else ++it;
            }
            if (gone) Changed();
        } else if (wp == kChangeTimer) {
            KillTimer(h, kChangeTimer);
            g_changePending = false;
            if (g_onChange) g_onChange();
        }
        return 0;
    }
    // Everything else meant for the taskbar is Explorer's to answer.
    if (msg >= WM_USER) return Forward(msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

} // namespace

HWND ExplorerTray() {
    DWORD own = GetCurrentProcessId();
    HWND h = nullptr;
    while ((h = FindWindowExW(nullptr, h, L"Shell_TrayWnd", nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != own) return h;
    }
    return nullptr;
}

bool Running() { return g_wnd != nullptr; }

bool Start(std::function<void()> onChange) {
    if (g_wnd) return true;
    if (!ExplorerTray()) { Log(L"tray: Explorer's taskbar not found"); return false; }
    g_onChange = std::move(onChange);
    static bool cls = false;
    if (!cls) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = Proc;
        wc.hInstance = g.inst;
        wc.lpszClassName = L"Shell_TrayWnd";
        if (!RegisterClassExW(&wc)) { Log(L"tray: class failed"); return false; }
        cls = true;
    }
    // Hidden, where the menu bar is: apps that look for the taskbar's position put their own
    // windows near the top, like on a Mac.
    RECT m = g.monitor;
    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"Shell_TrayWnd", L"", WS_POPUP, m.left, m.top, m.right - m.left, Si(26),
                            nullptr, nullptr, g.inst, nullptr);
    if (!g_wnd) { Log(L"tray: window failed"); return false; }
    ChangeWindowMessageFilterEx(g_wnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetTimer(g_wnd, kTopTimer, 2000, nullptr);
    // Apps add their icons again when they get "TaskbarCreated" (also after an Explorer restart).
    ShellSuppressTaskbarCreated(true);
    SendNotifyMessageW(HWND_BROADCAST, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    ShellSuppressTaskbarCreated(false);
    Log(L"tray: notification area icons in the menu bar");
    return true;
}

void Stop() {
    if (!g_wnd) return;
    KillTimer(g_wnd, kTopTimer);
    KillTimer(g_wnd, kChangeTimer);
    DestroyWindow(g_wnd);
    g_wnd = nullptr;
    for (auto& e : g_icons)
        if (e.icon.icon) DestroyIcon(e.icon.icon);
    g_icons.clear();
    g_onChange = nullptr;
    g_changePending = false;
}

std::vector<Icon> Visible() {
    std::vector<Icon> v;
    DWORD own = GetCurrentProcessId();
    for (auto& e : g_icons)
        if (!e.hidden && e.icon.icon && e.icon.pid != own) v.push_back(e.icon);
    return v;
}

void Click(const Icon& ic, POINT at, int button, bool doubleClick) {
    Entry* e = ic.hasGuid ? Find(nullptr, 0, &ic.guid) : Find(ic.hwnd, ic.uid, nullptr);
    if (!e) return;
    const Icon& c = e->icon;
    AllowSetForegroundWindow(c.pid);   // its menu or window may come to the front
    bool v4 = c.version >= NOTIFYICON_VERSION_4;
    if (button == 1) {
        Post(c, WM_RBUTTONDOWN, at);
        Post(c, WM_RBUTTONUP, at);
        if (v4) Post(c, WM_CONTEXTMENU, at);
    } else if (doubleClick) {
        Post(c, WM_LBUTTONDBLCLK, at);
        Post(c, WM_LBUTTONUP, at);
    } else {
        Post(c, WM_LBUTTONDOWN, at);
        Post(c, WM_LBUTTONUP, at);
        if (v4) Post(c, NIN_SELECT, at);
    }
}

void Hover(const Icon& ic, POINT at) {
    Entry* e = ic.hasGuid ? Find(nullptr, 0, &ic.guid) : Find(ic.hwnd, ic.uid, nullptr);
    if (e) Post(e->icon, WM_MOUSEMOVE, at);
}

void SetIconRect(const Icon& ic, const RECT& r) {
    Entry* e = ic.hasGuid ? Find(nullptr, 0, &ic.guid) : Find(ic.hwnd, ic.uid, nullptr);
    if (e) e->rect = r;
}

} // namespace q::tray
