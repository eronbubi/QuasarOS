// QuasarOS - macOS-style title bars.
//
// Two kinds of overlay windows, both kept directly above their target window in the z-order:
//  * Caption mode: windows with a normal system caption get a full Mac caption (traffic lights on
//    the left, centred title) that covers the Windows caption including its buttons.
//  * Button mode: apps that draw their own title bar (Explorer, Chrome, Edge, VS Code, Settings,
//    Terminal, ...) keep their own layout. UI Automation tells us where their minimise, maximise
//    and close buttons are; a small patch in the title bar colour covers exactly those three
//    buttons and shows traffic lights instead.
// No code runs inside other programs.
#include "shell.h"
#include "windowfx.h"
#include "gfx.h"
#include "capture.h"
#include "system.h"
#include "winarrange.h"
#include <uiautomation.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>

namespace q {

static RECT FrameRect(HWND h) {
    RECT fr{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) GetWindowRect(h, &fr);
    return fr;
}

// Height of a standard system caption, or 0 if the app draws its own title bar.
static int ClassicCaptionHeight(HWND h, const RECT& fr) {
    POINT cp{0, 0};
    ClientToScreen(h, &cp);
    if (cp.y - fr.top < Si(18)) return 0;   // client area extends to the top: custom title bar
    int capBottom = cp.y;
    TITLEBARINFO tbi{sizeof(tbi)};
    if (GetTitleBarInfo(h, &tbi) && !(tbi.rgstate[0] & STATE_SYSTEM_INVISIBLE) && tbi.rcTitleBar.bottom > fr.top)
        capBottom = std::min(capBottom, (int)tbi.rcTitleBar.bottom);
    int capH = capBottom - fr.top;
    if (capH < Si(18) || capH > Si(64)) return 0;
    return capH;
}

// Result of looking for an app's own caption buttons (screen coordinates).
struct ProbeResult {
    HWND h = nullptr;
    bool ok = false;
    RECT frame{};
    RECT btn[3]{};      // 0 close, 1 minimise, 2 maximise/restore
    bool has[3]{};
};

static void OnProbeResult(const ProbeResult& r);

class TitleOverlay : public Layer {
public:
    enum Mode { Caption, Buttons };
    Mode mode = Caption;
    HWND target = nullptr;
    std::wstring title;
    bool maximized = false;
    int hoverBtn = -1, pressBtn = -1;
    bool hoverLights = false;
    bool hidden = false;            // hidden while the target is fullscreen
    double greenSince = 0;          // pointer rests on the green button since (its menu opens)
    bool greenMenuShown = false;

    // Button mode: patch rect relative to the frame's top-right corner.
    int relL = 0, relT = 0, relW = 0, relH = 0;
    bool corner = false;            // patch touches the window's rounded top-right corner
    bool has[3] = {true, true, true};
    uint32_t bg = 0xF3F3F3;
    int probedW = 0, probedH = 0;
    bool probedMax = false;
    int lastW = 0, lastH = 0;
    double reprobeAt = 0, nextSample = 0;

    bool initCaption(HWND t) {
        target = t;
        mode = Caption;
        // Not excluded from capture: title bars are part of the window, so the glass may show them.
        if (!create(L"QuasarOS Title Bar", false, false, false)) return false;
        title = GetWindowTitle(target);
        // Yellow and green only work where the window has those buttons (dialogs have neither).
        LONG st = GetWindowLongW(target, GWL_STYLE);
        has[1] = (st & WS_MINIMIZEBOX) != 0;
        has[2] = (st & WS_MAXIMIZEBOX) != 0 && (st & WS_THICKFRAME) != 0;
        return reposition(true);
    }

    bool initButtons(HWND t, const ProbeResult& r) {
        target = t;
        mode = Buttons;
        bg = g.dark ? 0x202020 : 0xF3F3F3;
        if (!create(L"QuasarOS Title Buttons", false, false, false)) return false;
        applyProbe(r);
        sampleBackground();
        return true;
    }

