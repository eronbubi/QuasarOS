// QuasarOS - Notification Center (a click on the clock, like macOS): the notifications of this
// session as glass cards, newest first, and a calendar widget below them.
#include "shell.h"
#include "island.h"
#include "qapps.h"
#include "glass.h"
#include "capture.h"

namespace q {

void ToggleNotificationCenter();
void NotificationCenterOnGlobalClick(POINT p);

namespace {

class NotifCenter : public Layer {
public:
    bool open = false;
    Spring appear;
    std::vector<NotifyEntry> items;
    struct Card { D2D1_RECT_F r; int index; };   // index -1: calendar
    std::vector<Card> cards;
    D2D1_RECT_F clearRect{}, headRect{};
    int hover = -1;
    bool hoverClear = false;
    double closedAt = 0;
    bool lightHead = true;          // heading text light (dark desktop behind it) or dark

    float colW() const { return S(352); }
    float margin() const { return S(glassParams.shadowRadius) + S(10); }
    float slide() const { return (1.0f - std::clamp(appear.x, 0.0f, 1.0f)) * S(36); }

    void init() {
        create(L"QuasarOS Notification Center", false);
        appear.stiffness = 480;
        appear.damping = 34;
        shell.add(this);
    }

    void layout() {
        cards.clear();
        float m = margin(), yy = m;
        float cardH = S(76), gap = S(10);
        RECT mon = g.monitor;
        float maxH = (float)(mon.bottom - mon.top) - S(26) - S(90);
        headRect = D2D1::RectF(m, yy, m + colW(), yy + S(30));
        clearRect = items.empty() ? D2D1::RectF(0, 0, 0, 0) : D2D1::RectF(m + colW() - S(80), yy + S(4), m + colW() - S(6), yy + S(26));
        yy += S(36);
        float calH = S(206);
        for (int i = 0; i < (int)items.size(); ++i) {
            if (yy + cardH + gap + calH > maxH) break;
            cards.push_back({D2D1::RectF(m, yy, m + colW(), yy + cardH), i});
            yy += cardH + gap;
        }
        if (items.empty()) yy += S(34);   // "No notifications"
        cards.push_back({D2D1::RectF(m, yy + S(6), m + colW(), yy + S(6) + calH), -1});
        yy += S(6) + calH;
        int W = (int)std::ceil(colW() + 2 * m), H = (int)std::ceil(yy + m);
        setBounds(mon.right - W + (int)m - Si(8), mon.top + Si(26) + Si(4) - (int)m, W, H);
    }

    void toggle() {
        if (open) { close(); return; }
        if (NowSeconds() - closedAt < 0.3) return;   // the click on the clock that just closed it
        items = IslandNotifyHistory();
        layout();
        RECT hr{x + (LONG)headRect.left, y + (LONG)headRect.top, x + (LONG)headRect.right, y + (LONG)headRect.bottom};
        float l = capture.luma(hr);
        lightHead = l < 0 || l < 0.55f;
        open = true;
        appear.snap(0);
        appear.target = 1;
        hover = -1;
        show(true);
        invalidate();
    }

    void close() {
        if (!open) return;
        open = false;
        closedAt = NowSeconds();
        appear.target = 0;
        invalidate();
    }

    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) show(false);
    }
    bool animating() const override { return !appear.settled(); }

