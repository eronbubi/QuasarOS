// QuasarOS - Markup (3.1): draw on a screenshot or a picture, like the screenshot thumbnail on a Mac.
// Pen, highlighter, arrow, box, ellipse, text, pixelate (for private parts) and crop; undo and redo;
// copy the result or save it. Shapes are kept in picture pixels; the picture itself is only changed
// when saving: a fresh QuasarOS screenshot is saved into its own file, any other picture gets a copy
// next to it ("<name> (markiert).png"), so nothing the user had is overwritten.
#include "appwin.h"
#include "markup.h"
#include "textfield.h"
#include "shell.h"
#include "island.h"
#include "livetext.h"
#include "apps.h"
#include <shlobj.h>
#include <wincodec.h>
#include <sstream>

namespace q::markup {

enum Tool { tPen, tMarker, tArrow, tRect, tEllipse, tText, tPixel, tCrop, kTools };

struct Shape {
    Tool tool = tPen;
    D2D1_COLOR_F color{};
    float width = 4;                       // picture pixels
    std::vector<D2D1_POINT_2F> pts;        // picture pixels
    std::wstring text;
    float fontPx = 28;
    D2D1_RECT_F area{};                    // pixelate and crop
    int block = 12, bw = 0, bh = 0;        // pixelate: block size and blocks across/down
    std::vector<D2D1_COLOR_F> blocks;
};

static const uint32_t kColors[] = {0xFF3B30, 0xFF9500, 0xFFCC00, 0x34C759, 0x0A84FF, 0x1C1C1E, 0xFFFFFF};
static const int kColorCount = 7;

static std::wstring Ext(const std::wstring& p) {
    size_t d = p.find_last_of(L'.'), s = p.find_last_of(L"\\/");
    if (d == std::wstring::npos || (s != std::wstring::npos && d < s)) return L"";
    return ToLower(p.substr(d));
}

bool CanOpen(const std::wstring& path) {
    static const wchar_t* ok[] = {L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tif", L".tiff", L".webp", L".heic", L".jfif"};
    std::wstring e = Ext(path);
    for (auto* x : ok) if (e == x) return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    return false;
}

// The whole picture as premultiplied BGRA, turned upright for camera pictures.
static bool LoadPixels(const std::wstring& path, std::vector<uint8_t>& px, UINT& W, UINT& H) {
    if (!gfx.wic) return false;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(gfx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr))) return false;
    fr->GetSize(&W, &H);
    if (!W || !H || W > 16384 || H > 16384 || (uint64_t)W * H > 64'000'000) return false;
    ComPtr<IWICBitmapSource> src = fr;
    USHORT orient = 1;
    ComPtr<IWICMetadataQueryReader> md;
    if (SUCCEEDED(fr->GetMetadataQueryReader(&md))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(md->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) orient = v.uiVal;
        PropVariantClear(&v);
    }
    WICBitmapTransformOptions opt = orient == 3 ? WICBitmapTransformRotate180 : orient == 6 ? WICBitmapTransformRotate90 : orient == 8 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0;
    ComPtr<IWICBitmapFlipRotator> rot;
    if (opt != WICBitmapTransformRotate0 && SUCCEEDED(gfx.wic->CreateBitmapFlipRotator(&rot)) && SUCCEEDED(rot->Initialize(src.Get(), opt))) {
        src = rot;
        if (opt != WICBitmapTransformRotate180) std::swap(W, H);
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(gfx.wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    px.resize((size_t)W * H * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, W * 4, (UINT)px.size(), px.data()));
}

static D2D1_RECT_F Norm(D2D1_POINT_2F a, D2D1_POINT_2F b) {
    return D2D1::RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
}

static ID2D1StrokeStyle* RoundStroke() {
    static ComPtr<ID2D1StrokeStyle> s;
    if (!s && gfx.d2d)
        gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &s);
    return s.Get();
}

static ComPtr<IDWriteTextFormat> TextFormat(float px) {
    ComPtr<IDWriteTextFormat> f;
    gfx.dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"", &f);
    if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return f;
}

// Pixelate: the average colour of every block of the original picture.
static void MakeBlocks(const std::vector<uint8_t>& px, UINT W, UINT H, Shape& s) {
    int x0 = std::clamp((int)floorf(s.area.left), 0, (int)W), x1 = std::clamp((int)ceilf(s.area.right), 0, (int)W);
    int y0 = std::clamp((int)floorf(s.area.top), 0, (int)H), y1 = std::clamp((int)ceilf(s.area.bottom), 0, (int)H);
    s.area = D2D1::RectF((float)x0, (float)y0, (float)x1, (float)y1);
    s.block = std::max(8, (int)lroundf(std::max(W, H) / 110.0f));
    s.bw = (x1 - x0 + s.block - 1) / s.block;
    s.bh = (y1 - y0 + s.block - 1) / s.block;
    s.blocks.assign((size_t)std::max(0, s.bw * s.bh), D2D1_COLOR_F{});
    for (int by = 0; by < s.bh; ++by)
        for (int bx = 0; bx < s.bw; ++bx) {
            double sum[4] = {0, 0, 0, 0};
            int n = 0;
            int ya = y0 + by * s.block, yb = std::min(y1, ya + s.block), xa = x0 + bx * s.block, xb = std::min(x1, xa + s.block);
            for (int y = ya; y < yb; ++y) {
                const uint8_t* p = px.data() + ((size_t)y * W + xa) * 4;
                for (int x = xa; x < xb; ++x, p += 4) { sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; sum[3] += p[3]; ++n; }
            }
            if (!n) continue;
            float a = (float)(sum[3] / n / 255.0);
            float k = a > 0.001f ? 1.0f / (a * 255.0f * n) : 0;
            s.blocks[(size_t)by * s.bw + bx] = D2D1::ColorF((float)(sum[2] * k), (float)(sum[1] * k), (float)(sum[0] * k), std::max(a, 1.0f));
        }
}

