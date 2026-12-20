// QuasarOS - reversible changes to Windows (taskbar, reserved space, pointers, wallpaper, lock screen).
#include "system.h"
#include "gfx.h"
#include "tray.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <exdisp.h>
#include <shlguid.h>
#include <thread>

namespace q { void HangBeat(); }

namespace q::sys {

static std::wstring BackupPath() { return g.dataDir + L"\\backup.ini"; }

static KeyFile LoadBackup() {
    KeyFile k;
    k.load(BackupPath());
    return k;
}
static void SaveBackup(const KeyFile& k) { k.save(BackupPath()); }
using BackupGuard = std::lock_guard<std::recursive_mutex>;

// Held while Windows is being restored (also by the watchdog process), so a new QuasarOS that
// starts right after a crash does not change Windows while the old one is being put back.
struct RestoreLock {
    HANDLE m = nullptr;
    explicit RestoreLock(DWORD waitMs) {
        m = CreateMutexW(nullptr, FALSE, L"Local\\QuasarOS.Restore");
        if (m && WaitForSingleObject(m, waitMs) == WAIT_TIMEOUT) { CloseHandle(m); m = nullptr; }
    }
    ~RestoreLock() { if (m) { ReleaseMutex(m); CloseHandle(m); } }
};

bool HasPendingBackup() { return GetFileAttributesW(BackupPath().c_str()) != INVALID_FILE_ATTRIBUTES; }

// ---- Taskbar --------------------------------------------------------------
// Explorer's taskbar (the menu bar icons have a window of the same class, tray.h).
static HWND Tray() { return tray::ExplorerTray(); }

static std::vector<HWND> SecondaryTrays() {
    std::vector<HWND> v;
    HWND h = nullptr;
    while ((h = FindWindowExW(nullptr, h, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) v.push_back(h);
    return v;
}

void HideTaskbar() {
    HWND tray = Tray();
    if (!tray) return;
    APPBARDATA abd{sizeof(abd)};
    abd.hWnd = tray;
    UINT st = (UINT)SHAppBarMessage(ABM_GETSTATE, &abd);
    {
        BackupGuard bg(BackupMutex());
        KeyFile k = LoadBackup();
        if (!k.has(L"taskbar.state")) {
            k.seti(L"taskbar.state", (int)st);
            SaveBackup(k);
        }
    }
    abd.lParam = ABS_AUTOHIDE | (st & ABS_ALWAYSONTOP);
    SHAppBarMessage(ABM_SETSTATE, &abd);
    // Explorer applies auto-hide asynchronously and shows the bar again while doing so;
    // keep hiding until it stays hidden.
    int stable = 0;
    for (int i = 0; i < 30 && stable < 4; ++i) {
        if (IsWindowVisible(tray)) { ShowWindow(tray, SW_HIDE); stable = 0; }
        else ++stable;
        for (HWND s : SecondaryTrays()) ShowWindow(s, SW_HIDE);
        Sleep(60);
        HangBeat();
    }
    Log(L"taskbar hidden (old state %u)", st);
}

void KeepTaskbarHidden() {
    HWND tray = Tray();
    if (tray && IsWindowVisible(tray)) ShowWindow(tray, SW_HIDE);
    for (HWND s : SecondaryTrays())
        if (IsWindowVisible(s)) ShowWindow(s, SW_HIDE);
}

void ShowTaskbar() {
    HWND tray = Tray();
    KeyFile k = LoadBackup();
    if (tray) {
        if (k.has(L"taskbar.state")) {
            APPBARDATA abd{sizeof(abd)};
            abd.hWnd = tray;
            abd.lParam = (LPARAM)k.geti(L"taskbar.state", 0);
            SHAppBarMessage(ABM_SETSTATE, &abd);
        }
        ShowWindow(tray, SW_SHOW);
        for (HWND s : SecondaryTrays()) ShowWindow(s, SW_SHOW);
    }
}

// ---- Appbars ------------------------------------------------------------
static HWND g_barTop = nullptr, g_barBottom = nullptr;
static int g_topH = 0, g_bottomH = 0;
static const UINT WM_Q_APPBAR = WM_APP + 10;

static LRESULT CALLBACK AppbarProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_Q_APPBAR) { OnAppbarMessage(h, wp, lp); return 0; }
    return DefWindowProcW(h, msg, wp, lp);
}

static void SetBarPos(HWND h, UINT edge, int height) {
    RECT m = g.monitor;
    APPBARDATA abd{sizeof(abd)};
    abd.hWnd = h;
    abd.uEdge = edge;
    abd.rc = m;
    if (edge == ABE_TOP) abd.rc.bottom = m.top + height;
    else abd.rc.top = m.bottom - height;
    SHAppBarMessage(ABM_QUERYPOS, &abd);
    if (edge == ABE_TOP) abd.rc.bottom = abd.rc.top + height;
    else abd.rc.top = abd.rc.bottom - height;
    SHAppBarMessage(ABM_SETPOS, &abd);
}

void RegisterAppbars(int topH, int bottomH) {
    static bool cls = false;
    if (!cls) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = AppbarProc;
        wc.hInstance = g.inst;
        wc.lpszClassName = L"QuasarOSAppBar";
        RegisterClassExW(&wc);
        cls = true;
    }
    g_topH = topH;
    g_bottomH = bottomH;
    auto make = [](HWND& h, const wchar_t* name) {
        if (h) return;
        h = CreateWindowExW(WS_EX_TOOLWINDOW, L"QuasarOSAppBar", name, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, g.inst, nullptr);
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = h;
        abd.uCallbackMessage = WM_Q_APPBAR;
        SHAppBarMessage(ABM_NEW, &abd);
    };
    make(g_barTop, L"QuasarOS Menu Bar Space");
    make(g_barBottom, L"QuasarOS Dock Space");
    {
        // Remember the handles so the watchdog can release the space if this process dies.
        BackupGuard bg(BackupMutex());
        KeyFile k = LoadBackup();
        k.set(L"appbar.top", std::to_wstring((uintptr_t)g_barTop));
        k.set(L"appbar.bottom", std::to_wstring((uintptr_t)g_barBottom));
        SaveBackup(k);
    }
    SetBarPos(g_barTop, ABE_TOP, topH);
    SetBarPos(g_barBottom, ABE_BOTTOM, bottomH);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    Log(L"appbars set, work area %d,%d-%d,%d", wa.left, wa.top, wa.right, wa.bottom);
}

