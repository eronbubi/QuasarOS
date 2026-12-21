// QuasarOS - Dynamic Island: small glyphs, picture loading and notification icons.
#include "islandint.h"
#include "shell.h"
#include "qapps.h"

namespace q::isl {

static ComPtr<ID2D1StrokeStyle> Round() {
    static ComPtr<ID2D1StrokeStyle> s;
    if (!s) {
        auto p = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        gfx.d2d->CreateStrokeStyle(p, nullptr, 0, &s);
    }
    return s;
}

static ComPtr<ID2D1PathGeometry> ArcPath(float cx, float cy, float r, float a0, float a1) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx + r * std::cos(a0), cy + r * std::sin(a0)), D2D1_FIGURE_BEGIN_HOLLOW);
    float sweep = a1 - a0;
    s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * std::cos(a1), cy + r * std::sin(a1)), D2D1::SizeF(r, r), 0,
                               D2D1_SWEEP_DIRECTION_CLOCKWISE, sweep > 3.14159265f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    s->EndFigure(D2D1_FIGURE_END_OPEN);
    s->Close();
    return p;
}

void Ring(ID2D1DeviceContext* dc, float cx, float cy, float r, float width, float frac, const D2D1_COLOR_F& track, const D2D1_COLOR_F& c) {
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(dc, track), width);
    frac = std::clamp(frac, 0.0f, 1.0f);
    if (frac <= 0.001f) return;
    if (frac >= 0.999f) { dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(dc, c), width); return; }
    const float top = -1.5707963f;
    auto p = ArcPath(cx, cy, r, top, top + frac * 6.2831853f);
    dc->DrawGeometry(p.Get(), Brush(dc, c), width, Round().Get());
}

void GlyphHeadphones(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    float r = size * 0.38f;
    auto band = ArcPath(cx, cy + size * 0.06f, r, 3.14159265f, 6.2831853f);
    dc->DrawGeometry(band.Get(), Brush(dc, c), size * 0.10f, Round().Get());
    float cw = size * 0.20f, ch = size * 0.36f;
    for (int i = 0; i < 2; ++i) {
        float x = i == 0 ? cx - r - size * 0.02f : cx + r + size * 0.02f - cw;
        D2D1_RECT_F e = D2D1::RectF(x, cy + size * 0.04f, x + cw, cy + size * 0.04f + ch);
        dc->FillRoundedRectangle(D2D1::RoundedRect(e, cw * 0.45f, cw * 0.45f), Brush(dc, c));
    }
}

void GlyphMic(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    float w = size * 0.30f, h = size * 0.50f;
    D2D1_RECT_F caps = D2D1::RectF(cx - w / 2, cy - size * 0.42f, cx + w / 2, cy - size * 0.42f + h);
    dc->FillRoundedRectangle(D2D1::RoundedRect(caps, w / 2, w / 2), Brush(dc, c));
    auto cup = ArcPath(cx, cy - size * 0.08f, size * 0.27f, 0.0f, 3.14159265f);
    dc->DrawGeometry(cup.Get(), Brush(dc, c), size * 0.08f, Round().Get());
    dc->DrawLine(D2D1::Point2F(cx, cy + size * 0.19f), D2D1::Point2F(cx, cy + size * 0.38f), Brush(dc, c), size * 0.08f, Round().Get());
}

void GlyphCamera(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    D2D1_RECT_F b = D2D1::RectF(cx - size * 0.45f, cy - size * 0.26f, cx + size * 0.18f, cy + size * 0.26f);
    dc->FillRoundedRectangle(D2D1::RoundedRect(b, size * 0.08f, size * 0.08f), Brush(dc, c));
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx + size * 0.22f, cy - size * 0.06f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(cx + size * 0.46f, cy - size * 0.22f));
    s->AddLine(D2D1::Point2F(cx + size * 0.46f, cy + size * 0.22f));
    s->AddLine(D2D1::Point2F(cx + size * 0.22f, cy + size * 0.06f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
}

void GlyphTimer(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float frac) {
    float r = size * 0.40f;
    cy += size * 0.05f;
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(dc, c), size * 0.09f);
    dc->DrawLine(D2D1::Point2F(cx - size * 0.10f, cy - r - size * 0.12f), D2D1::Point2F(cx + size * 0.10f, cy - r - size * 0.12f),
                 Brush(dc, c), size * 0.09f, Round().Get());
    // Remaining part as a filled wedge, like the iOS timer symbol.
    frac = std::clamp(frac, 0.0f, 1.0f);
    float ri = r * 0.62f;
    if (frac > 0.01f) {
        if (frac > 0.99f) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), ri, ri), Brush(dc, c));
        else {
            ComPtr<ID2D1PathGeometry> p;
            gfx.d2d->CreatePathGeometry(&p);
            ComPtr<ID2D1GeometrySink> s;
            p->Open(&s);
            const float top = -1.5707963f;
            float a1 = top + frac * 6.2831853f;
            s->BeginFigure(D2D1::Point2F(cx, cy), D2D1_FIGURE_BEGIN_FILLED);
            s->AddLine(D2D1::Point2F(cx, cy - ri));
            s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + ri * std::cos(a1), cy + ri * std::sin(a1)), D2D1::SizeF(ri, ri), 0,
                                       D2D1_SWEEP_DIRECTION_CLOCKWISE, frac > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
            s->EndFigure(D2D1_FIGURE_END_CLOSED);
            s->Close();
            dc->FillGeometry(p.Get(), Brush(dc, c));
        }
    }
}

