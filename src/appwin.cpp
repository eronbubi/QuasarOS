// QuasarOS - base for the built-in apps (see appwin.h).
#include "appwin.h"
#include "apps.h"
#include "system.h"
#include "shell.h"
#include <windowsx.h>

namespace q {

AppPal Pal() {
    AppPal p;
    if (g.dark) {
        p.bg = Hex(0x1E1E1E); p.side = Hex(0x262628); p.text = Hex(0xF5F5F7); p.sub = Hex(0x98989D); p.faint = Hex(0x636366);
        p.field = Hex(0x3A3A3C); p.sep = Rgba(1, 1, 1, 0.09f); p.hover = Rgba(1, 1, 1, 0.06f); p.sel = Rgba(1, 1, 1, 0.12f);
        p.border = Rgba(1, 1, 1, 0.14f); p.card = Hex(0x2C2C2E);
    } else {
        p.bg = Hex(0xFFFFFF); p.side = Hex(0xF2F2F4); p.text = Hex(0x1D1D1F); p.sub = Hex(0x86868B); p.faint = Hex(0xB0B0B5);
        p.field = Hex(0xE8E8EC); p.sep = Rgba(0, 0, 0, 0.08f); p.hover = Rgba(0, 0, 0, 0.045f); p.sel = Rgba(0, 0, 0, 0.09f);
        p.border = Rgba(0, 0, 0, 0.14f); p.card = Hex(0xF5F5F7);
    }
    return p;
}

void DrawPushButton(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& text, bool primary, bool hover, bool enabled) {
    AppPal p = Pal();
    float rad = std::min(S(7), (r.bottom - r.top) / 2);
    D2D1_COLOR_F fill = primary ? Accent(enabled ? 1.0f : 0.45f) : (g.dark ? Hex(0x48484A) : Hex(0xFFFFFF));
    if (hover && enabled) fill = primary ? Accent(0.86f) : (g.dark ? Hex(0x545456) : Hex(0xF2F2F4));
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(dc, fill));
    if (!primary)
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad),
                                 Brush(dc, g.dark ? Rgba(1, 1, 1, 0.08f) : Rgba(0, 0, 0, 0.13f)), 1.0f);
    D2D1_COLOR_F tc = primary ? Hex(0xFFFFFF) : p.text;
    if (!enabled) tc.a = 0.45f;
    DrawText(dc, text, Font(S(12.5f), Weight::Medium, true), r, tc, true);
}

static void DrawEditBox(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, TextEdit& e, const std::wstring& placeholder, float fontPx, bool search) {
    AppPal p = Pal();
    float rad = S(7);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(dc, search ? p.field : (g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF))));
    if (!search)
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad), Brush(dc, p.border), 1.0f);
    if (e.focus)
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - S(1.5f), r.top - S(1.5f), r.right + S(1.5f), r.bottom + S(1.5f)), rad + S(1.5f), rad + S(1.5f)),
                                 Brush(dc, Accent(0.5f)), S(3));
    float lx = r.left + S(9);
    if (search) {
        glyph::Search(dc, r.left + S(14), (r.top + r.bottom) / 2, S(12), p.sub);
        lx = r.left + S(26);
    }
    e.multiline = false;
    e.draw(dc, D2D1::RectF(lx, r.top, r.right - S(8), r.bottom), EditFont(S(fontPx), false), p.text, placeholder, p.sub);
}

void DrawSearchField(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, TextEdit& e, const std::wstring& placeholder) {
    DrawEditBox(dc, r, e, placeholder, 12.5f, true);
}

void DrawField(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, TextEdit& e, const std::wstring& placeholder, float fontPx) {
    DrawEditBox(dc, r, e, placeholder, fontPx, false);
}

