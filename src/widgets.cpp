// QuasarOS - desktop widgets like macOS: clock, calendar, battery, note, music, system and
// weather, drawn on the macOS desktop (macdesk.cpp). "Edit Widgets…" opens a gallery at the
// bottom of the screen; a click there adds a widget, widgets are moved by dragging and removed with
// the minus button while the gallery is open. When app windows are in front, the widgets fade to
// a quiet monochrome look; a click on the desktop brings the colour back.
// Saved in widgets.ini in the data folder. Weather: Open-Meteo (no account), only the city the
// user typed is sent.
#include "shell.h"
#include "popup.h"
#include "textfield.h"
#include "ai.h"
#include "glass.h"
#include "widgetkit.h"
#include "iconstyle.h"
#include <thread>
#include <atomic>

namespace q {

namespace media {
struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };
void SetPolling(bool on);
Info Get();
void Command(int c);
}
bool WebGet(const std::wstring& url, std::string& out);
namespace macdesk { void Refresh(); bool Active(); }

namespace {

enum WType { wClock, wCalendar, wBattery, wNote, wMusic, wSystem, wWeather, wTypes };

struct Widget {
    int type = 0;
    bool wide = false;
    float x = 0, y = 0;          // screen position (top left)
    std::wstring text;           // note text
};

std::vector<Widget> g_w;
bool g_loaded = false;
bool g_editing = false;          // gallery open
int g_drag = -1, g_editNote = -1;
POINT g_dragFrom{};
float g_dragX0 = 0, g_dragY0 = 0;
bool g_dragMoved = false;
TextField g_noteEdit;
bool g_cityEdit = false;
TextField g_cityField;

// weather
using Weather = wk::Weather;
Weather g_weather;

// system
double g_cpu = 0;
FILETIME g_idle0{}, g_kern0{}, g_user0{};

float WS() { return S(158); }
float WW(const Widget& w) { return w.wide ? S(338) : WS(); }

std::wstring IniPath() { return g.dataDir + L"\\widgets.ini"; }

void Save() {
    KeyFile k;
    k.seti(L"count", (int)g_w.size());
    for (size_t i = 0; i < g_w.size(); ++i) {
        auto& w = g_w[i];
        wchar_t b[96];
        swprintf_s(b, L"%d,%d,%d,%d", w.type, w.wide ? 1 : 0, (int)w.x, (int)w.y);
        k.set(L"w" + std::to_wstring(i), b);
        if (w.type == wNote) {
            std::wstring t;
            for (wchar_t c : w.text) { if (c == L'\n') t += L"\\n"; else if (c == L'\\') t += L"\\\\"; else t += c; }
            k.set(L"note" + std::to_wstring(i), t);
        }
    }
    k.save(IniPath());
}

void Load() {
    if (g_loaded) return;
    g_loaded = true;
    KeyFile k;
    if (!k.load(IniPath())) {
        // First start: clock and calendar at the top left, like a fresh Mac.
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        g_w.push_back({wClock, false, (float)wa.left + S(24), (float)wa.top + S(20), L""});
        g_w.push_back({wCalendar, false, (float)wa.left + S(24) + WS() + S(16), (float)wa.top + S(20), L""});
        g_w.push_back({wWeather, true, (float)wa.left + S(24), (float)wa.top + S(20) + WS() + S(16), L""});
        Save();
        return;
    }
    int n = k.geti(L"count", 0);
    for (int i = 0; i < n && i < 40; ++i) {
        Widget w;
        int t = 0, wide = 0, x = 0, y = 0;
        if (swscanf_s(k.get(L"w" + std::to_wstring(i), L"").c_str(), L"%d,%d,%d,%d", &t, &wide, &x, &y) != 4) continue;
        if (t < 0 || t >= wk::kFirstExtra + 50) continue;
        w.type = t; w.wide = wide != 0; w.x = (float)x; w.y = (float)y;
        std::wstring s = k.get(L"note" + std::to_wstring(i), L"");
        for (size_t j = 0; j < s.size(); ++j) {
            if (s[j] == L'\\' && j + 1 < s.size()) { w.text += s[j + 1] == L'n' ? L'\n' : s[j + 1]; ++j; }
            else w.text += s[j];
        }
        g_w.push_back(w);
    }
}

// Quiet look while app windows are in front (macOS dims the widgets then).
bool Dimmed() {
    if (g_editing) return false;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (IsOwnWindow(fg)) return false;
    wchar_t cls[32] = L"";
    GetClassNameW(fg, cls, 32);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return false;
    return !IsIconic(fg);
}

std::wstring WeatherText(int code) {
    if (code == 0) return T(L"Klar", L"Clear");
    if (code <= 2) return T(L"Leicht bewölkt", L"Partly Cloudy");
    if (code == 3) return T(L"Bewölkt", L"Cloudy");
    if (code == 45 || code == 48) return T(L"Nebel", L"Fog");
    if (code >= 51 && code <= 67) return T(L"Regen", L"Rain");
    if (code >= 71 && code <= 77) return T(L"Schnee", L"Snow");
    if (code >= 80 && code <= 82) return T(L"Schauer", L"Showers");
    if (code >= 85 && code <= 86) return T(L"Schneeschauer", L"Snow Showers");
    if (code >= 95) return T(L"Gewitter", L"Thunderstorm");
    return L"";
}

std::string UrlEncode(const std::wstring& s) {
    std::string u = WideToUtf8(s), r;
    for (unsigned char c : u) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.') r += (char)c;
        else { char b[4]; sprintf_s(b, "%%%02X", c); r += b; }
    }
    return r;
}

double JsonNum(const std::string& j, const std::string& key, size_t from = 0) {
    size_t p = j.find("\"" + key + "\"", from);
    if (p == std::string::npos) return NAN;
    p = j.find(':', p);
    if (p == std::string::npos) return NAN;
    ++p;
    while (p < j.size() && (j[p] == ' ' || j[p] == '[')) ++p;
    return atof(j.c_str() + p);
}

