// QuasarOS - Mission Control: all windows side by side as live thumbnails.
#include "shell.h"

namespace q {

class Mission : public Layer {
public:
    struct Win {
        HWND hwnd;
        std::wstring title;
        D2D1_RECT_F from, to;     // screen rects (layer covers the monitor)
        HTHUMBNAIL thumb = nullptr;
        SIZE srcSize{};
        RECT srcRect{};
    };
    std::vector<Win> wins;
    bool open = false;
    double openedAt = 0;
    Spring t;
    int hover = -1;
    HWND pick = nullptr;

    void init() {
        create(L"QuasarOS Mission Control", true);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        t.stiffness = 300; t.damping = 30;
        shell.add(this);
    }

    void layoutGrid() {
        int n = (int)wins.size();
        if (!n) return;
        float top = S(100), bottom = S(120), side = S(50);
        float aw = (float)w - 2 * side, ah = (float)h - top - bottom;
        auto scaleFor = [&](const Win& wi, float cw, float ch) {
            float ww = wi.from.right - wi.from.left, wh = wi.from.bottom - wi.from.top;
            return std::min(1.0f, std::min(cw * 0.88f / ww, ch * 0.82f / wh));
        };
        // Pick the column count that shows the most window area (each window scaled on its own, like macOS).
        int bestCols = 1;
        float bestArea = -1;
        for (int c = 1; c <= n; ++c) {
            int r = (n + c - 1) / c;
            float cw = aw / c, ch = ah / r, area = 0;
            for (auto& wi : wins) {
                float sc = scaleFor(wi, cw, ch);
                area += (wi.from.right - wi.from.left) * sc * (wi.from.bottom - wi.from.top) * sc;
            }
            if (area > bestArea) { bestArea = area; bestCols = c; }
        }
        int cols = bestCols, rows = (n + cols - 1) / cols;
        float cw = aw / cols, ch = ah / rows;
        for (int i = 0; i < n; ++i) {
            int r = i / cols, c = i % cols;
            int inRow = std::min(cols, n - r * cols);
            float rowOffset = (cols - inRow) * cw / 2;
            auto& wi = wins[i];
            float sc = scaleFor(wi, cw, ch);
            float ww = (wi.from.right - wi.from.left) * sc, wh = (wi.from.bottom - wi.from.top) * sc;
            float cx = side + rowOffset + c * cw + cw / 2, cy = top + r * ch + ch / 2 - S(8);
            wi.to = D2D1::RectF(cx - ww / 2, cy - wh / 2, cx + ww / 2, cy + wh / 2);
        }
    }
    void toggle() {
        if (open) { close(nullptr); return; }
        if (!wins.empty()) {
            // Still flying back: just turn around (the thumbnails are still registered).
            open = true;
            pick = nullptr;
            t.target = 1;
            apps::ForceForeground(hwnd);
            return;
        }
        wins.clear();
        for (auto& wi : apps::Windows()) {
            if (wi.minimized) continue;
            RECT fr{};
            if (FAILED(DwmGetWindowAttribute(wi.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) GetWindowRect(wi.hwnd, &fr);
            RECT wr{};
            GetWindowRect(wi.hwnd, &wr);
            Win m;
            m.hwnd = wi.hwnd;
            m.title = wi.title;
            m.from = D2D1::RectF((float)(fr.left - x), (float)(fr.top - y), (float)(fr.right - x), (float)(fr.bottom - y));
            m.srcRect = RECT{fr.left - wr.left, fr.top - wr.top, fr.right - wr.left, fr.bottom - wr.top};
            wins.push_back(m);
        }
        layoutGrid();
        open = true;
        openedAt = NowSeconds();
        pick = nullptr;
        hover = -1;
        t.snap(0);
        t.target = 1;
        show(true, true);
        apps::ForceForeground(hwnd);
        for (auto& wi : wins) {
            if (SUCCEEDED(DwmRegisterThumbnail(hwnd, wi.hwnd, &wi.thumb))) {
                DwmQueryThumbnailSourceSize(wi.thumb, &wi.srcSize);
            }
        }
        updateThumbs();
    }

    void close(HWND activate) {
        if (!open) return;
        open = false;
        pick = activate;
        // Selected window flies back last; others go home together.
        t.target = 0;
    }

    void finish() {
        for (auto& wi : wins)
            if (wi.thumb) { DwmUnregisterThumbnail(wi.thumb); wi.thumb = nullptr; }
        wins.clear();
        show(false);
        if (pick) apps::ForceForeground(pick);
        pick = nullptr;
    }

    static D2D1_RECT_F Lerp(const D2D1_RECT_F& a, const D2D1_RECT_F& b, float k) {
        return D2D1::RectF(a.left + (b.left - a.left) * k, a.top + (b.top - a.top) * k, a.right + (b.right - a.right) * k,
                           a.bottom + (b.bottom - a.bottom) * k);
    }

    void updateThumbs() {
        float k = std::clamp(t.x, 0.0f, 1.2f);
        for (auto& wi : wins) {
            if (!wi.thumb) continue;
            D2D1_RECT_F r = Lerp(wi.from, wi.to, k);
            DWM_THUMBNAIL_PROPERTIES p{};
            p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
            p.rcDestination = RECT{(LONG)r.left, (LONG)r.top, (LONG)r.right, (LONG)r.bottom};
            p.rcSource = wi.srcRect;
            p.fVisible = TRUE;
            p.opacity = 255;
            p.fSourceClientAreaOnly = FALSE;
            DwmUpdateThumbnailProperties(wi.thumb, &p);
        }
    }

    bool animating() const override { return !t.settled(); }
    void update(float dt) override {
        if (!visible()) return;
        t.step(dt);
        updateThumbs();
        if (!open && t.settled()) finish();
    }

    bool adaptiveInk() const override { return false; }
    bool pointerFx() const override { return false; }
    void glassShapes(std::vector<GlassShape>& out) override {
        float a = std::clamp(t.x, 0.0f, 1.0f);
        GlassShape bg;
        float m = S(60);
        bg.rect = D2D1::RectF(-m, -m, (float)w + m, (float)h + m);
        bg.opacity = std::min(1.0f, a * 1.5f);
        bg.blurPx = 14 * a + 1;
        bg.darken = 0.38f * a;
        bg.tintBoost = -glassParams.tint;   // no milky tint, just dim
        out.push_back(bg);
        // Desktop pill at the top
        GlassShape pill;
        float pw = S(150), ph = S(30);
        pill.rect = RectF((float)w / 2 - pw / 2, S(30), pw, ph);
        pill.radius = ph / 2;
        pill.opacity = a;
        pill.regular = true;
        pill.group = 1;
        out.push_back(pill);
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(t.x, 0.0f, 1.0f);
        float pw = S(150), ph = S(30);
        DrawText(dc, T(L"Schreibtisch 1", L"Desktop 1"), Font(S(13), Weight::Medium, true), RectF((float)w / 2 - pw / 2, S(30), pw, ph),
                 g.dark ? Rgba(1, 1, 1, 0.9f * a) : Rgba(0, 0, 0, 0.8f * a));
        if (hover >= 0 && hover < (int)wins.size() && open && t.settled()) {
            auto& wi = wins[hover];
            D2D1_RECT_F r = wi.to;
            D2D1_ROUNDED_RECT rr{D2D1::RectF(r.left - S(4), r.top - S(4), r.right + S(4), r.bottom + S(4)), S(12), S(12)};
            dc->DrawRoundedRectangle(rr, Brush(dc, Accent()), S(4));
            float tw = std::min(MeasureText(wi.title, Font(S(13), Weight::Medium)).width + S(28), (r.right - r.left) + S(40));
            float cx = (r.left + r.right) / 2;
            D2D1_ROUNDED_RECT pill{D2D1::RectF(cx - tw / 2, r.bottom + S(14), cx + tw / 2, r.bottom + S(42)), S(14), S(14)};
            dc->FillRoundedRectangle(pill, Brush(dc, Rgba(0.12f, 0.12f, 0.13f, 0.78f)));
            DrawText(dc, wi.title, Font(S(13), Weight::Medium, true), pill.rect, Rgba(1, 1, 1, 0.95f), true);
        }
    }

    int winAt(float mx, float my) const {
        for (int i = 0; i < (int)wins.size(); ++i)
            if (PtIn(wins[i].to, mx, my)) return i;
        return -1;
    }
    void onMouseMove(float mx, float my) override {
        int i = winAt(mx, my);
        if (i != hover) { hover = i; invalidate(); }
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || !open) return;
        int i = winAt(mx, my);
        close(i >= 0 ? wins[i].hwnd : nullptr);
    }
    bool onKey(UINT vk, bool down) override {
        if (down && vk == VK_ESCAPE) { close(nullptr); return true; }
        return false;
    }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.4) close(nullptr);
    }
};

static Mission* g_mission = nullptr;

void ToggleMission() {
    if (!g_mission) { g_mission = new Mission(); g_mission->init(); }
    g_mission->toggle();
}

} // namespace q
