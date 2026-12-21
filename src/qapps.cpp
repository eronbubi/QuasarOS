// QuasarOS - the built-in apps: registry, icons and small storage helpers (see qapps.h).
#include "qapps.h"
#include "shell.h"
#include "reminders.h"
#include "calendar.h"
#include "screentime.h"
#include "system.h"
#include <fstream>
#include <sstream>
#include <random>
#include <atomic>

#define Q_APP_MODULE(ns)                                         \
    namespace q::ns {                                            \
    void Open(const std::wstring& arg);                          \
    bool IsOpen();                                               \
    void Close();                                                \
    HWND Window();                                               \
    void TestCmd(const std::wstring& cmd);                       \
    }
Q_APP_MODULE(notes)
Q_APP_MODULE(reminders)
Q_APP_MODULE(calculator)
Q_APP_MODULE(activity)
Q_APP_MODULE(calendar)
Q_APP_MODULE(screentime)
Q_APP_MODULE(account)
#include "account.h"
#include "shortcuts.h"
#include "clock.h"
#include "dock.h"

namespace q::qapps {

struct Def {
    const wchar_t* id;
    const wchar_t* de;
    const wchar_t* en;
    void (*open)(const std::wstring&);
    bool (*isOpen)();
    void (*close)();
    HWND (*window)();
    void (*test)(const std::wstring&);
};

static const Def kApps[] = {
    {L"notes", L"Notizen", L"Notes", notes::Open, notes::IsOpen, notes::Close, notes::Window, notes::TestCmd},
    {L"reminders", L"Erinnerungen", L"Reminders", reminders::Open, reminders::IsOpen, reminders::Close, reminders::Window, reminders::TestCmd},
    {L"calendar", L"Kalender", L"Calendar", calendar::Open, calendar::IsOpen, calendar::Close, calendar::Window, calendar::TestCmd},
    {L"calculator", L"Rechner", L"Calculator", calculator::Open, calculator::IsOpen, calculator::Close, calculator::Window, calculator::TestCmd},
    {L"activity", L"Aktivitätsanzeige", L"Activity Monitor", activity::Open, activity::IsOpen, activity::Close, activity::Window, activity::TestCmd},
    {L"screentime", L"Bildschirmzeit", L"Screen Time", screentime::Open, screentime::IsOpen, screentime::Close, screentime::Window, screentime::TestCmd},
    {L"shortcuts", L"Kurzbefehle", L"Shortcuts", shortcuts::Open, shortcuts::IsOpen, shortcuts::Close, shortcuts::Window, shortcuts::TestCmd},
    {L"clock", L"Uhr", L"Clock", clock::Open, clock::IsOpen, clock::Close, clock::Window, clock::TestCmd},
    {L"account", L"QuasarOS-Account", L"QuasarOS Account", account::Open, account::IsOpen, account::Close, account::Window, account::TestCmd},
};

static const Def* Find(const std::wstring& idOrKey) {
    std::wstring id = idOrKey.rfind(L"quasaros.", 0) == 0 ? idOrKey.substr(9) : idOrKey;
    for (auto& d : kApps)
        if (id == d.id) return &d;
    return nullptr;
}

std::wstring KeyFor(const std::wstring& id) { return L"quasaros." + id; }

std::wstring IdForName(const std::wstring& name) {
    std::wstring n = ToLower(name);
    while (!n.empty() && iswspace(n.back())) n.pop_back();
    while (!n.empty() && iswspace(n[0])) n.erase(0, 1);
    for (auto& d : kApps)   // in any UI language: a shortcut keeps working after the language changes
        for (auto& t : AllTranslations(d.de, d.en))
            if (n == ToLower(t)) return d.id;
    return L"";
}
std::wstring NameOf(const std::wstring& id) {
    auto* d = Find(id);
    return d ? std::wstring(T(d->de, d->en)) : id;
}

static AppEntry EntryFor(const Def& d) {
    AppEntry a;
    a.name = T(d.de, d.en);
    a.launch = std::wstring(L"quasaros:") + d.id;
    a.iconPath = a.launch;
    a.parsing = a.launch;
    a.key = KeyFor(d.id);
    return a;
}

std::vector<AppEntry> Entries() {
    std::vector<AppEntry> out;
    for (auto& d : kApps) out.push_back(EntryFor(d));
    return out;
}

bool Has(const std::wstring& key) { return key.rfind(L"quasaros.", 0) == 0 && Find(key) != nullptr; }

void Open(const std::wstring& id, const std::wstring& arg) {
    if (auto* d = Find(id)) { Log(L"app: open %s", d->id); d->open(arg); }
}
bool IsOpen(const std::wstring& key) { auto* d = Find(key); return d && d->isOpen(); }
void Close(const std::wstring& key) { if (auto* d = Find(key)) d->close(); }
HWND Window(const std::wstring& key) { auto* d = Find(key); return d ? d->window() : nullptr; }

std::vector<AppEntry> Running() {
    std::vector<AppEntry> out;
    for (auto& d : kApps)
        if (d.isOpen()) out.push_back(EntryFor(d));
    return out;
}

void TestCmd(const std::wstring& cmd) {
    std::wistringstream ws(cmd);
    std::wstring id;
    ws >> id;
    std::wstring rest;
    std::getline(ws, rest);
    while (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    auto* d = Find(id);
    if (!d) return;
    if (rest.empty()) d->open(L"");
    else if (rest == L"close") d->close();
    else d->test(rest);
}

// counted in Tick (every 5 s), so painting the Dock (each frame while it magnifies) reads no files
static int g_dueBadge = 0;
static bool g_badgesOn = true;
int Badge(const std::wstring& iconPath) {
    return iconPath == L"quasaros:reminders" && g_badgesOn ? g_dueBadge : 0;
}

void Tick() {
    static int n = 0;
    ++n;
    if (n == 1) account::Start();
    account::Tick();
    shortcuts::Tick();
    clock::Tick();
    // the Clock icon shows the time and the Reminders icon a badge: redraw the Dock when the minute
    // or the number of due reminders changes
    {
        static int lastMinute = -1, lastDue = -1;
        SYSTEMTIME now;
        GetLocalTime(&now);
        if (n % 5 == 1 || lastDue < 0) { g_badgesOn = SettingI(L"dockBadges", 1) != 0; g_dueBadge = g_badgesOn ? reminders::DueCount() : 0; }
        int due = g_dueBadge;   // counted every 5 s
        if (now.wMinute != lastMinute || due != lastDue) {
            lastMinute = now.wMinute;
            lastDue = due;
            if (dock) dock->invalidate();   // Clock may also be pinned while closed
        }
    }
    if (n % 5 == 0) screentime::Sample();
    if (n % 30 == 3) { reminders::Tick(); calendar::Tick(); }
    // dynamic wallpaper: a new light when the time of day changes
    static int slot = -1;
    if (n % 60 == 7 && SettingI(L"wallpaperDynamic", 0) && SettingI(L"wallpaper", 1)) {
        int s = sys::DynamicSlot();
        if (slot >= 0 && s != slot) { sys::ApplyWallpaper(); if (SettingI(L"lockscreen", 0)) sys::ApplyLockScreen(); }
        slot = s;
    }
}

void Shutdown() { screentime::Flush(); account::Shutdown(); }

// ---- icons (own artwork) ----------------------------------------------------------------------

static void Plate(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, D2D1_COLOR_F c, D2D1_RECT_F& b) {
    float W = r.right - r.left, body = W * 0.86f;
    b = RectF(r.left + (W - body) / 2, r.top + (W - body) / 2, body, body);
    FillSquircle(dc, RectF(b.left, b.top + body * 0.025f, body, body), body * 0.225f, Rgba(0, 0, 0, 0.18f));
    FillSquircle(dc, b, body * 0.225f, c);
}

static void ClipToPlate(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, ComPtr<ID2D1Layer>& lay) {
    auto geo = SquircleGeometry(b, (b.right - b.left) * 0.225f);
    dc->CreateLayer(&lay);
    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo.Get()), lay.Get());
}