    void glassShapes(std::vector<GlassShape>& out) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f), dx = slide();
        for (auto& c : cards) {
            GlassShape s;
            s.rect = D2D1::RectF(c.r.left + dx, c.r.top, c.r.right + dx, c.r.bottom);
            s.radius = S(20);
            s.opacity = a;
            s.regular = true;
            s.tintBoost = 0.30f;
            out.push_back(s);
        }
    }

    static std::wstring Ago(double at) {
        double s = NowSeconds() - at;
        if (s < 60) return T(L"jetzt", L"now");
        if (s < 3600) return TF(L"vor %s Min.", L"%s min ago", std::to_wstring((int)(s / 60)));
        return TF(L"vor %s Std.", L"%s h ago", std::to_wstring((int)(s / 3600)));
    }

    void drawCalendar(ID2D1DeviceContext* dc, D2D1_RECT_F r, float a) {
        bool dark = g.dark;
        D2D1_COLOR_F fg = dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a);
        D2D1_COLOR_F dim = dark ? Rgba(1, 1, 1, 0.45f * a) : Rgba(0, 0, 0, 0.40f * a);
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t month[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"MMMM", month, 64, nullptr);
        if (month[0]) month[0] = (wchar_t)towupper(month[0]);
        float pad = S(16);
        DrawText(dc, month, Font(S(13), Weight::Bold), D2D1::RectF(r.left + pad, r.top + S(10), r.right - pad, r.top + S(30)), Hex(0xFF3B30, a));
        // Weeks start on Monday, except in English (Sunday), like the system calendars.
        bool sunday = g.lang == Lang::en;
        float gx = r.left + pad, gw = (r.right - r.left - 2 * pad) / 7, gy = r.top + S(36), rowH = S(24);
        for (int i = 0; i < 7; ++i) {
            int day = sunday ? i : (i + 1) % 7;   // 0 Sunday
            wchar_t nm[16] = {};
            GetLocaleInfoEx(LocaleName(), LOCALE_SSHORTESTDAYNAME1 + (day + 6) % 7, nm, 16);
            DrawText(dc, nm, Font(S(10.5f), Weight::Semibold, true), D2D1::RectF(gx + gw * i, gy, gx + gw * (i + 1), gy + rowH), dim);
        }
        SYSTEMTIME first = st;
        first.wDay = 1;
        FILETIME ft;
        SystemTimeToFileTime(&first, &ft);
        FileTimeToSystemTime(&ft, &first);   // fills wDayOfWeek
        int startCol = sunday ? first.wDayOfWeek : (first.wDayOfWeek + 6) % 7;
        static const int dim_[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int days = dim_[st.wMonth - 1];
        if (st.wMonth == 2 && ((st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0)) days = 29;
        for (int d = 1; d <= days; ++d) {
            int idx = startCol + d - 1, row = idx / 7, col = idx % 7;
            D2D1_RECT_F cr = D2D1::RectF(gx + gw * col, gy + rowH * (row + 1), gx + gw * (col + 1), gy + rowH * (row + 2));
            bool today = d == st.wDay;
            if (today) {
                float cx = (cr.left + cr.right) / 2, cy = (cr.top + cr.bottom) / 2;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(10.5f), S(10.5f)), Brush(dc, Hex(0xFF3B30, a)));
            }
            DrawText(dc, std::to_wstring(d), Font(S(11.5f), today ? Weight::Bold : Weight::Regular, true), cr, today ? Rgba(1, 1, 1, a) : fg);
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f), dx = slide();
        D2D1_MATRIX_3X2_F old;
        dc->GetTransform(&old);
        dc->SetTransform(D2D1::Matrix3x2F::Translation(dx, 0) * old);
        bool dark = g.dark;
        D2D1_COLOR_F fg = dark ? Rgba(1, 1, 1, 0.94f * a) : Rgba(0, 0, 0, 0.86f * a);
        D2D1_COLOR_F dim = dark ? Rgba(1, 1, 1, 0.55f * a) : Rgba(0, 0, 0, 0.50f * a);
        // The heading sits on the desktop: light or dark text depending on what is behind it.
        D2D1_COLOR_F head = lightHead ? Rgba(1, 1, 1, 0.95f * a) : Rgba(0, 0, 0, 0.82f * a);
        DrawText(dc, T(L"Mitteilungen", L"Notifications"), Font(S(15), Weight::Bold), headRect, head);
        if (!items.empty()) {
            D2D1_ROUNDED_RECT rr{clearRect, S(11), S(11)};
            D2D1_COLOR_F pill = lightHead ? Rgba(1, 1, 1, (hoverClear ? 0.34f : 0.22f) * a) : Rgba(0, 0, 0, (hoverClear ? 0.16f : 0.09f) * a);
            dc->FillRoundedRectangle(rr, Brush(dc, pill));
            DrawText(dc, T(L"Löschen", L"Clear"), Font(S(12), Weight::Medium, true), clearRect, head);
        } else {
            D2D1_COLOR_F soft = head;
            soft.a *= 0.8f;
            DrawText(dc, T(L"Keine Mitteilungen", L"No Notifications"), Font(S(13)),
                     D2D1::RectF(headRect.left, headRect.bottom + S(4), headRect.right, headRect.bottom + S(30)), soft);
        }
        for (auto& c : cards) {
            if (c.index < 0) { drawCalendar(dc, c.r, a); continue; }
            const NotifyEntry& n = items[c.index];
            if (c.index == hover) {
                D2D1_ROUNDED_RECT hr{c.r, S(20), S(20)};
                dc->FillRoundedRectangle(hr, Brush(dc, dark ? Rgba(1, 1, 1, 0.06f * a) : Rgba(1, 1, 1, 0.25f * a)));
            }
            float pad = S(14), icon = S(34);
            float cy = (c.r.top + c.r.bottom) / 2;
            if (n.icon.rfind(L"quasaros:", 0) == 0 && qapps::Has(L"quasaros." + n.icon.substr(9)))   // the built-in apps
                qapps::DrawIcon(dc, n.icon.substr(9), D2D1::RectF(c.r.left + pad, cy - icon / 2, c.r.left + pad + icon, cy + icon / 2), a);
            else if (!n.icon.empty())
                if (ID2D1Bitmap* b = IconFor(dc, n.icon, (int)icon))
                    dc->DrawBitmap(b, D2D1::RectF(c.r.left + pad, cy - icon / 2, c.r.left + pad + icon, cy + icon / 2), a);
            float tx = c.r.left + pad + icon + S(12), tr = c.r.right - pad;
            std::wstring ago = Ago(n.at);
            float agoW = MeasureText(ago, Font(S(11))).width;
            DrawText(dc, n.title.empty() ? n.app : n.title, Font(S(13), Weight::Semibold),
                     D2D1::RectF(tx, c.r.top + S(12), tr - agoW - S(8), c.r.top + S(30)), fg, true);
            DrawTextRight(dc, ago, Font(S(11)), D2D1::RectF(tr - agoW - S(4), c.r.top + S(13), tr, c.r.top + S(29)), dim);
            DrawText(dc, n.text.empty() ? n.app : n.text, Font(S(12)), D2D1::RectF(tx, c.r.top + S(31), tr, c.r.bottom - S(8)), dim, true);
        }
        dc->SetTransform(old);
    }

    int cardAt(float mx, float my) const {
        for (auto& c : cards)
            if (c.index >= 0 && mx >= c.r.left && mx < c.r.right && my >= c.r.top && my < c.r.bottom) return c.index;
        return -1;
    }
    bool inClear(float mx, float my) const {
        return !items.empty() && mx >= clearRect.left && mx < clearRect.right && my >= clearRect.top && my < clearRect.bottom;
    }
    void onMouseMove(float mx, float my) override {
        int i = cardAt(mx, my);
        bool hc = inClear(mx, my);
        if (i != hover || hc != hoverClear) { hover = i; hoverClear = hc; invalidate(); }
    }
    void onMouseLeave() override {
        if (hover >= 0 || hoverClear) { hover = -1; hoverClear = false; invalidate(); }
    }
    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (inClear(mx, my)) {
            IslandNotifyClear();
            items.clear();
            layout();
            invalidate();
            return;
        }
        int i = cardAt(mx, my);
        if (i >= 0) {
            auto f = items[i].onClick;
            close();
            if (f) f();
        }
    }
};

NotifCenter* g_nc = nullptr;

} // namespace

void ToggleNotificationCenter() {
    if (!g_nc) { g_nc = new NotifCenter(); g_nc->init(); }
    g_nc->toggle();
}

void NotificationCenterOnGlobalClick(POINT p) {
    if (!g_nc || !g_nc->open) return;
    RECT r{g_nc->x, g_nc->y, g_nc->x + g_nc->w, g_nc->y + g_nc->h};
    if (!PtInRect(&r, p)) g_nc->close();
}

} // namespace q