void GlyphCaps(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    // Outlined up arrow over a bar (⇪).
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    float t = cy - size * 0.42f, m = cy + size * 0.02f, b = cy + size * 0.20f;
    s->BeginFigure(D2D1::Point2F(cx, t), D2D1_FIGURE_BEGIN_HOLLOW);
    s->AddLine(D2D1::Point2F(cx + size * 0.38f, m));
    s->AddLine(D2D1::Point2F(cx + size * 0.17f, m));
    s->AddLine(D2D1::Point2F(cx + size * 0.17f, b));
    s->AddLine(D2D1::Point2F(cx - size * 0.17f, b));
    s->AddLine(D2D1::Point2F(cx - size * 0.17f, m));
    s->AddLine(D2D1::Point2F(cx - size * 0.38f, m));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->DrawGeometry(p.Get(), Brush(dc, c), size * 0.08f, Round().Get());
    dc->FillRectangle(D2D1::RectF(cx - size * 0.17f, cy + size * 0.30f, cx + size * 0.17f, cy + size * 0.40f), Brush(dc, c));
}

void GlyphCheck(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx - size * 0.40f, cy + size * 0.02f), D2D1_FIGURE_BEGIN_HOLLOW);
    s->AddLine(D2D1::Point2F(cx - size * 0.12f, cy + size * 0.30f));
    s->AddLine(D2D1::Point2F(cx + size * 0.42f, cy - size * 0.32f));
    s->EndFigure(D2D1_FIGURE_END_OPEN);
    s->Close();
    dc->DrawGeometry(p.Get(), Brush(dc, c), size * 0.15f, Round().Get());
}

void GlyphCross(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float width) {
    float k = size * 0.5f;
    dc->DrawLine(D2D1::Point2F(cx - k, cy - k), D2D1::Point2F(cx + k, cy + k), Brush(dc, c), width, Round().Get());
    dc->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), Brush(dc, c), width, Round().Get());
}

void GlyphBolt(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(D2D1::Point2F(cx + size * 0.10f, cy - size * 0.48f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(cx - size * 0.28f, cy + size * 0.06f));
    s->AddLine(D2D1::Point2F(cx - size * 0.02f, cy + size * 0.06f));
    s->AddLine(D2D1::Point2F(cx - size * 0.10f, cy + size * 0.48f));
    s->AddLine(D2D1::Point2F(cx + size * 0.28f, cy - size * 0.06f));
    s->AddLine(D2D1::Point2F(cx + size * 0.02f, cy - size * 0.06f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
}

void GlyphDocs(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    float w = size * 0.50f, h = size * 0.64f, r = size * 0.08f;
    D2D1_RECT_F back = D2D1::RectF(cx - w / 2 + size * 0.12f, cy - h / 2 - size * 0.08f, cx + w / 2 + size * 0.12f, cy + h / 2 - size * 0.08f);
    D2D1_RECT_F front = D2D1::RectF(cx - w / 2 - size * 0.10f, cy - h / 2 + size * 0.10f, cx + w / 2 - size * 0.10f, cy + h / 2 + size * 0.10f);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(back, r, r), Brush(dc, c), size * 0.08f);
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(front.left - size * 0.05f, front.top - size * 0.05f, front.right + size * 0.05f,
                                                           front.bottom + size * 0.05f), r, r), Brush(dc, Rgba(0, 0, 0, 1)));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(front, r, r), Brush(dc, c), size * 0.08f);
}

