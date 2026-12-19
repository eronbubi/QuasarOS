// QuasarOS - the Dock.
#include "dock.h"

namespace q {

Dock* dock = nullptr;

static float BarH() { return S(66); }
static float BottomGap() { return S(6); }
static float Headroom() { return S(76); }
static float SepW() { return S(17); }
static float SidePad() { return S(8); }

bool Dock::init() {
    if (!create(L"QuasarOS Dock", false)) return false;
    RECT m = g.monitor;
    int H = (int)(BarH() + BottomGap() + Headroom());
    setBounds(m.left, m.bottom - H, m.right - m.left, H);
    tip_.stiffness = 700; tip_.damping = 50;
    bounce_ = SettingI(L"dockBounce", 1) != 0;
    dots_ = SettingI(L"dockDots", 1) != 0;
    loadPins();
    refresh();
    show(true);
    return true;
}

void Dock::applySettings() {
    bounce_ = SettingI(L"dockBounce", 1) != 0;
    dots_ = SettingI(L"dockDots", 1) != 0;
    invalidate();
}

static const wchar_t* kSettingsKey = L"quasaros.settings";
static const wchar_t* kFilesKey = L"quasar.files";

// The Explorer pin shows the QuasarOS file manager when it is enabled.
static AppEntry FilesEntry() {
    AppEntry a;
    a.name = T(L"Dateien", L"Files");
    a.launch = apps::FilesExe();
    a.iconPath = a.launch;
    a.parsing = a.launch;
    a.key = kFilesKey;
    return a;
}

// Blue two-tone folder on a light plate (own artwork).
static void DrawFilesIcon(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
    float W = r.right - r.left;
    float body = W * 0.86f;
    D2D1_RECT_F b = RectF(r.left + (W - body) / 2, r.top + (W - body) / 2, body, body);
    FillSquircle(dc, RectF(b.left, b.top + body * 0.025f, body, body), body * 0.225f, Rgba(0, 0, 0, 0.18f));
    FillSquircle(dc, b, body * 0.225f, g.dark ? Hex(0xF2F2F7) : Hex(0xFFFFFF));
    float s = body * 0.66f;
    float x = b.left + (body - s) / 2, y = b.top + (body - s) / 2 + body * 0.02f;
    float rad = s * 0.07f;
    D2D1_ROUNDED_RECT tab{D2D1::RectF(x + s * 0.06f, y + s * 0.14f, x + s * 0.46f, y + s * 0.34f), rad, rad};
    dc->FillRoundedRectangle(tab, Brush(dc, Hex(0x4FA3EC)));
    D2D1_ROUNDED_RECT back{D2D1::RectF(x + s * 0.06f, y + s * 0.2f, x + s * 0.94f, y + s * 0.86f), rad, rad};
    dc->FillRoundedRectangle(back, Brush(dc, Hex(0x4FA3EC)));
    D2D1_ROUNDED_RECT front{D2D1::RectF(x + s * 0.06f, y + s * 0.31f, x + s * 0.94f, y + s * 0.86f), rad, rad};
    dc->FillRoundedRectangle(front, Brush(dc, Hex(0x70BCF7)));
    dc->DrawLine(D2D1::Point2F(x + s * 0.06f + rad, y + s * 0.31f + 0.5f), D2D1::Point2F(x + s * 0.94f - rad, y + s * 0.31f + 0.5f),
                 Brush(dc, Rgba(1, 1, 1, 0.45f)), std::max(1.0f, s * 0.012f));
}

static AppEntry SettingsEntry() {
    AppEntry a;
    a.name = T(L"QuasarOS-Einstellungen", L"QuasarOS Settings");
    a.key = kSettingsKey;
    return a;
}

// System Settings style icon: grey gear on a light plate.
static void DrawSettingsIcon(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
    float W = r.right - r.left;
    float body = W * 0.86f;
    D2D1_RECT_F b = RectF(r.left + (W - body) / 2, r.top + (W - body) / 2, body, body);
    FillSquircle(dc, b, body * 0.225f, g.dark ? Hex(0x48484A) : Hex(0xE3E3E8));
    float cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2;
    D2D1_COLOR_F gc = g.dark ? Hex(0xC7C7CC) : Hex(0x6E6E73);
    auto* gb = Brush(dc, gc);
    float ro = body * 0.36f, ri = body * 0.27f;
    for (int i = 0; i < 12; ++i) {
        float a = i * 3.14159265f / 6;
        dc->DrawLine(D2D1::Point2F(cx + std::cos(a) * ri, cy + std::sin(a) * ri), D2D1::Point2F(cx + std::cos(a) * ro, cy + std::sin(a) * ro), gb, body * 0.09f);
    }
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), body * 0.25f, body * 0.25f), gb, body * 0.07f);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), body * 0.09f, body * 0.09f), gb);
    for (int i = 0; i < 3; ++i) {
        float a = i * 2.0943951f - 1.5708f;
        dc->DrawLine(D2D1::Point2F(cx, cy), D2D1::Point2F(cx + std::cos(a) * body * 0.22f, cy + std::sin(a) * body * 0.22f), gb, body * 0.05f);
    }
}