    void applyProbe(const ProbeResult& r) {
        RECT u{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
        for (int i = 0; i < 3; ++i) {
            has[i] = r.has[i];
            if (!r.has[i]) continue;
            u.left = std::min(u.left, r.btn[i].left);
            u.top = std::min(u.top, r.btn[i].top);
            u.right = std::max(u.right, r.btn[i].right);
            u.bottom = std::max(u.bottom, r.btn[i].bottom);
        }
        const RECT& fr = r.frame;
        // Leave the 1 px window border at the top and right edge visible.
        if (u.top <= fr.top) u.top = fr.top + 1;
        if (u.right >= fr.right) u.right = fr.right - 1;
        corner = (fr.right - u.right) <= 2 && (u.top - fr.top) <= 2;
        relL = fr.right - u.left;
        relT = u.top - fr.top;
        relW = u.right - u.left;
        relH = u.bottom - u.top;
        probedW = fr.right - fr.left;
        probedH = fr.bottom - fr.top;
        probedMax = IsZoomed(target) != 0;
        lastW = probedW; lastH = probedH;
        reprobeAt = 0;
        reposition(true);
        invalidate();
    }

    // Returns false if the overlay should go away.
    bool reposition(bool force = false) {
        if (!hwnd || !IsWindow(target)) return false;
        // QuasarOS full screen keeps the lights: the green button leaves it again.
        bool fs = sys::IsFullscreenWindow(target) && !arrange::IsFullScreen(target);
        if (fs != hidden) {
            hidden = fs;
            if (fs) show(false);
            else { show(true); force = true; }
        }
        if (hidden) return true;
        RECT fr = FrameRect(target);
        bool mx = IsZoomed(target) != 0;
        if (mx != maximized) { maximized = mx; invalidate(); }
        if (mode == Caption) {
            int capH = ClassicCaptionHeight(target, fr);
            if (!capH) return false;
            if (force || fr.left != x || fr.top != y || fr.right - fr.left != w || capH != h)
                setBounds(fr.left, fr.top, fr.right - fr.left, capH);
        } else {
            int L = fr.right - relL, T = fr.top + relT;
            if (force || L != x || T != y || relW != w || relH != h) setBounds(L, T, relW, relH);
            int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
            if (fw != lastW || fh != lastH) { lastW = fw; lastH = fh; reprobeAt = NowSeconds() + 0.4; }
            if (reprobeAt == 0 && (fw != probedW || fh != probedH || mx != probedMax)) reprobeAt = NowSeconds() + 0.4;
        }
        syncZ();
        return true;
    }

    // Keeps the overlay directly above its window in the z-order (no cross-process owner link,
    // which would couple both programs' input queues).
    void syncZ() {
        if (!hwnd || !visible()) return;
        HWND prev = GetWindow(target, GW_HWNDPREV);
        if (prev == hwnd) return;
        SetWindowPos(hwnd, prev ? prev : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    // Button mode: takes the title bar colour from the pixel just left of the patch.
    void sampleBackground() {
        if (mode != Buttons || !visible()) return;
        POINT p{x - Si(3), y + Si(3)};
        HWND under = WindowFromPoint(p);
        if (!under || GetAncestor(under, GA_ROOT) != target) return;
        uint32_t c = 0;
        if (capture.pixel(p, c) && c != bg) { bg = c; invalidate(); }
    }

    bool active() const {
        HWND fg = GetForegroundWindow();
        return fg == target || (fg && GetAncestor(fg, GA_ROOTOWNER) == target);
    }

    bool usesGlass() const override { return false; }

    float lightsLeft() const {
        float d = S(12), gap = S(8);
        if (mode == Caption) return S(13);
        return (float)w - S(14) - (3 * d + 2 * gap);
    }

    D2D1_POINT_2F lightCenter(int i) const {
        float d = S(12), gap = S(8);
        return D2D1::Point2F(lightsLeft() + d / 2 + i * (d + gap), (float)h / 2);
    }

    bool darkBackground() const {
        if (mode == Caption) return g.dark;
        float l = (0.2126f * ((bg >> 16) & 255) + 0.7152f * ((bg >> 8) & 255) + 0.0722f * (bg & 255)) / 255.0f;
        return l < 0.5f;
    }

    void drawLights(ID2D1DeviceContext* dc, bool act) {
        bool dark = darkBackground();
        const uint32_t fill[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
        const uint32_t ring[3] = {0xE2463F, 0xE1A116, 0x1AAB29};
        float rad = S(6);
        for (int i = 0; i < 3; ++i) {
            auto c = lightCenter(i);
            bool on = (act || hoverLights) && has[i];
            D2D1_COLOR_F fc = on ? Hex(fill[i]) : (dark ? Hex(0x4C4C4E) : Hex(0xDCDCDC));
            D2D1_COLOR_F rc = on ? Hex(ring[i]) : (dark ? Hex(0x434345) : Hex(0xCBCBCB));
            if (pressBtn == i) { fc.r *= 0.82f; fc.g *= 0.82f; fc.b *= 0.82f; }
            dc->FillEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, fc));
            dc->DrawEllipse(D2D1::Ellipse(c, rad - S(0.25f), rad - S(0.25f)), Brush(dc, rc), S(0.5f));
            if (!hoverLights || !has[i]) continue;
            if (i == 0) {
                auto* b = Brush(dc, Rgba(0.3f, 0.0f, 0.0f, 0.62f));
                float k = S(2.6f);
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y - k), D2D1::Point2F(c.x + k, c.y + k), b, S(1.1f));
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y + k), D2D1::Point2F(c.x + k, c.y - k), b, S(1.1f));
            } else if (i == 1) {
                dc->DrawLine(D2D1::Point2F(c.x - S(3.2f), c.y), D2D1::Point2F(c.x + S(3.2f), c.y), Brush(dc, Rgba(0.45f, 0.25f, 0, 0.75f)), S(1.2f));
            } else {
                // two small triangles pointing outwards (zoom)
                auto* gb = Brush(dc, Rgba(0, 0.3f, 0, 0.7f));
                D2D1_POINT_2F t1[3] = {{c.x - S(3), c.y - S(3)}, {c.x + S(1), c.y - S(3)}, {c.x - S(3), c.y + S(1)}};
                D2D1_POINT_2F t2[3] = {{c.x + S(3), c.y + S(3)}, {c.x - S(1), c.y + S(3)}, {c.x + S(3), c.y - S(1)}};
                for (auto* t : {t1, t2}) {
                    ComPtr<ID2D1PathGeometry> tp;
                    gfx.d2d->CreatePathGeometry(&tp);
                    ComPtr<ID2D1GeometrySink> ts;
                    tp->Open(&ts);
                    ts->BeginFigure(t[0], D2D1_FIGURE_BEGIN_FILLED);
                    ts->AddLine(t[1]);
                    ts->AddLine(t[2]);
                    ts->EndFigure(D2D1_FIGURE_END_CLOSED);
                    ts->Close();
                    dc->FillGeometry(tp.Get(), gb);
                }
            }
        }
    }

    // Rectangle with optional rounded top-left / top-right corners.
    ComPtr<ID2D1PathGeometry> topRounded(float W, float H, float rl, float rr) {
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        s->BeginFigure(D2D1::Point2F(0, H), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(D2D1::Point2F(0, rl));
        if (rl > 0) s->AddArc(D2D1::ArcSegment(D2D1::Point2F(rl, 0), D2D1::SizeF(rl, rl), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(W - rr, 0));
        if (rr > 0) s->AddArc(D2D1::ArcSegment(D2D1::Point2F(W, rr), D2D1::SizeF(rr, rr), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(W, H));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        return p;
    }

    void draw(ID2D1DeviceContext* dc) override {
        bool act = active();
        float W = (float)w, H = (float)h;
        if (mode == Buttons) {
            dc->Clear(D2D1::ColorF(0, 0, 0, 0));
            float r = (corner && !maximized) ? S(7) : 0.0f;
            dc->FillGeometry(topRounded(W, H, 0, r).Get(), Brush(dc, Hex(bg)));
            drawLights(dc, act);
            return;
        }
        bool dark = g.dark;
        D2D1_COLOR_F bgc = dark ? (act ? Hex(0x2B2B2D) : Hex(0x252527)) : (act ? Hex(0xF4F4F5) : Hex(0xFAFAFA));
        float r = maximized ? 0.0f : S(8);
        auto p = topRounded(W, H, r, r);
        dc->FillGeometry(p.Get(), Brush(dc, bgc));
        // Hairline at the top edge (window border) and separator at the bottom.
        dc->DrawGeometry(p.Get(), Brush(dc, dark ? Rgba(1, 1, 1, 0.10f) : Rgba(0, 0, 0, 0.10f)), 1.0f);
        dc->FillRectangle(D2D1::RectF(0, H - 1, W, H), Brush(dc, dark ? Rgba(0, 0, 0, 0.5f) : Rgba(0, 0, 0, 0.09f)));
        drawLights(dc, act);
        // Centred title
        D2D1_COLOR_F tc = dark ? Rgba(1, 1, 1, act ? 0.85f : 0.40f) : Rgba(0, 0, 0, act ? 0.85f : 0.35f);
        float side = S(90);
        DrawText(dc, title, Font(S(13), Weight::Semibold, true), D2D1::RectF(side, 0, W - side, H), tc, true);
    }

    int buttonAt(float mx, float my) const {
        for (int i = 0; i < 3; ++i) {
            if (!has[i]) continue;
            auto c = lightCenter(i);
            if (std::fabs(mx - c.x) <= S(9) && std::fabs(my - c.y) <= S(10)) return i;
        }
        return -1;
    }

    void onMouseMove(float mx, float my) override {
        bool inLights = mx >= lightsLeft() - S(6) && mx < lightCenter(2).x + S(12);
        int b = buttonAt(mx, my);
        if (b == 2 && hoverBtn != 2) { greenSince = NowSeconds(); greenMenuShown = false; }
        if (b != 2) greenSince = 0;
        if (inLights != hoverLights || b != hoverBtn) { hoverLights = inLights; hoverBtn = b; invalidate(); }
    }
    void onMouseLeave() override {
        greenSince = 0;
        if (hoverLights || hoverBtn >= 0) { hoverLights = false; hoverBtn = -1; invalidate(); }
    }
    // Resting on the green button opens the menu for full screen and tiling (macOS).
    void tickGreen(double now) {
        if (greenSince <= 0 || greenMenuShown || !has[2] || pressBtn >= 0) return;
        if (now - greenSince < 0.6) return;
        greenMenuShown = true;
        auto c = lightCenter(2);
        RECT btn{x + (LONG)(c.x - S(10)), y + (LONG)(c.y - S(10)), x + (LONG)(c.x + S(10)), y + (LONG)(c.y + S(10))};
        arrange::ShowMenu(target, POINT{x + (LONG)(c.x - S(6)), y + (LONG)(c.y + S(10))}, btn);
    }
    void onMouseDown(float mx, float my, int button) override {
        POINT sp;
        GetCursorPos(&sp);
        if (button == 1) {
            apps::ForceForeground(target);
            PostMessageW(target, 0x0313 /*WM_POPUPSYSTEMMENU*/, 0, MAKELPARAM(sp.x, sp.y));
            return;
        }
        int b = buttonAt(mx, my);
        arrange::CloseMenu();   // a click on the title bar closes the green button's menu
        if (b >= 0) { pressBtn = b; invalidate(); return; }
        // Drag the window with the native move loop (keeps Snap working).
        apps::ForceForeground(target);
        ReleaseCapture();
        PostMessageW(target, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(sp.x, sp.y));
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        int b = buttonAt(mx, my);
        int was = pressBtn;
        pressBtn = -1;
        invalidate();
        if (b < 0 || b != was) return;
        if (b == 0) PostMessageW(target, WM_SYSCOMMAND, SC_CLOSE, 0);
        if (b == 1 && has[1] && !fx::GenieMinimize(target)) PostMessageW(target, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        if (b == 2 && has[2]) {
            greenSince = 0;
            // Like macOS: the green button is full screen; with Alt it zooms (maximise) as before.
            if (GetKeyState(VK_MENU) < 0 || !SettingI(L"greenFullScreen", 1))
                PostMessageW(target, WM_SYSCOMMAND, IsZoomed(target) ? SC_RESTORE : SC_MAXIMIZE, 0);
            else arrange::ToggleFullScreen(target);
        }
    }
    void onDoubleClick(float mx, float my) override {
        if (buttonAt(mx, my) >= 0 || !has[2]) return;
        PostMessageW(target, WM_SYSCOMMAND, IsZoomed(target) ? SC_RESTORE : SC_MAXIMIZE, 0);
    }
};

// ---- UI Automation worker --------------------------------------------------
// Finds an app's own minimise/maximise/close buttons. Runs on its own MTA thread so a slow or
// hung app can never stall the shell.
class ButtonProber {
public:
    void start() {
        if (run_) return;
        run_ = true;
        th_ = std::thread([this] { threadMain(); });
    }
    void stop() {
        {
            std::lock_guard<std::mutex> l(mx_);
            run_ = false;
            q_.clear();
        }
        cv_.notify_all();
        if (th_.joinable()) th_.join();
    }
    void request(HWND h, const RECT& frame) {
        {
            std::lock_guard<std::mutex> l(mx_);
            q_.push_back({h, frame});
        }
        cv_.notify_one();
    }

private:
    struct Req { HWND h; RECT frame; };

    static int Kind(BSTR name, BSTR id) {
        std::wstring n = ToLower(name ? name : L""), i = ToLower(id ? id : L"");
        auto is = [&](std::initializer_list<const wchar_t*> l) {
            for (auto s : l) if (n == s || i == s) return true;
            return false;
        };
        if (is({L"close", L"schließen", L"schliessen", L"closebutton", L"close button"})) return 0;
        if (is({L"minimize", L"minimieren", L"minimizebutton", L"minimize button"})) return 1;
        if (is({L"maximize", L"maximieren", L"restore", L"wiederherstellen", L"verkleinern", L"restore down",
                L"maximizebutton", L"restorebutton", L"maximize button", L"restore button", L"maximizerestore"}))
            return 2;
        return -1;
    }

    ProbeResult probe(IUIAutomation* ua, IUIAutomationTreeWalker* walker, IUIAutomationCacheRequest* cr, const Req& rq) {
        ProbeResult r;
        r.h = rq.h;
        r.frame = rq.frame;
        ComPtr<IUIAutomationElement> root;
        if (FAILED(ua->ElementFromHandleBuildCache(rq.h, cr, &root)) || !root) return r;
        const RECT& fr = rq.frame;
        RECT band{fr.right - Si(380), fr.top - 2, fr.right + 2, fr.top + Si(90)};
        struct Cand { int kind; RECT rc; };
        std::vector<Cand> cands;
        std::deque<std::pair<ComPtr<IUIAutomationElement>, int>> todo;
        todo.push_back({root, 0});
        int nodes = 0;
        while (!todo.empty() && nodes < 500 && run_) {
            auto item = todo.front();
            todo.pop_front();
            ComPtr<IUIAutomationElement> ch;
            if (FAILED(walker->GetFirstChildElementBuildCache(item.first.Get(), cr, &ch))) continue;
            while (ch && nodes < 500) {
                ++nodes;
                CONTROLTYPEID ct = 0;
                ch->get_CachedControlType(&ct);
                RECT rc{};
                ch->get_CachedBoundingRectangle(&rc);
                bool empty = rc.right <= rc.left || rc.bottom <= rc.top;
                RECT o;
                bool inBand = empty || IntersectRect(&o, &rc, &band);
                if (ct == UIA_ButtonControlTypeId && !empty && inBand) {
                    BSTR name = nullptr, id = nullptr;
                    ch->get_CachedName(&name);
                    ch->get_CachedAutomationId(&id);
                    int k = Kind(name, id);
                    if (name) SysFreeString(name);
                    if (id) SysFreeString(id);
                    // Real caption buttons are at least ~20 x 16 px (some apps keep invisible native ones).
                    bool sized = rc.right - rc.left >= Si(20) && rc.bottom - rc.top >= Si(16);
                    if (k >= 0 && sized) cands.push_back({k, rc});
                }
                // Web content (Document) is never searched: it would switch on the page's accessibility.
                if (inBand && ct != UIA_DocumentControlTypeId && item.second + 1 < 7) todo.push_back({ch, item.second + 1});
                ComPtr<IUIAutomationElement> next;
                if (FAILED(walker->GetNextSiblingElementBuildCache(ch.Get(), cr, &next))) break;
                ch = next;
            }
        }
        // Close: the right-most matching button at the window's top-right edge.
        int best = -1;
        for (int i = 0; i < (int)cands.size(); ++i) {
            auto& c = cands[i];
            if (c.kind != 0) continue;
            int bw = c.rc.right - c.rc.left, bh = c.rc.bottom - c.rc.top;
            if (c.rc.right < fr.right - Si(8) || c.rc.top > fr.top + Si(24) || bw > Si(90) || bh > Si(80)) continue;
            if (best < 0 || c.rc.right > cands[best].rc.right) best = i;
        }
        if (best < 0) return r;
        RECT close = cands[best].rc;
        r.btn[0] = close;
        r.has[0] = true;
        for (int k = 1; k <= 2; ++k) {
            int pick = -1;
            for (int i = 0; i < (int)cands.size(); ++i) {
                auto& c = cands[i];
                if (c.kind != k) continue;
                if (std::abs(c.rc.top - close.top) > Si(6) || c.rc.right > close.left + Si(3) || c.rc.left < close.left - Si(260)) continue;
                if (pick < 0 || c.rc.right > cands[pick].rc.right) pick = i;
            }
            if (pick >= 0) { r.btn[k] = cands[pick].rc; r.has[k] = true; }
        }
        r.ok = true;
        return r;
    }

    void threadMain() {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS title buttons");
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IUIAutomation> ua;
            if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ua))))
                CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ua));
            ComPtr<IUIAutomationCacheRequest> cr;
            ComPtr<IUIAutomationTreeWalker> walker;
            if (ua) {
                ComPtr<IUIAutomation2> u2;
                if (SUCCEEDED(ua.As(&u2))) { u2->put_ConnectionTimeout(1500); u2->put_TransactionTimeout(1500); }
                ua->CreateCacheRequest(&cr);
                for (PROPERTYID p : {UIA_ControlTypePropertyId, UIA_BoundingRectanglePropertyId, UIA_NamePropertyId, UIA_AutomationIdPropertyId})
                    cr->AddProperty(p);
                ua->get_ControlViewWalker(&walker);
            }
            if (!ua || !cr || !walker) Log(L"title buttons: UI Automation unavailable");
            for (;;) {
                Req rq{};
                {
                    std::unique_lock<std::mutex> l(mx_);
                    cv_.wait(l, [this] { return !run_ || !q_.empty(); });
                    if (!run_) break;
                    rq = q_.front();
                    q_.pop_front();
                }
                ProbeResult r;
                r.h = rq.h;
                r.frame = rq.frame;
                if (ua && cr && walker && IsWindow(rq.h)) r = probe(ua.Get(), walker.Get(), cr.Get(), rq);
                if (!run_) break;
                PostToMain([r] { OnProbeResult(r); });
            }
        }
        CoUninitialize();
    }

    std::thread th_;
    std::mutex mx_;
    std::condition_variable cv_;
    std::deque<Req> q_;
    std::atomic<bool> run_{false};
};