// ---- pictures ------------------------------------------------------------------------------
static ComPtr<ID2D1Bitmap> FromDecoder(ID2D1DeviceContext* dc, IWICBitmapDecoder* d, int maxPx) {
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(d->GetFrame(0, &fr))) return nullptr;
    UINT iw = 0, ih = 0;
    fr->GetSize(&iw, &ih);
    if (!iw || !ih) return nullptr;
    double sc = std::min(1.0, (double)maxPx / std::max(iw, ih));
    UINT w = std::max<UINT>(1, (UINT)(iw * sc)), h = std::max<UINT>(1, (UINT)(ih * sc));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(gfx.wic->CreateBitmapScaler(&scaler)) || FAILED(gfx.wic->CreateFormatConverter(&conv))) return nullptr;
    if (FAILED(scaler->Initialize(fr.Get(), w, h, WICBitmapInterpolationModeFant))) return nullptr;
    if (FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    ComPtr<ID2D1Bitmap> bmp;
    static_cast<ID2D1RenderTarget*>(dc)->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    return bmp;
}

ComPtr<ID2D1Bitmap> DecodePicture(ID2D1DeviceContext* dc, const uint8_t* data, size_t n, int maxPx) {
    ComPtr<IWICStream> s;
    ComPtr<IWICBitmapDecoder> d;
    if (FAILED(gfx.wic->CreateStream(&s)) || FAILED(s->InitializeFromMemory((BYTE*)data, (DWORD)n))) return nullptr;
    if (FAILED(gfx.wic->CreateDecoderFromStream(s.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &d))) return nullptr;
    return FromDecoder(dc, d.Get(), maxPx);
}

ID2D1Bitmap* LoadPicture(ID2D1DeviceContext* dc, const std::wstring& path, int maxPx) {
    static std::map<std::wstring, ComPtr<ID2D1Bitmap>> cache;
    std::wstring key = path + L"|" + std::to_wstring(maxPx);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    if (cache.size() > 64) cache.clear();
    ComPtr<IWICBitmapDecoder> d;
    ComPtr<ID2D1Bitmap> bmp;
    if (SUCCEEDED(gfx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &d)))
        bmp = FromDecoder(dc, d.Get(), maxPx);
    cache[key] = bmp;
    return bmp.Get();
}

static bool IsPictureFile(const std::wstring& p) {
    std::wstring l = ToLower(p);
    for (const wchar_t* e : {L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".webp"})
        if (l.size() > wcslen(e) && l.compare(l.size() - wcslen(e), wcslen(e), e) == 0) return true;
    return false;
}

void DrawNotifyIcon(ID2D1DeviceContext* dc, const std::wstring& icon, const D2D1_RECT_F& r, float alpha) {
    float sz = r.right - r.left;
    if (icon.rfind(L"quasaros:", 0) == 0 && qapps::Has(L"quasaros." + icon.substr(9))) { qapps::DrawIcon(dc, icon.substr(9), r, alpha); return; }   // the built-in apps
    if (!icon.empty() && IsPictureFile(icon)) {
        if (ID2D1Bitmap* b = LoadPicture(dc, icon, (int)sz * 2)) {
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, sz * 0.25f, sz * 0.25f), &clip);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), alpha), nullptr);
            dc->DrawBitmap(b, r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            dc->PopLayer();
            return;
        }
    }
    if (!icon.empty()) {
        if (ID2D1Bitmap* b = IconFor(dc, icon, (int)sz)) {
            dc->DrawBitmap(b, r, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            return;
        }
    }
    // Fallback: a neutral rounded square with a bell.
    FillSquircle(dc, r, sz * 0.24f, Rgba(0.35f, 0.35f, 0.38f, alpha));
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    auto* b = Brush(dc, Rgba(1, 1, 1, 0.92f * alpha));
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    float bw = sz * 0.22f;
    s->BeginFigure(D2D1::Point2F(cx - bw - sz * 0.06f, cy + sz * 0.14f), D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine(D2D1::Point2F(cx - bw, cy + sz * 0.02f));
    s->AddBezier(D2D1::BezierSegment(D2D1::Point2F(cx - bw, cy - sz * 0.26f), D2D1::Point2F(cx + bw, cy - sz * 0.26f), D2D1::Point2F(cx + bw, cy + sz * 0.02f)));
    s->AddLine(D2D1::Point2F(cx + bw + sz * 0.06f, cy + sz * 0.14f));
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    dc->FillGeometry(p.Get(), b);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + sz * 0.20f), sz * 0.06f, sz * 0.06f), b);
}

std::wstring Ago(double at) {
    double d = NowSeconds() - at;
    if (d < 60) return T(L"jetzt", L"now");
    wchar_t b[48];
    if (d < 3600) swprintf_s(b, T(L"vor %d Min.", L"%dm ago"), (int)(d / 60));
    else if (d < 86400) swprintf_s(b, T(L"vor %d Std.", L"%dh ago"), (int)(d / 3600));
    else swprintf_s(b, T(L"vor %d T.", L"%dd ago"), (int)(d / 86400));
    return b;
}

} // namespace q::isl
