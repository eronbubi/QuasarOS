// QuasarOS - boot picture.
// Right after a restart the graphics driver can take half a minute to start while many other
// apps start too. So that the Mac look is there at once, the running shell saves a picture of
// the menu bar and the Dock every minute; at sign-in (--autostart) these pictures are shown
// immediately in layered windows (CPU only: no Direct3D, Direct2D software rendering for the
// live clock). As soon as the real shell is up, the pictures go away.
#include "shell.h"
#include "menubar.h"
#include "dock.h"
#include "snapshot.h"
#include <thread>
#include <atomic>
#include <cstdio>

namespace q {

struct CacheHeader {
    uint32_t magic;
    int32_t x, y, w, h;
    int32_t screenW, screenH;
    float clockL, clockT, clockR, clockB;   // clockR <= clockL: no clock in this picture
    float clockColor[4];
    float fontSize;
    wchar_t family[64];
};
static const uint32_t kMagic = 0x31434251;   // "QBC1"

static std::wstring CachePath(const wchar_t* name) { return g.dataDir + L"\\boot-" + name + L".bin"; }

static bool WriteCache(const std::wstring& path, const CacheHeader& h, const std::vector<uint8_t>& px) {
    std::wstring tmp = path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") || !f) return false;
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(px.data(), 1, px.size(), f) == px.size();
    fclose(f);
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static bool ReadCache(const std::wstring& path, CacheHeader& h, std::vector<uint8_t>& px) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == kMagic && h.w > 0 && h.h > 0 && h.w < 20000 && h.h < 20000;
    if (ok) {
        px.resize((size_t)h.w * h.h * 4);
        ok = fread(px.data(), 1, px.size(), f) == px.size();
    }
    fclose(f);
    return ok;
}

// ---- Saving (shell, UI thread) ----------------------------------------------------
void SaveBootCache() {
    if (!menubar || !dock || !menubar->visible() || !dock->visible()) { Log(L"boot picture: bars hidden"); return; }
    if (dock->animating() || menubar->animating()) { Log(L"boot picture: busy, next minute"); return; }
    RECT m = g.monitor;
    CacheHeader hd{};
    hd.magic = kMagic;
    hd.screenW = m.right - m.left;
    hd.screenH = m.bottom - m.top;
    hd.fontSize = S(13);
    wcsncpy_s(hd.family, UiFontFamily().c_str(), _TRUNCATE);
    std::vector<uint8_t> px;
    menubar->hideClock = true;
    bool ok = RenderLayerPixels(menubar, px);
    menubar->hideClock = false;
    if (ok) {
        CacheHeader mh = hd;
        mh.x = menubar->x; mh.y = menubar->y; mh.w = menubar->w; mh.h = menubar->h;
        mh.clockL = menubar->clockRect.left; mh.clockT = menubar->clockRect.top;
        mh.clockR = menubar->clockRect.right; mh.clockB = menubar->clockRect.bottom;
        mh.clockColor[0] = menubar->clockColor.r; mh.clockColor[1] = menubar->clockColor.g;
        mh.clockColor[2] = menubar->clockColor.b; mh.clockColor[3] = menubar->clockColor.a;
        if (!WriteCache(CachePath(L"menubar"), mh, px)) Log(L"boot picture: cannot write menu bar");
    } else {
        Log(L"boot picture: menu bar not rendered");
    }
    px.clear();
    if (RenderLayerPixels(dock, px)) {
        CacheHeader dh = hd;
        dh.x = dock->x; dh.y = dock->y; dh.w = dock->w; dh.h = dock->h;
        if (!WriteCache(CachePath(L"dock"), dh, px)) Log(L"boot picture: cannot write Dock");
    } else {
        Log(L"boot picture: Dock not rendered");
    }
    Log(L"boot picture saved");
}

// ---- Showing (own thread, before Direct3D exists) ---------------------------------------
struct SplashWin {
    HWND hwnd = nullptr;
    CacheHeader h{};
    std::vector<uint8_t> px;
};

static std::thread g_thread;
static std::atomic<DWORD> g_tid{0};
static std::atomic<bool> g_ready{false};

static void Present(const SplashWin& s, const uint8_t* px) {
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = s.h.w;
    bi.bmiHeader.biHeight = -s.h.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        memcpy(bits, px, (size_t)s.h.w * s.h.h * 4);
        HGDIOBJ old = SelectObject(mem, dib);
        POINT pos{s.h.x, s.h.y};
        SIZE sz{s.h.w, s.h.h};
        POINT src{0, 0};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(s.hwnd, screen, &pos, &sz, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// Draws the current time into a copy of the menu bar picture.
static void Update(const SplashWin& s, ID2D1Factory* d2d, IDWriteFactory* dw, IWICImagingFactory* wic) {
    if (s.h.clockR <= s.h.clockL || !d2d || !dw || !wic) { Present(s, s.px.data()); return; }
    std::vector<uint8_t> px = s.px;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(wic->CreateBitmapFromMemory(s.h.w, s.h.h, GUID_WICPixelFormat32bppPBGRA, s.h.w * 4, (UINT)px.size(), px.data(), &bmp))) {
        Present(s, s.px.data());
        return;
    }
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1RenderTarget> rt;
    ComPtr<IDWriteTextFormat> f;
    ComPtr<ID2D1SolidColorBrush> br;
    if (SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), rp, &rt)) &&
        SUCCEEDED(dw->CreateTextFormat(s.h.family, nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                       s.h.fontSize, LocaleName(), &f)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(s.h.clockColor[0], s.h.clockColor[1], s.h.clockColor[2], s.h.clockColor[3]), &br))) {
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (IsRtl()) f->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
        std::wstring t = ClockText(SettingI(L"clockWeekday", 1) != 0, SettingI(L"clockDate", 1) != 0, SettingI(L"clockSeconds", 0) != 0);
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt->BeginDraw();
        rt->DrawText(t.c_str(), (UINT32)t.size(), f.Get(), D2D1::RectF(s.h.clockL - 40, s.h.clockT, s.h.clockR + 40, s.h.clockB), br.Get());
        rt->EndDraw();
        rt.Reset();
        WICRect rc{0, 0, s.h.w, s.h.h};
        ComPtr<IWICBitmapLock> lock;
        if (SUCCEEDED(bmp->Lock(&rc, WICBitmapLockRead, &lock))) {
            UINT size = 0, stride = 0;
            BYTE* data = nullptr;
            lock->GetDataPointer(&size, &data);
            lock->GetStride(&stride);
            for (int y = 0; y < s.h.h && data; ++y) memcpy(px.data() + (size_t)y * s.h.w * 4, data + (size_t)y * stride, (size_t)s.h.w * 4);
        }
    }
    Present(s, px.data());
}