void DrawCheck(ID2D1DeviceContext* dc, D2D1_POINT_2F c, float radius, bool on, D2D1_COLOR_F color) {
    if (on) {
        dc->FillEllipse(D2D1::Ellipse(c, radius, radius), Brush(dc, color));
        ComPtr<ID2D1PathGeometry> pg;
        gfx.d2d->CreatePathGeometry(&pg);
        ComPtr<ID2D1GeometrySink> sk;
        pg->Open(&sk);
        sk->BeginFigure(D2D1::Point2F(c.x - radius * 0.45f, c.y + radius * 0.02f), D2D1_FIGURE_BEGIN_HOLLOW);
        sk->AddLine(D2D1::Point2F(c.x - radius * 0.12f, c.y + radius * 0.36f));
        sk->AddLine(D2D1::Point2F(c.x + radius * 0.48f, c.y - radius * 0.34f));
        sk->EndFigure(D2D1_FIGURE_END_OPEN);
        sk->Close();
        ComPtr<ID2D1StrokeStyle> st;
        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        gfx.d2d->CreateStrokeStyle(sp, nullptr, 0, &st);
        dc->DrawGeometry(pg.Get(), Brush(dc, Hex(0xFFFFFF)), radius * 0.2f, st.Get());
    } else {
        dc->DrawEllipse(D2D1::Ellipse(c, radius - S(0.75f), radius - S(0.75f)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.35f) : Rgba(0, 0, 0, 0.28f)), S(1.5f));
    }
}

void DrawSegments(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::vector<std::wstring>& items, int sel) {
    AppPal p = Pal();
    float rad = S(7);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(dc, p.field));
    int n = std::max(1, (int)items.size());
    float sw = (r.right - r.left) / n;
    for (int i = 0; i < n; ++i) {
        D2D1_RECT_F s = D2D1::RectF(r.left + i * sw, r.top, r.left + (i + 1) * sw, r.bottom);
        if (i == sel) {
            D2D1_RECT_F k = D2D1::RectF(s.left + S(2), s.top + S(2), s.right - S(2), s.bottom - S(2));
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(k.left, k.top + S(0.5f), k.right, k.bottom + S(0.5f)), rad - S(2), rad - S(2)), Brush(dc, Rgba(0, 0, 0, 0.10f)));
            dc->FillRoundedRectangle(D2D1::RoundedRect(k, rad - S(2), rad - S(2)), Brush(dc, g.dark ? Hex(0x636366) : Hex(0xFFFFFF)));
        } else if (i > 0 && i != sel + 1) {
            dc->DrawLine(D2D1::Point2F(s.left, s.top + S(7)), D2D1::Point2F(s.left, s.bottom - S(7)), Brush(dc, p.sep), 1.0f);
        }
        DrawText(dc, items[i], Font(S(12), i == sel ? Weight::Medium : Weight::Regular, true), s, p.text, true);
    }
}

int SegmentAt(const D2D1_RECT_F& r, int count, float x, float y) {
    if (!PtIn(r, x, y) || count <= 0) return -1;
    return std::clamp((int)((x - r.left) / ((r.right - r.left) / count)), 0, count - 1);
}

void DrawPlusGlyph(ID2D1DeviceContext* dc, D2D1_POINT_2F c, float s, D2D1_COLOR_F col, float w) {
    dc->DrawLine(D2D1::Point2F(c.x - s, c.y), D2D1::Point2F(c.x + s, c.y), Brush(dc, col), w);
    dc->DrawLine(D2D1::Point2F(c.x, c.y - s), D2D1::Point2F(c.x, c.y + s), Brush(dc, col), w);
}

// ---- window --------------------------------------------------------------------------------

D2D1_RECT_F AppWindow::sidebar() const {
    auto r = win();
    return D2D1::RectF(r.left, r.top, r.left + S(sidebarW), r.bottom);
}
D2D1_RECT_F AppWindow::toolbar() const {
    auto r = win();
    return D2D1::RectF(r.left + S(sidebarW), r.top, r.right, r.top + S(toolbarH));
}
D2D1_RECT_F AppWindow::body() const {
    auto r = win();
    return D2D1::RectF(r.left + S(sidebarW), r.top + S(toolbarH), r.right, r.bottom);
}
D2D1_POINT_2F AppWindow::lightCenter(int i) const {
    auto r = win();
    return D2D1::Point2F(r.left + S(20) + i * S(20), r.top + S(toolbarH) / 2);
}
int AppWindow::lightAt(float px, float py) const {
    for (int i = 0; i < 3; ++i) { auto c = lightCenter(i); if (std::hypot(px - c.x, py - c.y) <= S(8)) return i; }
    return -1;
}

