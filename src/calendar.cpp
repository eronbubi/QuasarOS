// QuasarOS - Calendar: own calendars and events, subscriptions to Outlook, Google or iCloud
// calendars by their ICS link (read only, refreshed every 30 minutes), repeating events, month,
// week and day view, alerts in the Dynamic Island. Stored in calendar.txt and cal-<id>.ics.
#include "appwin.h"
#include "qapps.h"
#include "calendar.h"
#include "island.h"
#include "net.h"
#include <sstream>
#include <fstream>
#include <set>
#include <thread>

namespace q::calendar {

// ---- local date helpers ------------------------------------------------------------------------

static int DaysIn(int y, int m) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return d[(m - 1 + 12) % 12];
}
// local wall clock -> UTC seconds; days and months may overflow (they are normalised)
static double Mk(int y, int m, int d, int hh = 0, int mi = 0, int ss = 0) {
    while (m > 12) { m -= 12; ++y; }
    while (m < 1) { m += 12; --y; }
    SYSTEMTIME st{};
    st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = 1;
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
    u.QuadPart += (ULONGLONG)((long long)(d - 1) * 86400LL + hh * 3600LL + mi * 60LL + ss) * 10000000ULL;
    ft.dwLowDateTime = u.LowPart; ft.dwHighDateTime = u.HighPart;
    FileTimeToSystemTime(&ft, &st);
    return store::FromLocal(st);
}
static SYSTEMTIME Lt(double t) { return store::ToLocal(t); }
static double DayStart(double t) { SYSTEMTIME s = Lt(t); return Mk(s.wYear, s.wMonth, s.wDay); }
static double AddDays(double t, int n) { SYSTEMTIME s = Lt(t); return Mk(s.wYear, s.wMonth, s.wDay + n, s.wHour, s.wMinute, s.wSecond); }
static int Dow(double t) { return Lt(t).wDayOfWeek; }   // 0 = Sunday
static int WeekStartDow() { return g.lang == Lang::en ? 0 : 1; }
static double WeekStart(double t) { double d = DayStart(t); int off = (Dow(d) - WeekStartDow() + 7) % 7; return AddDays(d, -off); }
static double MonthStart(double t) { SYSTEMTIME s = Lt(t); return Mk(s.wYear, s.wMonth, 1); }
static bool SameDay(double a, double b) { return store::DayKey(a) == store::DayKey(b); }

static std::wstring MonthYear(double t) {
    SYSTEMTIME s = Lt(t);
    wchar_t buf[64] = L"";
    GetDateFormatEx(LocaleName(), DATE_YEARMONTH, &s, nullptr, buf, 64, nullptr);
    return buf;
}
static std::wstring WeekdayShort(int dow) {
    SYSTEMTIME s{};
    double t = Mk(2026, 1, 4 + dow);   // 4 Jan 2026 is a Sunday
    s = Lt(t);
    wchar_t buf[32] = L"";
    GetDateFormatEx(LocaleName(), 0, &s, L"ddd", buf, 32, nullptr);
    return buf;
}
static std::wstring DateShort(double t) {
    SYSTEMTIME s = Lt(t);
    wchar_t buf[64] = L"";
    GetDateFormatEx(LocaleName(), DATE_SHORTDATE, &s, nullptr, buf, 64, nullptr);
    return buf;
}

// ---- data ----------------------------------------------------------------------------------------

struct Cal {
    std::wstring id, name, url, status;
    uint32_t color = 0x0A84FF;
    double modified = 0, deleted = 0, fetched = 0;
    bool visible = true, fetching = false;
};
struct Ev {
    std::wstring id, cal, title, location, notes, rrule;
    double start = 0, end = 0, modified = 0, deleted = 0;
    bool allDay = false;
    int alert = 10;
};
struct IcsEv {
    std::wstring uid, title, location, notes, rrule;
    double start = 0, end = 0, recurrenceId = 0;
    bool allDay = false;
    std::vector<double> exdates;
};

static std::vector<Cal> g_cals;
static std::vector<Ev> g_events;
static std::map<std::wstring, std::vector<IcsEv>> g_ics;
static bool g_loaded = false;
static const uint32_t kColors[] = {0xFF3B30, 0xFF9F0A, 0xFFCC00, 0x34C759, 0x0A84FF, 0x5E5CE6, 0xBF5AF2, 0xA2845E};
static class CalendarApp* g_app = nullptr;
static void RefreshApp();

static std::wstring FilePath() { return store::Path(L"calendar.txt"); }
static std::wstring IcsPath(const std::wstring& id) { return store::Path((L"cal-" + id + L".ics").c_str()); }

static std::vector<IcsEv> ParseIcs(const std::string& utf8);

static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    g_cals.clear();
    g_events.clear();
    g_ics.clear();
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() >= 9 && f[0] == L"C") {
            Cal c;
            c.id = f[1]; c.name = store::Unesc(f[2]); c.color = (uint32_t)wcstoul(f[3].c_str(), nullptr, 16); c.url = store::Unesc(f[4]);
            c.modified = _wtof(f[5].c_str()); c.deleted = _wtof(f[6].c_str()); c.visible = f[7] != L"0"; c.fetched = _wtof(f[8].c_str());
            g_cals.push_back(c);
        } else if (f.size() >= 13 && f[0] == L"E") {
            Ev e;
            e.id = f[1]; e.cal = f[2]; e.title = store::Unesc(f[3]); e.location = store::Unesc(f[4]); e.notes = store::Unesc(f[5]);
            e.start = _wtof(f[6].c_str()); e.end = _wtof(f[7].c_str()); e.allDay = f[8] == L"1"; e.alert = _wtoi(f[9].c_str());
            e.modified = _wtof(f[10].c_str()); e.deleted = _wtof(f[11].c_str()); e.rrule = f[12];
            g_events.push_back(e);
        }
    }
    bool has = false;
    for (auto& c : g_cals) has |= c.id == L"default";
    if (!has) g_cals.insert(g_cals.begin(), Cal{L"default", T(L"Privat", L"Home"), L"", L"", 0x0A84FF, 0, 0, 0, true});
    for (auto& c : g_cals) {
        if (c.url.empty() || c.deleted) continue;
        std::ifstream f(IcsPath(c.id), std::ios::binary);
        if (!f) continue;
        std::stringstream ss;
        ss << f.rdbuf();
        g_ics[c.id] = ParseIcs(ss.str());
    }
}

static void Save() {
    std::vector<std::wstring> lines;
    wchar_t buf[200];
    for (auto& c : g_cals) {
        swprintf_s(buf, L"%06X", c.color);
        std::wstring nums;
        swprintf_s(buf, L"%06X\t%s\t%.0f\t%.0f\t%d\t%.0f", c.color, store::Esc(c.url).c_str(), c.modified, c.deleted, c.visible ? 1 : 0, c.fetched);
        lines.push_back(L"C\t" + c.id + L"\t" + store::Esc(c.name) + L"\t" + buf);
    }
    for (auto& e : g_events) {
        swprintf_s(buf, L"%.0f\t%.0f\t%d\t%d\t%.0f\t%.0f", e.start, e.end, e.allDay ? 1 : 0, e.alert, e.modified, e.deleted);
        lines.push_back(L"E\t" + e.id + L"\t" + e.cal + L"\t" + store::Esc(e.title) + L"\t" + store::Esc(e.location) + L"\t" + store::Esc(e.notes) + L"\t" + buf + L"\t" + e.rrule);
    }
    store::WriteLines(FilePath(), lines);
    store::Touched(L"calendar");
}

void Reload() { g_loaded = false; Load(); RefreshApp(); }

bool ParseQuick(const std::wstring& text, std::wstring& title, double& start, double& end, bool& allDay, double now) {
    if (now <= 0) now = store::Now();
    std::vector<std::wstring> tok;
    {
        std::wistringstream ws(text);
        std::wstring t;
        while (ws >> t) tok.push_back(t);
    }
    enum K { kWord, kDay, kTime, kFiller, kAmPm };
    std::vector<K> kind(tok.size(), kWord);
    int dayOff = -1, weekday = -1, dd = 0, mm = 0, yy = 0, hh = -1, mi = 0;
    static const wchar_t* wdDe[] = {L"sonntag", L"montag", L"dienstag", L"mittwoch", L"donnerstag", L"freitag", L"samstag"};
    static const wchar_t* wdEn[] = {L"sunday", L"monday", L"tuesday", L"wednesday", L"thursday", L"friday", L"saturday"};
    const std::wstring uiToday = ToLower(T(L"Heute", L"Today")), uiTomorrow = ToLower(T(L"Morgen", L"Tomorrow"));   // the language can change
    auto num = [](const std::wstring& s) { return !s.empty() && s.size() <= 2 && std::all_of(s.begin(), s.end(), [](wchar_t c) { return iswdigit(c) != 0; }); };
    for (size_t i = 0; i < tok.size(); ++i) {
        std::wstring t = ToLower(tok[i]);
        while (!t.empty() && (t.back() == L',' || t.back() == L';')) t.pop_back();
        if (t.empty()) continue;
        if (dayOff < 0 && weekday < 0 && dd == 0) {
            // German and English, plus "today" and "tomorrow" in the UI language
            if (t == L"heute" || t == L"today" || t == uiToday) { dayOff = 0; kind[i] = kDay; continue; }
            if (t == L"morgen" || t == L"tomorrow" || t == uiTomorrow) { dayOff = 1; kind[i] = kDay; continue; }
            if (t == L"übermorgen") { dayOff = 2; kind[i] = kDay; continue; }
            bool found = false;
            for (int w = 0; w < 7 && !found; ++w)
                if (t == wdDe[w] || t == wdEn[w]) { weekday = w; kind[i] = kDay; found = true; }
            if (found) continue;
            int a = 0, b = 0, c = 0;
            wchar_t tail = 0;
            size_t yd = t.size() - t.rfind(L'.') - 1;   // digits of the year: 2 or 4 (not "3.12.1", a version)
            int nowYy = Lt(now).wYear % 100;           // "24.12.26" yes, "3.12.10" (a version) no
            if (swscanf_s(t.c_str(), L"%d.%d.%d%c", &a, &b, &c, &tail, 1) == 3 &&
                ((yd == 4 && c >= 2000 && c < 2100) || (yd == 2 && c >= nowYy - 1 && c <= nowYy + 5))) {
                dd = a; mm = b; yy = c < 100 ? 2000 + c : c;   // 24.12.26 or 24.12.2026
            }
            else if (t.size() >= 4 && t.back() == L'.' && swscanf_s(t.c_str(), L"%d.%d.%c", &a, &b, &tail, 1) == 2) { dd = a; mm = b; }
            else if (swscanf_s(t.c_str(), L"%d-%d-%d%c", &c, &b, &a, &tail, 1) == 3 && c >= 2000 && c < 2100) { dd = a; mm = b; yy = c; }
            if (dd) {
                if (mm < 1 || mm > 12 || dd < 1 || dd > 31) { dd = mm = yy = 0; }
                else { kind[i] = kDay; continue; }
            }
        }
        if (hh < 0) {
            int a = -1, b = 0;
            wchar_t tail = 0;
            std::wstring u = t;
            bool pm = false, am = false;
            auto ends = [&](const wchar_t* sfx) { size_t n = wcslen(sfx); return u.size() > n && u.compare(u.size() - n, n, sfx) == 0; };
            if (ends(L"pm")) { pm = true; u.resize(u.size() - 2); }
            else if (ends(L"am")) { am = true; u.resize(u.size() - 2); }
            else if (ends(L"uhr")) u.resize(u.size() - 3);
            bool isTime = false;
            // the word after a time: "Uhr"/"h" always belong to it; "am"/"pm" only for hours 1 to 12, and
            // "am" not when a day follows (German "am Freitag")
            auto suffixAt = [&](size_t j, int hour, bool& isPm, bool& isAm) {
                if (j >= tok.size()) return false;
                std::wstring nx = ToLower(tok[j]);
                while (!nx.empty() && (nx.back() == L',' || nx.back() == L';')) nx.pop_back();
                if (nx == L"uhr" || nx == L"h") return true;
                if (nx != L"am" && nx != L"pm") return false;
                if (hour < 1 || hour > 12) return false;
                if (nx == L"am" && j + 1 < tok.size()) {
                    std::wstring after = ToLower(tok[j + 1]);
                    while (!after.empty() && (after.back() == L',' || after.back() == L';')) after.pop_back();
                    // German "am Freitag": only German day words and dates ("9 am tomorrow" stays English)
                    bool dayWord = after == L"heute" || after == L"morgen" || after == L"übermorgen" ||
                                   (!after.empty() && iswdigit(after[0]) && after.find(L'.') != std::wstring::npos);
                    for (int w = 0; w < 7; ++w) dayWord = dayWord || after == wdDe[w];
                    if (dayWord) return false;
                }
                isPm = nx == L"pm";
                isAm = nx == L"am";
                return true;
            };
            bool colonForm = swscanf_s(u.c_str(), L"%d:%d%c", &a, &b, &tail, 1) == 2;
            // "10.30" is a time, "1.5" is not (too easily a date or a number)
            bool dotForm = !colonForm && swscanf_s(u.c_str(), L"%d.%d%c", &a, &b, &tail, 1) == 2 && u.size() - u.find(L'.') == 3;
            if ((colonForm || dotForm) && a >= 0 && a < 24 && b >= 0 && b < 60 && u.find_first_not_of(L"0123456789:.") == std::wstring::npos) {
                isTime = true;
                if (!pm && !am && u.size() == t.size() && suffixAt(i + 1, a, pm, am)) kind[i + 1] = kAmPm;   // "10:00 Uhr", "3:30 pm"
            }
            else if (num(u) && (pm || am || u.size() < t.size())) { a = _wtoi(u.c_str()); b = 0; isTime = a >= 0 && a < 24; }   // "3pm", "10uhr"
            else if (num(u) && i + 1 < tok.size() && _wtoi(u.c_str()) < 24 && suffixAt(i + 1, _wtoi(u.c_str()), pm, am)) {   // "10 Uhr", "3 pm"
                a = _wtoi(u.c_str()); b = 0; isTime = true;
                kind[i + 1] = kAmPm;
            }
            if (isTime) {
                if ((pm || am) && (a < 1 || a > 12)) {   // "13pm": not a time; a word taken as its suffix is a word again
                    isTime = false;
                    if (i + 1 < tok.size() && kind[i + 1] == kAmPm) kind[i + 1] = kWord;
                }
                else {
                    if (pm && a < 12) a += 12;
                    if (am && a == 12) a = 0;
                    hh = a; mi = b; kind[i] = kTime;
                    if (i + 1 < tok.size() && kind[i + 1] == kAmPm) ++i;
                    continue;
                }
            }
        }
    }
    if (dayOff < 0 && weekday < 0 && dd == 0 && hh < 0) return false;
    // filler words in front of a day or a time ("um 10 Uhr", "am Freitag", "at 3pm", "on Monday")
    for (size_t i = 0; i + 1 < tok.size(); ++i) {
        std::wstring t = ToLower(tok[i]);
        if ((t == L"um" || t == L"am" || t == L"at" || t == L"on") && kind[i] == kWord && (kind[i + 1] == kDay || kind[i + 1] == kTime)) kind[i] = kFiller;
    }
    title.clear();
    for (size_t i = 0; i < tok.size(); ++i)
        if (kind[i] == kWord) title += (title.empty() ? L"" : L" ") + tok[i];
    while (!title.empty() && (title.back() == L',' || title.back() == L' ')) title.pop_back();
    if (title.empty()) return false;
    // the day
    SYSTEMTIME n = Lt(now);
    double today = DayStart(now);
    double day;
    if (dd) {
        int y = yy ? yy : n.wYear;
        day = Mk(y, mm, dd);
        if (!yy && day < today) day = Mk(y + 1, mm, dd);
        if (Lt(day).wMonth != mm) return false;   // 31.02.
    } else if (weekday >= 0) {
        int d = (weekday - n.wDayOfWeek + 7) % 7;
        if (d == 0) d = 7;   // today's weekday means next week ("heute" is today)
        day = AddDays(today, d);
    } else if (dayOff >= 0) day = AddDays(today, dayOff);
    else day = (hh * 60 + mi > n.wHour * 60 + n.wMinute) ? today : AddDays(today, 1);   // only a time: the next one
    SYSTEMTIME ds = Lt(day);
    if (hh < 0) { allDay = true; start = day; end = AddDays(day, 1); }
    else { allDay = false; start = Mk(ds.wYear, ds.wMonth, ds.wDay, hh, mi); end = start + 3600; }
    return true;
}

