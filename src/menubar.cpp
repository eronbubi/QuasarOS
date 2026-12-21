// QuasarOS - the menu bar.
#include "menubar.h"
#include <thread>
#include <atomic>
#include "capture.h"
#include "island.h"
#include "ai.h"
#include "winarrange.h"
#include <wlanapi.h>
#include <powrprof.h>
#define SECURITY_WIN32
#include <security.h>
#pragma comment(lib, "secur32.lib")

#pragma comment(lib, "wlanapi.lib")
#pragma comment(lib, "powrprof.lib")

namespace q {

void ToggleNotificationCenter();
MenuBar* menubar = nullptr;

// ---- helpers ------------------------------------------------------------
static std::wstring StripAmp(const std::wstring& s) {
    std::wstring r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'&') {
            if (i + 1 < s.size() && s[i + 1] == L'&') { r += L'&'; ++i; }
            continue;
        }
        r += s[i];
    }
    return r;
}

static std::wstring MacShortcut(std::wstring s) {
    auto rep = [&](const wchar_t* a, const wchar_t* b) {
        size_t p;
        while ((p = s.find(a)) != std::wstring::npos) s.replace(p, wcslen(a), b);
    };
    rep(L"Strg+", L"\u2303"); rep(L"Ctrl+", L"\u2303"); rep(L"STRG+", L"\u2303"); rep(L"CTRL+", L"\u2303");
    rep(L"Umschalt+", L"\u21E7"); rep(L"Shift+", L"\u21E7"); rep(L"UMSCHALT+", L"\u21E7"); rep(L"SHIFT+", L"\u21E7");
    rep(L"Alt+", L"\u2325"); rep(L"ALT+", L"\u2325");
    rep(L"Entf", L"\u2326"); rep(L"Del", L"\u2326");
    return s;
}

static std::vector<MenuItem> ReadHMenu(HWND owner, HMENU m, int depth) {
    std::vector<MenuItem> out;
    SendMessageTimeoutW(owner, WM_INITMENUPOPUP, (WPARAM)m, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 150, nullptr);
    int n = GetMenuItemCount(m);
    for (int i = 0; i < n && i < 80; ++i) {
        wchar_t buf[300] = {};
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING;
        mi.dwTypeData = buf;
        mi.cch = 299;
        if (!GetMenuItemInfoW(m, i, TRUE, &mi)) continue;
        if (mi.fType & MFT_SEPARATOR) {
            if (!out.empty() && !out.back().separator) out.push_back(MenuItem::Sep());
            continue;
        }
        std::wstring t = buf;
        if (t.empty()) continue;   // owner-drawn without text
        MenuItem it;
        size_t tab = t.find(L'\t');
        if (tab != std::wstring::npos) { it.shortcut = MacShortcut(t.substr(tab + 1)); t = t.substr(0, tab); }
        it.text = StripAmp(t);
        it.disabled = (mi.fState & MFS_DISABLED) != 0;
        it.checked = (mi.fState & MFS_CHECKED) != 0;
        if (mi.hSubMenu) {
            if (depth < 3) it.sub = ReadHMenu(owner, mi.hSubMenu, depth + 1);
            if (it.sub.empty()) it.disabled = true;
        } else {
            UINT id = mi.wID;
            it.action = [owner, id] {
                apps::ForceForeground(owner);
                PostMessageW(owner, WM_COMMAND, MAKEWPARAM(id, 0), 0);
            };
        }
        out.push_back(std::move(it));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

static MenuItem Act(const std::wstring& text, const std::wstring& sc, std::function<void()> f, bool disabled = false) {
    MenuItem m;
    m.text = text;
    m.shortcut = sc;
    m.action = std::move(f);
    m.disabled = disabled;
    return m;
}

static std::function<void()> Keys(std::initializer_list<WORD> k) {
    std::vector<WORD> v(k);
    return [v] {
        // re-expand into an initializer list equivalent
        INPUT in[8]{};
        int n = 0;
        if (focus.hwnd && GetForegroundWindow() != focus.hwnd) apps::ForceForeground(focus.hwnd);
        for (WORD w : v) { in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = w; ++n; }
        for (auto it = v.rbegin(); it != v.rend(); ++it) { in[n].type = INPUT_KEYBOARD; in[n].ki.wVk = *it; in[n].ki.dwFlags = KEYEVENTF_KEYUP; ++n; }
        SendInput(n, in, sizeof(INPUT));
    };
}

static bool Confirm(const wchar_t* text) {
    return MessageBoxW(nullptr, text, L"QuasarOS", MB_OKCANCEL | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND) == IDOK;
}

static void RunCmd(const std::wstring& cmd) {
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    if (CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static std::wstring UserName() {
    wchar_t b[256];
    ULONG n = 256;
    if (GetUserNameExW(NameDisplay, b, &n) && b[0]) return b;
    DWORD m = 256;
    if (GetUserNameW(b, &m)) return b;
    return L"";
}

// ---- MenuBar ------------------------------------------------------------
static bool g_clockWeekday = true, g_clockDate = true, g_clockSeconds = false;
static bool g_batteryPercent = true;
static bool g_testBattery = false;   // offscreen tests: a made-up battery
static int g_powerMode = 1;   // power saving: 0 off, 1 on battery or with the Windows energy saver, 2 always

static void LoadBarSettings() {
    g_clockWeekday = SettingI(L"clockWeekday", 1) != 0;
    g_clockDate = SettingI(L"clockDate", 1) != 0;
    g_clockSeconds = SettingI(L"clockSeconds", 0) != 0;
    g_batteryPercent = SettingI(L"batteryPercent", 1) != 0;
    g_powerMode = std::clamp(SettingI(L"powerSave", 1), 0, 2);
}

void MenuBar::applySettings() {
    LoadBarSettings();
    tick();
    layout();
    invalidate();
}

bool MenuBar::init() {
    if (!create(L"QuasarOS Menu Bar", false)) return false;
    LoadBarSettings();
    RECT m = g.monitor;
    setBounds(m.left, m.top, m.right - m.left, barHeight());
    clock_ = clockText();
    tick();
    focusChanged();
    show(true);
    return true;
}

std::wstring MenuBar::clockText() const { return ClockText(g_clockWeekday, g_clockDate, g_clockSeconds); }

std::wstring ClockText(bool g_clockWeekday, bool g_clockDate, bool g_clockSeconds) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return LocalClockText(st, g_clockWeekday, g_clockDate, g_clockSeconds);   // per UI language (i18n.cpp)
}

static std::atomic<bool> g_wifiOn{false};
static std::atomic<int> g_wifiBars{3};

static void PollWifi() {
    bool wifi = false;
    int bars = 3;
    HANDLE wh = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &wh) == ERROR_SUCCESS) {
        PWLAN_INTERFACE_INFO_LIST list = nullptr;
        if (WlanEnumInterfaces(wh, nullptr, &list) == ERROR_SUCCESS && list) {
            for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
                if (list->InterfaceInfo[i].isState == wlan_interface_state_connected) {
                    wifi = true;
                    PWLAN_CONNECTION_ATTRIBUTES ca = nullptr;
                    DWORD sz = 0;
                    if (WlanQueryInterface(wh, &list->InterfaceInfo[i].InterfaceGuid, wlan_intf_opcode_current_connection,
                                           nullptr, &sz, (PVOID*)&ca, nullptr) == ERROR_SUCCESS && ca) {
                        ULONG q = ca->wlanAssociationAttributes.wlanSignalQuality;
                        bars = q > 66 ? 3 : q > 33 ? 2 : 1;
                        WlanFreeMemory(ca);
                    }
                }
            }
            WlanFreeMemory(list);
        }
        WlanCloseHandle(wh, nullptr);
    }
    g_wifiOn = wifi;
    g_wifiBars = bars;
}