// The values of a JSON array "key":[...] after position from (as raw text tokens).
std::vector<std::string> JsonArr(const std::string& j, const std::string& key, size_t from) {
    std::vector<std::string> out;
    size_t p = j.find("\"" + key + "\":[", from);
    if (p == std::string::npos) return out;
    p = j.find('[', p) + 1;
    size_t e = j.find(']', p);
    if (e == std::string::npos) return out;
    std::string body = j.substr(p, e - p), cur;
    for (char c : body) {
        if (c == ',') { out.push_back(cur); cur.clear(); }
        else if (c != '"') cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

void ParseForecast(const std::string& fc, Weather& w) {
    size_t hv = fc.find("\"hourly\":{"), dv = fc.find("\"daily\":{");
    if (hv != std::string::npos) {
        auto times = JsonArr(fc, "time", hv), temps = JsonArr(fc, "temperature_2m", hv), codes = JsonArr(fc, "weather_code", hv);
        SYSTEMTIME st;
        GetLocalTime(&st);
        char now[20];
        sprintf_s(now, "%04d-%02d-%02dT%02d", st.wYear, st.wMonth, st.wDay, st.wHour);
        size_t i0 = 0;
        for (size_t i = 0; i < times.size(); ++i) if (times[i].compare(0, 13, now) == 0) { i0 = i; break; }
        for (size_t i = i0; i < times.size() && i < temps.size() && i < codes.size() && w.hourTemp.size() < 6; ++i) {
            w.hourTemp.push_back(atof(temps[i].c_str()));
            w.hourCode.push_back(atoi(codes[i].c_str()));
            w.hourLabel.push_back(i == i0 ? std::wstring(T(L"Jetzt", L"Now")) : Utf8ToWide(times[i].size() >= 13 ? times[i].substr(11, 2) : ""));
        }
    }
    if (dv != std::string::npos) {
        auto days = JsonArr(fc, "time", dv), mx = JsonArr(fc, "temperature_2m_max", dv), mn = JsonArr(fc, "temperature_2m_min", dv);
        auto codes = JsonArr(fc, "weather_code", dv), rise = JsonArr(fc, "sunrise", dv), set = JsonArr(fc, "sunset", dv), uv = JsonArr(fc, "uv_index_max", dv);
        for (size_t i = 0; i < days.size() && i < mx.size() && i < mn.size() && i < codes.size(); ++i) {
            w.dayMax.push_back(atof(mx[i].c_str()));
            w.dayMin.push_back(atof(mn[i].c_str()));
            w.dayCode.push_back(atoi(codes[i].c_str()));
            SYSTEMTIME d{};
            d.wYear = (WORD)atoi(days[i].c_str());
            d.wMonth = (WORD)atoi(days[i].c_str() + 5);
            d.wDay = (WORD)atoi(days[i].c_str() + 8);
            FILETIME ft;
            SystemTimeToFileTime(&d, &ft);
            FileTimeToSystemTime(&ft, &d);
            wchar_t nm[32] = {};
            GetDateFormatEx(LocaleName(), 0, &d, L"ddd", nm, 32, nullptr);
            w.dayLabel.push_back(i == 0 ? std::wstring(T(L"Heute", L"Today")) : std::wstring(nm));
        }
        if (!rise.empty() && rise[0].size() >= 16) w.sunrise = Utf8ToWide(rise[0].substr(11, 5));
        if (!set.empty() && set[0].size() >= 16) w.sunset = Utf8ToWide(set[0].substr(11, 5));
        if (!uv.empty()) w.uv = atof(uv[0].c_str());
    }
}

void FetchWeather(bool force) {
    std::wstring city = SettingS(L"weatherCity", L"");
    if (city.empty() || g_weather.busy) return;
    if (!force && g_weather.ok && g_weather.city == city && NowSeconds() - g_weather.at < 30 * 60) return;
    g_weather.busy = true;
    auto job = [city] {
        Weather w;
        w.city = city;
        std::string geo, fc;
        std::wstring lang = g.lang == Lang::en ? L"en" : L"de";
        std::string q = UrlEncode(city);
        std::wstring gurl = L"https://geocoding-api.open-meteo.com/v1/search?count=1&language=" + lang + L"&name=" + Utf8ToWide(q);
        if (WebGet(gurl, geo) && geo.find("\"latitude\"") != std::string::npos) {
            double lat = JsonNum(geo, "latitude"), lon = JsonNum(geo, "longitude");
            wchar_t u[400];
            swprintf_s(u, L"https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code,wind_speed_10m,wind_direction_10m"
                          L"&hourly=temperature_2m,weather_code&daily=temperature_2m_max,temperature_2m_min,weather_code,sunrise,sunset,uv_index_max&forecast_days=7&timezone=auto", lat, lon);
            if (WebGet(u, fc)) {
                size_t cur = fc.find("\"current\"");
                size_t daily = fc.find("\"daily\"");
                if (cur != std::string::npos && daily != std::string::npos) {
                    // skip the "current_units" block: take the values after "current":{
                    size_t cv = fc.find("\"current\":{");
                    size_t dv = fc.find("\"daily\":{");
                    if (cv != std::string::npos && dv != std::string::npos) {
                        w.temp = JsonNum(fc, "temperature_2m", cv);
                        w.code = (int)JsonNum(fc, "weather_code", cv);
                        w.hi = JsonNum(fc, "temperature_2m_max", dv);
                        w.lo = JsonNum(fc, "temperature_2m_min", dv);
                        w.wind = JsonNum(fc, "wind_speed_10m", cv);
                        w.windDir = JsonNum(fc, "wind_direction_10m", cv);
                        w.ok = !std::isnan(w.temp);
                        ParseForecast(fc, w);
                    }
                }
                std::string aq;
                wchar_t au[300];
                swprintf_s(au, L"https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f&longitude=%.4f&current=european_aqi", lat, lon);
                if (WebGet(au, aq)) {
                    size_t c = aq.find("\"current\":{");
                    if (c != std::string::npos) { double v = JsonNum(aq, "european_aqi", c); if (!std::isnan(v)) w.aqi = v; }
                }
            }
        } else {
            w.error = T(L"Ort nicht gefunden", L"Place not found");
        }
        w.at = NowSeconds();
        auto apply = [w] {
            g_weather = w;
            g_weather.busy = false;
            if (!w.ok && w.error.empty()) g_weather.error = T(L"Keine Verbindung", L"No connection");
            Log(L"weather: %s %s (%d hours, %d days)", w.ok ? L"ok" : L"failed", w.city.c_str(), (int)w.hourTemp.size(), (int)w.dayMax.size());
            macdesk::Refresh();
        };
        if (g.headless) apply();   // tests: no main window to post to
        else PostToMain(apply);
    };
    if (g.headless) job();
    else std::thread(job).detach();
}

void SampleCpu() {
    FILETIME i, k, u;
    if (!GetSystemTimes(&i, &k, &u)) return;
    auto v = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    uint64_t di = v(i) - v(g_idle0), dk = v(k) - v(g_kern0), du = v(u) - v(g_user0);
    if (v(g_kern0) && dk + du > 0) g_cpu = std::clamp(1.0 - (double)di / (double)(dk + du), 0.0, 1.0);
    g_idle0 = i; g_kern0 = k; g_user0 = u;
}

// ---- drawing ----
using Pal = wk::Pal;
// Colours of a widget: light or dark like the system, or the style of Customize (iconstyle.h).
Pal Palette(bool dim) {
    Pal p;
    p.dim = dim;
    int sk = style::Kind_();
    bool dark = g.dark || sk == style::kDark;
    bool white = dim || sk == style::kClear || sk == style::kTinted;   // white text on glass
    p.bg = dark ? Rgba(0.11f, 0.11f, 0.12f, dim ? 0.42f : 0.80f) : Rgba(1, 1, 1, dim ? 0.38f : 0.80f);
    if (sk == style::kClear) p.bg = Rgba(1, 1, 1, dim ? 0.06f : 0.14f);
    if (sk == style::kTinted) p.bg = style::HueColor(0.55f + 0.35f * style::Strength(), 0.30f + 0.15f * style::Strength(), dim ? 0.45f : 0.82f);
    p.fg = white || dark ? Rgba(1, 1, 1, 0.95f) : Rgba(0, 0, 0, 0.88f);
    p.sub = white || dark ? Rgba(1, 1, 1, 0.62f) : Rgba(0, 0, 0, 0.50f);
    p.accent = dim ? Rgba(1, 1, 1, 0.92f) : sk == style::kTinted ? style::HueColor(0.45f, 1.0f) : sk == style::kClear ? Rgba(1, 1, 1, 0.95f) : Hex(0xFF3B30);
    p.line = white || dark ? Rgba(1, 1, 1, dim ? 0.40f : 0.20f) : Rgba(0, 0, 0, 0.12f);
    return p;
}

void Card(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p) {
    for (int i = 3; i >= 1; --i) {
        D2D1_RECT_F s = D2D1::RectF(r.left - i, r.top - i + S(3), r.right + i, r.bottom + i + S(3));
        dc->FillRoundedRectangle(D2D1::RoundedRect(s, S(22) + i, S(22) + i), Brush(dc, Rgba(0, 0, 0, 0.05f)));
    }
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(22), S(22)), Brush(dc, p.bg));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(r, S(22), S(22)), Brush(dc, Rgba(1, 1, 1, 0.22f)), S(0.8f));
}

