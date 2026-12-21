// QuasarOS - Clock (3.1): world clock, alarms, stopwatch and timer, like the Clock app on the Mac.
// Alarms are kept in data\clock-alarms.txt (this PC only, not synced). Alarms and the timer ring
// from Tick() even while the window is closed: a notification in the Dynamic Island and a sound.
#include <set>
#include "appwin.h"
#include "clock.h"
#include "qapps.h"
#include "island.h"
#include "widgetkit.h"
#include "textfield.h"
#include <mmsystem.h>
#include <sstream>

namespace q::clock {

struct Alarm {
    std::wstring id;
    int h = 7, m = 0;
    int days = 0;        // 0 = once, else bit 0 = Monday ... bit 6 = Sunday
    int sound = 1;       // Windows' "Alarm01.wav" ... "Alarm10.wav"
    bool on = true;
    std::wstring label;
};

static std::vector<Alarm> g_alarms;
static bool g_loaded = false;
// stopwatch
static double g_swStart = 0, g_swAcc = 0;
static bool g_swRun = false;
static std::vector<double> g_laps;   // lap times (seconds), newest last
// timer
static double g_tEnd = 0, g_tLeft = 0, g_tTotal = 0;
static bool g_tRun = false;
static bool g_tIsland = false;   // the countdown is shown in the Dynamic Island (its pause and stop count too)
static bool g_tAdopted = false;
static bool g_swIsland = false;  // the stopwatch is shown in the Dynamic Island too  // started in the island (by the assistant): the island rings it, not the app

static bool IslandTimerOn() { return g.shellRunning && IslandRunning() && SettingI(L"islandOn", 1) && SettingI(L"islandTimer", 1); }

static std::wstring FilePath() { return store::Path(L"clock-alarms.txt"); }

static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    g_alarms.clear();
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() < 7 || f[0] != L"A") continue;
        Alarm a;
        a.id = f[1];
        a.h = std::clamp(_wtoi(f[2].c_str()), 0, 23);
        a.m = std::clamp(_wtoi(f[3].c_str()), 0, 59);
        a.days = _wtoi(f[4].c_str()) & 0x7F;
        a.on = f[5] == L"1";
        a.label = store::Unesc(f[6]);
        a.sound = f.size() > 7 ? std::clamp(_wtoi(f[7].c_str()), 1, 10) : 1;   // older files have no sound
        g_alarms.push_back(a);
    }
}

static void Save() {
    std::vector<std::wstring> lines;
    for (auto& a : g_alarms)
        lines.push_back(L"A\t" + a.id + L"\t" + std::to_wstring(a.h) + L"\t" + std::to_wstring(a.m) + L"\t" + std::to_wstring(a.days) + L"\t" +
                        (a.on ? L"1" : L"0") + L"\t" + store::Esc(a.label) + L"\t" + std::to_wstring(a.sound));
    store::WriteLines(FilePath(), lines);
}

static std::wstring Two(int v) { wchar_t b[8]; swprintf_s(b, L"%02d", v); return b; }

// 1:05,32 / 05,32 (hundredths with the local decimal separator)
static std::wstring StopText(double s) {
    if (s < 0) s = 0;
    int total = (int)(s * 100 + 0.5);
    int cs = total % 100, sec = (total / 100) % 60, min = total / 6000;
    return Two(min) + L":" + Two(sec) + std::wstring(1, DecimalSeparator()) + Two(cs);
}
static std::wstring TimerText(double s) {
    int t = (int)std::ceil(std::max(0.0, s));
    int h = t / 3600, m = (t / 60) % 60, sec = t % 60;
    return h > 0 ? std::to_wstring(h) + L":" + Two(m) + L":" + Two(sec) : Two(m) + L":" + Two(sec);
}

// i18n-table: {de, en} pairs below are translated with T()
static const wchar_t* kDayShort[7][2] = {{L"Mo", L"Mo"}, {L"Di", L"Tu"}, {L"Mi", L"We"}, {L"Do", L"Th"}, {L"Fr", L"Fr"}, {L"Sa", L"Sa"}, {L"So", L"Su"}};

static std::wstring DaysText(int days) {
    if (days == 0) return T(L"Einmal", L"Once");
    if (days == 0x7F) return T(L"Jeden Tag", L"Every day");
    if (days == 0x1F) return T(L"Werktags", L"Weekdays");
    if (days == 0x60) return T(L"Am Wochenende", L"Weekends");
    std::wstring s;
    for (int i = 0; i < 7; ++i)
        if (days & (1 << i)) s += (s.empty() ? L"" : L", ") + std::wstring(T(kDayShort[i][0], kDayShort[i][1]));
    return s;
}

static std::wstring SoundFile(int sound) {
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    wchar_t name[32];
    swprintf_s(name, L"\\Media\\Alarm%02d.wav", std::clamp(sound, 1, 10));
    return std::wstring(win) + name;
}

// Snoozed alarms (in memory only): a click on an alarm's notification rings it again in 9 minutes.
// One snooze per ring (the notification stays clickable in the history); a deleted alarm's snoozes are dropped.
struct Snooze { double at; std::wstring title; int sound; std::wstring alarmId; };
static std::vector<Snooze> g_snoozes;
static const int kSnoozeMin = 9;
static int g_ringCount = 0;
static std::set<int> g_snoozedRings;