void MenuBar::tick() {
    if (g_testBattery) { std::wstring c = clockText(); if (c != clock_) { clock_ = c; layout(); invalidate(); } return; }
    static bool started = false;
    if (!started) {
        started = true;
        std::thread([] {
            SetThreadDescription(GetCurrentThread(), L"QuasarOS Wi-Fi");
            for (;;) { PollWifi(); Sleep(2000); }
        }).detach();
    }
    std::wstring c = clockText();
    bool wifi = g_wifiOn;
    int bars = g_wifiBars;
    SYSTEM_POWER_STATUS ps{};
    bool bat = GetSystemPowerStatus(&ps) && ps.BatteryFlag != 128 && ps.BatteryFlag != 255;
    float lvl = ps.BatteryLifePercent <= 100 ? ps.BatteryLifePercent / 100.0f : 1.0f;
    bool chg = bat && ps.ACLineStatus == 1 && ps.BatteryLifePercent < 100;
    bool onBat = bat && ps.ACLineStatus == 0;
    batterySecs_ = onBat && ps.BatteryLifeTime != (DWORD)-1 ? (int)ps.BatteryLifeTime : -1;
    // Power saving mode (low power mode on a Mac): on battery or with the Windows energy saver,
    // or always, as set.
    bool saver = ps.SystemStatusFlag == 1;
    bool low = g_powerMode == 2 || (g_powerMode == 1 && (onBat || saver));
    bool lowChanged = low != g.powerSave;
    if (lowChanged) {
        g.powerSave = low;
        Log(L"power saving %s", low ? L"on" : L"off");
    }
    bool changed = c != clock_ || wifi != wifi_ || bat != battery_ || bars != wifiBars_ || std::fabs(lvl - batteryLevel_) > 0.005f ||
                   chg != charging_ || onBat != onBattery_ || lowChanged;
    clock_ = c; wifi_ = wifi; battery_ = bat; wifiBars_ = bars; batteryLevel_ = lvl; charging_ = chg; onBattery_ = onBat;
    if (changed) { layout(); invalidate(); }
}