void DrawIcon(ID2D1DeviceContext* dc, const std::wstring& idIn, const D2D1_RECT_F& r, float opacity) {
    std::wstring id = idIn.rfind(L"quasaros.", 0) == 0 ? idIn.substr(9) : idIn;
    D2D1_RECT_F b{};
    ComPtr<ID2D1Layer> fade;
    if (opacity < 0.999f) {
        dc->CreateLayer(&fade);
        dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), fade.Get());
    }
    float s = 0;
    if (id == L"notes") {
        Plate(dc, r, Hex(0xFFFFFF), b);
        s = b.right - b.left;
        ComPtr<ID2D1Layer> lay;
        ClipToPlate(dc, b, lay);
        dc->FillRectangle(D2D1::RectF(b.left, b.top, b.right, b.top + s * 0.27f), Brush(dc, Hex(0xFFD60A)));
        dc->FillRectangle(D2D1::RectF(b.left, b.top + s * 0.27f, b.right, b.top + s * 0.29f), Brush(dc, Hex(0xE5B800)));
        for (int i = 0; i < 4; ++i) {
            float y = b.top + s * (0.43f + i * 0.13f);
            dc->DrawLine(D2D1::Point2F(b.left + s * 0.13f, y), D2D1::Point2F(b.right - s * (i == 3 ? 0.4f : 0.13f), y), Brush(dc, Hex(0xD1D1D6)), std::max(1.0f, s * 0.018f));
        }
        dc->PopLayer();
    } else if (id == L"reminders") {
        Plate(dc, r, Hex(0xFFFFFF), b);
        s = b.right - b.left;
        const uint32_t cols[3] = {0x0A84FF, 0xFF3B30, 0xFF9F0A};
        for (int i = 0; i < 3; ++i) {
            float y = b.top + s * (0.27f + i * 0.23f), cx = b.left + s * 0.25f;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, y), s * 0.085f, s * 0.085f), Brush(dc, Hex(cols[i])));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, y), s * 0.045f, s * 0.045f), Brush(dc, Hex(0xFFFFFF)));
            dc->DrawLine(D2D1::Point2F(b.left + s * 0.42f, y), D2D1::Point2F(b.right - s * 0.14f, y), Brush(dc, Hex(0xC7C7CC)), std::max(1.0f, s * 0.028f));
        }
    } else if (id == L"calculator") {
        Plate(dc, r, Hex(0x2C2C2E), b);
        s = b.right - b.left;
        float cell = s * 0.17f, gap = s * 0.045f, gx = b.left + (s - 4 * cell - 3 * gap) / 2, gy = b.top + s * 0.17f;
        for (int row = 0; row < 4; ++row)
            for (int c = 0; c < 4; ++c) {
                uint32_t col = c == 3 ? 0xFF9F0A : (row == 0 ? 0xA5A5AA : 0x505055);
                D2D1_POINT_2F p = D2D1::Point2F(gx + c * (cell + gap) + cell / 2, gy + row * (cell + gap) + cell / 2);
                dc->FillEllipse(D2D1::Ellipse(p, cell / 2, cell / 2), Brush(dc, Hex(col)));
            }
    } else if (id == L"activity") {
        Plate(dc, r, Hex(0x1C1C1E), b);
        s = b.right - b.left;
        float l = b.left + s * 0.14f, rr = b.right - s * 0.14f, t = b.top + s * 0.2f, bt = b.bottom - s * 0.2f;
        dc->DrawRectangle(D2D1::RectF(l, t, rr, bt), Brush(dc, Hex(0x3A3A3C)), std::max(1.0f, s * 0.02f));
        const float ys[] = {0.62f, 0.55f, 0.7f, 0.3f, 0.48f, 0.4f, 0.66f, 0.5f, 0.58f};
        ComPtr<ID2D1PathGeometry> pg;
        gfx.d2d->CreatePathGeometry(&pg);
        ComPtr<ID2D1GeometrySink> sk;
        pg->Open(&sk);
        for (int i = 0; i < 9; ++i) {
            D2D1_POINT_2F p = D2D1::Point2F(l + (rr - l) * i / 8.0f, t + (bt - t) * ys[i]);
            if (i == 0) sk->BeginFigure(p, D2D1_FIGURE_BEGIN_HOLLOW); else sk->AddLine(p);
        }
        sk->EndFigure(D2D1_FIGURE_END_OPEN);
        sk->Close();
        dc->DrawGeometry(pg.Get(), Brush(dc, Hex(0x30D158)), std::max(1.2f, s * 0.035f));
    } else if (id == L"calendar") {
        Plate(dc, r, Hex(0xFFFFFF), b);
        s = b.right - b.left;
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t wd[32] = L"";
        GetDateFormatEx(LocaleName(), 0, &st, L"ddd", wd, 32, nullptr);
        std::wstring day;
        for (wchar_t* c = wd; *c; ++c) if (*c != L'.') day += *c;
        CharUpperBuffW(day.data(), (DWORD)day.size());
        DrawText(dc, day, Font(s * 0.16f, Weight::Semibold, true),
                 D2D1::RectF(b.left, b.top + s * 0.07f, b.right, b.top + s * 0.3f), Hex(0xFF3B30));
        DrawText(dc, std::to_wstring(st.wDay), Font(s * 0.5f, Weight::Regular, true), D2D1::RectF(b.left, b.top + s * 0.26f, b.right, b.bottom - s * 0.06f), Hex(0x1D1D1F));
    } else if (id == L"screentime") {
        Plate(dc, r, Hex(0x5E5CE6), b);
        s = b.right - b.left;
        float cx = (b.left + b.right) / 2, t = b.top + s * 0.2f, bt = b.bottom - s * 0.2f, hw = s * 0.2f;
        auto* wb = Brush(dc, Hex(0xFFFFFF));
        float lw = std::max(1.2f, s * 0.04f);
        dc->DrawLine(D2D1::Point2F(cx - hw - s * 0.03f, t), D2D1::Point2F(cx + hw + s * 0.03f, t), wb, lw);
        dc->DrawLine(D2D1::Point2F(cx - hw - s * 0.03f, bt), D2D1::Point2F(cx + hw + s * 0.03f, bt), wb, lw);
        ComPtr<ID2D1PathGeometry> pg;
        gfx.d2d->CreatePathGeometry(&pg);
        ComPtr<ID2D1GeometrySink> sk;
        pg->Open(&sk);
        sk->BeginFigure(D2D1::Point2F(cx - hw, t + lw), D2D1_FIGURE_BEGIN_HOLLOW);
        sk->AddLine(D2D1::Point2F(cx + hw, t + lw));
        sk->AddLine(D2D1::Point2F(cx + s * 0.03f, (t + bt) / 2));
        sk->AddLine(D2D1::Point2F(cx + hw, bt - lw));
        sk->AddLine(D2D1::Point2F(cx - hw, bt - lw));
        sk->AddLine(D2D1::Point2F(cx - s * 0.03f, (t + bt) / 2));
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();
        dc->DrawGeometry(pg.Get(), wb, lw * 0.8f);
        // sand
        ComPtr<ID2D1PathGeometry> sand;
        gfx.d2d->CreatePathGeometry(&sand);
        ComPtr<ID2D1GeometrySink> s2;
        sand->Open(&s2);
        s2->BeginFigure(D2D1::Point2F(cx - hw * 0.72f, bt - lw * 1.4f), D2D1_FIGURE_BEGIN_FILLED);
        s2->AddLine(D2D1::Point2F(cx + hw * 0.72f, bt - lw * 1.4f));
        s2->AddLine(D2D1::Point2F(cx, bt - s * 0.14f));
        s2->EndFigure(D2D1_FIGURE_END_CLOSED);
        s2->Close();
        dc->FillGeometry(sand.Get(), Brush(dc, Hex(0xFFD60A)));
    } else if (id == L"clock") {
        // a black plate with a white dial (like the Clock app)
        Plate(dc, r, Hex(0x1C1C1E), b);
        s = b.right - b.left;
        D2D1_POINT_2F c = D2D1::Point2F((b.left + b.right) / 2, (b.top + b.bottom) / 2);
        float rad = s * 0.36f;
        dc->FillEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, Hex(0xFFFFFF)));
        for (int i = 0; i < 12; ++i) {
            float a = i * 3.14159265f / 6, r1 = rad * 0.78f, r2 = rad * 0.9f;
            dc->DrawLine(D2D1::Point2F(c.x + sinf(a) * r1, c.y - cosf(a) * r1), D2D1::Point2F(c.x + sinf(a) * r2, c.y - cosf(a) * r2), Brush(dc, Hex(0x1C1C1E)), s * 0.012f);
        }
        // the hands show the time now (the Dock redraws once a minute, like the Clock icon on the Mac)
        SYSTEMTIME now;
        GetLocalTime(&now);
        float ha = (now.wHour % 12 + now.wMinute / 60.0f) * 3.14159265f / 6, ma = now.wMinute * 3.14159265f / 30;
        float sa = ma + 3.14159265f;   // the orange hand points away from the minute hand
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(ha) * rad * 0.48f, c.y - cosf(ha) * rad * 0.48f), Brush(dc, Hex(0x1C1C1E)), s * 0.04f);
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(ma) * rad * 0.72f, c.y - cosf(ma) * rad * 0.72f), Brush(dc, Hex(0x1C1C1E)), s * 0.03f);
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(sa) * rad * 0.2f, c.y - cosf(sa) * rad * 0.2f), Brush(dc, Hex(0xFF9F0A)), s * 0.014f);
        dc->FillEllipse(D2D1::Ellipse(c, s * 0.025f, s * 0.025f), Brush(dc, Hex(0xFF9F0A)));
    } else if (id == L"shortcuts") {
        Plate(dc, r, Hex(0x5E5CE6), b);
        s = b.right - b.left;
        // two stacked tiles with a lightning bolt
        D2D1_RECT_F back = RectF(b.left + s * 0.30f, b.top + s * 0.18f, s * 0.48f, s * 0.48f);
        FillSquircle(dc, back, s * 0.12f, Rgba(1, 1, 1, 0.35f));
        D2D1_RECT_F front = RectF(b.left + s * 0.20f, b.top + s * 0.32f, s * 0.50f, s * 0.50f);
        FillSquircle(dc, front, s * 0.12f, Hex(0xFFFFFF));
        float fx = front.left, fy = front.top, fs = front.right - front.left;
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> k;
        if (SUCCEEDED(gfx.d2d->CreatePathGeometry(&g)) && SUCCEEDED(g->Open(&k))) {
            k->BeginFigure(D2D1::Point2F(fx + fs * 0.58f, fy + fs * 0.14f), D2D1_FIGURE_BEGIN_FILLED);
            k->AddLine(D2D1::Point2F(fx + fs * 0.26f, fy + fs * 0.56f));
            k->AddLine(D2D1::Point2F(fx + fs * 0.48f, fy + fs * 0.56f));
            k->AddLine(D2D1::Point2F(fx + fs * 0.40f, fy + fs * 0.88f));
            k->AddLine(D2D1::Point2F(fx + fs * 0.76f, fy + fs * 0.42f));
            k->AddLine(D2D1::Point2F(fx + fs * 0.54f, fy + fs * 0.42f));
            k->EndFigure(D2D1_FIGURE_END_CLOSED);
            k->Close();
            dc->FillGeometry(g.Get(), Brush(dc, Hex(0x5E5CE6)));
        }
    } else if (id == L"account") {
        Plate(dc, r, Hex(0x0A84FF), b);
        s = b.right - b.left;
        float cx = (b.left + b.right) / 2;
        auto* wb = Brush(dc, Hex(0xFFFFFF));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, b.top + s * 0.38f), s * 0.14f, s * 0.14f), wb);
        ComPtr<ID2D1Layer> lay;
        ClipToPlate(dc, b, lay);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, b.top + s * 0.86f), s * 0.28f, s * 0.24f), wb);
        dc->PopLayer();
        // a small cloud badge
        float bx = b.right - s * 0.2f, by = b.top + s * 0.2f;
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), s * 0.11f, s * 0.11f), Brush(dc, Hex(0xFFFFFF)));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), s * 0.07f, s * 0.07f), Brush(dc, Hex(0x0A84FF)));
    }
    if (fade) dc->PopLayer();
}

} // namespace q::qapps

