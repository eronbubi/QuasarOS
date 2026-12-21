// QuasarOS - the Dock.
#include "dock.h"
#include "windowfx.h"
#include "qapps.h"

namespace q {
void ShowDownloadsStack(int anchorX, int anchorTop);

Dock* dock = nullptr;

static float BarH() { return S(66); }
static float BottomGap() { return S(6); }
static float Headroom() { return S(160); }   // tooltips, bouncing, magnified icons, dragged icons
static float SepW() { return S(17); }
static float SidePad() { return S(8); }

bool Dock::init() {
    if (!create(L"QuasarOS Dock", false)) return false;
    RECT m = g.monitor;
    int H = (int)(BarH() + BottomGap() + Headroom());
    setBounds(m.left, m.bottom - H, m.right - m.left, H);
    tip_.stiffness = 700; tip_.damping = 50;
    mag_.stiffness = 260; mag_.damping = 30;
    applySettings();
    loadPins();
    refresh();
    show(true);
    return true;
}

void Dock::applySettings() {
    bounce_ = SettingI(L"dockBounce", 1) != 0;
    dots_ = SettingI(L"dockDots", 1) != 0;
    bool rec = SettingI(L"dockRecents", 1) != 0;
    if (rec != recents_) { recents_ = rec; if (!firstRefresh_) refresh(); }
    magOn_ = SettingI(L"dockMagnify", 1) != 0;
    magMax_ = std::clamp(SettingI(L"dockMagnifySize", 165) / 100.0f, 1.0f, 2.2f);
    layoutItems();
    invalidate();
}

int Dock::indexOfKey(const std::wstring& key) const {
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[i].type == tApp && !items_[i].dying && items_[i].app.key == key) return i;
    return -1;
}

static const wchar_t* kSettingsKey = L"quasaros.settings";
static const wchar_t* kFilesKey = L"quasar.files";
static const wchar_t* kAppyKey = L"quasaros.desktopappy";
namespace macdesk { bool AppyOpen(); void ShowAppy(); void HideAppy(); }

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

static AppEntry AppyEntry() {
    AppEntry a;
    a.name = L"DesktopAppy";
    a.key = kAppyKey;
    return a;
}

// DesktopAppy: a small desktop (wallpaper blue, three icons) on a light plate (own artwork).
static void DrawAppyIcon(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
    float W = r.right - r.left;
    float body = W * 0.86f;
    D2D1_RECT_F b = RectF(r.left + (W - body) / 2, r.top + (W - body) / 2, body, body);
    FillSquircle(dc, RectF(b.left, b.top + body * 0.025f, body, body), body * 0.225f, Rgba(0, 0, 0, 0.18f));
    FillSquircle(dc, b, body * 0.225f, g.dark ? Hex(0xF2F2F7) : Hex(0xFFFFFF));
    // the screen
    float sx = b.left + body * 0.14f, sy = b.top + body * 0.18f, sw = body * 0.72f, sh = body * 0.50f;
    D2D1_RECT_F scr = D2D1::RectF(sx, sy, sx + sw, sy + sh);
    ComPtr<ID2D1GradientStopCollection> gs;
    D2D1_GRADIENT_STOP st[2] = {{0, Hex(0x5E5CE6)}, {1, Hex(0x0A84FF)}};
    dc->CreateGradientStopCollection(st, 2, &gs);
    ComPtr<ID2D1LinearGradientBrush> gb;
    if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(sx, sy), D2D1::Point2F(sx + sw, sy + sh)), gs.Get(), &gb);
    float sr = body * 0.05f;
    if (gb) dc->FillRoundedRectangle(D2D1::RoundedRect(scr, sr, sr), gb.Get());
    // icons on it: a folder, a page and an app
    float t = body * 0.11f;
    float iy = sy + sh * 0.30f;
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx + sw * 0.12f, iy, sx + sw * 0.12f + t * 1.25f, iy + t), t * 0.15f, t * 0.15f), Brush(dc, Hex(0x92CFF7)));
    dc->FillRectangle(D2D1::RectF(sx + sw * 0.44f, iy - t * 0.1f, sx + sw * 0.44f + t * 0.85f, iy + t), Brush(dc, Hex(0xFFFFFF)));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx + sw * 0.70f, iy, sx + sw * 0.70f + t, iy + t), t * 0.25f, t * 0.25f), Brush(dc, Hex(0xFFCC00)));
    // stand
    D2D1_COLOR_F stand = g.dark ? Hex(0x8E8E93) : Hex(0xAEAEB2);
    dc->FillRectangle(D2D1::RectF(b.left + body * 0.45f, sy + sh, b.left + body * 0.55f, sy + sh + body * 0.10f), Brush(dc, stand));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.left + body * 0.34f, sy + sh + body * 0.09f, b.left + body * 0.66f, sy + sh + body * 0.13f), body * 0.02f, body * 0.02f), Brush(dc, stand));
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
        // "pins" marks a Dock the user emptied on purpose: do not import the taskbar pins again.
        if (!pins_.empty() || !k.get(L"pins").empty()) return;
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
    k.set(L"pins", std::to_wstring(pins_.size()));
    k.save(g.dataDir + L"\\dock.ini");
}

