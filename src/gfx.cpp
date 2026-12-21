// QuasarOS - GPU device, Direct2D/DirectWrite helpers, icon cache.
#include "gfx.h"
#include "iconstyle.h"
#include "qapps.h"
#include "layer.h"
#include <mutex>
#include <condition_variable>
#include <deque>
#include <thread>

namespace q {

Gfx gfx;

static ComPtr<IDXGIAdapter> FindAdapterForPrimary() {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return nullptr;
    HMONITOR prim = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j) {
            DXGI_OUTPUT_DESC d{};
            o->GetDesc(&d);
            if (d.Monitor == prim) {
                ComPtr<IDXGIAdapter> r;
                a.As(&r);
                return r;
            }
            o.Reset();
        }
        a.Reset();
    }
    return nullptr;
}

bool Gfx::init() {
    InitializeCriticalSection(&gpuLock);
    adapter = FindAdapterForPrimary();
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    HRESULT hr = D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { Log(L"D3D11CreateDevice failed 0x%08X", hr); return false; }
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
    dev.As(&dxgiDev);
    if (!adapter) dxgiDev->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));

    D2D1_FACTORY_OPTIONS fo{};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)d2d.GetAddressOf());
    if (FAILED(hr)) { Log(L"D2D1CreateFactory failed 0x%08X", hr); return false; }
    hr = d2d->CreateDevice(dxgiDev.Get(), &d2dDev);
    if (FAILED(hr)) { Log(L"D2D CreateDevice failed 0x%08X", hr); return false; }
    d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc);
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    hr = DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&dcomp));
    if (FAILED(hr)) { Log(L"DCompositionCreateDevice failed 0x%08X", hr); return false; }
    return true;
}

// ---- Fonts --------------------------------------------------------------
static std::wstring PickFamily(bool display) {
    static std::wstring cached[2];
    if (!cached[display].empty()) return cached[display];
    ComPtr<IDWriteFontCollection> sys;
    gfx.dw->GetSystemFontCollection(&sys);
    const wchar_t* text[] = {L"SF Pro Text", L"SF Pro", L"Inter", L"Segoe UI Variable Text", L"Segoe UI"};
    const wchar_t* disp[] = {L"SF Pro Display", L"SF Pro", L"Inter Display", L"Inter", L"Segoe UI Variable Display", L"Segoe UI"};
    auto list = display ? disp : text;
    size_t n = display ? ARRAYSIZE(disp) : ARRAYSIZE(text);
    for (size_t i = 0; i < n; ++i) {
        UINT32 idx; BOOL exists = FALSE;
        if (sys && SUCCEEDED(sys->FindFamilyName(list[i], &idx, &exists)) && exists) {
            cached[display] = list[i];
            return cached[display];
        }
    }
    cached[display] = L"Segoe UI";
    return cached[display];
}

std::wstring UiFontFamily() { return PickFamily(false); }

IDWriteTextFormat* Font(float sizePx, Weight w, bool center) {
    // One format per UI language: the locale picks the right glyphs in the font fallback (zh-CN).
    static std::map<std::tuple<int, int, bool, int>, ComPtr<IDWriteTextFormat>> cache;
    auto key = std::make_tuple((int)std::lround(sizePx * 4), (int)w, center, (int)g.lang);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    DWRITE_FONT_WEIGHT fw = DWRITE_FONT_WEIGHT_REGULAR;
    if (w == Weight::Medium) fw = DWRITE_FONT_WEIGHT_MEDIUM;
    if (w == Weight::Semibold) fw = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    if (w == Weight::Bold) fw = DWRITE_FONT_WEIGHT_BOLD;
    ComPtr<IDWriteTextFormat> f;
    std::wstring fam = PickFamily(sizePx >= S(20));
    gfx.dw->CreateTextFormat(fam.c_str(), nullptr, fw, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizePx,
                             LocaleName(), &f);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> ell;
    gfx.dw->CreateEllipsisTrimmingSign(f.Get(), &ell);
    f->SetTrimming(&trim, ell.Get());
    cache[key] = f;
    return f.Get();
}

D2D1_SIZE_F MeasureText(const std::wstring& s, IDWriteTextFormat* f, float maxW) {
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, maxW, 1000.0f, &l))) return {0, 0};
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return {m.widthIncludingTrailingWhitespace, m.height};
}