void AppWindow::create_() {
    create(windowTitle().c_str(), true, false, false);
    makeAppWindow();
    SetWindowTextW(hwnd, windowTitle().c_str());
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)sys::MakeLogoIcon(GetSystemMetrics(SM_CXICON)));
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sys::MakeLogoIcon(GetSystemMetrics(SM_CXSMICON)));
    shell.add(this);
}

void AppWindow::place() {
    RECT m = g.monitor;
    float W = zoomed ? (float)(m.right - m.left) - 2 * M() + S(20) : std::min(S(contentW), (float)(m.right - m.left) * 0.9f);
    float H = zoomed ? (float)(m.bottom - m.top) - 2 * M() - S(80) : std::min(S(contentH), (float)(m.bottom - m.top) * 0.82f);
    int Wi = (int)(W + 2 * M()), Hi = (int)(H + 2 * M());
    int px = m.left + (m.right - m.left - Wi) / 2, py = m.top + std::max(0, (int)((m.bottom - m.top - Hi) / 2) - Si(20));
    if (zoomed) py = m.top + Si(30) - (int)M() + Si(4);
    setBounds(px, py, Wi, Hi);
    setHitRegion({{win(), S(14)}});
}

void AppWindow::openApp() {
    if (g.testMode && !g.headless) return;
    if (!hwnd) { create_(); place(); }
    if (!visible()) {
        opened();
        show(true, true);
        if (!g.headless) SetTimer(hwnd, 77, 500, nullptr);
    }
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    if (!g.headless) apps::ForceForeground(hwnd);
    invalidate();
    RefreshDock();
}

void AppWindow::closeApp() {
    if (!hwnd || !visible()) return;
    menu.close();
    if (focused) { focused->focus = false; focused = nullptr; }
    closed();
    KillTimer(hwnd, 77);
    show(false);
    RefreshDock();
}

void AppWindow::focus(TextEdit* e) {
    if (focused == e) return;
    if (focused) focused->focus = false;
    focused = e;
    if (e) { e->focus = true; e->blinkAt = NowSeconds(); }
    invalidate();
}

void AppWindow::popup(std::vector<MenuItem> items, float px, float py) {
    POINT s = screenPt(px, py);
    menu.open(std::move(items), s.x, s.y);
}

void AppWindow::drawIconSmall(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {}

void AppWindow::drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
    float lx = sidebarW > 0 ? r.left + S(18) : r.left + S(84);
    DrawText(dc, windowTitle(), Font(S(14), Weight::Bold), D2D1::RectF(lx, r.top, r.right - S(200), r.bottom), Pal().text, true);
}