// A recent app that was uninstalled since must not stay in the Dock.
static bool StillInstalled(const AppEntry& a) {
    if (apps::Loading() || apps::ByKey(a.key)) return true;
    const std::wstring& l = a.launch;
    if (l.size() > 2 && l[1] == L':') return GetFileAttributesW(l.c_str()) != INVALID_FILE_ATTRIBUTES;
    // An app from the Start menu list that is no longer in it is gone.
    return _wcsnicmp(l.c_str(), L"shell:AppsFolder\\", 17) != 0;
}

void Dock::removeFromDock(const std::wstring& key) {
    std::wstring k = key == kFilesKey ? std::wstring(L"microsoft.windows.explorer") : key;
    size_t n = pins_.size();
    pins_.erase(std::remove_if(pins_.begin(), pins_.end(), [&](const AppEntry& p) { return p.key == k; }), pins_.end());
    if (pins_.size() != n) savePins();
    recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](const AppEntry& a) { return a.key == key; }), recent_.end());
    refresh();
}

// Headless check of "Remove from Dock" and the recent-app rules. Pins and recent apps are put back afterwards.
int Dock::selfTest() {
    int fails = 0;
    auto check = [&](bool ok, const wchar_t* what) { Log(L"dock test: %s %s", what, ok ? L"ok" : L"FAILED"); if (!ok) ++fails; };
    auto shown = [&](const std::wstring& key) {
        for (auto& it : items_) if (it.type == tApp && !it.dying && it.app.key == key) return true;
        return false;
    };
    auto entry = [](const std::wstring& name, const std::wstring& key, const std::wstring& launch) {
        AppEntry a; a.name = name; a.key = key; a.launch = launch; a.parsing = launch; a.iconPath = launch; return a;
    };
    std::vector<AppEntry> pinsBefore = pins_, recentBefore = recent_;
    bool recentsBefore = recents_;
    recents_ = true;
    wchar_t win[MAX_PATH] = {};
    GetWindowsDirectoryW(win, MAX_PATH);
    std::wstring real = std::wstring(win) + L"\\notepad.exe";
    for (int i = 0; i < 200 && apps::Loading(); ++i) Sleep(50);
    apps::All();

    // 1. The same app closed under two identities (AUMID window and helper exe) is one recent app.
    recent_.clear();
    for (const AppEntry& a : { entry(L"Testapp", L"test.testapp", real), entry(L"Testapp", L"c:\\test\\testapp.exe", real) }) {
        Item it; it.type = tApp; it.app = a; it.running = true; items_.push_back(it);
    }
    refresh();
    int n = 0;
    for (auto& a : recent_) n += a.name == L"Testapp";
    check(n == 1, L"same app listed once");

    // 2. A recent app whose program is gone is not shown, an installed one is.
    recent_.clear();
    recent_.push_back(entry(L"Gone", L"c:\\quasar-test-missing\\gone.exe", L"C:\\quasar-test-missing\\gone.exe"));
    recent_.push_back(entry(L"Gone2", L"quasar.test.missing", L"shell:AppsFolder\\Quasar.Test.Missing"));
    recent_.push_back(entry(L"Here", L"test.here", real));
    refresh();
    check(!shown(L"c:\\quasar-test-missing\\gone.exe"), L"deleted program hidden");
    if (apps::Loading()) Log(L"dock test: app list still loading, Start menu check skipped");
    else check(!shown(L"quasar.test.missing"), L"uninstalled Start menu app hidden");
    check(shown(L"test.here"), L"installed recent app shown");

    // 3. "Remove from Dock" takes a recent app out.
    removeFromDock(L"test.here");
    check(!shown(L"test.here") && recent_.size() == 2, L"remove recent app");

    // 4. "Remove from Dock" unpins; a Dock emptied on purpose stays empty after a reload.
    pins_.push_back(entry(L"Pinned", L"test.pinned", real));
    refresh();
    check(shown(L"test.pinned"), L"pinned app shown");
    removeFromDock(L"test.pinned");
    check(!shown(L"test.pinned"), L"remove pinned app");
    pins_.clear();
    savePins();
    loadPins();
    check(pins_.empty(), L"emptied Dock stays empty");

    pins_ = pinsBefore;
    savePins();
    recent_ = recentBefore;
    recents_ = recentsBefore;
    refresh();
    return fails;
}