namespace q::store {

std::wstring Esc(const std::wstring& s) {
    std::wstring o;
    o.reserve(s.size());
    for (wchar_t c : s) {
        if (c == L'\\') o += L"\\\\";
        else if (c == L'\t') o += L"\\t";
        else if (c == L'\n') o += L"\\n";
        else if (c == L'\r') continue;
        else o += c;
    }
    return o;
}

std::wstring Unesc(const std::wstring& s) {
    std::wstring o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i + 1 < s.size()) {
            wchar_t n = s[++i];
            o += n == L't' ? L'\t' : n == L'n' ? L'\n' : n;
        } else o += s[i];
    }
    return o;
}

std::vector<std::wstring> Split(const std::wstring& line, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t a = 0;
    for (;;) {
        size_t b = line.find(sep, a);
        out.push_back(line.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    return out;
}

std::vector<std::wstring> ReadLines(const std::wstring& path) {
    std::vector<std::wstring> out;
    std::ifstream f(path, std::ios::binary);
    if (!f) return out;
    std::stringstream ss;
    ss << f.rdbuf();
    std::wstring all = Utf8ToWide(ss.str());
    size_t a = 0;
    while (a < all.size()) {
        size_t b = all.find(L'\n', a);
        std::wstring line = all.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    return out;
}

bool WriteLines(const std::wstring& path, const std::vector<std::wstring>& lines) {
    std::wstring all;
    for (auto& l : lines) { all += l; all += L'\n'; }
    std::string u = WideToUtf8(all);
    std::wstring tmp = path + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(u.data(), (std::streamsize)u.size());
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

std::wstring NewId() {
    static std::mt19937_64 rng{std::random_device{}() ^ (uint64_t)GetTickCount64()};
    wchar_t buf[20];
    swprintf_s(buf, L"%016llx", (unsigned long long)rng());
    return buf;
}

double Now() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
    return (double)(u.QuadPart - 116444736000000000ULL) / 1e7;
}

std::wstring Path(const wchar_t* name) { return g.dataDir + L"\\" + name; }

SYSTEMTIME ToLocal(double epoch) {
    ULARGE_INTEGER u;
    u.QuadPart = (ULONGLONG)(epoch * 1e7) + 116444736000000000ULL;
    FILETIME ft{u.LowPart, u.HighPart}, lt;
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&ft, &lt);
    FileTimeToSystemTime(&lt, &st);
    return st;
}

double FromLocal(const SYSTEMTIME& st) {
    FILETIME lt, ft;
    SystemTimeToFileTime(&st, &lt);
    LocalFileTimeToFileTime(&lt, &ft);
    ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
    return (double)(u.QuadPart - 116444736000000000ULL) / 1e7;
}

std::wstring TimeText(double epoch) {
    SYSTEMTIME st = ToLocal(epoch);
    wchar_t buf[64] = L"";
    GetTimeFormatEx(LocaleName(), TIME_NOSECONDS, &st, nullptr, buf, 64);
    return buf;
}

std::wstring DayKey(double epoch) {
    SYSTEMTIME st = ToLocal(epoch);
    wchar_t buf[16];
    swprintf_s(buf, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    return buf;
}

std::wstring ShortDate(double epoch) {
    double now = Now();
    SYSTEMTIME st = ToLocal(epoch), today = ToLocal(now);
    if (DayKey(epoch) == DayKey(now)) return TimeText(epoch);
    if (DayKey(epoch) == DayKey(now - 86400)) return T(L"Gestern", L"Yesterday");
    if (now - epoch < 6 * 86400 && epoch < now) {
        wchar_t buf[64] = L"";
        GetDateFormatEx(LocaleName(), 0, &st, L"dddd", buf, 64, nullptr);
        return buf;
    }
    wchar_t buf[64] = L"";
    GetDateFormatEx(LocaleName(), DATE_SHORTDATE, &st, nullptr, buf, 64, nullptr);
    (void)today;
    return buf;
}

std::wstring LongDate(double epoch, bool withTime) {
    SYSTEMTIME st = ToLocal(epoch);
    wchar_t buf[96] = L"";
    GetDateFormatEx(LocaleName(), DATE_LONGDATE, &st, nullptr, buf, 96, nullptr);
    std::wstring s = buf;
    if (withTime) s = TF2(L"%s um %s", L"%s at %s", s, TimeText(epoch));
    return s;
}

static std::atomic<int> g_gen{0};
void Touched(const wchar_t* what) { ++g_gen; }
int Generation() { return g_gen.load(); }

} // namespace q::store