void DrawClock(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool dim) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, rad = (r.bottom - r.top) / 2 - S(12);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), Brush(dc, dim ? Rgba(1, 1, 1, 0.10f) : (g.dark ? Rgba(0.2f, 0.2f, 0.21f, 1) : Hex(0xFFFFFF))));
    for (int i = 0; i < 60; ++i) {
        float a = (float)(i * 6 * 3.14159265 / 180.0);
        bool hour = i % 5 == 0;
        float r0 = rad - S(hour ? 10 : 5), r1 = rad - S(3);
        dc->DrawLine(D2D1::Point2F(cx + sinf(a) * r0, cy - cosf(a) * r0), D2D1::Point2F(cx + sinf(a) * r1, cy - cosf(a) * r1), Brush(dc, hour ? p.fg : p.sub), S(hour ? 1.8f : 0.8f));
    }
    for (int hnum = 1; hnum <= 12; ++hnum) {
        float a = (float)(hnum * 30 * 3.14159265 / 180.0), rr = rad - S(20);
        D2D1_RECT_F tr = D2D1::RectF(cx + sinf(a) * rr - S(10), cy - cosf(a) * rr - S(8), cx + sinf(a) * rr + S(10), cy - cosf(a) * rr + S(8));
        DrawText(dc, std::to_wstring(hnum), Font(S(11), Weight::Semibold, true), tr, p.fg);
    }
    double secs = st.wSecond + st.wMilliseconds / 1000.0;
    double mins = st.wMinute + secs / 60.0, hrs = (st.wHour % 12) + mins / 60.0;
    auto hand = [&](double frac, float len, float wdt, D2D1_COLOR_F c) {
        float a = (float)(frac * 2 * 3.14159265);
        dc->DrawLine(D2D1::Point2F(cx - sinf(a) * S(8), cy + cosf(a) * S(8)), D2D1::Point2F(cx + sinf(a) * len, cy - cosf(a) * len), Brush(dc, c), wdt);
    };
    hand(hrs / 12.0, rad * 0.52f, S(4), p.fg);
    hand(mins / 60.0, rad * 0.78f, S(3), p.fg);
    hand(st.wSecond / 60.0, rad * 0.86f, S(1.2f), dim ? p.fg : Hex(0xFF9500));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(3.5f), S(3.5f)), Brush(dc, dim ? p.fg : Hex(0xFF9500)));
}

void DrawCalendar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool wide) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    float pad = S(14);
    D2D1_RECT_F mr = r;
    if (wide) {
        // big day on the left
        wchar_t wd[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"dddd", wd, 64, nullptr);
        std::wstring day = wd;
        for (auto& c : day) c = (wchar_t)towupper(c);
        DrawText(dc, day, Font(S(12), Weight::Bold), D2D1::RectF(r.left + pad, r.top + pad, r.left + S(150), r.top + pad + S(16)), p.accent);
        DrawText(dc, std::to_wstring(st.wDay), Font(S(46), Weight::Regular), D2D1::RectF(r.left + pad, r.top + pad + S(14), r.left + S(150), r.top + pad + S(72)), p.fg);
        mr.left += S(160);
    }
    wchar_t month[64] = {};
    GetDateFormatEx(LocaleName(), 0, &st, L"MMMM", month, 64, nullptr);
    std::wstring m = month;
    for (auto& c : m) c = (wchar_t)towupper(c);
    DrawText(dc, m, Font(S(10.5f), Weight::Bold), D2D1::RectF(mr.left + pad, r.top + pad - S(2), mr.right - pad, r.top + pad + S(12)), p.accent);
    bool sunday = g.lang == Lang::en;
    float gx = mr.left + pad - S(2), gw = (mr.right - mr.left - 2 * pad + S(4)) / 7, gy = r.top + pad + S(14), rowH = S(17);
    for (int i = 0; i < 7; ++i) {
        int day = sunday ? i : (i + 1) % 7;
        wchar_t nm[16] = {};
        GetLocaleInfoEx(LocaleName(), LOCALE_SSHORTESTDAYNAME1 + (day + 6) % 7, nm, 16);
        std::wstring n = nm;
        if (n.size() > 2) n = n.substr(0, 1);
        DrawText(dc, n, Font(S(9), Weight::Semibold, true), D2D1::RectF(gx + gw * i, gy, gx + gw * (i + 1), gy + rowH), p.sub);
    }
    SYSTEMTIME first = st;
    first.wDay = 1;
    FILETIME ft;
    SystemTimeToFileTime(&first, &ft);
    FileTimeToSystemTime(&ft, &first);
    int startCol = sunday ? first.wDayOfWeek : (first.wDayOfWeek + 6) % 7;
    static const int dm[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int days = dm[st.wMonth - 1];
    if (st.wMonth == 2 && ((st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0)) days = 29;
    for (int d = 1; d <= days; ++d) {
        int idx = startCol + d - 1, row = idx / 7, col = idx % 7;
        D2D1_RECT_F cr = D2D1::RectF(gx + gw * col, gy + rowH * (row + 1), gx + gw * (col + 1), gy + rowH * (row + 2));
        bool today = d == st.wDay;
        if (today) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F((cr.left + cr.right) / 2, (cr.top + cr.bottom) / 2), S(8), S(8)), Brush(dc, p.accent));
        DrawText(dc, std::to_wstring(d), Font(S(9.5f), today ? Weight::Bold : Weight::Medium, true), cr, today ? (p.accent.r > 0.9f && p.accent.g > 0.9f ? Rgba(0, 0, 0, 0.8f) : Rgba(1, 1, 1, 1)) : p.fg);
    }
}

void Ring(ID2D1DeviceContext* dc, float cx, float cy, float rad, float frac, D2D1_COLOR_F c, D2D1_COLOR_F track, float wdt) {
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), Brush(dc, track), wdt);
    frac = std::clamp(frac, 0.0f, 0.9999f);
    if (frac <= 0) return;
    ComPtr<ID2D1PathGeometry> g;
    gfx.d2d->CreatePathGeometry(&g);
    ComPtr<ID2D1GeometrySink> k;
    g->Open(&k);
    float a = frac * 2 * 3.14159265f;
    k->BeginFigure(D2D1::Point2F(cx, cy - rad), D2D1_FIGURE_BEGIN_HOLLOW);
    k->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + sinf(a) * rad, cy - cosf(a) * rad), D2D1::SizeF(rad, rad), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, frac > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    k->EndFigure(D2D1_FIGURE_END_OPEN);
    k->Close();
    ComPtr<ID2D1StrokeStyle> ss;
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    gfx.d2d->CreateStrokeStyle(sp, nullptr, 0, &ss);
    dc->DrawGeometry(g.Get(), Brush(dc, c), wdt, ss.Get());
}

void DrawBattery(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool dim) {
    SYSTEM_POWER_STATUS ps{};
    GetSystemPowerStatus(&ps);
    bool has = ps.BatteryFlag != 128 && ps.BatteryFlag != 255 && ps.BatteryLifePercent <= 100;
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 - S(8), rad = S(40);
    float frac = has ? ps.BatteryLifePercent / 100.0f : 1.0f;
    D2D1_COLOR_F c = dim ? p.fg : (has && frac < 0.2f && ps.ACLineStatus != 1 ? Hex(0xFF3B30) : Hex(0x34C759));
    Ring(dc, cx, cy, rad, frac, c, p.line, S(7));
    // laptop glyph
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - S(14), cy - S(10), cx + S(14), cy + S(7)), S(2), S(2)), Brush(dc, p.fg), S(1.8f));
    dc->DrawLine(D2D1::Point2F(cx - S(18), cy + S(11)), D2D1::Point2F(cx + S(18), cy + S(11)), Brush(dc, p.fg), S(2));
    std::wstring t = has ? std::to_wstring(ps.BatteryLifePercent) + L" %" : T(L"Netzteil", L"Power Adapter");
    DrawText(dc, t, Font(S(16), Weight::Semibold, true), D2D1::RectF(r.left, r.bottom - S(40), r.right, r.bottom - S(16)), p.fg);
}