bool WorkAreaReserved() {
    if (!g_barTop || !g_barBottom) return true;   // nothing registered, nothing to keep
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromRect(&g.monitor, MONITOR_DEFAULTTOPRIMARY), &mi)) return true;
    // Other appbars (a visible taskbar) may take more space, never less.
    return mi.rcWork.top >= mi.rcMonitor.top + g_topH - 1 && mi.rcWork.bottom <= mi.rcMonitor.bottom - g_bottomH + 1;
}

void UnregisterAppbars() {
    for (HWND* h : {&g_barTop, &g_barBottom}) {
        if (!*h) continue;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = *h;
        SHAppBarMessage(ABM_REMOVE, &abd);
        DestroyWindow(*h);
        *h = nullptr;
    }
}

void OnAppbarMessage(HWND h, WPARAM wp, LPARAM lp) {
    switch (wp) {
    case ABN_POSCHANGED:
        if (h == g_barTop) SetBarPos(h, ABE_TOP, g_topH);
        if (h == g_barBottom) SetBarPos(h, ABE_BOTTOM, g_bottomH);
        break;
    case ABN_FULLSCREENAPP:
        if (g.mainWnd) PostMessageW(g.mainWnd, WM_APP + 11, (WPARAM)(lp != 0), 0);
        break;
    }
}

// ---- Minimise animation ---------------------------------------------------
void DisableMinAnimate() {
    ANIMATIONINFO ai{sizeof(ai)};
    if (!SystemParametersInfoW(SPI_GETANIMATION, sizeof(ai), &ai, 0)) return;
    {
        BackupGuard bg(BackupMutex());
        KeyFile k = LoadBackup();
        if (!k.has(L"minanim")) { k.seti(L"minanim", ai.iMinAnimate); SaveBackup(k); }
    }
    if (ai.iMinAnimate) {
        ai.iMinAnimate = 0;
        SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, SPIF_SENDCHANGE);
    }
}

void RestoreMinAnimate() {
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    if (!k.has(L"minanim")) return;
    ANIMATIONINFO ai{sizeof(ai)};
    ai.iMinAnimate = k.geti(L"minanim", 1);
    SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, SPIF_SENDCHANGE);
    k.erase(L"minanim");
    SaveBackup(k);
}

// ---- Rendering helpers ------------------------------------------------------
// Renders with the shared D2D context into BGRA pixels (straight alpha).
static bool RenderPixels(int w, int h, const std::function<void(ID2D1DeviceContext*)>& fn, std::vector<uint8_t>& out) {
    if (!gfx.dc) return false;
    GpuLock lock;
    auto* dc = gfx.dc.Get();
    D2D1_BITMAP_PROPERTIES1 tp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1Bitmap1> target, cpu;
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &tp, &target))) return false;
    D2D1_BITMAP_PROPERTIES1 cp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &cp, &cpu))) return false;
    dc->SetTarget(target.Get());
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    fn(dc);
    dc->EndDraw();
    dc->SetTarget(nullptr);
    D2D1_POINT_2U p0{0, 0};
    D2D1_RECT_U all{0, 0, (UINT32)w, (UINT32)h};
    cpu->CopyFromBitmap(&p0, target.Get(), &all);
    D2D1_MAPPED_RECT mr{};
    if (FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &mr))) return false;
    out.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(out.data() + (size_t)y * w * 4, mr.bits + (size_t)y * mr.pitch, (size_t)w * 4);
    cpu->Unmap();
    // un-premultiply for icons/cursors
    for (size_t i = 0; i < out.size(); i += 4) {
        uint8_t a = out[i + 3];
        if (a && a < 255)
            for (int c = 0; c < 3; ++c) out[i + c] = (uint8_t)std::min(255, out[i + c] * 255 / a);
    }
    return true;
}

static HICON IconFromPixels(const std::vector<uint8_t>& px, int w, int h, bool cursor, int hx, int hy) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = w;
    bi.bV5Height = -h;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC sdc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(sdc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, sdc);
    if (!color) return nullptr;
    memcpy(bits, px.data(), px.size());
    HBITMAP mask = CreateBitmap(w, h, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = cursor ? FALSE : TRUE;
    ii.xHotspot = hx;
    ii.yHotspot = hy;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return ic;
}