void Dock::refresh() {
    // Indexes change below: remember what the mouse was on by key.
    auto keyAt = [this](int i) -> std::wstring {
        if (i < 0 || i >= (int)items_.size()) return L"";
        const Item& it = items_[i];
        return it.type == tApp ? it.app.key : L"#" + std::to_wstring((int)it.type);
    };
    std::wstring hoverKey = keyAt(hover_), pressKey = keyAt(pressed_);
    std::vector<Item> before = items_;
    auto wins = apps::Windows();
    std::map<std::wstring, bool> running;
    for (auto& wi : wins) running[wi.key] = true;

    // Everything open now, QuasarOS's own windows included.
    std::map<std::wstring, bool> openNow = running;
    for (auto& a : qapps::Running()) openNow[a.key] = true;
    if (SettingsOpen()) openNow[kSettingsKey] = true;
    // An app that was open and is closed now becomes a recent app (macOS: recent apps in the Dock).
    for (auto& b : items_) {
        if (b.type != tApp || b.pinned || !b.running || b.dying || openNow.count(b.app.key)) continue;
        if (b.app.key == kSettingsKey || b.app.key == kAppyKey || b.app.key.empty()) continue;
        // One app can show windows under two identities (its own AUMID and a helper exe):
        // the same name counts as the same app here, so it is listed once.
        recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](const AppEntry& a) {
            return a.key == b.app.key || (!a.name.empty() && _wcsicmp(a.name.c_str(), b.app.name.c_str()) == 0);
        }), recent_.end());
        recent_.insert(recent_.begin(), b.app);
        if (recent_.size() > 3) recent_.resize(3);
    }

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
        if (i == 0) {
            Item ap; ap.type = tApps; next.push_back(ap);   // "Apps" sits next to the file manager
            if (SettingI(L"appyDock", 1)) { addApp(AppyEntry(), true); next.back().running = macdesk::AppyOpen(); }
        }
    }
    if (pins_.empty()) {
        Item ap; ap.type = tApps; next.push_back(ap);
        if (SettingI(L"appyDock", 1)) { addApp(AppyEntry(), true); next.back().running = macdesk::AppyOpen(); }
    }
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
        if (key == kSettingsKey || qapps::Has(key)) continue;
        const WinInfo* wi = nullptr;
        for (auto& x : wins) if (x.key == key) { wi = &x; break; }
        if (!wi) continue;
        addApp(apps::FromWindow(*wi), false);
    }
    // The built-in apps (Notes, Calculator ...) are QuasarOS windows too.
    for (auto& a : qapps::Running()) {
        bool pinnedHere = false;
        for (auto& n : next) pinnedHere |= n.type == tApp && n.app.key == a.key;
        if (pinnedHere) { for (auto& n : next) if (n.type == tApp && n.app.key == a.key) n.running = true; continue; }
        Item it;
        auto o = old.find(a.key);
        if (o != old.end()) it = o->second;
        it.type = tApp;
        it.app = a;
        it.running = true;
        it.bounceStart = 0;
        next.push_back(it);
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
    // Recent apps: closed, not in the Dock otherwise, behind their own separator.
    if (recents_) {
        std::vector<AppEntry> show;
        for (auto& a : recent_) {
            bool there = false;
            for (auto& n : next) there |= n.type == tApp && n.app.key == a.key;
            if (!there && !openNow.count(a.key) && StillInstalled(a)) show.push_back(a);
        }
        if (!show.empty()) {
            Item rs; rs.type = tSep; next.push_back(rs);
            for (auto& a : show) addApp(a, false);
        }
    }
    Item sep; sep.type = tSep; next.push_back(sep);
    Item dl; dl.type = tDownloads; next.push_back(dl);
    Item tr; tr.type = tTrash; next.push_back(tr);
    // New apps slide in; apps that went away slide out where they were.
    for (auto& it : next) {
        bool known = false;
        for (auto& b : before) known |= b.type == it.type && (it.type != tApp || b.app.key == it.app.key);
        it.life.stiffness = 320; it.life.damping = 32;
        it.dying = false;
        if (firstRefresh_ || it.type != tApp) it.life.snap(1);
        else if (!known) it.life.snap(0);
        it.life.target = 1;
    }
    if (!firstRefresh_) {
        for (int i = 0; i < (int)before.size(); ++i) {
            const Item& b = before[i];
            if (b.type != tApp) continue;
            bool still = false;
            for (auto& it : next) still |= it.type == tApp && it.app.key == b.app.key;
            if (still) continue;
            Item d = b;
            d.dying = true;
            d.life.target = 0;
            int at = std::min(i, (int)next.size() - 3);   // never behind the separator
            next.insert(next.begin() + std::max(0, at), d);
        }
    }
    firstRefresh_ = false;
    items_ = std::move(next);
    auto find = [this](const std::wstring& k) -> int {
        if (k.empty()) return -1;
        for (int i = 0; i < (int)items_.size(); ++i) {
            const Item& it = items_[i];
            if (it.dying) continue;
            std::wstring ik = it.type == tApp ? it.app.key : L"#" + std::to_wstring((int)it.type);
            if (ik == k) return i;
        }
        return -1;
    };
    hover_ = find(hoverKey);
    pressed_ = find(pressKey);
    if (hover_ < 0) tip_.target = 0;
    layoutItems();
    invalidate();
}

