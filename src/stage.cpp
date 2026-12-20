// QuasarOS - Stage Manager: the app in front stays on the stage, the other apps wait on the left
// as pictures of their windows. A click brings a group back (the current one goes to the side),
// Shift+click adds it to the stage. Windows that wait are minimised, never moved or hidden, so
// they are always reachable (Dock, Alt+Tab) and nothing is lost if QuasarOS stops.
#include "layer.h"
#include "stage.h"
#include "apps.h"
#include "shell.h"
#include "gfx.h"
#include <sstream>

namespace q::stage {

struct Group {
    std::vector<HWND> wins;
    std::wstring key, name, icon;
    HBITMAP snap = nullptr;          // picture of the front window when it went to the side
    int snapW = 0, snapH = 0;
    ComPtr<ID2D1Bitmap> bmp;
    double used = 0;
    bool fake = false;               // tests
    uint32_t fakeColor = 0;
};

static std::vector<Group> g_groups;
static int g_active = -1;
static bool g_on = false, g_busy = false;
static class Strip* g_strip = nullptr;

static void FreeSnap(Group& gr) { if (gr.snap) { DeleteObject(gr.snap); gr.snap = nullptr; } gr.bmp.Reset(); }

// A picture of the window (the app draws itself into it), scaled to at most 480 px width.
static void Snap(Group& gr, HWND h) {
    FreeSnap(gr);
    RECT r{};
    if (!GetWindowRect(h, &r) || r.right - r.left < 20 || r.bottom - r.top < 20) return;
    int W = r.right - r.left, H = r.bottom - r.top;
    HDC screen = GetDC(nullptr);
    HDC full = CreateCompatibleDC(screen), dcSmall = CreateCompatibleDC(screen);
    HBITMAP fb = CreateCompatibleBitmap(screen, W, H);
    HGDIOBJ of = SelectObject(full, fb);
    BOOL ok = PrintWindow(h, full, 2 /* PW_RENDERFULLCONTENT */);
    int sw = std::min(480, W), sh = std::max(1, H * sw / W);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = sw; bi.bmiHeader.biHeight = -sh; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP sb = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (ok && sb) {
        HGDIOBJ os = SelectObject(dcSmall, sb);
        SetStretchBltMode(dcSmall, HALFTONE);
        StretchBlt(dcSmall, 0, 0, sw, sh, full, 0, 0, W, H, SRCCOPY);
        SelectObject(dcSmall, os);
        GdiFlush();
        auto* px = (uint32_t*)bits;
        for (int i = 0; i < sw * sh; ++i) px[i] |= 0xFF000000u;   // GDI leaves alpha at 0
        gr.snap = sb; gr.snapW = sw; gr.snapH = sh;
    } else if (sb) DeleteObject(sb);
    SelectObject(full, of);
    DeleteObject(fb);
    DeleteDC(full);
    DeleteDC(dcSmall);
    ReleaseDC(nullptr, screen);
}

static int GroupOf(HWND h) {
    for (int i = 0; i < (int)g_groups.size(); ++i)
        for (HWND w : g_groups[i].wins) if (w == h) return i;
    return -1;
}

static void Prune() {
    for (auto& gr : g_groups)
        gr.wins.erase(std::remove_if(gr.wins.begin(), gr.wins.end(), [&](HWND w) { return !gr.fake && !IsWindow(w); }), gr.wins.end());
    for (int i = (int)g_groups.size() - 1; i >= 0; --i)
        if (g_groups[i].wins.empty() && !g_groups[i].fake) {
            FreeSnap(g_groups[i]);
            g_groups.erase(g_groups.begin() + i);
            if (g_active == i) g_active = -1;
            else if (g_active > i) --g_active;
        }
}

static void SendToSide(int gi) {
    if (gi < 0 || gi >= (int)g_groups.size()) return;
    Group& gr = g_groups[gi];
    HWND front = nullptr;
    for (HWND w : gr.wins) if (IsWindowVisible(w) && !IsIconic(w)) { front = w; break; }
    if (front) Snap(gr, front);
    for (HWND w : gr.wins) if (!IsIconic(w)) ShowWindowAsync(w, SW_SHOWMINNOACTIVE);
}

static void BringOn(int gi, bool keepOthers) {
    if (gi < 0 || gi >= (int)g_groups.size()) return;
    g_busy = true;
    if (!keepOthers && g_active >= 0 && g_active != gi) SendToSide(g_active);
    Group& gr = g_groups[gi];
    gr.used = NowSeconds();
    HWND last = nullptr;
    for (HWND w : gr.wins) { if (IsIconic(w)) ShowWindow(w, SW_RESTORE); last = w; }
    if (last) apps::ForceForeground(last);
    if (keepOthers && g_active >= 0 && g_active != gi) {
        // merge: the group joins the stage
        Group moved = std::move(g_groups[gi]);
        FreeSnap(moved);
        int a = g_active;
        for (HWND w : moved.wins) g_groups[a].wins.push_back(w);
        g_groups.erase(g_groups.begin() + gi);
        if (gi < a) --a;
        g_active = a;
    } else g_active = gi;
    g_busy = false;
}

// ---- the strip on the left -----------------------------------------------------------------------

class Strip : public Layer {
public:
    Spring slide;           // 0 hidden, 1 shown
    std::vector<std::pair<D2D1_RECT_F, int>> cards;
    int hover = -1;
    float mx = -1, my = -1;
    bool covered = false, peek = false;