void BootSplashStart() {
    g_thread = std::thread([] {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS boot picture");
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);   // message queue exists before g_tid is set
        g_tid = GetCurrentThreadId();
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        {
            int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
            std::vector<SplashWin> wins;
            for (const wchar_t* name : {L"menubar", L"dock"}) {
                SplashWin s;
                if (!ReadCache(CachePath(name), s.h, s.px)) continue;
                if (s.h.screenW != sw || s.h.screenH != sh) continue;   // display changed since
                wins.push_back(std::move(s));
            }
            ComPtr<ID2D1Factory> d2d;
            ComPtr<IDWriteFactory> dw;
            ComPtr<IWICImagingFactory> wic;
            if (!wins.empty()) {
                D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
                DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
                WNDCLASSEXW wc{sizeof(wc)};
                wc.lpfnWndProc = DefWindowProcW;
                wc.hInstance = g.inst;
                wc.lpszClassName = L"QuasarOSBootPicture";
                wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
                RegisterClassExW(&wc);
                for (auto& s : wins) {
                    s.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, wc.lpszClassName, L"",
                                             WS_POPUP, s.h.x, s.h.y, s.h.w, s.h.h, nullptr, nullptr, g.inst, nullptr);
                    if (!s.hwnd) continue;
                    Update(s, d2d.Get(), dw.Get(), wic.Get());
                    ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
                }
                Log(L"boot picture shown (%d parts)", (int)wins.size());
                SetTimer(nullptr, 0, 1000, nullptr);
            }
            g_ready = true;
            if (!wins.empty()) {
                while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                    if (msg.message == WM_TIMER && !msg.hwnd) {
                        for (auto& s : wins)
                            if (s.hwnd && s.h.clockR > s.h.clockL) Update(s, d2d.Get(), dw.Get(), wic.Get());
                        continue;
                    }
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                for (auto& s : wins)
                    if (s.hwnd) DestroyWindow(s.hwnd);
            }
        }
        CoUninitialize();
    });
}

void BootSplashStop() {
    if (!g_thread.joinable()) return;
    for (int i = 0; i < 200 && !g_ready; ++i) Sleep(10);
    if (g_tid) PostThreadMessageW(g_tid, WM_QUIT, 0, 0);
    g_thread.join();
}

} // namespace q