HICON MakeLogoIcon(int size) {
    std::vector<uint8_t> px;
    float s = (float)size;
    bool ok = RenderPixels(size, size, [&](ID2D1DeviceContext* dc) {
        FillSquircle(dc, D2D1::RectF(0, 0, s, s), s * 0.225f, Hex(0x1C1C1E));
        D2D1_MATRIX_3X2_F old;
        dc->GetTransform(&old);
        auto* b = Brush(dc, Rgba(1, 1, 1, 1));
        dc->SetTransform(D2D1::Matrix3x2F::Rotation(-28.0f, D2D1::Point2F(s / 2, s / 2)));
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(s / 2, s / 2), s * 0.36f, s * 0.15f), b, std::max(1.0f, s * 0.06f));
        dc->SetTransform(old);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(s / 2, s / 2), s * 0.17f, s * 0.17f), b);
    }, px);
    return ok ? IconFromPixels(px, size, size, false, 0, 0) : nullptr;
}

// ---- Cursors --------------------------------------------------------------
static int CursorBaseSize() {
    DWORD v = 32, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Cursors", L"CursorBaseSize", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
        v = 32;
    return (int)v;
}

static ComPtr<ID2D1PathGeometry> Poly(const std::vector<D2D1_POINT_2F>& pts) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> s;
    p->Open(&s);
    s->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i = 1; i < pts.size(); ++i) s->AddLine(pts[i]);
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    return p;
}

static HCURSOR MakeArrow(float grow = 1.0f) {
    int size = (int)std::lround(CursorBaseSize() * g.scale * grow);
    float k = size / 32.0f;
    std::vector<uint8_t> px;
    std::vector<D2D1_POINT_2F> pts = {{4, 3}, {4, 23.5f}, {8.9f, 18.9f}, {12.4f, 26.6f}, {15.6f, 25.2f}, {12.2f, 17.7f}, {18.6f, 17.7f}};
    for (auto& p : pts) { p.x *= k; p.y *= k; }
    bool ok = RenderPixels(size, size, [&](ID2D1DeviceContext* dc) {
        // Created here, under the GPU lock: the Direct2D factory is single-threaded.
        ComPtr<ID2D1StrokeStyle> round;
        gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                               D2D1_LINE_JOIN_ROUND), nullptr, 0, &round);
        auto shape = Poly(pts);
        // soft shadow
        dc->SetTransform(D2D1::Matrix3x2F::Translation(0.4f * k, 1.1f * k));
        dc->DrawGeometry(shape.Get(), Brush(dc, Rgba(0, 0, 0, 0.16f)), 4.2f * k, round.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->DrawGeometry(shape.Get(), Brush(dc, Rgba(1, 1, 1, 1)), 2.6f * k, round.Get());
        dc->FillGeometry(shape.Get(), Brush(dc, Rgba(0, 0, 0, 1)));
    }, px);
    return ok ? (HCURSOR)IconFromPixels(px, size, size, true, (int)(4 * k), (int)(3 * k)) : nullptr;
}

static HCURSOR MakeIBeam() {
    int size = (int)std::lround(CursorBaseSize() * g.scale);
    float k = size / 32.0f;
    std::vector<uint8_t> px;
    bool ok = RenderPixels(size, size, [&](ID2D1DeviceContext* dc) {
        ComPtr<ID2D1StrokeStyle> round;
        gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                               D2D1_LINE_JOIN_ROUND), nullptr, 0, &round);
        auto drawBeam = [&](const D2D1_COLOR_F& c, float wdt) {
            auto* b = Brush(dc, c);
            float cx = 16 * k;
            dc->DrawLine(D2D1::Point2F(cx, 8 * k), D2D1::Point2F(cx, 24 * k), b, wdt, round.Get());
            dc->DrawLine(D2D1::Point2F(cx - 3.2f * k, 6.5f * k), D2D1::Point2F(cx, 8 * k), b, wdt, round.Get());
            dc->DrawLine(D2D1::Point2F(cx + 3.2f * k, 6.5f * k), D2D1::Point2F(cx, 8 * k), b, wdt, round.Get());
            dc->DrawLine(D2D1::Point2F(cx - 3.2f * k, 25.5f * k), D2D1::Point2F(cx, 24 * k), b, wdt, round.Get());
            dc->DrawLine(D2D1::Point2F(cx + 3.2f * k, 25.5f * k), D2D1::Point2F(cx, 24 * k), b, wdt, round.Get());
        };
        drawBeam(Rgba(1, 1, 1, 1), 3.6f * k);
        drawBeam(Rgba(0, 0, 0, 1), 1.5f * k);
    }, px);
    return ok ? (HCURSOR)IconFromPixels(px, size, size, true, (int)(16 * k), (int)(16 * k)) : nullptr;
}

// Shake to find the pointer: the Mac arrow at k times its size (k = 1: normal again).
void SetArrowScale(float k) {
    HCURSOR arrow = MakeArrow(std::clamp(k, 1.0f, 4.0f));
    if (!arrow) return;
    SetSystemCursor(CopyCursor(arrow), 32512 /*OCR_NORMAL*/);
    DestroyCursor(arrow);
}

