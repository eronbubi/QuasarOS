// QuasarOS - macOS window animations on a click-through overlay:
//   Genie when a window is minimised into the Dock (and back out of it),
//   a zoom from the Dock icon when an app opens,
//   "Show Desktop" (Win+D): all windows fly to the screen edges and back.
// Window pictures come from PrintWindow before the window is minimised; Windows' own minimise
// animation is switched off while QuasarOS runs (sys::DisableMinAnimate), so the real window
// disappears at once and only the Genie is seen.
#include "windowfx.h"
#include "dock.h"
#include "gfx.h"

namespace q {

namespace {

struct Shot {
    ComPtr<ID2D1Bitmap> bmp;
    D2D1_RECT_F rect{};   // screen rect of the visible frame
};

// Picture of a window's visible frame with the Windows 11 rounded corners cut out.
bool Capture(HWND h, Shot& out) {
    if (!gfx.dc || !IsWindow(h) || IsIconic(h)) return false;
    RECT wr{}, fr{};
    GetWindowRect(h, &wr);
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;
    int W = wr.right - wr.left, H = wr.bottom - wr.top;
    int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
    if (W <= 0 || H <= 0 || fw <= 0 || fh <= 0 || (size_t)W * H > 8192u * 8192u) return false;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        ok = PrintWindow(h, mem, 2 /*PW_RENDERFULLCONTENT*/) != 0;
        SelectObject(mem, old);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (ok) {
        // Crop to the visible frame, make it opaque and round the corners like Windows 11.
        int ox = fr.left - wr.left, oy = fr.top - wr.top;
        std::vector<uint8_t> px((size_t)fw * fh * 4);
        float rad = S(8);
        for (int y = 0; y < fh; ++y) {
            const uint8_t* src = (const uint8_t*)bits + ((size_t)(y + oy) * W + ox) * 4;
            uint8_t* dst = px.data() + (size_t)y * fw * 4;
            for (int x = 0; x < fw; ++x) {
                float a = 1.0f;
                float cx = x < rad ? rad - x - 0.5f : (x >= fw - rad ? x - (fw - rad) + 0.5f : 0);
                float cy = y < rad ? rad - y - 0.5f : (y >= fh - rad ? y - (fh - rad) + 0.5f : 0);
                if (cx > 0 && cy > 0) a = std::clamp(rad + 0.5f - std::sqrt(cx * cx + cy * cy), 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) dst[x * 4 + c] = (uint8_t)(src[x * 4 + c] * a);
                dst[x * 4 + 3] = (uint8_t)(255 * a);
            }
        }
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        GpuLock lock;
        ok = SUCCEEDED(gfx.dc->CreateBitmap(D2D1::SizeU(fw, fh), px.data(), fw * 4, bp, &out.bmp));
        out.rect = D2D1::RectF((float)fr.left, (float)fr.top, (float)fr.right, (float)fr.bottom);
    }
    if (dib) DeleteObject(dib);
    return ok;
}

float Ease(float t) { return t < 0.5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.0f) / 2; }
float Smooth(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }

D2D1_RECT_F Lerp(const D2D1_RECT_F& a, const D2D1_RECT_F& b, float k) {
    return D2D1::RectF(a.left + (b.left - a.left) * k, a.top + (b.top - a.top) * k, a.right + (b.right - a.right) * k,
                       a.bottom + (b.bottom - a.bottom) * k);
}

struct Anim {
    enum Kind { Genie, Zoom, Fly } kind = Genie;
    HWND hwnd = nullptr;
    Shot shot;
    D2D1_RECT_F to{};      // Genie: Dock icon; Fly: off-screen rect
    bool reverse = false;  // Genie: out of the Dock; Fly: back to the window's place
    double t0 = 0, dur = 0.5;
    std::function<void()> done;
};

class FxLayer : public Layer {
public:
    std::vector<Anim> anims;