// ---- "Booting QuasarOS" screen --------------------------------------------------------------
// At sign-in a black full-screen window hides Windows starting up; "Booting QuasarOS 1.0" is
// written in a script font stroke by stroke (left-to-right reveal of the outline, then the fill
// fades in). When the shell is ready the screen fades out. Software rendering only.
namespace q {

static std::thread g_hello;
static std::atomic<bool> g_helloReady{false};
static std::wstring g_helloFont;   // developer override (--hello-font)
static float g_helloTube = 0.050f;  // tube radius as a part of the font size
static float g_helloLift = 0.08f;   // how milky the glass is
static float g_helloY = 0.33f;      // height of the lettering on the screen
static float g_helloSkew = 6.0f;    // extra forward slant in degrees (sporty)
void SetHelloFont(const std::wstring& f) { g_helloFont = f; }
void SetHelloLook(float tube, float lift, float y) { if (tube > 0) g_helloTube = tube; if (lift >= 0) g_helloLift = lift; if (y > 0) g_helloY = y; }
void SetHelloSkew(float deg) { g_helloSkew = deg; }

static LRESULT CALLBACK HelloProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); return 0;
    case WM_SETCURSOR: SetCursor(nullptr); return TRUE;   // no pointer on the boot screen
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static ComPtr<ID2D1PathGeometry> TextOutline(ID2D1Factory* d2d, IDWriteFactory* dw, const std::wstring& text, float emSize) {
    ComPtr<IDWriteFontCollection> coll;
    if (FAILED(dw->GetSystemFontCollection(&coll))) return nullptr;
    ComPtr<IDWriteFontFamily> fam;
    // Freestyle Script comes with Microsoft Office; Segoe Script with every Windows.
    for (const wchar_t* name : {g_helloFont.empty() ? L"Freestyle Script" : g_helloFont.c_str(), L"Freestyle Script", L"Segoe Script", L"Segoe UI"}) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(coll->FindFamilyName(name, &idx, &exists)) && exists && SUCCEEDED(coll->GetFontFamily(idx, &fam))) break;
    }
    if (!fam) return nullptr;
    ComPtr<IDWriteFont> font;
    ComPtr<IDWriteFontFace> face;
    if (FAILED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) ||
        FAILED(font->CreateFontFace(&face)))
        return nullptr;
    std::vector<UINT32> cps(text.begin(), text.end());
    std::vector<UINT16> glyphs(cps.size());
    face->GetGlyphIndicesW(cps.data(), (UINT32)cps.size(), glyphs.data());
    DWRITE_FONT_METRICS fm{};
    face->GetMetrics(&fm);
    std::vector<DWRITE_GLYPH_METRICS> gm(glyphs.size());
    face->GetDesignGlyphMetrics(glyphs.data(), (UINT32)glyphs.size(), gm.data(), FALSE);
    std::vector<FLOAT> adv(glyphs.size());
    for (size_t i = 0; i < glyphs.size(); ++i) adv[i] = gm[i].advanceWidth * emSize / fm.designUnitsPerEm;
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(d2d->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return nullptr;
    face->GetGlyphRunOutline(emSize, glyphs.data(), adv.data(), nullptr, (UINT32)glyphs.size(), FALSE, FALSE, sink.Get());
    sink->Close();
    return geo;
}

// ---- City and glass text (CPU) ----------------------------------------------------------------
struct Px { std::vector<uint8_t> d; int w = 0, h = 0; };   // premultiplied BGRA

static bool RenderToPixels(ID2D1Factory* d2d, IWICImagingFactory* wic, int w, int h, Px& out,
                           const std::function<void(ID2D1RenderTarget*)>& draw) {
    ComPtr<IWICBitmap> bmp;
    if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), rp, &rt))) return false;
    rt->BeginDraw();
    draw(rt.Get());
    rt->EndDraw();
    rt.Reset();
    WICRect rc{0, 0, w, h};
    ComPtr<IWICBitmapLock> lock;
    if (FAILED(bmp->Lock(&rc, WICBitmapLockRead, &lock))) return false;
    UINT size = 0, stride = 0;
    BYTE* data = nullptr;
    lock->GetDataPointer(&size, &data);
    lock->GetStride(&stride);
    out.w = w; out.h = h;
    out.d.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(out.d.data() + (size_t)y * w * 4, data + (size_t)y * stride, (size_t)w * 4);
    return true;
}