void ApplyCursors() {
    HCURSOR arrow = MakeArrow();
    HCURSOR beam = MakeIBeam();
    if (arrow) {
        BackupGuard bg(BackupMutex());
        KeyFile k = LoadBackup();
        k.seti(L"cursors", 1);
        SaveBackup(k);
        SetSystemCursor(CopyCursor(arrow), 32512 /*OCR_NORMAL*/);
        DestroyCursor(arrow);
    }
    if (beam) {
        SetSystemCursor(CopyCursor(beam), 32513 /*OCR_IBEAM*/);
        DestroyCursor(beam);
    }
}

void RestoreCursors() {
    // Reloads the user's cursor scheme from the registry (SetSystemCursor never touched it).
    SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
}

// ---- Wallpaper ----------------------------------------------------------
static float Smooth(float e0, float e1, float x) {
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

static bool RenderWallpaper(const std::wstring& path, int W, int H, bool dark) {
    std::vector<uint8_t> px((size_t)W * H * 4);
    struct Band { float y, amp, freq, phase, amp2, freq2, phase2, soft; float r, g, b, a; };
    // Soft layered waves, back to front.
    std::vector<Band> bands = dark ? std::vector<Band>{
        {0.30f, 0.06f, 1.3f, 0.4f, 0.025f, 3.1f, 1.0f, 0.10f, 0.10f, 0.20f, 0.45f, 0.85f},
        {0.45f, 0.07f, 1.0f, 2.1f, 0.03f, 2.6f, 0.2f, 0.08f, 0.16f, 0.30f, 0.62f, 0.80f},
        {0.60f, 0.06f, 1.5f, 4.0f, 0.02f, 3.4f, 2.0f, 0.07f, 0.22f, 0.18f, 0.55f, 0.75f},
        {0.76f, 0.05f, 1.1f, 1.3f, 0.025f, 2.8f, 0.7f, 0.06f, 0.08f, 0.12f, 0.32f, 0.85f},
    } : std::vector<Band>{
        {0.30f, 0.06f, 1.3f, 0.4f, 0.025f, 3.1f, 1.0f, 0.10f, 0.62f, 0.78f, 0.97f, 0.85f},
        {0.45f, 0.07f, 1.0f, 2.1f, 0.03f, 2.6f, 0.2f, 0.08f, 0.45f, 0.66f, 0.95f, 0.80f},
        {0.60f, 0.06f, 1.5f, 4.0f, 0.02f, 3.4f, 2.0f, 0.07f, 0.55f, 0.50f, 0.92f, 0.75f},
        {0.76f, 0.05f, 1.1f, 1.3f, 0.025f, 2.8f, 0.7f, 0.06f, 0.24f, 0.42f, 0.86f, 0.85f},
    };
    float top[3] = {dark ? 0.03f : 0.86f, dark ? 0.06f : 0.92f, dark ? 0.14f : 0.99f};
    float bot[3] = {dark ? 0.02f : 0.55f, dark ? 0.04f : 0.70f, dark ? 0.10f : 0.95f};
    uint32_t seed = 12345;
    for (int y = 0; y < H; ++y) {
        float fy = (float)y / H;
        for (int x = 0; x < W; ++x) {
            float fx = (float)x / W;
            float c[3];
            for (int i = 0; i < 3; ++i) c[i] = top[i] + (bot[i] - top[i]) * fy;
            for (auto& b : bands) {
                float yb = b.y + b.amp * std::sin(fx * 6.2832f * b.freq * 0.5f + b.phase) + b.amp2 * std::sin(fx * 6.2832f * b.freq2 * 0.5f + b.phase2);
                float a = Smooth(-b.soft * 0.2f, b.soft, fy - yb) * b.a;
                // a faint bright rim along the crest of each wave
                float rim = std::exp(-std::fabs(fy - yb) / 0.004f) * 0.18f;
                float bc[3] = {b.r, b.g, b.b};
                for (int i = 0; i < 3; ++i) c[i] = c[i] * (1 - a) + bc[i] * a + rim * (dark ? 0.5f : 1.0f);
            }
            seed = seed * 1664525u + 1013904223u;
            float n = ((seed >> 8) & 255) / 255.0f - 0.5f;   // grain against banding
            uint8_t* p = px.data() + ((size_t)y * W + x) * 4;
            for (int i = 0; i < 3; ++i) {
                float v = std::clamp(c[i] + n / 255.0f * 1.5f, 0.0f, 1.0f);
                p[2 - i] = (uint8_t)(v * 255.0f + 0.5f);
            }
            p[3] = 255;
        }
    }
    return SavePng(path, px.data(), W, H, W * 4);
}

static std::wstring WallpaperFile(int pick = -1);

void ApplyWallpaper() {
    ComPtr<IDesktopWallpaper> dw;
    if (FAILED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) return;
    DESKTOP_SLIDESHOW_STATE ss = (DESKTOP_SLIDESHOW_STATE)0;
    if (SUCCEEDED(dw->GetStatus(&ss)) && (ss & DSS_SLIDESHOW)) { Log(L"wallpaper: slideshow active, left alone"); return; }
    UINT count = 0;
    dw->GetMonitorDevicePathCount(&count);
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    bool haveBackup = k.has(L"wallpaper.count");
    std::vector<std::pair<std::wstring, std::wstring>> mons;
    for (UINT i = 0; i < count; ++i) {
        PWSTR id = nullptr, path = nullptr;
        if (FAILED(dw->GetMonitorDevicePathAt(i, &id)) || !id) continue;
        std::wstring p;
        if (SUCCEEDED(dw->GetWallpaper(id, &path)) && path) { p = path; CoTaskMemFree(path); }
        std::wstring lp = ToLower(p);
        if (lp.find(L"irisservice") != std::wstring::npos || lp.find(L"spotlight") != std::wstring::npos) {
            Log(L"wallpaper: Windows Spotlight active, left alone");
            CoTaskMemFree(id);
            return;
        }
        mons.push_back({id, p});
        CoTaskMemFree(id);
    }
    // If our own picture is already set (kept from the last session without a backup), the
    // user's picture is still in the registry value: never record ours as the original.
    for (auto& m : mons) {
        if (ToLower(m.second).find(ToLower(g.dataDir + L"\\wallpaper-")) == 0) {
            wchar_t reg[MAX_PATH] = {};
            DWORD sz = sizeof(reg);
            RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"Wallpaper", RRF_RT_REG_SZ, nullptr, reg, &sz);
            std::wstring r = reg;
            if (!r.empty() && ToLower(r).find(ToLower(g.dataDir + L"\\wallpaper-")) != 0) m.second = r;
            Log(L"wallpaper: ours was still set, original from the registry: %s", r.c_str());
        }
        Log(L"wallpaper: current %s (backup %d)", m.second.c_str(), haveBackup);
    }
    if (!haveBackup) {
        // Also keep a copy of the picture Windows shows right now: the original file may be moved
        // or deleted later, or not be reachable at all.
        bool oursNow = !mons.empty() && ToLower(mons[0].second).find(ToLower(g.dataDir + L"\\wallpaper-")) == 0;
        PWSTR rd = nullptr;
        if (!oursNow && SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &rd))) {
            std::wstring tw = std::wstring(rd) + L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper";
            std::wstring copy = g.dataDir + L"\\original-wallpaper.jpg";
            if (CopyFileW(tw.c_str(), copy.c_str(), FALSE)) k.set(L"wallpaper.copy", copy);
            CoTaskMemFree(rd);
        }
        DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
        dw->GetPosition(&pos);
        k.seti(L"wallpaper.count", (int)mons.size());
        k.seti(L"wallpaper.pos", (int)pos);
        for (size_t i = 0; i < mons.size(); ++i) {
            k.set(L"wallpaper.id." + std::to_wstring(i), mons[i].first);
            k.set(L"wallpaper.path." + std::to_wstring(i), mons[i].second);
        }
        SaveBackup(k);
    }
    std::wstring file = WallpaperFile();
    dw->SetPosition(DWPOS_FILL);
    HRESULT hr = dw->SetWallpaper(nullptr, file.c_str());
    Log(L"wallpaper set 0x%08X", hr);
}