// Windows end above the reserved space: the Dock glass takes its picture only from below that
// line, so the bottom of a window never shows up in its rim.
bool Dock::sampleClamp(RECT& screen) const {
    RECT m = g.monitor;
    screen = RECT{m.left, m.bottom - reservedHeight() + 1, m.right, m.bottom};
    return true;
}

int Dock::reservedHeight() const { return (int)(BarH() + BottomGap() + S(2)); }

D2D1_RECT_F Dock::barRect() const {
    float left = ((float)w - barW_) / 2;
    float top = (float)h - BottomGap() - BarH();
    return D2D1::RectF(left, top, left + barW_, top + BarH());
}

void Dock::loadPins() {
    pins_.clear();
    KeyFile k;
    if (k.load(g.dataDir + L"\\dock.ini")) {
        for (int i = 0; i < 64; ++i) {
            std::wstring v = k.get(L"pin." + std::to_wstring(i));
            if (v.empty()) break;
            // name|launch|icon|key
            std::vector<std::wstring> parts;
            size_t s = 0, p;
            while ((p = v.find(L'|', s)) != std::wstring::npos) { parts.push_back(v.substr(s, p - s)); s = p + 1; }
            parts.push_back(v.substr(s));
            if (parts.size() < 4) continue;
            AppEntry a;
            a.name = parts[0]; a.launch = parts[1]; a.iconPath = parts[2]; a.key = parts[3]; a.parsing = a.launch;
            pins_.push_back(a);
        }
        if (!pins_.empty()) return;
    }
    // First start: File Explorer, then whatever the user pinned to the Windows taskbar.
    if (const AppEntry* known = apps::ByKey(L"microsoft.windows.explorer")) pins_.push_back(*known);
    else {
        AppEntry e;
        e.name = T(L"Explorer", L"File Explorer");
        e.launch = L"explorer.exe";
        e.iconPath = L"C:\\Windows\\explorer.exe";
        e.key = L"microsoft.windows.explorer";
        pins_.push_back(e);
    }
    for (auto& a : apps::TaskbarPins()) {
        bool dup = false;
        for (auto& p : pins_) dup |= p.key == a.key;
        if (!dup) pins_.push_back(a);
    }
    savePins();
}

void Dock::savePins() {
    KeyFile k;
    for (size_t i = 0; i < pins_.size(); ++i) {
        auto& a = pins_[i];
        k.set(L"pin." + std::to_wstring(i), a.name + L"|" + a.launch + L"|" + a.iconPath + L"|" + a.key);
    }
    k.save(g.dataDir + L"\\dock.ini");
}

void Dock::refresh() {
    auto wins = apps::Windows();
    std::map<std::wstring, bool> running;
    for (auto& wi : wins) running[wi.key] = true;

    // Keep existing animation state for items that stay.
    std::map<std::wstring, Item> old;
    for (auto& it : items_)
        if (it.type == tApp) old[it.app.key] = it;

    std::vector<Item> next;
    auto addApp = [&](const AppEntry& a, bool pinned) {
        Item it;
        auto o = old.find(a.key);
        if (o != old.end()) it = o->second;
        it.type = tApp;
        it.app = a;
        it.pinned = pinned;
        it.running = running.count(a.key) != 0;
        if (it.running) it.bounceStart = 0;
        next.push_back(it);
    };
    bool files = apps::FilesEnabled();
    for (size_t i = 0; i < pins_.size(); ++i) {
        if (files && pins_[i].key == L"microsoft.windows.explorer") addApp(FilesEntry(), true);
        else addApp(pins_[i], true);
        if (i == 0) { Item ap; ap.type = tApps; next.push_back(ap); }   // "Apps" sits next to the file manager
    }
    if (pins_.empty()) { Item ap; ap.type = tApps; next.push_back(ap); }
    // Running apps that are not pinned, in a stable order.
    std::vector<std::wstring> order;
    for (auto& it : items_)
        if (it.type == tApp && !it.pinned) order.push_back(it.app.key);
    for (auto& wi : wins)
        if (std::find(order.begin(), order.end(), wi.key) == order.end()) order.push_back(wi.key);
    for (auto& key : order) {
        bool pinned = false;
        for (auto& p : pins_) pinned |= p.key == key;
        if (files && key == kFilesKey) for (auto& p : pins_) pinned |= p.key == L"microsoft.windows.explorer";
        if (pinned || !running.count(key)) continue;
        if (key == kSettingsKey) continue;
        const WinInfo* wi = nullptr;
        for (auto& x : wins) if (x.key == key) { wi = &x; break; }
        if (!wi) continue;
        addApp(apps::FromWindow(*wi), false);
    }
    // The settings window belongs to QuasarOS itself (its windows are not in the window list).
    if (SettingsOpen()) {
        Item it;
        auto o = old.find(kSettingsKey);
        if (o != old.end()) it = o->second;
        it.type = tApp;
        it.app = SettingsEntry();
        it.running = true;
        it.bounceStart = 0;
        next.push_back(it);
    }
    Item sep; sep.type = tSep; next.push_back(sep);
    Item dl; dl.type = tDownloads; next.push_back(dl);
    Item tr; tr.type = tTrash; next.push_back(tr);
    items_ = std::move(next);
    layoutItems();
    invalidate();
}

