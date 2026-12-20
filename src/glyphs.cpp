// QuasarOS - small vector glyphs (own drawings in a symbol style).
#include "shell.h"
#include "gfx.h"

namespace q::glyph {

static ComPtr<ID2D1StrokeStyle> RoundStroke() {
    static ComPtr<ID2D1StrokeStyle> s;
    if (!s) {
        D2D1_STROKE_STYLE_PROPERTIES p = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                     D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        gfx.d2d->CreateStrokeStyle(p, nullptr, 0, &s);
    }
    return s;
}

void Logo(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    // A small planet core with a tilted orbit ring.
    auto* b = Brush(dc, c);
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(-28.0f, D2D1::Point2F(cx, cy)) * old);
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), size * 0.50f, size * 0.20f), b, size * 0.085f, RoundStroke().Get());
    dc->SetTransform(old);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), size * 0.24f, size * 0.24f), b);
}

void Search(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    auto* b = Brush(dc, c);
    float r = size * 0.30f;
    float ox = cx - size * 0.08f, oy = cy - size * 0.08f;
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(ox, oy), r, r), b, size * 0.11f);
    float d = r * 0.72f;
    dc->DrawLine(D2D1::Point2F(ox + d, oy + d), D2D1::Point2F(cx + size * 0.36f, cy + size * 0.36f), b, size * 0.13f,
                 RoundStroke().Get());
}

void ControlCenter(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    auto* b = Brush(dc, c);
    float w = size * 0.92f, h = size * 0.36f, sw = size * 0.085f;
    D2D1_ROUNDED_RECT top{D2D1::RectF(cx - w / 2, cy - h - size * 0.04f, cx + w / 2, cy - size * 0.04f), h / 2, h / 2};
    D2D1_ROUNDED_RECT bot{D2D1::RectF(cx - w / 2, cy + size * 0.04f, cx + w / 2, cy + h + size * 0.04f), h / 2, h / 2};
    dc->DrawRoundedRectangle(top, b, sw);
    dc->DrawRoundedRectangle(bot, b, sw);
    float kr = h * 0.30f;
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(top.rect.left + h / 2, (top.rect.top + top.rect.bottom) / 2), kr, kr), b);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bot.rect.right - h / 2, (bot.rect.top + bot.rect.bottom) / 2), kr, kr), b);
}

static ComPtr<ID2D1PathGeometry> Arc(float cx, float cy, float r, float a0, float a1) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx + r * std::cos(a0), cy + r * std::sin(a0)), D2D1_FIGURE_BEGIN_HOLLOW);
    s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * std::cos(a1), cy + r * std::sin(a1)), D2D1::SizeF(r, r), 0,
                               D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    s->EndFigure(D2D1_FIGURE_END_OPEN);
    s->Close();
    return p;
}

void Wifi(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, int bars) {
    float by = cy + size * 0.34f;
    const float a0 = -2.36f, a1 = -0.785f;
    for (int i = 0; i < 3; ++i) {
        float r = size * (0.26f + 0.22f * i);
        D2D1_COLOR_F cc = c;
        if (i >= bars) cc.a *= 0.3f;
        auto arc = Arc(cx, by, r, a0, a1);
        dc->DrawGeometry(arc.Get(), Brush(dc, cc), size * 0.11f, RoundStroke().Get());
    }
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, by - size * 0.02f), size * 0.07f, size * 0.07f), Brush(dc, c));
}

void Battery(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float level, bool charging, bool lowPower) {
    float w = size * 1.25f, h = size * 0.58f;
    D2D1_ROUNDED_RECT body{D2D1::RectF(cx - w / 2, cy - h / 2, cx + w / 2 - size * 0.1f, cy + h / 2), h * 0.3f, h * 0.3f};
    D2D1_COLOR_F oc = c; oc.a *= 0.5f;
    dc->DrawRoundedRectangle(body, Brush(dc, oc), size * 0.07f);
    float inset = size * 0.1f;
    float fw = (body.rect.right - body.rect.left - 2 * inset) * std::clamp(level, 0.0f, 1.0f);
    D2D1_ROUNDED_RECT fill{D2D1::RectF(body.rect.left + inset, body.rect.top + inset, body.rect.left + inset + fw,
                                       body.rect.bottom - inset), h * 0.15f, h * 0.15f};
    // Low power mode: yellow like on a Mac; low and not charging: red.
    D2D1_COLOR_F fc = lowPower ? Hex(0xFFD60A, c.a) : level < 0.2f && !charging ? Hex(0xFF3B30, c.a) : c;
    dc->FillRoundedRectangle(fill, Brush(dc, fc));
    dc->FillRectangle(D2D1::RectF(body.rect.right + size * 0.04f, cy - h * 0.18f, body.rect.right + size * 0.11f, cy + h * 0.18f),
                      Brush(dc, oc));
    if (charging) {
        // A bolt in the middle, in the colour that stands out against the fill.
        float l = 0.2126f * fc.r + 0.7152f * fc.g + 0.0722f * fc.b;
        D2D1_COLOR_F bc = l > 0.55f ? Rgba(0, 0, 0, 0.75f * c.a) : Rgba(1, 1, 1, 0.95f * c.a);
        float bx = (body.rect.left + body.rect.right) / 2, bh = h * 0.78f;
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        s->BeginFigure(D2D1::Point2F(bx + bh * 0.10f, cy - bh / 2), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(D2D1::Point2F(bx - bh * 0.26f, cy + bh * 0.06f));
        s->AddLine(D2D1::Point2F(bx - bh * 0.01f, cy + bh * 0.06f));
        s->AddLine(D2D1::Point2F(bx - bh * 0.10f, cy + bh / 2));
        s->AddLine(D2D1::Point2F(bx + bh * 0.26f, cy - bh * 0.06f));
        s->AddLine(D2D1::Point2F(bx + bh * 0.01f, cy - bh * 0.06f));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        dc->FillGeometry(p.Get(), Brush(dc, bc));
    }
}

void Speaker(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float level) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    float x0 = cx - size * 0.45f;
    s->BeginFigure(D2D1::Point2F(x0, cy - size * 0.13f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(x0 + size * 0.17f, cy - size * 0.13f));
    s->AddLine(D2D1::Point2F(x0 + size * 0.40f, cy - size * 0.34f));
    s->AddLine(D2D1::Point2F(x0 + size * 0.40f, cy + size * 0.34f));
    s->AddLine(D2D1::Point2F(x0 + size * 0.17f, cy + size * 0.13f));
    s->AddLine(D2D1::Point2F(x0, cy + size * 0.13f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
    for (int i = 0; i < 3; ++i) {
        D2D1_COLOR_F cc = c;
        if (level < (i + 1) / 3.5f) cc.a *= 0.25f;
        auto arc = Arc(x0 + size * 0.40f, cy, size * (0.18f + 0.16f * i), -0.75f, 0.75f);
        dc->DrawGeometry(arc.Get(), Brush(dc, cc), size * 0.09f, RoundStroke().Get());
    }
}

void Sun(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    auto* b = Brush(dc, c);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), size * 0.2f, size * 0.2f), b);
    for (int i = 0; i < 8; ++i) {
        float a = i * 0.785398f;
        dc->DrawLine(D2D1::Point2F(cx + std::cos(a) * size * 0.32f, cy + std::sin(a) * size * 0.32f),
                     D2D1::Point2F(cx + std::cos(a) * size * 0.45f, cy + std::sin(a) * size * 0.45f), b, size * 0.09f,
                     RoundStroke().Get());
    }
}