void RestoreWallpaper() {
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    if (!k.has(L"wallpaper.count")) return;
    ComPtr<IDesktopWallpaper> dw;
    if (FAILED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) return;
    dw->SetPosition((DESKTOP_WALLPAPER_POSITION)k.geti(L"wallpaper.pos", DWPOS_FILL));
    int n = k.geti(L"wallpaper.count", 0);
    for (int i = 0; i < n; ++i) {
        std::wstring id = k.get(L"wallpaper.id." + std::to_wstring(i));
        std::wstring p = k.get(L"wallpaper.path." + std::to_wstring(i));
        // The original file can be gone: then use the copy made when QuasarOS started.
        // An empty path was a solid colour: it stays a solid colour.
        std::wstring copy = k.get(L"wallpaper.copy");
        if (!p.empty() && GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES && !copy.empty() &&
            GetFileAttributesW(copy.c_str()) != INVALID_FILE_ATTRIBUTES)
            p = copy;
        HRESULT hr = dw->SetWallpaper(id.c_str(), p.c_str());
        // Monitor IDs can change after a restart: then set the picture for every monitor.
        if (FAILED(hr)) hr = dw->SetWallpaper(nullptr, p.c_str());
        Log(L"wallpaper restored: %s (0x%08X)", p.c_str(), hr);
    }
}

// ---- Lock screen ----------------------------------------------------------
bool ApplyLockScreenPicture(const std::wstring& picture);
void RestoreLockScreenPicture();