void DrawNote(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, Widget& w, int idx, bool dim) {
    float pad = S(16);
    DrawText(dc, T(L"Notiz", L"Note"), Font(S(12), Weight::Bold), D2D1::RectF(r.left + pad, r.top + S(12), r.right - pad, r.top + S(28)), dim ? p.fg : Hex(0xE6A700));
    bool editing = idx >= 0 && g_editNote == idx;
    std::wstring t = editing ? g_noteEdit.text : w.text;
    D2D1_RECT_F tr = D2D1::RectF(r.left + pad, r.top + S(32), r.right - pad, r.bottom - S(12));
    dc->PushAxisAlignedClip(tr, D2D1_ANTIALIAS_MODE_ALIASED);
    if (t.empty() && !editing) AiDrawWrapped(dc, T(L"Klicken zum Schreiben", L"Click to write"), AiWrapFont(S(13)), tr, p.sub);
    else AiDrawWrapped(dc, t + (editing && g_noteEdit.caretOn ? L"|" : L""), AiWrapFont(S(13)), tr, p.fg);
    dc->PopAxisAlignedClip();
}

void DrawMusic(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool dim) {
    media::Info mi = media::Get();
    float pad = S(16);
    D2D1_RECT_F art = D2D1::RectF(r.left + pad, r.top + pad, r.left + pad + S(54), r.top + pad + S(54));
    dc->FillRoundedRectangle(D2D1::RoundedRect(art, S(10), S(10)), Brush(dc, dim ? Rgba(1, 1, 1, 0.15f) : Hex(0xFA2D48)));
    // a note glyph
    float nx = (art.left + art.right) / 2, ny = (art.top + art.bottom) / 2;
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nx - S(5), ny + S(8)), S(5), S(4)), Brush(dc, Rgba(1, 1, 1, 1)));
    dc->DrawLine(D2D1::Point2F(nx, ny + S(8)), D2D1::Point2F(nx, ny - S(12)), Brush(dc, Rgba(1, 1, 1, 1)), S(2));
    dc->DrawLine(D2D1::Point2F(nx, ny - S(12)), D2D1::Point2F(nx + S(9), ny - S(8)), Brush(dc, Rgba(1, 1, 1, 1)), S(2));
    float ty = r.top + pad + S(64);
    if (!mi.has) {
        DrawText(dc, T(L"Nicht gestartet", L"Not Playing"), Font(S(13), Weight::Semibold), D2D1::RectF(r.left + pad, ty, r.right - pad, ty + S(18)), p.sub, true);
        return;
    }
    DrawText(dc, mi.title, Font(S(13), Weight::Semibold), D2D1::RectF(r.left + pad, ty, r.right - pad, ty + S(18)), p.fg, true);
    DrawText(dc, mi.artist, Font(S(12)), D2D1::RectF(r.left + pad, ty + S(18), r.right - pad, ty + S(34)), p.sub, true);
    // play/pause at the top right
    float bx = r.right - pad - S(14), by = r.top + pad + S(14);
    if (mi.playing) {
        dc->FillRectangle(D2D1::RectF(bx - S(6), by - S(8), bx - S(2), by + S(8)), Brush(dc, p.fg));
        dc->FillRectangle(D2D1::RectF(bx + S(2), by - S(8), bx + S(6), by + S(8)), Brush(dc, p.fg));
    } else {
        ComPtr<ID2D1PathGeometry> g;
        gfx.d2d->CreatePathGeometry(&g);
        ComPtr<ID2D1GeometrySink> k;
        g->Open(&k);
        k->BeginFigure(D2D1::Point2F(bx - S(5), by - S(8)), D2D1_FIGURE_BEGIN_FILLED);
        k->AddLine(D2D1::Point2F(bx + S(8), by));
        k->AddLine(D2D1::Point2F(bx - S(5), by + S(8)));
        k->EndFigure(D2D1_FIGURE_END_CLOSED);
        k->Close();
        dc->FillGeometry(g.Get(), Brush(dc, p.fg));
    }
}

void DrawSystem(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool dim) {
    MEMORYSTATUSEX ms{sizeof(ms)};
    GlobalMemoryStatusEx(&ms);
    ULARGE_INTEGER fr{}, tot{};
    GetDiskFreeSpaceExW(L"C:\\", nullptr, &tot, &fr);
    float vals[3] = {(float)g_cpu, ms.dwMemoryLoad / 100.0f, tot.QuadPart ? 1.0f - (float)fr.QuadPart / tot.QuadPart : 0.0f};
    const wchar_t* names[3] = {L"CPU", L"RAM", L"SSD"};
    uint32_t cols[3] = {0x0A84FF, 0x34C759, 0xFF9F0A};
    float w = r.right - r.left, cy = r.top + (r.bottom - r.top) * 0.42f;
    for (int i = 0; i < 3; ++i) {
        float cx = r.left + w * (i + 0.5f) / 3;
        float rad = std::min(w / 3 * 0.34f, S(26));
        Ring(dc, cx, cy, rad, vals[i], dim ? p.fg : Hex(cols[i]), p.line, S(5));
        DrawText(dc, std::to_wstring((int)std::lround(vals[i] * 100)), Font(S(12), Weight::Semibold, true), D2D1::RectF(cx - rad, cy - S(8), cx + rad, cy + S(8)), p.fg);
        DrawText(dc, names[i], Font(S(10.5f), Weight::Semibold, true), D2D1::RectF(cx - rad - S(6), cy + rad + S(8), cx + rad + S(6), cy + rad + S(22)), p.sub);
    }
}