static void Ring(const std::wstring& title, const std::wstring& text, int sound = 1, const std::wstring& alarmId = L"") {
    Log(L"clock: ring %s", title.c_str());
    if (!alarmId.empty()) {
        int ringId = ++g_ringCount;
        IslandNotify(T(L"Uhr", L"Clock"), title, text + L" \u00B7 " + T(L"Klicken: 9 Min. schlummern", L"Click to snooze 9 min"), L"quasaros:clock",
                     [title, sound, alarmId, ringId] {
                         if (!g_snoozedRings.insert(ringId).second) { Open(L"alarm"); return; }   // snoozed already
                         double at = NowSeconds() + kSnoozeMin * 60;
                         g_snoozes.push_back({at, title, sound, alarmId});
                         SYSTEMTIME st;
                         GetLocalTime(&st);
                         int m = st.wHour * 60 + st.wMinute + kSnoozeMin;
                         wchar_t hm[8];
                         swprintf_s(hm, L"%02d:%02d", (m / 60) % 24, m % 60);
                         Log(L"clock: snoozed %s", title.c_str());
                         IslandNotify(T(L"Uhr", L"Clock"), TF(L"Schlummern bis %s", L"Snoozing until %s", hm), title, L"quasaros:clock");
                     });
    } else
        IslandNotify(T(L"Uhr", L"Clock"), title, text, L"quasaros:clock");
    if (g.headless) return;
    std::wstring wav = SoundFile(sound);
    if (GetFileAttributesW(wav.c_str()) == INVALID_FILE_ATTRIBUTES || !PlaySoundW(wav.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT))
        PlaySoundW(L"SystemExclamation", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
}

bool ParseDuration(const std::wstring& in, double& seconds) {
    std::wstring t = in;
    while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    if (t.empty()) return false;
    seconds = 0;
    if (t.find(L':') != std::wstring::npos) {   // m:ss or h:mm:ss
        int a = 0, b = 0, c = 0;
        wchar_t tail = 0;
        int n = swscanf_s(t.c_str(), L"%d:%d:%d%c", &a, &b, &c, &tail, 1);
        if (n == 3 && a >= 0 && b >= 0 && b < 60 && c >= 0 && c < 60) seconds = a * 3600.0 + b * 60.0 + c;
        else {
            n = swscanf_s(t.c_str(), L"%d:%d%c", &a, &b, &tail, 1);
            if (n != 2 || a < 0 || b < 0 || b >= 60) return false;
            seconds = a * 60.0 + b;
        }
    } else {
        size_t i = 0;
        std::wstring num;
        while (i < t.size() && (iswdigit(t[i]) || t[i] == L',' || t[i] == L'.')) num += t[i] == L',' ? L'.' : t[i], ++i;
        if (num.empty() || std::count(num.begin(), num.end(), L'.') > 1) return false;
        double v = _wtof(num.c_str());
        std::wstring unit = ToLower(t.substr(i));
        while (!unit.empty() && iswspace(unit.front())) unit.erase(unit.begin());
        while (!unit.empty() && unit.back() == L'.') unit.pop_back();
        static const wchar_t* secs[] = {L"s", L"sek", L"sec", L"sekunde", L"sekunden", L"second", L"seconds"};
        static const wchar_t* mins[] = {L"", L"m", L"min", L"mins", L"minute", L"minuten", L"minutes"};
        static const wchar_t* hours[] = {L"h", L"std", L"stunde", L"stunden", L"hour", L"hours"};
        auto in = [&](auto& list) { for (auto w : list) if (unit == w) return true; return false; };
        if (in(secs)) seconds = v;
        else if (in(mins)) seconds = v * 60;
        else if (in(hours)) seconds = v * 3600;
        else return false;
    }
    seconds = std::round(seconds);
    return seconds >= 1 && seconds <= 24 * 3600;
}

std::wstring DurationText(double s) { return TimerText(s); }

bool AddAlarm(const std::wstring& time, const std::wstring& label, int& h, int& m) {
    h = m = -1;
    std::wstring t = time;
    while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    wchar_t tail = 0;
    if (swscanf_s(t.c_str(), L"%d:%d%c", &h, &m, &tail, 1) != 2 && swscanf_s(t.c_str(), L"%d.%d%c", &h, &m, &tail, 1) != 2) {
        m = 0;
        if (t.empty() || t.size() > 2 || !std::all_of(t.begin(), t.end(), [](wchar_t c) { return iswdigit(c) != 0; })) return false;
        h = _wtoi(t.c_str());
    }
    if (h < 0 || h > 23 || m < 0 || m > 59) return false;
    Load();
    Alarm a;
    a.id = store::NewId();
    a.h = h;
    a.m = m;
    a.label = label.substr(0, 80);
    g_alarms.push_back(a);
    std::sort(g_alarms.begin(), g_alarms.end(), [](const Alarm& x, const Alarm& y) { return x.h * 60 + x.m < y.h * 60 + y.m; });
    Save();
    Log(L"clock: alarm added for %02d:%02d", h, m);
    return true;
}

void StartTimer(double seconds) {
    if (seconds <= 0) return;
    g_tTotal = g_tLeft = seconds;
    g_tEnd = NowSeconds() + seconds;
    g_tRun = true;
    g_tAdopted = false;
    g_tIsland = IslandTimerOn();
    if (g_tIsland) IslandStartTimer((int)std::lround(seconds), T(L"Timer", L"Timer"), true);
}

bool NextAlarm(int& h, int& m, std::wstring& label, double& inSeconds) {
    Load();
    SYSTEMTIME now;
    GetLocalTime(&now);
    int nowMin = now.wHour * 60 + now.wMinute;
    int todayBit = (now.wDayOfWeek + 6) % 7;   // Monday = 0
    int best = -1;
    for (const auto& a : g_alarms) {
        if (!a.on) continue;
        int at = a.h * 60 + a.m;
        for (int d = 0; d <= 7; ++d) {
            if (d == 0 && at <= nowMin) continue;   // this minute or earlier: next time
            if (a.days != 0 && !(a.days & (1 << ((todayBit + d) % 7)))) continue;
            int mins = d * 1440 + at - nowMin;
            if (best < 0 || mins < best) { best = mins; h = a.h; m = a.m; label = a.label; }
            break;
        }
    }
    if (best < 0) return false;
    inSeconds = best * 60.0 - now.wSecond;
    return true;
}
int AlarmsOn() {
    Load();
    return (int)std::count_if(g_alarms.begin(), g_alarms.end(), [](const Alarm& a) { return a.on; });
}

bool TimerActive() { return g_tRun || g_tLeft > 0; }
bool TimerRunning() { return g_tRun; }
double TimerLeft() { return g_tRun ? std::max(0.0, g_tEnd - NowSeconds()) : g_tLeft; }
bool StopwatchRunning() { return g_swRun; }
double StopwatchElapsed() { return g_swAcc + (g_swRun ? NowSeconds() - g_swStart : 0); }
void StopwatchToggle() {
    double now = NowSeconds();
    if (g_swRun) {
        g_swAcc += now - g_swStart;
        g_swRun = false;
        if (g_swIsland) IslandPauseStopwatch(true);
    } else {
        g_swStart = now;
        g_swRun = true;
        if (g_swIsland && IslandStopwatchActive()) IslandPauseStopwatch(false);
        else if (g_swIsland) IslandStartStopwatch(T(L"Stoppuhr", L"Stopwatch"), g_swAcc);   // stopped in the island a moment ago
        else if (IslandTimerOn()) { IslandStartStopwatch(T(L"Stoppuhr", L"Stopwatch"), g_swAcc); g_swIsland = true; }
    }
}
void StopwatchReset() {
    g_swRun = false;
    g_swAcc = 0;
    g_laps.clear();
    if (g_swIsland) IslandStopStopwatch();
    g_swIsland = false;
}
void StopwatchLap() {
    double sum = 0;
    for (double l : g_laps) sum += l;
    g_laps.push_back(StopwatchElapsed() - sum);
}

// pause/resume/cancel (app or widget): the island follows
void PauseTimer(bool pause) {
    if (pause && g_tRun) {
        double left = g_tEnd - NowSeconds();
        if (left <= 0.05) return;   // already over: Tick() rings it
        g_tLeft = left;
        g_tRun = false;
    } else if (!pause && !g_tRun && g_tLeft > 0) {
        g_tEnd = NowSeconds() + g_tLeft;
        g_tRun = true;
    } else return;
    if (g_tIsland) IslandPauseTimer(pause);
}
void CancelTimer() {
    g_tRun = false;
    g_tLeft = 0;
    if (g_tIsland) IslandStopTimer();
    g_tIsland = g_tAdopted = false;
}

// ---- the window ----
class ClockApp : public AppWindow {
public:
    int tab = 0;   // 0 world, 1 alarms, 2 stopwatch, 3 timer
    D2D1_RECT_F tabSeg{}, addBtn{};
    std::vector<std::pair<D2D1_RECT_F, int>> cityHits, alarmHits, switchHits;
    D2D1_RECT_F leftBtn{}, rightBtn{}, delBtn{}, soundRc{};
    D2D1_RECT_F dayRc[7]{};
    std::vector<std::pair<D2D1_RECT_F, int>> presetHits;
    std::wstring sel;                 // the alarm being edited
    float alarmScroll = 0;            // design px scrolled in the alarm list
    float listBottom_ = 0;            // where the alarm list ends (layer px), from the last paint
    bool revealSel = false;           // scroll the selected alarm into view at the next paint
    TextEdit fTime, fLabel, fMinutes;
    std::wstring loadedTime, loadedLabel;

    ClockApp() {
        key = L"quasaros.clock";
        contentW = 600;
        contentH = 460;
        toolbarH = 52;
        fTime.multiline = fLabel.multiline = fMinutes.multiline = false;
        tab = std::clamp(SettingI(L"clockTab", 0), 0, 3);
    }
    std::wstring windowTitle() const override { return T(L"Uhr", L"Clock"); }
    bool toolbarControl(float px, float py) const override { return PtIn(tabSeg, px, py) || PtIn(addBtn, px, py); }
    bool animating() const override { return isOpen() && !IsIconic(hwnd) && ((tab == 2 && g_swRun) || (tab == 3 && g_tRun)); }
    void tick() override { invalidate(); }

    std::vector<int> cities() const {
        std::wstring s = SettingS(L"clockCities", L"5,0,1,2");
        if (s == L"none") return {};   // every city removed (an empty list would mean the widget's defaults)
        return wk::WorldClockCities(s);
    }
    void setCities(const std::vector<int>& v) {
        std::wstring s;
        for (int c : v) s += (s.empty() ? L"" : L",") + std::to_wstring(c);
        SetSettingS(L"clockCities", s.empty() ? L"none" : s);
    }
    Alarm* cur() {
        for (auto& a : g_alarms) if (a.id == sel) return &a;
        return nullptr;
    }
    void selectAlarm(std::wstring id) {   // by value: commit() can sort the vector the id came from
        commit();
        sel = id;
        revealSel = true;
        Alarm* a = cur();
        fTime.set(a ? Two(a->h) + L":" + Two(a->m) : L"");
        fLabel.set(a ? a->label : L"");
        loadedTime = fTime.text;
        loadedLabel = fLabel.text;
        focus(nullptr);
        invalidate();
    }
    // the fields into the alarm (a time that does not parse is left as it was)
    void commit() {
        Alarm* a = cur();
        if (!a) return;
        bool ch = false;
        if (fTime.text != loadedTime) {
            int h = -1, m = -1;
            if ((swscanf_s(fTime.text.c_str(), L"%d:%d", &h, &m) == 2 || swscanf_s(fTime.text.c_str(), L"%d.%d", &h, &m) == 2) && h >= 0 && h < 24 && m >= 0 && m < 60) {
                a->h = h; a->m = m; a->on = true; ch = true;
            }
            fTime.set(Two(a->h) + L":" + Two(a->m));   // a time that does not parse shows the old one again
            loadedTime = fTime.text;
        }
        if (fLabel.text != loadedLabel) { a->label = fLabel.text.substr(0, 80); loadedLabel = fLabel.text; ch = true; }
        if (ch) {
            std::sort(g_alarms.begin(), g_alarms.end(), [](const Alarm& x, const Alarm& y) { return x.h * 60 + x.m < y.h * 60 + y.m; });
            Save();
        }
    }
    void closed() override { commit(); focus(nullptr); sel.clear(); }
    void deselect() { commit(); focus(nullptr); sel.clear(); invalidate(); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2;
        float w2 = S(360);
        float cx = (r.left + r.right) / 2 + S(20);
        tabSeg = D2D1::RectF(cx - w2 / 2, cy - S(13), cx + w2 / 2, cy + S(13));
        DrawSegments(dc, tabSeg, {T(L"Weltuhr", L"World Clock"), T(L"Wecker", L"Alarms"), T(L"Stoppuhr", L"Stopwatch"), T(L"Timer", L"Timer")}, tab);
        addBtn = {};
        if (tab == 0 || tab == 1) {
            addBtn = D2D1::RectF(r.right - S(44), cy - S(14), r.right - S(14), cy + S(14));
            if (hot(addBtn)) dc->FillRoundedRectangle(D2D1::RoundedRect(addBtn, S(6), S(6)), Brush(dc, p.hover));
            DrawPlusGlyph(dc, D2D1::Point2F((addBtn.left + addBtn.right) / 2, cy), S(12), p.sub, S(1.6f));
        }
    }

    // a round dial with hour and minute hands
    static void Dial(ID2D1DeviceContext* dc, D2D1_POINT_2F c, float rad, const SYSTEMTIME& st, bool night) {
        AppPal p = Pal();
        D2D1_COLOR_F face = night ? Hex(0x1C1C1E) : Hex(0xFFFFFF), ink = night ? Hex(0xFFFFFF) : Hex(0x1C1C1E);
        dc->FillEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, face));
        dc->DrawEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, p.sep), S(1));
        for (int i = 0; i < 12; ++i) {
            float a = i * 3.14159265f / 6;
            float r1 = rad * (i % 3 == 0 ? 0.78f : 0.84f), r2 = rad * 0.9f;
            dc->DrawLine(D2D1::Point2F(c.x + sinf(a) * r1, c.y - cosf(a) * r1), D2D1::Point2F(c.x + sinf(a) * r2, c.y - cosf(a) * r2),
                         Brush(dc, Rgba(ink.r, ink.g, ink.b, 0.55f)), S(i % 3 == 0 ? 1.6f : 1.0f));
        }
        float hm = (st.wHour % 12 + st.wMinute / 60.0f) * 3.14159265f / 6, mm = (st.wMinute + st.wSecond / 60.0f) * 3.14159265f / 30;
        float sm = st.wSecond * 3.14159265f / 30;
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(hm) * rad * 0.5f, c.y - cosf(hm) * rad * 0.5f), Brush(dc, ink), S(3));
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(mm) * rad * 0.74f, c.y - cosf(mm) * rad * 0.74f), Brush(dc, ink), S(2.2f));
        dc->DrawLine(c, D2D1::Point2F(c.x + sinf(sm) * rad * 0.8f, c.y - cosf(sm) * rad * 0.8f), Brush(dc, Hex(0xFF9F0A)), S(1.2f));
        dc->FillEllipse(D2D1::Ellipse(c, S(2.6f), S(2.6f)), Brush(dc, Hex(0xFF9F0A)));
    }

    void drawWorld(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        cityHits.clear();
        auto list = cities();
        SYSTEMTIME here;
        GetLocalTime(&here);
        int cols = 3;
        float cw = (b.right - b.left - S(40)) / cols, ch = S(190);
        for (size_t i = 0; i < list.size() && i < 6; ++i) {
            float x = b.left + S(20) + (i % cols) * cw, y = b.top + S(16) + (i / cols) * ch;
            D2D1_RECT_F card = D2D1::RectF(x + S(6), y, x + cw - S(6), y + ch - S(12));
            if (hot(card)) dc->FillRoundedRectangle(D2D1::RoundedRect(card, S(12), S(12)), Brush(dc, p.hover));
            SYSTEMTIME st{};
            bool ok = wk::WorldClockTime(list[i], st);
            if (!ok) st = here;
            D2D1_POINT_2F c = D2D1::Point2F((card.left + card.right) / 2, card.top + S(62));
            Dial(dc, c, S(48), st, st.wHour < 6 || st.wHour >= 18);
            DrawText(dc, wk::WorldClockCityName(list[i]), Font(S(14), Weight::Semibold, true), D2D1::RectF(card.left, card.top + S(118), card.right, card.top + S(138)), p.text, true);
            // "Today, +1 h" against the local time
            int64_t dl = (int64_t)st.wDay - here.wDay;
            if (dl > 1) dl = -1;
            if (dl < -1) dl = 1;
            int diffMin = (int)(dl * 1440 + (st.wHour * 60 + st.wMinute) - (here.wHour * 60 + here.wMinute));
            diffMin = (int)std::lround(diffMin / 15.0) * 15;
            std::wstring day = dl == 0 ? T(L"Heute", L"Today") : dl > 0 ? T(L"Morgen", L"Tomorrow") : T(L"Gestern", L"Yesterday");
            std::wstring off;
            if (diffMin != 0) {
                int ah = std::abs(diffMin) / 60, am = std::abs(diffMin) % 60;
                off = std::wstring(diffMin > 0 ? L"+" : L"\u2212") + std::to_wstring(ah) + (am ? std::wstring(1, DecimalSeparator()) + (am == 30 ? L"5" : am == 15 ? L"25" : L"75") : L"") + L" " + T(L"Std.", L"h");
            }
            DrawText(dc, day + (off.empty() ? L"" : L", " + off), Font(S(11.5f), Weight::Regular, true), D2D1::RectF(card.left, card.top + S(138), card.right, card.top + S(156)), p.sub, true);
            DrawText(dc, Two(st.wHour) + L":" + Two(st.wMinute), Font(S(12), Weight::Medium, true), D2D1::RectF(card.left, card.top + S(156), card.right, card.top + S(174)), p.sub, true);
            cityHits.push_back({card, list[i]});
        }
        if (list.empty())
            DrawText(dc, T(L"Mit + eine Stadt hinzufügen", L"Add a city with +"), Font(S(13), Weight::Regular, true), D2D1::RectF(b.left, b.top + S(120), b.right, b.top + S(140)), p.sub);
    }

    static void Switch(ID2D1DeviceContext* dc, const D2D1_RECT_F& sw, bool on) {
        AppPal p = Pal();
        dc->FillRoundedRectangle(D2D1::RoundedRect(sw, (sw.bottom - sw.top) / 2, (sw.bottom - sw.top) / 2), Brush(dc, on ? Hex(0x34C759) : p.field));
        float r = (sw.bottom - sw.top) / 2 - S(2);
        float kx = on ? sw.right - r - S(2) : sw.left + r + S(2);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (sw.top + sw.bottom) / 2), r, r), Brush(dc, Rgba(1, 1, 1, 1)));
    }

    void drawAlarms(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        alarmHits.clear();
        switchHits.clear();
        Load();
        bool editing = cur() != nullptr;
        float listBottom = editing ? b.bottom - S(150) : b.bottom - S(10);
        listBottom_ = listBottom;
        float listH = (listBottom - (b.top + S(8))) / S(1);
        float maxScroll = std::max(0.0f, (float)g_alarms.size() * 70 - listH);
        if (revealSel) {
            revealSel = false;
            for (size_t i = 0; i < g_alarms.size(); ++i)
                if (g_alarms[i].id == sel) {
                    float top = i * 70.0f, bottom = top + 70;
                    if (top < alarmScroll) alarmScroll = top;
                    else if (bottom > alarmScroll + listH) alarmScroll = bottom - listH;
                }
        }
        alarmScroll = std::clamp(alarmScroll, 0.0f, maxScroll);
        dc->PushAxisAlignedClip(D2D1::RectF(b.left, b.top, b.right, listBottom), D2D1_ANTIALIAS_MODE_ALIASED);
        float y = b.top + S(8) - S(alarmScroll);
        for (size_t i = 0; i < g_alarms.size(); ++i) {
            const Alarm& a = g_alarms[i];
            D2D1_RECT_F row = D2D1::RectF(b.left + S(20), y, b.right - S(20), y + S(66));
            if (row.top > listBottom) break;
            if (row.bottom < b.top) { y += S(70); continue; }
            if (a.id == sel) dc->FillRoundedRectangle(D2D1::RoundedRect(row, S(10), S(10)), Brush(dc, p.sel));
            else if (hot(row)) dc->FillRoundedRectangle(D2D1::RoundedRect(row, S(10), S(10)), Brush(dc, p.hover));
            D2D1_COLOR_F c = a.on ? p.text : p.sub;
            DrawText(dc, Two(a.h) + L":" + Two(a.m), Font(S(32), Weight::Regular), D2D1::RectF(row.left + S(14), row.top + S(4), row.left + S(160), row.top + S(46)), c, true);
            std::wstring sub = (a.label.empty() ? std::wstring(T(L"Wecker", L"Alarm")) : a.label) + L", " + DaysText(a.days);
            DrawText(dc, sub, Font(S(12)), D2D1::RectF(row.left + S(16), row.top + S(44), row.right - S(70), row.top + S(62)), p.sub, true);
            D2D1_RECT_F sw = D2D1::RectF(row.right - S(58), row.top + S(21), row.right - S(16), row.top + S(45));
            Switch(dc, sw, a.on);
            switchHits.push_back({sw, (int)i});
            alarmHits.push_back({row, (int)i});
            dc->FillRectangle(D2D1::RectF(row.left + S(12), row.bottom + S(2), row.right - S(12), row.bottom + S(3)), Brush(dc, p.sep));
            y += S(70);
        }
        dc->PopAxisAlignedClip();
        if (g_alarms.empty())
            DrawText(dc, T(L"Keine Wecker. Mit + einen hinzufügen.", L"No alarms. Add one with +."), Font(S(13), Weight::Regular, true), D2D1::RectF(b.left, b.top + S(120), b.right, b.top + S(140)), p.sub);
        // the selected alarm: time, label, days, delete
        for (auto& d : dayRc) d = {};
        delBtn = soundRc = {};
        if (Alarm* a = cur()) {
            float ey = b.bottom - S(140);
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.left + S(20), ey, b.right - S(20), b.bottom - S(12)), S(12), S(12)), Brush(dc, p.card));
            DrawText(dc, T(L"Zeit", L"Time"), Font(S(12), Weight::Semibold), D2D1::RectF(b.left + S(36), ey + S(16), b.left + S(110), ey + S(36)), p.sub, true);
            DrawField(dc, D2D1::RectF(b.left + S(110), ey + S(12), b.left + S(190), ey + S(40)), fTime, L"07:00", 14);
            DrawText(dc, T(L"Name", L"Label"), Font(S(12), Weight::Semibold), D2D1::RectF(b.left + S(210), ey + S(16), b.left + S(270), ey + S(36)), p.sub, true);
            DrawField(dc, D2D1::RectF(b.left + S(270), ey + S(12), b.right - S(36), ey + S(40)), fLabel, T(L"Wecker", L"Alarm"), 13);
            DrawText(dc, T(L"Wiederholen", L"Repeat"), Font(S(12), Weight::Semibold), D2D1::RectF(b.left + S(36), ey + S(62), b.left + S(130), ey + S(82)), p.sub, true);
            float dx = b.left + S(130);
            for (int i = 0; i < 7; ++i) {
                dayRc[i] = D2D1::RectF(dx, ey + S(56), dx + S(40), ey + S(84));
                bool onDay = (a->days >> i) & 1;
                dc->FillRoundedRectangle(D2D1::RoundedRect(dayRc[i], S(14), S(14)), Brush(dc, onDay ? Accent() : (hot(dayRc[i]) ? p.hover : p.field)));
                DrawText(dc, T(kDayShort[i][0], kDayShort[i][1]), Font(S(11.5f), Weight::Medium, true), dayRc[i], onDay ? Rgba(1, 1, 1, 1) : p.text, true);
                dx += S(44);
            }
            float dw = std::max(S(114), MeasureText(T(L"Wecker löschen", L"Delete Alarm"), Font(S(13))).width + S(32));   // long in Russian
            delBtn = D2D1::RectF(b.right - S(36) - dw, ey + S(92), b.right - S(36), ey + S(118));
            DrawPushButton(dc, delBtn, T(L"Wecker löschen", L"Delete Alarm"), false, hot(delBtn));
            // the sound: a pill with a menu, like the units in the Calculator
            DrawText(dc, T(L"Ton", L"Sound"), Font(S(12), Weight::Semibold), D2D1::RectF(b.left + S(36), ey + S(98), b.left + S(130), ey + S(118)), p.sub, true);
            std::wstring st = TF(L"Alarm %s", L"Alarm %s", std::to_wstring(a->sound)) + L"  \u2304";
            float sw = MeasureText(st, Font(S(12), Weight::Medium)).width + S(18);
            soundRc = D2D1::RectF(b.left + S(130), ey + S(93), b.left + S(130) + sw, ey + S(117));
            dc->FillRoundedRectangle(D2D1::RoundedRect(soundRc, S(12), S(12)), Brush(dc, hot(soundRc) ? p.hover : p.field));
            DrawText(dc, st, Font(S(12), Weight::Medium), D2D1::RectF(soundRc.left + S(9), soundRc.top, soundRc.right, soundRc.bottom), p.text, true);
        }
    }

    // a round button like the stopwatch buttons on the Mac
    void RoundButton(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& t, D2D1_COLOR_F bg, D2D1_COLOR_F fg, bool enabled) {
        float rad = (r.right - r.left) / 2;
        D2D1_POINT_2F c = D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        D2D1_COLOR_F b2 = bg;
        if (!enabled) b2.a *= 0.45f;
        else if (hot(r)) b2.a = std::min(1.0f, b2.a * 1.25f);
        dc->FillEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, b2));
        D2D1_COLOR_F f2 = fg;
        if (!enabled) f2.a *= 0.5f;
        DrawText(dc, t, Font(S(13), Weight::Medium, true), D2D1::RectF(r.left, c.y - S(10), r.right, c.y + S(10)), f2, true);
    }

    void drawStopwatch(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        double now = NowSeconds();
        double t = g_swAcc + (g_swRun ? now - g_swStart : 0);
        DrawText(dc, StopText(t), Font(S(64), Weight::Regular, true), D2D1::RectF(b.left, b.top + S(20), b.right, b.top + S(104)), p.text);
        float cy = b.top + S(150), r = S(36);
        float cx = (b.left + b.right) / 2;
        leftBtn = D2D1::RectF(cx - S(150) - r, cy - r, cx - S(150) + r, cy + r);
        rightBtn = D2D1::RectF(cx + S(150) - r, cy - r, cx + S(150) + r, cy + r);
        bool idle = !g_swRun && t == 0;
        RoundButton(dc, leftBtn, g_swRun || idle ? T(L"Runde", L"Lap") : T(L"Zurücksetzen", L"Reset"), Rgba(p.text.r, p.text.g, p.text.b, 0.12f), p.text, !idle);
        RoundButton(dc, rightBtn, g_swRun ? T(L"Stopp", L"Stop") : T(L"Start", L"Start"), g_swRun ? Rgba(1.0f, 0.23f, 0.19f, 0.22f) : Rgba(0.2f, 0.78f, 0.35f, 0.22f),
                    g_swRun ? Hex(0xFF453A) : Hex(0x30D158), true);
        // laps, newest first, with the running one on top
        float y = cy + r + S(20);
        int n = (int)g_laps.size();
        double sum = 0;
        for (double l : g_laps) sum += l;
        std::vector<std::pair<std::wstring, double>> rows;
        if (g_swRun || n > 0) rows.push_back({TF(L"Runde %s", L"Lap %s", std::to_wstring(n + 1)), t - sum});
        for (int i = n - 1; i >= 0; --i) rows.push_back({TF(L"Runde %s", L"Lap %s", std::to_wstring(i + 1)), g_laps[i]});
        double best = 1e18, worst = -1;
        for (double l : g_laps) { best = std::min(best, l); worst = std::max(worst, l); }
        for (size_t k = 0; k < rows.size() && y + S(30) < b.bottom; ++k) {
            bool done = k > 0;
            D2D1_COLOR_F c = p.text;
            if (done && n >= 2 && rows[k].second == best) c = Hex(0x30D158);
            if (done && n >= 2 && rows[k].second == worst) c = Hex(0xFF453A);
            dc->FillRectangle(D2D1::RectF(b.left + S(40), y, b.right - S(40), y + S(1)), Brush(dc, p.sep));
            DrawText(dc, rows[k].first, Font(S(13)), D2D1::RectF(b.left + S(44), y + S(6), b.left + S(240), y + S(28)), c, true);
            DrawTextRight(dc, StopText(rows[k].second), Font(S(13)), D2D1::RectF(b.left + S(240), y + S(6), b.right - S(44), y + S(28)), c, true);
            y += S(32);
        }
    }

    void drawTimer(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        presetHits.clear();
        float cx = (b.left + b.right) / 2;
        bool active = g_tRun || g_tLeft > 0;
        if (!active) {
            DrawText(dc, T(L"Timer stellen", L"Set a timer"), Font(S(15), Weight::Semibold, true), D2D1::RectF(b.left, b.top + S(24), b.right, b.top + S(46)), p.text);
            static const int mins[] = {1, 3, 5, 10, 15, 30, 45, 60};
            float bw = S(96), gap = S(12);
            float x0 = cx - (4 * bw + 3 * gap) / 2;
            for (int i = 0; i < 8; ++i) {
                D2D1_RECT_F r = D2D1::RectF(x0 + (i % 4) * (bw + gap), b.top + S(70) + (i / 4) * S(56), x0 + (i % 4) * (bw + gap) + bw, b.top + S(70) + (i / 4) * S(56) + S(44));
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(10), S(10)), Brush(dc, hot(r) ? p.hover : p.card));
                std::wstring t = mins[i] == 60 ? std::wstring(L"1 ") + T(L"Std.", L"h") : std::to_wstring(mins[i]) + L" " + T(L"Min.", L"min");
                DrawText(dc, t, Font(S(15), Weight::Medium, true), D2D1::RectF(r.left, r.top + S(11), r.right, r.bottom - S(9)), p.text, true);
                presetHits.push_back({r, mins[i] * 60});
            }
            float fy = b.top + S(200);
            DrawText(dc, T(L"Eigene Dauer (Minuten)", L"Own duration (minutes)"), Font(S(12), Weight::Semibold), D2D1::RectF(x0, fy + S(6), x0 + S(200), fy + S(26)), p.sub, true);
            DrawField(dc, D2D1::RectF(x0 + S(200), fy, x0 + S(280), fy + S(30)), fMinutes, L"25", 14);
            rightBtn = D2D1::RectF(x0 + S(292), fy, x0 + S(400), fy + S(30));
            DrawPushButton(dc, rightBtn, T(L"Start", L"Start"), true, hot(rightBtn));
            leftBtn = {};
            return;
        }
        double left = g_tRun ? g_tEnd - NowSeconds() : g_tLeft;
        float rad = S(110);
        D2D1_POINT_2F c = D2D1::Point2F(cx, b.top + S(140));
        dc->DrawEllipse(D2D1::Ellipse(c, rad, rad), Brush(dc, Rgba(p.text.r, p.text.g, p.text.b, 0.1f)), S(8));
        float frac = (float)std::clamp(left / std::max(1.0, g_tTotal), 0.0, 1.0);
        if (frac > 0.001f) {
            ComPtr<ID2D1PathGeometry> pg;
            ComPtr<ID2D1GeometrySink> sk;
            if (SUCCEEDED(gfx.d2d->CreatePathGeometry(&pg)) && SUCCEEDED(pg->Open(&sk))) {
                float a1 = frac * 2 * 3.14159265f;
                sk->BeginFigure(D2D1::Point2F(c.x, c.y - rad), D2D1_FIGURE_BEGIN_HOLLOW);
                sk->AddArc(D2D1::ArcSegment(D2D1::Point2F(c.x + sinf(a1) * rad, c.y - cosf(a1) * rad), D2D1::SizeF(rad, rad), 0,
                                            D2D1_SWEEP_DIRECTION_CLOCKWISE, frac > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                sk->EndFigure(D2D1_FIGURE_END_OPEN);
                sk->Close();
                dc->DrawGeometry(pg.Get(), Brush(dc, Hex(0xFF9F0A)), S(8));
            }
        }
        DrawText(dc, TimerText(left), Font(S(46), Weight::Regular, true), D2D1::RectF(c.x - rad, c.y - S(30), c.x + rad, c.y + S(30)), p.text);
        float cy = b.top + S(310), r = S(34);
        leftBtn = D2D1::RectF(cx - S(150) - r, cy - r, cx - S(150) + r, cy + r);
        rightBtn = D2D1::RectF(cx + S(150) - r, cy - r, cx + S(150) + r, cy + r);
        RoundButton(dc, leftBtn, T(L"Abbrechen", L"Cancel"), Rgba(p.text.r, p.text.g, p.text.b, 0.12f), p.text, true);
        RoundButton(dc, rightBtn, g_tRun ? T(L"Pause", L"Pause") : T(L"Fortsetzen", L"Resume"), Rgba(1.0f, 0.62f, 0.04f, 0.22f), Hex(0xFF9F0A), true);
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        leftBtn = rightBtn = {};
        if (tab == 0) drawWorld(dc, b);
        else if (tab == 1) drawAlarms(dc, b);
        else if (tab == 2) drawStopwatch(dc, b);
        else drawTimer(dc, b);
    }

    void wheel(float delta) override {
        if (tab == 1) { alarmScroll -= delta * 40; invalidate(); }
    }

    void setTab(int t) {
        commit();
        focus(nullptr);
        sel.clear();
        tab = std::clamp(t, 0, 3);
        SetSettingI(L"clockTab", tab);
        invalidate();
    }

    void addCityMenu(float px, float py) {
        std::vector<MenuItem> items;
        auto list = cities();
        for (int c = 0; c < wk::WorldClockCityCount(); ++c) {
            MenuItem m;
            m.text = wk::WorldClockCityName(c);
            m.checked = std::find(list.begin(), list.end(), c) != list.end();
            m.action = [this, c] {
                auto v = cities();
                auto it = std::find(v.begin(), v.end(), c);
                if (it != v.end()) v.erase(it);
                else if (v.size() < 6) v.push_back(c);
                setCities(v);
                invalidate();
            };
            items.push_back(m);
        }
        popup(items, px, py);
    }

    void addAlarm() {
        Load();
        Alarm a;
        a.id = store::NewId();
        SYSTEMTIME st;
        GetLocalTime(&st);
        a.h = (st.wHour + 1) % 24;
        a.m = 0;
        g_alarms.push_back(a);
        std::sort(g_alarms.begin(), g_alarms.end(), [](const Alarm& x, const Alarm& y) { return x.h * 60 + x.m < y.h * 60 + y.m; });
        Save();
        selectAlarm(a.id);
        focus(&fTime);
    }

    void down(float px, float py, int button) override {
        int t = SegmentAt(tabSeg, 4, px, py);
        if (t >= 0) { setTab(t); return; }
        if (PtIn(addBtn, px, py)) {
            if (tab == 0) addCityMenu(addBtn.left - S(120), addBtn.bottom + S(4));
            else addAlarm();
            return;
        }
        if (tab == 0) {
            for (auto& [r, c] : cityHits)
                if (PtIn(r, px, py) && button == 1) {
                    MenuItem rm;
                    rm.text = T(L"Entfernen", L"Remove");
                    int city = c;
                    rm.action = [this, city] { auto v = cities(); v.erase(std::remove(v.begin(), v.end(), city), v.end()); setCities(v); invalidate(); };
                    popup({rm}, px, py);
                    return;
                }
            return;
        }
        if (tab == 1) {
            bool inList = py < listBottom_;
            for (auto& [r, i] : switchHits)
                if (inList && PtIn(r, px, py) && i < (int)g_alarms.size()) { g_alarms[i].on = !g_alarms[i].on; Save(); invalidate(); return; }
            for (auto& [r, i] : alarmHits)
                if (inList && PtIn(r, px, py) && i < (int)g_alarms.size()) { selectAlarm(g_alarms[i].id); return; }
            if (Alarm* a = cur()) {
                for (int d = 0; d < 7; ++d)
                    if (PtIn(dayRc[d], px, py)) { a->days ^= 1 << d; Save(); invalidate(); return; }
                if (PtIn(soundRc, px, py)) {   // the ten Windows alarm sounds; picking one plays it
                    std::vector<MenuItem> items;
                    std::wstring id = a->id;
                    for (int k = 1; k <= 10; ++k) {
                        MenuItem m;
                        m.text = TF(L"Alarm %s", L"Alarm %s", std::to_wstring(k));
                        m.checked = a->sound == k;
                        m.action = [this, id, k] {
                            for (auto& x : g_alarms) if (x.id == id) x.sound = k;
                            Save();
                            if (!g.headless) PlaySoundW(SoundFile(k).c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
                            invalidate();
                        };
                        items.push_back(m);
                    }
                    popup(items, soundRc.left, soundRc.bottom + S(4));
                    return;
                }
                if (PtIn(delBtn, px, py)) {
                    std::wstring gone = sel;
                    sel.clear();
                    g_alarms.erase(std::remove_if(g_alarms.begin(), g_alarms.end(), [&](const Alarm& x) { return x.id == gone; }), g_alarms.end());
                    Save();
                    focus(nullptr);
                    invalidate();
                    return;
                }
                if (fTime.box.right > fTime.box.left && PtIn(fTime.box, px, py)) { focus(&fTime); return; }
                if (fLabel.box.right > fLabel.box.left && PtIn(fLabel.box, px, py)) { focus(&fLabel); return; }
                if (py >= listBottom_) { commit(); focus(nullptr); return; }   // inside the editor card
            }
            deselect();   // a click on the empty list closes the editor
            return;
        }
        if (tab == 2) {
            double now = NowSeconds();
            (void)now;
            if (PtIn(rightBtn, px, py)) { StopwatchToggle(); invalidate(); }
            else if (PtIn(leftBtn, px, py)) {
                if (g_swRun) StopwatchLap();
                else StopwatchReset();
                invalidate();
            }
            return;
        }
        // timer
        for (auto& [r, secs] : presetHits)
            if (PtIn(r, px, py)) { focus(nullptr); StartTimer(secs); invalidate(); return; }
        if (!g_tRun && g_tLeft <= 0) {
            if (fMinutes.box.right > fMinutes.box.left && PtIn(fMinutes.box, px, py)) { focus(&fMinutes); return; }
            if (PtIn(rightBtn, px, py)) startOwn();
            return;
        }
        if (PtIn(leftBtn, px, py)) { CancelTimer(); invalidate(); return; }
        if (PtIn(rightBtn, px, py)) { PauseTimer(g_tRun); invalidate(); }
    }

    void startOwn() {
        double m = _wtof(fMinutes.text.c_str());
        if (m > 0 && m <= 24 * 60) { StartTimer(m * 60); focus(nullptr); invalidate(); }
    }

    bool keyDown(UINT vk) override {
        if (focused == &fMinutes && vk == VK_RETURN) { if (!g_tRun && g_tLeft <= 0) startOwn(); return true; }
        if (vk == VK_ESCAPE && tab == 1 && !sel.empty()) { deselect(); return true; }
        if ((focused == &fTime || focused == &fLabel) && vk == VK_RETURN) { commit(); focus(nullptr); invalidate(); return true; }
        if (!focused && tab == 2 && vk == VK_SPACE) {   // space starts and stops, as on the Mac
            StopwatchToggle();
            invalidate();
            return true;
        }
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (ctrl && vk >= '1' && vk <= '4') { setTab(vk - '1'); return true; }
        if (ctrl && vk == 'N' && tab == 1) { addAlarm(); return true; }   // as Cmd+N in the Clock app on the Mac
        if (!focused && tab == 1 && vk == VK_DELETE && cur()) {
            std::wstring gone = sel;
            sel.clear();
            g_alarms.erase(std::remove_if(g_alarms.begin(), g_alarms.end(), [&](const Alarm& x) { return x.id == gone; }), g_alarms.end());
            Save();
            invalidate();
            return true;
        }
        return false;
    }
};


// headless: what Windows answers for a point (HTCLIENT 1, HTCAPTION 2) and a click there, as a user does
static int HitAndClick(AppWindow* w, const D2D1_RECT_F& r, bool click) {
    float px = (r.left + r.right) / 2, py = (r.top + r.bottom) / 2;
    POINT sp = {w->x + (LONG)px, w->y + (LONG)py};
    bool handled = false;
    LRESULT ht = w->onOtherMessage(WM_NCHITTEST, 0, MAKELPARAM(sp.x, sp.y), handled);
    if (click && ht == HTCLIENT) { w->onMouseDown(px, py, 0); w->onMouseUp(px, py, 0); }
    return (int)ht;
}

static ClockApp* g_app = nullptr;

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new ClockApp();
    g_app->openApp();
    if (arg == L"world") g_app->setTab(0);
    else if (arg == L"alarm") g_app->setTab(1);
    else if (arg == L"stopwatch") g_app->setTab(2);
    else if (arg == L"timer") g_app->setTab(3);
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

// local wall-clock minutes since 1601 (and back): the alarm check walks these
static int64_t g_lastMinute = 0;
static int64_t MinuteIndex(const SYSTEMTIME& st) {
    SYSTEMTIME s = st;
    s.wSecond = s.wMilliseconds = 0;
    FILETIME ft{};
    SystemTimeToFileTime(&s, &ft);
    return (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 600000000ULL);
}
static SYSTEMTIME FromMinuteIndex(int64_t idx) {
    uint64_t v = (uint64_t)idx * 600000000ULL;
    FILETIME ft{(DWORD)(v & 0xFFFFFFFF), (DWORD)(v >> 32)};
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);   // also fills wDayOfWeek
    return st;
}