void Dock::layoutItems() {
    float xx = 0;
    for (auto& it : items_) {
        it.x = xx;
        xx += it.type == tSep ? SepW() : tileW();
    }
    barW_ = xx + 2 * SidePad();
    float left = ((float)w - barW_) / 2 + SidePad();
    for (auto& it : items_) it.x += left;
    updateRegion();
}

void Dock::updateRegion() {
    D2D1_RECT_F b = barRect();
    float pad = S(14);
    std::vector<RegionRect> rr{{D2D1::RectF(b.left - pad, b.top - pad, b.right + pad, (float)h), S(30) + pad}};
    if (tip_.x > 0.01f || tip_.target > 0) {
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        float ty = b.top - S(46);
        rr.push_back({D2D1::RectF(tipX_ - tw / 2 - pad, ty - pad, tipX_ + tw / 2 + pad, ty + S(30) + pad), S(15) + pad});
    }
    for (auto& it : items_)
        if (it.bounceStart > 0) rr.push_back({D2D1::RectF(it.x, b.top - S(30), it.x + tileW(), b.bottom), 0});
    setHitRegion(rr);
}

float Dock::bounceOffset(const Item& it) const {
    if (it.bounceStart <= 0) return 0;
    double t = NowSeconds() - it.bounceStart;
    if (t > 2.4) return 0;
    double ph = std::fmod(t, 0.6) / 0.6;   // one hop every 0.6 s
    return -S(22) * (float)std::sin(ph * 3.14159265);
}

bool Dock::animating() const {
    if (!tip_.settled()) return true;
    for (auto& it : items_) {
        if (!it.press.settled()) return true;
        if (it.bounceStart > 0) return true;
    }
    return false;
}

void Dock::update(float dt) {
    tip_.step(dt);
    double now = NowSeconds();
    bool regionDirty = false;
    for (auto& it : items_) {
        it.press.step(dt);
        if (it.bounceStart > 0 && (now - it.bounceStart > 2.4 || it.running)) { it.bounceStart = 0; regionDirty = true; }
    }
    if (regionDirty || !tip_.settled()) updateRegion();
}

void Dock::glassShapes(std::vector<GlassShape>& out) {
    GlassShape s;
    s.rect = barRect();
    s.radius = S(30);
    s.group = 0;
    out.push_back(s);
    if (tip_.x > 0.01f) {
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        float ty = barRect().top - S(46);
        GlassShape t;
        t.rect = D2D1::RectF(tipX_ - tw / 2, ty, tipX_ + tw / 2, ty + S(30));
        t.radius = S(15);
        t.opacity = std::clamp(tip_.x, 0.0f, 1.0f);
        t.group = 1;
        t.regular = true;
        t.tintBoost = 0.25f;
        out.push_back(t);
    }
}