    bool ensure() {
        if (hwnd) return true;
        if (!create(L"QuasarOS Effects", false, true, true)) return false;
        // Never takes clicks: everything goes to the windows below.
        SetWindowLongW(hwnd, GWL_EXSTYLE, GetWindowLongW(hwnd, GWL_EXSTYLE) | WS_EX_TRANSPARENT | WS_EX_LAYERED);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        return true;
    }
    void start(Anim a) {
        if (!ensure()) { if (a.done) a.done(); return; }
        if (a.t0 == 0) a.t0 = NowSeconds();   // tests start an animation part-way through
        anims.push_back(std::move(a));
        if (!visible()) {
            if (std::find(shell.layers.begin(), shell.layers.end(), (Layer*)this) == shell.layers.end()) shell.add(this);
            show(true);
        }
        invalidate();
    }
    bool animating() const override { return !anims.empty(); }
    void update(float) override {
        double now = NowSeconds();
        std::vector<std::function<void()>> finished;
        for (size_t i = 0; i < anims.size();) {
            if (now - anims[i].t0 >= anims[i].dur) {
                if (anims[i].done) finished.push_back(anims[i].done);
                anims.erase(anims.begin() + i);
            } else ++i;
        }
        for (auto& f : finished) f();
        if (anims.empty()) show(false);
        invalidate();
    }
    void glassShapes(std::vector<GlassShape>&) override {}
    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        double now = NowSeconds();
        for (auto& a : anims) {
            float p = (float)std::clamp((now - a.t0) / a.dur, 0.0, 1.0);
            switch (a.kind) {
            case Anim::Genie: drawGenie(dc, a, a.reverse ? 1.0f - p : p); break;
            case Anim::Zoom: drawZoom(dc, a, p); break;
            case Anim::Fly: drawFly(dc, a, a.reverse ? 1.0f - p : p); break;
            }
        }
    }

    D2D1_RECT_F local(const D2D1_RECT_F& r) const {
        return D2D1::RectF(r.left - x, r.top - y, r.right - x, r.bottom - y);
    }

    // Genie: the window is cut into horizontal strips. Strips near the Dock start first and each
    // strip narrows towards the icon, which bends the sides into the typical funnel.
    void drawGenie(ID2D1DeviceContext* dc, const Anim& a, float p) {
        if (!a.shot.bmp) return;
        D2D1_RECT_F from = local(a.shot.rect), to = local(a.to);
        D2D1_SIZE_F bs = a.shot.bmp->GetSize();
        float fh = from.bottom - from.top, th = to.bottom - to.top;
        bool down = to.top >= from.top;   // the Dock is below the window (usual case)
        int N = std::clamp((int)(fh / S(2.5f)), 32, 320);   // thin strips: smooth curved sides
        auto pos = [&](float v, float& yy, float& l, float& r) {
            float lead = down ? v : 1.0f - v;   // edge nearest to the Dock moves first
            float q = std::clamp((p - 0.45f * (1.0f - lead)) / 0.55f, 0.0f, 1.0f);
            float e = q * q * (3 - 2 * q);
            yy = (from.top + v * fh) + ((to.top + v * th) - (from.top + v * fh)) * e;
            float s = Smooth(q * 1.35f);
            l = from.left + (to.left - from.left) * s;
            r = from.right + (to.right - from.right) * s;
        };
        float alpha = p > 0.85f ? std::clamp((1.0f - p) / 0.15f, 0.0f, 1.0f) : 1.0f;
        for (int i = 0; i < N; ++i) {
            float v0 = (float)i / N, v1 = (float)(i + 1) / N;
            float y0, l0, r0, y1, l1, r1;
            pos(v0, y0, l0, r0);
            pos(v1, y1, l1, r1);
            if (y1 - y0 < 0.05f) continue;
            D2D1_RECT_F dst = D2D1::RectF((l0 + l1) / 2, y0, (r0 + r1) / 2, y1 + 1.0f);   // small overlap: no seams
            D2D1_RECT_F src = D2D1::RectF(0, v0 * bs.height, bs.width, v1 * bs.height);
            dc->DrawBitmap(a.shot.bmp.Get(), &dst, alpha, D2D1_INTERPOLATION_MODE_LINEAR, &src, nullptr);
        }
    }

    // App launch: a light frame grows from the Dock icon to the new window.
    void drawZoom(ID2D1DeviceContext* dc, const Anim& a, float p) {
        float e = 1.0f - std::pow(1.0f - p, 3.0f);
        D2D1_RECT_F r = Lerp(local(a.to), local(a.shot.rect), e);
        float alpha = (1.0f - p) * 0.9f;
        float rad = S(10) + (1 - e) * S(12);
        auto rr = D2D1::RoundedRect(r, rad, rad);
        dc->FillRoundedRectangle(rr, Brush(dc, g.dark ? Rgba(1, 1, 1, 0.10f * alpha) : Rgba(1, 1, 1, 0.30f * alpha)));
        dc->DrawRoundedRectangle(rr, Brush(dc, g.dark ? Rgba(1, 1, 1, 0.45f * alpha) : Rgba(0, 0, 0, 0.25f * alpha)), S(1.2f));
    }