static void DrawShape(ID2D1RenderTarget* rt, const Shape& s) {
    ComPtr<ID2D1SolidColorBrush> br;
    D2D1_COLOR_F c = s.color;
    if (s.tool == tMarker) c.a = 0.38f;
    rt->CreateSolidColorBrush(c, &br);
    if (!br) return;
    ID2D1StrokeStyle* round = RoundStroke();
    switch (s.tool) {
    case tPen:
    case tMarker: {
        float w = s.tool == tMarker ? s.width * 3.2f : s.width;
        if (s.pts.size() == 1) { rt->FillEllipse(D2D1::Ellipse(s.pts[0], w / 2, w / 2), br.Get()); break; }
        if (s.pts.size() < 2) break;
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> k;
        if (FAILED(gfx.d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&k))) break;
        k->BeginFigure(s.pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
        for (size_t i = 1; i < s.pts.size(); ++i) k->AddLine(s.pts[i]);
        k->EndFigure(D2D1_FIGURE_END_OPEN);
        k->Close();
        rt->DrawGeometry(g.Get(), br.Get(), w, round);
        break;
    }
    case tArrow: {
        if (s.pts.size() < 2) break;
        D2D1_POINT_2F a = s.pts[0], b = s.pts.back();
        float dx = b.x - a.x, dy = b.y - a.y, len = sqrtf(dx * dx + dy * dy);
        if (len < 1) break;
        float ux = dx / len, uy = dy / len;
        float head = std::min(len * 0.6f, std::max(s.width * 4.2f, 14.0f)), half = head * 0.55f;
        D2D1_POINT_2F base = D2D1::Point2F(b.x - ux * head, b.y - uy * head);
        rt->DrawLine(a, D2D1::Point2F(b.x - ux * head * 0.7f, b.y - uy * head * 0.7f), br.Get(), s.width, round);
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> k;
        if (FAILED(gfx.d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&k))) break;
        k->BeginFigure(b, D2D1_FIGURE_BEGIN_FILLED);
        k->AddLine(D2D1::Point2F(base.x - uy * half, base.y + ux * half));
        k->AddLine(D2D1::Point2F(base.x + uy * half, base.y - ux * half));
        k->EndFigure(D2D1_FIGURE_END_CLOSED);
        k->Close();
        rt->FillGeometry(g.Get(), br.Get());
        rt->DrawGeometry(g.Get(), br.Get(), std::max(1.0f, s.width * 0.35f), round);
        break;
    }
    case tRect:
        if (s.pts.size() < 2) break;
        rt->DrawRoundedRectangle(D2D1::RoundedRect(Norm(s.pts[0], s.pts.back()), s.width, s.width), br.Get(), s.width, round);
        break;
    case tEllipse: {
        if (s.pts.size() < 2) break;
        D2D1_RECT_F r = Norm(s.pts[0], s.pts.back());
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2), (r.right - r.left) / 2, (r.bottom - r.top) / 2), br.Get(), s.width, round);
        break;
    }
    case tText: {
        if (s.pts.empty() || s.text.empty()) break;
        ComPtr<IDWriteTextFormat> f = TextFormat(s.fontPx);
        if (f) rt->DrawText(s.text.c_str(), (UINT32)s.text.size(), f.Get(), D2D1::RectF(s.pts[0].x, s.pts[0].y, s.pts[0].x + 100000, s.pts[0].y + 100000), br.Get());
        break;
    }
    case tPixel: {
        D2D1_ANTIALIAS_MODE am = rt->GetAntialiasMode();
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        for (int by = 0; by < s.bh; ++by)
            for (int bx = 0; bx < s.bw; ++bx) {
                br->SetColor(s.blocks[(size_t)by * s.bw + bx]);
                float x = s.area.left + bx * s.block, y = s.area.top + by * s.block;
                rt->FillRectangle(D2D1::RectF(x, y, std::min(s.area.right, x + s.block), std::min(s.area.bottom, y + s.block)), br.Get());
            }
        rt->SetAntialiasMode(am);
        break;
    }
    default: break;
    }
}

class MarkupWin : public AppWindow {
public:
    std::wstring path;
    bool fromShot = false;
    std::vector<uint8_t> px;
    UINT W = 0, H = 0;
    ComPtr<ID2D1Bitmap> bmp;
    std::vector<Shape> shapes, redo;
    Tool tool = tArrow;
    int color = 0, widthIx = 1;
    bool dragging = false, dirty = false, discard = false;
    int editing = -1;                  // index of the text being typed
    std::wstring status;
    int ocrGen = 0;          // Live Text: answers for an older picture are ignored
    bool ocrBusy = false;
    // layout of the last frame
    D2D1_RECT_F view{}, toolRc[kTools]{}, undoRc{}, redoRc{}, doneRc{}, copyRc{}, dropRc{}, textRc{}, colorRc[kColorCount]{}, widthRc[3]{};
    float sc = 1;

    MarkupWin() {
        key = L"quasaros.markup";
        contentW = 980;
        contentH = 680;
    }
    std::wstring windowTitle() const override { return T(L"Markieren", L"Markup"); }

    bool load(const std::wstring& p, bool shot) {
        // the open picture is saved first: it may be the same file, which is then read with the marks
        if (isOpen() && dirty && !discard) saveOrKeep();
        std::vector<uint8_t> v;
        UINT w = 0, h = 0;
        if (!LoadPixels(p, v, w, h)) return false;
        path = p;
        fromShot = shot;
        ++ocrGen;
        ocrBusy = false;
        px = std::move(v);
        W = w;
        H = h;
        bmp.Reset();
        shapes.clear();
        redo.clear();
        editing = -1;
        dirty = discard = dragging = false;
        status.clear();
        // the window fits the picture (at most the screen; place() keeps it on it)
        float s1 = S(1);
        contentW = std::clamp(W / s1 + 48, 760.0f, 1600.0f);
        contentH = std::clamp(H / s1 + 52 + 56 + 40, 460.0f, 1100.0f);
        if (hwnd) place();
        return true;
    }

    float baseWidth() const { return std::max(2.0f, std::max(W, H) / 640.0f); }
    float strokeWidth() const { static const float k[3] = {1.0f, 2.0f, 3.6f}; return baseWidth() * k[widthIx]; }
    D2D1_COLOR_F colorF() const { return Hex(kColors[color]); }

    D2D1_POINT_2F toImage(float x, float y) const { return D2D1::Point2F((x - view.left) / sc, (y - view.top) / sc); }
    D2D1_POINT_2F clampImg(D2D1_POINT_2F p) const { return D2D1::Point2F(std::clamp(p.x, 0.0f, (float)W), std::clamp(p.y, 0.0f, (float)H)); }

    const Shape* cropShape() const {
        for (auto it = shapes.rbegin(); it != shapes.rend(); ++it) if (it->tool == tCrop) return &*it;
        return nullptr;
    }
    D2D1_RECT_F cropRect() const {
        const Shape* c = cropShape();
        return c ? c->area : D2D1::RectF(0, 0, (float)W, (float)H);
    }