static ButtonProber g_prober;

struct ProbeState {
    bool pending = false;
    bool failed = false;
    int tries = 0;
    double retryAt = 0;
    int w = 0, h = 0;
    bool max = false;
};

static std::map<HWND, std::unique_ptr<TitleOverlay>> g_over;
static std::map<HWND, ProbeState> g_probe;
static HWINEVENTHOOK g_nameHook = nullptr;
static bool g_enabled = false;
static bool g_selfElevated = false;

static bool IsElevated(HANDLE proc) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(proc, TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    bool r = GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    CloseHandle(tok);
    return r;
}

static bool TargetElevated(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return true;   // cannot even query it: treat as protected
    bool e = IsElevated(p);
    CloseHandle(p);
    return e;
}

static bool EligibleCommon(HWND h) {
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h) || IsWindowCloaked(h)) return false;
    if (GetAncestor(h, GA_ROOT) != h) return false;
    if (IsOwnWindow(h)) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_NOACTIVATE) return false;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Windows.UI.Core.CoreWindow") || !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd") || !wcscmp(cls, L"QuasarFilesWindow"))
        return false;   // QuasarFilesWindow: "Dateien" draws its own traffic lights
    if (!g_selfElevated && TargetElevated(h)) return false;   // input to admin windows is blocked
    return true;
}