void Moon(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    ComPtr<ID2D1EllipseGeometry> a, b;
    gfx.d2d->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), size * 0.38f, size * 0.38f), &a);
    gfx.d2d->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx + size * 0.2f, cy - size * 0.16f), size * 0.32f, size * 0.32f), &b);
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    a->CombineWithGeometry(b.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, s.Get());
    s->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
}

void AppsGrid(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
    float w = r.right - r.left;
    float body = w * 0.86f;
    float ox = r.left + (w - body) / 2, oy = r.top + (w - body) / 2;
    D2D1_RECT_F br = RectF(ox, oy, body, body);
    float rad = body * 0.225f;
    FillSquircle(dc, RectF(ox, oy + body * 0.025f, body, body), rad, Rgba(0, 0, 0, 0.18f));
    FillSquircle(dc, br, rad, g.dark ? Hex(0x3A3A3C) : Hex(0xF5F5F7));
    StrokeSquircle(dc, br, rad, g.dark ? Rgba(1, 1, 1, 0.1f) : Rgba(0, 0, 0, 0.08f), std::max(1.0f, S(0.75f)));
    const uint32_t cols[9] = {0xFF453A, 0xFF9F0A, 0xFFD60A, 0x30D158, 0x64D2FF, 0x0A84FF, 0x5E5CE6, 0xBF5AF2, 0xFF375F};
    float cell = body * 0.2f, gap = body * 0.07f;
    float gx = ox + (body - 3 * cell - 2 * gap) / 2, gy = oy + (body - 3 * cell - 2 * gap) / 2;
    for (int i = 0; i < 9; ++i) {
        float x = gx + (i % 3) * (cell + gap), y = gy + (i / 3) * (cell + gap);
        D2D1_ROUNDED_RECT rr{RectF(x, y, cell, cell), cell * 0.28f, cell * 0.28f};
        dc->FillRoundedRectangle(rr, Brush(dc, Hex(cols[i])));
    }
}

void Play(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx - size * 0.28f, cy - size * 0.38f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(cx + size * 0.4f, cy));
    s->AddLine(D2D1::Point2F(cx - size * 0.28f, cy + size * 0.38f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
}

void Pause(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    auto* b = Brush(dc, c);
    D2D1_ROUNDED_RECT l{D2D1::RectF(cx - size * 0.3f, cy - size * 0.36f, cx - size * 0.08f, cy + size * 0.36f), size * 0.05f, size * 0.05f};
    D2D1_ROUNDED_RECT r{D2D1::RectF(cx + size * 0.08f, cy - size * 0.36f, cx + size * 0.3f, cy + size * 0.36f), size * 0.05f, size * 0.05f};
    dc->FillRoundedRectangle(l, b);
    dc->FillRoundedRectangle(r, b);
}

void Next(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, bool back) {
    float s = back ? -1.0f : 1.0f;
    for (int i = 0; i < 2; ++i) {
        float ox = cx + s * (i == 0 ? -size * 0.22f : size * 0.18f);
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> sk;
        p->Open(&sk);
        sk->BeginFigure(D2D1::Point2F(ox - s * size * 0.2f, cy - size * 0.28f), D2D1_FIGURE_BEGIN_FILLED);
        sk->AddLine(D2D1::Point2F(ox + s * size * 0.2f, cy));
        sk->AddLine(D2D1::Point2F(ox - s * size * 0.2f, cy + size * 0.28f));
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();
        dc->FillGeometry(p.Get(), Brush(dc, c));
    }
}

} // namespace q::glyph
