// QuasarOS - Screen Time: how long each app was in front, per hour and per day (only while the
// user is at the PC), app limits with a notice, stored only on this PC in screentime.txt.
#include "appwin.h"
#include "qapps.h"
#include "island.h"
#include "screentime.h"
#include <sstream>
#include <set>

namespace q::screentime {

struct AppDay { std::wstring name; double secs = 0; float hours[24] = {}; };
// day key -> app key -> usage
static std::map<std::wstring, std::map<std::wstring, AppDay>> g_days;
static std::map<std::wstring, int> g_limits;          // app key -> minutes per day
static std::set<std::wstring> g_warned;              // "day|key|kind"
static bool g_loaded = false, g_dirty = false;
static double g_lastSave = 0, g_lastSample = 0;
static class ScreenTimeApp* g_app = nullptr;

static std::wstring FilePath() { return store::Path(L"screentime.txt"); }

static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() >= 6 && f[0] == L"D") {
            AppDay& a = g_days[f[1]][f[2]];
            a.name = store::Unesc(f[3]);
            a.secs = _wtof(f[4].c_str());
            auto hs = store::Split(f[5], L',');
            for (int i = 0; i < 24 && i < (int)hs.size(); ++i) a.hours[i] = (float)_wtof(hs[i].c_str());
        } else if (f.size() >= 3 && f[0] == L"L") g_limits[f[1]] = _wtoi(f[2].c_str());
        else if (f.size() >= 2 && f[0] == L"W") g_warned.insert(store::Unesc(f[1]));
    }
}

static void Save() {
    std::vector<std::wstring> lines;
    // keep five weeks
    std::wstring oldest = store::DayKey(store::Now() - 35 * 86400.0);
    for (auto it = g_days.begin(); it != g_days.end();) { if (it->first < oldest) it = g_days.erase(it); else ++it; }
    for (auto& d : g_days)
        for (auto& a : d.second) {
            std::wstring hs;
            for (int i = 0; i < 24; ++i) { if (i) hs += L","; hs += std::to_wstring((int)a.second.hours[i]); }
            lines.push_back(L"D\t" + d.first + L"\t" + a.first + L"\t" + store::Esc(a.second.name) + L"\t" + std::to_wstring((long long)a.second.secs) + L"\t" + hs);
        }
    for (auto& l : g_limits) lines.push_back(L"L\t" + l.first + L"\t" + std::to_wstring(l.second));
    std::wstring today = store::DayKey(store::Now());
    for (auto& w : g_warned) if (w.rfind(today, 0) == 0) lines.push_back(L"W\t" + store::Esc(w));
    store::WriteLines(FilePath(), lines);
    g_dirty = false;
    g_lastSave = NowSeconds();
}

static std::wstring AppNameFor(const std::wstring& key, const std::wstring& exe) {
    if (const AppEntry* a = apps::ByKey(key)) return a->name;
    if (qapps::Has(key)) for (auto& e : qapps::Entries()) if (e.key == key) return e.name;
    std::wstring n = FileDisplayName(exe);
    if (n.empty()) {
        size_t s = exe.find_last_of(L"\\/");
        n = s == std::wstring::npos ? exe : exe.substr(s + 1);
    }
    if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".exe") == 0) n.resize(n.size() - 4);
    return n.empty() ? key : n;
}

static std::wstring Dur(double secs, bool shortForm = false) {
    int m = (int)(secs / 60), h = m / 60;
    m %= 60;
    if (h > 0 && m == 0) return TF(L"%s Std.", L"%s hr", std::to_wstring(h));
    if (h > 0) return shortForm ? TF2(L"%s Std. %s Min.", L"%sh %sm", std::to_wstring(h), std::to_wstring(m))
                                : TF2(L"%s Std. %s Min.", L"%s hr %s min", std::to_wstring(h), std::to_wstring(m));
    if (m > 0) return TF(L"%s Min.", L"%s min", std::to_wstring(m));
    return secs > 0 ? T(L"< 1 Min.", L"< 1 min") : T(L"0 Min.", L"0 min");
}