// Photo scaled to cover the screen (centre crop), premultiplied BGRA.
static bool LoadPhoto(IWICImagingFactory* wic, const std::wstring& path, int W, int H, Px& out) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr)))
        return false;
    UINT iw = 0, ih = 0;
    fr->GetSize(&iw, &ih);
    if (!iw || !ih) return false;
    double k = std::max((double)W / iw, (double)H / ih);
    UINT sw = std::max<UINT>(W, (UINT)std::ceil(iw * k)), sh = std::max<UINT>(H, (UINT)std::ceil(ih * k));
    ComPtr<IWICBitmapScaler> sc;
    ComPtr<IWICBitmapClipper> cl;
    ComPtr<IWICFormatConverter> cv;
    if (FAILED(wic->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(fr.Get(), sw, sh, WICBitmapInterpolationModeFant)) ||
        FAILED(wic->CreateBitmapClipper(&cl)))
        return false;
    WICRect rc{(INT)(sw - W) / 2, (INT)(sh - H) / 2, W, H};
    if (FAILED(cl->Initialize(sc.Get(), &rc)) || FAILED(wic->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(cl.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    out.w = W; out.h = H;
    out.d.resize((size_t)W * H * 4);
    return SUCCEEDED(cv->CopyPixels(nullptr, W * 4, (UINT)out.d.size(), out.d.data()));
}

// Black-and-white city at night: haze, three layers of towers, lit windows, a moon.
static void DrawCity(ID2D1RenderTarget* rt, int W, int H) {
    auto gray = [](float v, float a = 1.0f) { return D2D1::ColorF(v, v, v, a); };
    ComPtr<ID2D1SolidColorBrush> b;
    rt->CreateSolidColorBrush(gray(0), &b);
    // sky
    D2D1_GRADIENT_STOP stops[3] = {{0.0f, gray(0.03f)}, {0.55f, gray(0.16f)}, {0.78f, gray(0.30f)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    rt->CreateGradientStopCollection(stops, 3, &sc);
    ComPtr<ID2D1LinearGradientBrush> sky;
    rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, (float)H)), sc.Get(), &sky);
    rt->FillRectangle(D2D1::RectF(0, 0, (float)W, (float)H), sky.Get());
    // moon with a soft glow
    float mx = W * 0.80f, my = H * 0.17f, mr = H * 0.045f;
    {
        D2D1_GRADIENT_STOP gs[3] = {{0.0f, gray(0.8f, 0.30f)}, {0.25f, gray(0.7f, 0.10f)}, {1.0f, gray(0.6f, 0.0f)}};
        ComPtr<ID2D1GradientStopCollection> gsc;
        rt->CreateGradientStopCollection(gs, 3, &gsc);
        ComPtr<ID2D1RadialGradientBrush> glow;
        rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(mx, my), D2D1::Point2F(0, 0), mr * 5, mr * 5), gsc.Get(), &glow);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx, my), mr * 5, mr * 5), glow.Get());
    }
    b->SetColor(gray(0.86f));
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx, my), mr, mr), b.Get());
    // a few stars
    uint32_t seed = 20261219;
    auto rnd = [&seed]() { seed = seed * 1664525u + 1013904223u; return ((seed >> 8) & 0xFFFF) / 65535.0f; };
    for (int i = 0; i < 140; ++i) {
        b->SetColor(gray(0.9f, 0.25f + rnd() * 0.5f));
        float sx = rnd() * W, sy = rnd() * H * 0.45f, ss = 0.8f + rnd() * 1.2f;
        rt->FillRectangle(D2D1::RectF(sx, sy, sx + ss, sy + ss), b.Get());
    }
    // three layers of buildings, far (light, hazy) to near (dark)
    struct LayerSpec { float topMin, topMax, wMin, wMax, tone, lit, litTone; };
    LayerSpec layers[3] = {{0.40f, 0.62f, 36, 90, 0.24f, 0.10f, 0.55f},
                           {0.52f, 0.76f, 50, 130, 0.14f, 0.22f, 0.75f},
                           {0.66f, 0.90f, 70, 170, 0.06f, 0.30f, 0.90f}};
    for (int li = 0; li < 3; ++li) {
        auto& L = layers[li];
        float x = -rnd() * 60;
        while (x < W) {
            float bw = (L.wMin + rnd() * (L.wMax - L.wMin)) * (H / 1080.0f);
            float top = H * (L.topMin + rnd() * (L.topMax - L.topMin));
            if (rnd() < 0.08f) top -= H * 0.12f;   // the odd tall tower
            b->SetColor(gray(L.tone));
            rt->FillRectangle(D2D1::RectF(x, top, x + bw, (float)H), b.Get());
            if (rnd() < 0.25f) {   // antenna / stepped roof
                float aw = std::max(2.0f, bw * 0.08f);
                rt->FillRectangle(D2D1::RectF(x + bw * 0.5f - aw / 2, top - H * 0.04f, x + bw * 0.5f + aw / 2, top), b.Get());
            }
            // lit windows on a grid
            float ws = std::max(3.0f, H / 360.0f), gx = ws * 2.6f, gy = ws * 3.2f;
            for (float wy = top + gy; wy < H - gy; wy += gy)
                for (float wx = x + gx * 0.6f; wx < x + bw - gx * 0.6f; wx += gx)
                    if (rnd() < L.lit) {
                        b->SetColor(gray(L.litTone * (0.7f + rnd() * 0.3f), 0.85f));
                        rt->FillRectangle(D2D1::RectF(wx, wy, wx + ws, wy + ws * 1.4f), b.Get());
                    }
            x += bw + rnd() * 6;
        }
        // haze between the layers
        D2D1_GRADIENT_STOP hs[2] = {{0.0f, gray(0.35f, 0.0f)}, {1.0f, gray(0.35f, li == 2 ? 0.0f : 0.18f)}};
        ComPtr<ID2D1GradientStopCollection> hsc;
        rt->CreateGradientStopCollection(hs, 2, &hsc);
        ComPtr<ID2D1LinearGradientBrush> haze;
        rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, H * 0.45f), D2D1::Point2F(0, (float)H)), hsc.Get(), &haze);
        rt->FillRectangle(D2D1::RectF(0, H * 0.45f, (float)W, (float)H), haze.Get());
    }
}

static void BoxBlur(std::vector<float>& a, int w, int h, int r) {
    std::vector<float> t(a.size());
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y) {
            float acc = 0;
            for (int x = -r; x <= r; ++x) acc += a[(size_t)y * w + std::clamp(x, 0, w - 1)];
            for (int x = 0; x < w; ++x) {
                t[(size_t)y * w + x] = acc / (2 * r + 1);
                acc += a[(size_t)y * w + std::min(x + r + 1, w - 1)] - a[(size_t)y * w + std::max(x - r, 0)];
            }
        }
        for (int x = 0; x < w; ++x) {
            float acc = 0;
            for (int y = -r; y <= r; ++y) acc += t[(size_t)std::clamp(y, 0, h - 1) * w + x];
            for (int y = 0; y < h; ++y) {
                a[(size_t)y * w + x] = acc / (2 * r + 1);
                acc += t[(size_t)std::min(y + r + 1, h - 1) * w + x] - t[(size_t)std::max(y - r, 0) * w + x];
            }
        }
    }
}