// Classic system caption (any top-level window with WS_CAPTION, dialogs included).
static bool EligibleCaption(HWND h) {
    LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    if ((st & WS_CAPTION) != WS_CAPTION) return false;
    if (ex & WS_EX_TOOLWINDOW) return false;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"ApplicationFrameWindow")) return false;
    return ClassicCaptionHeight(h, FrameRect(h)) > 0;
}

// App windows that draw their own title bar.
static bool EligibleButtons(HWND h) {
    if (!apps::IsSwitchable(h)) return false;
    LONG st = GetWindowLongW(h, GWL_STYLE);
    if (!(st & (WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME))) return false;
    RECT fr = FrameRect(h);
    return fr.right - fr.left >= Si(200) && fr.bottom - fr.top >= Si(80);
}

static void Remove(HWND h) {
    auto it = g_over.find(h);
    if (it == g_over.end()) return;
    shell.remove(it->second.get());
    g_over.erase(it);
}

static void RequestProbe(HWND h) {
    auto& st = g_probe[h];
    if (st.pending) return;
    RECT fr = FrameRect(h);
    int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
    bool mx = IsZoomed(h) != 0;
    bool sameShape = st.w == fw && st.h == fh && st.max == mx;
    if (st.failed && sameShape && NowSeconds() < st.retryAt) return;
    if (st.failed && !sameShape) st.tries = 0;
    st.pending = true;
    st.w = fw; st.h = fh; st.max = mx;
    g_prober.request(h, fr);
}

