// QuasarOS - glass popup menus.
#include "popup.h"

namespace q {

static std::vector<PopupMenu*> g_open;

static float ItemH() { return S(24); }
static float SepH() { return S(11); }
static float HeaderH() { return S(22); }
static float Margin() { return S(glassParams.shadowRadius) + S(8); }
float PopupMargin() { return Margin(); }

std::wstring ShortcutLabel(bool ctrl, bool shift, bool alt, const std::wstring& key) {
    std::wstring s;
    if (ctrl) s += L"\u2303";
    if (alt) s += L"\u2325";
    if (shift) s += L"\u21E7";
    return s + key;
}

void CloseAllPopups() {
    auto copy = g_open;
    for (auto* p : copy) p->close();
}

bool AnyPopupOpen() { return !g_open.empty(); }

void PopupsOnGlobalClick(POINT p) {
    if (g_open.empty()) return;
    // Clicks on QuasarOS layers are handled by those layers themselves.
    HWND under = WindowFromPoint(p);
    for (Layer* l : shell.layers)
        if (l->hwnd == under && l->visible()) return;
    CloseAllPopups();
}

bool PopupMenu::containsScreenPoint(POINT p) const {
    if (!open_) return false;
    float m = Margin();
    if (p.x >= x + m && p.x < x + m + menuW_ && p.y >= y + m && p.y < y + m + menuH_) return true;
    return child_ && child_->containsScreenPoint(p);
}

void PopupMenu::layoutRows() {
    rows_.clear();
    pad_ = S(5);
    float yy = pad_;
    float maxText = 0, maxShort = 0;
    bool anySub = false;
    for (int i = 0; i < (int)items_.size(); ++i) {
        auto& it = items_[i];
        float h = it.separator ? SepH() : it.header ? HeaderH() : ItemH();
        rows_.push_back({yy, h, i});
        yy += h;
        if (!it.separator) {
            maxText = std::max(maxText, MeasureText(it.text, Font(S(13), it.header ? Weight::Semibold : Weight::Regular)).width);
            if (!it.shortcut.empty()) maxShort = std::max(maxShort, MeasureText(it.shortcut, Font(S(13))).width);
            anySub |= !it.sub.empty();
        }
    }
    menuH_ = yy + pad_;
    menuW_ = std::max(S(190), S(26) + maxText + (maxShort > 0 ? maxShort + S(34) : S(20)) + (anySub ? S(18) : 0) + S(8));
}

void PopupMenu::open(std::vector<MenuItem> items, int sx, int sy, std::function<void()> onClose, bool alignRight) {
    if (!hwnd) create(L"QuasarOS Menu", false);
    // A submenu of the previous contents must not survive (it would act on the old items).
    if (child_) child_->close();
    childIndex_ = -1;
    items_ = std::move(items);
    onClose_ = std::move(onClose);
    hover_ = -1;
    layoutRows();
    // No scrolling: a menu taller than the screen loses its last rows.
    {
        RECT mon0 = g.monitor;
        float maxH = (float)(mon0.bottom - mon0.top) - S(16);
        while (menuH_ > maxH && items_.size() > 1) { items_.pop_back(); layoutRows(); }
    }
    float m = Margin();
    int lx = sx - (int)m - (alignRight ? (int)menuW_ : 0);
    int ly = sy - (int)m;
    // Keep the menu on screen.
    RECT mon = g.monitor;
    if (lx + m + menuW_ > mon.right - S(4)) lx = (int)(mon.right - S(4) - menuW_ - m);
    if (lx + m < mon.left + S(4)) lx = (int)(mon.left + S(4) - m);
    if (ly + m + menuH_ > mon.bottom - S(4)) ly = (int)(mon.bottom - S(4) - menuH_ - m);
    if (ly + m < mon.top + S(4)) ly = (int)(mon.top + S(4) - m);
    setBounds(lx, ly, (int)(menuW_ + 2 * m), (int)(menuH_ + 2 * m));
    D2D1_RECT_F full = menuRect();
    float drop = S(26);
    float dx = std::clamp((float)(sx - lx) - (alignRight ? drop : 0), full.left, full.right - drop);
    float dy = std::clamp((float)(sy - ly), full.top, std::max(full.top, full.bottom - drop));
    seed_ = RectF(dx, dy, drop, drop);
    if (hasFrom_) {
        hasFrom_ = false;
        D2D1_RECT_F f = D2D1::RectF(std::max((float)(from_.left - x), S(2)), std::max((float)(from_.top - y), S(2)),
                                    std::min((float)(from_.right - x), (float)w - S(2)), std::min((float)(from_.bottom - y), (float)h - S(2)));
        if (f.right - f.left > S(8) && f.bottom - f.top > S(6)) seed_ = f;
    }
    growing_ = true;
    setHitRegion({});
    appear_.stiffness = 620; appear_.damping = 34;   // a little overshoot, like macOS menus
    appear_.snap(0.0f);
    appear_.target = 1.0f;
    if (std::find(g_open.begin(), g_open.end(), this) == g_open.end()) g_open.push_back(this);
    if (std::find(shell.layers.begin(), shell.layers.end(), (Layer*)this) == shell.layers.end()) shell.add(this);
    open_ = true;
    show(true);
}

void PopupMenu::close() {
    if (child_) child_->close();
    if (!open_) return;
    open_ = false;
    show(false);
    g_open.erase(std::remove(g_open.begin(), g_open.end(), this), g_open.end());
    auto cb = std::move(onClose_);
    onClose_ = nullptr;
    if (cb) cb();
}

void PopupMenu::update(float dt) {
    appear_.step(dt);
    if (growing_ && appear_.settled()) {
        growing_ = false;
        setHitRegion({{menuRect(), S(12)}});
    }
}

D2D1_RECT_F PopupMenu::menuRect() const {
    float m = Margin();
    return RectF(m, m, menuW_, menuH_);
}

// Out of the button: the width leads, the height follows, both swing out a little.
D2D1_RECT_F PopupMenu::glassRect() const {
    float t = appear_.x, v = t < 1 ? 0.5f * t + 0.5f * t * t * (3 - 2 * t) : t;
    D2D1_RECT_F a = MixRect(seed_, menuRect(), t), b = MixRect(seed_, menuRect(), v);
    return D2D1::RectF(a.left, b.top, a.right, b.bottom);
}

void PopupMenu::glassShapes(std::vector<GlassShape>& out) {
    GlassShape s;
    s.rect = glassRect();
    float round = std::min(seed_.right - seed_.left, seed_.bottom - seed_.top) / 2;
    s.radius = round + (S(12) - round) * std::clamp(appear_.x, 0.0f, 1.0f);
    s.opacity = std::clamp(appear_.x * 5, 0.0f, 1.0f);
    s.regular = true;
    s.tintBoost = 0.26f;
    out.push_back(s);
}

int PopupMenu::rowAt(float py) const {
    float m = Margin();
    for (auto& r : rows_)
        if (py >= m + r.y && py < m + r.y + r.h) return r.index;
    return -1;
}

void PopupMenu::draw(ID2D1DeviceContext* dc) {
    float m = Margin();
    float a = std::clamp((appear_.x - 0.35f) / 0.5f, 0.0f, 1.0f);   // the rows appear once there is room for them
    if (a <= 0) return;
    struct Clip {
        ID2D1DeviceContext* dc;
        ~Clip() { dc->PopAxisAlignedClip(); }
    } clip{dc};
    dc->PushAxisAlignedClip(glassRect(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.86f * a);
    D2D1_COLOR_F dim = g.dark ? Rgba(1, 1, 1, 0.32f * a) : Rgba(0, 0, 0, 0.28f * a);
    D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.50f * a) : Rgba(0, 0, 0, 0.45f * a);
    D2D1_COLOR_F accent = Accent(a);
    for (auto& r : rows_) {
        auto& it = items_[r.index];
        float top = m + r.y;
        if (it.separator) {
            dc->FillRectangle(D2D1::RectF(m + S(12), top + r.h / 2 - S(0.5f), m + menuW_ - S(12), top + r.h / 2 + S(0.5f)),
                              Brush(dc, g.dark ? Rgba(1, 1, 1, 0.14f * a) : Rgba(0, 0, 0, 0.11f * a)));
            continue;
        }
        bool hot = r.index == hover_ && !it.disabled;
        if (hot) {
            D2D1_ROUNDED_RECT rr{D2D1::RectF(m + S(5), top, m + menuW_ - S(5), top + r.h), S(6), S(6)};
            dc->FillRoundedRectangle(rr, Brush(dc, accent));
        }
        D2D1_COLOR_F c = hot ? Rgba(1, 1, 1, a) : it.header ? sub : it.disabled ? dim : label;
        IDWriteTextFormat* f = Font(it.header ? S(11) : S(13), it.header ? Weight::Semibold : Weight::Regular);
        if (IsRtl()) {
            // Arabic: mirrored rows like macOS (check mark and text on the right, shortcuts and arrows on the left).
            float R = m + menuW_;
            if (it.checked) DrawText(dc, L"\u2713", Font(S(12), Weight::Semibold), D2D1::RectF(R - S(24), top, R - S(10), top + r.h), c);
            DrawTextRight(dc, it.text, f, D2D1::RectF(m + S(14), top, R - (it.header ? S(14) : S(26)), top + r.h), c, true);
            if (!it.shortcut.empty()) {
                auto* sf = Font(S(13));
                float sw = MeasureText(it.shortcut, sf).width;
                DrawText(dc, it.shortcut, sf, D2D1::RectF(m + S(10), top, m + S(14) + sw, top + r.h), hot ? c : (it.disabled ? dim : sub));
            }
            if (!it.sub.empty()) {
                float cx = m + S(16), cy = top + r.h / 2;
                auto* b = Brush(dc, hot ? c : sub);
                dc->DrawLine(D2D1::Point2F(cx + S(3), cy - S(4)), D2D1::Point2F(cx - S(1), cy), b, S(1.6f));
                dc->DrawLine(D2D1::Point2F(cx - S(1), cy), D2D1::Point2F(cx + S(3), cy + S(4)), b, S(1.6f));
            }
            continue;
        }
        if (it.checked) DrawText(dc, L"\u2713", Font(S(12), Weight::Semibold), D2D1::RectF(m + S(10), top, m + S(24), top + r.h), c);
        DrawText(dc, it.text, f, D2D1::RectF(m + (it.header ? S(14) : S(26)), top, m + menuW_ - S(14), top + r.h), c, true);
        if (!it.shortcut.empty()) {
            auto* sf = Font(S(13));
            float sw = MeasureText(it.shortcut, sf).width;
            DrawText(dc, it.shortcut, sf, D2D1::RectF(m + menuW_ - S(14) - sw, top, m + menuW_ - S(10), top + r.h),
                     hot ? c : (it.disabled ? dim : sub));
        }
        if (!it.sub.empty()) {
            float cx = m + menuW_ - S(16), cy = top + r.h / 2;
            auto* b = Brush(dc, hot ? c : sub);
            dc->DrawLine(D2D1::Point2F(cx - S(3), cy - S(4)), D2D1::Point2F(cx + S(1), cy), b, S(1.6f));
            dc->DrawLine(D2D1::Point2F(cx + S(1), cy), D2D1::Point2F(cx - S(3), cy + S(4)), b, S(1.6f));
        }
    }
}

void PopupMenu::openSub(int index) {
    if (childIndex_ == index && child_ && child_->isOpen()) return;
    if (child_) child_->close();
    childIndex_ = index;
    if (index < 0 || items_[index].sub.empty() || items_[index].disabled) return;
    if (!child_) { child_ = std::make_unique<PopupMenu>(); child_->parent_ = this; }
    float m = Margin();
    float rowY = 0;
    for (auto& r : rows_) if (r.index == index) rowY = r.y;
    LONG rowTop = y + (LONG)(m + rowY), edge = x + (LONG)(IsRtl() ? m : m + menuW_);
    child_->growFrom(IsRtl() ? RECT{edge, rowTop, edge + Si(40), rowTop + (LONG)ItemH()} : RECT{edge - Si(40), rowTop, edge, rowTop + (LONG)ItemH()});
    if (IsRtl()) child_->open(items_[index].sub, x + (int)(m + S(4)), y + (int)(m + rowY - S(5)), nullptr, true);   // opens to the left
    else child_->open(items_[index].sub, x + (int)(m + menuW_ - S(4)), y + (int)(m + rowY - S(5)));
}

void PopupMenu::onMouseMove(float mx, float my) {
    float m = Margin();
    int r = (mx >= m && mx < m + menuW_) ? rowAt(my) : -1;
    if (r >= 0 && (items_[r].separator || items_[r].header)) r = -1;
    if (r != hover_) {
        hover_ = r;
        invalidate();
        if (r >= 0 && !items_[r].sub.empty()) openSub(r);
        else if (r >= 0 && child_) { child_->close(); childIndex_ = -1; }
    }
}

void PopupMenu::onMouseLeave() {
    if (child_ && child_->isOpen()) return;   // keep the row lit while the submenu is used
    hover_ = -1;
    invalidate();
}

void PopupMenu::onMouseUp(float mx, float my, int) {
    float m = Margin();
    if (!(mx >= m && mx < m + menuW_ && my >= m && my < m + menuH_)) {
        if (!growing_) CloseAllPopups();   // the button that opened the menu is let go while it grows
        return;
    }
    int r = rowAt(my);
    if (r < 0) return;
    auto& it = items_[r];
    if (it.separator || it.header || it.disabled) return;
    if (!it.sub.empty()) { openSub(r); return; }
    auto action = it.action;
    CloseAllPopups();
    if (action) action();
}

} // namespace q
