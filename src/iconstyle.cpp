// QuasarOS - icon and widget styles (see iconstyle.h). Windows apps only ship one picture per
// icon, so Dark, Clear and Tinted are computed from it: a plate in the style's colour and the
// picture on it (Clear: a white glyph whose strength follows the picture's brightness; Tinted: the
// same in the chosen hue).
#include "iconstyle.h"
#include "shell.h"
#include "glass.h"
#include <d2d1effects.h>
#include <d2d1effects_2.h>
#pragma comment(lib, "dxguid.lib")

namespace q {
namespace macdesk { void Refresh(); }

namespace style {

namespace {
int g_kind = -1;
float g_hue = 200, g_strength = 0.8f;
bool g_auto = false;

void Load() {
    if (g_kind >= 0) return;
    g_kind = std::clamp(SettingI(L"iconStyle", 0), 0, 3);
    g_hue = (float)std::clamp(SettingI(L"iconHue", 200), 0, 360);
    g_strength = std::clamp(SettingI(L"iconTint", 80), 0, 100) / 100.0f;
    g_auto = SettingI(L"appearanceAuto", 0) != 0;
}

D2D1_COLOR_F Hsv(float h, float s, float v, float a) {
    h = std::fmod(std::fmod(h, 360.0f) + 360.0f, 360.0f) / 60.0f;
    int i = (int)h;
    float f = h - i, p = v * (1 - s), q2 = v * (1 - s * f), t = v * (1 - s * (1 - f));
    float r, g2, b;
    switch (i) {
    case 0: r = v; g2 = t; b = p; break;
    case 1: r = q2; g2 = v; b = p; break;
    case 2: r = p; g2 = v; b = t; break;
    case 3: r = p; g2 = q2; b = v; break;
    case 4: r = t; g2 = p; b = v; break;
    default: r = v; g2 = p; b = q2; break;
    }
    return D2D1::ColorF(r, g2, b, a);
}

void InvalidateAll() {
    for (Layer* l : shell.layers) l->invalidate();
    macdesk::Refresh();
}
} // namespace

int Kind_() { Load(); return g_kind; }
float Hue() { Load(); return g_hue; }
float Strength() { Load(); return g_strength; }
void Reload() { g_kind = -1; Load(); InvalidateAll(); }
D2D1_COLOR_F HueColor(float sat, float val, float alpha) { Load(); return Hsv(g_hue, sat, val, alpha); }
D2D1_COLOR_F HsvColor(float hue, float sat, float val, float alpha) { return Hsv(hue, sat, val, alpha); }

void DrawIcon(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& r, float opacity, int kind) {
    Load();
    if (kind < 0) kind = g_kind;
    D2D1_SIZE_F bs = bmp->GetSize();
    if (bs.width <= 0 || bs.height <= 0) return;
    float w = r.right - r.left, h = r.bottom - r.top;
    if (kind == kDefault) {
        float k = std::min(w / bs.width, h / bs.height);
        float iw = bs.width * k, ih = bs.height * k;
        D2D1_RECT_F ir = D2D1::RectF(r.left + (w - iw) / 2, r.top + (h - ih) / 2, r.left + (w + iw) / 2, r.top + (h + ih) / 2);
        dc->DrawBitmap(bmp, &ir, opacity, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        return;
    }
    // the plate (iOS icons are plates; Windows icons are mostly glyphs on transparency)
    float s = std::min(w, h), rad = s * 0.225f;
    D2D1_RECT_F pr = D2D1::RectF(r.left + (w - s) / 2, r.top + (h - s) / 2, r.left + (w + s) / 2, r.top + (h + s) / 2);
    float st = g_strength;
    if (kind == kDark) {
        FillSquircle(dc, pr, rad, Rgba(0.13f, 0.13f, 0.14f, 0.96f * opacity));
    } else if (kind == kClear) {
        FillSquircle(dc, pr, rad, Rgba(1, 1, 1, (g.dark ? 0.12f : 0.22f) * opacity));
    } else {
        FillSquircle(dc, pr, rad, Hsv(g_hue, 0.55f + 0.35f * st, 0.22f + 0.18f * st, 0.92f * opacity));
    }
    StrokeSquircle(dc, pr, rad, Rgba(1, 1, 1, (kind == kClear ? 0.55f : 0.16f) * opacity), std::max(1.0f, s * 0.012f));
    // the glyph
    float gs = s * 0.70f;
    float k = std::min(gs / bs.width, gs / bs.height);
    float gx = pr.left + (s - bs.width * k) / 2, gy = pr.top + (s - bs.height * k) / 2;
    if (kind == kDark) {
        D2D1_RECT_F ir = D2D1::RectF(gx, gy, gx + bs.width * k, gy + bs.height * k);
        dc->DrawBitmap(bmp, &ir, 0.94f * opacity, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        return;
    }
    const float lr = 0.2126f, lg = 0.7152f, lb = 0.0722f;
    D2D1_COLOR_F c = kind == kClear ? D2D1::ColorF(1, 1, 1, 1) : Hsv(g_hue, 0.35f + 0.45f * st, 1.0f, 1);
    // colour: the glyph colour, a little brighter where the picture is bright
    float base = kind == kClear ? 1.0f : 0.55f, gain = kind == kClear ? 0.0f : 0.45f;
    D2D1_MATRIX_5X4_F m = D2D1::Matrix5x4F(
        lr * gain * c.r, lr * gain * c.g, lr * gain * c.b, lr * 0.65f,
        lg * gain * c.r, lg * gain * c.g, lg * gain * c.b, lg * 0.65f,
        lb * gain * c.r, lb * gain * c.g, lb * gain * c.b, lb * 0.65f,
        0, 0, 0, 0,
        base * c.r, base * c.g, base * c.b, 0.35f);
    ComPtr<ID2D1Effect> cm, mask;
    if (FAILED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &cm)) || FAILED(dc->CreateEffect(CLSID_D2D1AlphaMask, &mask))) return;
    cm->SetInput(0, bmp);
    cm->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
    cm->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
    // the picture's own alpha keeps the shape (the matrix alone cannot multiply)
    mask->SetInputEffect(0, cm.Get());
    mask->SetInput(1, bmp);
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(gx, gy) * old);
    if (opacity < 0.999f) {
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), nullptr);
        dc->DrawImage(mask.Get(), D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        dc->PopLayer();
    } else {
        dc->DrawImage(mask.Get(), D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }
    dc->SetTransform(old);
}

void AutoTick() {
    Load();
    if (!g_auto) return;
    static double last = 0;
    if (NowSeconds() - last < 30) return;
    last = NowSeconds();
    SYSTEMTIME st;
    GetLocalTime(&st);
    bool dark = st.wHour >= 19 || st.wHour < 7;
    if (dark != g.dark) {
        SetSystemDarkMode(dark);
        g.dark = dark;
        ClearIconCache();
        InvalidateAll();
    }
}

// ---- the panel ----
namespace {

// The four style names (own table: "Clear" here is glass, not the weather's clear sky).
std::wstring StyleName(int i) {
    static const wchar_t* n[4][6] = {
        {L"Standard", L"Default", L"Стандартный", L"默认", L"डिफ़ॉल्ट", L"افتراضي"},
        {L"Dunkel", L"Dark", L"Тёмный", L"深色", L"डार्क", L"داكن"},
        {L"Klar", L"Clear", L"Прозрачный", L"透明", L"क्लियर", L"شفاف"},
        {L"Getönt", L"Tinted", L"Тонированный", L"着色", L"टिंटेड", L"ملوّن"}};
    switch (g.lang) {
    case Lang::de: return n[i][0];
    case Lang::ru: return n[i][2];
    case Lang::zh: return n[i][3];
    case Lang::hi: return n[i][4];
    case Lang::ar: return n[i][5];
    default: return n[i][1];
    }
}

class Customize : public Layer {
public:
    bool open = false;
    Spring appear;
    float m = 0;
    D2D1_RECT_F tiles[4]{}, hueBar{}, tintBar{}, seg[3]{}, done{};
    int drag = 0;   // 1 hue, 2 strength, 3 opacity (widget)
    bool haveSample = false;
    // one widget instead of everything: own style, colour and opacity
    bool forWidget = false;
    int wKind = -1;
    float wHue = 210, wStrength = 0.8f, wOpacity = 1.0f;
    std::function<void(int, float, float, float)> wApply;
    D2D1_RECT_F resetRect{};
    int kindNow() const { return forWidget ? wKind : g_kind; }
    float hueNow() const { return forWidget ? wHue : g_hue; }
    float strengthNow() const { return forWidget ? wStrength : g_strength; }
    void applyWidget() { if (wApply) wApply(wKind, wHue, wStrength, wOpacity); }
    double openedAt = 0;