// ---- Glass lettering --------------------------------------------------------------------------
// The letters become one even, round glass tube, like Apple's lettering: the font's shape is
// thinned to its centre line, and each pixel's distance to that line gives the tube's surface.

// Zhang-Suen thinning of a 0/1 image whose border pixels are 0.
static void Thin(std::vector<uint8_t>& im, int w, int h) {
    std::vector<size_t> del;
    for (bool changed = true; changed;) {
        changed = false;
        for (int step = 0; step < 2; ++step) {
            del.clear();
            for (int y = 1; y < h - 1; ++y) {
                const uint8_t* up = im.data() + (size_t)(y - 1) * w;
                const uint8_t* row = up + w;
                const uint8_t* dn = row + w;
                for (int x = 1; x < w - 1; ++x) {
                    if (!row[x]) continue;
                    int p2 = up[x], p3 = up[x + 1], p4 = row[x + 1], p5 = dn[x + 1], p6 = dn[x], p7 = dn[x - 1], p8 = row[x - 1], p9 = up[x - 1];
                    int b = p2 + p3 + p4 + p5 + p6 + p7 + p8 + p9;
                    if (b < 2 || b > 6) continue;
                    int a = (!p2 && p3) + (!p3 && p4) + (!p4 && p5) + (!p5 && p6) + (!p6 && p7) + (!p7 && p8) + (!p8 && p9) + (!p9 && p2);
                    if (a != 1) continue;
                    if (step == 0 ? (p2 && p4 && p6) || (p4 && p6 && p8) : (p2 && p4 && p8) || (p2 && p6 && p8)) continue;
                    del.push_back((size_t)y * w + x);
                }
            }
            for (size_t i : del) im[i] = 0;
            changed |= !del.empty();
        }
    }
}

// Exact squared Euclidean distance transform (Felzenszwalb and Huttenlocher), in place.
// In: 0 on the line, a huge value elsewhere.
static void DistanceTransform(std::vector<float>& f, int w, int h) {
    int n = std::max(w, h);
    std::vector<float> src(n), dst(n), z(n + 1);
    std::vector<int> v(n);
    auto pass = [&](int len) {
        int k = 0;
        v[0] = 0; z[0] = -1e30f; z[1] = 1e30f;
        for (int q = 1; q < len; ++q) {
            auto inter = [&](int p) { return ((src[q] + (float)q * q) - (src[p] + (float)p * p)) / (2.0f * (q - p)); };
            float s = inter(v[k]);
            while (s <= z[k]) { --k; s = inter(v[k]); }
            ++k; v[k] = q; z[k] = s; z[k + 1] = 1e30f;
        }
        k = 0;
        for (int q = 0; q < len; ++q) {
            while (z[k + 1] < q) ++k;
            float dq = (float)(q - v[k]);
            dst[q] = dq * dq + src[v[k]];
        }
    };
    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) src[y] = f[(size_t)y * w + x];
        pass(h);
        for (int y = 0; y < h; ++y) f[(size_t)y * w + x] = dst[y];
    }
    for (int y = 0; y < h; ++y) {
        memcpy(src.data(), f.data() + (size_t)y * w, w * sizeof(float));
        pass(w);
        memcpy(f.data() + (size_t)y * w, dst.data(), w * sizeof(float));
    }
}

struct HelloPic { Px city, glass; int ox = 0, oy = 0; };

