// QuasarOS - full screen and window tiling like macOS (see winarrange.h).
#include "winarrange.h"
#include "popup.h"
#include "shell.h"

namespace q::arrange {

namespace {

struct Saved {
    WINDOWPLACEMENT wp{sizeof(WINDOWPLACEMENT)};
    bool fullscreen = false;
};
std::map<HWND, Saved> g_saved;
PopupMenu* g_menu = nullptr;
RECT g_anchor{};
double g_awaySince = 0;

// The invisible resize borders: how far the window rect reaches beyond its visible frame.
RECT Borders(HWND h) {
    RECT wr{}, fr{};
    GetWindowRect(h, &wr);
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;
    return RECT{fr.left - wr.left, fr.top - wr.top, wr.right - fr.right, wr.bottom - fr.bottom};
}

// Puts the visible frame of the window exactly on r.
void PlaceFrame(HWND h, RECT r) {
    if (IsZoomed(h) || IsIconic(h)) ShowWindow(h, SW_RESTORE);
    RECT b = Borders(h);
    SetWindowPos(h, nullptr, r.left - b.left, r.top - b.top, (r.right - r.left) + b.left + b.right,
                 (r.bottom - r.top) + b.top + b.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

MONITORINFO Monitor(HWND h) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    return mi;
}

void Remember(HWND h, bool fullscreen) {
    auto it = g_saved.find(h);
    // Moving from one tile to the next keeps the size from before the first one.
    if (it != g_saved.end()) { it->second.fullscreen = fullscreen; return; }
    Saved s;
    GetWindowPlacement(h, &s.wp);
    s.fullscreen = fullscreen;
    g_saved[h] = s;
}

MenuItem Item(const std::wstring& text, std::function<void()> f, bool disabled = false) {
    MenuItem m;
    m.text = text;
    m.action = std::move(f);
    m.disabled = disabled;
    return m;
}

} // namespace

bool IsFullScreen(HWND h) {
    auto it = g_saved.find(h);
    return it != g_saved.end() && it->second.fullscreen && IsWindow(h);
}

bool CanRestore(HWND h) { return g_saved.count(h) != 0 && IsWindow(h); }

bool Restore(HWND h) {
    auto it = g_saved.find(h);
    if (it == g_saved.end()) return false;
    WINDOWPLACEMENT wp = it->second.wp;
    g_saved.erase(it);
    if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE) wp.showCmd = SW_SHOWNORMAL;
    SetWindowPlacement(h, &wp);
    if (wp.showCmd == SW_SHOWMAXIMIZED) ShowWindow(h, SW_SHOWMAXIMIZED);
    return true;
}

void ToggleFullScreen(HWND h) {
    if (!h || !IsWindow(h)) return;
    if (IsFullScreen(h)) { Restore(h); return; }
    Remember(h, true);
    MONITORINFO mi = Monitor(h);
    PlaceFrame(h, mi.rcMonitor);
    apps::ForceForeground(h);
    Log(L"full screen on");
}

void Arrange(HWND h, Place p) {
    if (!h || !IsWindow(h)) return;
    if (p == Place::Fill) {
        Remember(h, false);
        ShowWindow(h, SW_MAXIMIZE);
        return;
    }
    MONITORINFO mi = Monitor(h);
    RECT wa = mi.rcWork;
    // Tiled windows keep a small margin, like macOS.
    int m = Si(6);
    RECT a{wa.left + m, wa.top + m, wa.right - m, wa.bottom - m};
    int midX = (a.left + a.right) / 2, midY = (a.top + a.bottom) / 2, half = m / 2;
    RECT r = a;
    switch (p) {
    case Place::Left: r.right = midX - half; break;
    case Place::Right: r.left = midX + half; break;
    case Place::Top: r.bottom = midY - half; break;
    case Place::Bottom: r.top = midY + half; break;
    case Place::TopLeft: r.right = midX - half; r.bottom = midY - half; break;
    case Place::TopRight: r.left = midX + half; r.bottom = midY - half; break;
    case Place::BottomLeft: r.right = midX - half; r.top = midY + half; break;
    case Place::BottomRight: r.left = midX + half; r.top = midY + half; break;
    case Place::Center: {
        RECT fr{};
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) GetWindowRect(h, &fr);
        if (IsZoomed(h)) {   // a maximised window becomes two thirds of the screen
            int w = (wa.right - wa.left) * 2 / 3, hh = (wa.bottom - wa.top) * 2 / 3;
            fr = RECT{0, 0, w, hh};
        }
        int w = std::min<int>(fr.right - fr.left, wa.right - wa.left), hh = std::min<int>(fr.bottom - fr.top, wa.bottom - wa.top);
        r.left = (wa.left + wa.right - w) / 2;
        r.top = (wa.top + wa.bottom - hh) / 2;
        r.right = r.left + w;
        r.bottom = r.top + hh;
        break;
    }
    default: break;
    }
    Remember(h, false);
    PlaceFrame(h, r);
}