    // Show Desktop: the window's picture moves to its edge of the screen.
    void drawFly(ID2D1DeviceContext* dc, const Anim& a, float p) {
        if (!a.shot.bmp) return;
        float e = Ease(p);
        D2D1_RECT_F r = Lerp(local(a.shot.rect), local(a.to), e);
        dc->DrawBitmap(a.shot.bmp.Get(), &r, 1.0f - 0.25f * e, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
    }
};

FxLayer* g_fx = nullptr;
std::map<HWND, Shot> g_minimized;              // pictures for the way back out of the Dock
struct Pending { std::wstring key; D2D1_RECT_F icon; double at; };
std::vector<Pending> g_launches;
struct Flown { HWND h; Shot shot; D2D1_RECT_F away; };
std::vector<Flown> g_flown;                    // Show Desktop: windows that are away
bool g_desktopShown = false;

bool Enabled() { return g.shellRunning && SettingI(L"windowAnimations", 1) != 0; }

FxLayer* Fx() {
    if (!g_fx) g_fx = new FxLayer();
    return g_fx;
}

// Where an app's icon is in the Dock (screen coordinates); the Dock's centre if it is not there.
D2D1_RECT_F DockTarget(HWND h) {
    D2D1_RECT_F r{};
    std::wstring key = apps::KeyForWindow(h);
    if (dock && dock->iconScreenRect(key, r)) return r;
    if (dock) {
        D2D1_RECT_F b = dock->barRect();
        float cx = dock->x + (b.left + b.right) / 2, cy = dock->y + (b.top + b.bottom) / 2;
        return D2D1::RectF(cx - S(25), cy - S(25), cx + S(25), cy + S(25));
    }
    return D2D1::RectF((float)(g.monitor.left + g.monitor.right) / 2 - 25, (float)g.monitor.bottom - 60,
                       (float)(g.monitor.left + g.monitor.right) / 2 + 25, (float)g.monitor.bottom - 10);
}

} // namespace