static bool BuildHelloPicture(ID2D1Factory* d2d, IDWriteFactory* dw, IWICImagingFactory* wic, int W, int H, HelloPic& p) {
    if (!LoadPhoto(wic, g.dataDir + L"\\boot-background.jpg", W, H, p.city) &&
        !RenderToPixels(d2d, wic, W, H, p.city, [&](ID2D1RenderTarget* r) { DrawCity(r, W, H); }))
        return false;
    const std::wstring text = L"Booting QuasarOS 1.0";
    auto slant = [&](ComPtr<ID2D1PathGeometry> geo) -> ComPtr<ID2D1Geometry> {
        if (!geo) return nullptr;
        if (g_helloSkew == 0) return geo;
        ComPtr<ID2D1TransformedGeometry> tg;
        d2d->CreateTransformedGeometry(geo.Get(), D2D1::Matrix3x2F::Skew(-g_helloSkew, 0), &tg);
        return tg;
    };
    auto probe = slant(TextOutline(d2d, dw, text, 100));
    if (!probe) return true;
    D2D1_RECT_F pb{};
    probe->GetBounds(nullptr, &pb);
    float em = 100 * std::min(W * 0.58f / std::max(1.0f, pb.right - pb.left), H * 0.19f / std::max(1.0f, pb.bottom - pb.top));
    auto geo = slant(TextOutline(d2d, dw, text, em));
    if (!geo) return true;
    D2D1_RECT_F b{};
    geo->GetBounds(nullptr, &b);
    const float r = std::max(3.0f, em * g_helloTube);   // tube radius
    const int pad = (int)(r + 40 * g.scale);
    const int bw = (int)(b.right - b.left) + 2 * pad, bh = (int)(b.bottom - b.top) + 2 * pad;
    p.ox = std::max(0, (W - bw) / 2);
    p.oy = std::clamp((int)(H * g_helloY) - bh / 2, 0, std::max(0, H - bh));
    if (p.ox + bw > W || p.oy + bh > H) return true;

    // letter shape at twice the resolution, its centre line, and the distance to that line
    const int S = 2, sw = bw * S, shgt = bh * S;
    Px mask;
    if (!RenderToPixels(d2d, wic, sw, shgt, mask, [&](ID2D1RenderTarget* rt) {
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));
            rt->SetTransform(D2D1::Matrix3x2F::Translation(pad - b.left, pad - b.top) * D2D1::Matrix3x2F::Scale((float)S, (float)S));
            ComPtr<ID2D1SolidColorBrush> wb;
            rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &wb);
            rt->FillGeometry(geo.Get(), wb.Get());
        }))
        return true;
    std::vector<uint8_t> line((size_t)sw * shgt);
    for (size_t i = 0; i < line.size(); ++i) line[i] = mask.d[i * 4 + 3] >= 128;
    for (int x = 0; x < sw; ++x) line[x] = line[(size_t)(shgt - 1) * sw + x] = 0;
    for (int y = 0; y < shgt; ++y) line[(size_t)y * sw] = line[(size_t)y * sw + sw - 1] = 0;
    Thin(line, sw, shgt);
    std::vector<float> dist((size_t)sw * shgt);
    for (size_t i = 0; i < dist.size(); ++i) dist[i] = line[i] ? 0.0f : 1e20f;
    DistanceTransform(dist, sw, shgt);
    std::vector<float> d((size_t)bw * bh);   // distance to the centre line in screen pixels
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            size_t i0 = (size_t)(y * S) * sw + (size_t)x * S;
            d[(size_t)y * bw + x] = (std::sqrt(dist[i0]) + std::sqrt(dist[i0 + 1]) + std::sqrt(dist[i0 + sw]) + std::sqrt(dist[i0 + sw + 1])) / (4.0f * S);
        }

    // tube coverage, shadows and a frosted copy of the picture behind the box
    std::vector<float> a((size_t)bw * bh);
    for (size_t i = 0; i < a.size(); ++i) a[i] = std::clamp(r + 0.5f - d[i], 0.0f, 1.0f);
    std::vector<float> sh = a, ao = a;
    BoxBlur(sh, bw, bh, std::max(3, (int)(r * 1.1f)));   // cast shadow
    BoxBlur(ao, bw, bh, std::max(4, (int)(r * 2.2f)));   // the picture darkens a little around the glass
    std::vector<float> fro[3];
    for (int c = 0; c < 3; ++c) {
        fro[c].resize((size_t)bw * bh);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
                fro[c][(size_t)y * bw + x] = p.city.d[((size_t)(p.oy + y) * W + p.ox + x) * 4 + c] / 255.0f;
        BoxBlur(fro[c], bw, bh, std::max(1, (int)(r * 0.3f)));
    }
    std::vector<float> env[3];   // very soft light of the scene, mirrored by the glass
    for (int c = 0; c < 3; ++c) { env[c] = fro[c]; BoxBlur(env[c], bw, bh, std::max(4, (int)(r * 3))); }
    auto sample = [&](const std::vector<float>& f, float fx, float fy) {
        fx = std::clamp(fx, 0.0f, (float)bw - 1.001f);
        fy = std::clamp(fy, 0.0f, (float)bh - 1.001f);
        int x0 = (int)fx, y0 = (int)fy;
        float tx = fx - x0, ty = fy - y0;
        size_t i = (size_t)y0 * bw + x0;
        return (f[i] * (1 - tx) + f[i + 1] * tx) * (1 - ty) + (f[i + bw] * (1 - tx) + f[i + bw + 1] * tx) * ty;
    };
    auto norm3 = [](float x, float y, float z, float o[3]) { float l = std::sqrt(x * x + y * y + z * z); o[0] = x / l; o[1] = y / l; o[2] = z / l; };
    float key[3], keyH[3], fill[3], fillH[3];
    norm3(-0.45f, -0.75f, 0.55f, key);               // key light from the upper left
    norm3(key[0], key[1], key[2] + 1.0f, keyH);      // half vector towards the viewer
    norm3(0.5f, 0.7f, 0.5f, fill);                   // weak light from the lower right
    norm3(fill[0], fill[1], fill[2] + 1.0f, fillH);
    float kl = std::sqrt(key[0] * key[0] + key[1] * key[1]);
    const float bend = r * 1.9f;                     // how far the tube bends the picture
    const float tint[3] = {1.0f, 0.92f, 0.82f};      // cool white glass (B, G, R)
    const float sdx = r * 0.35f, sdy = r * 0.9f;     // shadow falls down and a little to the right
    std::vector<float> glint((size_t)bw * bh, 0.0f);
    std::vector<float> out((size_t)bw * bh * 3);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            size_t i = (size_t)y * bw + x;
            const uint8_t* bg = p.city.d.data() + ((size_t)(p.oy + y) * W + p.ox + x) * 4;
            float al = a[i];
            float s = (sample(sh, x - sdx, y - sdy) * 0.55f + ao[i] * 0.25f) * (1 - al);
            float col[3];
            for (int c = 0; c < 3; ++c) col[c] = bg[c] / 255.0f * (1 - s);
            if (al > 0) {
                float u = std::clamp(d[i] / r, 0.0f, 1.0f), z = std::sqrt(std::max(0.0f, 1 - u * u));
                float gx = d[(size_t)y * bw + std::min(x + 1, bw - 1)] - d[(size_t)y * bw + std::max(x - 1, 0)];
                float gy = d[(size_t)std::min(y + 1, bh - 1) * bw + x] - d[(size_t)std::max(y - 1, 0) * bw + x];
                float gl = std::sqrt(gx * gx + gy * gy);
                float dx = gl > 1e-6f ? gx / gl : 0, dy = gl > 1e-6f ? gy / gl : 0;   // outward direction
                float nx = dx * u, ny = dy * u;                                      // surface normal (nx, ny, z)
                float kh = std::max(0.0f, nx * keyH[0] + ny * keyH[1] + z * keyH[2]);
                float fh = std::max(0.0f, nx * fillH[0] + ny * fillH[1] + z * fillH[2]);
                float fres = 0.04f + 0.96f * std::pow(1 - z, 3.0f);
                // light gathered on the inner lower edge, opposite the key light
                float away = std::max(0.0f, -(dx * key[0] + dy * key[1]) / kl);
                float caustic = std::exp(-std::pow((u - 0.72f) / 0.14f, 2.0f)) * away;
                float spark = std::pow(kh, 240.0f) * 1.4f;
                glint[i] = spark * al;
                for (int c = 0; c < 3; ++c) {
                    float k = bend * (c == 0 ? 1.07f : c == 2 ? 0.93f : 1.0f);   // slight colour fringe
                    float through = sample(fro[c], x - nx * k, y - ny * k);       // the picture, bent and flipped
                    float mirror = sample(env[c], x + dx * r * 3, y + dy * r * 3 - r * 2) * 1.5f + 0.18f;   // the scene's light
                    float v = through * (1 - g_helloLift) + tint[c] * g_helloLift;
                    v = v * (1 - fres * 0.75f) + mirror * fres * 0.75f;
                    v += std::pow(kh, 26.0f) * 0.35f * (0.6f + 0.4f * mirror) + spark + std::pow(fh, 20.0f) * 0.18f;
                    v += caustic * 0.30f * (0.5f + mirror);
                    v -= std::max(0.0f, dy) * u * 0.10f;
                    col[c] = col[c] * (1 - al) + std::clamp(v, 0.0f, 1.0f) * al;
                }
            }
            for (int c = 0; c < 3; ++c) out[i * 3 + c] = col[c];
        }
    // the brightest glints glow a little beyond the glass
    BoxBlur(glint, bw, bh, std::max(2, (int)(r * 0.7f)));
    p.glass.w = bw; p.glass.h = bh;
    p.glass.d.assign((size_t)bw * bh * 4, 255);
    for (size_t i = 0; i < (size_t)bw * bh; ++i)
        for (int c = 0; c < 3; ++c) {
            float v = out[i * 3 + c] + glint[i] * 0.9f * tint[c];
            p.glass.d[i * 4 + c] = (uint8_t)(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f);
        }
    return true;
}