// The QuasarOS pictures since 2.6.1 (res\\wallpaper1..7.jpg, built into QuasarOS.exe, so the in-app
// update brings them too). Scaled once to cover the screen and kept as PNG in the data folder.
const int kWallpapers = 7;
static bool WriteBuiltInWallpaper(const std::wstring& path, int pick, int W, int H) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1001 + pick), RT_RCDATA);
    HGLOBAL hg = r ? LoadResource(nullptr, r) : nullptr;
    const BYTE* data = hg ? (const BYTE*)LockResource(hg) : nullptr;
    DWORD size = r ? SizeofResource(nullptr, r) : 0;
    if (!data || !size || W <= 0 || H <= 0) return false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICBitmapScaler> sc;
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICFormatConverter> cv;
    UINT iw = 0, ih = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateStream(&st)) || FAILED(st->InitializeFromMemory((BYTE*)data, size)) ||
        FAILED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr)) || FAILED(fr->GetSize(&iw, &ih)) || !iw || !ih)
        return false;
    // cover the screen, centred
    float k = std::max((float)W / iw, (float)H / ih);
    UINT sw = std::max<UINT>(W, (UINT)std::ceil(iw * k)), sh = std::max<UINT>(H, (UINT)std::ceil(ih * k));
    WICRect rc{(INT)(sw - W) / 2, (INT)(sh - H) / 2, W, H};
    if (FAILED(wic->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(fr.Get(), sw, sh, WICBitmapInterpolationModeHighQualityCubic)) ||
        FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(sc.Get(), &rc)) || FAILED(wic->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(clip.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<uint8_t> px((size_t)W * H * 4);
    if (FAILED(cv->CopyPixels(nullptr, W * 4, (UINT)px.size(), px.data()))) return false;
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    return SavePng(path, px.data(), W, H, W * 4);
}

// Dynamic wallpaper (3.0): the picture's light follows the time of day. 0 dawn, 1 morning, 2 day,
// 3 evening, 4 night.
int DynamicSlot() {
    int forced = SettingI(L"wallpaperSlotTest", -1);   // tests only
    if (forced >= 0 && forced <= 4) return forced;
    SYSTEMTIME st;
    GetLocalTime(&st);
    float h = st.wHour + st.wMinute / 60.0f;
    if (h >= 5 && h < 7) return 0;
    if (h >= 7 && h < 10) return 1;
    if (h >= 10 && h < 16.5f) return 2;
    if (h >= 16.5f && h < 19.5f) return 3;
    return 4;
}

static bool WriteDynamicVariant(const std::wstring& base, const std::wstring& out, int slot) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICFormatConverter> cv;
    UINT W = 0, H = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(base.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr)) || FAILED(fr->GetSize(&W, &H)) || FAILED(wic->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<uint8_t> px((size_t)W * H * 4);
    if (FAILED(cv->CopyPixels(nullptr, W * 4, (UINT)px.size(), px.data()))) return false;
    // colour grade per time of day: gain per channel, overall light, saturation, a warm or cool lift
    struct Grade { float r, g, b, light, sat, lr, lg, lb; };
    static const Grade kG[5] = {
        {1.02f, 0.88f, 0.84f, 0.80f, 0.85f, 18, 8, 10},    // dawn: soft rose
        {1.04f, 1.00f, 0.95f, 1.02f, 1.00f, 6, 4, 0},      // morning: fresh and warm
        {1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 0, 0, 0},      // day: as it is
        {1.10f, 0.90f, 0.72f, 0.90f, 1.05f, 14, 4, 0},     // evening: golden
        {0.55f, 0.62f, 0.86f, 0.52f, 0.70f, 0, 2, 10},     // night: dark blue
    };
    const Grade& gr = kG[std::clamp(slot, 0, 4)];
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        float b = px[i], gch = px[i + 1], r = px[i + 2];
        float y = 0.299f * r + 0.587f * gch + 0.114f * b;
        r = y + (r - y) * gr.sat; gch = y + (gch - y) * gr.sat; b = y + (b - y) * gr.sat;
        r = r * gr.r * gr.light + gr.lr; gch = gch * gr.g * gr.light + gr.lg; b = b * gr.b * gr.light + gr.lb;
        px[i] = (uint8_t)std::clamp(b, 0.0f, 255.0f);
        px[i + 1] = (uint8_t)std::clamp(gch, 0.0f, 255.0f);
        px[i + 2] = (uint8_t)std::clamp(r, 0.0f, 255.0f);
        px[i + 3] = 255;
    }
    return SavePng(out, px.data(), W, H, W * 4);
}

// pick: 0..6 (setting wallpaperPick); -1 the chosen one (with the dynamic light when it is on)
static std::wstring WallpaperFile(int pick) {
    int W = g.monitor.right - g.monitor.left, H = g.monitor.bottom - g.monitor.top;
    bool current = pick < 0;
    if (pick < 0) pick = std::clamp(SettingI(L"wallpaperPick", 0), 0, kWallpapers - 1);
    std::wstring file = g.dataDir + L"\\wallpaper-2.6-" + std::to_wstring(pick + 1) + L"-" + std::to_wstring(W) + L"x" + std::to_wstring(H) + L".png";
    if (GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES || WriteBuiltInWallpaper(file, pick, W, H)) {
        int slot = DynamicSlot();
        if (current && SettingI(L"wallpaperDynamic", 0) && slot != 2) {
            std::wstring dyn = g.dataDir + L"\\wallpaper-3.0-" + std::to_wstring(pick + 1) + L"-t" + std::to_wstring(slot) + L"-" + std::to_wstring(W) + L"x" + std::to_wstring(H) + L".png";
            if (GetFileAttributesW(dyn.c_str()) != INVALID_FILE_ATTRIBUTES || WriteDynamicVariant(file, dyn, slot)) return dyn;
        }
        return file;
    }
    // without the built-in picture: the drawn waves of earlier versions
    file = g.dataDir + (g.dark ? L"\\wallpaper-dark.png" : L"\\wallpaper-light.png");
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) RenderWallpaper(file, W, H, g.dark);
    return file;
}

bool ApplyLockScreen() { return ApplyLockScreenPicture(WallpaperFile()); }
void RestoreLockScreen() { RestoreLockScreenPicture(); }

static void ForgetBackupKeys(const wchar_t* prefix) {
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    std::wstring p = prefix;
    for (auto it = k.kv.begin(); it != k.kv.end();) {
        if (it->first.compare(0, p.size(), p) == 0) it = k.kv.erase(it);
        else ++it;
    }
    SaveBackup(k);
}