void Dock::layoutItems() {
    size_t n = items_.size();
    std::vector<float> base(n), wid(n), sc(n, 1.0f);
    float total = 0;
    for (size_t i = 0; i < n; ++i) {
        float life = std::clamp(items_[i].life.x, 0.0f, 1.0f);
        base[i] = (items_[i].type == tSep ? SepW() : tileW()) * life;
        total += base[i];
    }
    // macOS magnification: icons within about three tiles of the pointer grow with a cosine falloff.
    float m = magOn_ && !dragging_ ? std::clamp(mag_.x, 0.0f, 1.0f) : 0.0f;
    float R = tileW() * 3.0f;
    float x = ((float)w - (total + 2 * SidePad())) / 2 + SidePad();
    float tot2 = 0;
    for (size_t i = 0; i < n; ++i) {
        float c = x + base[i] / 2;
        x += base[i];
        if (m > 0.001f && mouseX_ >= 0 && items_[i].type != tSep) {
            float d = std::fabs(mouseX_ - c);
            if (d < R) sc[i] = 1.0f + (magMax_ - 1.0f) * m * 0.5f * (1.0f + std::cos(3.14159265f * d / R));
        }
        wid[i] = base[i] * sc[i];
        tot2 += wid[i];
    }
    barW_ = tot2 + 2 * SidePad();
    float left = ((float)w - barW_) / 2 + SidePad();
    for (size_t i = 0; i < n; ++i) {
        items_[i].x = left;
        items_[i].lw = wid[i];
        items_[i].ls = sc[i] * std::clamp(items_[i].life.x, 0.0f, 1.0f);
        left += wid[i];
    }
    updateRegion();
}

bool Dock::iconScreenRect(const std::wstring& key, D2D1_RECT_F& out) const {
    int i = indexOfKey(key);
    if (i < 0 && key == L"microsoft.windows.explorer") i = indexOfKey(kFilesKey);
    if (i < 0) return false;
    const Item& it = items_[i];
    float sz = iconSize() * std::max(0.2f, it.ls);
    float cx = (float)x + it.x + it.lw / 2, bottom = (float)y + iconBottom();
    out = D2D1::RectF(cx - sz / 2, bottom - sz, cx + sz / 2, bottom);
    return true;
}

float Dock::iconBottom() const {
    D2D1_RECT_F b = barRect();
    return b.top + (BarH() - iconSize()) / 2 - S(2) + iconSize();
}

float Dock::extraHeight() const {
    return magOn_ && mag_.target > 0 ? (magMax_ - 1.0f) * iconSize() : 0.0f;
}

void Dock::updateRegion() {
    D2D1_RECT_F b = barRect();
    float pad = S(14);
    // While the pointer is in the Dock the region also covers the magnified icons (it changes only
    // when the magnification starts or ends, not every frame).
    float extra = extraHeight();
    std::vector<RegionRect> rr{{D2D1::RectF(b.left - pad, b.top - pad - extra, b.right + pad, (float)h), S(30) + pad}};
    if (dragging_) rr.push_back({D2D1::RectF(0, 0, (float)w, (float)h), 0});
    if (tip_.x > 0.01f || tip_.target > 0) {
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        rr.push_back({D2D1::RectF(tipX_ - tw / 2 - pad, tipY_ - pad, tipX_ + tw / 2 + pad, tipY_ + S(30) + pad), S(15) + pad});
    }
    for (auto& it : items_)
        if (it.bounceStart > 0) rr.push_back({D2D1::RectF(it.x, b.top - S(30), it.x + it.lw, b.bottom), 0});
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
    if (!tip_.settled() || !mag_.settled() || !puffs_.empty() || dragging_) return true;
    for (auto& it : items_) {
        if (!it.press.settled() || !it.life.settled()) return true;
        if (it.bounceStart > 0) return true;
    }
    return false;
}