double Today(const std::wstring& key) {
    Load();
    auto d = g_days.find(store::DayKey(store::Now()));
    if (d == g_days.end()) return 0;
    if (key.empty()) { double s = 0; for (auto& a : d->second) s += a.second.secs; return s; }
    auto a = d->second.find(key);
    return a == d->second.end() ? 0 : a->second.secs;
}

std::vector<Usage> TopToday(int max) {
    Load();
    std::vector<Usage> out;
    auto d = g_days.find(store::DayKey(store::Now()));
    if (d == g_days.end()) return out;
    for (auto& a : d->second) out.push_back({a.first, a.second.name, a.second.secs});
    std::sort(out.begin(), out.end(), [](const Usage& a, const Usage& b) { return a.secs > b.secs; });
    if ((int)out.size() > max) out.resize(max);
    return out;
}

static void RefreshApp();

// Called every 5 seconds by the shell: the app in front gets the time since the last sample.
void Sample() {
    if (!SettingI(L"screenTime", 1)) return;
    Load();
    double now = NowSeconds();
    double dt = g_lastSample > 0 ? std::min(10.0, now - g_lastSample) : 0;
    g_lastSample = now;
    if (dt <= 0) return;
    LASTINPUTINFO li{sizeof(li)};
    if (GetLastInputInfo(&li) && (GetTickCount() - li.dwTime) > 120000) return;   // away from the PC
    HWND fg = GetForegroundWindow();
    if (!fg) return;
    std::wstring exe;
    std::wstring key;
    // QuasarOS' own app windows are counted as their app
    for (auto& e : qapps::Entries()) if (qapps::Window(e.key) == fg) key = e.key;
    if (key.empty()) {
        key = apps::KeyForWindow(fg, &exe);
        if (exe.empty()) return;
        std::wstring le = ToLower(exe);
        if (le.find(L"\\quasaros.exe") != std::wstring::npos) return;   // menu bar, Dock, desktop
        if (le.size() >= 12 && le.compare(le.size() - 12, 12, L"explorer.exe") == 0) {
            wchar_t cls[64] = L"";
            GetClassNameW(fg, cls, 64);
            if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0) return;
        }
    }
    double t = store::Now();
    std::wstring day = store::DayKey(t);
    AppDay& a = g_days[day][key];
    if (a.name.empty()) a.name = AppNameFor(key, exe);
    a.secs += dt;
    a.hours[store::ToLocal(t).wHour] += (float)dt;
    g_dirty = true;
    // limits
    auto lim = g_limits.find(key);
    if (lim != g_limits.end() && lim->second > 0) {
        double limS = lim->second * 60.0;
        if (a.secs >= limS - 300 && a.secs < limS && g_warned.insert(day + L"|" + key + L"|5").second)
            IslandNotify(T(L"Bildschirmzeit", L"Screen Time"), TF(L"Noch 5 Minuten für %s", L"5 minutes left for %s", a.name),
                         TF(L"Dein Limit ist %s pro Tag.", L"Your limit is %s per day.", Dur(limS)), L"quasaros:screentime");
        if (a.secs >= limS && g_warned.insert(day + L"|" + key + L"|0").second) {
            IslandNotify(T(L"Bildschirmzeit", L"Screen Time"), TF(L"Zeitlimit für %s erreicht", L"Time limit reached for %s", a.name),
                         TF(L"Du hast %s heute benutzt.", L"You used it for %s today.", Dur(a.secs)), L"quasaros:screentime", [] { Open(L""); });
            Save();
        }
    }
    if (g_dirty && now - g_lastSave > 60) Save();
    RefreshApp();
}

void Flush() { if (g_dirty) Save(); }

// ---- the window ----

class ScreenTimeApp : public AppWindow {
public:
    int mode = 0;          // 0 day, 1 week
    int offset = 0;        // days (or weeks) back
    std::vector<std::pair<D2D1_RECT_F, std::wstring>> limitHits;
    D2D1_RECT_F seg{}, prevBtn{}, nextBtn{}, recBtn{};
    float scroll = 0;

    ScreenTimeApp() { key = L"quasaros.screentime"; contentW = 760; contentH = 640; }
    std::wstring windowTitle() const override { return T(L"Bildschirmzeit", L"Screen Time"); }
    void opened() override { Load(); offset = 0; }
    void tick() override { invalidate(); }