    // ---- drawing ----
    bool toolbarControl(float x, float y) const override {
        for (auto& r : toolRc) if (PtIn(r, x, y)) return true;
        return PtIn(undoRc, x, y) || PtIn(redoRc, x, y) || PtIn(doneRc, x, y) || PtIn(copyRc, x, y) || PtIn(dropRc, x, y) || PtIn(textRc, x, y);
    }

    void drawToolIcon(ID2D1DeviceContext* dc, int t, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
        float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, k = S(7);
        auto* b = Brush(dc, c);
        ID2D1StrokeStyle* rs = RoundStroke();
        switch (t) {
        case tPen:
            dc->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), b, S(1.8f), rs);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - k, cy + k), S(1.6f), S(1.6f)), b);
            break;
        case tMarker: {
            D2D1_COLOR_F m = c;
            m.a *= 0.45f;
            dc->DrawLine(D2D1::Point2F(cx - k, cy + k * 0.6f), D2D1::Point2F(cx + k, cy - k * 0.6f), Brush(dc, m), S(6), rs);
            break;
        }
        case tArrow:
            dc->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), b, S(1.8f), rs);
            dc->DrawLine(D2D1::Point2F(cx + k, cy - k), D2D1::Point2F(cx + k - S(6), cy - k), b, S(1.8f), rs);
            dc->DrawLine(D2D1::Point2F(cx + k, cy - k), D2D1::Point2F(cx + k, cy - k + S(6)), b, S(1.8f), rs);
            break;
        case tRect:
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - k, cy - k * 0.75f, cx + k, cy + k * 0.75f), S(2), S(2)), b, S(1.6f));
            break;
        case tEllipse:
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), k, k * 0.75f), b, S(1.6f));
            break;
        case tText:
            DrawText(dc, L"A", Font(S(15), Weight::Bold, true), r, c, true);
            break;
        case tPixel:
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) {
                    D2D1_COLOR_F q = c;
                    q.a *= (i + j) % 2 ? 0.35f : 0.9f;
                    float s = S(4.4f);
                    dc->FillRectangle(D2D1::RectF(cx - 1.5f * s + i * s, cy - 1.5f * s + j * s, cx - 0.5f * s + i * s, cy - 0.5f * s + j * s), Brush(dc, q));
                }
            break;
        case tCrop:
            dc->DrawLine(D2D1::Point2F(cx - k + S(3), cy - k), D2D1::Point2F(cx - k + S(3), cy + k - S(3)), b, S(1.7f));
            dc->DrawLine(D2D1::Point2F(cx - k + S(3), cy + k - S(3)), D2D1::Point2F(cx + k, cy + k - S(3)), b, S(1.7f));
            dc->DrawLine(D2D1::Point2F(cx - k, cy - k + S(3)), D2D1::Point2F(cx + k - S(3), cy - k + S(3)), b, S(1.7f));
            dc->DrawLine(D2D1::Point2F(cx + k - S(3), cy - k + S(3)), D2D1::Point2F(cx + k - S(3), cy + k), b, S(1.7f));
            break;
        }
    }

    // A curved arrow over the top; undo points to the left, redo to the right.
    void drawUndoIcon(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, bool forward, bool enabled) {
        AppPal p = Pal();
        D2D1_COLOR_F c = p.text;
        if (!enabled) c.a *= 0.3f;
        float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 + S(2), rad = S(6.5f);
        float dir = forward ? 1.0f : -1.0f;
        D2D1_POINT_2F from = D2D1::Point2F(cx - dir * rad, cy), to = D2D1::Point2F(cx + dir * rad, cy);
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> k;
        if (FAILED(gfx.d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&k))) return;
        k->BeginFigure(from, D2D1_FIGURE_BEGIN_HOLLOW);
        k->AddArc(D2D1::ArcSegment(to, D2D1::SizeF(rad, rad), 0, forward ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        k->EndFigure(D2D1_FIGURE_END_OPEN);
        k->Close();
        auto* b = Brush(dc, c);
        dc->DrawGeometry(g.Get(), b, S(1.7f), RoundStroke());
        D2D1_POINT_2F tip = D2D1::Point2F(to.x, to.y + S(3.5f));
        dc->DrawLine(tip, D2D1::Point2F(to.x - S(3.5f), to.y - S(0.5f)), b, S(1.7f), RoundStroke());
        dc->DrawLine(tip, D2D1::Point2F(to.x + S(3.5f), to.y - S(0.5f)), b, S(1.7f), RoundStroke());
    }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2, bs = S(30), gap = S(3);
        float x = r.left + S(84);
        for (int t = 0; t < kTools; ++t) {
            toolRc[t] = D2D1::RectF(x, cy - bs / 2, x + bs, cy + bs / 2);
            bool on = tool == t;
            if (on) {
                D2D1_COLOR_F a = Accent();
                a.a = 0.18f;
                dc->FillRoundedRectangle(D2D1::RoundedRect(toolRc[t], S(7), S(7)), Brush(dc, a));
            } else if (hot(toolRc[t])) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(toolRc[t], S(7), S(7)), Brush(dc, p.hover));
            }
            drawToolIcon(dc, t, toolRc[t], on ? Accent() : p.text);
            x += bs + gap;
            if (t == tEllipse || t == tText) x += S(8);
        }
        // right side: Done, Copy, Discard, then undo and redo
        std::wstring tDone = T(L"Fertig", L"Done"), tCopy = T(L"Kopieren", L"Copy"), tDrop = T(L"Verwerfen", L"Discard");
        std::wstring tText = ocrBusy ? T(L"Erkenne …", L"Reading …") : T(L"Text kopieren", L"Copy Text");
        auto bw = [&](const std::wstring& s) { return MeasureText(s, Font(S(12.5f), Weight::Medium, true)).width + S(26); };
        float rx = r.right - S(14);
        doneRc = D2D1::RectF(rx - bw(tDone), cy - S(13), rx, cy + S(13));
        rx = doneRc.left - S(8);
        copyRc = D2D1::RectF(rx - bw(tCopy), cy - S(13), rx, cy + S(13));
        rx = copyRc.left - S(8);
        textRc = D2D1::RectF(rx - bw(tText), cy - S(13), rx, cy + S(13));   // Live Text
        rx = textRc.left - S(8);
        dropRc = D2D1::RectF(rx - bw(tDrop), cy - S(13), rx, cy + S(13));
        rx = dropRc.left - S(12);
        redoRc = D2D1::RectF(rx - bs, cy - bs / 2, rx, cy + bs / 2);
        undoRc = D2D1::RectF(redoRc.left - bs - gap, cy - bs / 2, redoRc.left - gap, cy + bs / 2);
        if (undoRc.left < x + S(8)) undoRc = redoRc = {};   // a very narrow window: keyboard only
        DrawPushButton(dc, doneRc, tDone, true, hot(doneRc));
        DrawPushButton(dc, copyRc, tCopy, false, hot(copyRc));
        DrawPushButton(dc, textRc, tText, false, hot(textRc) && !ocrBusy);
        DrawPushButton(dc, dropRc, tDrop, false, hot(dropRc), dirty);
        if (undoRc.right > undoRc.left) {
            drawUndoIcon(dc, undoRc, false, !shapes.empty());
            drawUndoIcon(dc, redoRc, true, !redo.empty());
        }
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        float barH = S(50);
        D2D1_RECT_F area = D2D1::RectF(b.left, b.top, b.right, b.bottom - barH);
        dc->FillRectangle(area, Brush(dc, g.dark ? Hex(0x161618) : Hex(0xE9E9EC)));
        if (!W || !H) return;
        if (!bmp) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            dc->CreateBitmap(D2D1::SizeU(W, H), px.data(), W * 4, bp, &bmp);
        }
        float m = S(20);
        float aw = area.right - area.left - 2 * m, ah = area.bottom - area.top - 2 * m;
        sc = std::min({aw / W, ah / H, S(1) * 2.0f});
        float vw = W * sc, vh = H * sc;
        view = D2D1::RectF(area.left + (area.right - area.left - vw) / 2, area.top + (area.bottom - area.top - vh) / 2, 0, 0);
        view.right = view.left + vw;
        view.bottom = view.top + vh;
        // a soft shadow under the picture
        for (int i = 6; i >= 1; --i) {
            float t = i / 6.0f, gr = S(10) * t;
            dc->FillRectangle(D2D1::RectF(view.left - gr, view.top - gr + S(3) * t, view.right + gr, view.bottom + gr + S(3) * t), Brush(dc, Rgba(0, 0, 0, 0.03f * (1 - t * 0.7f))));
        }
        dc->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (bmp) dc->DrawBitmap(bmp.Get(), view, 1.0f, sc < 1 ? D2D1_BITMAP_INTERPOLATION_MODE_LINEAR : D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        D2D1_MATRIX_3X2_F old;
        dc->GetTransform(&old);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(view.left, view.top) * old);
        dc->PushAxisAlignedClip(D2D1::RectF(0, 0, (float)W, (float)H), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        for (auto& s : shapes) DrawShape(dc, s);
        // the text being typed: its caret
        if (editing >= 0 && editing < (int)shapes.size()) {
            const Shape& s = shapes[editing];
            ComPtr<IDWriteTextFormat> f = TextFormat(s.fontPx);
            ComPtr<IDWriteTextLayout> lay;
            if (f) gfx.dw->CreateTextLayout(s.text.c_str(), (UINT32)s.text.size(), f.Get(), 100000, 100000, &lay);
            float cx = s.pts[0].x, cy = s.pts[0].y, lh = s.fontPx * 1.33f;
            if (lay && !s.text.empty()) {
                DWRITE_HIT_TEST_METRICS hm{};
                FLOAT hx = 0, hy = 0;
                lay->HitTestTextPosition((UINT32)s.text.size(), FALSE, &hx, &hy, &hm);
                cx += hx;
                cy += hy;
                lh = hm.height;
            }
            if (fmod(NowSeconds(), 1.0) < 0.6) dc->FillRectangle(D2D1::RectF(cx, cy, cx + std::max(1.5f, 1.5f / sc), cy + lh), Brush(dc, s.color));
            D2D1_COLOR_F a = Accent();
            a.a = 0.5f;
            float tw = 0;
            if (lay) { DWRITE_TEXT_METRICS tm{}; lay->GetMetrics(&tm); tw = tm.widthIncludingTrailingWhitespace; }
            dc->DrawRectangle(D2D1::RectF(s.pts[0].x - 4 / sc, s.pts[0].y - 3 / sc, s.pts[0].x + std::max(tw, s.fontPx) + 6 / sc, s.pts[0].y + std::max(lh, (cy - s.pts[0].y) + lh) + 3 / sc), Brush(dc, a), 1.0f / sc);
        }
        dc->PopAxisAlignedClip();
        dc->SetTransform(old);
        // crop: dim what falls away
        if (const Shape* c = cropShape()) {
            D2D1_RECT_F cr = D2D1::RectF(view.left + c->area.left * sc, view.top + c->area.top * sc, view.left + c->area.right * sc, view.top + c->area.bottom * sc);
            auto* veil = Brush(dc, Rgba(0, 0, 0, 0.55f));
            dc->FillRectangle(D2D1::RectF(view.left, view.top, view.right, cr.top), veil);
            dc->FillRectangle(D2D1::RectF(view.left, cr.bottom, view.right, view.bottom), veil);
            dc->FillRectangle(D2D1::RectF(view.left, cr.top, cr.left, cr.bottom), veil);
            dc->FillRectangle(D2D1::RectF(cr.right, cr.top, view.right, cr.bottom), veil);
            dc->DrawRectangle(cr, Brush(dc, Rgba(1, 1, 1, 0.95f)), S(1.5f));
        }
        dc->PopAxisAlignedClip();

        // bottom bar: colours, line widths, a hint or what happened
        D2D1_RECT_F bar = D2D1::RectF(b.left, b.bottom - barH, b.right, b.bottom);
        dc->DrawLine(D2D1::Point2F(bar.left, bar.top), D2D1::Point2F(bar.right, bar.top), Brush(dc, p.sep), 1.0f);
        float cy = (bar.top + bar.bottom) / 2, x = bar.left + S(18);
        for (int i = 0; i < kColorCount; ++i) {
            float rr = S(9);
            colorRc[i] = D2D1::RectF(x, cy - rr - S(3), x + 2 * rr + S(6), cy + rr + S(3));
            D2D1_POINT_2F c = D2D1::Point2F(x + rr + S(3), cy);
            dc->FillEllipse(D2D1::Ellipse(c, rr, rr), Brush(dc, Hex(kColors[i])));
            dc->DrawEllipse(D2D1::Ellipse(c, rr, rr), Brush(dc, Rgba(0, 0, 0, 0.18f)), 1.0f);
            if (i == color) dc->DrawEllipse(D2D1::Ellipse(c, rr + S(3), rr + S(3)), Brush(dc, Accent()), S(2));
            x += 2 * rr + S(12);
        }
        x += S(14);
        for (int i = 0; i < 3; ++i) {
            widthRc[i] = D2D1::RectF(x, cy - S(14), x + S(34), cy + S(14));
            if (i == widthIx) {
                D2D1_COLOR_F a = Accent();
                a.a = 0.18f;
                dc->FillRoundedRectangle(D2D1::RoundedRect(widthRc[i], S(7), S(7)), Brush(dc, a));
            }
            static const float lw[3] = {1.6f, 3.2f, 5.6f};
            dc->DrawLine(D2D1::Point2F(x + S(9), cy), D2D1::Point2F(x + S(25), cy), Brush(dc, i == widthIx ? Accent() : p.text), S(lw[i]), RoundStroke());
            x += S(38);
        }
        std::wstring hint = !status.empty() ? status : hintText();
        DrawText(dc, hint, Font(S(12)), D2D1::RectF(x + S(16), bar.top, bar.right - S(18), bar.bottom), p.sub, true);
    }

    std::wstring hintText() const {
        switch (tool) {
        case tText: return T(L"Klicken und schreiben. Enter beendet, Shift+Enter macht eine neue Zeile.", L"Click and type. Enter finishes, Shift+Enter starts a new line.");
        case tPixel: return T(L"Einen Bereich ziehen, der unkenntlich werden soll.", L"Drag over an area that should become unreadable.");
        case tCrop: return T(L"Den Bereich ziehen, der bleiben soll. Rückgängig hebt es auf.", L"Drag the area that should stay. Undo removes it.");
        default: return T(L"Strg+Z macht rückgängig, Strg+C kopiert das Bild, Strg+Umschalt+C den Text.", L"Ctrl+Z undoes, Ctrl+C copies the picture, Ctrl+Shift+C its text.");
        }
    }

    void tick() override { if (editing >= 0) invalidate(); }

    // ---- editing ----
    void finishText() {
        if (editing < 0) return;
        if (editing < (int)shapes.size() && shapes[editing].text.empty()) shapes.erase(shapes.begin() + editing);
        editing = -1;
    }

    void down(float x, float y, int button) override {
        if (button != 0) return;
        for (int t = 0; t < kTools; ++t)
            if (PtIn(toolRc[t], x, y)) { finishText(); tool = (Tool)t; status.clear(); return; }
        if (PtIn(undoRc, x, y)) { undo(); return; }
        if (PtIn(redoRc, x, y)) { redoOne(); return; }
        if (PtIn(doneRc, x, y)) { done(); return; }
        if (PtIn(copyRc, x, y)) { finishText(); copy(); return; }
        if (PtIn(textRc, x, y)) { finishText(); copyText(); return; }
        if (PtIn(dropRc, x, y) && dirty) { discard = true; closeApp(); return; }
        for (int i = 0; i < kColorCount; ++i)
            if (PtIn(colorRc[i], x, y)) {
                color = i;
                if (editing >= 0) shapes[editing].color = colorF();
                return;
            }
        for (int i = 0; i < 3; ++i) if (PtIn(widthRc[i], x, y)) { widthIx = i; return; }
        if (!PtIn(view, x, y)) { finishText(); return; }
        finishText();
        D2D1_POINT_2F p = clampImg(toImage(x, y));
        Shape s;
        s.tool = tool;
        s.color = colorF();
        s.width = strokeWidth();
        s.pts.push_back(p);
        if (tool == tText) {
            s.fontPx = std::max(14.0f, baseWidth() * (widthIx == 0 ? 7.0f : widthIx == 1 ? 10.0f : 15.0f));
            s.pts[0] = D2D1::Point2F(p.x, std::max(0.0f, p.y - s.fontPx * 0.66f));
            shapes.push_back(s);
            redo.clear();
            editing = (int)shapes.size() - 1;
            dirty = true;
            status.clear();
            return;
        }
        if (tool != tPen && tool != tMarker) s.pts.push_back(p);
        shapes.push_back(s);
        dragging = true;
        if (!g.headless) SetCapture(hwnd);   // a drag that ends outside the window still ends
    }

    void move(float x, float y) override {
        if (!dragging || shapes.empty()) return;
        Shape& s = shapes.back();
        D2D1_POINT_2F p = clampImg(toImage(x, y));
        if (s.tool == tPen || s.tool == tMarker) {
            D2D1_POINT_2F l = s.pts.back();
            if (fabsf(p.x - l.x) + fabsf(p.y - l.y) >= 1.5f / std::max(sc, 0.01f)) s.pts.push_back(p);
        } else {
            s.pts.back() = p;
            if (s.tool == tPixel || s.tool == tCrop) s.area = Norm(s.pts[0], p);
        }
        invalidate();
    }

    void up(float x, float y, int button) override {
        if (button != 0 || !dragging) return;
        dragging = false;
        if (shapes.empty()) return;
        Shape& s = shapes.back();
        bool tiny = s.pts.size() >= 2 && s.tool != tPen && s.tool != tMarker &&
                    fabsf(s.pts[0].x - s.pts.back().x) * sc < S(4) && fabsf(s.pts[0].y - s.pts.back().y) * sc < S(4);
        if (tiny) { shapes.pop_back(); invalidate(); return; }
        if (s.tool == tPixel) {
            s.area = Norm(s.pts[0], s.pts.back());
            MakeBlocks(px, W, H, s);
            if (s.bw <= 0 || s.bh <= 0) { shapes.pop_back(); return; }
        }
        if (s.tool == tCrop) {
            s.area = Norm(s.pts[0], s.pts.back());
            s.area = D2D1::RectF(floorf(s.area.left), floorf(s.area.top), ceilf(s.area.right), ceilf(s.area.bottom));
        }
        redo.clear();
        dirty = true;
        status.clear();
        invalidate();
    }

    void chr(wchar_t c) override {
        if (editing < 0 || editing >= (int)shapes.size()) return;
        if (c >= 32 && c != 127) shapes[editing].text += c;
    }

    bool keyDown(UINT vk) override {
        bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        if (editing >= 0) {
            Shape& s = shapes[editing];
            if (vk == VK_RETURN && shift) { s.text += L'\n'; return true; }
            if (vk == VK_RETURN || vk == VK_ESCAPE) { finishText(); return true; }
            if (vk == VK_BACK) {
                if (!s.text.empty()) {
                    s.text.pop_back();
                    if (!s.text.empty() && IS_HIGH_SURROGATE(s.text.back())) s.text.pop_back();
                }
                return true;
            }
            if (ctrl && vk == 'Z') { undo(); return true; }   // undo() handles the open text itself
            return vk != VK_TAB && !ctrl;   // typing goes to the text (chr)
        }
        if (ctrl && vk == 'Z' && !shift) { undo(); return true; }
        if (ctrl && (vk == 'Y' || (vk == 'Z' && shift))) { redoOne(); return true; }
        if (ctrl && shift && vk == 'C') { copyText(); return true; }
        if (ctrl && vk == 'C') { copy(); return true; }
        if (ctrl && vk == 'S') { save(); return true; }
        if (!ctrl && vk >= '1' && vk < '1' + kTools) { tool = (Tool)(vk - '1'); status.clear(); return true; }
        if (vk == VK_RETURN) { done(); return true; }
        if (vk == VK_ESCAPE && dragging) { dragging = false; if (!shapes.empty()) shapes.pop_back(); return true; }
        return false;
    }

    void undo() {
        if (dragging) return;
        // an empty text box that is being typed is just dropped, nothing else is undone
        if (editing >= 0 && editing < (int)shapes.size() && shapes[editing].text.empty()) { finishText(); invalidate(); return; }
        finishText();
        if (shapes.empty()) return;
        redo.push_back(shapes.back());
        shapes.pop_back();
        dirty = true;
        status.clear();
        invalidate();
    }
    void redoOne() {
        if (redo.empty() || dragging) return;
        shapes.push_back(redo.back());
        redo.pop_back();
        dirty = true;
        invalidate();
    }

    // ---- the result ----
    // The marked-up picture (cropped), straight BGRA for PNG.
    bool render(std::vector<uint8_t>& out, UINT& ow, UINT& oh) {
        if (!W || !H || !gfx.wic || !gfx.d2d) return false;
        D2D1_RECT_F c = cropRect();
        int cx0 = std::clamp((int)c.left, 0, (int)W), cy0 = std::clamp((int)c.top, 0, (int)H);
        int cx1 = std::clamp((int)c.right, 0, (int)W), cy1 = std::clamp((int)c.bottom, 0, (int)H);
        if (cx1 - cx0 < 1 || cy1 - cy0 < 1) { cx0 = cy0 = 0; cx1 = (int)W; cy1 = (int)H; }
        ow = (UINT)(cx1 - cx0);
        oh = (UINT)(cy1 - cy0);
        ComPtr<IWICBitmap> wb;
        if (FAILED(gfx.wic->CreateBitmap(ow, oh, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &wb))) return false;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        ComPtr<ID2D1RenderTarget> rt;
        if (FAILED(gfx.d2d->CreateWicBitmapRenderTarget(wb.Get(), props, &rt))) return false;
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        rt->SetTransform(D2D1::Matrix3x2F::Translation((float)-cx0, (float)-cy0));
        ComPtr<ID2D1Bitmap> img;
        rt->CreateBitmap(D2D1::SizeU(W, H), px.data(), W * 4, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &img);
        if (img) rt->DrawBitmap(img.Get(), D2D1::RectF(0, 0, (float)W, (float)H), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        for (auto& s : shapes) DrawShape(rt.Get(), s);
        if (FAILED(rt->EndDraw())) return false;
        rt.Reset();
        WICRect wr{0, 0, (INT)ow, (INT)oh};
        out.resize((size_t)ow * oh * 4);
        if (FAILED(wb->CopyPixels(&wr, ow * 4, (UINT)out.size(), out.data()))) return false;
        for (size_t i = 0; i < out.size(); i += 4) {   // premultiplied -> straight
            uint8_t a = out[i + 3];
            if (a && a < 255)
                for (int k = 0; k < 3; ++k) out[i + k] = (uint8_t)std::min(255, out[i + k] * 255 / a);
        }
        return true;
    }

    std::wstring target() const {
        if (fromShot) return path;
        size_t d = path.find_last_of(L'.');
        std::wstring stem = d == std::wstring::npos ? path : path.substr(0, d);
        std::wstring base = stem + T(L" (markiert)", L" (marked up)");
        std::wstring t = base + L".png";
        for (int i = 2; GetFileAttributesW(t.c_str()) != INVALID_FILE_ATTRIBUTES && i < 1000; ++i) t = base + L" " + std::to_wstring(i) + L".png";
        return t;
    }

    bool save() {
        finishText();
        std::vector<uint8_t> out;
        UINT ow = 0, oh = 0;
        if (!render(out, ow, oh)) { status = T(L"Das Bild ließ sich nicht sichern.", L"The picture could not be saved."); return false; }
        std::wstring t = target();
        // a screenshot is replaced through a temporary file, so a failed write never leaves half a picture
        std::wstring tmp = t + L".part";
        bool ok = SavePng(tmp, out.data(), (int)ow, (int)oh, (int)ow * 4) && MoveFileExW(tmp.c_str(), t.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!ok) { DeleteFileW(tmp.c_str()); status = T(L"Das Bild ließ sich nicht sichern.", L"The picture could not be saved."); Log(L"markup: saving failed"); return false; }
        dirty = false;
        size_t sl = t.find_last_of(L"\\/");
        status = TF(L"Gesichert: %s", L"Saved: %s", sl == std::wstring::npos ? t : t.substr(sl + 1));
        Log(L"markup: saved %s (%ux%u)", t.c_str(), ow, oh);
        if (!fromShot) path = t, fromShot = true;   // later saves go into the copy
        return true;
    }

    // Live Text: the text in the picture (as it looks now, cropped) to the clipboard.
    void copyText() {
        if (ocrBusy) return;
        std::vector<uint8_t> out;
        UINT ow = 0, oh = 0;
        if (!render(out, ow, oh)) return;
        ocrBusy = true;
        status = T(L"Text wird erkannt …", L"Reading the text …");
        invalidate();
        int gen = ocrGen;
        livetext::Recognize(std::move(out), ow, oh, [this, gen](const std::wstring& text, int lines, int st) {
            if (gen != ocrGen) return;   // another picture by now
            ocrBusy = false;
            status = livetext::CopyResult(text, lines, st);
            if (isOpen()) invalidate();
        });
    }

    // Done: close only once the picture is saved; on failure the window stays open with the message.
    void done() {
        finishText();
        if (dirty && !save()) { invalidate(); return; }
        closeApp();
    }

    // Saves; when the picture's own folder refuses (read-only, locked), a copy goes to the desktop.
    bool saveOrKeep() {
        if (save()) return true;
        PWSTR desk = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)) || !desk) return false;
        std::wstring dir = desk;
        CoTaskMemFree(desk);
        if (g.headless) {   // tests never write to the real desktop
            dir = g.dataDir + L"\\markup-desktop";
            CreateDirectoryW(dir.c_str(), nullptr);
        }
        size_t sl = path.find_last_of(L"\\/");
        std::wstring name = sl == std::wstring::npos ? path : path.substr(sl + 1);
        std::wstring keepPath = path;
        bool keepShot = fromShot;
        path = dir + L"\\" + name;
        fromShot = false;   // a new name next to it, nothing on the desktop is replaced
        bool ok = save();
        if (!ok) { path = keepPath; fromShot = keepShot; }
        else IslandNotify(T(L"Markieren", L"Markup"), T(L"Auf dem Schreibtisch gesichert", L"Saved to the desktop"), status, L"");
        return ok;
    }

    void copy() {
        std::vector<uint8_t> out;
        UINT ow = 0, oh = 0;
        if (!render(out, ow, oh)) return;
        size_t bytes = sizeof(BITMAPINFOHEADER) + out.size();
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!h) return;
        auto* bi = (BITMAPINFOHEADER*)GlobalLock(h);
        *bi = BITMAPINFOHEADER{};
        bi->biSize = sizeof(BITMAPINFOHEADER);
        bi->biWidth = (LONG)ow;
        bi->biHeight = (LONG)oh;   // bottom-up, what every program reads
        bi->biPlanes = 1;
        bi->biBitCount = 32;
        bi->biCompression = BI_RGB;
        bi->biSizeImage = (DWORD)out.size();
        uint8_t* dst = (uint8_t*)(bi + 1);
        for (UINT y = 0; y < oh; ++y) memcpy(dst + (size_t)(oh - 1 - y) * ow * 4, out.data() + (size_t)y * ow * 4, (size_t)ow * 4);
        GlobalUnlock(h);
        bool ok = false;
        if (g.headless) { GlobalFree(h); status = T(L"Das Bild ist kopiert.", L"The picture is copied."); invalidate(); return; }   // tests leave the clipboard alone
        if (OpenClipboard(hwnd)) {
            EmptyClipboard();
            ok = SetClipboardData(CF_DIB, h) != nullptr;
            CloseClipboard();
        }
        if (!ok) GlobalFree(h);
        status = ok ? T(L"Das Bild ist kopiert.", L"The picture is copied.") : T(L"Kopieren ging nicht.", L"Copying did not work.");
        invalidate();
    }

    void closed() override {
        ++ocrGen;
        ocrBusy = false;
        finishText();
        dragging = false;
        if (dirty && !discard) saveOrKeep();   // closing keeps the work, Discard throws it away
        px.clear();
        px.shrink_to_fit();
        bmp.Reset();
        shapes.clear();
        redo.clear();
        W = H = 0;
        discard = false;
    }
};