    void init() {
        create(L"QuasarOS Customize", true);
        appear.stiffness = 440; appear.damping = 32;
        shell.add(this);
    }
    void layout() {
        m = S(glassParams.shadowRadius) + S(10);
        float W = S(360), pad = S(22), y0 = m + S(52);
        float tw = (W - 2 * pad - 3 * S(14)) / 4;
        for (int i = 0; i < 4; ++i) tiles[i] = D2D1::RectF(m + pad + i * (tw + S(14)), y0, m + pad + i * (tw + S(14)) + tw, y0 + tw);
        float y = y0 + tw + S(40);
        hueBar = D2D1::RectF(m + pad, y, m + W - pad, y + S(26));
        y += S(44);
        tintBar = D2D1::RectF(m + pad, y, m + W - pad, y + S(26));
        y += S(50);
        float sw = (W - 2 * pad) / 3;
        for (int i = 0; i < 3; ++i) seg[i] = D2D1::RectF(m + pad + i * sw, y, m + pad + (i + 1) * sw, y + S(32));
        y += S(48);
        done = D2D1::RectF(m + W - pad - S(84), m + S(14), m + W - pad, m + S(40));
        int Wi = (int)std::ceil(W + 2 * m), Hi = (int)std::ceil(y - m + 2 * m);
        RECT mon = g.monitor;
        setBounds((mon.left + mon.right) / 2 - Wi / 2, mon.bottom - Si(110) - Hi + (int)m, Wi, Hi);
    }
    void toggle() {
        if (open) { close(); return; }
        openNow();
    }
    void openNow() {
        layout();
        open = true;
        haveSample = false;
        openedAt = NowSeconds();
        appear.snap(0);
        appear.target = 1;
        show(true, true);
    }
    void close() { if (open) { open = false; appear.target = 0; invalidate(); } }
    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) show(false);
    }
    // keeps drawing until the sample icon has loaded (it loads in the background)
    bool animating() const override { return !appear.settled() || (open && !haveSample && NowSeconds() - openedAt < 5); }
    float appearScale() const override { return 0.94f + 0.06f * std::clamp(appear.x, 0.0f, 1.0f); }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F((float)w / 2, (float)h); }
    bool adaptiveInk() const override { return false; }   // the panel shows and sets the theme itself
    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = D2D1::RectF(m, m, (float)w - m, (float)h - m);
        s.radius = S(30);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.35f;
        out.push_back(s);
    }
    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        Load();
        D2D1_COLOR_F fg = g.dark ? Rgba(1, 1, 1, 0.95f * a) : Rgba(0, 0, 0, 0.86f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.6f * a) : Rgba(0, 0, 0, 0.5f * a);
        DrawText(dc, forWidget ? T(L"Widget anpassen", L"Widget Style") : T(L"Anpassen", L"Customize"), Font(S(17), Weight::Bold), D2D1::RectF(m + S(22), m + S(12), (float)w - m, m + S(42)), fg);
        resetRect = D2D1::RectF();
        if (forWidget) {
            // back to the look of all widgets
            auto* rf = Font(S(11.5f), Weight::Semibold, true);
            std::wstring rt = T(L"Wie überall", L"Use Default");
            float rw = MeasureText(rt, rf).width + S(20);
            resetRect = D2D1::RectF(done.left - S(10) - rw, done.top, done.left - S(10), done.bottom);
            dc->FillRoundedRectangle(D2D1::RoundedRect(resetRect, S(13), S(13)), Brush(dc, wKind < 0 ? Accent(0.25f * a) : (g.dark ? Rgba(1, 1, 1, 0.14f * a) : Rgba(0, 0, 0, 0.07f * a))));
            DrawText(dc, rt, rf, resetRect, fg);
        }
        dc->FillRoundedRectangle(D2D1::RoundedRect(done, S(13), S(13)), Brush(dc, Accent(a)));
        DrawText(dc, T(L"Fertig", L"Done"), Font(S(12.5f), Weight::Semibold, true), done, Rgba(1, 1, 1, a));

        ID2D1Bitmap* sample = IconFor(dc, g.exeDir + L"\\QuasarFiles.exe", 128);
        if (!sample) sample = IconFor(dc, L"C:\\Windows\\explorer.exe", 128);
        haveSample = sample != nullptr;
        int kn = kindNow();
        float hn = hueNow(), sn0 = strengthNow();
        for (int i = 0; i < 4; ++i) {
            D2D1_RECT_F t = tiles[i];
            if (forWidget) {
                // a small widget card in that style
                float rr = (t.right - t.left) * 0.24f;
                D2D1_COLOR_F bg = i == kDark ? Rgba(0.11f, 0.11f, 0.12f, 0.92f * a) : i == kClear ? Rgba(1, 1, 1, 0.16f * a)
                                : i == kTinted ? Hsv(hn, 0.55f + 0.35f * sn0, 0.30f + 0.15f * sn0, 0.92f * a) : (g.dark ? Rgba(0.11f, 0.11f, 0.12f, 0.92f * a) : Rgba(1, 1, 1, 0.95f * a));
                dc->FillRoundedRectangle(D2D1::RoundedRect(t, rr, rr), Brush(dc, bg));
                dc->DrawRoundedRectangle(D2D1::RoundedRect(t, rr, rr), Brush(dc, Rgba(1, 1, 1, (i == kClear ? 0.5f : 0.15f) * a)), S(1));
                bool white = i != kDefault || g.dark;
                D2D1_COLOR_F tc = white ? Rgba(1, 1, 1, a) : Rgba(0, 0, 0, 0.85f * a);
                DrawText(dc, L"12:30", Font(S(15), Weight::Semibold, true), D2D1::RectF(t.left, t.top + (t.bottom - t.top) * 0.22f, t.right, t.top + (t.bottom - t.top) * 0.58f), tc);
                D2D1_COLOR_F ac = i == kTinted ? Hsv(hn, 0.45f, 1.0f, a) : i == kClear ? Rgba(1, 1, 1, 0.9f * a) : Hex(0xFF3B30);
                dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(t.left + S(12), t.bottom - S(18), t.right - S(12), t.bottom - S(13)), S(2.5f), S(2.5f)), Brush(dc, ac));
            } else if (sample) {
                DrawIcon(dc, sample, t, a, i);
            }
            if (kn == i) {
                D2D1_RECT_F o = D2D1::RectF(t.left - S(4), t.top - S(4), t.right + S(4), t.bottom + S(4));
                StrokeSquircle(dc, o, (t.right - t.left) * 0.26f, Accent(a), S(2.5f));
            }
            D2D1_RECT_F lr = D2D1::RectF(t.left - S(8), t.bottom + S(8), t.right + S(8), t.bottom + S(26));
            if (kn == i) dc->FillRoundedRectangle(D2D1::RoundedRect(lr, S(9), S(9)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.16f * a) : Rgba(0, 0, 0, 0.08f * a)));
            DrawText(dc, StyleName(i), Font(S(12), kn == i ? Weight::Semibold : Weight::Regular, true), lr, fg);
        }
        bool tintOn = kn == kTinted;
        float g_hue = hn, g_strength = sn0;   // the values shown (global or the widget's)
        // hue: rainbow
        {
            D2D1_GRADIENT_STOP st[7];
            for (int i = 0; i < 7; ++i) st[i] = {i / 6.0f, Hsv(i * 60.0f, 0.85f, 1.0f, (tintOn ? 1.0f : 0.35f) * a)};
            ComPtr<ID2D1GradientStopCollection> gs;
            dc->CreateGradientStopCollection(st, 7, &gs);
            ComPtr<ID2D1LinearGradientBrush> b;
            if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(hueBar.left, 0), D2D1::Point2F(hueBar.right, 0)), gs.Get(), &b);
            if (b) dc->FillRoundedRectangle(D2D1::RoundedRect(hueBar, S(13), S(13)), b.Get());
            knob(dc, hueBar, g_hue / 360.0f, Hsv(g_hue, 0.85f, 1.0f, a), a);
        }
        // strength: white to the hue
        {
            D2D1_GRADIENT_STOP st[2] = {{0, Rgba(1, 1, 1, (tintOn ? 1.0f : 0.35f) * a)}, {1, Hsv(g_hue, 0.85f, 1.0f, (tintOn ? 1.0f : 0.35f) * a)}};
            ComPtr<ID2D1GradientStopCollection> gs;
            dc->CreateGradientStopCollection(st, 2, &gs);
            ComPtr<ID2D1LinearGradientBrush> b;
            if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(tintBar.left, 0), D2D1::Point2F(tintBar.right, 0)), gs.Get(), &b);
            if (b) dc->FillRoundedRectangle(D2D1::RoundedRect(tintBar, S(13), S(13)), b.Get());
            knob(dc, tintBar, g_strength, Hsv(g_hue, 0.85f * g_strength, 1.0f, a), a);
        }
        if (!tintOn) DrawText(dc, T(L"Farbe und Stärke gelten für „Getönt“", L"Colour and strength apply to “Tinted”"), Font(S(10.5f), Weight::Regular, true),
                              D2D1::RectF(hueBar.left, tintBar.bottom + S(2), hueBar.right, tintBar.bottom + S(18)), sub);
        if (forWidget) {
            // opacity of the card: see-through to solid
            D2D1_RECT_F ob = D2D1::RectF(seg[0].left, seg[0].top + S(3), seg[2].right, seg[2].bottom - S(3));
            D2D1_GRADIENT_STOP st[2] = {{0, Rgba(1, 1, 1, 0.08f * a)}, {1, g.dark ? Rgba(0.2f, 0.2f, 0.22f, a) : Rgba(1, 1, 1, a)}};
            ComPtr<ID2D1GradientStopCollection> gs;
            dc->CreateGradientStopCollection(st, 2, &gs);
            ComPtr<ID2D1LinearGradientBrush> b;
            if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(ob.left, 0), D2D1::Point2F(ob.right, 0)), gs.Get(), &b);
            if (b) dc->FillRoundedRectangle(D2D1::RoundedRect(ob, S(13), S(13)), b.Get());
            dc->DrawRoundedRectangle(D2D1::RoundedRect(ob, S(13), S(13)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.2f * a) : Rgba(0, 0, 0, 0.12f * a)), S(1));
            knob(dc, ob, (wOpacity - 0.2f) / 0.8f, g.dark ? Rgba(0.35f, 0.35f, 0.38f, a) : Rgba(0.85f, 0.85f, 0.88f, a), a);
            DrawText(dc, T(L"Deckkraft", L"Opacity"), Font(S(10.5f), Weight::Regular, true), D2D1::RectF(ob.left, ob.bottom + S(2), ob.right, ob.bottom + S(18)), sub);
            return;
        }
        // light / dark / auto
        D2D1_RECT_F sr = D2D1::RectF(seg[0].left, seg[0].top, seg[2].right, seg[2].bottom);
        dc->FillRoundedRectangle(D2D1::RoundedRect(sr, S(16), S(16)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.08f * a) : Rgba(0, 0, 0, 0.05f * a)));
        int cur = g_auto ? 2 : g.dark ? 1 : 0;
        const wchar_t* sn[3][2] = {{L"Hell", L"Light"}, {L"Dunkel", L"Dark"}, {L"Auto", L"Auto"}};
        for (int i = 0; i < 3; ++i) {
            if (cur == i) dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(seg[i].left + S(3), seg[i].top + S(3), seg[i].right - S(3), seg[i].bottom - S(3)), S(13), S(13)),
                                                   Brush(dc, g.dark ? Rgba(1, 1, 1, 0.20f * a) : Rgba(1, 1, 1, 0.95f * a)));
            DrawText(dc, T(sn[i][0], sn[i][1]), Font(S(12.5f), cur == i ? Weight::Semibold : Weight::Regular, true), seg[i], fg);
        }
    }
    void knob(ID2D1DeviceContext* dc, const D2D1_RECT_F& bar, float frac, D2D1_COLOR_F c, float a) {
        float r = (bar.bottom - bar.top) / 2 + S(3);
        float x = bar.left + r - S(3) + (bar.right - bar.left - 2 * (r - S(3))) * std::clamp(frac, 0.0f, 1.0f), y = (bar.top + bar.bottom) / 2;
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), r, r), Brush(dc, Rgba(1, 1, 1, a)));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), r - S(4), r - S(4)), Brush(dc, c));
    }
    static bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
    void setSlider(int which, float mx) {
        D2D1_RECT_F b = which == 1 ? hueBar : which == 2 ? tintBar : D2D1::RectF(seg[0].left, seg[0].top, seg[2].right, seg[2].bottom);
        float f = std::clamp((mx - b.left) / (b.right - b.left), 0.0f, 1.0f);
        if (forWidget) {
            if (which == 1) wHue = f * 360;
            else if (which == 2) wStrength = f;
            else wOpacity = 0.2f + 0.8f * f;
            if (which != 3 && wKind != kTinted) wKind = kTinted;
            if (which == 3 && wKind < 0) wKind = g_kind;
            applyWidget();
            invalidate();
            return;
        }
        if (which == 1) { g_hue = f * 360; }
        else g_strength = f;
        if (g_kind != kTinted) { g_kind = kTinted; SetSettingI(L"iconStyle", kTinted); }
        InvalidateAll();
        invalidate();
    }
    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (In(done, mx, my)) { close(); return; }
        if (forWidget && In(resetRect, mx, my)) { wKind = -1; wOpacity = 1.0f; applyWidget(); invalidate(); return; }
        for (int i = 0; i < 4; ++i)
            if (In(D2D1::RectF(tiles[i].left - S(8), tiles[i].top - S(6), tiles[i].right + S(8), tiles[i].bottom + S(28)), mx, my)) {
                if (forWidget) { wKind = i; applyWidget(); invalidate(); return; }
                g_kind = i;
                SetSettingI(L"iconStyle", i);
                InvalidateAll();
                invalidate();
                return;
            }
        if (In(D2D1::RectF(hueBar.left - S(8), hueBar.top - S(6), hueBar.right + S(8), hueBar.bottom + S(6)), mx, my)) { drag = 1; SetCapture(hwnd); setSlider(1, mx); return; }
        if (In(D2D1::RectF(tintBar.left - S(8), tintBar.top - S(6), tintBar.right + S(8), tintBar.bottom + S(6)), mx, my)) { drag = 2; SetCapture(hwnd); setSlider(2, mx); return; }
        if (forWidget) {
            if (In(D2D1::RectF(seg[0].left - S(8), seg[0].top, seg[2].right + S(8), seg[2].bottom), mx, my)) { drag = 3; SetCapture(hwnd); setSlider(3, mx); }
            return;
        }
        for (int i = 0; i < 3; ++i)
            if (In(seg[i], mx, my)) {
                g_auto = i == 2;
                SetSettingI(L"appearanceAuto", g_auto ? 1 : 0);
                if (i < 2) {
                    bool d = i == 1;
                    if (d != g.dark) { SetSystemDarkMode(d); g.dark = d; ClearIconCache(); }
                } else {
                    AutoTick();
                }
                InvalidateAll();
                invalidate();
                return;
            }
    }
    void onMouseMove(float mx, float) override { if (drag) setSlider(drag, mx); }
    void onMouseUp(float, float, int) override {
        if (!drag) return;
        drag = 0;
        ReleaseCapture();
        if (forWidget) return;
        SetSettingI(L"iconHue", (int)std::lround(g_hue));
        SetSettingI(L"iconTint", (int)std::lround(g_strength * 100));
    }
    bool onKey(UINT vk, bool down) override {
        if (down && (vk == VK_ESCAPE || vk == VK_RETURN)) close();
        return true;
    }
};
Customize* g_panel = nullptr;
} // namespace

void ShowCustomize() {
    if (!g_panel) { g_panel = new Customize(); g_panel->init(); }
    if (g_panel->open && g_panel->forWidget) { g_panel->forWidget = false; g_panel->invalidate(); return; }
    g_panel->forWidget = false;
    g_panel->toggle();
}

void ShowWidgetStyle(int kind, float hue, float strength, float opacity, std::function<void(int, float, float, float)> apply) {
    if (!g_panel) { g_panel = new Customize(); g_panel->init(); }
    g_panel->forWidget = true;
    g_panel->wKind = kind;
    g_panel->wHue = kind >= 0 ? hue : g_hue;
    g_panel->wStrength = kind >= 0 ? strength : g_strength;
    g_panel->wOpacity = opacity;
    g_panel->wApply = std::move(apply);
    if (!g_panel->open) g_panel->openNow();
    g_panel->invalidate();
}

void CustomizeOnGlobalClick(POINT p) {
    if (!g_panel || !g_panel->open) return;
    RECT r{g_panel->x, g_panel->y, g_panel->x + g_panel->w, g_panel->y + g_panel->h};
    if (!PtInRect(&r, p)) g_panel->close();
}

} // namespace style
} // namespace q