ID2D1SolidColorBrush* Brush(ID2D1DeviceContext* dc, const D2D1_COLOR_F& c) {
    static ComPtr<ID2D1SolidColorBrush> b;
    if (!b) dc->CreateSolidColorBrush(c, &b);
    b->SetColor(c);
    b->SetOpacity(1.0f);
    return b.Get();
}

// Arabic UI: true when the first strong character of s is right-to-left (like dir="auto" in HTML).
bool StartsRtl(const std::wstring& s) {
    if (!IsRtl() || s.empty()) return false;
    std::vector<WORD> types(s.size());
    if (!GetStringTypeW(CT_CTYPE2, s.c_str(), (int)s.size(), types.data())) return false;
    for (WORD t : types) {
        if (t == C2_RIGHTTOLEFT) return true;
        if (t == C2_LEFTTORIGHT) return false;
    }
    return false;
}

// Mirrored layouts (Arabic): the caller draws with a world transform that mirrors x (see
// MirrorTransform); text and pictures are then drawn unmirrored at the mirrored place.
static bool g_mirror = false;
static float g_mirrorW = 0;

D2D1_MATRIX_3X2_F MirrorTransform(float width) { return D2D1::Matrix3x2F::Scale(-1.0f, 1.0f, D2D1::Point2F(width / 2, 0)); }
void SetTextMirror(bool on, float width) { g_mirror = on; g_mirrorW = width; }
bool TextMirrored() { return g_mirror; }

void DrawBitmapUnmirrored(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& r, float opacity) {
    if (!g_mirror) { dc->DrawBitmap(bmp, r, opacity); return; }
    D2D1_MATRIX_3X2_F cur;
    dc->GetTransform(&cur);
    dc->SetTransform(MirrorTransform(g_mirrorW) * cur);
    dc->DrawBitmap(bmp, D2D1::RectF(g_mirrorW - r.right, r.top, g_mirrorW - r.left, r.bottom), opacity);
    dc->SetTransform(cur);
}

enum class VAlign { Left, Center, Right };

static VAlign VisualAlign(DWRITE_TEXT_ALIGNMENT a) {
    if (a == DWRITE_TEXT_ALIGNMENT_CENTER) return VAlign::Center;
    return a == DWRITE_TEXT_ALIGNMENT_TRAILING ? VAlign::Right : VAlign::Left;
}

// Draws s with a text layout: rtl sets a right-to-left paragraph, v is where the text sits in r.
static void DrawTextLayoutAt(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
                             const D2D1_COLOR_F& c, bool clip, bool rtl, VAlign v) {
    ComPtr<IDWriteTextLayout> l;
    float w = std::max(0.0f, r.right - r.left), h = std::max(0.0f, r.bottom - r.top);
    if (FAILED(gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, w, h, &l))) return;
    l->SetReadingDirection(rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    // "Leading" is the left edge in a left-to-right paragraph and the right edge in a right-to-left one.
    DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_CENTER;
    if (v == VAlign::Left) a = rtl ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING;
    if (v == VAlign::Right) a = rtl ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_TRAILING;
    l->SetTextAlignment(a);
    dc->DrawTextLayout(D2D1::Point2F(r.left, r.top), l.Get(), Brush(dc, c),
                       clip ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE);
}

// Text in r at visual alignment v; in a mirrored layout it goes to the mirrored rect, with the
// alignment mirrored too (left becomes right).
static void DrawTextAligned(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
                            const D2D1_COLOR_F& c, bool clip, VAlign v) {
    bool rtl = StartsRtl(s);
    if (!g_mirror) { DrawTextLayoutAt(dc, s, f, r, c, clip, rtl, v); return; }
    D2D1_MATRIX_3X2_F cur;
    dc->GetTransform(&cur);
    dc->SetTransform(MirrorTransform(g_mirrorW) * cur);
    VAlign mv = v == VAlign::Left ? VAlign::Right : v == VAlign::Right ? VAlign::Left : VAlign::Center;
    DrawTextLayoutAt(dc, s, f, D2D1::RectF(g_mirrorW - r.right, r.top, g_mirrorW - r.left, r.bottom), c, clip, rtl, mv);
    dc->SetTransform(cur);
}