static void OnProbeResult(const ProbeResult& r) {
    auto ps = g_probe.find(r.h);
    if (ps == g_probe.end()) return;   // window went away meanwhile
    ps->second.pending = false;
    if (!g_enabled || !IsWindow(r.h)) { g_probe.erase(ps); return; }
    auto it = g_over.find(r.h);
    if (!r.ok) {
        auto& st = ps->second;
        st.failed = true;
        st.tries++;
        st.retryAt = st.tries == 1 ? NowSeconds() + 1.0 : st.tries == 2 ? NowSeconds() + 3.0 : 1e18;
        if (it != g_over.end() && it->second->mode == TitleOverlay::Buttons) it->second->reprobeAt = 0;
        return;
    }
    ps->second.failed = false;
    ps->second.tries = 0;
    if (it != g_over.end()) {
        if (it->second->mode == TitleOverlay::Buttons) it->second->applyProbe(r);
        return;
    }
    if (!EligibleCommon(r.h) || !EligibleButtons(r.h) || EligibleCaption(r.h)) return;
    auto o = std::make_unique<TitleOverlay>();
    if (!o->initButtons(r.h, r)) return;
    Log(L"title buttons for \"%s\" at %d,%d %dx%d", GetWindowTitle(r.h).c_str(), o->x, o->y, o->w, o->h);
    shell.add(o.get());
    o->show(true);
    o->syncZ();
    g_over[r.h] = std::move(o);
}

