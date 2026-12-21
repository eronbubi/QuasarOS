// QuasarOS - Layer windows and frame loop.
#include "layer.h"
#include "capture.h"
#include "menubar.h"
#include "dock.h"

namespace q {

Shell shell;

static const wchar_t* kLayerClass = L"QuasarOSLayer";

static void RegisterLayerClass() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = Layer::WndProc;
    wc.hInstance = g.inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kLayerClass;
    RegisterClassExW(&wc);
    done = true;
}

static bool g_inTheme = false, g_themeOuter = false;
bool SystemDark() { return g_inTheme ? g_themeOuter : g.dark; }
ThemeScope::ThemeScope(bool dark) : was_(g_inTheme), outer_(g.dark) {
    if (!g_inTheme) { g_inTheme = true; g_themeOuter = g.dark; }
    g.dark = dark;
}
ThemeScope::~ThemeScope() {
    g.dark = outer_;
    g_inTheme = was_;
}

Layer::~Layer() {
    releaseViews();
    if (hwnd && IsWindow(hwnd)) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
    shell.remove(this);
}

bool Layer::create(const wchar_t* name, bool activatable, bool topmost, bool excludeFromCapture) {
    RegisterLayerClass();
    DWORD ex = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW;
    if (topmost) ex |= WS_EX_TOPMOST;
    if (!activatable) ex |= WS_EX_NOACTIVATE;
    hwnd = CreateWindowExW(ex, kLayerClass, name, WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g.inst, this);
    if (!hwnd) { Log(L"layer create failed %u", GetLastError()); return false; }
    canExclude_ = excludeFromCapture;
    excluded_ = g.excludeFromCapture && excludeFromCapture;
    if (excluded_) {
        if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) Log(L"WDA_EXCLUDEFROMCAPTURE failed %u", GetLastError());
    }
    w = h = 1;
    return createSurface();
}

bool Layer::createSurface() {
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = std::max(1, w); d.Height = std::max(1, h);
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    HRESULT hr = gfx.factory->CreateSwapChainForComposition(gfx.dev.Get(), &d, nullptr, &swap_);
    if (FAILED(hr)) { Log(L"CreateSwapChainForComposition 0x%08X", hr); return false; }
    gfx.dcomp->CreateTargetForHwnd(hwnd, TRUE, &target_);
    gfx.dcomp->CreateVisual(&visual_);
    visual_->SetContent(swap_.Get());
    target_->SetRoot(visual_.Get());
    gfx.dcomp->Commit();
    return createViews();
}

void Layer::releaseViews() {
    if (gfx.dc) gfx.dc->SetTarget(nullptr);
    d2dTarget_.Reset();
    rtv_.Reset();
}

bool Layer::createViews() {
    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&bb)))) return false;
    gfx.dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv_);
    ComPtr<IDXGISurface> surf;
    bb.As(&surf);
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    HRESULT hr = gfx.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &d2dTarget_);
    if (FAILED(hr)) { Log(L"CreateBitmapFromDxgiSurface 0x%08X", hr); return false; }
    return true;
}

void Layer::setBounds(int nx, int ny, int nw, int nh) {
    nw = std::max(1, nw); nh = std::max(1, nh);
    bool resized = (nw != w || nh != h);
    bool moved = (nx != x || ny != y);
    x = nx; y = ny;
    if (resized) {
        GpuLock l;
        releaseViews();
        if (gfx.ctx) gfx.ctx->Flush();   // the released back buffer views are destroyed now, not piled up (D3D defers it)
        w = nw; h = nh;
        HRESULT hr = swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) Log(L"ResizeBuffers 0x%08X", hr);
        createViews();
    }
    if (resized || moved)
        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    dirty_ = true;
}