std::wstring AddEvent(const std::wstring& title, double start, double end, bool allDay) {
    Load();
    Ev ev;
    ev.id = store::NewId();
    ev.cal = L"default";
    for (auto& c : g_cals) if (c.id == SettingS(L"calDefault", L"default") && c.url.empty() && !c.deleted) ev.cal = c.id;
    ev.title = title.substr(0, 200);
    ev.start = start;
    ev.end = end;
    ev.allDay = allDay;
    ev.alert = allDay ? -1 : 10;
    ev.modified = store::Now();
    g_events.push_back(ev);
    Save();
    RefreshApp();
    Log(L"calendar: event added from Spotlight");
    return ev.id;
}

std::wstring WhenText(double start, double end, bool allDay) {
    SYSTEMTIME s = Lt(start);
    wchar_t d[64] = L"";
    GetDateFormatEx(LocaleName(), 0, &s, g.lang == Lang::de ? L"ddd, d. MMMM" : L"ddd d MMMM", d, 64, nullptr);
    std::wstring day = d;
    double today = DayStart(store::Now());
    if (SameDay(start, today)) day = T(L"Heute", L"Today");
    else if (SameDay(start, AddDays(today, 1))) day = T(L"Morgen", L"Tomorrow");
    if (allDay) return end > start ? day + L", " + T(L"ganztägig", L"all day") : day;
    if (end <= start) return day + L", " + store::TimeText(start);
    return day + L", " + store::TimeText(start) + L"\u2013" + store::TimeText(end);
}

static Cal* FindCal(const std::wstring& id) { for (auto& c : g_cals) if (c.id == id) return &c; return nullptr; }
static Ev* FindEv(const std::wstring& id) { for (auto& e : g_events) if (e.id == id) return &e; return nullptr; }

// ---- ICS -------------------------------------------------------------------------------------------

static std::wstring IcsText(const std::string& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '\\' && i + 1 < v.size()) {
            char n = v[++i];
            o += (n == 'n' || n == 'N') ? '\n' : n;
        } else o += v[i];
    }
    return Utf8ToWide(o);
}

// "20261220T140000Z", "20261220T140000" (local) or "20261220" (all day)
static double IcsTime(const std::string& params, const std::string& v, bool& allDay) {
    allDay = v.size() == 8 || params.find("VALUE=DATE") != std::string::npos && v.find('T') == std::string::npos;
    if (v.size() < 8) return 0;
    int y = atoi(v.substr(0, 4).c_str()), m = atoi(v.substr(4, 2).c_str()), d = atoi(v.substr(6, 2).c_str());
    if (allDay) return Mk(y, m, d);
    int hh = v.size() >= 13 ? atoi(v.substr(9, 2).c_str()) : 0, mi = v.size() >= 13 ? atoi(v.substr(11, 2).c_str()) : 0, ss = v.size() >= 15 ? atoi(v.substr(13, 2).c_str()) : 0;
    bool utc = !v.empty() && v.back() == 'Z';
    if (!utc && (params.find("TZID=UTC") != std::string::npos || params.find("TZID=Etc/UTC") != std::string::npos || params.find("TZID=GMT") != std::string::npos)) utc = true;
    if (utc) {
        SYSTEMTIME st{};
        st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)d; st.wHour = (WORD)hh; st.wMinute = (WORD)mi; st.wSecond = (WORD)ss;
        FILETIME ft;
        SystemTimeToFileTime(&st, &ft);
        ULARGE_INTEGER u{ft.dwLowDateTime, ft.dwHighDateTime};
        return (double)(u.QuadPart - 116444736000000000ULL) / 1e7;
    }
    // with a TZID: taken as local time (most calendars are in the user's own time zone)
    return Mk(y, m, d, hh, mi, ss);
}

static double IcsDuration(const std::string& v) {
    // P1D, PT1H30M, P1W
    double s = 0, num = 0;
    bool t = false;
    for (char ch : v) {
        if (isdigit((unsigned char)ch)) { num = num * 10 + (ch - '0'); continue; }
        if (ch == 'T') t = true;
        else if (ch == 'W') s += num * 7 * 86400;
        else if (ch == 'D') s += num * 86400;
        else if (ch == 'H' && t) s += num * 3600;
        else if (ch == 'M' && t) s += num * 60;
        else if (ch == 'S' && t) s += num;
        num = 0;
    }
    return s;
}

static std::vector<IcsEv> ParseIcs(const std::string& raw) {
    std::vector<IcsEv> out;
    // unfold: a line starting with a space or tab continues the previous one
    std::vector<std::string> lines;
    size_t a = 0;
    while (a < raw.size()) {
        size_t b = raw.find('\n', a);
        std::string l = raw.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty() && (l[0] == ' ' || l[0] == '\t') && !lines.empty()) lines.back() += l.substr(1);
        else lines.push_back(l);
        if (b == std::string::npos) break;
        a = b + 1;
    }
    bool in = false;
    int depth = 0;
    IcsEv e;
    double durationS = -1;
    bool hasEnd = false;
    for (auto& l : lines) {
        if (l == "BEGIN:VEVENT") { in = true; depth = 0; e = IcsEv(); durationS = -1; hasEnd = false; continue; }
        if (!in) continue;
        if (l.rfind("BEGIN:", 0) == 0) { ++depth; continue; }   // VALARM inside an event
        if (l.rfind("END:", 0) == 0 && l != "END:VEVENT") { --depth; continue; }
        if (l == "END:VEVENT") {
            in = false;
            if (!hasEnd) e.end = durationS >= 0 ? e.start + durationS : (e.allDay ? AddDays(e.start, 1) : e.start + 3600);
            if (e.start > 0) out.push_back(e);
            continue;
        }
        if (depth > 0) continue;
        size_t colon = std::string::npos;
        bool q = false;
        for (size_t i = 0; i < l.size(); ++i) { if (l[i] == '"') q = !q; else if (l[i] == ':' && !q) { colon = i; break; } }
        if (colon == std::string::npos) continue;
        std::string head = l.substr(0, colon), val = l.substr(colon + 1);
        size_t semi = head.find(';');
        std::string name = head.substr(0, semi), params = semi == std::string::npos ? "" : head.substr(semi + 1);
        bool ad = false;
        if (name == "UID") e.uid = Utf8ToWide(val);
        else if (name == "SUMMARY") e.title = IcsText(val);
        else if (name == "LOCATION") e.location = IcsText(val);
        else if (name == "DESCRIPTION") e.notes = IcsText(val);
        else if (name == "DTSTART") { e.start = IcsTime(params, val, ad); e.allDay = ad; }
        else if (name == "DTEND") { e.end = IcsTime(params, val, ad); hasEnd = true; }
        else if (name == "DURATION") durationS = IcsDuration(val);
        else if (name == "RRULE") e.rrule = Utf8ToWide(val);
        else if (name == "RECURRENCE-ID") e.recurrenceId = IcsTime(params, val, ad);
        else if (name == "EXDATE") {
            size_t p0 = 0;
            while (p0 < val.size()) {
                size_t p1 = val.find(',', p0);
                e.exdates.push_back(IcsTime(params, val.substr(p0, p1 == std::string::npos ? std::string::npos : p1 - p0), ad));
                if (p1 == std::string::npos) break;
                p0 = p1 + 1;
            }
        }
    }
    return out;
}

// ---- repeating events ----------------------------------------------------------------------------

struct RRule {
    std::wstring freq;
    int interval = 1, count = 0;
    double until = 0;
    std::vector<std::pair<int, int>> byday;   // (ordinal, weekday 0=SU)
    std::vector<int> bymonthday, bymonth;
};

static RRule ParseRRule(const std::wstring& s) {
    RRule r;
    for (auto& part : store::Split(s, L';')) {
        size_t eq = part.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = part.substr(0, eq), v = part.substr(eq + 1);
        if (k == L"FREQ") r.freq = v;
        else if (k == L"INTERVAL") r.interval = std::max(1, _wtoi(v.c_str()));
        else if (k == L"COUNT") r.count = _wtoi(v.c_str());
        else if (k == L"UNTIL") { bool ad; r.until = IcsTime("", WideToUtf8(v), ad); if (ad) r.until = AddDays(r.until, 1) - 1; }
        else if (k == L"BYDAY") {
            static const wchar_t* names[] = {L"SU", L"MO", L"TU", L"WE", L"TH", L"FR", L"SA"};
            for (auto& d : store::Split(v, L',')) {
                if (d.size() < 2) continue;
                std::wstring nm = d.substr(d.size() - 2);
                int ord = d.size() > 2 ? _wtoi(d.substr(0, d.size() - 2).c_str()) : 0;
                for (int i = 0; i < 7; ++i) if (nm == names[i]) r.byday.push_back({ord, i});
            }
        } else if (k == L"BYMONTHDAY") { for (auto& d : store::Split(v, L',')) r.bymonthday.push_back(_wtoi(d.c_str())); }
        else if (k == L"BYMONTH") { for (auto& d : store::Split(v, L',')) r.bymonth.push_back(_wtoi(d.c_str())); }
    }
    return r;
}

// nth weekday (ord 1..5 or -1..-5) of a month; 0 if there is none
static int NthWeekday(int y, int m, int dow, int ord) {
    int dim = DaysIn(y, m);
    int first = Lt(Mk(y, m, 1)).wDayOfWeek;
    if (ord > 0) {
        int d = 1 + (dow - first + 7) % 7 + (ord - 1) * 7;
        return d <= dim ? d : 0;
    }
    int last = Lt(Mk(y, m, dim)).wDayOfWeek;
    int d = dim - (last - dow + 7) % 7 + (ord + 1) * 7;
    return d >= 1 ? d : 0;
}

// Calls f(start) for every occurrence that overlaps [from, to).
template <class F>
static void Expand(double start, double end, const std::wstring& rrule, const std::vector<double>& ex, double from, double to, F f) {
    double dur = end - start;
    if (rrule.empty()) { if (end > from && start < to) f(start); return; }
    RRule r = ParseRRule(rrule);
    SYSTEMTIME s0 = Lt(start);
    int n = 0, guard = 0;
    auto emit = [&](double t) -> bool {   // false: stop
        if (t < start) return true;
        if (r.until > 0 && t > r.until) return false;
        if (r.count > 0 && n >= r.count) return false;
        ++n;
        bool skip = false;
        for (double x : ex) if (std::fabs(x - t) < 60) skip = true;
        if (!skip && t + dur > from && t < to) f(t);
        return t < to;
    };
    auto atDay = [&](int y, int m, int d) { return Mk(y, m, d, s0.wHour, s0.wMinute, s0.wSecond); };
    if (r.freq == L"DAILY") {
        for (int k = 0; guard++ < 6000; k += r.interval) {
            double t = AddDays(start, k);
            if (!r.byday.empty()) { int dw = Dow(t); bool okd = false; for (auto& b : r.byday) okd |= b.second == dw; if (!okd) { if (t > to) break; continue; } }
            if (!emit(t)) break;
        }
    } else if (r.freq == L"WEEKLY") {
        std::vector<int> days;
        for (auto& b : r.byday) days.push_back(b.second);
        if (days.empty()) days.push_back(s0.wDayOfWeek);
        // weeks start on Monday (RFC 5545 default WKST)
        double wk = AddDays(DayStart(start), -((s0.wDayOfWeek + 6) % 7));
        for (int w = 0; guard++ < 3000; w += r.interval) {
            double ws = AddDays(wk, w * 7);
            bool cont = true;
            std::vector<double> ts;
            for (int dw : days) {
                int off = (dw + 6) % 7;
                SYSTEMTIME d = Lt(AddDays(ws, off));
                ts.push_back(atDay(d.wYear, d.wMonth, d.wDay));
            }
            std::sort(ts.begin(), ts.end());
            for (double t : ts) if (!(cont = emit(t))) break;
            if (!cont || ws > to) break;
        }
    } else if (r.freq == L"MONTHLY") {
        for (int k = 0; guard++ < 1200; k += r.interval) {
            int y = s0.wYear, m = s0.wMonth + k;
            while (m > 12) { m -= 12; ++y; }
            std::vector<int> days;
            if (!r.byday.empty()) { for (auto& b : r.byday) if (b.first != 0) { int d = NthWeekday(y, m, b.second, b.first); if (d) days.push_back(d); } }
            else if (!r.bymonthday.empty()) { for (int d : r.bymonthday) { int dd = d > 0 ? d : DaysIn(y, m) + d + 1; if (dd >= 1 && dd <= DaysIn(y, m)) days.push_back(dd); } }
            else if (s0.wDay <= DaysIn(y, m)) days.push_back(s0.wDay);
            std::sort(days.begin(), days.end());
            bool cont = true;
            for (int d : days) if (!(cont = emit(atDay(y, m, d)))) break;
            if (!cont || Mk(y, m, 1) > to) break;
        }
    } else if (r.freq == L"YEARLY") {
        for (int k = 0; guard++ < 200; k += r.interval) {
            int y = s0.wYear + k;
            std::vector<int> months = r.bymonth.empty() ? std::vector<int>{s0.wMonth} : r.bymonth;
            bool cont = true;
            for (int m : months) {
                std::vector<int> days;
                if (!r.byday.empty()) { for (auto& b : r.byday) if (b.first != 0) { int d = NthWeekday(y, m, b.second, b.first); if (d) days.push_back(d); } }
                else if (!r.bymonthday.empty()) days = r.bymonthday;
                else days.push_back(s0.wDay);
                for (int d : days) if (d >= 1 && d <= DaysIn(y, m)) if (!(cont = emit(atDay(y, m, d)))) break;
                if (!cont) break;
            }
            if (!cont || Mk(y, 1, 1) > to) break;
        }
    } else if (end > from && start < to) f(start);
}

std::vector<Occ> Between(double from, double to) {
    Load();
    std::vector<Occ> out;
    for (auto& e : g_events) {
        if (e.deleted) continue;
        Cal* c = FindCal(e.cal);
        if (c && (!c->visible || c->deleted)) continue;
        Expand(e.start, e.end, e.rrule, {}, from, to, [&](double t) {
            Occ o;
            o.eventId = e.id; o.key = e.id + L"@" + std::to_wstring((long long)t);
            o.title = e.title; o.location = e.location; o.notes = e.notes; o.allDay = e.allDay;
            o.start = t; o.end = t + (e.end - e.start); o.color = c ? c->color : 0x0A84FF; o.calName = c ? c->name : L"";
            o.alert = e.alert;
            out.push_back(o);
        });
    }
    for (auto& kv : g_ics) {
        Cal* c = FindCal(kv.first);
        if (!c || !c->visible || c->deleted) continue;
        std::map<std::wstring, std::vector<double>> moved;   // uid -> starts replaced by RECURRENCE-ID events
        for (auto& e : kv.second) if (e.recurrenceId > 0) moved[e.uid].push_back(e.recurrenceId);
        int alert = SettingI(L"calAlert", 10);
        for (auto& e : kv.second) {
            std::vector<double> ex = e.exdates;
            if (e.recurrenceId == 0) { auto it = moved.find(e.uid); if (it != moved.end()) ex.insert(ex.end(), it->second.begin(), it->second.end()); }
            Expand(e.start, e.end, e.recurrenceId > 0 ? L"" : e.rrule, ex, from, to, [&](double t) {
                Occ o;
                o.key = c->id + L":" + e.uid + L"@" + std::to_wstring((long long)t);
                o.title = e.title; o.location = e.location; o.notes = e.notes; o.allDay = e.allDay;
                o.start = t; o.end = t + (e.end - e.start); o.color = c->color; o.calName = c->name; o.readOnly = true;
                o.alert = e.allDay ? -1 : alert;
                out.push_back(o);
            });
        }
    }
    std::sort(out.begin(), out.end(), [](const Occ& a, const Occ& b) {
        if (a.start != b.start) return a.start < b.start;
        if (a.allDay != b.allDay) return a.allDay;
        return a.title < b.title;
    });
    return out;
}