void MenuBar::focusChanged() {
    menuTitles_.clear();
    appMenu_ = nullptr;
    if (focus.hwnd && !focus.desktop) {
        HMENU m = GetMenu(focus.hwnd);
        if (m && IsMenu(m)) {
            int n = GetMenuItemCount(m);
            for (int i = 0; i < n && i < 16; ++i) {
                wchar_t buf[128] = {};
                MENUITEMINFOW mi{sizeof(mi)};
                mi.fMask = MIIM_STRING | MIIM_FTYPE | MIIM_SUBMENU;
                mi.dwTypeData = buf;
                mi.cch = 127;
                if (GetMenuItemInfoW(m, i, TRUE, &mi) && buf[0] && mi.hSubMenu) menuTitles_.push_back(StripAmp(buf));
            }
            if (!menuTitles_.empty()) appMenu_ = m;
        }
    }
    if (!appMenu_) {
        bool explorer = focus.desktop || focus.key == L"microsoft.windows.explorer";
        menuTitles_ = {T(L"Ablage", L"File"), T(L"Bearbeiten", L"Edit"), T(L"Darstellung", L"View")};
        if (explorer) menuTitles_.push_back(T(L"Gehe zu", L"Go"));
        menuTitles_.push_back(T(L"Fenster", L"Window"));
        menuTitles_.push_back(T(L"Hilfe", L"Help"));
    }
    if (popup_.isOpen()) popup_.close();
    layout();
    invalidate();
}

void MenuBar::layout() {
    items_.clear();
    float hgt = (float)barHeight();
    float xx = S(10);
    // QuasarOS 2.0: nothing under the Dynamic Island / notch (items jump past it, like macOS).
    float gapL = 0, gapR = 0;
    bool gap = IslandMenuGap(gapL, gapR);
    if (gap) { gapL -= (float)x; gapR -= (float)x; }
    auto add = [&](Kind k, int id, const std::wstring& text, float wdt) {
        if (gap && xx + wdt > gapL && xx < gapR) xx = gapR;
        Item it{k, id, text, D2D1::RectF(xx, 0, xx + wdt, hgt)};
        items_.push_back(it);
        xx += wdt;
    };
    add(kLogo, 0, L"", S(34));
    std::wstring app = focus.desktop ? T(L"Explorer", L"Explorer") : focus.name;
    add(kApp, 0, app, MeasureText(app, Font(S(13), Weight::Bold)).width + S(20));
    for (int i = 0; i < (int)menuTitles_.size(); ++i)
        add(kMenu, i, menuTitles_[i], MeasureText(menuTitles_[i], Font(S(13))).width + S(20));
    // Right side, laid out from the right edge.
    float rx = (float)w - S(10);
    std::vector<Item> right;
    auto addR = [&](int id, const std::wstring& text, float wdt) {
        if (gap && rx - wdt < gapR && rx > gapL) rx = gapL;
        right.push_back({kStatus, id, text, D2D1::RectF(rx - wdt, 0, rx, hgt)});
        rx -= wdt;
    };
    addR(sClock, clock_, MeasureText(clock_, Font(S(13))).width + S(18));
    if (AiEnabled()) addR(sQuasar, L"", S(32));   // Quasar Intelligence, like Siri on the Mac
    addR(sControl, L"", S(36));
    addR(sSearch, L"", S(34));
    if (battery_) {
        // Like macOS: the percentage next to the battery (can be turned off).
        std::wstring pct = g_batteryPercent ? std::to_wstring((int)std::lround(batteryLevel_ * 100)) + L" %" : L"";
        addR(sBattery, pct, S(40) + (pct.empty() ? 0.0f : MeasureText(pct, Font(S(12))).width + S(4)));
    }
    if (wifi_) addR(sWifi, L"", S(36));
    // Icons of other apps, left of the system ones (like menu bar extras on macOS). What does not
    // fit between the menus and the system items goes behind "»".
    trayMore_.clear();
    float tw = S(30);
    float leftEnd = xx + S(24);
    for (int i = (int)trayIcons_.size() - 1; i >= 0; --i) {
        bool last = i == 0;
        float need = last ? tw : tw * 2;   // keep room for "»" while more icons follow
        if (rx - need < leftEnd) {
            for (int j = 0; j <= i; ++j) trayMore_.push_back(trayIcons_[j]);
            break;
        }
        if (gap && rx - tw < gapR && rx > gapL) rx = gapL;
        right.push_back({kTray, i, L"", D2D1::RectF(rx - tw, 0, rx, hgt)});
        rx -= tw;
    }
    if (!trayMore_.empty() && rx - S(26) >= leftEnd) {
        if (gap && rx - S(26) < gapR && rx > gapL) rx = gapL;
        right.push_back({kTrayMore, 0, L"\u00BB", D2D1::RectF(rx - S(26), 0, rx, hgt)});
        rx -= S(26);
    }
    for (auto it = right.rbegin(); it != right.rend(); ++it) items_.push_back(*it);
    // Apps that ask where their icon is (to put their own menu next to it).
    for (auto& it : items_)
        if (it.kind == kTray && it.id < (int)trayIcons_.size())
            tray::SetIconRect(trayIcons_[it.id], RECT{x + (LONG)it.r.left, y + (LONG)it.r.top, x + (LONG)it.r.right, y + (LONG)it.r.bottom});
}