static void Consider(HWND h) {
    if (!g_enabled) return;
    auto it = g_over.find(h);
    if (!EligibleCommon(h)) { if (it != g_over.end()) Remove(h); return; }
    if (it != g_over.end()) {
        if (!it->second->reposition()) { Remove(h); Consider(h); return; }
        if (!it->second->visible() && !it->second->hidden) { it->second->show(true); it->second->syncZ(); }
        return;
    }
    if (EligibleCaption(h)) {
        auto o = std::make_unique<TitleOverlay>();
        if (!o->initCaption(h)) return;
        Log(L"title bar for \"%s\" at %d,%d %dx%d", o->title.c_str(), o->x, o->y, o->w, o->h);
        shell.add(o.get());
        o->show(true);
        o->syncZ();
        g_over[h] = std::move(o);
        return;
    }
    if (EligibleButtons(h)) RequestProbe(h);
}

static void CALLBACK NameProc(HWINEVENTHOOK, DWORD, HWND h, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    auto it = g_over.find(h);
    if (it == g_over.end()) return;
    std::wstring t = GetWindowTitle(h);
    if (t != it->second->title) { it->second->title = t; it->second->invalidate(); }
}

void TitlebarsStart() {
    g_enabled = SettingI(L"titlebars", 1) != 0;
    if (!g_enabled) return;
    g_selfElevated = IsElevated(GetCurrentProcess());
    g_prober.start();
    std::vector<HWND> hs;
    EnumWindows([](HWND h, LPARAM p) -> BOOL { ((std::vector<HWND>*)p)->push_back(h); return TRUE; }, (LPARAM)&hs);
    for (HWND h : hs) Consider(h);
    g_nameHook = SetWinEventHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr, NameProc, 0, 0,
                                 WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    Log(L"title bars: %d windows", (int)g_over.size());
}