void Dock::draw(ID2D1DeviceContext* dc) {
    D2D1_RECT_F b = barRect();
    float isz = iconSize();
    D2D1_COLOR_F dotC = g.dark ? Rgba(1, 1, 1, 0.7f) : Rgba(0, 0, 0, 0.55f);
    for (int i = 0; i < (int)items_.size(); ++i) {
        auto& it = items_[i];
        if (it.type == tSep) {
            float cx = it.x + SepW() / 2;
            dc->FillRectangle(D2D1::RectF(cx - S(0.5f), b.top + S(12), cx + S(0.5f), b.bottom - S(12)),
                              Brush(dc, g.dark ? Rgba(1, 1, 1, 0.22f) : Rgba(0, 0, 0, 0.16f)));
            continue;
        }
        float ix = it.x + (tileW() - isz) / 2;
        float iy = b.top + (BarH() - isz) / 2 - S(2) + bounceOffset(it);
        D2D1_RECT_F ir = RectF(ix, iy, isz, isz);
        switch (it.type) {
        case tApp:
            if (it.app.key == kSettingsKey) DrawSettingsIcon(dc, ir);
            else if (it.app.key == kFilesKey) DrawFilesIcon(dc, ir);
            else DrawAppIcon(dc, it.app.iconPath, ir);
            break;
        case tApps: glyph::AppsGrid(dc, ir); break;
        case tDownloads: {
            PWSTR p = nullptr;
            std::wstring path;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) { path = p; CoTaskMemFree(p); }
            DrawAppIcon(dc, path, ir);
            break;
        }
        case tTrash: DrawAppIcon(dc, L"::{645FF040-5081-101B-9F08-00AA002F954E}", ir); break;
        default: break;
        }
        if (it.press.x > 0.01f) {
            float body = isz * 0.86f;
            FillSquircle(dc, RectF(ix + (isz - body) / 2, iy + (isz - body) / 2, body, body), body * 0.225f,
                         Rgba(0, 0, 0, 0.28f * it.press.x));
        }
        if (it.running && dots_) {
            float cx = it.x + tileW() / 2;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, b.bottom - S(4.5f)), S(2), S(2)), Brush(dc, dotC));
        }
    }
    if (tip_.x > 0.01f) {
        float a = std::clamp(tip_.x, 0.0f, 1.0f);
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        float ty = b.top - S(46);
        DrawText(dc, tipText_, Font(S(13), Weight::Regular, true), D2D1::RectF(tipX_ - tw / 2, ty, tipX_ + tw / 2, ty + S(30)),
                 g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a));
    }
}

int Dock::itemAt(float mx, float my) const {
    D2D1_RECT_F b = barRect();
    if (my < b.top - S(4) || my > (float)h) return -1;
    for (int i = 0; i < (int)items_.size(); ++i) {
        float wdt = items_[i].type == tSep ? SepW() : tileW();
        if (mx >= items_[i].x && mx < items_[i].x + wdt) return items_[i].type == tSep ? -1 : i;
    }
    return -1;
}

static std::wstring ItemName(int type, const AppEntry& a) {
    switch (type) {
    case 1: return T(L"Apps", L"Apps");
    case 3: return T(L"Downloads", L"Downloads");
    case 4: return T(L"Papierkorb", L"Trash");
    default: return a.name;
    }
}

void Dock::onMouseMove(float mx, float my) {
    int i = itemAt(mx, my);
    if (i != hover_) {
        hover_ = i;
        if (i >= 0 && !menu_.isOpen()) {
            tipText_ = ItemName(items_[i].type, items_[i].app);
            tipX_ = items_[i].x + tileW() / 2;
            tip_.target = 1;
        } else {
            tip_.target = 0;
        }
        updateRegion();
        invalidate();
    }
}

void Dock::onMouseLeave() {
    hover_ = -1;
    tip_.target = 0;
    if (pressed_ >= 0) { items_[pressed_].press.target = 0; pressed_ = -1; }
    invalidate();
}

void Dock::onMouseDown(float mx, float my, int button) {
    int i = itemAt(mx, my);
    if (i < 0) return;
    if (button == 0) {
        pressed_ = i;
        items_[i].press.stiffness = 900; items_[i].press.damping = 55;
        items_[i].press.target = 1;
        invalidate();
    }
}

void Dock::onMouseUp(float mx, float my, int button) {
    int i = itemAt(mx, my);
    if (pressed_ >= 0) { items_[pressed_].press.target = 0; }
    int was = pressed_;
    pressed_ = -1;
    if (i < 0) return;
    if (button == 1) { contextMenu(i); return; }
    if (i != was) return;
    tip_.target = 0;
    auto& it = items_[i];
    switch (it.type) {
    case tApp:
        if (it.app.key == kSettingsKey) OpenSettings();
        else if (it.running) apps::ActivateApp(it.app.key);
        else {
            apps::Launch(it.app);
            if (bounce_) { it.bounceStart = NowSeconds(); updateRegion(); }
        }
        break;
    case tApps: ToggleApps(); break;
    case tDownloads: {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) {
            if (apps::FilesEnabled()) apps::OpenInFiles(p);
            else apps::Open(p);
            CoTaskMemFree(p);
        }
        break;
    }
    case tTrash: apps::Open(L"shell:RecycleBinFolder"); break;
    default: break;
    }
    invalidate();
}