void Tick() {
    // the timer in the island: its pause and stop buttons count, and a timer started there by the
    // assistant shows here too ("adopted": the island rings that one, the app rings its own quiet one).
    // The island's state is read even while its settings are off, so switching them never loses a timer.
    {
        bool paused = false, quiet = false;
        double end = 0, left = 0;
        int total = 0;
        bool on = IslandTimerNow(paused, end, left, total, quiet);
        double now = NowSeconds();
        if (on && g_tIsland && !quiet && !g_tAdopted) { g_tAdopted = true; g_tTotal = total; }   // the assistant replaced ours
        if (on && !g_tIsland && !g_tRun && g_tLeft <= 0) { g_tIsland = true; g_tAdopted = !quiet; g_tTotal = total; }   // also when the island cannot ring it
        if (g_tIsland) {
            if (on) {
                if (paused) { g_tRun = false; g_tLeft = left; }
                else { g_tRun = true; g_tEnd = end; }
            } else if (g_tAdopted) {   // over or stopped in the island; the island rang it if it was over and shown
                if (!IslandTimerOn() && g_tRun && now >= g_tEnd - 0.3) Ring(T(L"Timer abgelaufen", L"Timer done"), TimerText(g_tTotal));
                g_tRun = false;
                g_tLeft = 0;
                g_tIsland = g_tAdopted = false;
            } else if (!g_tRun || g_tEnd - now > 0.0) {   // stopped in the island (running or paused); it ends timers only after their end
                g_tRun = false;
                g_tLeft = 0;
                g_tIsland = false;
            }   // else: ours and over, rung below
            if (g_app && g_app->isOpen()) g_app->invalidate();
        }
    }
    // the stopwatch in the island: its pause counts; its stop button ends the display and pauses here
    if (g_swIsland) {
        if (!IslandStopwatchActive()) {
            g_swAcc = StopwatchElapsed();
            g_swRun = false;
            g_swIsland = false;
        } else {
            double elapsed = IslandStopwatchSeconds();
            g_swRun = !IslandStopwatchPaused();
            g_swAcc = elapsed;
            g_swStart = NowSeconds();
        }
        if (g_app && g_app->isOpen()) g_app->invalidate();
    }
    if (g_tRun && NowSeconds() >= g_tEnd) {
        // an adopted timer is rung by the island itself, unless the island was switched off meanwhile
        bool ring = !g_tAdopted || !IslandTimerOn();
        if (g_tIsland && ring) IslandStopTimer();
        g_tIsland = g_tAdopted = false;
        g_tRun = false;
        g_tLeft = 0;
        if (ring) Ring(T(L"Timer abgelaufen", L"Timer done"), TimerText(g_tTotal));
        if (g_app && g_app->isOpen()) g_app->invalidate();
    }
    // snoozed alarms
    if (!g_snoozes.empty()) {
        double now = NowSeconds();
        std::vector<Snooze> due;
        for (auto it = g_snoozes.begin(); it != g_snoozes.end();) {
            if (it->at <= now) { due.push_back(*it); it = g_snoozes.erase(it); }
            else ++it;
        }
        SYSTEMTIME st;
        GetLocalTime(&st);
        for (auto& d : due)
            if (std::any_of(g_alarms.begin(), g_alarms.end(), [&](const Alarm& a) { return a.id == d.alarmId; }))   // not deleted meanwhile
                Ring(d.title, Two(st.wHour) + L":" + Two(st.wMinute), d.sound, d.alarmId);
    }
    // alarms: every local minute since the last tick is checked once. A repeated hour (the clock
    // going back for winter time) rings nothing twice; minutes skipped (summer time, a PC that
    // slept) are caught up for at most 15 minutes, so a stale alarm does not ring hours late.
    SYSTEMTIME st;
    GetLocalTime(&st);
    int64_t now = MinuteIndex(st);
    if (g_lastMinute == 0 || now < g_lastMinute - 120) g_lastMinute = now - 1;   // start, or the clock was set back
    if (now <= g_lastMinute) return;
    int64_t from = std::max(g_lastMinute + 1, now - 14);
    g_lastMinute = now;
    Load();
    if (g_alarms.empty()) return;
    bool changed = false;
    struct RingItem { std::wstring label, time; int sound; std::wstring id; };
    std::vector<RingItem> ring;
    for (auto& a : g_alarms) {
        if (!a.on) continue;
        for (int64_t idx = from; idx <= now; ++idx) {
            SYSTEMTIME m = FromMinuteIndex(idx);
            if (a.h != m.wHour || a.m != m.wMinute) continue;
            int dayBit = 1 << ((m.wDayOfWeek + 6) % 7);   // Monday = bit 0
            if (a.days != 0 && !(a.days & dayBit)) continue;
            ring.push_back({a.label.empty() ? std::wstring(T(L"Wecker", L"Alarm")) : a.label, Two(a.h) + L":" + Two(a.m), a.sound, a.id});
            if (a.days == 0) { a.on = false; changed = true; }   // a one-time alarm turns itself off
            break;
        }
    }
    if (changed) Save();
    for (auto& r : ring) Ring(r.label, r.time, r.sound, r.id);
    if (!ring.empty() && g_app && g_app->isOpen()) g_app->invalidate();
}