void Dock::update(float dt) {
    tip_.step(dt);
    mag_.step(dt);
    double now = NowSeconds();
    bool removed = false;
    for (auto& it : items_) {
        it.press.step(dt);
        it.life.step(dt);
        if (it.bounceStart > 0 && (now - it.bounceStart > 2.4 || it.running)) it.bounceStart = 0;
    }
    // Items that slid out are gone now.
    for (size_t i = 0; i < items_.size();) {
        if (items_[i].dying && items_[i].life.x < 0.02f) {
            items_.erase(items_.begin() + i);
            if (hover_ > (int)i) --hover_; else if (hover_ == (int)i) hover_ = -1;
            if (pressed_ > (int)i) --pressed_; else if (pressed_ == (int)i) pressed_ = -1;
            removed = true;
        } else ++i;
    }
    puffs_.erase(std::remove_if(puffs_.begin(), puffs_.end(), [now](const Puff& p) { return now - p.t0 > 0.5; }), puffs_.end());
    layoutItems();
    if (hover_ >= 0 && hover_ < (int)items_.size()) {
        const Item& it = items_[hover_];
        tipX_ = it.x + it.lw / 2;
        float top = iconBottom() - iconSize() * it.ls;
        tipY_ = std::min(barRect().top - S(46), top - S(40));
    }
    if (removed || !tip_.settled()) updateRegion();
    if (!animating()) return;
    invalidate();
}

void Dock::glassShapes(std::vector<GlassShape>& out) {
    GlassShape s;
    s.rect = barRect();
    s.radius = S(30);
    s.group = 0;
    out.push_back(s);
    if (tip_.x > 0.01f) {
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        float ty = tipY_;
        GlassShape t;
        t.noClamp = true;   // the tooltip sits above the Dock band: it shows what is really behind it
        t.rect = D2D1::RectF(tipX_ - tw / 2, ty, tipX_ + tw / 2, ty + S(30));
        t.radius = S(15);
        t.opacity = std::clamp(tip_.x, 0.0f, 1.0f);
        t.group = 1;
        t.regular = true;
        t.tintBoost = 0.20f;
        t.frostScale = 0.5f;
        out.push_back(t);
    }
}

void Dock::logItems() {
    for (auto& it : items_)
        if (it.type == tApp && it.app.iconPath.rfind(L"quasaros:", 0) == 0)
            Log(L"dock: %s running=%d badge=%d", it.app.iconPath.c_str(), it.running ? 1 : 0, qapps::Badge(it.app.iconPath));
}