void MenuBar::testBattery(int percent, bool charging, bool lowPower) {
    g_testBattery = true;
    battery_ = true;
    batteryLevel_ = percent / 100.0f;
    charging_ = charging;
    onBattery_ = !charging;
    batterySecs_ = charging ? -1 : 3 * 3600 + 12 * 60;
    g.powerSave = lowPower;
    layout();
    invalidate();
}

void MenuBar::testOpenBattery() {
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[i].kind == kStatus && items_[i].id == sBattery) { openItem(i); return; }
}

void MenuBar::testTray(int count) {
    trayIcons_.clear();
    trayBmps_.clear();
    LPCWSTR ids[] = {IDI_APPLICATION, IDI_INFORMATION, IDI_WARNING, IDI_ERROR, IDI_SHIELD, IDI_QUESTION};
    for (int i = 0; i < count; ++i) {
        tray::Icon ic;
        ic.icon = CopyIcon(LoadIconW(nullptr, ids[i % 6]));
        ic.tip = L"Test " + std::to_wstring(i + 1);
        ic.serial = 900000 + (uint64_t)i;
        trayIcons_.push_back(ic);
    }
    layout();
    invalidate();
}

void MenuBar::trayChanged() {
    trayIcons_ = tray::Running() ? tray::Visible() : std::vector<tray::Icon>{};
    // Pictures of icons that are gone or changed.
    for (auto it = trayBmps_.begin(); it != trayBmps_.end();) {
        bool used = false;
        for (auto& ic : trayIcons_) if (ic.serial == it->first) { used = true; break; }
        if (!used) it = trayBmps_.erase(it);
        else ++it;
    }
    layout();
    invalidate();
}