void Dock::contextMenu(int i) {
    tip_.target = 0;
    auto it = items_[i];
    std::vector<MenuItem> m;
    if (it.type == tApp && it.app.key == kSettingsKey) {
        MenuItem show;
        show.text = T(L"Einblenden", L"Show");
        show.action = [] { OpenSettings(); };
        m.push_back(show);
        m.push_back(MenuItem::Sep());
        MenuItem quit;
        quit.text = T(L"Beenden", L"Quit");
        quit.action = [] { CloseSettings(); };
        m.push_back(quit);
    } else if (it.type == tApp) {
        std::vector<WinInfo> wins;
        for (auto& wi : apps::Windows())
            if (wi.key == it.app.key) wins.push_back(wi);
        for (auto& wi : wins) {
            MenuItem mi;
            mi.text = wi.title;
            mi.checked = wi.hwnd == focus.hwnd;
            mi.action = [h = wi.hwnd] { apps::ForceForeground(h); };
            m.push_back(mi);
        }
        if (!wins.empty()) m.push_back(MenuItem::Sep());
        MenuItem opts;
        opts.text = T(L"Optionen", L"Options");
        MenuItem keep;
        keep.text = T(L"Im Dock behalten", L"Keep in Dock");
        keep.checked = it.pinned;
        AppEntry app = it.app;
        keep.action = [this, app] {
            std::wstring k = app.key == kFilesKey ? std::wstring(L"microsoft.windows.explorer") : app.key;
            auto f = std::find_if(pins_.begin(), pins_.end(), [&](const AppEntry& p) { return p.key == k; });
            if (f != pins_.end()) pins_.erase(f);
            else pins_.push_back(app);
            savePins();
            refresh();
        };
        opts.sub.push_back(keep);
        std::wstring exe = app.launch;
        if (exe.find(L'\\') != std::wstring::npos) {
            MenuItem show;
            show.text = T(L"Im Explorer zeigen", L"Show in Explorer");
            show.action = [exe] {
                std::wstring args = L"/select,\"" + exe + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            };
            opts.sub.push_back(show);
        }
        m.push_back(opts);
        m.push_back(MenuItem::Sep());
        if (it.running) {
            MenuItem all;
            all.text = T(L"Alle Fenster einblenden", L"Show All Windows");
            all.action = [key = app.key] { apps::ActivateApp(key); };
            m.push_back(all);
            MenuItem hide;
            hide.text = T(L"Ausblenden", L"Hide");
            hide.action = [key = app.key] { for (auto& w : apps::Windows()) if (w.key == key) ShowWindow(w.hwnd, SW_MINIMIZE); };
            m.push_back(hide);
            MenuItem quit;
            quit.text = T(L"Beenden", L"Quit");
            quit.action = [key = app.key] { apps::CloseApp(key); };
            m.push_back(quit);
        } else {
            MenuItem open;
            open.text = T(L"Öffnen", L"Open");
            open.action = [app] { apps::Launch(app); };
            m.push_back(open);
        }
    } else if (it.type == tTrash) {
        MenuItem open;
        open.text = T(L"Öffnen", L"Open");
        open.action = [] { apps::Open(L"shell:RecycleBinFolder"); };
        m.push_back(open);
        MenuItem empty;
        empty.text = T(L"Papierkorb entleeren …", L"Empty Trash…");
        // The shell asks for confirmation itself.
        empty.action = [] { SHEmptyRecycleBinW(nullptr, nullptr, 0); };
        m.push_back(empty);
    } else if (it.type == tDownloads) {
        MenuItem open;
        open.text = T(L"„Downloads“ öffnen", L"Open “Downloads”");
        open.action = [] {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) {
                if (apps::FilesEnabled()) apps::OpenInFiles(p);
                else apps::Open(p);
                CoTaskMemFree(p);
            }
        };
        m.push_back(open);
    } else if (it.type == tApps) {
        MenuItem open;
        open.text = T(L"Öffnen", L"Open");
        open.action = [] { ToggleApps(); };
        m.push_back(open);
    }
    if (m.empty()) return;
    // Open above the icon, horizontally centred on it.
    float cx = it.x + tileW() / 2;
    D2D1_RECT_F b = barRect();
    float mh = 0;
    for (auto& mi : m) mh += mi.separator ? S(11) : S(24);
    mh += S(10);
    menu_.open(std::move(m), x + (int)(cx - S(100)), y + (int)(b.top - S(10) - mh), [this] { invalidate(); });
}

} // namespace q