void Dock::draw(ID2D1DeviceContext* dc) {
    D2D1_RECT_F b = barRect();
    D2D1_COLOR_F dotC = inkDark() ? Rgba(1, 1, 1, 0.7f) : Rgba(0, 0, 0, 0.55f);
    float base = iconBottom();
    auto drawIcon = [&](const Item& it, const D2D1_RECT_F& ir, float alpha) {
        switch (it.type) {
        case tApp:
            if (it.app.key == kSettingsKey) DrawSettingsIcon(dc, ir);
            else if (it.app.key == kFilesKey) DrawFilesIcon(dc, ir);
            else if (it.app.key == kAppyKey) DrawAppyIcon(dc, ir);
            else DrawAppIcon(dc, it.app.iconPath, ir, alpha);
            break;
        case tApps: glyph::AppsGrid(dc, ir); break;
        case tDownloads: {
            PWSTR p = nullptr;
            std::wstring path;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) { path = p; CoTaskMemFree(p); }
            DrawAppIcon(dc, path, ir, alpha);
            break;
        }
        case tTrash: DrawAppIcon(dc, L"::{645FF040-5081-101B-9F08-00AA002F954E}", ir, alpha); break;
        default: break;
        }
    };
    for (int i = 0; i < (int)items_.size(); ++i) {
        auto& it = items_[i];
        if (it.type == tSep) {
            float cx = it.x + it.lw / 2;
            dc->FillRectangle(D2D1::RectF(cx - S(0.5f), b.top + S(12), cx + S(0.5f), b.bottom - S(12)),
                              Brush(dc, inkDark() ? Rgba(1, 1, 1, 0.22f) : Rgba(0, 0, 0, 0.16f)));
            continue;
        }
        if (it.ls < 0.02f) continue;
        if (dragging_ && it.type == tApp && it.app.key == dragKey_ && !it.dying) continue;   // follows the pointer
        float sz = iconSize() * it.ls;
        float cx = it.x + it.lw / 2;
        float bottom = base + bounceOffset(it);
        D2D1_RECT_F ir = D2D1::RectF(cx - sz / 2, bottom - sz, cx + sz / 2, bottom);
        // Pressed icons darken a little (drawn with less opacity over the glass).
        float alpha = std::clamp(it.life.x, 0.0f, 1.0f) * (1.0f - 0.35f * std::clamp(it.press.x, 0.0f, 1.0f));
        drawIcon(it, ir, alpha);
        if (it.type == tApp && !it.dying) {   // a red badge with a number, as on the Mac
            int badge = qapps::Badge(it.app.iconPath);
            if (badge > 0) {
                std::wstring t = badge > 99 ? L"99+" : std::to_wstring(badge);
                float bh = sz * 0.36f, bw = std::max(bh, MeasureText(t, Font(bh * 0.62f, Weight::Semibold)).width + bh * 0.5f);
                D2D1_RECT_F br = D2D1::RectF(ir.right - bw * 0.78f, ir.top - bh * 0.12f, ir.right - bw * 0.78f + bw, ir.top - bh * 0.12f + bh);
                dc->FillRoundedRectangle(D2D1::RoundedRect(br, bh / 2, bh / 2), Brush(dc, Rgba(1.0f, 0.23f, 0.19f, alpha)));
                DrawText(dc, t, Font(bh * 0.62f, Weight::Semibold, true), D2D1::RectF(br.left, br.top + bh * 0.14f, br.right, br.bottom), Rgba(1, 1, 1, alpha));
            }
        }
        if (it.running && dots_ && !it.dying)
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, b.bottom - S(4.5f)), S(2), S(2)), Brush(dc, dotC));
    }
    if (dragging_) {
        int di = indexOfKey(dragKey_);
        if (di >= 0) {
            float sz = iconSize();
            D2D1_RECT_F ir = D2D1::RectF(dragX_ - sz / 2, dragY_ - sz / 2, dragX_ + sz / 2, dragY_ + sz / 2);
            drawIcon(items_[di], ir, dragOut_ ? 0.75f : 0.95f);
            if (dragOut_) {
                const wchar_t* lbl = T(L"Entfernen", L"Remove");
                float tw = MeasureText(lbl, Font(S(12), Weight::Semibold)).width + S(16);
                D2D1_RECT_F lr = D2D1::RectF(dragX_ - tw / 2, ir.top - S(26), dragX_ + tw / 2, ir.top - S(6));
                dc->FillRoundedRectangle(D2D1::RoundedRect(lr, S(10), S(10)), Brush(dc, Rgba(0, 0, 0, 0.55f)));
                DrawText(dc, lbl, Font(S(12), Weight::Semibold, true), lr, Rgba(1, 1, 1, 0.95f));
            }
        }
    }
    for (auto& p : puffs_) drawPuff(dc, p);
    if (tip_.x > 0.01f) {
        float a = std::clamp(tip_.x, 0.0f, 1.0f);
        float tw = MeasureText(tipText_, Font(S(13))).width + S(28);
        DrawText(dc, tipText_, Font(S(13), Weight::Regular, true), D2D1::RectF(tipX_ - tw / 2, tipY_, tipX_ + tw / 2, tipY_ + S(30)),
                 inkDark() ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a));
    }
}

// The macOS "poof": a small white cloud that grows and fades where an icon was let go.
void Dock::drawPuff(ID2D1DeviceContext* dc, const Puff& p) const {
    float t = (float)std::clamp((NowSeconds() - p.t0) / 0.45, 0.0, 1.0);
    float R = S(26);
    float a = std::pow(1.0f - t, 1.4f);
    auto puff = [&](float ox, float oy, float r) {
        D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(p.x + ox, p.y + oy), r, r);
        dc->FillEllipse(e, Brush(dc, Rgba(1, 1, 1, 0.92f * a)));
        dc->DrawEllipse(e, Brush(dc, Rgba(0.45f, 0.45f, 0.5f, 0.45f * a)), S(1.2f));
    };
    for (int k = 0; k < 7; ++k) {
        float ang = k * 0.8975979f + 0.3f;
        float dist = R * (0.25f + 0.75f * t);
        puff(std::cos(ang) * dist, std::sin(ang) * dist * 0.8f, R * (0.30f + 0.32f * t) * (k % 2 ? 0.85f : 1.0f));
    }
    puff(0, 0, R * (0.45f + 0.25f * t));
}