    float W() const { return S(196); }
    void init() {
        create(L"QuasarOS Stage", false, true);
        slide.stiffness = 300; slide.damping = 32;
        shell.add(this);
        if (!g.headless) SetTimer(hwnd, 9, 200, nullptr);
        place();
    }
    void place() {
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        if (wa.right - wa.left < 200) wa = g.monitor;
        setBounds(wa.left, wa.top, (int)W(), wa.bottom - wa.top);
    }
    std::vector<int> order() const {
        std::vector<int> v;
        for (int i = 0; i < (int)g_groups.size(); ++i) if (i != g_active) v.push_back(i);
        std::sort(v.begin(), v.end(), [](int a, int b) { return g_groups[a].used > g_groups[b].used; });
        if (v.size() > 6) v.resize(6);
        return v;
    }
    bool animating() const override { return !slide.settled(); }
    void update(float dt) override {
        slide.step(dt);
        if (slide.x < 0.01f && slide.target == 0 && visible() && !g.headless) show(false);
    }
    void refresh() {
        bool want = g_on && !order().empty() && (!covered || peek);
        slide.target = want ? 1.0f : 0.0f;
        if (want && !visible()) show(true, false);
        std::vector<RegionRect> rr;
        for (auto& c : cards) rr.push_back({c.first, S(10)});
        setHitRegion(rr.empty() ? std::vector<RegionRect>{{D2D1::RectF(0, 0, 1, 1), 0}} : rr);
        invalidate();
    }
    bool usesGlass() const override { return false; }
    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        cards.clear();
        auto v = order();
        if (v.empty()) return;
        float cw = S(150), ch = S(100), gap = S(34);
        float total = v.size() * ch + (v.size() - 1) * gap;
        float y = ((float)h - total) / 2;
        float off = -(1 - slide.x) * (cw + S(40));
        for (int idx : v) {
            Group& gr = g_groups[idx];
            D2D1_RECT_F r = RectF(S(22) + off, y, cw, ch);
            bool hov = PtIn(r, mx, my);
            if (!gr.bmp && gr.snap) gr.bmp = BitmapFromHBITMAP(dc, gr.snap);
            // a light 3D turn towards the stage, like on the Mac
            D2D1_MATRIX_3X2_F old;
            dc->GetTransform(&old);
            D2D1_POINT_2F c = D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2);
            float sk = hov ? -2.0f : -6.0f, sc = hov ? 1.04f : 1.0f;
            dc->SetTransform(D2D1::Matrix3x2F::Skew(0, sk, c) * D2D1::Matrix3x2F::Scale(sc, sc, c) * old);
            // a second card behind it when the group has more windows
            if (gr.wins.size() > 1) {
                D2D1_RECT_F b = D2D1::RectF(r.left + S(8), r.top - S(8), r.right + S(8), r.bottom - S(8));
                dc->FillRoundedRectangle(D2D1::RoundedRect(b, S(8), S(8)), Brush(dc, Rgba(0.6f, 0.6f, 0.62f, 0.8f)));
            }
            for (int i = 6; i >= 1; --i) {
                float t = i / 6.0f, gr2 = S(8) * t;
                dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - gr2, r.top - gr2 + S(4) * t, r.right + gr2, r.bottom + gr2 + S(4) * t), S(8) + gr2, S(8) + gr2),
                                         Brush(dc, Rgba(0, 0, 0, 0.07f * (1 - t * 0.7f))));
            }
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, S(8), S(8)), &clip);
            ComPtr<ID2D1Layer> lay;
            dc->CreateLayer(&lay);
            dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), lay.Get());
            dc->FillRectangle(r, Brush(dc, gr.fake ? Hex(gr.fakeColor) : Hex(0xE5E5EA)));
            if (gr.bmp) {
                D2D1_SIZE_F s = gr.bmp->GetSize();
                float k = std::max((r.right - r.left) / s.width, (r.bottom - r.top) / s.height);
                float w2 = s.width * k, h2 = s.height * k;
                dc->DrawBitmap(gr.bmp.Get(), RectF(c.x - w2 / 2, r.top, w2, h2), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else if (gr.fake) {
                dc->FillRectangle(RectF(r.left, r.top, cw, S(14)), Brush(dc, Rgba(1, 1, 1, 0.35f)));
                for (int k = 0; k < 4; ++k) dc->FillRectangle(RectF(r.left + S(10), r.top + S(24) + k * S(14), cw * (0.4f + 0.12f * k), S(6)), Brush(dc, Rgba(1, 1, 1, 0.45f)));
            }
            dc->PopLayer();
            dc->DrawRoundedRectangle(D2D1::RoundedRect(r, S(8), S(8)), Brush(dc, Rgba(1, 1, 1, 0.35f)), 1.0f);
            dc->SetTransform(old);
            // the app icon below the card
            D2D1_RECT_F ir = RectF(r.left - S(6), r.bottom - S(16), S(34), S(34));
            if (!gr.icon.empty()) DrawAppIcon(dc, gr.icon, ir);
            else FillSquircle(dc, ir, S(8), Hex(0x8E8E93));
            cards.push_back({D2D1::RectF(r.left - S(8), r.top - S(10), r.right + S(10), r.bottom + S(20)), idx});
            y += ch + gap;
        }
    }
    void onMouseMove(float x2, float y2) override { mx = x2; my = y2; invalidate(); }
    void onMouseLeave() override { mx = my = -1; invalidate(); }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override;
    void onMouseUp(float x2, float y2, int button) override {
        for (auto& c : cards)
            if (PtIn(c.first, x2, y2)) {
                if (g_groups[c.second].fake) { Log(L"stage: card %d", c.second); return; }
                if (button == 1) {
                    // right click: put it on the stage too
                    BringOn(c.second, true);
                } else BringOn(c.second, GetKeyState(VK_SHIFT) < 0);
                peek = false;
                refresh();
                return;
            }
    }
};

