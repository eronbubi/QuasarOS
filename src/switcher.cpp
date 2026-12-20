// QuasarOS - the app switcher in the macOS style (see switcher.h).
#include "switcher.h"
#include "shell.h"
#include "glass.h"

namespace q::switcher {

namespace {

const UINT_PTR kShowTimer = 0x5A10;

struct App {
    std::wstring key, name, icon;
    std::vector<HWND> wins;          // front to back
    bool anyVisible = false;
};

class Panel : public Layer {
public:
    std::vector<App> apps;
    int sel = 0, hover = -1;
    Spring appear;
    float cell = 0, iconPx = 0, pad = 0, nameH = 0;

    bool init() {
        if (!create(L"QuasarOS App Switcher", false)) return false;
        appear.stiffness = 520;
        appear.damping = 40;
        return true;
    }

    float margin() const { return S(glassParams.shadowRadius) + S(10); }

    void layoutFor() {
        RECT m = g.monitor;
        float maxW = (float)(m.right - m.left) - S(80);
        pad = S(14);
        nameH = S(26);
        cell = S(100);
        iconPx = S(76);
        float need = pad * 2 + cell * apps.size();
        if (need > maxW && !apps.empty()) {   // many apps: smaller icons, like macOS
            cell = std::max(S(44), (maxW - pad * 2) / apps.size());
            iconPx = cell * 0.76f;
        }
        float pw = pad * 2 + cell * apps.size(), ph = pad * 2 + cell + nameH;
        float mg = margin();
        int lw = (int)std::ceil(pw + mg * 2), lh = (int)std::ceil(ph + mg * 2);
        setBounds((m.left + m.right - lw) / 2, (m.top + m.bottom - lh) / 2, lw, lh);
    }

    D2D1_RECT_F panelRect() const {
        float mg = margin();
        return D2D1::RectF(mg, mg, (float)w - mg, (float)h - mg);
    }

    D2D1_RECT_F cellRect(int i) const {
        D2D1_RECT_F p = panelRect();
        float l = p.left + pad + cell * i;
        return D2D1::RectF(l, p.top + pad, l + cell, p.top + pad + cell);
    }

    void update(float dt) override { appear.step(dt); }
    bool animating() const override { return !appear.settled(); }
    float appearScale() const override { return 0.94f + 0.06f * std::clamp(appear.x, 0.0f, 1.0f); }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F((float)w / 2, (float)h / 2); }

    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = panelRect();
        s.radius = S(28);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.35f;
        out.push_back(s);
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        bool dark = g.dark;
        for (int i = 0; i < (int)apps.size(); ++i) {
            D2D1_RECT_F c = cellRect(i);
            if (i == sel) {
                D2D1_ROUNDED_RECT rr{D2D1::RectF(c.left + S(4), c.top + S(4), c.right - S(4), c.bottom - S(4)), S(18), S(18)};
                dc->FillRoundedRectangle(rr, Brush(dc, dark ? Rgba(1, 1, 1, 0.16f * a) : Rgba(0, 0, 0, 0.10f * a)));
            }
            float cx = (c.left + c.right) / 2, cy = (c.top + c.bottom) / 2;
            if (ID2D1Bitmap* b = IconFor(dc, apps[i].icon, (int)iconPx))
                dc->DrawBitmap(b, D2D1::RectF(cx - iconPx / 2, cy - iconPx / 2, cx + iconPx / 2, cy + iconPx / 2), a,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        if (sel >= 0 && sel < (int)apps.size()) {
            D2D1_RECT_F p = panelRect();
            D2D1_RECT_F c = cellRect(sel);
            float cx = (c.left + c.right) / 2;
            float tw = std::max(cell * 2, S(220));
            D2D1_RECT_F tr = D2D1::RectF(std::max(p.left + S(8), cx - tw / 2), c.bottom - S(2),
                                         std::min(p.right - S(8), cx + tw / 2), c.bottom + nameH);
            DrawText(dc, apps[sel].name, Font(S(13), Weight::Medium, true), tr, dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a), true);
        }
    }