std::vector<Occ> Upcoming(int max, double days) {
    double now = store::Now();
    auto all = Between(now, now + days * 86400);
    std::vector<Occ> out;
    for (auto& o : all) {
        if (o.allDay && o.end <= now) continue;
        out.push_back(o);
        if ((int)out.size() >= max) break;
    }
    return out;
}

std::vector<Occ> Search(const std::wstring& query, int max) {
    std::vector<Occ> out;
    std::wstring q = ToLower(query);
    if (q.empty()) return out;
    double now = store::Now();
    for (auto& o : Between(now - 30 * 86400, now + 365 * 86400)) {
        if (ToLower(o.title).find(q) == std::wstring::npos && ToLower(o.location).find(q) == std::wstring::npos) continue;
        bool dup = false;
        for (auto& x : out) dup |= x.title == o.title && x.eventId == o.eventId && !o.eventId.empty();
        if (dup) continue;
        if (o.end < now && (int)out.size() > 0) continue;
        out.push_back(o);
        if ((int)out.size() >= max) break;
    }
    return out;
}

// ---- subscriptions ---------------------------------------------------------------------------------

static void Fetch(const std::wstring& calId) {
    Cal* c = FindCal(calId);
    if (!c || c->url.empty() || c->fetching) return;
    c->fetching = true;
    std::wstring url = c->url;
    std::thread([calId, url] {
        net::Response r = net::Request(L"GET", url, "", L"Accept: text/calendar, */*\r\n", 16u * 1024 * 1024);
        bool ok = r.status == 200 && r.body.find("BEGIN:VCALENDAR") != std::string::npos;
        std::string body = ok ? r.body : "";
        std::wstring err = ok ? L"" : (r.status == 0 ? T(L"Keine Verbindung", L"No connection") : (r.status == 200 ? T(L"Kein Kalender unter diesem Link", L"No calendar at this link") : TF(L"Fehler %s", L"Error %s", std::to_wstring(r.status))));
        PostToMain([calId, body, ok, err] {
            Cal* c = FindCal(calId);
            if (!c) return;
            c->fetching = false;
            c->status = err;
            if (ok) {
                {
                    std::ofstream f(IcsPath(calId), std::ios::binary | std::ios::trunc);
                    f.write(body.data(), (std::streamsize)body.size());
                }
                g_ics[calId] = ParseIcs(body);
                c->fetched = store::Now();
                if (c->name.empty() || c->name == L"\u2026") {
                    size_t p = body.find("X-WR-CALNAME:");
                    if (p != std::string::npos) { size_t e = body.find_first_of("\r\n", p); c->name = IcsText(body.substr(p + 13, e - p - 13)); }
                    if (c->name.empty() || c->name == L"\u2026") c->name = T(L"Abonnement", L"Subscription");
                }
                Save();
                Log(L"calendar: %s fetched, %d events", calId.c_str(), (int)g_ics[calId].size());
            } else Log(L"calendar: %s fetch failed: %s", calId.c_str(), err.c_str());
            RefreshApp();
        });
    }).detach();
}

static std::set<std::wstring> g_alerted;
void Tick() {
    Load();
    double now = store::Now();
    for (auto& c : g_cals)
        if (!c.url.empty() && !c.deleted && !c.fetching && now - c.fetched > 30 * 60) Fetch(c.id);
    if (!SettingI(L"calAlerts", 1)) return;
    for (auto& o : Between(now - 60, now + 3 * 3600)) {
        if (o.alert < 0 || o.allDay) continue;
        double at = o.start - o.alert * 60.0;
        if (now < at || now > o.start + 60) continue;
        if (!g_alerted.insert(o.key).second) continue;
        std::wstring when = o.alert == 0 || now >= o.start ? T(L"Jetzt", L"Now") : TF(L"In %s Minuten", L"In %s minutes", std::to_wstring(std::max(1, (int)std::ceil((o.start - now) / 60))));
        if (!o.location.empty()) when += L" \u00B7 " + o.location;
        std::wstring day = store::DayKey(o.start);
        IslandNotify(T(L"Kalender", L"Calendar"), o.title, when, L"quasaros:calendar", [day] { Open(day); });
    }
}

// ---- the window --------------------------------------------------------------------------------------

class CalendarApp : public AppWindow {
public:
    int view = 2;                 // 0 day, 1 week, 2 month
    double shownDay = 0;            // the shown day (local midnight)
    double selDay = 0;
    std::wstring selKey;          // selected occurrence
    float weekScroll = -1;
    // editor
    bool editing = false;
    std::wstring editId;          // local event id
    TextEdit fTitle, fLoc, fDate, fStart, fEnd, fNotes;
    // 3.1: "+" opens a quick event field like the Mac ("Freitag 14 Uhr Team"); Ctrl+N the full editor
    bool quick = false;
    TextEdit fQuick;
    D2D1_RECT_F quickRc{};
    bool fAllDay = false;
    int fAlert = 10;
    std::wstring fCal, fRepeat;
    std::wstring editError;
    // subscribe sheet
    bool subscribing = false;
    TextEdit sUrl, sName;
    // hit areas
    struct Hit { D2D1_RECT_F r; std::wstring key; double day; };
    std::vector<Hit> occHits, dayHits, miniHits;
    std::vector<std::pair<D2D1_RECT_F, std::wstring>> calHits;
    D2D1_RECT_F viewSeg{}, todayBtn{}, prevBtn{}, nextBtn{}, addBtn{}, subBtn{}, newCalBtn{};
    D2D1_RECT_F eAllDay{}, eCal{}, eAlert{}, eRepeat{}, eSave{}, eDelete{}, eCancel{}, sOk{}, sCancel{};

    CalendarApp() {
        key = L"quasaros.calendar";
        contentW = 1000; contentH = 660; sidebarW = 220;
        for (TextEdit* t : {&fTitle, &fLoc, &fDate, &fStart, &fEnd, &fNotes, &sUrl, &sName, &fQuick}) t->multiline = false;
        shownDay = DayStart(store::Now());
        selDay = shownDay;
    }
    std::wstring windowTitle() const override { return T(L"Kalender", L"Calendar"); }

    void opened() override { Load(); for (auto& c : g_cals) if (!c.url.empty() && !c.deleted && store::Now() - c.fetched > 10 * 60) Fetch(c.id); }
    void closed() override { editing = false; subscribing = false; quick = false; createArmed = creating = false; if (!dragKey.empty()) endDrag(false); }

    double rangeStart() const { return view == 0 ? shownDay : view == 1 ? WeekStart(shownDay) : WeekStart(MonthStart(shownDay)); }
    double rangeEnd() const { return view == 0 ? AddDays(shownDay, 1) : view == 1 ? AddDays(WeekStart(shownDay), 7) : AddDays(WeekStart(MonthStart(shownDay)), 42); }

    void step(int dir) {
        if (view == 0) shownDay = AddDays(shownDay, dir);
        else if (view == 1) shownDay = AddDays(shownDay, 7 * dir);
        else { SYSTEMTIME s = Lt(shownDay); shownDay = Mk(s.wYear, s.wMonth + dir, 1); }
    }

    bool toolbarControl(float px, float py) const override {
        return PtIn(viewSeg, px, py) || PtIn(todayBtn, px, py) || PtIn(prevBtn, px, py) || PtIn(nextBtn, px, py) || PtIn(addBtn, px, py);
    }