    std::vector<std::wstring> daysShown() const {
        std::vector<std::wstring> out;
        double now = store::Now();
        if (mode == 0) out.push_back(store::DayKey(now - offset * 86400.0));
        else {
            // the last seven days, oldest first
            for (int i = 6; i >= 0; --i) out.push_back(store::DayKey(now - (offset * 7 + i) * 86400.0));
        }
        return out;
    }

    bool toolbarControl(float px, float py) const override { return PtIn(seg, px, py) || PtIn(prevBtn, px, py) || PtIn(nextBtn, px, py) || PtIn(recBtn, px, py); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        DrawText(dc, windowTitle(), Font(S(14), Weight::Bold), D2D1::RectF(r.left + S(84), r.top, r.left + S(300), r.bottom), p.text, true);
        float cy = (r.top + r.bottom) / 2;
        nextBtn = D2D1::RectF(r.right - S(14) - S(26), cy - S(13), r.right - S(14), cy + S(13));
        prevBtn = D2D1::RectF(nextBtn.left - S(4) - S(26), cy - S(13), nextBtn.left - S(4), cy + S(13));
        for (int k = 0; k < 2; ++k) {
            D2D1_RECT_F b = k ? nextBtn : prevBtn;
            bool en = k ? offset > 0 : true;
            DrawPushButton(dc, b, L"", false, hot(b) && en, en);
            float x = (b.left + b.right) / 2, dx = k ? S(2) : -S(2);
            D2D1_COLOR_F c = en ? p.text : p.faint;
            dc->DrawLine(D2D1::Point2F(x - dx, cy - S(4.5f)), D2D1::Point2F(x + dx, cy), Brush(dc, c), S(1.6f));
            dc->DrawLine(D2D1::Point2F(x + dx, cy), D2D1::Point2F(x - dx, cy + S(4.5f)), Brush(dc, c), S(1.6f));
        }
        seg = D2D1::RectF(prevBtn.left - S(14) - S(170), cy - S(13), prevBtn.left - S(14), cy + S(13));
        DrawSegments(dc, seg, {T(L"Tag", L"Day"), T(L"Woche", L"Week")}, mode);
        recBtn = D2D1::RectF(seg.left - S(12) - S(30), cy - S(13), seg.left - S(12), cy + S(13));
        bool on = SettingI(L"screenTime", 1) != 0;
        if (hot(recBtn)) dc->FillRoundedRectangle(D2D1::RoundedRect(recBtn, S(6), S(6)), Brush(dc, p.hover));
        D2D1_POINT_2F c = D2D1::Point2F((recBtn.left + recBtn.right) / 2, cy);
        dc->DrawEllipse(D2D1::Ellipse(c, S(7), S(7)), Brush(dc, p.sub), S(1.4f));
        if (on) dc->FillEllipse(D2D1::Ellipse(c, S(3.5f), S(3.5f)), Brush(dc, Hex(0xFF3B30)));
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        limitHits.clear();
        auto days = daysShown();
        std::map<std::wstring, AppDay> sum;
        double total = 0;
        float bars[24] = {};
        std::vector<double> perDay;
        for (auto& dk : days) {
            double dayTotal = 0;
            auto it = g_days.find(dk);
            if (it != g_days.end())
                for (auto& a : it->second) {
                    AppDay& s = sum[a.first];
                    s.name = a.second.name;
                    s.secs += a.second.secs;
                    dayTotal += a.second.secs;
                    for (int h = 0; h < 24; ++h) bars[h] += a.second.hours[h];
                }
            perDay.push_back(dayTotal);
            total += dayTotal;
        }
        float x = b.left + S(32), w = b.right - b.left - S(64), y = b.top + S(22) - scroll;
        // headline
        std::wstring when;
        if (mode == 0) when = offset == 0 ? T(L"Heute", L"Today") : offset == 1 ? T(L"Gestern", L"Yesterday") : store::LongDate(store::Now() - offset * 86400.0, false);
        else when = offset == 0 ? T(L"Letzte 7 Tage", L"Last 7 Days") : TF(L"Vor %s Wochen", L"%s weeks ago", std::to_wstring(offset));
        DrawText(dc, when, Font(S(13), Weight::Semibold), D2D1::RectF(x, y, x + w, y + S(20)), p.sub, true);
        y += S(22);
        DrawText(dc, mode == 0 ? Dur(total) : Dur(total / 7), Font(S(32), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(44)), p.text, true);
        y += S(44);
        if (mode == 1) { DrawText(dc, T(L"Durchschnitt pro Tag", L"Daily average"), Font(S(12.5f)), D2D1::RectF(x, y, x + w, y + S(18)), p.sub, true); y += S(20); }
        else {
            // compared with the day before
            std::wstring prevKey = store::DayKey(store::Now() - (offset + 1) * 86400.0);
            double prev = 0;
            auto it = g_days.find(prevKey);
            if (it != g_days.end()) for (auto& a : it->second) prev += a.second.secs;
            if (prev > 60 && total > 0) {
                int pct = (int)std::lround((total - prev) / prev * 100);
                std::wstring pc = std::to_wstring(pct >= 0 ? pct : -pct) + (g.lang == Lang::de ? L" %" : L"%");
                std::wstring t = pct >= 0 ? TF(L"%s mehr als am Vortag", L"%s more than the day before", pc)
                                          : TF(L"%s weniger als am Vortag", L"%s less than the day before", pc);
                DrawText(dc, t, Font(S(12.5f)), D2D1::RectF(x, y, x + w, y + S(18)), p.sub, true);
            }
            y += S(20);
        }
        y += S(12);
        // chart
        float chH = S(150);
        D2D1_RECT_F ch = D2D1::RectF(x, y, x + w - S(40), y + chH);
        int n = mode == 0 ? 24 : 7;
        float maxV = 1;
        for (int i = 0; i < n; ++i) maxV = std::max(maxV, mode == 0 ? bars[i] : (float)perDay[i]);
        float unit = mode == 0 ? 3600.0f : 3600.0f;
        // scale: minutes per hour (day) or hours per day (week)
        float top = mode == 0 ? 60 * 60.0f : std::max(3600.0f, std::ceil(maxV / 3600.0f / 2) * 2 * 3600.0f);
        (void)unit;
        for (int k = 0; k <= 2; ++k) {
            float yy = ch.bottom - (ch.bottom - ch.top) * k / 2;
            dc->DrawLine(D2D1::Point2F(ch.left, yy), D2D1::Point2F(ch.right, yy), Brush(dc, p.sep), 1.0f);
            std::wstring lbl = mode == 0 ? std::to_wstring(30 * k) + L" Min." : std::to_wstring((int)(top / 3600 * k / 2)) + T(L" Std.", L" h");
            if (g.lang != Lang::de && mode == 0) lbl = std::to_wstring(30 * k) + L"m";
            DrawText(dc, lbl, Font(S(10.5f)), D2D1::RectF(ch.right + S(6), yy - S(8), ch.right + S(60), yy + S(8)), p.sub, true);
        }
        float bw = (ch.right - ch.left) / n;
        for (int i = 0; i < n; ++i) {
            float v = mode == 0 ? bars[i] : (float)perDay[i];
            float hgt = (ch.bottom - ch.top) * std::min(1.0f, v / top);
            D2D1_RECT_F br = D2D1::RectF(ch.left + i * bw + bw * 0.18f, ch.bottom - hgt, ch.left + (i + 1) * bw - bw * 0.18f, ch.bottom);
            if (hgt > 0.5f) dc->FillRoundedRectangle(D2D1::RoundedRect(br, std::min(S(3), (br.right - br.left) / 2), std::min(S(3), (br.right - br.left) / 2)), Brush(dc, Hex(0x0A84FF)));
            if (mode == 0 && i % 6 == 0) {
                wchar_t lb[8];
                swprintf_s(lb, L"%02d", i);
                DrawText(dc, lb, Font(S(10.5f)), D2D1::RectF(ch.left + i * bw, ch.bottom + S(4), ch.left + i * bw + S(30), ch.bottom + S(18)), p.sub, true);
            } else if (mode == 1) {
                double t = store::Now() - (offset * 7 + (6 - i)) * 86400.0;
                SYSTEMTIME st = store::ToLocal(t);
                wchar_t lb[16] = L"";
                GetDateFormatEx(LocaleName(), 0, &st, L"ddd", lb, 16, nullptr);
                DrawText(dc, lb, Font(S(10.5f), Weight::Regular, true), D2D1::RectF(ch.left + i * bw, ch.bottom + S(4), ch.left + (i + 1) * bw, ch.bottom + S(18)), p.sub, true);
            }
        }
        y = ch.bottom + S(34);
        // most used
        DrawText(dc, T(L"Meistgenutzt", L"Most Used"), Font(S(14), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(22)), p.text, true);
        y += S(30);
        std::vector<std::pair<std::wstring, AppDay*>> list;
        for (auto& a : sum) list.push_back({a.first, &a.second});
        std::sort(list.begin(), list.end(), [](auto& a, auto& b2) { return a.second->secs > b2.second->secs; });
        double top1 = list.empty() ? 1 : std::max(1.0, list.front().second->secs);
        for (auto& it : list) {
            if (it.second->secs < 30) continue;
            D2D1_RECT_F rr = D2D1::RectF(x - S(8), y, x + w + S(8), y + S(46));
            if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, p.hover));
            D2D1_RECT_F ir = RectF(x, y + S(7), S(32), S(32));
            if (qapps::Has(it.first)) qapps::DrawIcon(dc, it.first, ir);
            else if (const AppEntry* a = apps::ByKey(it.first)) DrawAppIcon(dc, a->iconPath, ir);
            else {
                FillSquircle(dc, ir, S(7), p.field);
                DrawText(dc, it.second->name.substr(0, 1), Font(S(14), Weight::Bold, true), ir, p.sub, true);
            }
            float tx = x + S(44);
            DrawText(dc, it.second->name, Font(S(13), Weight::Medium), D2D1::RectF(tx, y + S(5), x + w - S(160), y + S(23)), p.text, true);
            float barW = (x + w - S(170) - tx) * (float)(it.second->secs / top1);
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx, y + S(28), tx + std::max(S(4), barW), y + S(34)), S(3), S(3)), Brush(dc, Hex(0x0A84FF, 0.85f)));
            DrawTextRight(dc, Dur(mode == 0 ? it.second->secs : it.second->secs / 7, true), Font(S(12.5f)), D2D1::RectF(x + w - S(160), y, x + w - S(44), y + S(46)), p.sub, true);
            // limit (hourglass)
            D2D1_RECT_F lb = D2D1::RectF(x + w - S(32), y + S(9), x + w - S(4), y + S(37));
            auto li = g_limits.find(it.first);
            bool has = li != g_limits.end() && li->second > 0;
            if (hot(lb)) dc->FillRoundedRectangle(D2D1::RoundedRect(lb, S(6), S(6)), Brush(dc, p.sel));
            D2D1_COLOR_F lc = has ? Hex(0x5E5CE6) : p.faint;
            float cx = (lb.left + lb.right) / 2, cy = (lb.top + lb.bottom) / 2;
            dc->DrawLine(D2D1::Point2F(cx - S(5), cy - S(7)), D2D1::Point2F(cx + S(5), cy - S(7)), Brush(dc, lc), S(1.4f));
            dc->DrawLine(D2D1::Point2F(cx - S(5), cy + S(7)), D2D1::Point2F(cx + S(5), cy + S(7)), Brush(dc, lc), S(1.4f));
            dc->DrawLine(D2D1::Point2F(cx - S(4), cy - S(6)), D2D1::Point2F(cx + S(4), cy + S(6)), Brush(dc, lc), S(1.3f));
            dc->DrawLine(D2D1::Point2F(cx + S(4), cy - S(6)), D2D1::Point2F(cx - S(4), cy + S(6)), Brush(dc, lc), S(1.3f));
            if (has) DrawTextRight(dc, Dur(li->second * 60.0, true), Font(S(10.5f)), D2D1::RectF(lb.left - S(90), y + S(28), lb.left - S(4), y + S(44)), Hex(0x5E5CE6), true);
            limitHits.push_back({lb, it.first});
            y += S(48);
        }
        if (list.empty() || total < 30) {
            DrawText(dc, SettingI(L"screenTime", 1) ? T(L"Noch keine Daten. QuasarOS zählt, wie lange jede App im Vordergrund ist, solange du am PC bist.",
                                                         L"No data yet. QuasarOS counts how long each app is in front while you are at the PC.")
                                                     : T(L"Die Aufzeichnung ist aus (roter Punkt oben).", L"Recording is off (red dot at the top)."),
                     Font(S(12.5f)), D2D1::RectF(x, y, x + w, y + S(40)), p.sub, true);
            y += S(40);
        }
        DrawText(dc, T(L"Die Daten bleiben nur auf diesem PC.", L"The data stays on this PC only."), Font(S(11)), D2D1::RectF(x, y + S(10), x + w, y + S(26)), p.faint, true);
        float totalH = y + S(40) + scroll - b.top;
        scroll = std::clamp(scroll, 0.0f, std::max(0.0f, totalH - (b.bottom - b.top)));
    }

    void down(float px, float py, int button) override {
        int s = SegmentAt(seg, 2, px, py);
        if (s >= 0) { mode = s; offset = 0; scroll = 0; return; }
        if (PtIn(prevBtn, px, py)) { ++offset; return; }
        if (PtIn(nextBtn, px, py)) { offset = std::max(0, offset - 1); return; }
        if (PtIn(recBtn, px, py)) {
            std::vector<MenuItem> m;
            bool on = SettingI(L"screenTime", 1) != 0;
            MenuItem t; t.text = T(L"Bildschirmzeit aufzeichnen", L"Record Screen Time"); t.checked = on;
            t.action = [this, on] { SetSettingI(L"screenTime", on ? 0 : 1); invalidate(); };
            m.push_back(t);
            MenuItem del; del.text = T(L"Alle Daten löschen", L"Delete All Data");
            del.action = [this] { g_days.clear(); g_warned.clear(); Save(); invalidate(); };
            m.push_back(del);
            popup(m, px, py);
            return;
        }
        for (auto& h : limitHits)
            if (PtIn(h.first, px, py)) {
                std::wstring k = h.second;
                std::vector<MenuItem> m;
                m.push_back(MenuItem::Header(T(L"Limit pro Tag", L"Daily limit")));
                for (int mins : {0, 15, 30, 60, 90, 120, 180, 240}) {
                    MenuItem i; i.text = mins == 0 ? T(L"Kein Limit", L"No Limit") : Dur(mins * 60.0, true);
                    auto li = g_limits.find(k);
                    i.checked = (li == g_limits.end() ? 0 : li->second) == mins;
                    i.action = [this, k, mins] { if (mins) g_limits[k] = mins; else g_limits.erase(k); Save(); invalidate(); };
                    m.push_back(i);
                }
                popup(m, px, py);
                return;
            }
    }
    void wheel(float delta) override { scroll -= delta * S(60); }
};