void AppWindow::draw(ID2D1DeviceContext* dc) {
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    AppPal p = Pal();
    D2D1_RECT_F wr = win();
    float rad = S(14);
    for (int i = 14; i >= 1; --i) {
        float t = i / 14.0f, grow = S(26) * t;
        D2D1_RECT_F r = D2D1::RectF(wr.left - grow, wr.top - grow + S(12) * t, wr.right + grow, wr.bottom + grow + S(12) * t);
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad + grow, rad + grow), Brush(dc, Rgba(0, 0, 0, (g.dark ? 0.050f : 0.024f) * (1.0f - t * 0.75f))));
    }
    dc->FillRoundedRectangle(D2D1::RoundedRect(wr, rad, rad), Brush(dc, p.bg));
    // sidebar (clipped to the window's rounded left side)
    if (sidebarW > 0) {
        D2D1_RECT_F sb = sidebar();
        ComPtr<ID2D1RoundedRectangleGeometry> clipG;
        gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(wr, rad, rad), &clipG);
        ComPtr<ID2D1Layer> lay;
        dc->CreateLayer(&lay);
        dc->PushLayer(D2D1::LayerParameters(sb, clipG.Get()), lay.Get());
        dc->FillRectangle(sb, Brush(dc, p.side));
        dc->PopLayer();
        dc->DrawLine(D2D1::Point2F(sb.right - 0.5f, sb.top), D2D1::Point2F(sb.right - 0.5f, sb.bottom), Brush(dc, p.sep), 1.0f);
        dc->PushAxisAlignedClip(sb, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        drawSidebar(dc, D2D1::RectF(sb.left, sb.top + S(toolbarH), sb.right, sb.bottom));
        dc->PopAxisAlignedClip();
    }
    D2D1_RECT_F tb = toolbar();
    dc->DrawLine(D2D1::Point2F(tb.left, tb.bottom), D2D1::Point2F(tb.right, tb.bottom), Brush(dc, p.sep), 1.0f);
    D2D1_RECT_F bd = body();
    {
        ComPtr<ID2D1RoundedRectangleGeometry> clipG;
        gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(wr, rad, rad), &clipG);
        ComPtr<ID2D1Layer> lay;
        dc->CreateLayer(&lay);
        dc->PushLayer(D2D1::LayerParameters(bd, clipG.Get()), lay.Get());
        drawBody(dc, bd);
        dc->PopLayer();
    }
    dc->PushAxisAlignedClip(tb, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    drawToolbar(dc, tb);
    dc->PopAxisAlignedClip();
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(wr.left + 0.5f, wr.top + 0.5f, wr.right - 0.5f, wr.bottom - 0.5f), rad, rad), Brush(dc, p.border), 1.0f);
    // traffic lights
    bool act = g.headless || GetForegroundWindow() == hwnd;
    const uint32_t fill[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
    for (int i = 0; i < 3; ++i) {
        auto c = lightCenter(i);
        D2D1_COLOR_F fc = (act || hoverLights) ? Hex(fill[i]) : (g.dark ? Hex(0x4C4C4E) : Hex(0xD6D6D8));
        if (pressLight == i) { fc.r *= 0.82f; fc.g *= 0.82f; fc.b *= 0.82f; }
        dc->FillEllipse(D2D1::Ellipse(c, S(6), S(6)), Brush(dc, fc));
        if (!hoverLights) continue;
        float k = S(2.6f);
        if (i == 0) {
            dc->DrawLine(D2D1::Point2F(c.x - k, c.y - k), D2D1::Point2F(c.x + k, c.y + k), Brush(dc, Rgba(0.3f, 0, 0, 0.62f)), S(1.1f));
            dc->DrawLine(D2D1::Point2F(c.x - k, c.y + k), D2D1::Point2F(c.x + k, c.y - k), Brush(dc, Rgba(0.3f, 0, 0, 0.62f)), S(1.1f));
        } else if (i == 1) {
            dc->DrawLine(D2D1::Point2F(c.x - S(3.2f), c.y), D2D1::Point2F(c.x + S(3.2f), c.y), Brush(dc, Rgba(0.45f, 0.25f, 0, 0.75f)), S(1.2f));
        } else {
            DrawPlusGlyph(dc, c, S(3), Rgba(0, 0.3f, 0, 0.7f), S(1.2f));
        }
    }
}

HCURSOR AppWindow::cursor() const {
    if (focused && PtIn(focused->box, mx, my)) return LoadCursorW(nullptr, IDC_IBEAM);
    return LoadCursorW(nullptr, IDC_ARROW);
}

void AppWindow::onMouseMove(float px, float py) {
    mx = px; my = py;
    bool hl = PtIn(D2D1::RectF(lightCenter(0).x - S(10), lightCenter(0).y - S(10), lightCenter(2).x + S(10), lightCenter(2).y + S(10)), px, py);
    if (hl != hoverLights) hoverLights = hl;
    if (dragText && focused) focused->mouseMove(px, py);
    move(px, py);
    invalidate();
}

void AppWindow::onMouseLeave() {
    mx = my = -1;
    hoverLights = false;
    invalidate();
}