    // ---- sidebar: mini month and calendars ----
    void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        miniHits.clear();
        calHits.clear();
        double ms = MonthStart(shownDay);
        DrawText(dc, MonthYear(ms), Font(S(12.5f), Weight::Semibold), D2D1::RectF(r.left + S(16), r.top + S(2), r.right, r.top + S(20)), p.text, true);
        float cw = (r.right - r.left - S(24)) / 7, ch = S(22), y0 = r.top + S(26);
        for (int i = 0; i < 7; ++i)
            DrawText(dc, WeekdayShort((i + WeekStartDow()) % 7).substr(0, 2), Font(S(10), Weight::Semibold, true), RectF(r.left + S(12) + i * cw, y0, cw, S(16)), p.sub, true);
        double d0 = WeekStart(ms);
        SYSTEMTIME cm = Lt(ms);
        auto occ = Between(d0, AddDays(d0, 42));
        std::set<std::wstring> busy;
        for (auto& o : occ) busy.insert(store::DayKey(o.start));
        for (int k = 0; k < 42; ++k) {
            double d = AddDays(d0, k);
            SYSTEMTIME s = Lt(d);
            D2D1_RECT_F cr = RectF(r.left + S(12) + (k % 7) * cw, y0 + S(18) + (k / 7) * ch, cw, ch);
            bool today = SameDay(d, store::Now()), sel = SameDay(d, selDay);
            D2D1_POINT_2F c = D2D1::Point2F((cr.left + cr.right) / 2, (cr.top + cr.bottom) / 2);
            if (today) dc->FillEllipse(D2D1::Ellipse(c, S(9.5f), S(9.5f)), Brush(dc, Hex(0xFF3B30)));
            else if (sel) dc->FillEllipse(D2D1::Ellipse(c, S(9.5f), S(9.5f)), Brush(dc, p.sel));
            D2D1_COLOR_F tc = today ? Hex(0xFFFFFF) : (s.wMonth == cm.wMonth ? p.text : p.faint);
            DrawText(dc, std::to_wstring(s.wDay), Font(S(11), Weight::Regular, true), cr, tc, true);
            if (busy.count(store::DayKey(d)) && !today) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x, cr.bottom - S(2)), S(1.5f), S(1.5f)), Brush(dc, p.sub));
            miniHits.push_back({cr, L"", d});
        }
        float y = y0 + S(18) + 6 * ch + S(14);
        DrawText(dc, T(L"Kalender", L"Calendars"), Font(S(11.5f), Weight::Semibold), D2D1::RectF(r.left + S(16), y, r.right, y + S(18)), p.sub, true);
        y += S(22);
        for (auto& c : g_cals) {
            if (c.deleted) continue;
            D2D1_RECT_F rr = D2D1::RectF(r.left + S(8), y, r.right - S(8), y + S(28));
            if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(6), S(6)), Brush(dc, p.hover));
            D2D1_RECT_F box = RectF(rr.left + S(8), rr.top + S(7), S(14), S(14));
            if (c.visible) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(3.5f), S(3.5f)), Brush(dc, Hex(c.color)));
                dc->DrawLine(D2D1::Point2F(box.left + S(3), box.top + S(7.5f)), D2D1::Point2F(box.left + S(6), box.top + S(10.5f)), Brush(dc, Hex(0xFFFFFF)), S(1.6f));
                dc->DrawLine(D2D1::Point2F(box.left + S(6), box.top + S(10.5f)), D2D1::Point2F(box.left + S(11), box.top + S(3.5f)), Brush(dc, Hex(0xFFFFFF)), S(1.6f));
            } else dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(3.5f), S(3.5f)), Brush(dc, Hex(c.color)), S(1.6f));
            std::wstring name = c.name.empty() ? L"\u2026" : c.name;
            DrawText(dc, name, Font(S(12.5f)), D2D1::RectF(box.right + S(8), rr.top, rr.right - S(26), rr.bottom), p.text, true);
            if (!c.url.empty() && (c.fetching || !c.status.empty())) {
                // subscription: loading, or the problem (right click shows it)
                D2D1_COLOR_F sc = c.status.empty() ? p.faint : Hex(0xFF9F0A);
                float sx = rr.right - S(14), sy = (rr.top + rr.bottom) / 2;
                if (c.fetching) DrawText(dc, L"\u2026", Font(S(12), Weight::Bold, true), RectF(sx - S(8), rr.top, S(16), rr.bottom - rr.top), sc, true);
                else {
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), S(5), S(5)), Brush(dc, sc), S(1.2f));
                    dc->DrawLine(D2D1::Point2F(sx, sy - S(2.5f)), D2D1::Point2F(sx, sy + S(1)), Brush(dc, sc), S(1.2f));
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy + S(2.6f)), S(0.8f), S(0.8f)), Brush(dc, sc));
                }
            }
            calHits.push_back({rr, c.id});
            y += S(30);
        }
        newCalBtn = D2D1::RectF(r.left + S(8), r.bottom - S(74), r.right - S(8), r.bottom - S(46));
        subBtn = D2D1::RectF(r.left + S(8), r.bottom - S(42), r.right - S(8), r.bottom - S(12));
        for (auto* b : {&newCalBtn, &subBtn}) if (hot(*b)) dc->FillRoundedRectangle(D2D1::RoundedRect(*b, S(6), S(6)), Brush(dc, p.hover));
        DrawPlusGlyph(dc, D2D1::Point2F(newCalBtn.left + S(14), (newCalBtn.top + newCalBtn.bottom) / 2), S(5), p.sub, S(1.5f));
        DrawText(dc, T(L"Neuer Kalender", L"New Calendar"), Font(S(12.5f)), D2D1::RectF(newCalBtn.left + S(28), newCalBtn.top, newCalBtn.right, newCalBtn.bottom), p.sub, true);
        DrawPlusGlyph(dc, D2D1::Point2F(subBtn.left + S(14), (subBtn.top + subBtn.bottom) / 2), S(5), p.sub, S(1.5f));
        DrawText(dc, T(L"Kalender abonnieren …", L"Subscribe to Calendar …"), Font(S(12.5f)), D2D1::RectF(subBtn.left + S(28), subBtn.top, subBtn.right, subBtn.bottom), p.sub, true);
    }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2;
        std::wstring title;
        if (view == 2) title = MonthYear(shownDay);
        else if (view == 1) title = MonthYear(WeekStart(shownDay));
        else title = store::LongDate(shownDay, false);
        DrawText(dc, title, Font(S(17), Weight::Bold), D2D1::RectF(r.left + S(18), r.top, r.left + S(360), r.bottom), p.text, true);
        addBtn = D2D1::RectF(r.right - S(44), cy - S(14), r.right - S(14), cy + S(14));
        if (hot(addBtn)) dc->FillRoundedRectangle(D2D1::RoundedRect(addBtn, S(6), S(6)), Brush(dc, p.hover));
        DrawPlusGlyph(dc, D2D1::Point2F((addBtn.left + addBtn.right) / 2, cy), S(6.5f), p.text, S(1.6f));
        nextBtn = D2D1::RectF(addBtn.left - S(14) - S(26), cy - S(13), addBtn.left - S(14), cy + S(13));
        todayBtn = D2D1::RectF(nextBtn.left - S(4) - S(64), cy - S(13), nextBtn.left - S(4), cy + S(13));
        prevBtn = D2D1::RectF(todayBtn.left - S(4) - S(26), cy - S(13), todayBtn.left - S(4), cy + S(13));
        DrawPushButton(dc, todayBtn, T(L"Heute", L"Today"), false, hot(todayBtn));
        for (int k = 0; k < 2; ++k) {
            D2D1_RECT_F b = k ? nextBtn : prevBtn;
            DrawPushButton(dc, b, L"", false, hot(b));
            float x = (b.left + b.right) / 2, dx = k ? S(2) : -S(2);
            dc->DrawLine(D2D1::Point2F(x - dx, cy - S(4.5f)), D2D1::Point2F(x + dx, cy), Brush(dc, p.text), S(1.6f));
            dc->DrawLine(D2D1::Point2F(x + dx, cy), D2D1::Point2F(x - dx, cy + S(4.5f)), Brush(dc, p.text), S(1.6f));
        }
        viewSeg = D2D1::RectF(prevBtn.left - S(16) - S(210), cy - S(13), prevBtn.left - S(16), cy + S(13));
        DrawSegments(dc, viewSeg, {T(L"Tag", L"Day"), T(L"Woche", L"Week"), T(L"Monat", L"Month")}, view);
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        drawBodyMain(dc, b);
        quickRc = {};
        if (!quick) return;
        // the quick event card under the "+" button
        AppPal p = Pal();
        quickRc = D2D1::RectF(b.right - S(372), b.top + S(8), b.right - S(12), b.top + S(96));
        D2D1_RECT_F sh = quickRc;
        sh.top += S(3); sh.bottom += S(3);
        dc->FillRoundedRectangle(D2D1::RoundedRect(sh, S(12), S(12)), Brush(dc, Rgba(0, 0, 0, 0.12f)));
        dc->FillRoundedRectangle(D2D1::RoundedRect(quickRc, S(12), S(12)), Brush(dc, p.bg));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(quickRc, S(12), S(12)), Brush(dc, p.border), S(1));
        DrawText(dc, T(L"Schneller Termin", L"Quick Event"), Font(S(12), Weight::Semibold), D2D1::RectF(quickRc.left + S(14), quickRc.top + S(10), quickRc.right - S(14), quickRc.top + S(28)), p.sub, true);
        DrawField(dc, D2D1::RectF(quickRc.left + S(12), quickRc.top + S(32), quickRc.right - S(12), quickRc.top + S(62)), fQuick,
                  T(L"z. B. Freitag 14 Uhr Team-Meeting", L"e.g. Friday 2pm Team Meeting"), 13);
        std::wstring t, hint;
        double s = 0, e = 0;
        bool ad = false;
        if (ParseQuick(fQuick.text, t, s, e, ad)) hint = t + L" \u00B7 " + WhenText(s, e, ad);
        else hint = fQuick.text.empty() ? std::wstring(T(L"Tag und Uhrzeit wie im Satz, Eingabetaste legt an", L"Day and time as you would say them, Return adds it"))
                                        : std::wstring(T(L"Ohne Tag oder Uhrzeit: Eingabetaste öffnet den Editor", L"No day or time: Return opens the editor"));
        DrawText(dc, hint, Font(S(11.5f)), D2D1::RectF(quickRc.left + S(14), quickRc.top + S(68), quickRc.right - S(14), quickRc.top + S(86)), p.sub, true);
    }
    void commitQuick() {
        std::wstring text = fQuick.text, t;
        double s = 0, e = 0;
        bool ad = false;
        quick = false;
        focus(nullptr);
        if (ParseQuick(text, t, s, e, ad)) {
            if (Ev* n = FindEv(AddEvent(t, s, e, ad))) remember(*n, true);
            shownDay = selDay = DayStart(s);
            weekScroll = -1;
        } else if (text.find_first_not_of(L" \t") != std::wstring::npos) {
            startNew(selDay, (int)Lt(store::Now()).wHour + 1 > 23 ? 9 : (int)Lt(store::Now()).wHour + 1);
            fTitle.set(text);
        }
        invalidate();
    }
    void drawBodyMain(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        occHits.clear();
        dayHits.clear();
        D2D1_RECT_F area = b;
        if (editing) area.right -= S(320);
        if (view == 2) drawMonth(dc, area); else drawWeek(dc, area, view == 0 ? 1 : 7);
        if (editing) drawEditor(dc, D2D1::RectF(area.right, b.top, b.right, b.bottom));
        if (subscribing) drawSubscribe(dc, b);
    }

    void drawMonth(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        double d0 = WeekStart(MonthStart(shownDay));
        SYSTEMTIME cm = Lt(shownDay);
        float hh = S(26);
        float cw = (b.right - b.left) / 7, ch = (b.bottom - b.top - hh) / 6;
        for (int i = 0; i < 7; ++i)
            DrawTextRight(dc, WeekdayShort((i + WeekStartDow()) % 7), Font(S(11.5f), Weight::Medium), RectF(b.left + i * cw, b.top + S(4), cw - S(10), S(18)), p.sub, true);
        auto occ = Between(d0, AddDays(d0, 42));
        for (int k = 0; k < 42; ++k) {
            double d = AddDays(d0, k), dn = AddDays(d, 1);
            SYSTEMTIME s = Lt(d);
            D2D1_RECT_F cr = RectF(b.left + (k % 7) * cw, b.top + hh + (k / 7) * ch, cw, ch);
            bool weekend = s.wDayOfWeek == 0 || s.wDayOfWeek == 6;
            if (weekend) dc->FillRectangle(cr, Brush(dc, g.dark ? Rgba(1, 1, 1, 0.025f) : Rgba(0, 0, 0, 0.018f)));
            dc->DrawLine(D2D1::Point2F(cr.left, cr.top), D2D1::Point2F(cr.right, cr.top), Brush(dc, p.sep), 1.0f);
            if (k % 7) dc->DrawLine(D2D1::Point2F(cr.left, cr.top), D2D1::Point2F(cr.left, cr.bottom), Brush(dc, p.sep), 1.0f);
            bool today = SameDay(d, store::Now());
            std::wstring num = std::to_wstring(s.wDay);
            if (s.wDay == 1) { wchar_t mb[32] = L""; GetDateFormatEx(LocaleName(), 0, &s, L"MMM", mb, 32, nullptr); num = std::wstring(mb) + L" " + num; }
            auto* nf = Font(S(12.5f), today ? Weight::Bold : Weight::Regular);
            float nw = MeasureText(num, nf).width;
            D2D1_RECT_F nr = D2D1::RectF(cr.right - S(10) - nw, cr.top + S(5), cr.right - S(8), cr.top + S(23));
            if (today) {
                D2D1_RECT_F pill = D2D1::RectF(nr.left - S(6), nr.top - S(1), nr.right + S(4), nr.bottom + S(1));
                dc->FillRoundedRectangle(D2D1::RoundedRect(pill, S(9), S(9)), Brush(dc, Hex(0xFF3B30)));
            }
            DrawText(dc, num, nf, nr, today ? Hex(0xFFFFFF) : (s.wMonth == cm.wMonth ? p.text : p.faint), true);
            if (SameDay(d, selDay) && !today) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cr.left + 1.5f, cr.top + 1.5f, cr.right - 1.5f, cr.bottom - 1.5f), S(3), S(3)), Brush(dc, Accent(0.6f)), S(1.5f));
            dayHits.push_back({cr, L"", d});
            float y = cr.top + S(26);
            int shown = 0, total = 0;
            for (auto& o : occ) if (o.start < dn && o.end > d) ++total;
            int maxRows = std::max(1, (int)((cr.bottom - y - S(4)) / S(19)));
            for (auto& o : occ) {
                if (!(o.start < dn && o.end > d)) continue;
                if (o.allDay && o.end <= d) continue;
                if (shown >= maxRows - (total > maxRows ? 1 : 0)) break;
                D2D1_RECT_F er = D2D1::RectF(cr.left + S(4), y, cr.right - S(4), y + S(18));
                bool sel = o.key == selKey && !(dragMoving && o.key == dragKey);
                if (o.allDay || sel) {
                    dc->FillRoundedRectangle(D2D1::RoundedRect(er, S(4), S(4)), Brush(dc, sel ? Hex(o.color) : Hex(o.color, g.dark ? 0.35f : 0.22f)));
                    DrawText(dc, o.title, Font(S(11.5f), Weight::Medium), D2D1::RectF(er.left + S(6), er.top, er.right - S(4), er.bottom), sel ? Hex(0xFFFFFF) : p.text, true);
                } else {
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(er.left + S(6), (er.top + er.bottom) / 2), S(3.5f), S(3.5f)), Brush(dc, Hex(o.color)));
                    std::wstring tm = store::TimeText(o.start);
                    auto* tf = Font(S(11));
                    float tw = MeasureText(tm, tf).width;
                    DrawText(dc, o.title, Font(S(11.5f)), D2D1::RectF(er.left + S(14), er.top, er.right - tw - S(8), er.bottom), p.text, true);
                    DrawTextRight(dc, tm, tf, D2D1::RectF(er.right - tw - S(6), er.top, er.right - S(2), er.bottom), p.sub, true);
                }
                occHits.push_back({er, o.key, o.start});
                y += S(19);
                ++shown;
            }
            if (total > shown)
                DrawText(dc, TF(L"%s weitere", L"%s more", std::to_wstring(total - shown)), Font(S(11)), D2D1::RectF(cr.left + S(8), y, cr.right, y + S(17)), p.sub, true);
        }
        // the dragged event on its new day
        if (dragMoving && !dragKey.empty())
            if (Ev* e = FindEv(dragId))
                for (auto& h : dayHits) {
                    if (!h.key.empty() || !SameDay(h.day, dragPointDay)) continue;   // where the pointer is (a later chip may be held)
                    const D2D1_RECT_F& cr = h.r;
                    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cr.left + 1.5f, cr.top + 1.5f, cr.right - 1.5f, cr.bottom - 1.5f), S(3), S(3)), Brush(dc, Accent()), S(2));
                    D2D1_RECT_F er = D2D1::RectF(cr.left + S(4), cr.top + S(26), cr.right - S(4), cr.top + S(44));
                    Cal* c = FindCal(e->cal);
                    dc->FillRoundedRectangle(D2D1::RoundedRect(er, S(4), S(4)), Brush(dc, Hex(c ? c->color : 0x0A84FF, 0.95f)));
                    DrawText(dc, e->title, Font(S(11.5f), Weight::Medium), D2D1::RectF(er.left + S(6), er.top, er.right - S(4), er.bottom), Hex(0xFFFFFF), true);
                    break;
                }
    }

    void drawWeek(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, int days) {
        AppPal p = Pal();
        double d0 = days == 1 ? shownDay : WeekStart(shownDay);
        float gutter = S(52), headH = S(44);
        float cw = (b.right - b.left - gutter) / days;
        auto occ = Between(d0, AddDays(d0, days));
        // all-day row height
        int allRows = 0;
        for (int i = 0; i < days; ++i) {
            double d = AddDays(d0, i), dn = AddDays(d, 1);
            int n = 0;
            for (auto& o : occ) if (o.allDay && o.start < dn && o.end > d) ++n;
            allRows = std::max(allRows, n);
        }
        float allH = allRows ? S(6) + allRows * S(20) : 0;
        // header
        for (int i = 0; i < days; ++i) {
            double d = AddDays(d0, i);
            SYSTEMTIME s = Lt(d);
            D2D1_RECT_F hr = RectF(b.left + gutter + i * cw, b.top, cw, headH);
            bool today = SameDay(d, store::Now());
            std::wstring wd = WeekdayShort(s.wDayOfWeek), num = std::to_wstring(s.wDay);
            auto* nf = Font(S(17), Weight::Semibold);
            float ww = MeasureText(wd + L" ", Font(S(13))).width, nw = MeasureText(num, nf).width;
            float sx = (hr.left + hr.right - ww - nw - S(8)) / 2;
            DrawText(dc, wd, Font(S(13)), D2D1::RectF(sx, hr.top, sx + ww, hr.bottom), today ? Hex(0xFF3B30) : p.sub, true);
            D2D1_RECT_F nr = D2D1::RectF(sx + ww, hr.top, sx + ww + nw + S(8), hr.bottom);
            if (today) dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(nr.left - S(4), (nr.top + nr.bottom) / 2 - S(13), nr.right, (nr.top + nr.bottom) / 2 + S(13)), S(13), S(13)), Brush(dc, Hex(0xFF3B30)));
            DrawText(dc, num, nf, D2D1::RectF(nr.left, nr.top, nr.right, nr.bottom), today ? Hex(0xFFFFFF) : p.text, true);
            dayHits.push_back({hr, L"", d});
        }
        // all-day events
        if (allRows) {
            DrawTextRight(dc, T(L"ganztägig", L"all-day"), Font(S(10)), D2D1::RectF(b.left, b.top + headH + S(3), b.left + gutter - S(6), b.top + headH + S(20)), p.sub, true);
            for (int i = 0; i < days; ++i) {
                double d = AddDays(d0, i), dn = AddDays(d, 1);
                float y = b.top + headH + S(3);
                for (auto& o : occ) {
                    if (!(o.allDay && o.start < dn && o.end > d)) continue;
                    D2D1_RECT_F er = RectF(b.left + gutter + i * cw + S(2), y, cw - S(4), S(18));
                    bool sel = o.key == selKey;
                    dc->FillRoundedRectangle(D2D1::RoundedRect(er, S(4), S(4)), Brush(dc, sel ? Hex(o.color) : Hex(o.color, g.dark ? 0.35f : 0.22f)));
                    DrawText(dc, o.title, Font(S(11.5f), Weight::Medium), D2D1::RectF(er.left + S(6), er.top, er.right - S(4), er.bottom), sel ? Hex(0xFFFFFF) : p.text, true);
                    occHits.push_back({er, o.key, o.start});
                    y += S(20);
                }
            }
        }
        float top = b.top + headH + allH;
        dc->DrawLine(D2D1::Point2F(b.left, top), D2D1::Point2F(b.right, top), Brush(dc, p.sep), 1.0f);
        D2D1_RECT_F grid = D2D1::RectF(b.left, top, b.right, b.bottom);
        float hourH = S(48);
        float total = 24 * hourH;
        if (weekScroll < 0) weekScroll = 7.5f * hourH;
        weekScroll = std::clamp(weekScroll, 0.0f, std::max(0.0f, total - (grid.bottom - grid.top)));
        dc->PushAxisAlignedClip(grid, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float y0 = grid.top - weekScroll;
        for (int h = 0; h <= 24; ++h) {
            float y = y0 + h * hourH;
            if (h > 0 && h < 24) {
                SYSTEMTIME st{}; st.wYear = 2026; st.wMonth = 1; st.wDay = 1; st.wHour = (WORD)h;
                wchar_t buf[32] = L"";
                GetTimeFormatEx(LocaleName(), TIME_NOMINUTESORSECONDS, &st, nullptr, buf, 32);
                std::wstring lbl = buf;
                if (g.lang == Lang::de || lbl.size() <= 2) { wchar_t b2[8]; swprintf_s(b2, L"%02d:00", h); lbl = b2; }
                DrawTextRight(dc, lbl, Font(S(10.5f)), D2D1::RectF(b.left, y - S(8), b.left + gutter - S(8), y + S(8)), p.sub, true);
            }
            dc->DrawLine(D2D1::Point2F(b.left + gutter, y), D2D1::Point2F(b.right, y), Brush(dc, p.sep), 1.0f);
        }
        for (int i = 0; i < days; ++i) {
            float x = b.left + gutter + i * cw;
            dc->DrawLine(D2D1::Point2F(x, grid.top), D2D1::Point2F(x, grid.bottom), Brush(dc, p.sep), 1.0f);
            double d = AddDays(d0, i), dn = AddDays(d, 1);
            // timed events of the day, side by side when they overlap
            std::vector<const Occ*> v;
            for (auto& o : occ) if (!o.allDay && o.start < dn && o.end > d) v.push_back(&o);
            std::vector<int> colOf(v.size(), 0), cols(v.size(), 1);
            for (size_t a = 0; a < v.size(); ++a) {
                std::set<int> used;
                for (size_t c = 0; c < a; ++c) if (v[c]->start < v[a]->end && v[c]->end > v[a]->start) used.insert(colOf[c]);
                while (used.count(colOf[a])) ++colOf[a];
            }
            for (size_t a = 0; a < v.size(); ++a) {
                int mx = colOf[a];
                for (size_t c = 0; c < v.size(); ++c) if (v[c]->start < v[a]->end && v[c]->end > v[a]->start) mx = std::max(mx, colOf[c]);
                cols[a] = mx + 1;
            }
            for (size_t a = 0; a < v.size(); ++a) {
                const Occ& o = *v[a];
                double s = std::max(o.start, d), e = std::min(o.end, dn);
                float ys = y0 + (float)((s - d) / 3600.0) * hourH, ye = y0 + (float)((e - d) / 3600.0) * hourH;
                ye = std::max(ye, ys + S(20));
                float colW = (cw - S(4)) / cols[a];
                D2D1_RECT_F er = D2D1::RectF(x + S(2) + colOf[a] * colW, ys + 1, x + S(2) + (colOf[a] + 1) * colW - S(2), ye - 1);
                bool sel = o.key == selKey && !(dragMoving && o.key == dragKey);
                dc->FillRoundedRectangle(D2D1::RoundedRect(er, S(5), S(5)), Brush(dc, sel ? Hex(o.color) : Hex(o.color, g.dark ? 0.32f : 0.2f)));
                dc->FillRectangle(D2D1::RectF(er.left, er.top + S(2), er.left + S(3), er.bottom - S(2)), Brush(dc, Hex(o.color)));
                D2D1_COLOR_F tc = sel ? Hex(0xFFFFFF) : p.text;
                DrawText(dc, o.title, Font(S(11.5f), Weight::Semibold), D2D1::RectF(er.left + S(8), er.top + S(2), er.right - S(4), er.top + S(18)), tc, true);
                if (er.bottom - er.top > S(34)) {
                    std::wstring sub = store::TimeText(o.start) + (o.location.empty() ? L"" : L"  " + o.location);
                    DrawText(dc, sub, Font(S(10.5f)), D2D1::RectF(er.left + S(8), er.top + S(18), er.right - S(4), er.top + S(33)), sel ? Hex(0xFFFFFF, 0.85f) : p.sub, true);
                }
                occHits.push_back({er, o.key, o.start});
            }
            dayHits.push_back({D2D1::RectF(x, grid.top, x + cw, grid.bottom), L"#grid", d});
        }
        // the event being made in the editor, as a block at its time (like the Mac's "New Event")
        if (editing && editId.empty() && !editReadOnly() && !fAllDay && !creating) {
            int yy, mo, dd, h1, m1, h2, m2;
            if (ParseDate(fDate.text, yy, mo, dd) && ParseTime(fStart.text, h1, m1) && ParseTime(fEnd.text, h2, m2)) {
                double s = Mk(yy, mo, dd, h1, m1), e = Mk(yy, mo, dd, h2, m2);
                if (e <= s) e = Mk(yy, mo, dd + 1, h2, m2);   // as saving reads an end before the start
                for (auto& h : dayHits) {
                    if (h.key != L"#grid" || !SameDay(h.day, s)) continue;
                    double dayEnd = AddDays(h.day, 1);
                    float ys = y0 + (float)((s - h.day) / 3600.0) * hourH, ye = y0 + (float)((std::min(e, dayEnd) - h.day) / 3600.0) * hourH;
                    D2D1_RECT_F gr = D2D1::RectF(h.r.left + S(2), ys + 1, h.r.right - S(4), std::max(ye, ys + S(20)) - 1);
                    dc->FillRoundedRectangle(D2D1::RoundedRect(gr, S(5), S(5)), Brush(dc, Accent(0.35f)));
                    dc->FillRectangle(D2D1::RectF(gr.left, gr.top + S(2), gr.left + S(3), gr.bottom - S(2)), Brush(dc, Accent()));
                    std::wstring t = fTitle.text.empty() ? std::wstring(T(L"Neuer Termin", L"New Event")) : fTitle.text;
                    DrawText(dc, t, Font(S(11.5f), Weight::Semibold), D2D1::RectF(gr.left + S(8), gr.top + S(2), gr.right - S(4), gr.top + S(18)), p.text, true);
                    break;
                }
            }
        }
        // a new event being drawn with the mouse
        if (creating) {
            double s, e;
            createRange(s, e);
            for (auto& h : dayHits) {
                if (h.key != L"#grid" || !SameDay(h.day, s)) continue;
                float ys = y0 + (float)((s - h.day) / 3600.0) * hourH, ye = y0 + (float)((e - h.day) / 3600.0) * hourH;
                D2D1_RECT_F gr = D2D1::RectF(h.r.left + S(2), ys + 1, h.r.right - S(4), std::max(ye, ys + S(20)) - 1);
                dc->FillRoundedRectangle(D2D1::RoundedRect(gr, S(5), S(5)), Brush(dc, Accent(0.85f)));
                DrawText(dc, T(L"Neuer Termin", L"New Event"), Font(S(11.5f), Weight::Semibold), D2D1::RectF(gr.left + S(8), gr.top + S(2), gr.right - S(4), gr.top + S(18)), Hex(0xFFFFFF), true);
                DrawText(dc, store::TimeText(s) + L"\u2013" + store::TimeText(e), Font(S(10.5f)), D2D1::RectF(gr.left + S(8), gr.top + S(18), gr.right - S(4), gr.top + S(33)), Hex(0xFFFFFF, 0.9f), true);
                break;
            }
        }
        // the dragged event at its new place
        if (dragMoving && !dragKey.empty())
            if (Ev* e = FindEv(dragId))
                for (auto& h : dayHits) {
                    if (h.key != L"#grid" || !SameDay(h.day, dragNew)) continue;
                    float ys = y0 + (float)((dragNew - h.day) / 3600.0) * hourH;
                    float ye = std::max(ys + (float)(dragDur / 3600.0) * hourH, ys + S(20));
                    D2D1_RECT_F gr = D2D1::RectF(h.r.left + S(2), ys + 1, h.r.right - S(4), ye - 1);
                    Cal* c = FindCal(e->cal);
                    uint32_t col = c ? c->color : 0x0A84FF;
                    dc->FillRoundedRectangle(D2D1::RoundedRect(gr, S(5), S(5)), Brush(dc, Hex(col, 0.92f)));
                    DrawText(dc, e->title, Font(S(11.5f), Weight::Semibold), D2D1::RectF(gr.left + S(8), gr.top + S(2), gr.right - S(4), gr.top + S(18)), Hex(0xFFFFFF), true);
                    DrawText(dc, store::TimeText(dragNew) + L"\u2013" + store::TimeText(dragNew + dragDur), Font(S(10.5f)),
                             D2D1::RectF(gr.left + S(8), gr.top + S(18), gr.right - S(4), gr.top + S(33)), Hex(0xFFFFFF, 0.9f), true);
                    break;
                }
        // the current time
        double now = store::Now();
        for (int i = 0; i < days; ++i) {
            double d = AddDays(d0, i);
            if (!SameDay(d, now)) continue;
            float y = y0 + (float)((now - d) / 3600.0) * hourH, x = b.left + gutter + i * cw;
            dc->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(x + cw, y), Brush(dc, Hex(0xFF3B30)), S(1.5f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), S(4), S(4)), Brush(dc, Hex(0xFF3B30)));
        }
        dc->PopAxisAlignedClip();
        gridTop = grid.top; gridY0 = y0; gridHour = hourH;
    }
    float gridTop = 0, gridY0 = 0, gridHour = 1;

    // ---- dragging an event to another time or day (week and day view) ----
    // Only one-off timed events of own calendars move; a click without moving opens the event.
    std::wstring dragKey, dragId;
    double dragGrab = 0, dragDur = 0, dragNew = 0, dragOrig = 0;   // grab: seconds from the event's start to the pointer
    double dragGrabDay = 0;                                         // month: the day of the chip that was grabbed
    double dragPointDay = 0;                                        // month: the cell under the pointer
    // dragging on an empty part of the week/day grid: a new event over that time, like the Mac
    bool createArmed = false, creating = false;
    double createA = 0, createB = 0;   // the pressed time and the time under the pointer (15-minute steps)
    double createDay = 0;               // the pressed column's day
    // what the first press of a possible double click hit
    bool pressValid = false, pressOcc = false, doubleDone = false;
    double pressDay = 0;
    int pressHour = -1;
    float createX = 0, createY = 0;
    void createRange(double& s, double& e) const {
        s = std::min(createA, createB);
        e = std::max(createA, createB);
        if (e - s < 900) e = s + 900;
    }
    // Ctrl+Z: the last change to an event taken back (one step, like the Mac's Undo after a slip)
    Ev undoEv;
    bool undoValid = false, undoWasNew = false;
    void remember(const Ev& e, bool isNew = false) { undoEv = e; undoValid = true; undoWasNew = isNew; }
    bool undo() {
        if (!undoValid) return false;
        undoValid = false;
        Ev* e = FindEv(undoEv.id);
        if (!e) return false;
        if (Cal* c = FindCal(undoEv.cal); c && c->deleted) return false;
        double now = store::Now();
        if (undoWasNew) {
            e->deleted = e->modified = now;   // a new or duplicated event goes again
            selKey.clear();
        } else {
            *e = undoEv;                      // the event as it was, deleted or not
            e->modified = std::max(now, undoEv.modified + 1);
            selKey = e->deleted ? std::wstring() : e->id + L"@" + std::to_wstring((long long)e->start);
            if (!e->deleted) { selDay = DayStart(e->start); shownDay = selDay; }
        }
        Save();
        g_alerted.clear();
        if (editing && editId == undoEv.id) editing = false;
        invalidate();
        return true;
    }
    void duplicateSelected() {   // Ctrl+D: a copy at the same time, selected (then drag it where it belongs)
        if (selKey.empty()) return;
        Ev* e = FindEv(selKey.substr(0, selKey.find(L'@')));
        if (!e || e->deleted) return;
        if (Cal* c = FindCal(e->cal); c && !c->url.empty()) return;
        Ev n = *e;
        n.id = store::NewId();
        n.modified = store::Now();
        g_events.push_back(n);
        remember(n, true);
        Save();
        selKey = n.id + L"@" + std::to_wstring((long long)n.start);
        invalidate();
    }
    float dragX = 0, dragY = 0;
    bool dragMoving = false, dragResize = false;   // resize: the bottom edge sets the end
    bool onBottomEdge(const D2D1_RECT_F& r, float px, float py) const {
        return view != 2 && PtIn(r, px, py) && py > r.bottom - S(6) && r.bottom - r.top > S(24);
    }
    HCURSOR cursor() const override {
        if (!dragKey.empty() && dragResize) return LoadCursorW(nullptr, IDC_SIZENS);
        if (dragKey.empty())
            for (auto& h : occHits)
                if (onBottomEdge(h.r, mx, my) && draggable(h.key)) return LoadCursorW(nullptr, IDC_SIZENS);
        return AppWindow::cursor();
    }
    Ev* draggable(const std::wstring& key) const {
        Ev* e = FindEv(key.substr(0, key.find(L'@')));
        if (!e || e->deleted || (e->allDay && view != 2) || !e->rrule.empty() || e->end <= e->start) return nullptr;   // all-day ones move in the month
        if (view != 2 && e->end > AddDays(DayStart(e->start), 1)) return nullptr;   // past midnight: only in the month view
        if (Cal* c = FindCal(e->cal); c && !c->url.empty()) return nullptr;   // subscribed calendars are read-only
        return e;
    }
    // the time under the pointer in the week/day grid (columns from the last paint)
    bool pointerTime(float px, float py, double& t) {
        const Hit* best = nullptr;
        float bestD = 1e9f;
        for (auto& h : dayHits) {
            if (h.key != L"#grid") continue;
            float d = px < h.r.left ? h.r.left - px : px > h.r.right ? px - h.r.right : 0;
            if (d < bestD) { bestD = d; best = &h; }
        }
        if (!best) return false;
        double hours = std::clamp((double)((py - gridY0) / gridHour), 0.0, 24.0);
        t = best->day + hours * 3600;
        return true;
    }
    static double Snap15(double t) {
        double d = DayStart(t);
        return d + std::round((t - d) / 900.0) * 900.0;
    }
    void endDrag(bool apply) {
        std::wstring key = dragKey, id = dragId;
        bool moved = dragMoving;
        dragKey.clear();
        dragMoving = false;
        if (!moved) { if (apply) openOcc(key); return; }
        Ev* e = FindEv(id);
        if (!apply || !e || (dragNew == e->start && dragNew + dragDur == e->end)) { invalidate(); return; }
        double newEnd = dragNew + dragDur;
        if (e->allDay) newEnd = AddDays(dragNew, (int)std::lround((e->end - e->start) / 86400.0));   // whole days, also across a clock change
        remember(*e);
        e->start = dragNew;
        e->end = newEnd;
        e->modified = store::Now();
        Save();
        selKey = e->id + L"@" + std::to_wstring((long long)e->start);
        selDay = DayStart(e->start);
        if (editing && editId == e->id) openOcc(selKey);   // the open editor shows the new time
        invalidate();
    }
    void move(float px, float py) override {
        if (createArmed) {
            if (!g.headless && GetCapture() != hwnd) { createArmed = creating = false; invalidate(); return; }
            if (!creating && std::hypot(px - createX, py - createY) < S(4)) return;
            creating = true;
            double d = createDay;
            double hours = std::clamp((double)((py - gridY0) / gridHour), 0.0, 24.0);
            createB = std::clamp(d + std::round(hours * 4) * 900.0, d, AddDays(d, 1));   // on the pressed day
            invalidate();
            return;
        }
        if (dragKey.empty()) return;
        if (!g.headless && GetCapture() != hwnd) { endDrag(false); return; }   // Alt+Tab, lock screen: the drag is over
        if (!dragMoving && std::hypot(px - dragX, py - dragY) < S(4)) return;
        dragMoving = true;
        double t;
        if (view == 2) {   // month: moved by as many days as the pointer moved (the grabbed chip may be a later day), same local time
            for (auto& h : dayHits)
                if (h.key.empty() && PtIn(h.r, px, py)) {
                    int days = (int)std::lround((DayStart(h.day) - dragGrabDay) / 86400.0);   // whole days, also across a clock change
                    dragNew = AddDays(dragOrig, days);
                    dragPointDay = DayStart(h.day);
                    break;
                }
        } else if (dragResize) {   // the end, on the event's own day, at least 15 minutes after the start
            double d = DayStart(dragNew);
            double hours = std::clamp((double)((py - gridY0) / gridHour), 0.0, 24.0);
            double end = std::clamp(d + std::round(hours * 4) * 900.0, dragNew + 900, std::max(dragNew + 900, AddDays(d, 1)));
            dragDur = end - dragNew;
        } else if (pointerTime(px, py, t)) {
            double ns = Snap15(t - dragGrab);
            double d = DayStart(ns);
            double dayEnd = AddDays(d, 1);   // 23 or 25 hours on a clock change
            dragNew = std::clamp(ns, d, std::max(d, dayEnd - dragDur));   // stays on its day
        }
        invalidate();
    }
    void up(float px, float py, int button) override {
        if (createArmed && button == 0) {
            bool made = creating;
            createArmed = creating = false;
            if (made) {   // the editor with that time; the title is typed next
                double s, e;
                createRange(s, e);
                startNew(DayStart(s), 9);
                fStart.set(TimeStr(s));   // HH:MM as the editor reads it ("2:00 PM" would be read as 02:00)
                fEnd.set(TimeStr(e));     // midnight is 00:00, which saving rolls to the next day
            }
            invalidate();
            return;
        }
        if (!dragKey.empty() && button == 0) endDrag(true);
    }

    // ---- editing ----
    static std::wstring TimeStr(double t) { SYSTEMTIME s = Lt(t); wchar_t b[16]; swprintf_s(b, L"%02d:%02d", s.wHour, s.wMinute); return b; }
    static bool ParseTime(const std::wstring& s, int& h, int& m) {
        int a = -1, b = 0;
        // "14:30" or "14.30" ("14.30" used to stop after the hour)
        bool colon = s.find(L':') != std::wstring::npos;
        if (swscanf_s(s.c_str(), colon ? L"%d:%d" : L"%d.%d", &a, &b) >= 1) {
            if (a >= 0 && a < 24 && b >= 0 && b < 60) { h = a; m = b; return true; }
        }
        return false;
    }
    static bool ParseDate(const std::wstring& s, int& y, int& m, int& d) {
        int a = 0, b = 0, c = 0;
        if (s.find(L'-') != std::wstring::npos && swscanf_s(s.c_str(), L"%d-%d-%d", &a, &b, &c) == 3) { y = a; m = b; d = c; }
        else if (s.find(L'.') != std::wstring::npos && swscanf_s(s.c_str(), L"%d.%d.%d", &a, &b, &c) >= 2) { d = a; m = b; y = c ? c : Lt(store::Now()).wYear; }
        else if (s.find(L'/') != std::wstring::npos && swscanf_s(s.c_str(), L"%d/%d/%d", &a, &b, &c) >= 2) { m = a; d = b; y = c ? c : Lt(store::Now()).wYear; }
        else return false;
        if (y < 100) y += 2000;
        if (y < 1601 || y > 9999) return false;   // "202" while typing 2027
        return m >= 1 && m <= 12 && d >= 1 && d <= DaysIn(y, m);
    }
    static std::wstring DateStr(double t) {
        SYSTEMTIME s = Lt(t);
        wchar_t b[24];
        if (g.lang == Lang::en) swprintf_s(b, L"%d/%d/%04d", s.wMonth, s.wDay, s.wYear);
        else swprintf_s(b, L"%02d.%02d.%04d", s.wDay, s.wMonth, s.wYear);
        return b;
    }

    void startNew(double day, int hour) {
        roOcc = Occ();   // no longer the read-only view of a subscribed event
        Ev e;
        e.id = L"";
        editId.clear();
        editing = true;
        editError.clear();
        fTitle.set(L""); fLoc.set(L""); fNotes.set(L"");
        fDate.set(DateStr(day));
        fAllDay = hour < 0;
        int h = hour < 0 ? 9 : hour;
        wchar_t b1[16], b2[16];
        swprintf_s(b1, L"%02d:00", h);
        swprintf_s(b2, L"%02d:00", std::min(23, h + 1));
        fStart.set(b1); fEnd.set(b2);
        fCal = L"default";
        for (auto& c : g_cals) if (c.id == SettingS(L"calDefault", L"default") && c.url.empty() && !c.deleted) fCal = c.id;
        fAlert = 10;
        fRepeat.clear();
        focus(&fTitle);
    }
    void startEdit(const Occ& o) {
        Ev* e = FindEv(o.eventId);
        editing = true;
        editError.clear();
        editId = e ? e->id : L"";
        fTitle.set(o.title); fLoc.set(o.location); fNotes.set(o.notes);
        double s = e ? e->start : o.start, en = e ? e->end : o.end;
        fDate.set(DateStr(s));
        fAllDay = o.allDay;
        fStart.set(TimeStr(s)); fEnd.set(TimeStr(en));
        fCal = e ? e->cal : L"";
        fAlert = e ? e->alert : o.alert;
        fRepeat = e ? e->rrule : L"";
        roOcc = o;
        focus(o.readOnly ? nullptr : &fTitle);
    }
    Occ roOcc;
    bool editReadOnly() const { return editId.empty() && roOcc.readOnly && !roOcc.key.empty(); }

    bool saveEdit() {
        int y, m, d, h1 = 9, m1 = 0, h2 = 10, m2 = 0;
        if (!ParseDate(fDate.text, y, m, d)) { editError = T(L"Datum nicht erkannt", L"Date not recognised"); return false; }
        if (!fAllDay && (!ParseTime(fStart.text, h1, m1) || !ParseTime(fEnd.text, h2, m2))) { editError = T(L"Uhrzeit nicht erkannt", L"Time not recognised"); return false; }
        double s = fAllDay ? Mk(y, m, d) : Mk(y, m, d, h1, m1), e = fAllDay ? Mk(y, m, d + 1) : Mk(y, m, d, h2, m2);
        if (!fAllDay && e <= s) e = AddDays(e, 1);   // ends after midnight
        Ev* ev = FindEv(editId);
        bool isNew = !ev;
        Ev before;
        if (ev) before = *ev;
        if (!ev) {
            Ev n;
            n.id = store::NewId();
            g_events.push_back(n);
            ev = &g_events.back();
            editId = ev->id;
        }
        ev->title = fTitle.text.empty() ? T(L"Neues Ereignis", L"New Event") : fTitle.text;
        ev->location = fLoc.text; ev->notes = fNotes.text; ev->allDay = fAllDay; ev->start = s; ev->end = e;
        ev->cal = fCal.empty() ? L"default" : fCal; ev->alert = fAlert; ev->rrule = fRepeat;
        ev->modified = store::Now();
        if (isNew) remember(*ev, true);
        else if (before.title != ev->title || before.location != ev->location || before.notes != ev->notes || before.allDay != ev->allDay ||
                 before.start != ev->start || before.end != ev->end || before.cal != ev->cal || before.alert != ev->alert || before.rrule != ev->rrule)
            remember(before);   // Save without a change keeps the step before it
        Save();
        g_alerted.clear();
        editing = false;
        selDay = DayStart(s);
        selKey = ev->id + L"@" + std::to_wstring((long long)s);
        focus(nullptr);
        return true;
    }

    void drawEditor(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {
        AppPal p = Pal();
        dc->FillRectangle(r, Brush(dc, p.side));
        dc->DrawLine(D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.left, r.bottom), Brush(dc, p.sep), 1.0f);
        float x = r.left + S(18), w = r.right - r.left - S(36), y = r.top + S(16);
        bool ro = editReadOnly();
        if (ro) {
            DrawText(dc, roOcc.title, Font(S(17), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(26)), p.text, true);
            y += S(30);
            std::wstring when = roOcc.allDay ? store::LongDate(roOcc.start, false) + L" \u00B7 " + T(L"ganztägig", L"all-day")
                                             : store::LongDate(roOcc.start, false) + L"\n" + store::TimeText(roOcc.start) + L" \u2013 " + store::TimeText(roOcc.end);
            ComPtr<IDWriteTextLayout> lay;
            gfx.dw->CreateTextLayout(when.c_str(), (UINT32)when.size(), EditFont(S(12.5f), true), w, S(60), &lay);
            if (lay) dc->DrawTextLayout(D2D1::Point2F(x, y), lay.Get(), Brush(dc, p.sub));
            y += S(44);
            if (!roOcc.location.empty()) { DrawText(dc, roOcc.location, Font(S(12.5f)), D2D1::RectF(x, y, x + w, y + S(18)), p.text, true); y += S(24); }
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + S(5), y + S(9)), S(5), S(5)), Brush(dc, Hex(roOcc.color)));
            DrawText(dc, roOcc.calName + L" (" + T(L"abonniert", L"subscribed") + L")", Font(S(12)), D2D1::RectF(x + S(16), y, x + w, y + S(18)), p.sub, true);
            y += S(28);
            if (!roOcc.notes.empty()) {
                ComPtr<IDWriteTextLayout> nl;
                gfx.dw->CreateTextLayout(roOcc.notes.c_str(), (UINT32)std::min<size_t>(roOcc.notes.size(), 2000), EditFont(S(12), true), w, r.bottom - y - S(60), &nl);
                if (nl) { dc->PushAxisAlignedClip(D2D1::RectF(x, y, x + w, r.bottom - S(60)), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE); dc->DrawTextLayout(D2D1::Point2F(x, y), nl.Get(), Brush(dc, p.text)); dc->PopAxisAlignedClip(); }
            }
            eCancel = D2D1::RectF(r.right - S(18) - S(100), r.bottom - S(46), r.right - S(18), r.bottom - S(18));
            DrawPushButton(dc, eCancel, T(L"Schließen", L"Close"), false, hot(eCancel));
            eSave = eDelete = eAllDay = eCal = eAlert = eRepeat = {};
            return;
        }
        auto label = [&](const std::wstring& t) { DrawText(dc, t, Font(S(11), Weight::Semibold), D2D1::RectF(x, y, x + w, y + S(16)), p.sub, true); y += S(18); };
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(30)), fTitle, T(L"Neues Ereignis", L"New Event"), 14);
        y += S(38);
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(28)), fLoc, T(L"Ort", L"Location"), 12.5f);
        y += S(40);
        // all-day toggle
        eAllDay = D2D1::RectF(x, y, x + w, y + S(24));
        DrawText(dc, T(L"Ganztägig", L"All-day"), Font(S(12.5f)), eAllDay, p.text, true);
        D2D1_RECT_F sw = D2D1::RectF(eAllDay.right - S(38), eAllDay.top + S(2), eAllDay.right, eAllDay.bottom - S(2));
        dc->FillRoundedRectangle(D2D1::RoundedRect(sw, S(10), S(10)), Brush(dc, fAllDay ? Hex(0x34C759) : p.field));
        float kx = fAllDay ? sw.right - S(10) : sw.left + S(10);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (sw.top + sw.bottom) / 2), S(8.5f), S(8.5f)), Brush(dc, Hex(0xFFFFFF)));
        y += S(34);
        label(T(L"Datum", L"Date"));
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(28)), fDate, L"", 12.5f);
        y += S(36);
        if (!fAllDay) {
            label(T(L"Beginn \u2013 Ende", L"Starts \u2013 Ends"));
            float hw = (w - S(10)) / 2;
            DrawField(dc, D2D1::RectF(x, y, x + hw, y + S(28)), fStart, L"09:00", 12.5f);
            DrawField(dc, D2D1::RectF(x + hw + S(10), y, x + w, y + S(28)), fEnd, L"10:00", 12.5f);
            y += S(38);
        }
        auto row = [&](D2D1_RECT_F& rr, const std::wstring& l, const std::wstring& v) {
            rr = D2D1::RectF(x, y, x + w, y + S(28));
            if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(6), S(6)), Brush(dc, p.hover));
            DrawText(dc, l, Font(S(12.5f)), D2D1::RectF(rr.left + S(2), rr.top, rr.left + S(110), rr.bottom), p.text, true);
            DrawTextRight(dc, v + L"  \u203A", Font(S(12.5f)), D2D1::RectF(rr.left + S(100), rr.top, rr.right - S(4), rr.bottom), p.sub, true);
            y += S(32);
        };
        Cal* c = FindCal(fCal);
        row(eCal, T(L"Kalender", L"Calendar"), c ? c->name : L"");
        row(eAlert, T(L"Hinweis", L"Alert"), alertName(fAlert));
        row(eRepeat, T(L"Wiederholen", L"Repeat"), repeatName(fRepeat));
        y += S(4);
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(28)), fNotes, T(L"Notizen", L"Notes"), 12.5f);
        y += S(36);
        if (!editError.empty()) DrawText(dc, editError, Font(S(12)), D2D1::RectF(x, y, x + w, y + S(18)), Hex(0xFF3B30), true);
        eSave = D2D1::RectF(r.right - S(18) - S(100), r.bottom - S(46), r.right - S(18), r.bottom - S(18));
        eCancel = D2D1::RectF(eSave.left - S(8) - S(90), eSave.top, eSave.left - S(8), eSave.bottom);
        DrawPushButton(dc, eSave, T(L"Sichern", L"Save"), true, hot(eSave));
        DrawPushButton(dc, eCancel, T(L"Abbrechen", L"Cancel"), false, hot(eCancel));
        eDelete = editId.empty() ? D2D1_RECT_F{} : D2D1::RectF(x, eSave.top, x + S(80), eSave.bottom);
        if (!editId.empty()) DrawText(dc, T(L"Löschen", L"Delete"), Font(S(12.5f), Weight::Medium), eDelete, Hex(0xFF3B30), true);
    }

    static std::wstring alertName(int a) {
        if (a < 0) return T(L"Keiner", L"None");
        if (a == 0) return T(L"Zum Zeitpunkt", L"At time of event");
        if (a >= 60 * 24) return T(L"1 Tag vorher", L"1 day before");
        if (a >= 60) return TF(L"%s Std. vorher", L"%s hr before", std::to_wstring(a / 60));
        return TF(L"%s Min. vorher", L"%s min before", std::to_wstring(a));
    }
    static std::wstring repeatName(const std::wstring& r) {
        if (r.empty()) return T(L"Nie", L"Never");
        if (r.find(L"DAILY") != std::wstring::npos) return T(L"Täglich", L"Every Day");
        if (r.find(L"WEEKLY") != std::wstring::npos) return r.find(L"INTERVAL=2") != std::wstring::npos ? T(L"Alle 2 Wochen", L"Every 2 Weeks") : T(L"Wöchentlich", L"Every Week");
        if (r.find(L"MONTHLY") != std::wstring::npos) return T(L"Monatlich", L"Every Month");
        if (r.find(L"YEARLY") != std::wstring::npos) return T(L"Jährlich", L"Every Year");
        return T(L"Eigene", L"Custom");
    }

    void drawSubscribe(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, Rgba(0, 0, 0, 0.25f)));
        float W = S(460), H = S(250);
        D2D1_RECT_F box = RectF((b.left + b.right - W) / 2, b.top + S(40), W, H);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, p.border), 1.0f);
        float x = box.left + S(22), w = W - S(44), y = box.top + S(18);
        DrawText(dc, T(L"Kalender abonnieren", L"Subscribe to Calendar"), Font(S(15), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(22)), p.text, true);
        y += S(28);
        std::wstring help = T(L"Füge den ICS-Link aus Outlook, Google Kalender oder iCloud ein (beginnt mit https:// oder webcal://). Der Kalender wird alle 30 Minuten neu geladen und kann hier nur gelesen werden.",
                              L"Paste the ICS link from Outlook, Google Calendar or iCloud (starts with https:// or webcal://). The calendar is reloaded every 30 minutes and is read only here.");
        ComPtr<IDWriteTextLayout> lay;
        gfx.dw->CreateTextLayout(help.c_str(), (UINT32)help.size(), EditFont(S(12), true), w, S(60), &lay);
        if (lay) dc->DrawTextLayout(D2D1::Point2F(x, y), lay.Get(), Brush(dc, p.sub));
        y += S(56);
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(28)), sUrl, L"https://\u2026/calendar.ics", 12.5f);
        y += S(36);
        DrawField(dc, D2D1::RectF(x, y, x + w, y + S(28)), sName, T(L"Name (optional)", L"Name (optional)"), 12.5f);
        sOk = D2D1::RectF(box.right - S(22) - S(120), box.bottom - S(46), box.right - S(22), box.bottom - S(18));
        sCancel = D2D1::RectF(sOk.left - S(8) - S(100), sOk.top, sOk.left - S(8), sOk.bottom);
        bool valid = sUrl.text.rfind(L"https://", 0) == 0 || sUrl.text.rfind(L"webcal://", 0) == 0 || sUrl.text.rfind(L"http://", 0) == 0;
        DrawPushButton(dc, sOk, T(L"Abonnieren", L"Subscribe"), true, hot(sOk), valid);
        DrawPushButton(dc, sCancel, T(L"Abbrechen", L"Cancel"), false, hot(sCancel));
    }

    void subscribe() {
        std::wstring url = sUrl.text;
        while (!url.empty() && url.back() == L' ') url.pop_back();
        while (!url.empty() && url[0] == L' ') url.erase(0, 1);
        if (!(url.rfind(L"https://", 0) == 0 || url.rfind(L"webcal://", 0) == 0 || url.rfind(L"http://", 0) == 0)) return;
        int used = 0;
        for (auto& c : g_cals) if (!c.deleted) ++used;
        Cal c{store::NewId(), sName.text.empty() ? L"\u2026" : sName.text, url, L"", kColors[(used + 1) % 8], store::Now(), 0, 0, true};
        g_cals.push_back(c);
        Save();
        Fetch(c.id);
        subscribing = false;
        focus(nullptr);
    }

    std::wstring newCalId;
    void newCalendar() {
        int used = 0;
        for (auto& c : g_cals) if (!c.deleted) ++used;
        Cal c{store::NewId(), T(L"Neuer Kalender", L"New Calendar"), L"", L"", kColors[(used + 2) % 8], store::Now(), 0, 0, true};
        g_cals.push_back(c);
        Save();
    }

    void calMenu(const std::wstring& id, float px, float py) {
        Cal* c = FindCal(id);
        if (!c) return;
        std::vector<MenuItem> m;
        if (!c->url.empty()) {
            MenuItem rf; rf.text = T(L"Jetzt aktualisieren", L"Refresh Now");
            rf.action = [id] { Fetch(id); };
            m.push_back(rf);
            if (!c->status.empty()) { MenuItem st = MenuItem::Header(c->status); m.push_back(st); }
        }
        MenuItem ren; ren.text = T(L"Umbenennen …", L"Rename …");
        ren.action = [this, id] {
            subscribing = false;
            renaming = id;
            if (Cal* x = FindCal(id)) sName.set(x->name);
            focus(&sName);
            invalidate();
        };
        m.push_back(ren);
        MenuItem col; col.text = T(L"Farbe", L"Colour");
        // i18n-table: {de, en} pairs below are translated with T()
        const wchar_t* cn[8][2] = {{L"Rot", L"Red"}, {L"Orange", L"Orange"}, {L"Gelb", L"Yellow"}, {L"Grün", L"Green"}, {L"Blau", L"Blue"}, {L"Indigo", L"Indigo"}, {L"Lila", L"Purple"}, {L"Braun", L"Brown"}};
        for (int i = 0; i < 8; ++i) {
            MenuItem ci; ci.text = T(cn[i][0], cn[i][1]); ci.checked = c->color == kColors[i];
            uint32_t cv = kColors[i];
            ci.action = [this, id, cv] { if (Cal* x = FindCal(id)) { x->color = cv; x->modified = store::Now(); Save(); invalidate(); } };
            col.sub.push_back(ci);
        }
        m.push_back(col);
        if (c->url.empty()) {
            MenuItem def; def.text = T(L"Als Standard für neue Ereignisse", L"Default for New Events");
            def.checked = SettingS(L"calDefault", L"default") == id;
            def.action = [id] { SetSettingS(L"calDefault", id); };
            m.push_back(def);
        }
        if (id != L"default") {
            m.push_back(MenuItem::Sep());
            MenuItem del; del.text = c->url.empty() ? T(L"Kalender löschen", L"Delete Calendar") : T(L"Abonnement beenden", L"Unsubscribe");
            del.action = [this, id] {
                double now = store::Now();
                for (auto& e : g_events) if (e.cal == id && !e.deleted) { e.deleted = now; e.modified = now; }
                if (Cal* x = FindCal(id)) { x->deleted = now; x->modified = now; }
                undoValid = false;   // no undo into a calendar that is gone
                g_ics.erase(id);
                DeleteFileW(IcsPath(id).c_str());
                Save();
                invalidate();
            };
            m.push_back(del);
        }
        popup(m, px, py);
    }
    std::wstring renaming;

    void openOcc(const std::wstring& key) {
        double from = rangeStart() - 86400 * 40, to = rangeEnd() + 86400 * 40;
        for (auto& o : Between(from, to))
            if (o.key == key) { startEdit(o); return; }
    }

    void down(float px, float py, int button) override {
        if (!dragKey.empty()) endDrag(false);   // a second button during a drag cancels it
        if (createArmed) { createArmed = creating = false; }
        // A double click acts on what the first press hit: that press may have opened or closed the
        // editor or switched the month, so the same pixel can now be another day.
        if (clicks >= 2 && button == 0 && pressValid) {
            pressValid = false;
            doubleDone = true;
            if (!pressOcc) startNew(pressDay, pressHour);   // an event opened on the first click already
            return;
        }
        if (clicks >= 3 && button == 0 && doubleDone) return;   // a triple click: the double click did it all
        doubleDone = false;
        pressValid = false;
        if (quick) {   // a click outside the card closes it, like a popover
            if (PtIn(quickRc, px, py)) { focus(&fQuick); return; }
            quick = false;
            focus(nullptr);
            invalidate();
            if (PtIn(addBtn, px, py)) return;
        }
        if (subscribing) {
            D2D1_RECT_F b = body();
            float W = S(460);
            D2D1_RECT_F box = RectF((b.left + b.right - W) / 2, b.top + S(40), W, S(250));
            if (PtIn(sOk, px, py)) { subscribe(); return; }
            if (PtIn(sCancel, px, py) || !PtIn(box, px, py)) { subscribing = false; focus(nullptr); return; }
            if (PtIn(sUrl.box, px, py) || (py > sUrl.box.top - S(4) && py < sUrl.box.bottom + S(4))) { focus(&sUrl); return; }
            if (py > sName.box.top - S(4) && py < sName.box.bottom + S(4)) { focus(&sName); return; }
            return;
        }
        if (!renaming.empty()) { finishRename(true); }
        int v = SegmentAt(viewSeg, 3, px, py);
        if (v >= 0) { view = v; weekScroll = -1; return; }
        if (PtIn(todayBtn, px, py)) { shownDay = selDay = DayStart(store::Now()); weekScroll = -1; return; }
        if (PtIn(prevBtn, px, py)) { step(-1); return; }
        if (PtIn(nextBtn, px, py)) { step(1); return; }
        if (PtIn(addBtn, px, py)) { editing = false; quick = true; fQuick.set(L""); focus(&fQuick); invalidate(); return; }
        if (PtIn(subBtn, px, py)) { subscribing = true; editing = false; sUrl.set(L""); sName.set(L""); focus(&sUrl); return; }
        if (PtIn(newCalBtn, px, py)) { newCalendar(); return; }
        for (auto& h : miniHits) if (PtIn(h.r, px, py)) { selDay = h.day; shownDay = h.day; return; }
        for (auto& c : calHits)
            if (PtIn(c.first, px, py)) {
                if (button == 1) { calMenu(c.second, px, py); return; }
                if (Cal* x = FindCal(c.second)) { x->visible = !x->visible; x->modified = store::Now(); Save(); }
                return;
            }
        if (editing) {
            D2D1_RECT_F er = D2D1::RectF(body().right - S(320), body().top, body().right, body().bottom);
            if (PtIn(er, px, py)) { editorDown(px, py); return; }
        }
        for (auto& h : occHits)
            if (PtIn(h.r, px, py)) {
                selKey = h.key;
                selDay = DayStart(h.day);
                if (button == 0 && clicks < 2) { pressValid = true; pressOcc = true; }
                if (button == 0 && clicks < 2) {
                    double t = 0;
                    if (Ev* e = draggable(h.key); e && (view == 2 || pointerTime(px, py, t))) {   // opened on release, moved on drag
                        dragKey = h.key;
                        dragId = e->id;
                        dragGrab = t - e->start;
                        dragDur = e->end - e->start;
                        dragNew = dragOrig = e->start;
                        dragX = px;
                        dragY = py;
                        dragMoving = false;
                        dragResize = onBottomEdge(h.r, px, py);
                        dragGrabDay = DayStart(h.day);
                        dragPointDay = dragGrabDay;
                        if (view == 2)
                            for (auto& d : dayHits)
                                if (d.key.empty() && PtIn(d.r, px, py)) dragGrabDay = DayStart(d.day);   // the chip's own day
                        if (!g.headless) SetCapture(hwnd);
                        return;
                    }
                }
                if (clicks >= 2 || button == 0) openOcc(h.key);
                if (button == 1) occMenu(h.key, px, py);
                return;
            }
        for (auto& h : dayHits)
            if (PtIn(h.r, px, py)) {
                selDay = h.day;
                selKey.clear();
                if (button == 0 && clicks < 2) {
                    pressValid = true;
                    pressOcc = false;
                    pressDay = h.day;
                    pressHour = h.key == L"#grid" ? std::clamp((int)((py - gridY0) / gridHour), 0, 23) : view == 2 ? 9 : -1;
                }
                if (editing && clicks < 2) { editing = false; focus(nullptr); }
                double t;
                if (h.key == L"#grid" && button == 0 && clicks < 2 && pointerTime(px, py, t)) {
                    createArmed = true;
                    creating = false;
                    createDay = DayStart(h.day);
                    createA = createB = std::min(Snap15(t), AddDays(createDay, 1) - 900);   // 23:55 does not round into tomorrow
                    createX = px;
                    createY = py;
                    if (!g.headless) SetCapture(hwnd);
                }
                // (a double click is handled at the top of down(), on the day its first press hit)
                if (view == 2 && clicks < 2 && button == 0 && (Lt(h.day).wMonth != Lt(shownDay).wMonth)) shownDay = h.day;
                return;
            }
    }

    void occMenu(const std::wstring& key, float px, float py) {
        std::vector<MenuItem> m;
        double from = rangeStart() - 86400 * 40, to = rangeEnd() + 86400 * 40;
        for (auto& o : Between(from, to)) {
            if (o.key != key) continue;
            MenuItem op; op.text = T(L"Informationen", L"Get Info");
            Occ copy = o;
            op.action = [this, copy] { startEdit(copy); invalidate(); };
            m.push_back(op);
            if (!o.readOnly) {
                MenuItem dup; dup.text = T(L"Duplizieren", L"Duplicate");
                std::wstring id = o.eventId;
                dup.action = [this, id] { if (Ev* e = FindEv(id)) { Ev n = *e; n.id = store::NewId(); n.modified = store::Now(); g_events.push_back(n); remember(n, true); Save(); invalidate(); } };
                m.push_back(dup);
                m.push_back(MenuItem::Sep());
                MenuItem del; del.text = T(L"Löschen", L"Delete");
                del.action = [this, id] { if (Ev* e = FindEv(id)) { remember(*e); e->deleted = e->modified = store::Now(); Save(); editing = false; invalidate(); } };
                m.push_back(del);
            }
            break;
        }
        if (!m.empty()) popup(m, px, py);
    }

    void editorDown(float px, float py) {
        if (editReadOnly()) { if (PtIn(eCancel, px, py)) { editing = false; roOcc = Occ(); } return; }
        for (TextEdit* t : {&fTitle, &fLoc, &fDate, &fStart, &fEnd, &fNotes})
            if (PtIn(D2D1::RectF(t->box.left - S(10), t->box.top, t->box.right + S(8), t->box.bottom), px, py)) { focus(t); return; }
        if (PtIn(eAllDay, px, py)) { fAllDay = !fAllDay; return; }
        if (PtIn(eSave, px, py)) { saveEdit(); return; }
        if (PtIn(eCancel, px, py)) { editing = false; focus(nullptr); return; }
        if (PtIn(eDelete, px, py)) {
            if (Ev* e = FindEv(editId)) { remember(*e); e->deleted = e->modified = store::Now(); Save(); }
            editing = false;
            focus(nullptr);
            return;
        }
        if (PtIn(eCal, px, py)) {
            std::vector<MenuItem> m;
            for (auto& c : g_cals) {
                if (c.deleted || !c.url.empty()) continue;
                MenuItem i; i.text = c.name; i.checked = c.id == fCal;
                std::wstring id = c.id;
                i.action = [this, id] { fCal = id; invalidate(); };
                m.push_back(i);
            }
            popup(m, px, py);
            return;
        }
        if (PtIn(eAlert, px, py)) {
            std::vector<MenuItem> m;
            for (int a : {-1, 0, 5, 10, 15, 30, 60, 120, 1440}) {
                MenuItem i; i.text = alertName(a); i.checked = a == fAlert;
                i.action = [this, a] { fAlert = a; invalidate(); };
                m.push_back(i);
            }
            popup(m, px, py);
            return;
        }
        if (PtIn(eRepeat, px, py)) {
            std::vector<MenuItem> m;
            for (const wchar_t* r : {L"", L"FREQ=DAILY", L"FREQ=WEEKLY", L"FREQ=WEEKLY;INTERVAL=2", L"FREQ=MONTHLY", L"FREQ=YEARLY"}) {
                MenuItem i; i.text = repeatName(r); i.checked = fRepeat == r;
                std::wstring rr = r;
                i.action = [this, rr] { fRepeat = rr; invalidate(); };
                m.push_back(i);
            }
            popup(m, px, py);
            return;
        }
        focus(nullptr);
    }

    void finishRename(bool keep) {
        if (keep && !sName.text.empty()) if (Cal* c = FindCal(renaming)) { c->name = sName.text; c->modified = store::Now(); Save(); }
        renaming.clear();
        if (focused == &sName) focus(nullptr);
    }

    void wheel(float delta) override {
        if (view != 2) weekScroll -= delta * S(60);
        else step(delta > 0 ? -1 : 1);
    }

    bool keyDown(UINT vk) override {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (!dragKey.empty() && vk == VK_ESCAPE) { endDrag(false); return true; }
        if (createArmed && vk == VK_ESCAPE) { createArmed = creating = false; invalidate(); return true; }
        if (quick) {
            if (vk == VK_ESCAPE) { quick = false; focus(nullptr); invalidate(); return true; }
            if (vk == VK_RETURN) { commitQuick(); return true; }
            return false;
        }
        if (subscribing) {
            if (vk == VK_ESCAPE) { subscribing = false; focus(nullptr); return true; }
            if (vk == VK_RETURN) { subscribe(); return true; }
            if (vk == VK_TAB) { focus(focused == &sUrl ? &sName : &sUrl); return true; }
            return false;
        }
        if (!renaming.empty()) {
            if (vk == VK_RETURN) { finishRename(true); return true; }
            if (vk == VK_ESCAPE) { finishRename(false); return true; }
            return false;
        }
        if (editing) {
            if (vk == VK_ESCAPE) { editing = false; focus(nullptr); return true; }
            if (vk == VK_RETURN && !editReadOnly()) { saveEdit(); return true; }
            if (vk == VK_TAB) {
                std::vector<TextEdit*> order = {&fTitle, &fLoc, &fDate};
                if (!fAllDay) { order.push_back(&fStart); order.push_back(&fEnd); }
                order.push_back(&fNotes);
                auto it = std::find(order.begin(), order.end(), focused);
                size_t i = it == order.end() ? 0 : (it - order.begin() + 1) % order.size();
                focus(order[i]);
                return true;
            }
            return false;
        }
        if (ctrl && vk == 'Z') { if (dragKey.empty() && !createArmed) undo(); return true; }
        if (ctrl && vk == 'N') { startNew(selDay, 9); return true; }
        if (ctrl && vk == 'D') { duplicateSelected(); return true; }
        if (ctrl && vk == 'T') { shownDay = selDay = DayStart(store::Now()); return true; }
        if (ctrl && (vk == '1' || vk == '2' || vk == '3')) { view = (int)(vk - '1'); weekScroll = -1; return true; }
        if (vk == VK_LEFT) { step(-1); return true; }
        if (vk == VK_RIGHT) { step(1); return true; }
        if ((vk == VK_DELETE || vk == VK_BACK) && !selKey.empty()) {
            std::wstring id = selKey.substr(0, selKey.find(L'@'));
            if (Ev* e = FindEv(id)) { remember(*e); e->deleted = e->modified = store::Now(); Save(); selKey.clear(); }
            return true;
        }
        return false;
    }
};