void DrawText(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
              const D2D1_COLOR_F& c, bool clip) {
    // Fast path for every language but Arabic.
    if (!g_mirror && !StartsRtl(s)) {
        dc->DrawText(s.c_str(), (UINT32)s.size(), f, r, Brush(dc, c),
                     clip ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE);
        return;
    }
    // Arabic keeps the visual alignment of the format (left stays left) unless the layout is mirrored.
    DrawTextAligned(dc, s, f, r, c, clip, VisualAlign(f->GetTextAlignment()));
}

void DrawTextRight(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
                   const D2D1_COLOR_F& c, bool clip) {
    DrawTextAligned(dc, s, f, r, c, clip, VAlign::Right);
}

// ---- Squircle -----------------------------------------------------------
ComPtr<ID2D1PathGeometry> Squircle(const D2D1_RECT_F& r, float radius) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    float w = r.right - r.left, h = r.bottom - r.top;
    // Continuous corners use a longer stretch of each edge than a circular arc.
    float rr = std::min(radius * 1.28f, std::min(w, h) * 0.5f);
    const int N = 14;
    const float n = 5.0f;
    // Walk corners clockwise: top-right, bottom-right, bottom-left, top-left.
    // Each corner is a quarter superellipse generated from the angle on its local axes.
    auto cornerOrdered = [&](float cx, float cy, float sx, float sy, bool startAtY, bool first) {
        for (int i = 0; i <= N; ++i) {
            int k = startAtY ? (N - i) : i;
            float t = (float)k / N * 1.5707963f;
            float x = std::pow(std::max(0.0f, std::cos(t)), 2.0f / n);
            float y = std::pow(std::max(0.0f, std::sin(t)), 2.0f / n);
            D2D1_POINT_2F pt = D2D1::Point2F(cx + sx * x * rr, cy + sy * y * rr);
            if (first && i == 0) s->BeginFigure(pt, D2D1_FIGURE_BEGIN_FILLED);
            else s->AddLine(pt);
        }
    };
    cornerOrdered(r.right - rr, r.top + rr, 1, -1, true, true);    // top-right: from top edge to right edge
    cornerOrdered(r.right - rr, r.bottom - rr, 1, 1, false, false); // bottom-right: right edge to bottom edge
    cornerOrdered(r.left + rr, r.bottom - rr, -1, 1, true, false);  // bottom-left: bottom edge to left edge
    cornerOrdered(r.left + rr, r.top + rr, -1, -1, false, false);   // top-left: left edge to top edge
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    return p;
}

// Geometry cached at the origin by size; drawn with a translation.
static ID2D1PathGeometry* SquircleAtOrigin(float w, float h, float radius) {
    static std::map<std::tuple<int, int, int>, ComPtr<ID2D1PathGeometry>> cache;
    auto key = std::make_tuple((int)std::lround(w * 4), (int)std::lround(h * 4), (int)std::lround(radius * 4));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    if (cache.size() > 512) cache.clear();
    auto p = Squircle(D2D1::RectF(0, 0, w, h), radius);
    cache[key] = p;
    return p.Get();
}

static void WithOffset(ID2D1DeviceContext* dc, float x, float y, const std::function<void()>& fn) {
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(x, y) * old);
    fn();
    dc->SetTransform(old);
}

void FillSquircle(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c) {
    auto* p = SquircleAtOrigin(r.right - r.left, r.bottom - r.top, radius);
    WithOffset(dc, r.left, r.top, [&] { dc->FillGeometry(p, Brush(dc, c)); });
}

void StrokeSquircle(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float w) {
    float wi = r.right - r.left - w, hi = r.bottom - r.top - w;
    auto* p = SquircleAtOrigin(wi, hi, std::max(0.0f, radius - w / 2));
    WithOffset(dc, r.left + w / 2, r.top + w / 2, [&] { dc->DrawGeometry(p, Brush(dc, c), w); });
}