    int cellAt(float mx, float my) const {
        for (int i = 0; i < (int)apps.size(); ++i) {
            D2D1_RECT_F c = cellRect(i);
            if (mx >= c.left && mx < c.right && my >= c.top && my < c.bottom + nameH) return i;
        }
        return -1;
    }
    void onMouseMove(float mx, float my) override {
        int i = cellAt(mx, my);
        if (i >= 0 && i != sel) { sel = i; invalidate(); }
    }
    void onMouseDown(float mx, float my, int button) override {
        int i = cellAt(mx, my);
        if (i >= 0 && button == 0) { sel = i; Commit(); }
    }
};

Panel* g_panel = nullptr;
std::vector<App> g_apps;
int g_sel = 0;
bool g_open = false, g_shown = false;

std::vector<App> Collect() {
    std::vector<App> out;
    for (auto& w : apps::Windows()) {
        if (w.key.empty()) continue;
        auto it = std::find_if(out.begin(), out.end(), [&](const App& a) { return a.key == w.key; });
        if (it == out.end()) {
            AppEntry e = apps::FromWindow(w);
            App a;
            a.key = w.key;
            a.name = e.name.empty() ? w.title : e.name;
            a.icon = e.iconPath;
            out.push_back(a);
            it = out.end() - 1;
        }
        it->wins.push_back(w.hwnd);
        if (!w.minimized) it->anyVisible = true;
    }
    return out;
}

void Refresh() {
    if (!g_panel || !g_shown) return;
    g_panel->apps = g_apps;
    g_panel->sel = g_sel;
    g_panel->invalidate();
}

void Begin(int dir) {
    g_apps = Collect();
    if (g_apps.empty()) return;
    g_open = true;
    g_shown = false;
    int n = (int)g_apps.size();
    g_sel = dir > 0 ? (n > 1 ? 1 : 0) : n - 1;
    // A quick Alt+Tab switches without the panel; it appears when Alt stays down a moment.
    SetTimer(g.mainWnd, kShowTimer, 110, nullptr);
}

void Close() {
    KillTimer(g.mainWnd, kShowTimer);
    g_open = false;
    g_shown = false;
    if (g_panel) g_panel->show(false);
}

void ActivateApp(const App& a) {
    // The app's front window; restore it if all of the app's windows are minimised.
    for (HWND h : a.wins)
        if (IsWindow(h) && !IsIconic(h)) { apps::ActivateApp(a.key); return; }
    for (HWND h : a.wins)
        if (IsWindow(h)) { ShowWindow(h, SW_RESTORE); apps::ForceForeground(h); return; }
}

} // namespace

bool Open() { return g_open; }

void ShowNow() {
    KillTimer(g.mainWnd, kShowTimer);
    if (!g_open || g_shown) return;
    if (!g_panel) {
        g_panel = new Panel();
        if (!g_panel->init()) { delete g_panel; g_panel = nullptr; return; }
        shell.add(g_panel);
    }
    g_shown = true;
    g_panel->apps = g_apps;
    g_panel->sel = g_sel;
    g_panel->layoutFor();
    g_panel->appear.snap(0);
    g_panel->appear.target = 1;
    g_panel->show(true);
    g_panel->invalidate();
}

void Next() {
    if (!g_open) { Begin(1); return; }
    if (g_apps.empty()) return;
    g_sel = (g_sel + 1) % (int)g_apps.size();
    Refresh();
}

void Prev() {
    if (!g_open) { Begin(-1); return; }
    if (g_apps.empty()) return;
    g_sel = (g_sel + (int)g_apps.size() - 1) % (int)g_apps.size();
    Refresh();
}

void Commit() {
    if (!g_open) return;
    if (g_panel && g_shown) g_sel = g_panel->sel;   // the mouse may have chosen
    App a = g_sel >= 0 && g_sel < (int)g_apps.size() ? g_apps[g_sel] : App{};
    Close();
    if (!a.key.empty()) ActivateApp(a);
}

void Cancel() { Close(); }

void QuitSelected() {
    if (!g_open || g_apps.empty()) return;
    if (g_panel && g_shown) g_sel = g_panel->sel;
    apps::CloseApp(g_apps[g_sel].key);
    g_apps.erase(g_apps.begin() + g_sel);
    if (g_apps.empty()) { Close(); return; }
    if (g_sel >= (int)g_apps.size()) g_sel = (int)g_apps.size() - 1;
    if (g_shown && g_panel) { g_panel->apps = g_apps; g_panel->sel = g_sel; g_panel->layoutFor(); g_panel->invalidate(); }
}

void CycleWindows() {
    if (focus.desktop || focus.key.empty()) return;
    std::vector<HWND> mine;
    for (auto& w : apps::Windows())
        if (w.key == focus.key && !w.minimized) mine.push_back(w.hwnd);
    if (mine.size() < 2) return;
    // The front window goes to the back of the app's windows, the next one comes forward.
    apps::ForceForeground(mine[1]);
    SetWindowPos(mine[0], mine.back(), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

} // namespace q::switcher
