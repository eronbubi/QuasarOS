// QuasarOS - "Apps": full-screen app grid over a blurred desktop (macOS 26/27 replaced Launchpad with it).
#include "shell.h"
#include "textfield.h"

namespace q {

class AppsView : public Layer {
public:
    TextField field;
    std::vector<const AppEntry*> list;
    bool open = false;
    double openedAt = 0;
    int page = 0, hover = -1, pressed = -1;
    Spring appear, scroll;
    float wheelAcc = 0;

    int cols() const { return 7; }
    int rows() const { return 5; }
    int perPage() const { return cols() * rows(); }
    int pages() const { return std::max(1, ((int)list.size() + perPage() - 1) / perPage()); }
    float gridW() const { return std::min((float)w * 0.74f, S(1180)); }
    float cellW() const { return gridW() / cols(); }
    float cellH() const { return std::min(S(132), ((float)h - S(300)) / rows()); }
    float gridTop() const { return S(130); }
    float gridLeft() const { return ((float)w - gridW()) / 2; }
    float iconSz() const { return std::min(S(84), cellH() - S(40)); }
    D2D1_RECT_F fieldRect() const { return RectF((float)w / 2 - S(130), S(56), S(260), S(36)); }

    void init() {
        create(L"QuasarOS Apps", true);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        appear.stiffness = 520; appear.damping = 42;
        scroll.stiffness = 360; scroll.damping = 36;
        shell.add(this);
    }

    void filter() {
        list.clear();
        std::wstring q = ToLower(field.text);
        for (auto& a : apps::All())
            if (q.empty() || ToLower(a.name).find(q) != std::wstring::npos) list.push_back(&a);
        page = 0;
        scroll.snap(0);
        hover = -1;
        invalidate();
    }

    void toggle() {
        if (open) { close(); return; }
        open = true;
        openedAt = NowSeconds();
        field.text.clear();
        filter();
        appear.snap(0);
        appear.target = 1;
        show(true, true);
        apps::ForceForeground(hwnd);
        SetFocus(hwnd);
    }

    void close() {
        if (!open) return;
        open = false;
        appear.target = 0;   // fade out, then hide in update()
    }

    bool animating() const override { return !appear.settled() || !scroll.settled(); }

    void update(float dt) override {
        appear.step(dt);
        scroll.step(dt);
        if (!open && appear.x < 0.02f && visible()) show(false);
    }

    bool adaptiveInk() const override { return false; }
    bool pointerFx() const override { return false; }
    void glassShapes(std::vector<GlassShape>& out) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        GlassShape bg;
        float m = S(60);   // extend past the screen so no rim is visible
        bg.rect = D2D1::RectF(-m, -m, (float)w + m, (float)h + m);
        bg.radius = 0;
        bg.opacity = a;
        bg.blurPx = 26;
        bg.tintBoost = g.dark ? 0.05f : 0.02f;
        bg.darken = g.dark ? 0.25f : 0.08f;
        bg.group = 0;
        out.push_back(bg);
        GlassShape f;
        f.rect = fieldRect();
        f.radius = S(18);
        f.opacity = a;
        f.regular = true;
        f.tintBoost = 0.2f;
        f.group = 1;
        out.push_back(f);
    }