// ---- Bitmaps ------------------------------------------------------------
ComPtr<ID2D1Bitmap> BitmapFromHBITMAP(ID2D1DeviceContext* dc, HBITMAP hb) {
    ComPtr<IWICBitmap> wb;
    if (FAILED(gfx.wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapUsePremultipliedAlpha, &wb))) return nullptr;
    ComPtr<IWICFormatConverter> conv;
    gfx.wic->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom))) return nullptr;
    ComPtr<ID2D1Bitmap> bmp;
    dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    return bmp;
}

struct IconEntry { ComPtr<ID2D1Bitmap> bmp; bool tried = false; double failedAt = 0; };
static std::map<std::wstring, IconEntry> g_icons;
static uint64_t g_iconGen = 0;   // results of a cleared cache are dropped

void ClearIconCache() { g_icons.clear(); ++g_iconGen; }

// Shell icons can take seconds right after sign-in: they load on worker threads and the
// layers redraw when one is ready.
struct IconJob { std::wstring key, path; int size; uint64_t gen; bool thumb = false; };
static std::mutex g_iconMx;
static std::condition_variable g_iconCv;
static std::deque<IconJob> g_iconQ;
static bool g_iconWorkers = false;

static void IconWorker() {
    OleInitialize(nullptr);
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    for (;;) {
        IconJob job;
        {
            std::unique_lock<std::mutex> l(g_iconMx);
            g_iconCv.wait(l, [] { return !g_iconQ.empty(); });
            job = std::move(g_iconQ.front());
            g_iconQ.pop_front();
        }
        auto px = std::make_shared<std::vector<uint8_t>>();
        UINT w = 0, h = 0;
        ComPtr<IShellItemImageFactory> f;
        HBITMAP hb = nullptr;
        if (wic && SUCCEEDED(SHCreateItemFromParsingName(job.path.c_str(), nullptr, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->GetImage(SIZE{job.size, job.size}, (job.thumb ? SIIGBF_THUMBNAILONLY : SIIGBF_ICONONLY) | SIIGBF_BIGGERSIZEOK, &hb)) && hb) {
            ComPtr<IWICBitmap> wb;
            ComPtr<IWICFormatConverter> conv;
            if (SUCCEEDED(wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapUsePremultipliedAlpha, &wb)) &&
                SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(conv->GetSize(&w, &h)) && w && h) {
                px->resize((size_t)w * h * 4);
                if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px->size(), px->data()))) px->clear();
            }
            DeleteObject(hb);
        }
        PostToMain([job, px, w, h] {
            if (job.gen != g_iconGen) return;
            auto& e = g_icons[job.key];
            e.tried = true;
            if (px->empty()) e.failedAt = NowSeconds();   // tried again later (shell not ready yet)
            if (!px->empty() && gfx.dc) {
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                gfx.dc->CreateBitmap(D2D1::SizeU(w, h), px->data(), w * 4, bp, &e.bmp);
            }
            for (Layer* l : shell.layers) l->invalidate();
        });
    }
}

static ID2D1Bitmap* LoadShellImage(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx, bool thumb);

ID2D1Bitmap* IconFor(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx) { return LoadShellImage(dc, path, sizePx, false); }
ID2D1Bitmap* ThumbFor(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx) { return LoadShellImage(dc, path, sizePx, true); }

static ID2D1Bitmap* LoadShellImage(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx, bool thumb) {
    // Round size up to a few buckets so the cache stays small.
    int bucket = sizePx <= 32 ? 32 : sizePx <= 64 ? 64 : sizePx <= 128 ? 128 : 256;
    std::wstring key = (thumb ? L"T|" : L"") + path + L"|" + std::to_wstring(bucket);
    // Keep the cache bounded (Spotlight shows icons of many files over days).
    if (g_icons.size() > 800) ClearIconCache();
    auto& e = g_icons[key];
    // While this size is still loading, show the same icon in another size (the Dock's
    // magnification changes sizes all the time; icons must not blink).
    auto other = [&]() -> ID2D1Bitmap* {
        for (int b : {256, 128, 64, 32}) {
            if (b == bucket) continue;
            auto it = g_icons.find((thumb ? L"T|" : L"") + path + L"|" + std::to_wstring(b));
            if (it != g_icons.end() && it->second.bmp) return it->second.bmp.Get();
        }
        return nullptr;
    };
    if (e.tried) {
        if (e.bmp) return e.bmp.Get();
        if (thumb && e.failedAt != 0) return nullptr;   // no thumbnail for this file: the caller draws an icon
        if (e.failedAt == 0 || NowSeconds() - e.failedAt < 30) return other();
        e.failedAt = 0;   // failed half a minute ago: try once more
    }
    e.tried = true;   // stays "tried" while loading; the result fills in e.bmp
    {
        std::lock_guard<std::mutex> l(g_iconMx);
        if (!g_iconWorkers) {
            g_iconWorkers = true;
            for (int i = 0; i < 3; ++i) std::thread(IconWorker).detach();
        }
        g_iconQ.push_back({key, path, bucket, g_iconGen, thumb});
    }
    g_iconCv.notify_one();
    return other();
}