// polling: the strip hides when a window on the stage reaches into it, and peeks out when the
// mouse touches the left edge of the screen
static void Poll() {
    if (!g_strip || !g_on) return;
    bool cov = false;
    if (g_active >= 0 && g_active < (int)g_groups.size()) {
        for (HWND w : g_groups[g_active].wins) {
            RECT r{};
            if (!IsWindowVisible(w) || IsIconic(w) || !GetWindowRect(w, &r)) continue;
            if (r.left < g_strip->x + (int)g_strip->W() - Si(20)) cov = true;
        }
    }
    POINT pt{};
    GetCursorPos(&pt);
    bool edge = pt.x <= g.monitor.left + 2;
    bool over = pt.x < g_strip->x + (int)g_strip->W() && g_strip->visible() && g_strip->slide.x > 0.5f;
    bool peek = cov && (edge || (g_strip->peek && over));
    if (cov != g_strip->covered || peek != g_strip->peek) { g_strip->covered = cov; g_strip->peek = peek; g_strip->refresh(); }
}

LRESULT Strip::onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) {
    if (msg == WM_TIMER && wp == 9) { handled = true; Poll(); }
    return 0;
}

void OnForeground(HWND h) {
    if (!g_on || g_busy || !h) return;
    if (!apps::IsSwitchable(h)) return;
    Prune();
    int gi = GroupOf(h);
    if (gi < 0) {
        // a new window: its app's group, or a new group
        std::wstring exe;
        std::wstring key = apps::KeyForWindow(h, &exe);
        for (int i = 0; i < (int)g_groups.size(); ++i) if (g_groups[i].key == key) { gi = i; break; }
        if (gi < 0) {
            Group gr;
            gr.key = key;
            AppEntry a;
            WinInfo wi{h, GetWindowTitle(h), key, exe, false};
            a = apps::FromWindow(wi);
            if (const AppEntry* e = apps::ByKey(key)) a = *e;
            gr.icon = a.iconPath.empty() ? exe : a.iconPath;
            gr.name = a.name;
            g_groups.push_back(gr);
            gi = (int)g_groups.size() - 1;
        }
        g_groups[gi].wins.push_back(h);
    }
    if (gi != g_active) BringOn(gi, false);
    if (g_strip) g_strip->refresh();
}