static MarkupWin* g_win = nullptr;

// Only QuasarOS's own Files app may ask (its window comes in wParam), and only for a local
// picture: no network or device paths, which could block the shell or reach out to a server.
static bool FromFiles(WPARAM wp) {
    if (g.headless) return true;   // the test sends it itself
    HWND from = (HWND)wp;
    if (!from || !IsWindow(from)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(from, &pid);
    HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!h) return false;
    wchar_t buf[MAX_PATH * 2];
    DWORD n = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    bool ok = QueryFullProcessImageNameW(h, 0, buf, &n) && _wcsicmp(buf, apps::FilesExe().c_str()) == 0;
    CloseHandle(h);
    return ok;
}

bool HandleCopyData(WPARAM wp, LPARAM lp) {
    auto* cds = (COPYDATASTRUCT*)lp;
    // "QFMK": open in Markup; "QFLT": Live Text, copy the picture's text (both from the Dateien preview)
    if (!cds || (cds->dwData != 0x51464D4B && cds->dwData != 0x51464C54) || !cds->lpData || cds->cbData >= 4096) return false;
    bool liveText = cds->dwData == 0x51464C54;
    std::wstring p((const wchar_t*)cds->lpData, cds->cbData / sizeof(wchar_t));
    while (!p.empty() && p.back() == 0) p.pop_back();
    if (p.size() < 4 || p[1] != L':' || (p[2] != L'\\' && p[2] != L'/')) { Log(L"markup: refused a path that is not local"); return false; }
    if (GetDriveTypeW(p.substr(0, 3).c_str()) == DRIVE_REMOTE) { Log(L"markup: refused a network drive path"); return false; }
    if (!FromFiles(wp)) { Log(L"markup: refused a request that did not come from Dateien"); return false; }
    if (!CanOpen(p)) return false;
    if (liveText) {
        PostToMain([p] {
            livetext::RecognizeFile(p, [](const std::wstring& text, int lines, int st) {
                std::wstring msg = livetext::CopyResult(text, lines, st);
                Log(L"markup: live text for Dateien, status %d, %d lines", st, lines);
                IslandNotify(T(L"Live Text", L"Live Text"), msg, st == livetext::kOk && !text.empty() ? text.substr(0, 160) : L"", L"");
            });
        });
        return true;
    }
    PostToMain([p] { Open(p, false); });   // not inside SendMessage: the sender waits
    return true;
}