void AppWindow::onMouseDown(float px, float py, int button) {
    mx = px; my = py;
    CloseAllPopups();
    double now = NowSeconds();
    clicks = (now - lastDown < 0.45 && std::hypot(px - lastDownX, py - lastDownY) < S(5)) ? std::min(clicks + 1, 3) : 1;
    lastDown = now; lastDownX = px; lastDownY = py;
    if (button == 0) {
        int l = lightAt(px, py);
        if (l >= 0) { pressLight = l; if (!g.headless) SetCapture(hwnd); invalidate(); return; }
    }
    if (!g.headless) { SetForegroundWindow(hwnd); SetFocus(hwnd); }
    TextEdit* before = focused;
    down(px, py, button);
    // a click into the focused field moves the caret
    if (button == 0 && focused && focused == before && PtIn(focused->box, px, py)) {
        focused->mouseDown(px, py, GetKeyState(VK_SHIFT) < 0, clicks);
        dragText = true;
        if (!g.headless) SetCapture(hwnd);
    } else if (button == 0 && focused && focused != before && PtIn(focused->box, px, py)) {
        focused->mouseDown(px, py, false, 1);
        dragText = true;
        if (!g.headless) SetCapture(hwnd);
    }
    invalidate();
}

void AppWindow::onDoubleClick(float px, float py) {
    // Windows sends a double click instead of the second press: it counts as the second click, so
    // down() sees clicks == 2 (Calendar: new event, Reminders: new reminder)
    lastDown = NowSeconds();
    lastDownX = px; lastDownY = py;
    clicks = 1;
    onMouseDown(px, py, 0);
    clicks = 2;
    if (focused && PtIn(focused->box, px, py)) focused->mouseDown(px, py, false, 2);
    lastDown = NowSeconds();
    invalidate();
}

void AppWindow::onMouseUp(float px, float py, int button) {
    if (!g.headless && GetCapture() == hwnd) ReleaseCapture();
    if (dragText) { dragText = false; if (focused) focused->mouseUp(); }
    if (pressLight >= 0) {
        int l = lightAt(px, py), was = pressLight;
        pressLight = -1;
        invalidate();
        if (l != was) return;
        if (l == 0) closeApp();
        else if (l == 1) { if (!g.headless) ShowWindow(hwnd, SW_MINIMIZE); }
        else { zoomed = !zoomed; place(); invalidate(); }
        return;
    }
    up(px, py, button);
    invalidate();
}

void AppWindow::onWheel(float delta) {
    if (focused && focused->multiline && PtIn(focused->box, mx, my)) { focused->wheel(delta * S(40)); invalidate(); return; }
    wheel(delta);
    invalidate();
}

bool AppWindow::onKey(UINT vk, bool down) {
    if (!down) return false;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (ctrl && vk == 'W') { closeApp(); return true; }
    if (ctrl && vk == 'M') { if (!g.headless) ShowWindow(hwnd, SW_MINIMIZE); return true; }
    if (keyDown(vk)) { invalidate(); return true; }
    if (focused && focused->key(vk)) { invalidate(); return true; }
    return false;
}

void AppWindow::onChar(wchar_t c) {
    if (GetKeyState(VK_CONTROL) < 0 && c < 32) return;
    if (focused && focused->chr(c)) { invalidate(); return; }
    chr(c);
    invalidate();
}

LRESULT AppWindow::onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) {
    if (msg == WM_NCHITTEST) {
        float px = (float)(GET_X_LPARAM(lp) - x), py = (float)(GET_Y_LPARAM(lp) - y);
        handled = true;
        if (!PtIn(win(), px, py)) return HTTRANSPARENT;
        auto wr = win();
        bool inBar = py < wr.top + S(toolbarH);
        if (inBar && lightAt(px, py) < 0 && !toolbarControl(px, py)) return HTCAPTION;
        return HTCLIENT;
    }
    if (msg == WM_NCLBUTTONDBLCLK) { handled = true; zoomed = !zoomed; place(); invalidate(); return 0; }
    if (msg == WM_NCRBUTTONUP) { handled = true; return 0; }
    if (msg == WM_TIMER && wp == 77) {
        handled = true;
        tick();
        if (focused) invalidate();
        return 0;
    }
    if (msg == WM_ACTIVATE) invalidate();
    return 0;
}

} // namespace q