void ShowMenu(HWND h, POINT at, RECT anchor) {
    if (!h || !IsWindow(h)) return;
    if (!g_menu) g_menu = new PopupMenu();
    g_anchor = anchor;
    g_awaySince = 0;
    bool fs = IsFullScreen(h);
    std::vector<MenuItem> m;
    m.push_back(Item(fs ? T(L"Vollbildmodus beenden", L"Exit Full Screen") : T(L"Vollbildmodus", L"Enter Full Screen"),
                     [h] { ToggleFullScreen(h); }));
    m.push_back(MenuItem::Sep());
    m.push_back(MenuItem::Header(T(L"Bewegen & Größe ändern", L"Move & Resize")));
    struct P { const wchar_t* de; const wchar_t* en; Place p; };
    // i18n-table: {de, en} pairs below are translated with T()
    P ps[] = {{L"Links", L"Left", Place::Left}, {L"Rechts", L"Right", Place::Right},
              {L"Oben", L"Top", Place::Top}, {L"Unten", L"Bottom", Place::Bottom},
              {L"Oben links", L"Top Left", Place::TopLeft}, {L"Oben rechts", L"Top Right", Place::TopRight},
              {L"Unten links", L"Bottom Left", Place::BottomLeft}, {L"Unten rechts", L"Bottom Right", Place::BottomRight}};
    for (auto& p : ps) {
        Place pl = p.p;
        m.push_back(Item(T(p.de, p.en), [h, pl] { Arrange(h, pl); }));
        if (pl == Place::Bottom) m.push_back(MenuItem::Sep());
    }
    m.push_back(MenuItem::Sep());
    m.push_back(MenuItem::Header(T(L"Füllen & Anordnen", L"Fill & Arrange")));
    m.push_back(Item(T(L"Füllen", L"Fill"), [h] { Arrange(h, Place::Fill); }));
    m.push_back(Item(T(L"Zentrieren", L"Center"), [h] { Arrange(h, Place::Center); }));
    m.push_back(MenuItem::Sep());
    m.push_back(Item(T(L"Zurück zur vorherigen Größe", L"Return to Previous Size"), [h] { Restore(h); }, !CanRestore(h)));
    g_menu->open(std::move(m), at.x, at.y);
}

void TickMenu() {
    if (!g_menu || !g_menu->isOpen()) return;
    POINT p;
    GetCursorPos(&p);
    RECT a = g_anchor;
    InflateRect(&a, Si(6), Si(6));
    bool close = g_menu->containsScreenPoint(p) || (a.right > a.left && PtInRect(&a, p));
    if (close) { g_awaySince = 0; return; }
    double now = NowSeconds();
    if (g_awaySince == 0) g_awaySince = now;
    else if (now - g_awaySince > 0.5) g_menu->close();
}

void CloseMenu() { if (g_menu && g_menu->isOpen()) g_menu->close(); }

void Forget(HWND h) { g_saved.erase(h); }

} // namespace q::arrange