bool Open(const std::wstring& path, bool fromScreenshot) {
    if (!g_win) g_win = new MarkupWin();
    if (!g_win->load(path, fromScreenshot)) { Log(L"markup: cannot read %s", path.c_str()); return false; }
    g_win->openApp();
    return true;
}
bool IsOpen() { return g_win && g_win->isOpen(); }
void Close() { if (g_win) g_win->closeApp(); }
HWND Window() { return g_win ? g_win->hwnd : nullptr; }

// headless: "open <path> [shot]", "tool <n>", "color <n>", "width <n>", "draw <tool> x0 y0 x1 y1",
// "pen x0 y0 x1 y1 x2 y2 ...", "text x y <text>", "undo", "redo", "save", "copy", "done", "discard"
void TestCmd(const std::wstring& cmd) {
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    if (op == L"open") {
        std::wstring p, flag;
        ws >> p >> flag;
        Open(p, flag == L"shot");
        return;
    }
    if (op == L"viacopydata") {   // as Dateien asks for it (right-click > Markup)
        std::wstring p;
        std::getline(ws, p);
        if (!p.empty() && p[0] == L' ') p.erase(0, 1);
        COPYDATASTRUCT cds{0x51464D4B, (DWORD)(p.size() * sizeof(wchar_t)), (PVOID)p.data()};
        Log(L"markup: copydata answered %d", HandleCopyData(0, (LPARAM)&cds) ? 1 : 0);
        return;
    }
    if (op == L"livetextviacopydata") {   // as the Dateien preview asks for it (Copy Text)
        std::wstring p;
        std::getline(ws, p);
        if (!p.empty() && p[0] == L' ') p.erase(0, 1);
        COPYDATASTRUCT cds{0x51464C54, (DWORD)(p.size() * sizeof(wchar_t)), (PVOID)p.data()};
        Log(L"markup: live text copydata answered %d", HandleCopyData(0, (LPARAM)&cds) ? 1 : 0);
        return;
    }
    if (!g_win || !g_win->isOpen()) { Log(L"markup: not open"); return; }
    MarkupWin& w = *g_win;
    auto add = [&](Tool t, std::vector<D2D1_POINT_2F> pts) {
        Shape s;
        s.tool = t;
        s.color = w.colorF();
        s.width = w.strokeWidth();
        s.pts = pts;
        if (t == tPixel || t == tCrop) s.area = Norm(pts[0], pts.back());
        if (t == tPixel) MakeBlocks(w.px, w.W, w.H, s);
        w.shapes.push_back(s);
        w.redo.clear();
        w.dirty = true;
    };
    if (op == L"tool") { int n = 0; ws >> n; w.tool = (Tool)std::clamp(n, 0, kTools - 1); }
    else if (op == L"color") { int n = 0; ws >> n; w.color = std::clamp(n, 0, kColorCount - 1); }
    else if (op == L"width") { int n = 0; ws >> n; w.widthIx = std::clamp(n, 0, 2); }
    else if (op == L"draw") {
        int t = 0;
        float a, b, c, d;
        ws >> t >> a >> b >> c >> d;
        add((Tool)std::clamp(t, 0, kTools - 1), {D2D1::Point2F(a, b), D2D1::Point2F(c, d)});
    } else if (op == L"pen") {
        std::vector<D2D1_POINT_2F> pts;
        float a, b;
        while (ws >> a >> b) pts.push_back(D2D1::Point2F(a, b));
        if (!pts.empty()) add(w.tool == tMarker ? tMarker : tPen, pts);
    } else if (op == L"text") {
        float a, b;
        ws >> a >> b;
        std::wstring rest;
        std::getline(ws, rest);
        if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
        add(tText, {D2D1::Point2F(a, b)});
        w.shapes.back().text = rest;
        w.shapes.back().fontPx = std::max(14.0f, w.baseWidth() * 10.0f);
    } else if (op == L"typing") {   // leaves a text open for typing (the caret shows)
        float a, b;
        ws >> a >> b;
        add(tText, {D2D1::Point2F(a, b)});
        w.shapes.back().text = L"Hallo";
        w.shapes.back().fontPx = std::max(14.0f, w.baseWidth() * 10.0f);
        w.editing = (int)w.shapes.size() - 1;
    }
    else if (op == L"emptytext") {   // a new, still empty text box (as right after clicking with the text tool)
        float a, b;
        ws >> a >> b;
        add(tText, {D2D1::Point2F(a, b)});
        w.editing = (int)w.shapes.size() - 1;
    }
    else if (op == L"state") Log(L"markup: state open=%d shapes=%d dirty=%d", w.isOpen() ? 1 : 0, (int)w.shapes.size(), w.dirty ? 1 : 0);
    else if (op == L"close") w.closeApp();
    else if (op == L"mouse") {   // mouse <tool> ax ay bx by: a real drag (down, moves, up) in image coordinates; needs one shot first (layout)
        int t = 0;
        float a, b, c, d;
        ws >> t >> a >> b >> c >> d;
        auto at = [&](float ix, float iy) { return D2D1::Point2F(w.view.left + ix * w.sc, w.view.top + iy * w.sc); };
        // choose the tool with a click on its toolbar button, as a user does
        D2D1_RECT_F tb = w.toolRc[std::clamp(t, 0, kTools - 1)];
        w.onMouseDown((tb.left + tb.right) / 2, (tb.top + tb.bottom) / 2, 0);
        w.onMouseUp((tb.left + tb.right) / 2, (tb.top + tb.bottom) / 2, 0);
        D2D1_POINT_2F p0 = at(a, b), p1 = at(c, d);
        w.onMouseDown(p0.x, p0.y, 0);
        for (int i = 1; i <= 8; ++i) w.onMouseMove(p0.x + (p1.x - p0.x) * i / 8, p0.y + (p1.y - p0.y) * i / 8);
        w.onMouseUp(p1.x, p1.y, 0);
        Log(L"markup: mouse tool %d -> shapes=%d tool=%d", t, (int)w.shapes.size(), (int)w.tool);
    }
    else if (op == L"hittest") {   // every toolbar button must be a click target (HTCLIENT), not a window drag
        std::vector<D2D1_RECT_F> rs = {w.undoRc, w.redoRc, w.doneRc, w.copyRc, w.dropRc, w.textRc};
        for (auto& r : w.toolRc) rs.push_back(r);
        int drag = 0, n = 0;
        for (auto& r : rs) {
            if (r.right <= r.left) continue;
            ++n;
            float px = (r.left + r.right) / 2, py = (r.top + r.bottom) / 2;
            bool handled = false;
            LRESULT ht = w.onOtherMessage(WM_NCHITTEST, 0, MAKELPARAM(w.x + (LONG)px, w.y + (LONG)py), handled);
            if (ht != HTCLIENT) ++drag;
        }
        Log(L"markup: hittest %d of %d toolbar buttons are not clickable", drag, n);
    }
    else if (op == L"undo") w.undo();
    else if (op == L"redo") w.redoOne();
    else if (op == L"save") Log(L"markup: save %s", w.save() ? L"ok" : L"failed");
    else if (op == L"copy") w.copy();
    else if (op == L"copytext") w.copyText();
    else if (op == L"done") w.done();
    else if (op == L"discard") { w.discard = true; w.closeApp(); }
    w.invalidate();
}

} // namespace q::markup