void OnDestroyed(HWND h) {
    if (!g_on) return;
    if (GroupOf(h) >= 0) { Prune(); if (g_strip) g_strip->refresh(); }
}

void Tick() { if (g_on) Poll(); }

void Apply() {
    bool on = SettingI(L"stageManager", 0) != 0 && !g.headless;
    if (on == g_on) return;
    g_on = on;
    if (on) {
        if (!g_strip) { g_strip = new Strip(); g_strip->init(); }
        // the windows now: grouped by app, the one in front stays on the stage
        g_groups.clear();
        g_active = -1;
        HWND fg = GetForegroundWindow();
        for (auto& w : apps::Windows()) {
            if (w.minimized) continue;
            int gi = -1;
            for (int i = 0; i < (int)g_groups.size(); ++i) if (g_groups[i].key == w.key) gi = i;
            if (gi < 0) {
                Group gr;
                gr.key = w.key;
                AppEntry a = apps::FromWindow(w);
                if (const AppEntry* e = apps::ByKey(w.key)) a = *e;
                gr.icon = a.iconPath.empty() ? w.exe : a.iconPath;
                gr.name = a.name;
                gr.used = NowSeconds() - g_groups.size();
                g_groups.push_back(gr);
                gi = (int)g_groups.size() - 1;
            }
            g_groups[gi].wins.push_back(w.hwnd);
            if (w.hwnd == fg) g_active = gi;
        }
        if (g_active < 0 && !g_groups.empty()) g_active = 0;
        g_busy = true;
        for (int i = 0; i < (int)g_groups.size(); ++i) if (i != g_active) SendToSide(i);
        g_busy = false;
        g_strip->place();
        g_strip->refresh();
        Log(L"stage: on, %d groups", (int)g_groups.size());
    } else {
        // everything comes back
        for (int i = 0; i < (int)g_groups.size(); ++i) {
            if (i == g_active) continue;
            for (HWND w : g_groups[i].wins) if (IsWindow(w) && IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
        }
        for (auto& gr : g_groups) FreeSnap(gr);
        g_groups.clear();
        g_active = -1;
        if (g_strip) g_strip->refresh();
        Log(L"stage: off");
    }
}

bool Active() { return g_on; }

void Shutdown() {
    if (!g_on) return;
    for (int i = 0; i < (int)g_groups.size(); ++i) {
        if (i == g_active) continue;
        for (HWND w : g_groups[i].wins) if (IsWindow(w) && IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
    }
    g_on = false;
}

void TestCmd(const std::wstring& cmd) {
    if (cmd == L"demo") {
        if (!g_strip) { g_strip = new Strip(); g_strip->init(); }
        g_groups.clear();
        const uint32_t cols[] = {0x0A84FF, 0x34C759, 0xFF9F0A, 0xBF5AF2};
        const wchar_t* icons[] = {L"C:\\Windows\\explorer.exe", L"C:\\Windows\\notepad.exe", L"C:\\Windows\\regedit.exe", L"C:\\Windows\\System32\\mspaint.exe"};
        for (int i = 0; i < 4; ++i) {
            Group gr;
            gr.fake = true; gr.fakeColor = cols[i]; gr.icon = icons[i]; gr.used = 10.0 - i;
            gr.wins.push_back((HWND)(INT_PTR)(i + 1));
            if (i == 1) gr.wins.push_back((HWND)(INT_PTR)(i + 10));
            g_groups.push_back(gr);
        }
        g_active = 3;
        g_on = true;
        g_strip->place();
        g_strip->slide.snap(1);
        g_strip->refresh();
        g_strip->show(true, false);
    }
}

} // namespace q::stage