void DisableCursors() { RestoreCursors(); ForgetBackupKeys(L"cursors"); }
void DisableWallpaper() { RestoreWallpaper(); ForgetBackupKeys(L"wallpaper."); }
void DisableLockScreen() { RestoreLockScreen(); ForgetBackupKeys(L"lock."); }

std::wstring QuasarWallpaperFile(int pick) { return WallpaperFile(pick); }
int QuasarWallpaperCount() { return kWallpapers; }

std::wstring OriginalWallpaperPath() {
    KeyFile k = LoadBackup();
    std::wstring p = k.get(L"wallpaper.path.0");
    if (!p.empty()) return p;
    wchar_t buf[MAX_PATH] = {};
    SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, buf, 0);
    return buf;
}

// ---- Lock screen before sign-in --------------------------------------------
static const wchar_t* kCspKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PersonalizationCSP";

// Runs elevated. Values that were there before QuasarOS (for example set by an organisation) are
// kept in %ProgramData%\QuasarOS\csp-backup.ini and put back when the picture is switched off.
int RunSystemLockScreen(const std::wstring& arg) {
    HKEY k;
    wchar_t pd[MAX_PATH];
    ExpandEnvironmentStringsW(L"%ProgramData%\\QuasarOS", pd, MAX_PATH);
    std::wstring backup = std::wstring(pd) + L"\\csp-backup.ini";
    const wchar_t* names[] = {L"LockScreenImagePath", L"LockScreenImageUrl", L"LockScreenImageStatus"};
    if (arg == L"off") {
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kCspKey, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            for (const wchar_t* v : names) RegDeleteValueW(k, v);
            KeyFile old;
            if (old.load(backup)) {
                for (const wchar_t* v : {L"LockScreenImagePath", L"LockScreenImageUrl"}) {
                    std::wstring val = old.get(v);
                    if (!val.empty()) RegSetValueExW(k, v, 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
                }
                if (old.has(L"LockScreenImageStatus")) {
                    DWORD st = (DWORD)old.geti(L"LockScreenImageStatus", 0);
                    RegSetValueExW(k, L"LockScreenImageStatus", 0, REG_DWORD, (const BYTE*)&st, sizeof(st));
                }
                DeleteFileW(backup.c_str());
            }
            RegCloseKey(k);
        }
        return 0;
    }
    CreateDirectoryW(pd, nullptr);
    std::wstring dst = std::wstring(pd) + L"\\lockscreen.png";
    // Keep values that are not ours, once.
    if (GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES &&
        RegOpenKeyExW(HKEY_LOCAL_MACHINE, kCspKey, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        wchar_t path[1024] = {};
        DWORD sz = sizeof(path);
        bool foreign = RegGetValueW(k, nullptr, L"LockScreenImagePath", RRF_RT_REG_SZ, nullptr, path, &sz) == ERROR_SUCCESS &&
                       _wcsicmp(path, dst.c_str()) != 0;
        if (foreign) {
            KeyFile old;
            old.set(L"LockScreenImagePath", path);
            wchar_t url[1024] = {};
            sz = sizeof(url);
            if (RegGetValueW(k, nullptr, L"LockScreenImageUrl", RRF_RT_REG_SZ, nullptr, url, &sz) == ERROR_SUCCESS) old.set(L"LockScreenImageUrl", url);
            DWORD st = 0;
            sz = sizeof(st);
            if (RegGetValueW(k, nullptr, L"LockScreenImageStatus", RRF_RT_REG_DWORD, nullptr, &st, &sz) == ERROR_SUCCESS) old.seti(L"LockScreenImageStatus", (int)st);
            old.save(backup);
        }
        RegCloseKey(k);
    }
    if (!CopyFileW(arg.c_str(), dst.c_str(), FALSE)) return 2;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kCspKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return 3;
    DWORD bytes = (DWORD)((dst.size() + 1) * sizeof(wchar_t));
    RegSetValueExW(k, L"LockScreenImagePath", 0, REG_SZ, (const BYTE*)dst.c_str(), bytes);
    RegSetValueExW(k, L"LockScreenImageUrl", 0, REG_SZ, (const BYTE*)dst.c_str(), bytes);
    DWORD one = 1;
    RegSetValueExW(k, L"LockScreenImageStatus", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
    RegCloseKey(k);
    return 0;
}

void SetSystemLockScreen(bool on) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring args = L"--system-lockscreen " + (on ? L"\"" + WallpaperFile() + L"\"" : std::wstring(L"off"));
    SHELLEXECUTEINFOW si{sizeof(si)};
    si.lpVerb = L"runas";
    si.lpFile = exe;
    si.lpParameters = args.c_str();
    si.nShow = SW_HIDE;
    BOOL ok = ShellExecuteExW(&si);
    Log(L"system lock screen %d: %s", on, ok ? L"started (UAC)" : L"cancelled");
}

// ---- Explorer's desktop icons (hidden while the Mac desktop runs) ------------
void NoteDesktopIconsHidden(bool on) {
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    if (on) k.seti(L"deskicons.hidden", 1);
    else k.erase(L"deskicons.hidden");
    SaveBackup(k);
}

void ShowExplorerDesktopIcons() {
    HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        ComPtr<IShellWindows> sw;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&sw)))) {
            VARIANT loc{}, empty{};
            loc.vt = VT_I4;
            loc.lVal = CSIDL_DESKTOP;
            long hw = 0;
            ComPtr<IDispatch> disp;
            ComPtr<IServiceProvider> sp;
            ComPtr<IShellBrowser> sb;
            ComPtr<IShellView> sv;
            ComPtr<IFolderView2> fv;
            if (sw->FindWindowSW(&loc, &empty, SWC_DESKTOP, &hw, SWFO_NEEDDISPATCH, &disp) == S_OK && disp &&
                SUCCEEDED(disp.As(&sp)) && SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&sb))) &&
                SUCCEEDED(sb->QueryActiveShellView(&sv)) && SUCCEEDED(sv.As(&fv))) {
                HRESULT hr = fv->SetCurrentFolderFlags(FWF_NOICONS, 0);
                Log(L"explorer desktop icons shown again: 0x%08X", hr);
            }
        }
    }
    if (SUCCEEDED(ci)) CoUninitialize();
}