namespace fx {

bool GenieMinimize(HWND h) {
    if (!Enabled()) return false;
    Shot s;
    if (!Capture(h, s)) return false;
    Anim a;
    a.kind = Anim::Genie;
    a.hwnd = h;
    a.shot = s;
    a.to = DockTarget(h);
    a.dur = 0.5;
    g_minimized[h] = s;
    Fx()->start(a);
    PostMessageW(h, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    return true;
}

bool GenieRestore(HWND h) {
    if (!Enabled() || !IsIconic(h)) return false;
    auto it = g_minimized.find(h);
    if (it == g_minimized.end() || !it->second.bmp) return false;
    Anim a;
    a.kind = Anim::Genie;
    a.hwnd = h;
    a.shot = it->second;
    a.to = DockTarget(h);
    a.reverse = true;
    a.dur = 0.45;
    a.done = [h] {
        ShowWindow(h, SW_RESTORE);
        apps::ForceForeground(h);
    };
    g_minimized.erase(it);
    Fx()->start(a);
    return true;
}

void ExpectLaunch(const std::wstring& key, const D2D1_RECT_F& iconScreen) {
    if (!Enabled()) return;
    double now = NowSeconds();
    g_launches.erase(std::remove_if(g_launches.begin(), g_launches.end(), [now](const Pending& p) { return now - p.at > 8; }),
                     g_launches.end());
    g_launches.push_back({key, iconScreen, now});
}

void OnWindowShown(HWND h) {
    if (g_launches.empty() || !Enabled()) return;
    if (GetAncestor(h, GA_ROOT) != h || !apps::IsSwitchable(h)) return;
    std::wstring key = apps::KeyForWindow(h);
    double now = NowSeconds();
    for (size_t i = 0; i < g_launches.size(); ++i) {
        if (g_launches[i].key != key || now - g_launches[i].at > 8) continue;
        RECT fr{};
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) GetWindowRect(h, &fr);
        Anim a;
        a.kind = Anim::Zoom;
        a.shot.rect = D2D1::RectF((float)fr.left, (float)fr.top, (float)fr.right, (float)fr.bottom);
        a.to = g_launches[i].icon;
        a.dur = 0.38;
        g_launches.erase(g_launches.begin() + i);
        Fx()->start(a);
        return;
    }
}

void OnWindowDestroyed(HWND h) { g_minimized.erase(h); }

void ToggleShowDesktop() {
    if (!g.shellRunning) return;
    RECT m = g.monitor;
    float mcx = (m.left + m.right) / 2.0f, mcy = (m.top + m.bottom) / 2.0f;
    if (!g_desktopShown) {
        g_flown.clear();
        auto wins = apps::Windows();
        for (auto& w : wins) {
            if (w.minimized || !IsWindowVisible(w.hwnd) || IsOwnWindow(w.hwnd)) continue;
            Flown f{w.hwnd, {}, {}};
            bool pic = Enabled() && Capture(w.hwnd, f.shot);
            if (!pic) {
                RECT fr{};
                GetWindowRect(w.hwnd, &fr);
                f.shot.rect = D2D1::RectF((float)fr.left, (float)fr.top, (float)fr.right, (float)fr.bottom);
            }
            // Away towards the nearest screen edge, keeping a small part visible like macOS.
            D2D1_RECT_F r = f.shot.rect;
            float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
            float dx = cx - mcx, dy = cy - mcy;
            float len = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
            dx /= len; dy /= len;
            if (std::fabs(dx) < 0.2f && std::fabs(dy) < 0.2f) { dx = 0; dy = 1; }
            float ww = r.right - r.left, wh = r.bottom - r.top;
            float travel = std::max(ww, wh) * 1.1f + (float)(m.right - m.left) * 0.25f;
            f.away = D2D1::RectF(r.left + dx * travel, r.top + dy * travel, r.right + dx * travel, r.bottom + dy * travel);
            g_flown.push_back(std::move(f));
        }
        if (g_flown.empty()) return;
        g_desktopShown = true;
        for (auto& f : g_flown) {
            if (f.shot.bmp) {
                Anim a;
                a.kind = Anim::Fly;
                a.shot = f.shot;
                a.to = f.away;
                a.dur = 0.42;
                Fx()->start(a);
            }
            ShowWindowAsync(f.h, SW_SHOWMINNOACTIVE);
        }
        Log(L"show desktop: %d windows", (int)g_flown.size());
    } else {
        g_desktopShown = false;
        auto flown = std::move(g_flown);
        g_flown.clear();
        // Back in reverse order (the frontmost window last), then the frontmost gets the focus.
        bool any = false;
        for (auto it = flown.rbegin(); it != flown.rend(); ++it) {
            if (!IsWindow(it->h) || !IsIconic(it->h)) continue;
            HWND h = it->h;
            bool last = it == std::prev(flown.rend());
            if (it->shot.bmp) {
                Anim a;
                a.kind = Anim::Fly;
                a.shot = it->shot;
                a.to = it->away;
                a.reverse = true;
                a.dur = 0.42;
                a.done = [h, last] {
                    ShowWindow(h, SW_SHOWNOACTIVATE);
                    if (last) apps::ForceForeground(h);
                };
                Fx()->start(a);
            } else {
                ShowWindow(h, SW_SHOWNOACTIVATE);
                if (last) apps::ForceForeground(h);
            }
            any = true;
        }
        if (!any) Log(L"show desktop: nothing to bring back");
    }
}

bool DesktopShown() { return g_desktopShown; }

void DebugFrame(const std::wstring& kind, float progress) {
    // A simple light window with a title bar stands in for a real one.
    int W = Si(760), H = Si(480);
    std::vector<uint8_t> px((size_t)W * H * 4);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint8_t* p = px.data() + ((size_t)y * W + x) * 4;
            bool bar = y < Si(40);
            bool block = x > Si(40) && x < Si(330) && y > Si(80) && y < Si(300);
            uint8_t v = bar ? 236 : 252;
            p[0] = block ? 240 : v; p[1] = block ? 170 : v; p[2] = block ? 60 : v; p[3] = 255;
        }
    Shot s;
    {
        GpuLock lock;
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(gfx.dc->CreateBitmap(D2D1::SizeU(W, H), px.data(), W * 4, bp, &s.bmp))) return;
    }
    float left = (float)g.monitor.left + Si(380), top = (float)g.monitor.top + Si(160);
    s.rect = D2D1::RectF(left, top, left + W, top + H);
    Anim a;
    a.shot = s;
    a.dur = 1000;
    a.t0 = NowSeconds() - progress * 1000;
    D2D1_RECT_F icon{};
    if (!dock || !dock->iconScreenRect(L"quasar.files", icon)) icon = D2D1::RectF(s.rect.left, (float)g.monitor.bottom - Si(60), s.rect.left + Si(50), (float)g.monitor.bottom - Si(10));
    if (kind == L"genie" || kind == L"genie-out") { a.kind = Anim::Genie; a.to = icon; a.reverse = kind == L"genie-out"; }
    else if (kind == L"zoom") { a.kind = Anim::Zoom; a.to = icon; }
    else { a.kind = Anim::Fly; a.to = D2D1::RectF(s.rect.left - Si(1400), s.rect.top - Si(300), s.rect.right - Si(1400), s.rect.bottom - Si(300)); }
    Fx()->anims.clear();
    Fx()->start(a);
}

} // namespace fx
} // namespace q