void TitlebarsStop() {
    if (g_nameHook) { UnhookWinEvent(g_nameHook); g_nameHook = nullptr; }
    g_prober.stop();
    g_over.clear();
    g_probe.clear();
    g_enabled = false;
}

void TitlebarsSetEnabled(bool on) {
    if (on == g_enabled) return;
    if (on) TitlebarsStart();
    else TitlebarsStop();
}

void TitlebarsOnEvent(DWORD ev, HWND h) {
    if (!g_enabled) return;
    switch (ev) {
    case EVENT_OBJECT_DESTROY:
        Remove(h);
        g_probe.erase(h);
        arrange::Forget(h);
        break;
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_CLOAKED:
    case EVENT_SYSTEM_MINIMIZESTART: {
        auto it = g_over.find(h);
        if (it != g_over.end()) it->second->show(false);
        break;
    }
    case EVENT_OBJECT_LOCATIONCHANGE: {
        auto it = g_over.find(h);
        if (it != g_over.end()) { if (!it->second->reposition()) Remove(h); }
        break;
    }
    default:   // create, show, uncloak, minimize end
        Consider(h);
        break;
    }
}

void TitlebarsFocusChanged() {
    double now = NowSeconds();
    for (auto& [h, o] : g_over) {
        o->invalidate();
        o->syncZ();
        o->nextSample = now + 0.15;   // the app repaints its title bar in the new state first
    }
}

void TitlebarsTick() {
    if (!g_enabled) return;
    double now = NowSeconds();
    arrange::TickMenu();
    std::vector<HWND> reprobe;
    for (auto& [h, o] : g_over) {
        o->syncZ();
        o->tickGreen(now);
        if (o->mode != TitleOverlay::Buttons) continue;
        if (now >= o->nextSample) { o->sampleBackground(); o->nextSample = now + 1.0; }
        if (o->reprobeAt > 0 && now >= o->reprobeAt) { o->reprobeAt = 0; reprobe.push_back(h); }
    }
    for (HWND h : reprobe) {
        auto& st = g_probe[h];
        st.failed = false;
        st.tries = 0;
        RequestProbe(h);
    }
    // Retry windows whose buttons could not be found yet (apps build their UI after showing).
    std::vector<HWND> retry;
    for (auto& [h, st] : g_probe)
        if (!st.pending && st.failed && st.retryAt <= now && !g_over.count(h)) retry.push_back(h);
    for (HWND h : retry) {
        if (!IsWindow(h)) { g_probe.erase(h); continue; }
        if (EligibleCommon(h) && EligibleButtons(h)) RequestProbe(h);
    }
}

} // namespace q