ID2D1Bitmap* MenuBar::trayBitmap(ID2D1DeviceContext* dc, const tray::Icon& ic) {
    auto f = trayBmps_.find(ic.serial);
    if (f != trayBmps_.end()) return f->second.Get();
    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IWICBitmap> wb;
    if (ic.icon && SUCCEEDED(gfx.wic->CreateBitmapFromHICON(ic.icon, &wb))) {
        ComPtr<IWICFormatConverter> conv;
        gfx.wic->CreateFormatConverter(&conv);
        if (SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
            dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    }
    trayBmps_[ic.serial] = bmp;
    return bmp.Get();
}

void MenuBar::trayClick(int i, int button, bool dbl) {
    if (i < 0 || i >= (int)items_.size()) return;
    auto& it = items_[i];
    POINT at{x + (LONG)((it.r.left + it.r.right) / 2), y + h};
    if (it.kind == kTray && it.id < (int)trayIcons_.size()) {
        popup_.close();
        tray::Click(trayIcons_[it.id], at, button, dbl);
        return;
    }
    if (it.kind == kTrayMore && !dbl) {
        // The icons without room, as a menu: a click there is a left click on the icon.
        std::vector<MenuItem> m;
        for (auto& ic : trayMore_) {
            std::wstring t = ic.tip;
            size_t nl = t.find(L'\n');
            if (nl != std::wstring::npos) t = t.substr(0, nl);
            if (t.empty()) t = T(L"Symbol", L"Icon");
            tray::Icon c = ic;
            m.push_back(Act(t, L"", [c, at] { tray::Click(c, at, 0, false); }));
        }
        if (m.empty()) return;
        open_ = i;
        invalidate();
        popup_.growFrom(RECT{x + (LONG)it.r.left, y + Si(3), x + (LONG)it.r.right, y + h - Si(3)});
        popup_.open(std::move(m), x + (int)it.r.left, y + h + Si(2), [this, i] {
            if (open_ == i) { open_ = -1; invalidate(); }
        });
    }
}

int MenuBar::itemAt(float px) const {
    for (int i = 0; i < (int)items_.size(); ++i)
        if (px >= items_[i].r.left && px < items_[i].r.right) return i;
    return -1;
}

void MenuBar::update(float) {
    RECT r{x, y, x + w, y + h};
    float l = capture.luma(r);
    if (l >= 0) {
        bool dark = darkText_;
        if (l > 0.62f) dark = true;
        else if (l < 0.48f) dark = false;
        if (dark != darkText_) { darkText_ = dark; invalidate(); }
    }
}

void MenuBar::draw(ID2D1DeviceContext* dc) {
    D2D1_COLOR_F fg = darkText_ ? Rgba(0, 0, 0, 0.88f) : Rgba(1, 1, 1, 0.96f);
    for (int i = 0; i < (int)items_.size(); ++i) {
        auto& it = items_[i];
        bool active = (i == open_);
        if (active) {
            D2D1_ROUNDED_RECT rr{D2D1::RectF(it.r.left + S(1), S(3), it.r.right - S(1), (float)h - S(3)), S(7), S(7)};
            dc->FillRoundedRectangle(rr, Brush(dc, darkText_ ? Rgba(0, 0, 0, 0.12f) : Rgba(1, 1, 1, 0.24f)));
        }
        float cx = (it.r.left + it.r.right) / 2, cy = (float)h / 2;
        switch (it.kind) {
        case kLogo: glyph::Logo(dc, cx, cy, S(15), fg); break;
        case kApp: DrawText(dc, it.text, Font(S(13), Weight::Bold, true), it.r, fg); break;
        case kMenu: DrawText(dc, it.text, Font(S(13), Weight::Regular, true), it.r, fg); break;
        case kStatus:
            switch (it.id) {
            case sClock:
                clockRect = it.r;
                clockColor = fg;
                if (!hideClock) DrawText(dc, it.text, Font(S(13), Weight::Regular, true), it.r, fg);
                break;
            case sControl: glyph::ControlCenter(dc, cx, cy, S(16), fg); break;
            case sSearch: glyph::Search(dc, cx, cy, S(15), fg); break;
            case sQuasar: AiDrawLogo(dc, cx, cy, S(8.5f), 1.4, AiAssistantActive() ? 0.6f : 0.0f, 1.0f); break;
            case sWifi: glyph::Wifi(dc, cx, cy, S(17), fg, wifiBars_); break;
            case sBattery:
                if (!it.text.empty()) {
                    D2D1_RECT_F tr = it.r;
                    tr.right -= S(34);
                    tr.left += S(6);
                    DrawTextRight(dc, it.text, Font(S(12)), tr, fg);
                    glyph::Battery(dc, it.r.right - S(19), cy, S(18), fg, batteryLevel_, charging_, g.powerSave);
                } else glyph::Battery(dc, cx, cy, S(18), fg, batteryLevel_, charging_, g.powerSave);
                break;
            }
            break;
        case kTray:
            if (it.id < (int)trayIcons_.size())
                if (ID2D1Bitmap* b = trayBitmap(dc, trayIcons_[it.id])) {
                    float s = S(16);
                    dc->DrawBitmap(b, D2D1::RectF(cx - s / 2, cy - s / 2, cx + s / 2, cy + s / 2), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            break;
        case kTrayMore:
            DrawText(dc, it.text, Font(S(15), Weight::Regular, true), it.r, fg);
            break;
        }
    }
}

// The battery menu, like on a Mac: charge, power source, time left and the power saving mode.
std::vector<MenuItem> MenuBar::batteryMenu() {
    std::vector<MenuItem> m;
    int pct = (int)std::lround(batteryLevel_ * 100);
    m.push_back(MenuItem::Header(std::wstring(T(L"Batterie", L"Battery")) + L"  " + std::to_wstring(pct) + L" %"));
    m.push_back(Act(onBattery_ ? T(L"Stromquelle: Batterie", L"Power Source: Battery") : T(L"Stromquelle: Netzteil", L"Power Source: Power Adapter"),
                    L"", nullptr, true));
    if (batterySecs_ > 0) {
        int hh = batterySecs_ / 3600, mm = (batterySecs_ % 3600) / 60;
        std::wstring left = std::to_wstring(hh) + L":" + (mm < 10 ? L"0" : L"") + std::to_wstring(mm);
        m.push_back(Act(TF(L"Restzeit: %s Std.", L"Time Remaining: %s h", left), L"", nullptr, true));
    } else if (!onBattery_ && pct >= 100) {
        m.push_back(Act(T(L"Vollständig geladen", L"Fully Charged"), L"", nullptr, true));
    }
    m.push_back(MenuItem::Sep());
    MenuItem low = Act(T(L"Stromsparmodus", L"Low Power Mode"), L"", nullptr);
    struct O { const wchar_t* de; const wchar_t* en; int v; };
    // i18n-table: {de, en} pairs below are translated with T()
    O os[] = {{L"Aus", L"Off", 0}, {L"Bei Batteriebetrieb", L"Only on Battery", 1}, {L"Immer", L"Always", 2}};
    for (auto& o : os) {
        int v = o.v;
        MenuItem mi = Act(T(o.de, o.en), L"", [this, v] {
            SetSettingI(L"powerSave", v);
            g_powerMode = v;
            tick();
        });
        mi.checked = g_powerMode == v;
        low.sub.push_back(mi);
    }
    low.checked = g.powerSave;
    m.push_back(low);
    MenuItem pc = Act(T(L"Prozent anzeigen", L"Show Percentage"), L"", [this] {
        SetSettingI(L"batteryPercent", g_batteryPercent ? 0 : 1);
        g_batteryPercent = !g_batteryPercent;
        layout();
        invalidate();
    });
    pc.checked = g_batteryPercent;
    m.push_back(pc);
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"Batterieeinstellungen …", L"Battery Settings…"), L"", [] { apps::Open(L"ms-settings:batterysaver"); }));
    return m;
}