static void RefreshApp() { if (g_app) g_app->invalidate(); }

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new CalendarApp();
    g_app->openApp();
    if (arg.size() == 10 && arg[4] == L'-') {
        int y = _wtoi(arg.substr(0, 4).c_str()), m = _wtoi(arg.substr(5, 2).c_str()), d = _wtoi(arg.substr(8, 2).c_str());
        g_app->shownDay = g_app->selDay = Mk(y, m, d);
        if (g_app->view == 2) g_app->view = 0;
        g_app->weekScroll = -1;
    } else if (!arg.empty()) {
        Load();
        if (Ev* e = FindEv(arg)) { g_app->shownDay = g_app->selDay = DayStart(e->start); }
    }
    g_app->invalidate();
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new CalendarApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    if (op == L"monthdragtest") {   // month view: drag the first own event one week down
        g_app->openApp();
        g_app->view = 2;
        // "last": the last chip of a multi-day event (its later day is grabbed)
        std::vector<CalendarApp::Hit> hits = g_app->occHits;
        if (rest == L"last") std::reverse(hits.begin(), hits.end());
        for (auto& h : hits) {
            Ev* e = g_app->draggable(h.key);
            if (!e) continue;
            if (rest == L"last" && e->end - e->start < 2 * 86400) continue;
            const CalendarApp::Hit* from = nullptr;
            for (auto& d : g_app->dayHits) if (d.key.empty() && PtIn(d.r, (h.r.left + h.r.right) / 2, (h.r.top + h.r.bottom) / 2)) from = &d;
            if (!from) continue;
            float cx = (h.r.left + h.r.right) / 2, cy = (h.r.top + h.r.bottom) / 2, rowH = from->r.bottom - from->r.top;
            std::wstring id = e->id;
            double before = e->start;
            g_app->down(cx, cy, 0);
            g_app->move(cx, cy + rowH / 2);
            g_app->move(cx, cy + rowH);
            g_app->up(cx, cy + rowH, 0);
            Ev* after = FindEv(id);
            Log(L"calendar monthdragtest: %s -> %s, ends %s", store::LongDate(before, true).c_str(), after ? store::LongDate(after->start, true).c_str() : L"?",
                after ? store::LongDate(after->end, true).c_str() : L"?");
            return;
        }
        Log(L"calendar monthdragtest: no draggable event");
        return;
    }
    if (op == L"dbltest") {   // a real double click (press, release, WM_LBUTTONDBLCLK) on an empty day cell opens a new event
        g_app->openApp();
        g_app->editing = false;
        for (auto& d : g_app->dayHits) {
            if (d.key.empty() || d.key == L"#grid") {
                float x = (d.r.left + d.r.right) / 2, y = d.r.bottom - S(6);
                g_app->onMouseDown(x, y, 0);
                g_app->onMouseUp(x, y, 0);
                g_app->onDoubleClick(x, y);
                g_app->onMouseUp(x, y, 0);
                std::wstring after2 = g_app->fDate.text;
                g_app->onMouseDown(x, y, 0);   // a third press on the same spot (a triple click) changes nothing
                g_app->onMouseUp(x, y, 0);
                Log(L"calendar dbltest: editing=%d date=%s, after a third press %s", g_app->editing ? 1 : 0, after2.c_str(), g_app->fDate.text.c_str());
                return;
            }
        }
        return;
    }
    if (op == L"undotest") {   // delete, move and duplicate the first own event on screen, each taken back with Ctrl+Z
        g_app->openApp();
        Ev* e = nullptr;
        for (auto& h : g_app->occHits) if ((e = g_app->draggable(h.key))) { g_app->selKey = h.key; break; }
        if (!e) { Log(L"calendar undotest: nothing on screen"); return; }
        std::wstring id = e->id, title = e->title;
        double start = e->start;
        int fails = 0;
        auto count = [&] { int n = 0; for (auto& x : g_events) if (!x.deleted && x.title == title) ++n; return n; };
        int n0 = count();
        g_app->keyDown(VK_DELETE);
        if (count() != n0 - 1) ++fails;
        g_app->undo();   // what Ctrl+Z calls
        if (count() != n0 || !FindEv(id) || FindEv(id)->deleted || FindEv(id)->start != start) ++fails;
        if (Ev* x = FindEv(id)) {   // a drag one hour later, as the mouse ends it
            g_app->dragKey = id + L"@" + std::to_wstring((long long)start);
            g_app->dragId = id;
            g_app->dragMoving = true;
            g_app->dragNew = start + 3600;
            g_app->dragDur = x->end - x->start;
            g_app->endDrag(true);
        }
        if (!FindEv(id) || FindEv(id)->start != start + 3600) ++fails;
        g_app->undo();
        if (!FindEv(id) || FindEv(id)->start != start) ++fails;
        g_app->selKey = id + L"@" + std::to_wstring((long long)start);
        g_app->duplicateSelected();
        if (count() != n0 + 1) ++fails;
        g_app->undo();
        if (count() != n0) ++fails;
        if (g_app->undo()) ++fails;   // one step only
        Log(L"calendar undotest: %d of 7 failed (%d events titled like it)", fails, count());
        return;
    }
    if (op == L"duptest") {   // select the first event on screen, Ctrl+D, count events with its title
        g_app->openApp();
        if (g_app->occHits.empty()) { Log(L"calendar duptest: nothing on screen"); return; }
        g_app->selKey = g_app->occHits[0].key;
        g_app->duplicateSelected();
        Ev* e = FindEv(g_app->selKey.substr(0, g_app->selKey.find(L'@')));
        int n = 0;
        for (auto& x : g_events) if (!x.deleted && e && x.title == e->title && x.start == e->start) ++n;
        Log(L"calendar duptest: %d at the same time", n);
        return;
    }
    if (op == L"createtest") {   // week view: drag on the empty grid from 14:00 to 15:30 on the second day; the editor opens with that time
        g_app->openApp();
        const CalendarApp::Hit* col = nullptr;
        int n = 0;
        for (auto& d : g_app->dayHits) if (d.key == L"#grid" && n++ == 1) col = &d;
        if (!col) { Log(L"calendar createtest: no grid"); return; }
        float x = (col->r.left + col->r.right) / 2, y1 = g_app->gridY0 + 14 * g_app->gridHour, y2 = g_app->gridY0 + 15.5f * g_app->gridHour;
        g_app->down(x, y1 + 1, 0);
        g_app->move(x, (y1 + y2) / 2);
        g_app->move(x, y2);
        g_app->up(x, y2, 0);
        Log(L"calendar createtest: editing=%d date=%s %s-%s", g_app->editing ? 1 : 0, g_app->fDate.text.c_str(), g_app->fStart.text.c_str(), g_app->fEnd.text.c_str());
        return;
    }
    if (op == L"resizetest") {   // drag the first own event's bottom edge 1.5 hours down
        g_app->openApp();
        for (auto& h : g_app->occHits) {
            Ev* e = g_app->draggable(h.key);
            if (!e) continue;
            float cx = (h.r.left + h.r.right) / 2, cy = h.r.bottom - S(2);
            std::wstring id = e->id;
            double before = e->end;
            g_app->down(cx, cy, 0);
            g_app->move(cx, cy + 1.5f * g_app->gridHour);
            g_app->up(cx, cy + 1.5f * g_app->gridHour, 0);
            Ev* after = FindEv(id);
            Log(L"calendar resizetest: end %s -> %s", store::TimeText(before).c_str(), after ? store::TimeText(after->end).c_str() : L"?");
            return;
        }
        return;
    }
    if (op == L"dragtest") {   // drag the first own event one column right and 2 hours down; logs before and after
        g_app->openApp();
        for (auto& h : g_app->occHits) {
            Ev* e = g_app->draggable(h.key);
            if (!e) continue;
            float cx = (h.r.left + h.r.right) / 2, cy = h.r.top + std::min(S(8), (h.r.bottom - h.r.top) / 2);
            float cw = 0;
            for (auto& d : g_app->dayHits) if (d.key == L"#grid") { cw = d.r.right - d.r.left; break; }
            double before = e->start;
            std::wstring id = e->id;
            g_app->down(cx, cy, 0);
            g_app->move(cx + cw / 2, cy + g_app->gridHour);
            g_app->move(cx + cw, cy + 2 * g_app->gridHour);
            g_app->up(cx + cw, cy + 2 * g_app->gridHour, 0);
            Ev* after = FindEv(id);
            Log(L"calendar dragtest: %s -> %s (%.0f h later)", store::LongDate(before, true).c_str(), after ? store::LongDate(after->start, true).c_str() : L"?",
                after ? (after->start - before) / 3600.0 : 0.0);
            return;
        }
        Log(L"calendar dragtest: no draggable event");
        return;
    }
    if (op == L"quickshow" || op == L"quickadd") {   // the quick event card with a text; quickadd also presses Return
        Open(L"");
        g_app->quick = true;
        g_app->fQuick.set(rest);
        g_app->focus(&g_app->fQuick);
        if (op == L"quickadd") g_app->commitQuick();
        g_app->invalidate();
        return;
    }
    if (op == L"quicktest") {   // the Spotlight parser, against a fixed "now": Monday 21 Dec 2026, 05:00
        double now = Mk(2026, 12, 21, 5, 0);
        struct C { const wchar_t* in; const wchar_t* title; int y, m, d, h, mi; };   // h = -1: all day; y = 0: refused
        static const C cases[] = {
            {L"morgen 10:00 Zahnarzt", L"Zahnarzt", 2026, 12, 22, 10, 0},
            {L"Zahnarzt morgen um 10 Uhr", L"Zahnarzt", 2026, 12, 22, 10, 0},
            {L"Freitag 14 Uhr Team", L"Team", 2026, 12, 25, 14, 0},
            {L"24.12. Weihnachten", L"Weihnachten", 2026, 12, 24, -1, 0},
            {L"Silvester 31.12.2026", L"Silvester", 2026, 12, 31, -1, 0},
            {L"today 3pm Call", L"Call", 2026, 12, 21, 15, 0},
            {L"Lunch tomorrow at 12:30", L"Lunch", 2026, 12, 22, 12, 30},
            {L"um 4:30 Laufen", L"Laufen", 2026, 12, 22, 4, 30},
            {L"Laufen 18.15", L"Laufen", 2026, 12, 21, 18, 15},
            {L"Monday 9am Standup", L"Standup", 2026, 12, 28, 9, 0},
            {L"am Montag Standup", L"Standup", 2026, 12, 28, -1, 0},
            {L"10.03. Geburtstag", L"Geburtstag", 2027, 3, 10, -1, 0},
            {L"Team meeting 10uhr", L"Team meeting", 2026, 12, 21, 10, 0},
            {L"Zahnarzt", L"", 0, 0, 0, 0, 0},
            {L"morgen 10:00", L"", 0, 0, 0, 0, 0},
            {L"31.02. Fehler", L"", 0, 0, 0, 0, 0},
            {L"Raum 10 buchen", L"", 0, 0, 0, 0, 0},
            {L"13pm Test", L"", 0, 0, 0, 0, 0},
            {L"morgen 10:00 Uhr Zahnarzt", L"Zahnarzt", 2026, 12, 22, 10, 0},
            {L"today 3:30 pm Call", L"Call", 2026, 12, 21, 15, 30},
            {L"morgen um 10 Uhr, Zahnarzt", L"Zahnarzt", 2026, 12, 22, 10, 0},
            {L"24.12.26 Weihnachten", L"Weihnachten", 2026, 12, 24, -1, 0},
            {L"morgen 1.5 Liter Milch", L"1.5 Liter Milch", 2026, 12, 22, -1, 0},
            {L"12am Backup", L"Backup", 2026, 12, 22, 0, 0},
            {L"12pm Lunch", L"Lunch", 2026, 12, 21, 12, 0},
            {L"Meeting 14:00 am Freitag", L"Meeting", 2026, 12, 25, 14, 0},
            {L"12:00 am Montag Essen", L"Essen", 2026, 12, 28, 12, 0},
            {L"Update 3.12.1 morgen", L"Update 3.12.1", 2026, 12, 22, -1, 0},
            {L"Release 3.12.10 morgen", L"Release 3.12.10", 2026, 12, 22, -1, 0},
            {L"Dentist 9 am tomorrow", L"Dentist", 2026, 12, 22, 9, 0},
            {L"Call 12:30 am Monday", L"Call", 2026, 12, 28, 0, 30},
            {L"14:00 pm Test", L"pm Test", 2026, 12, 21, 14, 0},
        };
        int bad = 0;
        for (auto& c : cases) {
            std::wstring t;
            double s = 0, e = 0;
            bool ad = false;
            bool ok = ParseQuick(c.in, t, s, e, ad, now);
            bool good;
            if (c.y == 0) good = !ok;
            else {
                SYSTEMTIME st = Lt(s);
                good = ok && t == c.title && st.wYear == c.y && st.wMonth == c.m && st.wDay == c.d &&
                       (c.h < 0 ? ad && e - s >= 23 * 3600 : !ad && st.wHour == c.h && st.wMinute == c.mi && e - s == 3600);
            }
            if (!good) { ++bad; Log(L"calendar quicktest: \"%s\" -> %d \"%s\" %s", c.in, ok ? 1 : 0, t.c_str(), store::LongDate(s, !ad).c_str()); }
        }
        Log(L"calendar quicktest: %d of %d failed", bad, (int)std::size(cases));
        return;
    }
    if (op == L"demo") {
        Load();
        double today = DayStart(store::Now()), now = store::Now();
        g_cals.push_back(Cal{L"work", T(L"Arbeit", L"Work"), L"", L"", 0xFF9F0A, now, 0, 0, true});
        auto add = [&](const std::wstring& cal, const std::wstring& t, double s, double e, bool allDay, const std::wstring& loc = L"", const std::wstring& rr = L"") {
            Ev ev; ev.id = store::NewId(); ev.cal = cal; ev.title = t; ev.start = s; ev.end = e; ev.allDay = allDay; ev.location = loc; ev.rrule = rr; ev.modified = now;
            g_events.push_back(ev);
        };
        double ws0 = WeekStart(today);
        add(L"work", T(L"Team-Meeting", L"Team Meeting"), AddDays(ws0, 0) + 9.5 * 3600, AddDays(ws0, 0) + 10.5 * 3600, false, T(L"Raum 4", L"Room 4"), L"FREQ=WEEKLY");
        add(L"default", T(L"Mittagessen mit Lea", L"Lunch with Lea"), today + 12 * 3600, today + 13 * 3600, false, L"Café Central");
        add(L"work", T(L"Release QuasarOS 3.0", L"QuasarOS 3.0 release"), AddDays(today, 1) + 14 * 3600, AddDays(today, 1) + 15.5 * 3600, false);
        add(L"default", T(L"Weihnachten", L"Christmas"), Mk(Lt(today).wYear, 12, 24), Mk(Lt(today).wYear, 12, 27), true);
        add(L"default", T(L"Sport", L"Workout"), today + 18 * 3600, today + 19 * 3600, false, L"", L"FREQ=WEEKLY;BYDAY=MO,WE,FR");
        add(L"work", T(L"Zahnarzt", L"Dentist"), AddDays(today, 3) + 8 * 3600, AddDays(today, 3) + 8.75 * 3600, false);
        // a subscription from a fixed ICS text (no network)
        std::string ics =
            "BEGIN:VCALENDAR\r\nX-WR-CALNAME:Feiertage\r\nBEGIN:VEVENT\r\nUID:a1\r\nDTSTART;VALUE=DATE:20261231\r\nDTEND;VALUE=DATE:20270101\r\nSUMMARY:Silvester\r\nEND:VEVENT\r\n"
            "BEGIN:VEVENT\r\nUID:a2\r\nDTSTART:20261201T170000Z\r\nDTEND:20261201T180000Z\r\nRRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=8\r\nSUMMARY:Chor\\, Probe\r\nLOCATION:Kirche\r\n"
            "BEGIN:VALARM\r\nTRIGGER:-PT15M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
        Cal sub{L"sub", L"Feiertage", L"https://example.invalid/feiertage.ics", L"", 0x34C759, now, 0, now, true};
        g_cals.push_back(sub);
        g_ics[L"sub"] = ParseIcs(ics);
        g_app->openApp();
    } else if (op == L"view") { g_app->openApp(); g_app->view = std::clamp(_wtoi(rest.c_str()), 0, 2); g_app->weekScroll = -1; }
    else if (op == L"new") { g_app->openApp(); g_app->startNew(g_app->selDay, 15); for (wchar_t c : rest) g_app->fTitle.chr(c); }
    else if (op == L"subscribe") { g_app->openApp(); g_app->subscribing = true; g_app->sUrl.set(rest); g_app->focus(&g_app->sUrl); }
    else if (op == L"selftest") {
        // repeating rules
        int bad = 0;
        auto count = [](const std::wstring& rr, double s) { int n = 0; Expand(s, s + 3600, rr, {}, s - 1, s + 400 * 86400.0, [&](double) { ++n; }); return n; };
        double s = Mk(2026, 1, 5, 10);   // Monday
        if (count(L"FREQ=WEEKLY;COUNT=10", s) != 10) { ++bad; Log(L"cal selftest: weekly count"); }
        if (count(L"FREQ=WEEKLY;BYDAY=MO,WE,FR;COUNT=9", s) != 9) { ++bad; Log(L"cal selftest: byday count"); }
        if (count(L"FREQ=DAILY;INTERVAL=2;COUNT=5", s) != 5) { ++bad; Log(L"cal selftest: daily interval"); }
        if (count(L"FREQ=MONTHLY;BYDAY=-1FR;COUNT=3", s) != 3) { ++bad; Log(L"cal selftest: last friday"); }
        int last = 0;
        Expand(s, s + 3600, L"FREQ=MONTHLY;BYDAY=-1FR;COUNT=1", {}, s - 1, s + 90 * 86400.0, [&](double t) { last = Lt(t).wDay; });
        if (last != 30) { ++bad; Log(L"cal selftest: last friday of Jan 2026 = %d", last); }
        int n = 0;
        Expand(s, s + 3600, L"FREQ=YEARLY", {}, s - 1, s + 3 * 366 * 86400.0, [&](double) { ++n; });
        if (n != 4) { ++bad; Log(L"cal selftest: yearly %d", n); }
        auto ev = ParseIcs("BEGIN:VEVENT\r\nDTSTART:20261220T090000Z\r\nDURATION:PT1H30M\r\nSUMMARY:A\\nB\r\n LONG\r\nEND:VEVENT\r\n");
        if (ev.size() != 1 || std::fabs(ev[0].end - ev[0].start - 5400) > 1 || ev[0].title != L"A\nBLONG") { ++bad; Log(L"cal selftest: ics parse"); }
        Log(L"cal selftest: %d failed", bad);
    }
    g_app->invalidate();
}

} // namespace q::calendar