// headless: "tab <n>", "alarm <hh:mm> [days] [label]", "selectalarm <n>", "lap", "startstop", "timer <seconds>",
// "ringcheck" (Tick now), "cities <list>"
void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new ClockApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    g_app->openApp();
    if (op == L"tab") g_app->setTab(_wtoi(rest.c_str()));
    else if (op == L"alarm") {
        std::wistringstream a(rest);
        std::wstring tm, label;
        int days = 0;
        a >> tm >> days;
        std::getline(a, label);
        if (!label.empty() && label[0] == L' ') label.erase(0, 1);
        Load();
        Alarm al;
        al.id = store::NewId();
        swscanf_s(tm.c_str(), L"%d:%d", &al.h, &al.m);
        al.days = days & 0x7F;
        al.label = label;
        g_alarms.push_back(al);
        std::sort(g_alarms.begin(), g_alarms.end(), [](const Alarm& x, const Alarm& y) { return x.h * 60 + x.m < y.h * 60 + y.m; });
        Save();
    } else if (op == L"selectalarm") {
        int n = _wtoi(rest.c_str());
        Load();
        if (n >= 0 && n < (int)g_alarms.size()) g_app->selectAlarm(g_alarms[n].id);
    } else if (op == L"startstop") StopwatchToggle();
    else if (op == L"lap") StopwatchLap(); else if (op == L"timer") StartTimer(_wtof(rest.c_str()));
    else if (op == L"clicktest") {   // the tab control and + through the real hit test, then clicks
        int ht[5];
        for (int i = 0; i < 4; ++i) {
            D2D1_RECT_F seg = g_app->tabSeg;
            float w4 = (seg.right - seg.left) / 4;
            D2D1_RECT_F one = D2D1::RectF(seg.left + i * w4, seg.top, seg.left + (i + 1) * w4, seg.bottom);
            ht[i] = HitAndClick(g_app, one, true);
            if (g_app->tab != i) Log(L"clock clicktest: tab %d click left tab=%d", i, g_app->tab);
        }
        g_app->setTab(1);
        size_t before = (Load(), g_alarms.size());
        ht[4] = HitAndClick(g_app, g_app->addBtn, true);
        Log(L"clock clicktest: hit %d %d %d %d add %d, tab now %d, alarms %d -> %d", ht[0], ht[1], ht[2], ht[3], ht[4], g_app->tab, (int)before, (int)g_alarms.size());
    }
    else if (op == L"sound") {   // the selected alarm's sound, as the menu sets it
        int k = std::clamp(_wtoi(rest.c_str()), 1, 10);
        for (auto& x : g_alarms) if (x.id == g_app->sel) x.sound = k;
        Save();
    }
    else if (op == L"snoozetest") {   // as a click on the last alarm notification: snooze, then ring now
        Load();
        if (!g_alarms.empty()) g_snoozes.push_back({NowSeconds() - 1, L"Snooze test", 3, g_alarms[0].id});
        g_snoozes.push_back({NowSeconds() - 1, L"Snooze of a deleted alarm", 3, L"gone"});
        Tick();
    }
    else if (op == L"ringcheck") { g_lastMinute = 0; Tick(); }   // as at start: this minute is checked again
    else if (op == L"durtest") {   // the duration parser against a fixed table
        struct C { const wchar_t* in; double want; };   // want < 0: must be refused
        static const C cases[] = {{L"10", 600}, {L"10 min", 600}, {L"10min", 600}, {L"90 s", 90}, {L"90 Sekunden", 90}, {L"1,5 h", 5400},
                                  {L"1.5 Std.", 5400}, {L"1:30", 90}, {L"1:00:00", 3600}, {L" 5 Minuten ", 300}, {L"2 hours", 7200},
                                  {L"0", -1}, {L"", -1}, {L"abc", -1}, {L"5 km", -1}, {L"1:75", -1}, {L"25 h", -1}, {L"1..5", -1}, {L"1:30x", -1}};
        int bad = 0;
        for (auto& c : cases) {
            double got = 0;
            bool ok = ParseDuration(c.in, got);
            if (c.want < 0 ? ok : (!ok || got != c.want)) { ++bad; Log(L"clock durtest: \"%s\" gave %d/%.0f", c.in, ok ? 1 : 0, got); }
        }
        int h, m;
        const wchar_t* times[] = {L"7:30", L"07.05", L"7", L"24:00", L"7:60", L"7:3x"};
        bool want[] = {true, true, true, false, false, false};
        size_t before = (Load(), g_alarms.size());
        for (int i = 0; i < 6; ++i)
            if (AddAlarm(times[i], L"durtest", h, m) != want[i]) { ++bad; Log(L"clock durtest: alarm \"%s\" wrong", times[i]); }
        g_alarms.erase(std::remove_if(g_alarms.begin(), g_alarms.end(), [](const Alarm& a) { return a.label == L"durtest"; }), g_alarms.end());
        Save();
        Log(L"clock durtest: %d of %d failed (alarms back to %d)", bad, (int)(std::size(cases) + 6), (int)g_alarms.size());
        (void)before;
    }
    else if (op == L"cities") SetSettingS(L"clockCities", rest);
    else if (op == L"close") { g_app->closeApp(); return; }
    g_app->invalidate();
}

} // namespace q::clock