static bool SavePng(IWICImagingFactory* wic, const std::wstring& file, const Px& px) {
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(wic->CreateStream(&st)) || FAILED(st->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&fr, nullptr)) || FAILED(fr->Initialize(nullptr)))
        return false;
    fr->SetSize(px.w, px.h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetPixelFormat(&fmt);
    fr->WritePixels(px.h, px.w * 4, (UINT)px.d.size(), (BYTE*)px.d.data());
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

// Developer: the finished boot screen as a picture, without showing anything.
bool HelloPng(const std::wstring& file) {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (!d2d || !dw || !wic) return false;
    int W = g.monitor.right - g.monitor.left, H = g.monitor.bottom - g.monitor.top;
    double t = NowSeconds();
    HelloPic p;
    if (!BuildHelloPicture(d2d.Get(), dw.Get(), wic.Get(), W, H, p)) return false;
    Log(L"hello picture built in %.0f ms", (NowSeconds() - t) * 1000);
    Px out = p.city;
    for (int y = 0; y < p.glass.h; ++y)
        memcpy(out.d.data() + ((size_t)(p.oy + y) * W + p.ox) * 4, p.glass.d.data() + (size_t)y * p.glass.w * 4, (size_t)p.glass.w * 4);
    return SavePng(wic.Get(), file, out);
}

static void HelloThread() {
    SetThreadDescription(GetCurrentThread(), L"QuasarOS boot screen");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = HelloProc;
        wc.hInstance = g.inst;
        wc.lpszClassName = L"QuasarOSHello";
        RegisterClassExW(&wc);
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        RECT m = mi.rcMonitor;
        int W = m.right - m.left, H = m.bottom - m.top;
        HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"QuasarOS",
                                    WS_POPUP, m.left, m.top, W, H, nullptr, nullptr, g.inst, nullptr);
        ComPtr<ID2D1Factory> d2d;
        ComPtr<IDWriteFactory> dw;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<ID2D1HwndRenderTarget> rt;
        ComPtr<ID2D1Bitmap> cityBmp, glassBmp;
        ComPtr<ID2D1Layer> layer;
        ComPtr<ID2D1LinearGradientBrush> pen;   // soft edge of the writing
        D2D1_RECT_F box{};   // glass text box on screen
        if (hwnd) {
            SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
            if (d2d) {
                D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE);
                rp.dpiX = rp.dpiY = 96;
                d2d->CreateHwndRenderTarget(rp, D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(W, H), D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS), &rt);
            }
            // black first, so the screen is covered at once
            if (rt) { rt->BeginDraw(); rt->Clear(D2D1::ColorF(0, 0, 0, 1)); rt->EndDraw(); }
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            double tc = NowSeconds();
            HelloPic pic;
            if (rt && wic && dw && BuildHelloPicture(d2d.Get(), dw.Get(), wic.Get(), W, H, pic)) {
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                rt->CreateBitmap(D2D1::SizeU(W, H), pic.city.d.data(), W * 4, bp, &cityBmp);
                if (pic.glass.w > 0) {
                    rt->CreateBitmap(D2D1::SizeU(pic.glass.w, pic.glass.h), pic.glass.d.data(), pic.glass.w * 4, bp, &glassBmp);
                    box = D2D1::RectF((float)pic.ox, (float)pic.oy, (float)(pic.ox + pic.glass.w), (float)(pic.oy + pic.glass.h));
                }
            }
            Log(L"boot screen shown (picture %.0f ms)", (NowSeconds() - tc) * 1000);
        }
        double t0 = NowSeconds(), fadeStart = 0, lastTop = 0;
        const double cityIn = 0.5, writeTime = 2.4, minTime = 3.6, fadeTime = 0.6, maxTime = 90;
        while (hwnd) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            double t = NowSeconds() - t0;
            if (rt && cityBmp) {
                rt->BeginDraw();
                float ci = (float)std::clamp(t / cityIn, 0.0, 1.0);
                rt->Clear(D2D1::ColorF(0, 0, 0, 1));
                rt->DrawBitmap(cityBmp.Get(), D2D1::RectF(0, 0, (float)W, (float)H), ci);
                if (glassBmp) {
                    if (!layer) rt->CreateLayer(nullptr, &layer);
                    if (!pen) {
                        D2D1_GRADIENT_STOP st[2] = {{0.0f, D2D1::ColorF(1, 1, 1, 1)}, {1.0f, D2D1::ColorF(1, 1, 1, 0)}};
                        ComPtr<ID2D1GradientStopCollection> sc;
                        rt->CreateGradientStopCollection(st, 2, &sc);
                        if (sc) rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(1, 0)), sc.Get(), &pen);
                    }
                    float p = (float)std::clamp((t - cityIn * 0.6) / writeTime, 0.0, 1.0);
                    p = 1 - (1 - p) * (1 - p) * (1 - p);   // ease out, like a pen slowing down
                    float soft = 140 * g.scale;
                    float edge = box.left + p * (box.right - box.left + soft);
                    if (layer && pen && edge > box.left) {
                        pen->SetStartPoint(D2D1::Point2F(edge - soft, 0));
                        pen->SetEndPoint(D2D1::Point2F(edge, 0));
                        rt->PushLayer(D2D1::LayerParameters(box, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), ci, pen.Get()), layer.Get());
                        rt->DrawBitmap(glassBmp.Get(), box);
                        rt->PopLayer();
                    }
                }
                rt->EndDraw();
            }
            if (t - lastTop > 0.5) {   // stay above everything that starts meanwhile
                lastTop = t;
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            if (fadeStart == 0 && ((g_helloReady && t >= minTime) || t >= maxTime)) fadeStart = t;
            if (fadeStart > 0) {
                double f = (t - fadeStart) / fadeTime;
                if (f >= 1) break;
                SetLayeredWindowAttributes(hwnd, 0, (BYTE)(255 * (1 - f)), LWA_ALPHA);
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
        }
        if (hwnd) DestroyWindow(hwnd);
        Log(L"boot screen closed");
    }
    CoUninitialize();
}

void HelloStart() { g_hello = std::thread(HelloThread); }

// Shell is ready: the boot screen finishes its writing, fades out and ends by itself.
void HelloFinish(bool wait) {
    g_helloReady = true;
    if (!g_hello.joinable()) return;
    if (wait) g_hello.join();
    else g_hello.detach();
}

} // namespace q