    D2D1_RECT_F cellRect(int idx) const {
        int pg = idx / perPage(), k = idx % perPage();
        float x = gridLeft() + (k % cols()) * cellW() + pg * (float)w - scroll.x * (float)w;
        float y = gridTop() + (k / cols()) * cellH();
        return RectF(x, y, cellW(), cellH());
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = Rgba(1, 1, 1, 0.95f * a);
        D2D1_COLOR_F labelDark = g.dark ? label : Rgba(0, 0, 0, 0.82f * a);
        // Search field
        D2D1_RECT_F fr = fieldRect();
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.55f * a) : Rgba(0, 0, 0, 0.45f * a);
        glyph::Search(dc, fr.left + S(20), (fr.top + fr.bottom) / 2, S(14), sub);
        if (field.text.empty()) DrawText(dc, T(L"Suchen", L"Search"), Font(S(14)), D2D1::RectF(fr.left + S(36), fr.top, fr.right - S(10), fr.bottom), sub);
        else DrawText(dc, field.text, Font(S(14)), D2D1::RectF(fr.left + S(36), fr.top, fr.right - S(10), fr.bottom), labelDark, true);
        // Icons (zoom in from slightly larger while appearing, like Launchpad)
        float zoom = 1.0f + (1.0f - a) * 0.12f;
        D2D1_MATRIX_3X2_F old;
        dc->GetTransform(&old);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(zoom, zoom, D2D1::Point2F((float)w / 2, (float)h / 2)) * old);
        float isz = iconSz();
        int first = std::max(0, (int)std::floor(scroll.x) * perPage());
        int last = std::min((int)list.size(), (int)(std::ceil(scroll.x) + 1) * perPage());
        for (int i = first; i < last; ++i) {
            D2D1_RECT_F c = cellRect(i);
            if (c.right < 0 || c.left > w) continue;
            float ix = c.left + (cellW() - isz) / 2, iy = c.top + S(4);
            D2D1_RECT_F ir = RectF(ix, iy, isz, isz);
            DrawAppIcon(dc, list[i]->iconPath, ir, a);
            if (i == pressed) {
                float body = isz * 0.86f;
                FillSquircle(dc, RectF(ix + (isz - body) / 2, iy + (isz - body) / 2, body, body), body * 0.225f, Rgba(0, 0, 0, 0.3f * a));
            }
            D2D1_RECT_F lr = D2D1::RectF(c.left + S(4), iy + isz + S(4), c.right - S(4), iy + isz + S(24));
            // label with a soft shadow for legibility on any wallpaper
            DrawText(dc, list[i]->name, Font(S(12.5f), Weight::Medium, true), D2D1::RectF(lr.left, lr.top + S(1), lr.right, lr.bottom + S(1)),
                     g.dark ? Rgba(0, 0, 0, 0.35f * a) : Rgba(1, 1, 1, 0.5f * a), true);
            DrawText(dc, list[i]->name, Font(S(12.5f), Weight::Medium, true), lr, labelDark, true);
        }
        dc->SetTransform(old);
        // Page dots
        int np = pages();
        if (np > 1) {
            float dotY = (float)h - S(120);
            float total = np * S(16);
            for (int p = 0; p < np; ++p) {
                float cx = (float)w / 2 - total / 2 + p * S(16) + S(8);
                bool cur = std::lround(scroll.x) == p;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, dotY), S(3.5f), S(3.5f)),
                                Brush(dc, g.dark ? Rgba(1, 1, 1, (cur ? 0.9f : 0.35f) * a) : Rgba(0, 0, 0, (cur ? 0.75f : 0.25f) * a)));
            }
        }
        (void)label;
    }

    int itemAt(float mx, float my) const {
        float isz = iconSz();
        for (int i = std::max(0, page * perPage()); i < std::min((int)list.size(), (page + 1) * perPage()); ++i) {
            D2D1_RECT_F c = cellRect(i);
            float ix = c.left + (cellW() - isz) / 2, iy = c.top + S(4);
            if (mx >= ix && mx < ix + isz && my >= iy && my < iy + isz + S(24)) return i;
        }
        return -1;
    }

    void goPage(int p) {
        page = std::clamp(p, 0, pages() - 1);
        scroll.target = (float)page;
        invalidate();
    }

    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        pressed = itemAt(mx, my);
        invalidate();
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        int i = itemAt(mx, my);
        int was = pressed;
        pressed = -1;
        D2D1_RECT_F fr = fieldRect();
        if (PtIn(fr, mx, my)) return;
        if (i >= 0 && i == was) {
            AppEntry e = *list[i];
            close();
            apps::Launch(e);
            return;
        }
        if (i < 0) close();
    }
    void onWheel(float d) override {
        wheelAcc += d;
        if (wheelAcc <= -1) { goPage(page + 1); wheelAcc = 0; }
        if (wheelAcc >= 1) { goPage(page - 1); wheelAcc = 0; }
    }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_ESCAPE) {
            if (!field.text.empty()) { field.text.clear(); filter(); }
            else close();
            return true;
        }
        if (vk == VK_RIGHT) { goPage(page + 1); return true; }
        if (vk == VK_LEFT) { goPage(page - 1); return true; }
        if (vk == VK_RETURN && !list.empty() && !field.text.empty()) {
            AppEntry e = *list[0];
            close();
            apps::Launch(e);
            return true;
        }
        if (field.onKey(vk)) filter();
        return false;
    }
    void onChar(wchar_t c) override { if (field.onChar(c)) filter(); }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.3) close();
    }
};

static AppsView* g_apps = nullptr;

void ToggleApps() {
    if (!g_apps) { g_apps = new AppsView(); g_apps->init(); }
    g_apps->toggle();
}

} // namespace q