int Dock::itemAt(float mx, float my) const {
    D2D1_RECT_F b = barRect();
    if (my < b.top - S(4) - extraHeight() || my > (float)h) return -1;
    for (int i = 0; i < (int)items_.size(); ++i) {
        const Item& it = items_[i];
        if (it.dying || it.type == tSep) continue;
        if (mx >= it.x && mx < it.x + it.lw) {
            // Above the bar only the (magnified) icon itself counts.
            float top = iconBottom() - iconSize() * it.ls;
            if (my < b.top - S(4) && my < top) return -1;
            return i;
        }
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
    D2D1_RECT_F b = barRect();
    if (dragging_) {
        dragX_ = mx; dragY_ = my;
        bool out = my < b.top - S(70);
        if (out != dragOut_) {
            dragOut_ = out;
            int di = indexOfKey(dragKey_);
            if (di >= 0) items_[di].life.target = out ? 0.0f : 1.0f;   // the gap closes while it is out
        }
        invalidate();
        return;
    }
    // Start dragging a pinned app after a few pixels.
    if (pressed_ >= 0 && pressed_ < (int)items_.size()) {
        const Item& pi = items_[pressed_];
        if (pi.type == tApp && pi.pinned && pi.app.key != kSettingsKey && pi.app.key != kAppyKey && std::hypot(mx - downX_, my - downY_) > S(8)) {
            dragging_ = true;
            dragOut_ = false;
            dragKey_ = pi.app.key;
            dragX_ = mx; dragY_ = my;
            items_[pressed_].press.target = 0;
            tip_.target = 0;
            hover_ = -1;
            mag_.target = 0;
            if (!g.headless) SetCapture(hwnd);
            updateRegion();
            invalidate();
            return;
        }
    }
    mouseX_ = mx;
    if (mag_.target < 1 && magOn_) { mag_.target = 1; updateRegion(); }
    invalidate();
    int i = itemAt(mx, my);
    if (i != hover_) {
        hover_ = i;
        if (i >= 0 && !menu_.isOpen()) {
            tipText_ = ItemName(items_[i].type, items_[i].app);
            tip_.target = 1;
        } else {
            tip_.target = 0;
        }
        updateRegion();
    }
}

void Dock::onMouseLeave() {
    if (dragging_) return;   // the pointer is captured while dragging
    hover_ = -1;
    tip_.target = 0;
    mag_.target = 0;
    if (pressed_ >= 0 && pressed_ < (int)items_.size()) items_[pressed_].press.target = 0;
    pressed_ = -1;
    updateRegion();
    invalidate();
}

void Dock::onCaptureLost() {
    if (!dragging_) return;
    dragging_ = false;
    int di = indexOfKey(dragKey_);
    if (di >= 0) items_[di].life.target = 1;
    dragKey_.clear();
    updateRegion();
    invalidate();
}

void Dock::onMouseDown(float mx, float my, int button) {
    int i = itemAt(mx, my);
    if (i < 0) return;
    if (button == 0) {
        pressed_ = i;
        downX_ = mx; downY_ = my;
        items_[i].press.stiffness = 900; items_[i].press.damping = 55;
        items_[i].press.target = 1;
        invalidate();
    }
}

void Dock::onMouseUp(float mx, float my, int button) {
    if (dragging_) {
        dragging_ = false;
        ReleaseCapture();
        std::wstring key = dragKey_;
        dragKey_.clear();
        pressed_ = -1;
        if (dragOut_) {
            // Let go above the Dock: the app is no longer kept in the Dock.
            std::wstring pinKey = key == kFilesKey ? std::wstring(L"microsoft.windows.explorer") : key;
            auto f = std::find_if(pins_.begin(), pins_.end(), [&](const AppEntry& p) { return p.key == pinKey; });
            if (f != pins_.end()) pins_.erase(f);
            savePins();
            puffs_.push_back({mx, my, NowSeconds()});
            PlayUiSound(UiSound::Poof);
            PlaySoundW(L"SystemExclamation", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
            refresh();
        } else {
            int di = indexOfKey(key);
            if (di >= 0) items_[di].life.target = 1;
        }
        dragOut_ = false;
        updateRegion();
        invalidate();
        return;
    }
    int i = itemAt(mx, my);
    if (pressed_ >= 0 && pressed_ < (int)items_.size()) items_[pressed_].press.target = 0;
    int was = pressed_;
    pressed_ = -1;
    if (i < 0) return;
    if (button == 1) { contextMenu(i); return; }
    if (i != was) return;
    tip_.target = 0;
    // Copy what is needed: launching can pump messages and rebuild items_.
    Item it = items_[i];
    switch (it.type) {
    case tApp:
        if (it.app.key == kSettingsKey) OpenSettings();
        else if (it.app.key == kAppyKey) macdesk::ShowAppy();
        else if (qapps::Has(it.app.key)) qapps::Open(it.app.key);
        else if (it.running) {
            // All windows minimised: the last one comes back out of the Dock (Genie).
            HWND visible = nullptr, minimized = nullptr;
            for (auto& w : apps::Windows()) {
                if (w.key != it.app.key) continue;
                if (w.minimized) { if (!minimized) minimized = w.hwnd; }
                else if (!visible) visible = w.hwnd;
            }
            if (!visible && minimized && fx::GenieRestore(minimized)) break;
            apps::ActivateApp(it.app.key);
        } else {
            D2D1_RECT_F ir{};
            if (iconScreenRect(it.app.key, ir)) fx::ExpectLaunch(it.app.key, ir);
            apps::Launch(it.app);
            int j = indexOfKey(it.app.key);
            if (bounce_ && j >= 0) { items_[j].bounceStart = NowSeconds(); updateRegion(); }
        }
        break;
    case tApps: ToggleApps(); break;
    case tDownloads: {
        // Like macOS: the newest downloads as a stack above the icon (setting downloadsStack).
        if (SettingI(L"downloadsStack", 1)) {
            D2D1_RECT_F br = barRect();
            ShowDownloadsStack(x + (int)(it.x + it.lw / 2), y + (int)br.top);
            break;
        }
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
    if (it.type == tApp && it.app.key == kAppyKey) {
        MenuItem open;
        open.text = macdesk::AppyOpen() ? T(L"Einblenden", L"Show") : T(L"Öffnen", L"Open");
        open.action = [] { macdesk::ShowAppy(); };
        m.push_back(open);
        MenuItem only;
        only.text = T(L"Schreibtisch nur in DesktopAppy", L"Desktop Only in DesktopAppy");
        only.checked = SettingI(L"deskAppy", 0) != 0;
        only.action = [] { SetSettingI(L"deskAppy", SettingI(L"deskAppy", 0) ? 0 : 1); ApplySettingChange(L"deskAppy"); };
        m.push_back(only);
        MenuItem keep;
        keep.text = T(L"Im Dock behalten", L"Keep in Dock");
        keep.checked = true;
        keep.action = [this] { SetSettingI(L"appyDock", 0); refresh(); };
        m.push_back(keep);
        if (macdesk::AppyOpen()) {
            m.push_back(MenuItem::Sep());
            MenuItem quit;
            quit.text = T(L"Beenden", L"Quit");
            quit.action = [] { macdesk::HideAppy(); };
            m.push_back(quit);
        }
    } else if (it.type == tApp && qapps::Has(it.app.key) && qapps::IsOpen(it.app.key)) {
        std::wstring k = it.app.key;
        MenuItem show;
        show.text = T(L"Einblenden", L"Show");
        show.action = [k] { qapps::Open(k); };
        m.push_back(show);
        m.push_back(MenuItem::Sep());
        MenuItem quit;
        quit.text = T(L"Beenden", L"Quit");
        quit.action = [k] { qapps::Close(k); };
        m.push_back(quit);
    } else if (it.type == tApp && it.app.key == kSettingsKey) {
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
        // Pinned and recent apps can be taken out directly (File Explorer stays, like the Finder).
        bool recent = !it.pinned && std::any_of(recent_.begin(), recent_.end(), [&](const AppEntry& a) { return a.key == app.key; });
        bool explorer = app.key == kFilesKey || app.key == L"microsoft.windows.explorer";
        if ((it.pinned || (recent && !it.running)) && !explorer) {
            MenuItem rm;
            rm.text = T(L"Aus dem Dock entfernen", L"Remove from Dock");
            rm.action = [this, key = app.key] { removeFromDock(key); };
            m.push_back(rm);
        }
        m.push_back(MenuItem::Sep());
        if (it.running) {
            MenuItem all;
            all.text = T(L"Alle Fenster einblenden", L"Show All Windows");
            all.action = [key = app.key] { apps::ActivateApp(key); };
            m.push_back(all);
            MenuItem hide;
            hide.text = T(L"Ausblenden", L"Hide");
            hide.action = [key = app.key] {
                for (auto& w : apps::Windows())
                    if (w.key == key && !w.minimized && !fx::GenieMinimize(w.hwnd)) ShowWindow(w.hwnd, SW_MINIMIZE);
            };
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
    float cx = it.x + it.lw / 2;
    D2D1_RECT_F b = barRect();
    float mh = 0;
    for (auto& mi : m) mh += mi.separator ? S(11) : S(24);
    mh += S(10);
    // It grows out of the icon.
    LONG ix = x + (LONG)cx, iy = y + (LONG)b.top;
    menu_.growFrom(RECT{ix - Si(22), iy - Si(12), ix + Si(22), iy + Si(12)});
    menu_.open(std::move(m), x + (int)(cx - S(100)), y + (int)(b.top - S(10) - mh), [this] { invalidate(); });
}

} // namespace q