void Layer::show(bool on, bool activate) {
    if (on != visible_) { toneKnown_ = false; fxLight_.snap(0); fxPress_.snap(0); }
    if (g.headless) { visible_ = on; dirty_ = true; return; }   // offscreen tests: no window ever appears
    if (on == visible_) {
        if (on && activate) SetForegroundWindow(hwnd);
        return;
    }
    visible_ = on;
    if (on) {
        dirty_ = true;
        render(true);   // have content before the window appears
        ShowWindow(hwnd, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
        if (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | (activate ? 0 : SWP_NOACTIVATE));
        if (activate) SetForegroundWindow(hwnd);
    } else {
        ShowWindow(hwnd, SW_HIDE);
    }
}

void Layer::setExcludedFromCapture(bool on) {
    on = on && canExclude_;
    if (on == excluded_ || !hwnd || g.headless) return;
    excluded_ = on;
    if (!SetWindowDisplayAffinity(hwnd, on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE)) Log(L"SetWindowDisplayAffinity failed %u", GetLastError());
}

void Layer::makeAppWindow() {
    LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    ex &= ~(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    ex |= WS_EX_APPWINDOW;
    SetWindowLongW(hwnd, GWL_EXSTYLE, ex);
}

void Layer::setHitRegion(const std::vector<RegionRect>& rr) {
    bool same = rr.size() == region_.size();
    for (size_t i = 0; same && i < rr.size(); ++i) {
        auto& a = rr[i].r; auto& b = region_[i].r;
        same = (int)a.left == (int)b.left && (int)a.top == (int)b.top && (int)a.right == (int)b.right &&
               (int)a.bottom == (int)b.bottom && (int)rr[i].radius == (int)region_[i].radius;
    }
    if (same) return;
    region_ = rr;
    if (rr.empty()) { SetWindowRgn(hwnd, nullptr, FALSE); return; }
    HRGN all = CreateRectRgn(0, 0, 0, 0);
    for (auto& r : rr) {
        int d = (int)(r.radius * 2);
        HRGN one = d > 1 ? CreateRoundRectRgn((int)r.r.left, (int)r.r.top, (int)r.r.right + 1, (int)r.r.bottom + 1, d, d)
                         : CreateRectRgn((int)r.r.left, (int)r.r.top, (int)r.r.right, (int)r.r.bottom);
        CombineRgn(all, all, one, RGN_OR);
        DeleteObject(one);
    }
    SetWindowRgn(hwnd, all, FALSE);   // system owns the region now
}

void Layer::render(bool captureChanged) {
    if (!visible_ || !swap_ || !rtv_ || !hwnd) return;
    if (!dirty_ && !moving() && !(captureChanged && usesGlass())) return;
    dirty_ = false;
    renderInto(rtv_.Get(), d2dTarget_.Get());
    HRESULT hr = swap_->Present(0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) RequestRestart(L"graphics device lost (Present)");
}

void Layer::stepGlass(float dt) {
    tone_.step(dt);
    fxLight_.step(dt);
    fxPress_.step(dt);
}

void Layer::pointer(float mx, float my, bool press, bool release) {
    if (!usesGlass() || !pointerFx() || g.powerSave) return;
    fxX_ = mx; fxY_ = my;
    fxLight_.target = 1;
    if (press) fxPress_.target = 1;
    if (release) fxPress_.target = 0;
    dirty_ = true;
}

void Layer::pointerGone() {
    if (fxLight_.target == 0 && fxPress_.target == 0) return;
    fxLight_.target = fxPress_.target = 0;
    dirty_ = true;
}

void Layer::checkInk() {
    if (!usesGlass()) return;
    std::vector<GlassShape> shapes;
    glassShapes(shapes);
    if (!shapes.empty()) checkInk(shapes);
}

void Layer::checkInk(const std::vector<GlassShape>& shapes) {
    bool system = darkContent() || g.dark, dark = system;
    if (adaptiveInk() && (!system || clearInk())) {
        // Average brightness behind the glass, in the part of the screen it takes its picture from.
        RECT clampRc{}, desk = capture.desktopRect();
        bool clamped = sampleClamp(clampRc);
        double sum = 0, area = 0;
        auto add = [&](const D2D1_RECT_F& r, bool useClamp) {
            RECT s{x + (LONG)r.left, y + (LONG)r.top, x + (LONG)r.right, y + (LONG)r.bottom};
            if (!IntersectRect(&s, &s, &desk) || (useClamp && !IntersectRect(&s, &s, &clampRc))) return;
            float l = capture.luma(s);
            if (l < 0) return;
            double a = (double)(s.right - s.left) * (s.bottom - s.top);
            sum += l * a; area += a;
        };
        D2D1_RECT_F ir = inkRect();
        if (ir.right > ir.left) add(ir, clamped);
        else for (auto& s : shapes) add(s.rect, clamped && !s.noClamp);
        if (area > 0) {
            float l = (float)(sum / area), mid = clearInk() ? 0.55f : 0.41f;
            dark = l < mid + (toneKnown_ ? (tone_.target > 0.5f ? 0.05f : -0.05f) : 0.0f);
        }
    }
    float t = dark ? 1.0f : 0.0f;
    if (!toneKnown_) { tone_.snap(t); toneKnown_ = true; }
    else if (t != tone_.target) { tone_.target = t; dirty_ = true; }
}

bool Layer::glassTouched(const std::vector<RECT>& changed) {
    std::vector<GlassShape> shapes;
    glassShapes(shapes);
    if (shapes.empty()) return false;
    const GlassParams& gp = glassParams;
    RECT clampRc{};
    bool clamped = sampleClamp(clampRc);
    for (auto& s : shapes) {
        // How far outside its edge the glass looks: the bent rim, the mirrored surroundings, the blur.
        float blur = s.blurPx > 0 ? s.blurPx : s.regular ? gp.frost * s.frostScale : gp.blur;
        int m = (int)std::ceil(S(gp.bezel) * std::max(std::fabs(gp.refraction) * 1.15f, 0.9f) + S(26 + 24) + S(blur));
        RECT r{x + (LONG)s.rect.left - m, y + (LONG)s.rect.top - m, x + (LONG)s.rect.right + m, y + (LONG)s.rect.bottom + m};
        if (clamped && !s.noClamp && !IntersectRect(&r, &r, &clampRc)) continue;
        for (auto& c : changed) {
            RECT o;
            if (IntersectRect(&o, &r, &c)) return true;
        }
    }
    return false;
}

void Layer::renderGlass(ID3D11RenderTargetView* rtv) {
    std::vector<GlassShape> shapes;
    glassShapes(shapes);
    checkInk(shapes);
    float sc = appearScale();
    D2D1_POINT_2F pv = appearPivot();
    if (std::fabs(sc - 1.0f) > 0.001f) {
        for (auto& s : shapes) {
            s.rect = D2D1::RectF(pv.x + (s.rect.left - pv.x) * sc, pv.y + (s.rect.top - pv.y) * sc,
                                 pv.x + (s.rect.right - pv.x) * sc, pv.y + (s.rect.bottom - pv.y) * sc);
            s.radius *= sc;
        }
    }
    GlassFx fx{fxX_, fxY_, std::clamp(fxLight_.x, 0.0f, 1.0f), fxPress_.x};
    if (std::fabs(fx.press) > 0.002f)
        for (auto& s : shapes)
            if (fx.x >= s.rect.left && fx.x < s.rect.right && fx.y >= s.rect.top && fx.y < s.rect.bottom) { s.press = fx.press; break; }
    RECT clampRc{};
    bool clamped = sampleClamp(clampRc);
    glass.render(rtv, w, h, POINT{x, y}, shapes, tone_.x, clamped ? &clampRc : nullptr, fx);
}

void Layer::renderInto(ID3D11RenderTargetView* rtv, ID2D1Bitmap1* bmp) {
    GpuLock l;
    renderGlass(rtv);
    float sc = appearScale();
    D2D1_POINT_2F pv = appearPivot();
    auto* dc = gfx.dc.Get();
    dc->SetTarget(bmp);
    dc->BeginDraw();
    dc->SetTransform(std::fabs(sc - 1.0f) > 0.001f ? D2D1::Matrix3x2F::Scale(sc, sc, pv) : D2D1::Matrix3x2F::Identity());
    {
        bool adapt = usesGlass() && inkTheme() && adaptiveInk() && toneKnown_;
        ThemeScope theme(adapt ? inkDark() : g.dark);
        draw(dc);
    }
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = dc->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) RequestRestart(L"graphics device lost (EndDraw)");
    else if (FAILED(hr)) Log(L"EndDraw 0x%08X", hr);
    dc->SetTarget(nullptr);
}

LRESULT CALLBACK Layer::WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Layer* self = (Layer*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        auto* cs = (CREATESTRUCTW*)lp;
        self = (Layer*)cs->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self);
        self->hwnd = h;
    }
    if (!self) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_NOACTIVATE) return MA_NOACTIVATE;
        break;
    case WM_MOUSEMOVE:
        if (!self->tracking_) {
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            self->tracking_ = true;
        }
        self->pointer((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), false, false);
        self->onMouseMove((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSELEAVE:
        self->tracking_ = false;
        self->pointerGone();
        self->onMouseLeave();
        return 0;
    case WM_LBUTTONDOWN:
        SetCapture(h);
        self->pointer((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), true, false);
        self->onMouseDown((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), 0);
        return 0;
    case WM_LBUTTONUP:
        self->inMouseUp_ = true;
        self->pointer((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), false, true);
        self->onMouseUp((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), 0);
        ReleaseCapture();
        self->inMouseUp_ = false;
        return 0;
    case WM_CAPTURECHANGED:
        if (!self->inMouseUp_ && (HWND)lp != h) { self->fxPress_.target = 0; self->dirty_ = true; self->onCaptureLost(); }
        return 0;
    case WM_RBUTTONDOWN: self->onMouseDown((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), 1); return 0;
    case WM_RBUTTONUP: self->onMouseUp((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), 1); return 0;
    case WM_LBUTTONDBLCLK: self->onDoubleClick((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp)); return 0;
    case WM_MOUSEWHEEL: self->onWheel((float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (self->onKey((UINT)wp, true)) return 0;
        break;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (self->onKey((UINT)wp, false)) return 0;
        break;
    case WM_CHAR: self->onChar((wchar_t)wp); return 0;
    case WM_ACTIVATE: self->onActivate(LOWORD(wp) != WA_INACTIVE); break;
    case WM_SETCURSOR: SetCursor(self->cursor()); return TRUE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); return 0;
    case WM_CLOSE: self->onCloseRequest(); return 0;   // layers are never destroyed by WM_CLOSE
    case WM_WINDOWPOSCHANGED: {
        // Keep x/y in sync when the system moves the window (native drag of app windows).
        auto* wpos = (WINDOWPOS*)lp;
        if (!(wpos->flags & SWP_NOMOVE)) { self->x = wpos->x; self->y = wpos->y; }
        break;
    }
    case WM_NCDESTROY:
        // The system destroys owned windows with their owner (title bar overlays).
        self->hwnd = nullptr;
        self->visible_ = false;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return DefWindowProcW(h, msg, wp, lp);
    default: break;
    }
    bool handled = false;
    LRESULT r = self->onOtherMessage(msg, wp, lp, handled);
    if (handled) return r;
    return DefWindowProcW(h, msg, wp, lp);
}

bool Shell::frame() {
    double now = NowSeconds();
    dt = (float)std::clamp(now - lastFrame, 1.0 / 1000.0, 1.0 / 20.0);
    lastFrame = now;
    std::vector<RECT> dirty;
    bool all = false;
    bool cap = capture.takeDirty(dirty, all);
    if (cap) mipsStale_ = true;
    capChanged_ = false;
    auto copy = layers;
    for (Layer* l : copy) {
        l->update(dt);
        l->stepGlass(dt);
    }
    // Masked capture (capture.h): tell the capture where QuasarOS draws, so the glass never
    // samples QuasarOS itself while screenshots and recordings still show it.
    if (capture.masked() && !g.headless) {
        std::vector<RECT> fixed, freeze, glassy, wins;
        int gm = Si(28);
        for (Layer* l : copy) {
            if (!l->visible() || !l->hwnd || !IsWindowVisible(l->hwnd) || l->excludedFromCapture() || !l->canExcludeFromCapture()) continue;
            RECT wr{l->x, l->y, l->x + l->w, l->y + l->h};
            wins.push_back(wr);
            bool persistent = l == (Layer*)menubar || l == (Layer*)dock;
            // Glass needs the live picture of what is behind it; other QuasarOS windows only have
            // to stay out of the picture (the old one is kept there).
            auto& out = persistent ? fixed : l->usesGlass() ? glassy : freeze;
            auto add = [&](const D2D1_RECT_F& r, int m) {
                out.push_back(RECT{l->x + (LONG)std::floor(r.left) - m, l->y + (LONG)std::floor(r.top) - m,
                                   l->x + (LONG)std::ceil(r.right) + m, l->y + (LONG)std::ceil(r.bottom) + m});
            };
            std::vector<GlassShape> gs;
            if (l->usesGlass()) l->glassShapes(gs);
            for (auto& s : gs) add(s.rect, gm);
            if (!l->hitRegion().empty()) for (auto& r : l->hitRegion()) add(r.r, Si(2));
            else if (gs.empty()) out.push_back(wr);
            if (l == (Layer*)menubar) fixed.push_back(wr);
        }
        capture.setMasks(std::move(fixed), std::move(freeze), std::move(glassy), std::move(wins));
    }
    // Glass is only redrawn when something changed right behind it.
    std::vector<std::pair<Layer*, bool>> plan;
    bool needMips = false;
    for (Layer* l : copy) {
        bool hit = false;
        if (cap && l->visible() && l->usesGlass()) hit = all || l->glassTouched(dirty);
        bool will = l->visible() && (l->isDirty() || l->moving() || hit);
        if (will && l->usesGlass()) needMips = true;
        plan.push_back({l, hit});
    }
    // The menu bar picks its text colour from the brightness behind it (capture luma), which is
    // only refreshed with the mips: refresh it too when the strip under the menu bar changed.
    if (cap && !needMips) {
        static double lastLuma = 0;
        RECT top{g.monitor.left, g.monitor.top, g.monitor.right, g.monitor.top + Si(40)};
        bool topHit = all;
        for (auto& r : dirty) { RECT o; if (!topHit && IntersectRect(&o, &top, &r)) topHit = true; }
        if (topHit && NowSeconds() - lastLuma > 0.25) { needMips = true; lastLuma = NowSeconds(); }
    }
    if (needMips && mipsStale_) {
        GpuLock lock;
        capture.generateMips();
        mipsStale_ = false;
    }
    bool more = false;
    waitMs = 1000;
    // The brightness map is read back at most ten times a second: after the last change it is
    // brought up to date once more, and glass over a new background picks its tone again.
    if (capture.lumaBehind()) {
        GpuLock lock;
        if (capture.refreshLuma()) { for (Layer* l : copy) if (l->visible()) l->checkInk(); }
        else waitMs = 110;
    }
    for (auto& [l, hit] : plan) {
        l->render(hit);
        if (l->visible() && l->moving()) more = true;
    }
    return more;
}

} // namespace q