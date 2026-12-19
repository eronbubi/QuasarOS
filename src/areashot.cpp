// QuasarOS - area screenshot (Win+Shift+4): drag a rectangle, the PNG lands on the desktop.
#include "shell.h"
#include "snapshot.h"
#include "island.h"
#include <mmsystem.h>

namespace q {

class AreaShot : public Layer {
public:
    bool active = false, dragging = false;
    POINT a{}, b{};

    void init() {
        create(L"QuasarOS Screenshot", true);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        shell.add(this);
    }
    bool usesGlass() const override { return false; }
    HCURSOR cursor() const override { return LoadCursorW(nullptr, IDC_CROSS); }

    void start() {
        active = true;
        dragging = false;
        show(true, true);
        apps::ForceForeground(hwnd);
        invalidate();
    }
    void cancel() {
        active = dragging = false;
        show(false);
    }

    RECT sel() const {
        return RECT{std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
    }

    void draw(ID2D1DeviceContext* dc) override {
        // Light veil so the user sees the mode is active; the selection stays clear.
        D2D1_COLOR_F veil = Rgba(0, 0, 0, 0.12f);
        if (!dragging) { dc->FillRectangle(D2D1::RectF(0, 0, (float)w, (float)h), Brush(dc, veil)); return; }
        RECT r = sel();
        float l = (float)(r.left - x), t = (float)(r.top - y), rr = (float)(r.right - x), bb = (float)(r.bottom - y);
        dc->FillRectangle(D2D1::RectF(0, 0, (float)w, t), Brush(dc, veil));
        dc->FillRectangle(D2D1::RectF(0, bb, (float)w, (float)h), Brush(dc, veil));
        dc->FillRectangle(D2D1::RectF(0, t, l, bb), Brush(dc, veil));
        dc->FillRectangle(D2D1::RectF(rr, t, (float)w, bb), Brush(dc, veil));
        dc->DrawRectangle(D2D1::RectF(l, t, rr, bb), Brush(dc, Rgba(1, 1, 1, 0.9f)), 1.0f);
        wchar_t sz[48];
        swprintf_s(sz, L"%d \u00D7 %d", r.right - r.left, r.bottom - r.top);
        D2D1_RECT_F lr = D2D1::RectF(rr + S(8), bb + S(6), rr + S(110), bb + S(26));
        dc->FillRoundedRectangle(D2D1_ROUNDED_RECT{lr, S(6), S(6)}, Brush(dc, Rgba(0, 0, 0, 0.55f)));
        DrawText(dc, sz, Font(S(12), Weight::Medium, true), lr, Rgba(1, 1, 1, 0.95f));
    }

    void onMouseDown(float, float, int button) override {
        if (button != 0) { cancel(); return; }
        GetCursorPos(&a);
        b = a;
        dragging = true;
        invalidate();
    }
    void onMouseMove(float, float) override {
        if (!dragging) return;
        GetCursorPos(&b);
        invalidate();
    }
    void onMouseUp(float, float, int button) override {
        if (button != 0 || !dragging) return;
        GetCursorPos(&b);
        RECT r = sel();
        cancel();
        if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
        std::wstring p = DefaultScreenshotPath();
        bool ok;
        { IslandShotScope noIsland; ok = TakeSnapshot(p, &r); }   // the island is not part of the picture
        if (ok) {
            PlaySoundW(L"SystemAsterisk", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
            IslandScreenshot(p);   // QuasarOS 2.0: preview in the Dynamic Island + floating thumbnail
        }
    }
    bool onKey(UINT vk, bool down) override {
        if (down && vk == VK_ESCAPE) { cancel(); return true; }
        return false;
    }
};

static AreaShot* g_area = nullptr;

void AreaShotStart() {
    if (!g_area) { g_area = new AreaShot(); g_area->init(); }
    g_area->start();
}

} // namespace q