void DrawWeather(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, bool dim) {
    float pad = S(16);
    std::wstring city = SettingS(L"weatherCity", L"");
    if (g_cityEdit) { wk::DrawCityEdit(dc, r, p); return; }
    if (false) {
        DrawText(dc, T(L"Ort für das Wetter:", L"Place for the weather:"), Font(S(12), Weight::Semibold), D2D1::RectF(r.left + pad, r.top + pad, r.right - pad, r.top + pad + S(16)), p.sub);
        D2D1_RECT_F fr = D2D1::RectF(r.left + pad, r.top + pad + S(24), r.right - pad, r.top + pad + S(52));
        dc->FillRoundedRectangle(D2D1::RoundedRect(fr, S(8), S(8)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.12f) : Rgba(0, 0, 0, 0.06f)));
        DrawText(dc, g_cityField.text + (g_cityField.caretOn ? L"|" : L""), Font(S(14)), D2D1::RectF(fr.left + S(10), fr.top, fr.right - S(10), fr.bottom), p.fg, true);
        DrawText(dc, T(L"Enter speichert. Gesendet wird nur dieser Ort (Open-Meteo).", L"Enter saves. Only this place is sent (Open-Meteo)."),
                 Font(S(10.5f)), D2D1::RectF(r.left + pad, fr.bottom + S(8), r.right - pad, fr.bottom + S(24)), p.sub, true);
        return;
    }
    if (city.empty()) {
        DrawText(dc, T(L"Wetter", L"Weather"), Font(S(15), Weight::Bold), D2D1::RectF(r.left + pad, r.top + pad, r.right - pad, r.top + pad + S(20)), p.fg);
        DrawText(dc, T(L"Klicken, um einen Ort einzugeben", L"Click to enter a place"), Font(S(12)), D2D1::RectF(r.left + pad, r.top + pad + S(26), r.right - pad, r.top + pad + S(44)), p.sub, true);
        return;
    }
    FetchWeather(false);
    D2D1_COLOR_F fg = dim ? p.fg : Rgba(1, 1, 1, 1);
    if (!dim) {
        // sky colour like the Weather widget
        ComPtr<ID2D1GradientStopCollection> gs;
        bool night = false;
        SYSTEMTIME st;
        GetLocalTime(&st);
        night = st.wHour < 7 || st.wHour >= 19;
        D2D1_GRADIENT_STOP s[2] = {{0, night ? Hex(0x1C2A4A) : Hex(0x3D8EF0)}, {1, night ? Hex(0x0E1730) : Hex(0x7BB8F7)}};
        dc->CreateGradientStopCollection(s, 2, &gs);
        ComPtr<ID2D1LinearGradientBrush> b;
        dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, r.top), D2D1::Point2F(0, r.bottom)), gs.Get(), &b);
        if (b) dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(22), S(22)), b.Get());
    }
    DrawText(dc, city, Font(S(15), Weight::Semibold), D2D1::RectF(r.left + pad, r.top + S(12), r.right - pad, r.top + S(32)), fg, true);
    if (!g_weather.ok || g_weather.city != city) {
        std::wstring t = g_weather.busy ? T(L"Wird geladen …", L"Loading…") : g_weather.error;
        DrawText(dc, t, Font(S(12)), D2D1::RectF(r.left + pad, r.top + S(36), r.right - pad, r.top + S(54)), fg, true);
        return;
    }
    wchar_t b[32];
    swprintf_s(b, L"%d°", (int)std::lround(g_weather.temp));
    DrawText(dc, b, Font(S(40), Weight::Regular), D2D1::RectF(r.left + pad, r.top + S(32), r.right - pad, r.top + S(84)), fg);
    DrawText(dc, WeatherText(g_weather.code), Font(S(12), Weight::Semibold), D2D1::RectF(r.left + pad, r.bottom - S(46), r.right - pad, r.bottom - S(30)), fg, true);
    swprintf_s(b, L"H:%d°  T:%d°", (int)std::lround(g_weather.hi), (int)std::lround(g_weather.lo));
    std::wstring hl = b;
    if (g.lang == Lang::en) hl = std::wstring(L"H:") + std::to_wstring((int)std::lround(g_weather.hi)) + L"°  L:" + std::to_wstring((int)std::lround(g_weather.lo)) + L"°";
    DrawText(dc, hl, Font(S(12), Weight::Semibold), D2D1::RectF(r.left + pad, r.bottom - S(30), r.right - pad, r.bottom - S(12)), fg, true);
}

D2D1_RECT_F RectOf(const Widget& w, float ox, float oy) { return D2D1::RectF(w.x - ox, w.y - oy, w.x - ox + WW(w), w.y - oy + WS()); }

void DrawWidget(ID2D1DeviceContext* dc, Widget& w, int idx, const D2D1_RECT_F& r, bool dim) {
    Pal p = Palette(dim);
    Card(dc, r, p);
    switch (w.type) {
    case wClock: DrawClock(dc, r, p, dim); break;
    case wCalendar: DrawCalendar(dc, r, p, w.wide); break;
    case wBattery: DrawBattery(dc, r, p, dim); break;
    case wNote: DrawNote(dc, r, p, w, idx, dim); break;
    case wMusic: DrawMusic(dc, r, p, dim); break;
    case wSystem: DrawSystem(dc, r, p, dim); break;
    case wWeather: DrawWeather(dc, r, p, dim); break;
    default: if (w.type >= wk::kFirstExtra) wk::DrawExtra(dc, w.type, r, p); break;
    }
}

// ---- gallery ----
class Gallery : public Layer {
public:
    bool open = false;
    Spring appear;
    int hover = -1, cat = 0, hoverCat = -1;
    struct Tile { int type; bool wide; D2D1_RECT_F r; };
    std::vector<Tile> tiles;
    D2D1_RECT_F done{}, cats[wk::cCats]{};
    float m = 0;