static void RefreshApp() { if (g_app && g_app->isOpen()) g_app->invalidate(); }

void Open(const std::wstring&) {
    if (!g_app) g_app = new ScreenTimeApp();
    g_app->openApp();
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new ScreenTimeApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    if (op == L"demo") {
        Load();
        double now = store::Now();
        struct D { const wchar_t* key; const wchar_t* name; double mins; };
        const D apps[] = {{L"demo.browser", L"Browser", 140}, {L"demo.code", L"Code", 95}, {L"demo.chat", L"Chat", 48}, {L"quasaros.notes", L"Notizen", 22}, {L"demo.music", L"Musik", 15}};
        for (int dback = 0; dback < 7; ++dback) {
            std::wstring dk = store::DayKey(now - dback * 86400.0);
            g_days[dk].clear();
            for (auto& a : apps) {
                AppDay& x = g_days[dk][a.key];
                x.name = a.name;
                double f = 0.6 + 0.8 * ((dback * 7 + wcslen(a.key)) % 5) / 4.0;
                x.secs = a.mins * 60 * f;
                for (int h = 8; h < 23; ++h) x.hours[h] = (float)(x.secs / 15 * (0.4 + ((h * 3 + dback) % 7) / 6.0));
            }
        }
        g_limits[L"demo.chat"] = 60;
        g_app->openApp();
    } else if (op == L"week") { g_app->openApp(); g_app->mode = 1; }
    g_app->invalidate();
}

} // namespace q::screentime