std::vector<MenuItem> MenuBar::buildMenu(const Item& it) {
    std::vector<MenuItem> m;
    std::wstring app = focus.desktop ? std::wstring(T(L"Explorer", L"Explorer")) : focus.name;
    if (it.kind == kLogo) {
        m.push_back(Act(T(L"Über diesen PC", L"About This PC"), L"", [] { apps::Open(L"ms-settings:about"); }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Systemeinstellungen …", L"System Settings…"), L"", [] { apps::Open(L"ms-settings:"); }));
        m.push_back(Act(T(L"QuasarOS-Einstellungen …", L"QuasarOS Settings…"), L"", [] { OpenSettings(); }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Sofort beenden …", L"Force Quit…"), ShortcutLabel(true, true, false, L"\u238B"), [] { apps::Open(L"taskmgr.exe"); }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Ruhezustand", L"Sleep"), L"", [] { SetSuspendState(FALSE, FALSE, FALSE); }));
        m.push_back(Act(T(L"Neustart …", L"Restart…"), L"", [] {
            if (Confirm(T(L"Möchtest du den Computer jetzt neu starten?", L"Restart the computer now?"))) RunCmd(L"shutdown.exe /r /t 0");
        }));
        m.push_back(Act(T(L"Ausschalten …", L"Shut Down…"), L"", [] {
            if (Confirm(T(L"Möchtest du den Computer jetzt ausschalten?", L"Shut down the computer now?"))) RunCmd(L"shutdown.exe /s /t 0");
        }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Bildschirm sperren", L"Lock Screen"), L"", [] { LockWorkStation(); }));
        std::wstring un = UserName();
        m.push_back(Act(TF(L"%s abmelden …", L"Log Out %s…", un), L"", [] {
            if (Confirm(T(L"Möchtest du dich jetzt abmelden? Nicht gesicherte Arbeit geht verloren.",
                          L"Log out now? Unsaved work will be lost.")))
                ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_FLAG_PLANNED);
        }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"QuasarOS beenden", L"Quit QuasarOS"), ShortcutLabel(true, true, true, L"Q"), [] { QuitQuasar(); }));
        return m;
    }
    if (it.kind == kApp && focus.key == L"quasaros.settings") {
        m.push_back(Act(T(L"Über QuasarOS", L"About QuasarOS"), L"", [] { OpenSettings(L"general"); }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(TF(L"%s ausblenden", L"Hide %s", app), ShortcutLabel(true, false, false, L"H"), [] {
            if (HWND h = SettingsWindow()) ShowWindow(h, SW_MINIMIZE);
        }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(TF(L"%s beenden", L"Quit %s", app), ShortcutLabel(true, false, false, L"W"), [] { CloseSettings(); }));
        return m;
    }
    if (it.kind == kApp) {
        std::wstring key = focus.key;
        HWND fh = focus.hwnd;
        m.push_back(Act(TF(L"Über %s", L"About %s", app), L"", [fh] {
            std::wstring exe = GetWindowExePath(fh);
            if (!exe.empty()) {
                SHELLEXECUTEINFOW si{sizeof(si)};
                si.fMask = SEE_MASK_INVOKEIDLIST;
                si.lpVerb = L"properties";
                si.lpFile = exe.c_str();
                si.nShow = SW_SHOW;
                ShellExecuteExW(&si);
            }
        }, focus.desktop));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(TF(L"%s ausblenden", L"Hide %s", app), ShortcutLabel(true, false, false, L"H"), [key] {
            for (auto& w : apps::Windows()) if (w.key == key) ShowWindow(w.hwnd, SW_MINIMIZE);
        }, focus.desktop));
        m.push_back(Act(T(L"Andere ausblenden", L"Hide Others"), ShortcutLabel(true, false, true, L"H"), [key] {
            for (auto& w : apps::Windows()) if (w.key != key) ShowWindow(w.hwnd, SW_MINIMIZE);
        }));
        m.push_back(Act(T(L"Alle einblenden", L"Show All"), L"", [] {
            for (auto& w : apps::Windows()) if (w.minimized) ShowWindow(w.hwnd, SW_RESTORE);
        }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(TF(L"%s beenden", L"Quit %s", app), ShortcutLabel(false, false, true, L"F4"), [key] { apps::CloseApp(key); },
                        focus.desktop));
        return m;
    }
    if (it.kind == kMenu) {
        if (appMenu_ && focus.hwnd) {
            HMENU sub = GetSubMenu(appMenu_, it.id);
            if (sub) return ReadHMenu(focus.hwnd, sub, 0);
            return m;
        }
        const std::wstring& t = menuTitles_[it.id];
        bool explorer = focus.desktop || focus.key == L"microsoft.windows.explorer";
        if (t == T(L"Ablage", L"File")) {
            m.push_back(Act(explorer ? T(L"Neues Fenster", L"New Window") : T(L"Neu", L"New"), ShortcutLabel(true, false, false, L"N"),
                            explorer ? std::function<void()>([] { apps::Open(L"explorer.exe"); }) : Keys({VK_CONTROL, 'N'})));
            if (explorer) m.push_back(Act(T(L"Neuer Ordner", L"New Folder"), ShortcutLabel(true, true, false, L"N"), Keys({VK_CONTROL, VK_SHIFT, 'N'}), focus.desktop));
            else m.push_back(Act(T(L"Öffnen …", L"Open…"), ShortcutLabel(true, false, false, L"O"), Keys({VK_CONTROL, 'O'})));
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Fenster schließen", L"Close Window"), ShortcutLabel(true, false, false, L"W"), Keys({VK_CONTROL, 'W'}), focus.desktop));
            if (!explorer) {
                m.push_back(Act(T(L"Sichern", L"Save"), ShortcutLabel(true, false, false, L"S"), Keys({VK_CONTROL, 'S'})));
                m.push_back(MenuItem::Sep());
                m.push_back(Act(T(L"Drucken …", L"Print…"), ShortcutLabel(true, false, false, L"P"), Keys({VK_CONTROL, 'P'})));
            }
        } else if (t == T(L"Bearbeiten", L"Edit")) {
            m.push_back(Act(T(L"Widerrufen", L"Undo"), ShortcutLabel(true, false, false, L"Z"), Keys({VK_CONTROL, 'Z'})));
            m.push_back(Act(T(L"Wiederholen", L"Redo"), ShortcutLabel(true, false, false, L"Y"), Keys({VK_CONTROL, 'Y'})));
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Ausschneiden", L"Cut"), ShortcutLabel(true, false, false, L"X"), Keys({VK_CONTROL, 'X'})));
            m.push_back(Act(T(L"Kopieren", L"Copy"), ShortcutLabel(true, false, false, L"C"), Keys({VK_CONTROL, 'C'})));
            m.push_back(Act(T(L"Einsetzen", L"Paste"), ShortcutLabel(true, false, false, L"V"), Keys({VK_CONTROL, 'V'})));
            m.push_back(Act(T(L"Alles auswählen", L"Select All"), ShortcutLabel(true, false, false, L"A"), Keys({VK_CONTROL, 'A'})));
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Suchen", L"Find"), ShortcutLabel(true, false, false, L"F"), Keys({VK_CONTROL, 'F'})));
        } else if (t == T(L"Darstellung", L"View")) {
            {
                HWND fh = focus.hwnd;
                bool fs = !focus.desktop && arrange::IsFullScreen(fh);
                m.push_back(Act(fs ? T(L"Vollbildmodus beenden", L"Exit Full Screen") : T(L"Vollbildmodus", L"Enter Full Screen"), L"",
                                [fh] { arrange::ToggleFullScreen(fh); }, focus.desktop));
            }
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Vergrößern", L"Zoom In"), ShortcutLabel(true, false, false, L"+"), Keys({VK_CONTROL, VK_OEM_PLUS})));
            m.push_back(Act(T(L"Verkleinern", L"Zoom Out"), ShortcutLabel(true, false, false, L"-"), Keys({VK_CONTROL, VK_OEM_MINUS})));
            m.push_back(Act(T(L"Originalgröße", L"Actual Size"), ShortcutLabel(true, false, false, L"0"), Keys({VK_CONTROL, '0'})));
        } else if (t == T(L"Gehe zu", L"Go")) {
            struct F { const wchar_t* de; const wchar_t* en; const KNOWNFOLDERID* id; };
            // i18n-table: {de, en} pairs below are translated with T()
            F fs[] = {{L"Dokumente", L"Documents", &FOLDERID_Documents}, {L"Schreibtisch", L"Desktop", &FOLDERID_Desktop},
                      {L"Downloads", L"Downloads", &FOLDERID_Downloads}, {L"Persönlich", L"Home", &FOLDERID_Profile},
                      {L"Bilder", L"Pictures", &FOLDERID_Pictures}, {L"Musik", L"Music", &FOLDERID_Music}};
            for (auto& f : fs) {
                PWSTR p = nullptr;
                std::wstring path;
                if (SUCCEEDED(SHGetKnownFolderPath(*f.id, 0, nullptr, &p))) { path = p; CoTaskMemFree(p); }
                m.push_back(Act(T(f.de, f.en), L"", [path] { apps::Open(path); }, path.empty()));
            }
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Dieser PC", L"Computer"), L"", [] { apps::Open(L"shell:MyComputerFolder"); }));
            m.push_back(Act(T(L"Netzwerk", L"Network"), L"", [] { apps::Open(L"shell:NetworkPlacesFolder"); }));
            m.push_back(Act(T(L"Papierkorb", L"Trash"), L"", [] { apps::Open(L"shell:RecycleBinFolder"); }));
        } else if (t == T(L"Fenster", L"Window")) {
            HWND fh = focus.hwnd;
            m.push_back(Act(T(L"Im Dock ablegen", L"Minimize"), ShortcutLabel(true, false, false, L"M"), [fh] { ShowWindow(fh, SW_MINIMIZE); }, focus.desktop));
            m.push_back(Act(T(L"Zoomen", L"Zoom"), L"", [fh] { ShowWindow(fh, IsZoomed(fh) ? SW_RESTORE : SW_MAXIMIZE); }, focus.desktop));
            m.push_back(MenuItem::Sep());
            m.push_back(Act(T(L"Füllen", L"Fill"), L"", [fh] { arrange::Arrange(fh, arrange::Place::Fill); }, focus.desktop));
            m.push_back(Act(T(L"Zentrieren", L"Center"), L"", [fh] { arrange::Arrange(fh, arrange::Place::Center); }, focus.desktop));
            {
                MenuItem mv = Act(T(L"Bewegen & Größe ändern", L"Move & Resize"), L"", nullptr, focus.desktop);
                struct P { const wchar_t* de; const wchar_t* en; arrange::Place p; };
                // i18n-table: {de, en} pairs below are translated with T()
                P ps[] = {{L"Links", L"Left", arrange::Place::Left}, {L"Rechts", L"Right", arrange::Place::Right},
                          {L"Oben", L"Top", arrange::Place::Top}, {L"Unten", L"Bottom", arrange::Place::Bottom},
                          {L"Oben links", L"Top Left", arrange::Place::TopLeft}, {L"Oben rechts", L"Top Right", arrange::Place::TopRight},
                          {L"Unten links", L"Bottom Left", arrange::Place::BottomLeft}, {L"Unten rechts", L"Bottom Right", arrange::Place::BottomRight}};
                for (auto& pp : ps) {
                    arrange::Place pl = pp.p;
                    mv.sub.push_back(Act(T(pp.de, pp.en), L"", [fh, pl] { arrange::Arrange(fh, pl); }));
                    if (pl == arrange::Place::Bottom) mv.sub.push_back(MenuItem::Sep());
                }
                if (!focus.desktop) m.push_back(mv);
            }
            m.push_back(Act(T(L"Zurück zur vorherigen Größe", L"Return to Previous Size"), L"", [fh] { arrange::Restore(fh); },
                            focus.desktop || !arrange::CanRestore(fh)));
            m.push_back(MenuItem::Sep());
            std::wstring key = focus.key;
            m.push_back(Act(T(L"Alle nach vorne bringen", L"Bring All to Front"), L"", [key] { apps::ActivateApp(key); }, focus.desktop));
            auto ws = apps::Windows();
            bool any = false;
            for (auto& w : ws) {
                if (w.key != focus.key) continue;
                if (!any) { m.push_back(MenuItem::Sep()); any = true; }
                MenuItem mi = Act(w.title, L"", [hh = w.hwnd] { apps::ForceForeground(hh); });
                mi.checked = w.hwnd == focus.hwnd;
                m.push_back(mi);
            }
        } else if (t == T(L"Hilfe", L"Help")) {
            m.push_back(Act(TF(L"%s-Hilfe", L"%s Help", app), L"F1", Keys({VK_F1}), focus.desktop));
        }
        return m;
    }
    return m;
}

void MenuBar::openItem(int i) {
    if (i < 0) return;
    auto& it = items_[i];
    if (it.kind == kStatus) {
        popup_.close();
        open_ = -1;
        if (it.id == sBattery) {
            auto menu = batteryMenu();
            open_ = i;
            int idx = i;
            popup_.growFrom(RECT{x + (LONG)it.r.left, y + Si(3), x + (LONG)it.r.right, y + h - Si(3)});
            popup_.open(std::move(menu), x + (int)it.r.right, y + h + Si(2), [this, idx] {
                if (open_ == idx) { open_ = -1; invalidate(); }
            }, true);
            return;
        }
        if (it.id == sSearch) ToggleSpotlight();
        else if (it.id == sQuasar) AiAssistantToggleFromMenu();
        else if (it.id == sControl) ToggleControlCenter(x + (int)it.r.right);
        else if (it.id == sClock) ToggleNotificationCenter();   // like macOS: notifications and widgets
        invalidate();
        return;
    }
    auto menu = buildMenu(it);
    if (menu.empty()) return;
    open_ = i;
    invalidate();
    int idx = i;
    popup_.growFrom(RECT{x + (LONG)it.r.left, y + Si(3), x + (LONG)it.r.right, y + h - Si(3)});
    popup_.open(std::move(menu), x + (int)it.r.left, y + h + Si(2), [this, idx] {
        if (open_ == idx) { open_ = -1; invalidate(); }
    });
}

void MenuBar::onMouseDown(float mx, float, int button) {
    int i = itemAt(mx);
    if (i >= 0 && (items_[i].kind == kTray || items_[i].kind == kTrayMore)) {
        if (items_[i].kind == kTrayMore && i == open_ && popup_.isOpen()) { popup_.close(); open_ = -1; invalidate(); return; }
        trayClick(i, button, false);
        return;
    }
    if (button != 0) return;
    if (i < 0) { popup_.close(); return; }
    if (i == open_ && popup_.isOpen()) { popup_.close(); open_ = -1; invalidate(); return; }
    popup_.close();
    openItem(i);
}

void MenuBar::onDoubleClick(float mx, float) {
    int i = itemAt(mx);
    if (i >= 0 && items_[i].kind == kTray) trayClick(i, 0, true);
}

void MenuBar::onMouseMove(float mx, float) {
    int i = itemAt(mx);
    hot_ = i;
    int th = i >= 0 && items_[i].kind == kTray ? items_[i].id : -1;
    if (th != trayHot_) {
        trayHot_ = th;
        if (th >= 0 && th < (int)trayIcons_.size())
            tray::Hover(trayIcons_[th], POINT{x + (LONG)((items_[i].r.left + items_[i].r.right) / 2), y + h / 2});
    }
    // While a menu is open, sliding over other titles switches menus (like macOS).
    if (open_ >= 0 && popup_.isOpen() && i >= 0 && i != open_ && (items_[i].kind == kMenu || items_[i].kind == kApp || items_[i].kind == kLogo)) {
        popup_.close();
        openItem(i);
    }
}

void MenuBar::onMouseLeave() { hot_ = -1; trayHot_ = -1; }

} // namespace q