    void init() {
        create(L"QuasarOS Widgets", true);
        appear.stiffness = 420; appear.damping = 32;
        shell.add(this);
    }
    // macOS widget gallery: categories on the left, the widgets of one category on the right.
    // Places the tiles of one category; returns the bottom of the last row.
    float placeTiles(int c, std::vector<Tile>& out, float W, float side) const {
        float x0 = m + side + S(16), xx = x0, yy = m + S(62), th = S(124), gap = S(16), maxX = m + W - S(20);
        for (auto& in : wk::Catalog()) {
            if (in.cat != c) continue;
            float ww = in.wide ? th * 2 + gap : th;
            if (xx + ww > maxX + 0.5f) { xx = x0; yy += th + S(34); }
            out.push_back({in.type, in.wide, D2D1::RectF(xx, yy, xx + ww, yy + th)});
            xx += ww + gap;
        }
        return yy + th + S(30);
    }
    void layoutTiles() {
        m = S(glassParams.shadowRadius) + S(10);
        float W = S(980), side = S(190);
        // one height for all categories, so the panel does not jump when switching
        float H = m + S(58) + wk::cCats * S(36) + S(16);
        for (int c = 0; c < wk::cCats; ++c) { std::vector<Tile> tmp; H = std::max(H, placeTiles(c, tmp, W, side)); }
        H -= m;
        RECT mon = g.monitor;
        int Wi = (int)std::ceil(W + 2 * m), Hi = (int)std::ceil(H + 2 * m);
        setBounds((mon.left + mon.right) / 2 - Wi / 2, std::max((int)mon.top + Si(30), (int)mon.bottom - Si(100) - Hi + (int)m), Wi, Hi);
        for (int c = 0; c < wk::cCats; ++c) cats[c] = D2D1::RectF(m + S(14), m + S(58) + c * S(36), m + side - S(6), m + S(58) + c * S(36) + S(32));
        done = D2D1::RectF(m + W - S(20) - S(80), m + S(16), m + W - S(20), m + S(42));
        tiles.clear();
        placeTiles(cat, tiles, W, side);
    }
    void toggle() {
        if (open) { close(); return; }
        layoutTiles();
        open = true;
        g_editing = true;
        appear.snap(0);
        appear.target = 1;
        show(true, true);
        macdesk::Refresh();
    }
    void close() {
        if (!open) return;
        open = false;
        g_editing = false;
        appear.target = 0;
        macdesk::Refresh();
        invalidate();
    }
    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) show(false);
    }
    bool animating() const override { return !appear.settled() || open; }
    float appearScale() const override { return 0.94f + 0.06f * std::clamp(appear.x, 0.0f, 1.0f); }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F((float)w / 2, (float)h); }
    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = D2D1::RectF(m, m, (float)w - m, (float)h - m);
        s.radius = S(26);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.45f;
        out.push_back(s);
    }
    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F fg = g.dark ? Rgba(1, 1, 1, 0.94f * a) : Rgba(0, 0, 0, 0.86f * a);
        DrawText(dc, T(L"Widgets", L"Widgets"), Font(S(16), Weight::Bold), D2D1::RectF(m + S(22), m + S(16), (float)w - m, m + S(42)), fg);
        dc->FillRoundedRectangle(D2D1::RoundedRect(done, S(13), S(13)), Brush(dc, Accent(a)));
        DrawText(dc, T(L"Fertig", L"Done"), Font(S(12.5f), Weight::Semibold, true), done, Rgba(1, 1, 1, a));
        for (int c = 0; c < wk::cCats; ++c) {
            if (c == cat || c == hoverCat)
                dc->FillRoundedRectangle(D2D1::RoundedRect(cats[c], S(9), S(9)), Brush(dc, c == cat ? Accent(0.9f * a) : (g.dark ? Rgba(1, 1, 1, 0.08f * a) : Rgba(0, 0, 0, 0.05f * a))));
            int n = 0;
            for (auto& in : wk::Catalog()) if (in.cat == c) ++n;
            D2D1_RECT_F tr = D2D1::RectF(cats[c].left + S(12), cats[c].top, cats[c].right - S(10), cats[c].bottom);
            DrawText(dc, wk::CatName(c), Font(S(13), c == cat ? Weight::Semibold : Weight::Regular), tr, c == cat ? Rgba(1, 1, 1, a) : fg);
            DrawTextRight(dc, std::to_wstring(n), Font(S(11.5f)), tr, c == cat ? Rgba(1, 1, 1, 0.8f * a) : (g.dark ? Rgba(1, 1, 1, 0.45f * a) : Rgba(0, 0, 0, 0.4f * a)));
        }
        for (size_t i = 0; i < tiles.size(); ++i) {
            auto& t = tiles[i];
            Widget wd{t.type, t.wide, 0, 0, L""};
            float sc = (t.r.bottom - t.r.top) / WS();
            D2D1_MATRIX_3X2_F old;
            dc->GetTransform(&old);
            dc->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc) * D2D1::Matrix3x2F::Translation(t.r.left, t.r.top) * old);
            DrawWidget(dc, wd, -1, D2D1::RectF(0, 0, WW(wd), WS()), false);
            dc->SetTransform(old);
            for (auto& in : wk::Catalog())
                if (in.type == t.type)
                    DrawText(dc, T(in.de, in.en), Font(S(11.5f), Weight::Medium, true), D2D1::RectF(t.r.left - S(6), t.r.bottom + S(6), t.r.right + S(6), t.r.bottom + S(24)), fg, true);
            if ((int)i == hover) {
                dc->FillRoundedRectangle(D2D1::RoundedRect(t.r, S(22) * sc, S(22) * sc), Brush(dc, Rgba(1, 1, 1, 0.16f)));
                float cx = t.r.left + S(10), cy = t.r.top + S(10);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(11), S(11)), Brush(dc, Hex(0x34C759)));
                dc->DrawLine(D2D1::Point2F(cx - S(5), cy), D2D1::Point2F(cx + S(5), cy), Brush(dc, Rgba(1, 1, 1, 1)), S(2));
                dc->DrawLine(D2D1::Point2F(cx, cy - S(5)), D2D1::Point2F(cx, cy + S(5)), Brush(dc, Rgba(1, 1, 1, 1)), S(2));
            }
        }
    }
    void onMouseMove(float mx, float my) override {
        int hv = -1, hc = -1;
        for (size_t i = 0; i < tiles.size(); ++i)
            if (mx >= tiles[i].r.left && mx < tiles[i].r.right && my >= tiles[i].r.top && my < tiles[i].r.bottom) hv = (int)i;
        for (int c = 0; c < wk::cCats; ++c)
            if (mx >= cats[c].left && mx < cats[c].right && my >= cats[c].top && my < cats[c].bottom) hc = c;
        if (hv != hover || hc != hoverCat) { hover = hv; hoverCat = hc; invalidate(); }
    }
    void onMouseLeave() override { hover = -1; hoverCat = -1; invalidate(); }
    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (mx >= done.left && mx < done.right && my >= done.top && my < done.bottom) { close(); return; }
        for (int c = 0; c < wk::cCats; ++c)
            if (mx >= cats[c].left && mx < cats[c].right && my >= cats[c].top && my < cats[c].bottom) {
                cat = c;
                hover = -1;
                layoutTiles();
                invalidate();
                return;
            }
        for (auto& t : tiles) {
            if (mx >= t.r.left && mx < t.r.right && my >= t.r.top && my < t.r.bottom) {
                // a free place on the left side of the desktop
                RECT wa{};
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
                Widget nw{t.type, t.wide, (float)wa.left + S(24), (float)wa.top + S(20), L""};
                for (int tries = 0; tries < 60; ++tries) {
                    bool clash = false;
                    for (auto& o : g_w) {
                        D2D1_RECT_F a = RectOf(o, 0, 0), b = RectOf(nw, 0, 0);
                        if (a.left < b.right + S(8) && b.left < a.right + S(8) && a.top < b.bottom + S(8) && b.top < a.bottom + S(8)) clash = true;
                    }
                    if (!clash) break;
                    nw.y += WS() + S(16);
                    if (nw.y + WS() > wa.bottom) { nw.y = (float)wa.top + S(20); nw.x += S(354); }
                }
                g_w.push_back(nw);
                Save();
                macdesk::Refresh();
                return;
            }
        }
    }
    bool onKey(UINT vk, bool down) override {
        if (down && (vk == VK_ESCAPE || vk == VK_RETURN)) close();
        return true;
    }
};
Gallery* g_gallery = nullptr;
UINT_PTR g_tick = 0;

void CALLBACK Tick(HWND, UINT, UINT_PTR, DWORD) {
    SampleCpu();
    g_noteEdit.caretOn = !g_noteEdit.caretOn;
    g_cityField.caretOn = g_noteEdit.caretOn;
    // Redraw only what changes by itself: the clock's second hand, the system rings, music, a caret,
    // and the dimming when another window comes to the front.
    static bool lastDim = false;
    bool dim = Dimmed();
    bool live = g_editNote >= 0 || g_cityEdit || dim != lastDim;
    lastDim = dim;
    std::vector<int> types;
    for (auto& w : g_w) {
        types.push_back(w.type);
        if (w.type == wClock || w.type == wSystem || w.type == wMusic || w.type == wBattery || (w.type >= wk::kFirstExtra && wk::LiveExtra(w.type))) live = true;
    }
    wk::TickExtra(types);
    if (live) macdesk::Refresh();
}

} // namespace

void WidgetsTestTick() { Tick(nullptr, 0, 0, 0); }
void ShowDesktopWidgetsGallery();
// Tests (headless): the gallery on one category, or every widget of a category on the desktop.
void WidgetsTestCategory(int cat, bool place) {
    Load();
    if (!place) {
        if (!g_gallery) ShowDesktopWidgetsGallery();
        g_gallery->cat = std::clamp(cat, 0, (int)wk::cCats - 1);
        g_gallery->layoutTiles();
        g_gallery->invalidate();
        return;
    }
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_w.clear();
    float x = (float)wa.left + S(24), y = (float)wa.top + S(20);
    for (auto& in : wk::Catalog()) {
        if (in.cat != cat) continue;
        Widget w{in.type, in.wide, x, y, L""};
        if (w.x + WW(w) > wa.right - S(220)) { x = (float)wa.left + S(24); y += WS() + S(20); w.x = x; w.y = y; }
        g_w.push_back(w);
        x += WW(w) + S(20);
    }
    macdesk::Refresh();
}

void ShowDesktopWidgetsGallery() {
    if (!macdesk::Active()) return;
    if (!g_gallery) { g_gallery = new Gallery(); g_gallery->init(); }
    g_gallery->toggle();
}

bool DesktopWidgetsEditing() { return g_editing; }

void DrawDesktopWidgets(ID2D1DeviceContext* dc, float ox, float oy) {
    Load();
    if (!g_tick && !g.headless) g_tick = SetTimer(nullptr, 0, 1000, Tick);
    if (g_w.empty()) return;
    bool dim = !g.headless && Dimmed();
    media::SetPolling(std::any_of(g_w.begin(), g_w.end(), [](const Widget& w) { return w.type == wMusic; }));
    for (size_t i = 0; i < g_w.size(); ++i) {
        auto& w = g_w[i];
        D2D1_RECT_F r = RectOf(w, ox, oy);
        DrawWidget(dc, w, (int)i, r, dim);
        if (g_editing) {
            float cx = r.left + S(4), cy = r.top + S(4);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(11), S(11)), Brush(dc, Hex(0x8E8E93)));
            dc->DrawLine(D2D1::Point2F(cx - S(5), cy), D2D1::Point2F(cx + S(5), cy), Brush(dc, Rgba(1, 1, 1, 1)), S(2.2f));
        }
    }
}