// ---- Backup orchestration -------------------------------------------------
void PrepareBackup() {
    RestoreLock rl(15000);   // a watchdog may still be restoring after a crash
    if (!HasPendingBackup()) return;
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    if (k.geti(L"persist", 0)) {
        // Kept on purpose at the last sign-out: the backup still holds the original pictures.
        k.erase(L"persist");
        SaveBackup(k);
        Log(L"look kept from the last session");
        return;
    }
    Log(L"found backup from an unclean exit, restoring first");
    RestoreAll();
}

void KeepLookForNextSession() {
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    for (const wchar_t* key : {L"appbar.top", L"appbar.bottom"}) {
        if (!k.has(key)) continue;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = (HWND)(uintptr_t)_wcstoui64(k.get(key).c_str(), nullptr, 10);
        if (abd.hWnd) SHAppBarMessage(ABM_REMOVE, &abd);
        k.erase(key);
    }
    // The taskbar stays on auto-hide (taskbar.state keeps the original for a real quit), so no
    // Windows taskbar shows up at sign-in before the Dock is there.
    if (k.has(L"cursors")) { RestoreCursors(); k.erase(L"cursors"); }
    if (k.has(L"deskicons.hidden")) { ShowExplorerDesktopIcons(); k.erase(L"deskicons.hidden"); }
    if (k.has(L"minanim")) {
        ANIMATIONINFO ai{sizeof(ai)};
        ai.iMinAnimate = k.geti(L"minanim", 1);
        SystemParametersInfoW(SPI_SETANIMATION, sizeof(ai), &ai, SPIF_SENDCHANGE);
        k.erase(L"minanim");
    }
    bool keep = k.has(L"wallpaper.count") || k.has(L"lock.changed") || k.has(L"taskbar.state");
    if (keep) {
        k.seti(L"persist", 1);
        SaveBackup(k);
    } else {
        DeleteFileW(BackupPath().c_str());
    }
    Log(L"session end: look kept for the next sign-in (wallpaper, lock screen, hidden taskbar)");
}

void RestoreAll() {
    RestoreLock rl(15000);
    BackupGuard bg(BackupMutex());
    KeyFile k = LoadBackup();
    for (const wchar_t* key : {L"appbar.top", L"appbar.bottom"}) {
        if (!k.has(key)) continue;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = (HWND)(uintptr_t)_wcstoui64(k.get(key).c_str(), nullptr, 10);
        if (abd.hWnd) SHAppBarMessage(ABM_REMOVE, &abd);
    }
    ShowTaskbar();
    if (k.has(L"cursors")) RestoreCursors();
    if (k.has(L"minanim")) RestoreMinAnimate();
    if (k.has(L"deskicons.hidden")) ShowExplorerDesktopIcons();
    RestoreWallpaper();
    RestoreLockScreen();
    DeleteFileW(BackupPath().c_str());
    Log(L"restore complete");
}

// ---- Watchdog -----------------------------------------------------------
static HANDLE g_watchdog = nullptr;

void StartWatchdog() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --watchdog " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        g_watchdog = pi.hProcess;
        Log(L"watchdog started pid %u", pi.dwProcessId);
    }
}

void StopWatchdog() {
    if (g_watchdog) { CloseHandle(g_watchdog); g_watchdog = nullptr; }
}

// ---- Fullscreen -----------------------------------------------------------
bool IsFullscreenWindow(HWND h, bool maximizedToo) {
    if (!h || !IsWindowVisible(h)) return false;
    // A maximized window normally stops at the space kept free for the menu bar and the Dock, so
    // it is not fullscreen. One that covers the whole screen anyway (the app ignores the reserved
    // space, or the space is not reserved yet, e.g. right after sign-in) only counts where the
    // caller asks for it: the bars hide then, because their glass cannot show what is behind them.
    if (IsZoomed(h) && !maximizedToo) return false;
    wchar_t cls[64];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return false;
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

} // namespace q::sys

namespace q {
int RunWatchdog(DWORD pid) {
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!p) return 1;
    WaitForSingleObject(p, INFINITE);
    CloseHandle(p);
    Sleep(300);
    if (sys::HasPendingBackup()) {
        KeyFile k;
        k.load(g.dataDir + L"\\backup.ini");
        if (k.geti(L"persist", 0)) return 0;   // kept on purpose for the next sign-in
        Log(L"watchdog: shell ended without cleanup, restoring Windows");
        sys::RestoreAll();
    }
    return 0;
}
}