void DrawAppIcon(ID2D1DeviceContext* dc, const std::wstring& path, const D2D1_RECT_F& r, float opacity) {
    // The app's own icon in full size, like on macOS; in the Dark, Clear or Tinted style on a plate (iconstyle.h).
    if (path.rfind(L"quasaros:", 0) == 0) { qapps::DrawIcon(dc, path.substr(9), r, opacity); return; }   // built-in apps
    float w = r.right - r.left, h = r.bottom - r.top;
    ID2D1Bitmap* bmp = IconFor(dc, path, (int)std::max(w, h));
    if (!bmp) return;
    style::DrawIcon(dc, bmp, r, opacity);
}

bool SavePng(const std::wstring& path, const uint8_t* bgra, int w, int h, int pitch) {
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICStream> stream;
    if (FAILED(gfx.wic->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    if (FAILED(gfx.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return false;
    // every step is checked: a full disk must not look like a saved picture
    if (FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(enc->CreateNewFrame(&frame, nullptr)) || !frame) return false;
    if (FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) return false;
    if (FAILED(frame->WritePixels(h, pitch, pitch * h, (BYTE*)bgra))) return false;
    if (FAILED(frame->Commit()) || FAILED(enc->Commit())) return false;
    return SUCCEEDED(stream->Commit(STGC_DEFAULT));
}

} // namespace q

namespace q {
// Continuous corner as UIKit draws it (constants of the iOS 7 rounded rect, corner local units of the
// radius). Every corner: line, curve into the bend, the bend, curve out of it.
ComPtr<ID2D1PathGeometry> SquircleGeometry(const D2D1_RECT_F& rc, float radius) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    if (!p || FAILED(p->Open(&s))) return p;
    float w = rc.right - rc.left, h = rc.bottom - rc.top;
    const float K = 1.52866483f;
    float r = std::max(0.0f, std::min(radius, std::min(w, h) / 2 / K));
    auto P = [](float x, float y) { return D2D1::Point2F(x, y); };
    auto curve = [&](D2D1_POINT_2F c1, D2D1_POINT_2F c2, D2D1_POINT_2F e) { s->AddBezier(D2D1::BezierSegment(c1, c2, e)); };
    // Corner in local coordinates: (u, v) = distance along the first edge to the corner, distance
    // from that edge; map(u, v) turns them into screen points for each corner.
    auto corner = [&](auto map) {
        s->AddLine(map(K * r, 0));
        curve(map(1.08849323f * r, 0), map(0.86840689f * r, 0), map(0.66993427f * r, 0.06549600f * r));
        s->AddLine(map(0.63149399f * r, 0.07491100f * r));
        curve(map(0.37282392f * r, 0.16905899f * r), map(0.16905899f * r, 0.37282392f * r), map(0.07491100f * r, 0.63149399f * r));
        s->AddLine(map(0.06549600f * r, 0.66993427f * r));
        curve(map(0, 0.86840689f * r), map(0, 1.08849323f * r), map(0, K * r));
    };
    float L = rc.left, T = rc.top, R = rc.right, B = rc.bottom;
    s->BeginFigure(P(L + K * r, T), D2D1_FIGURE_BEGIN_FILLED);
    corner([&](float u, float v) { return P(R - u, T + v); });   // top right: along the top edge, then down
    corner([&](float u, float v) { return P(R - v, B - u); });   // bottom right
    corner([&](float u, float v) { return P(L + u, B - v); });   // bottom left
    corner([&](float u, float v) { return P(L + v, T + u); });   // top left
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    return p;
}
} // namespace q