// kind 0 down, 1 move, 2 up; screen coordinates. True if a widget took it.
bool DesktopWidgetsMouse(int kind, float sx, float sy, int button) {
    Load();
    if (kind == 1) {
        if (g_drag < 0) return false;
        POINT p;
        GetCursorPos(&p);
        float dx = (float)(p.x - g_dragFrom.x), dy = (float)(p.y - g_dragFrom.y);
        if (std::fabs(dx) > 3 || std::fabs(dy) > 3) g_dragMoved = true;
        if (g_dragMoved) { g_w[g_drag].x = g_dragX0 + dx; g_w[g_drag].y = g_dragY0 + dy; }
        return true;
    }
    if (kind == 2) {
        if (g_drag < 0) return false;
        int d = g_drag;
        g_drag = -1;
        ReleaseCapture();
        if (g_dragMoved) { Save(); return true; }
        // a click without moving
        Widget& w = g_w[d];
        if (w.type == wNote) {
            g_editNote = d;
            g_noteEdit.text = w.text;
        } else if (w.type == wWeather && !g_cityEdit) {
            g_cityEdit = true;
            g_cityField.text = SettingS(L"weatherCity", L"");
        } else if (w.type == wMusic) {
            D2D1_RECT_F r = RectOf(w, 0, 0);
            if (sx > r.right - S(48) && sy < r.top + S(48)) media::Command(1);   // play/pause
        } else if (w.type == wCalendar) {
            ShellExecuteW(nullptr, L"open", L"outlookcal:", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (w.type >= wk::kFirstExtra) {
            D2D1_RECT_F r = RectOf(w, 0, 0);
            wk::ClickExtra(w.type, sx - r.left, sy - r.top, r);
        }
        return true;
    }
    // down
    if (g_editNote >= 0) {
        D2D1_RECT_F r = RectOf(g_w[g_editNote], 0, 0);
        if (!(sx >= r.left && sx < r.right && sy >= r.top && sy < r.bottom)) {
            g_w[g_editNote].text = g_noteEdit.text;
            g_editNote = -1;
            Save();
        } else {
            return true;
        }
    }
    for (int i = (int)g_w.size() - 1; i >= 0; --i) {
        D2D1_RECT_F r = RectOf(g_w[i], 0, 0);
        if (g_editing && std::hypot(sx - (r.left + S(4)), sy - (r.top + S(4))) < S(13)) {
            g_w.erase(g_w.begin() + i);
            Save();
            return true;
        }
        if (sx >= r.left && sx < r.right && sy >= r.top && sy < r.bottom) {
            if (button == 1) {
                // right click: size and remove
                std::vector<MenuItem> m;
                MenuItem wide;
                wide.text = g_w[i].wide ? T(L"Klein", L"Small") : T(L"Mittel", L"Medium");
                wide.action = [i] { if (i < (int)g_w.size()) { g_w[i].wide = !g_w[i].wide; Save(); macdesk::Refresh(); } };
                MenuItem rm;
                rm.text = T(L"Widget entfernen", L"Remove Widget");
                rm.action = [i] { if (i < (int)g_w.size()) { g_w.erase(g_w.begin() + i); Save(); macdesk::Refresh(); } };
                MenuItem ed;
                ed.text = T(L"Widgets bearbeiten …", L"Edit Widgets…");
                ed.action = [] { ShowDesktopWidgetsGallery(); };
                m.push_back(wide);
                m.push_back(rm);
                m.push_back(MenuItem::Sep());
                m.push_back(ed);
                static PopupMenu* pm = nullptr;
                if (!pm) pm = new PopupMenu();
                pm->open(std::move(m), (int)sx, (int)sy);
                return true;
            }
            if (g_cityEdit && g_w[i].type != wWeather) g_cityEdit = false;
            g_drag = i;
            g_dragMoved = false;
            GetCursorPos(&g_dragFrom);
            g_dragX0 = g_w[i].x;
            g_dragY0 = g_w[i].y;
            return true;
        }
    }
    g_cityEdit = false;
    return false;
}

// Typing into a note or the weather place (called by the desktop window).
bool DesktopWidgetsKey(UINT vk) {
    if (wk::KeyExtra(vk)) { macdesk::Refresh(); return true; }
    if (g_editNote >= 0) {
        if (vk == VK_ESCAPE) { g_w[g_editNote].text = g_noteEdit.text; g_editNote = -1; Save(); return true; }
        if (vk == VK_RETURN) { g_noteEdit.text += L"\n"; return true; }
        g_noteEdit.onKey(vk);
        return true;
    }
    if (g_cityEdit) {
        if (vk == VK_ESCAPE) { g_cityEdit = false; return true; }
        if (vk == VK_RETURN) {
            SetSettingS(L"weatherCity", g_cityField.text);
            g_cityEdit = false;
            g_weather = Weather();
            FetchWeather(true);
            return true;
        }
        g_cityField.onKey(vk);
        return true;
    }
    return false;
}
bool DesktopWidgetsChar(wchar_t c) {
    if (wk::CharExtra(c)) { macdesk::Refresh(); return true; }
    if (g_editNote >= 0) return g_noteEdit.onChar(c);
    if (g_cityEdit) return g_cityField.onChar(c);
    return false;
}

void CloseWidgetsGallery() { if (g_gallery) g_gallery->close(); }


// ---- shared with widgets2.cpp (widgetkit.h) ----
namespace wk {

const std::vector<Info>& Catalog() {
    static const std::vector<Info> list = {
        {wClock, L"Uhr", L"Clock", cTime, false}, {30 + 7, L"Weltuhr", L"World Clock", cTime, true}, {31 + 7, L"Digitaluhr", L"Digital Clock", cTime, false},
        {32 + 7, L"Stoppuhr", L"Stopwatch", cTime, false}, {33 + 7, L"Timer", L"Timer", cTime, false}, {34 + 7, L"Countdown", L"Countdown", cTime, false},
        {35 + 7, L"Kalenderwoche", L"Week Number", cTime, false}, {36 + 7, L"Jahresfortschritt", L"Year Progress", cTime, false},
        {37 + 7, L"Tagesfortschritt", L"Day Progress", cTime, false}, {38 + 7, L"Mondphase", L"Moon Phase", cTime, false},
        {wCalendar, L"Kalender", L"Calendar", cCalendar, false}, {39 + 7, L"Tag groß", L"Big Day", cCalendar, false},
        {40 + 7, L"Woche", L"Week", cCalendar, true}, {41 + 7, L"Feiertage", L"Holidays", cCalendar, false},
        {wWeather, L"Wetter", L"Weather", cWeather, true}, {0 + 7, L"Stündlich", L"Hourly", cWeather, true}, {1 + 7, L"5 Tage", L"5 Days", cWeather, true},
        {2 + 7, L"UV-Index", L"UV Index", cWeather, false}, {3 + 7, L"Luftqualität", L"Air Quality", cWeather, false},
        {4 + 7, L"Sonne", L"Sunrise & Sunset", cWeather, false}, {5 + 7, L"Wind", L"Wind", cWeather, false},
        {wSystem, L"System", L"System", cSystem, true}, {wBattery, L"Batterie", L"Battery", cSystem, false},
        {6 + 7, L"CPU-Verlauf", L"CPU History", cSystem, true}, {7 + 7, L"RAM-Verlauf", L"Memory History", cSystem, true},
        {8 + 7, L"Laufwerke", L"Drives", cSystem, false}, {9 + 7, L"Netzwerk", L"Network", cSystem, false}, {10 + 7, L"WLAN", L"Wi-Fi", cSystem, false},
        {11 + 7, L"IP-Adresse", L"IP Address", cSystem, false}, {12 + 7, L"Betriebszeit", L"Uptime", cSystem, false},
        {13 + 7, L"Top-Apps", L"Top Apps", cSystem, false}, {14 + 7, L"Bildschirm", L"Display", cSystem, false}, {15 + 7, L"Windows", L"Windows", cSystem, false},
        {16 + 7, L"Zuletzt geöffnet", L"Recent Files", cFiles, false}, {17 + 7, L"Neueste Downloads", L"Latest Downloads", cFiles, false},
        {18 + 7, L"Bildschirmfotos", L"Screenshots", cFiles, false}, {19 + 7, L"Papierkorb", L"Trash", cFiles, false},
        {20 + 7, L"Lieblingsordner", L"Favourite Folders", cFiles, false}, {21 + 7, L"Speicherplatz", L"Storage", cFiles, false},
        {22 + 7, L"Favoriten", L"Favourites", cApps, false}, {23 + 7, L"Zuletzt benutzt", L"Recent Apps", cApps, false},
        {24 + 7, L"Kurzbefehle", L"Shortcuts", cApps, false}, {25 + 7, L"Schalter", L"Switches", cApps, false}, {26 + 7, L"Quasar fragen", L"Ask Quasar", cApps, false},
        {wNote, L"Notiz", L"Note", cProductivity, false}, {27 + 7, L"Erinnerungen", L"Reminders", cProductivity, false},
        {28 + 7, L"Pomodoro", L"Pomodoro", cProductivity, false}, {29 + 7, L"Zähler", L"Counter", cProductivity, false},
        {42 + 7, L"Gewohnheiten", L"Habits", cProductivity, false}, {43 + 7, L"Wasser", L"Water", cProductivity, false}, {44 + 7, L"Zitat des Tages", L"Quote of the Day", cProductivity, true},
        {wMusic, L"Musik", L"Music", cMedia, false}, {45 + 7, L"Lautstärke", L"Volume", cMedia, false}, {46 + 7, L"Fotos", L"Photos", cMedia, false},
        {47 + 7, L"Musik groß", L"Music Large", cMedia, true}, {48 + 7, L"Audioausgabe", L"Sound Output", cMedia, false}, {49 + 7, L"Mikrofon", L"Microphone", cMedia, false},
    };
    return list;
}

std::wstring CatName(int c) {
    switch (c) {
    case cTime: return T(L"Uhr", L"Clock");
    case cCalendar: return T(L"Kalender", L"Calendar");
    case cWeather: return T(L"Wetter", L"Weather");
    case cSystem: return T(L"System", L"System");
    case cFiles: return T(L"Dateien", L"Files");
    case cApps: return T(L"Apps", L"Apps");
    case cProductivity: return T(L"Produktivität", L"Productivity");
    default: return T(L"Medien", L"Media");
    }
}

void Ring(ID2D1DeviceContext* dc, float cx, float cy, float rad, float frac, D2D1_COLOR_F c, D2D1_COLOR_F track, float wdt) {
    q::Ring(dc, cx, cy, rad, frac, c, track, wdt);
}
void Refresh() { macdesk::Refresh(); }
const Weather& WeatherNow() { FetchWeather(false); return g_weather; }
bool CityEditing() { return g_cityEdit; }
void StartCityEdit() { g_cityEdit = true; g_cityField.text = SettingS(L"weatherCity", L""); }
std::wstring WeatherText(int code) { return q::WeatherText(code); }

void DrawCityEdit(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p) {
    float pad = S(16);
    DrawText(dc, T(L"Ort für das Wetter:", L"Place for the weather:"), Font(S(12), Weight::Semibold), D2D1::RectF(r.left + pad, r.top + pad, r.right - pad, r.top + pad + S(16)), p.sub);
    D2D1_RECT_F fr = D2D1::RectF(r.left + pad, r.top + pad + S(24), r.right - pad, r.top + pad + S(52));
    dc->FillRoundedRectangle(D2D1::RoundedRect(fr, S(8), S(8)), Brush(dc, Rgba(1, 1, 1, 0.14f)));
    DrawText(dc, g_cityField.text + (g_cityField.caretOn ? L"|" : L""), Font(S(14)), D2D1::RectF(fr.left + S(10), fr.top, fr.right - S(10), fr.bottom), p.fg, true);
    AiDrawWrapped(dc, T(L"Enter speichert. Gesendet wird nur dieser Ort (Open-Meteo).", L"Enter saves. Only this place is sent (Open-Meteo)."),
                  AiWrapFont(S(10.5f)), D2D1::RectF(r.left + pad, fr.bottom + S(8), r.right - pad, r.bottom - S(6)), p.sub);
}

// Sun, cloud, rain, snow or lightning as simple shapes.
void DrawWeatherGlyph(ID2D1DeviceContext* dc, float cx, float cy, float s, int code, const Pal& p) {
    D2D1_COLOR_F sun = p.dim ? p.fg : Hex(0xFFCC00), cloud = p.dim ? p.fg : Rgba(1, 1, 1, 0.95f), drop = p.dim ? p.fg : Hex(0x5AC8FA);
    bool clear = code == 0, partly = code == 1 || code == 2;
    if (clear || partly) {
        float sx = partly ? cx - s * 0.18f : cx, sy = partly ? cy - s * 0.15f : cy, sr = s * (partly ? 0.22f : 0.28f);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), sr, sr), Brush(dc, sun));
        if (clear)
            for (int i = 0; i < 8; ++i) {
                float a = i * 3.14159265f / 4;
                dc->DrawLine(D2D1::Point2F(sx + cosf(a) * sr * 1.35f, sy + sinf(a) * sr * 1.35f), D2D1::Point2F(sx + cosf(a) * sr * 1.75f, sy + sinf(a) * sr * 1.75f), Brush(dc, sun), s * 0.06f);
            }
        if (clear) return;
    }
    // cloud
    float k = s * 0.5f, by = cy + s * 0.08f;
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - k * 0.35f, by), k * 0.38f, k * 0.32f), Brush(dc, cloud));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + k * 0.05f, by - k * 0.22f), k * 0.45f, k * 0.42f), Brush(dc, cloud));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + k * 0.45f, by), k * 0.36f, k * 0.30f), Brush(dc, cloud));
    dc->FillRectangle(D2D1::RectF(cx - k * 0.35f, by, cx + k * 0.45f, by + k * 0.30f), Brush(dc, cloud));
    bool rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82), snow = (code >= 71 && code <= 77) || code == 85 || code == 86, storm = code >= 95;
    for (int i = 0; i < 3; ++i) {
        float x = cx - k * 0.3f + i * k * 0.32f, y = by + k * 0.48f;
        if (rain) dc->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(x - k * 0.08f, y + k * 0.26f), Brush(dc, drop), s * 0.06f);
        if (snow) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y + k * 0.12f), s * 0.04f, s * 0.04f), Brush(dc, cloud));
    }
    if (storm) {
        ComPtr<ID2D1PathGeometry> g2;
        gfx.d2d->CreatePathGeometry(&g2);
        ComPtr<ID2D1GeometrySink> sk;
        g2->Open(&sk);
        sk->BeginFigure(D2D1::Point2F(cx + k * 0.05f, by + k * 0.35f), D2D1_FIGURE_BEGIN_FILLED);
        sk->AddLine(D2D1::Point2F(cx - k * 0.15f, by + k * 0.75f));
        sk->AddLine(D2D1::Point2F(cx + k * 0.02f, by + k * 0.72f));
        sk->AddLine(D2D1::Point2F(cx - k * 0.08f, by + k * 1.05f));
        sk->AddLine(D2D1::Point2F(cx + k * 0.22f, by + k * 0.6f));
        sk->AddLine(D2D1::Point2F(cx + k * 0.05f, by + k * 0.62f));
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();
        dc->FillGeometry(g2.Get(), Brush(dc, p.dim ? p.fg : Hex(0xFFCC00)));
    }
}

} // namespace wk

} // namespace q
