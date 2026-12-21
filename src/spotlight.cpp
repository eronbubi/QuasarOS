// QuasarOS - Spotlight: search apps, files, settings, calculate, search the web.
#include "shell.h"
#include "clipboard.h"
#include "qapps.h"
#include "notes.h"
#include "shortcuts.h"
#include "reminders.h"
#include "calendar.h"
#include "textfield.h"
#include "ai.h"
#include <thread>
#include <mutex>
#include <atomic>

namespace q {

// ---- Calculator -----------------------------------------------------------
struct Calc {
    const wchar_t* p;
    bool ok = true;
    int depth = 0;
    void ws() { while (*p == L' ') ++p; }
    double num() {
        ws();
        if (++depth > 64) { ok = false; return 0; }   // pasted "((((..." must not overflow the stack
        struct Leave { int& d; ~Leave() { --d; } } leave{depth};
        if (*p == L'(') { ++p; double v = expr(); ws(); if (*p == L')') ++p; else ok = false; return v; }
        if (*p == L'-') { ++p; return -factor(); }
        if (*p == L'+') { ++p; return factor(); }
        std::wstring raw;
        while (iswdigit(*p) || *p == L'.' || *p == L',') { raw += *p; ++p; }
        if (raw.empty()) { ok = false; return 0; }
        // One separator is the decimal point ("1,5" or "1.5"). Several are thousands groups
        // ("1.000.000" or "1,000,000"), valid only in groups of three digits.
        size_t seps = std::count_if(raw.begin(), raw.end(), [](wchar_t c) { return c == L'.' || c == L','; });
        std::wstring s;
        if (seps <= 1) {
            for (wchar_t c : raw) s += c == L',' ? L'.' : c;
        } else {
            size_t first = raw.find_first_of(L".,");
            if (first == 0 || first > 3) { ok = false; return 0; }
            size_t run = 0;
            for (size_t i = first + 1; i <= raw.size(); ++i) {
                if (i == raw.size() || raw[i] == L'.' || raw[i] == L',') {
                    if (run != 3) { ok = false; return 0; }
                    run = 0;
                } else ++run;
            }
            for (wchar_t c : raw) if (iswdigit(c)) s += c;
        }
        return _wtof(s.c_str());
    }
    double factor() {
        double b = num();
        ws();
        if (*p == L'^') { ++p; return std::pow(b, factor()); }
        return b;
    }
    double term() {
        double v = factor();
        for (;;) {
            ws();
            if (*p == L'*' || *p == L'x' || *p == L'\u00D7') { ++p; v *= factor(); }
            else if (*p == L'/' || *p == L':' || *p == L'\u00F7') { ++p; v /= factor(); }
            else if (*p == L'%') { ++p; v /= 100.0; }
            else return v;
        }
    }
    double expr() {
        double v = term();
        for (;;) {
            ws();
            if (*p == L'+') { ++p; v += term(); }
            else if (*p == L'-') { ++p; v -= term(); }
            else return v;
        }
    }
};

static bool TryCalc(const std::wstring& q, std::wstring& out) {
    bool hasOp = false, hasDigit = false;
    for (wchar_t c : q) {
        if (iswdigit(c)) hasDigit = true;
        else if (wcschr(L"+-*/^:x()%\u00D7\u00F7", c)) hasOp = true;
        else if (c != L' ' && c != L'.' && c != L',') return false;
    }
    if (!hasOp || !hasDigit) return false;
    Calc c{q.c_str()};
    double v = c.expr();
    c.ws();
    if (!c.ok || *c.p || !std::isfinite(v)) return false;
    wchar_t buf[64];
    swprintf_s(buf, L"%.10g", v);
    out = buf;
    wchar_t dec = DecimalSeparator();
    if (dec != L'.') for (wchar_t& ch : out) if (ch == L'.') ch = dec;
    return true;
}

// ---- Conversions (3.1): "10 km in mi", "72 °F to °C", "5 GB in MB", offline ----------------
struct Unit { const wchar_t* names; int cat; double factor; const wchar_t* symbol; };
// cat: 0 length (m), 1 mass (kg), 2 volume (l), 3 speed (m/s), 4 area (m²), 5 data (byte), 6 time (s),
// 7 temperature (special), 8 energy (J), 9 pressure (Pa). names: aliases separated by '|'.
static const Unit kUnits[] = {
    {L"mm|millimeter|millimetre|millimeters", 0, 0.001, L"mm"}, {L"cm|zentimeter|centimeter|centimetre|centimeters", 0, 0.01, L"cm"},
    {L"m|meter|metre|meters|metres", 0, 1, L"m"}, {L"km|kilometer|kilometre|kilometers|kilometres", 0, 1000, L"km"},
    {L"in|inch|inches|zoll|\"", 0, 0.0254, L"in"}, {L"ft|foot|feet|fuss|fuß|'", 0, 0.3048, L"ft"}, {L"yd|yard|yards", 0, 0.9144, L"yd"},
    {L"mi|mile|miles|meile|meilen", 0, 1609.344, L"mi"}, {L"nmi|seemeile|seemeilen|nautical", 0, 1852, L"nmi"},
    {L"mg|milligramm|milligram", 1, 1e-6, L"mg"}, {L"g|gramm|gram|grams|gramme", 1, 0.001, L"g"}, {L"kg|kilo|kilogramm|kilogram|kilograms", 1, 1, L"kg"},
    {L"t|tonne|tonnen|tonnes|ton", 1, 1000, L"t"}, {L"oz|ounce|ounces|unze|unzen", 1, 0.028349523125, L"oz"},
    {L"lb|lbs|pound|pounds", 1, 0.45359237, L"lb"}, {L"st|stone", 1, 6.35029318, L"st"},
    {L"ml|milliliter|millilitre", 2, 0.001, L"ml"}, {L"cl|zentiliter|centiliter", 2, 0.01, L"cl"}, {L"dl|deziliter|deciliter", 2, 0.1, L"dl"},
    {L"l|liter|litre|liters|litres", 2, 1, L"l"}, {L"m3|m³|kubikmeter|cubicmeter", 2, 1000, L"m³"},
    {L"gal|gallon|gallons|gallone|gallonen", 2, 3.785411784, L"gal"}, {L"qt|quart|quarts", 2, 0.946352946, L"qt"},
    {L"pt|pint|pints", 2, 0.473176473, L"pt"}, {L"cup|cups|tasse|tassen", 2, 0.2365882365, L"cup"},
    {L"floz|fl.oz|fluidounce", 2, 0.0295735295625, L"fl oz"}, {L"tbsp|el|esslöffel|tablespoon", 2, 0.01478676478125, L"tbsp"},
    {L"tsp|tl|teelöffel|teaspoon", 2, 0.00492892159375, L"tsp"},
    {L"m/s|mps", 3, 1, L"m/s"}, {L"km/h|kmh|kph|kmph", 3, 1 / 3.6, L"km/h"}, {L"mph", 3, 0.44704, L"mph"},
    {L"kn|kt|knot|knots|knoten", 3, 1852.0 / 3600.0, L"kn"}, {L"ft/s|fps", 3, 0.3048, L"ft/s"},
    {L"mm2|mm²", 4, 1e-6, L"mm²"}, {L"cm2|cm²", 4, 1e-4, L"cm²"}, {L"m2|m²|qm", 4, 1, L"m²"}, {L"km2|km²", 4, 1e6, L"km²"},
    {L"ha|hektar|hectare|hectares", 4, 1e4, L"ha"}, {L"acre|acres", 4, 4046.8564224, L"acre"},
    {L"sqft|ft2|ft²", 4, 0.09290304, L"ft²"}, {L"sqmi|mi2|mi²", 4, 2589988.110336, L"mi²"},
    {L"b|byte|bytes", 5, 1, L"B"}, {L"kb|kilobyte|kilobytes", 5, 1e3, L"KB"}, {L"mb|megabyte|megabytes", 5, 1e6, L"MB"},
    {L"gb|gigabyte|gigabytes", 5, 1e9, L"GB"}, {L"tb|terabyte|terabytes", 5, 1e12, L"TB"},
    {L"kib", 5, 1024.0, L"KiB"}, {L"mib", 5, 1048576.0, L"MiB"}, {L"gib", 5, 1073741824.0, L"GiB"}, {L"tib", 5, 1099511627776.0, L"TiB"},
    {L"bit|bits", 5, 0.125, L"bit"}, {L"kbit", 5, 125, L"kbit"}, {L"mbit", 5, 125000, L"Mbit"}, {L"gbit", 5, 125000000, L"Gbit"},
    {L"ms|millisekunde|millisekunden|millisecond|milliseconds", 6, 0.001, L"ms"},
    {L"s|sek|sec|sekunde|sekunden|second|seconds", 6, 1, L"s"}, {L"min|minute|minuten|minutes", 6, 60, L"min"},
    {L"h|std|stunde|stunden|hour|hours", 6, 3600, L"h"}, {L"d|tag|tage|day|days", 6, 86400, L"d"},
    {L"wk|woche|wochen|week|weeks", 6, 604800, L"wk"}, {L"yr|jahr|jahre|year|years", 6, 31557600, L"yr"},
    {L"c|°c|celsius|grad", 7, 0, L"°C"}, {L"f|°f|fahrenheit", 7, 1, L"°F"}, {L"k|kelvin", 7, 2, L"K"},
    {L"j|joule", 8, 1, L"J"}, {L"kj|kilojoule", 8, 1000, L"kJ"}, {L"cal|kalorie", 8, 4.184, L"cal"}, {L"kcal|kalorien|calories", 8, 4184, L"kcal"},
    {L"wh", 8, 3600, L"Wh"}, {L"kwh", 8, 3.6e6, L"kWh"},
    {L"pa|pascal", 9, 1, L"Pa"}, {L"hpa|hektopascal", 9, 100, L"hPa"}, {L"bar", 9, 1e5, L"bar"}, {L"psi", 9, 6894.757293168, L"psi"},
    {L"atm", 9, 101325, L"atm"},
};

static const Unit* FindUnit(std::wstring u) {
    if (u.size() > 1 && u.back() == L'.') u.pop_back();
    for (auto& x : kUnits) {
        std::wstring names = x.names;
        size_t a = 0;
        for (;;) {
            size_t b = names.find(L'|', a);
            if (names.compare(a, b == std::wstring::npos ? std::wstring::npos : b - a, u) == 0 && !u.empty()) return &x;
            if (b == std::wstring::npos) break;
            a = b + 1;
        }
    }
    return nullptr;
}

static double ToKelvin(double v, double kind) { return kind == 0 ? v + 273.15 : kind == 1 ? (v - 32) * 5 / 9 + 273.15 : v; }
static double FromKelvin(double k, double kind) { return kind == 0 ? k - 273.15 : kind == 1 ? (k - 273.15) * 9 / 5 + 32 : k; }

static bool TryConvert(const std::wstring& query, std::wstring& out, std::wstring& from) {
    std::wstring q = ToLower(query);
    // tokens: the number, the first unit, an optional "in"/"to"/..., the second unit
    size_t i = 0;
    auto skip = [&] { while (i < q.size() && iswspace(q[i])) ++i; };
    skip();
    size_t ns = i;
    bool neg = i < q.size() && q[i] == L'-';
    if (neg) ++i;
    while (i < q.size() && (iswdigit(q[i]) || q[i] == L'.' || q[i] == L',' || q[i] == L'\'' && i + 1 < q.size() && iswdigit(q[i + 1]))) ++i;
    std::wstring num = q.substr(ns, i - ns);
    if (num.empty() || num == L"-") return false;
    // 1'000 and 1.000,5 (German) and 1,000.5 (English)
    num.erase(std::remove(num.begin(), num.end(), L'\''), num.end());
    size_t lastDot = num.rfind(L'.'), lastComma = num.rfind(L',');
    // "1,000" with a point as the decimal separator (English) is a thousand, not one
    bool thousands = DecimalSeparator() == L'.' && lastDot == std::wstring::npos && lastComma != std::wstring::npos &&
                     num.size() - lastComma == 4;
    if (!thousands && lastComma != std::wstring::npos && (lastDot == std::wstring::npos || lastComma > lastDot)) {
        num.erase(std::remove(num.begin(), num.end(), L'.'), num.end());
        std::replace(num.begin(), num.end(), L',', L'.');
    } else {
        num.erase(std::remove(num.begin(), num.end(), L','), num.end());
    }
    wchar_t* end = nullptr;
    double v = wcstod(num.c_str(), &end);
    if (!end || *end || !std::isfinite(v)) return false;
    std::vector<std::wstring> words;
    for (;;) {
        skip();
        if (i >= q.size()) break;
        size_t ws = i;
        while (i < q.size() && !iswspace(q[i])) ++i;
        words.push_back(q.substr(ws, i - ws));
    }
    // "°f to °c", "f in c": allow the separators between units
    static const wchar_t* seps[] = {L"in", L"to", L"nach", L"zu", L"als", L"into", L"->", L"=", L"→", L"en", L"в"};
    if (words.size() == 3) {
        bool sep = false;
        for (auto* s2 : seps) if (words[1] == s2) sep = true;
        if (!sep) return false;
        words.erase(words.begin() + 1);
    }
    if (words.size() != 2) return false;
    const Unit *a = FindUnit(words[0]), *b = FindUnit(words[1]);
    if (!a || !b || a->cat != b->cat || a == b) return false;
    double r;
    if (a->cat == 7) r = FromKelvin(ToKelvin(v, a->factor), b->factor);
    else r = v * a->factor / b->factor;
    if (!std::isfinite(r)) return false;
    wchar_t dec = DecimalSeparator();
    auto fmt = [dec](double x) {
        wchar_t buf[64];
        double ax = fabs(x);
        if (ax != 0 && (ax >= 1e12 || ax < 1e-4)) swprintf_s(buf, L"%.6g", x);
        else {
            // about six significant digits, at most four after the point
            int intDigits = ax < 1 ? 1 : (int)floor(log10(ax)) + 1;
            swprintf_s(buf, L"%.*f", std::clamp(6 - intDigits, 0, 4), x);
            std::wstring s3 = buf;
            if (s3.find(L'.') != std::wstring::npos) {
                while (!s3.empty() && s3.back() == L'0') s3.pop_back();
                if (!s3.empty() && s3.back() == L'.') s3.pop_back();
            }
            if (s3 == L"-0") s3 = L"0";
            wcscpy_s(buf, s3.c_str());
        }
        std::wstring s4 = buf;
        if (dec != L'.') for (wchar_t& ch : s4) if (ch == L'.') ch = dec;
        return s4;
    };
    out = fmt(r) + L" " + b->symbol;
    from = fmt(v) + L" " + a->symbol;
    return true;
}

// ---- Colour tags from Dateien (3.1): typing a tag colour lists its files ----------------
// i18n-table: {de, en} pairs below are translated with T()
static const wchar_t* kTagNames[7][2] = {{L"Rot", L"Red"}, {L"Orange", L"Orange"}, {L"Gelb", L"Yellow"}, {L"Grün", L"Green"},
                                         {L"Blau", L"Blue"}, {L"Lila", L"Purple"}, {L"Grau", L"Grey"}};

// The colour a query names ("rot", "#red", "tag blau"), or -1.
static int TagColorOf(std::wstring q) {
    if (!q.empty() && q[0] == L'#') q.erase(0, 1);
    if (q.rfind(L"tag ", 0) == 0) q.erase(0, 4);
    if (q.size() < 3) return -1;
    for (int i = 0; i < 7; ++i)
        if (q == ToLower(T(kTagNames[i][0], kTagNames[i][1])) || q == ToLower(kTagNames[i][0]) || q == ToLower(kTagNames[i][1]) ||
            (i == 6 && q == L"gray"))
            return i;
    return -1;
}

// Paths with that colour from file-tags.txt (written by Dateien), only those that still exist.
static std::vector<std::wstring> TaggedFiles(int color, size_t max) {
    std::vector<std::wstring> out;
    HANDLE f = CreateFileW((g.dataDir + L"\\file-tags.txt").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return out;
    std::string bytes;
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < 8 * 1024 * 1024) {
        bytes.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        if (!ReadFile(f, bytes.data(), (DWORD)bytes.size(), &got, nullptr)) got = 0;
        bytes.resize(got);
    }
    CloseHandle(f);
    std::wstring text = Utf8ToWide(bytes);
    size_t a = 0;
    while (a < text.size() && out.size() < max) {
        size_t b = text.find(L'\n', a);
        std::wstring line = text.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
        a = b == std::wstring::npos ? text.size() : b + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t sp = line.find(L' ');
        if (sp == std::wstring::npos) continue;
        int bits = _wtoi(line.substr(0, sp).c_str());
        std::wstring path = line.substr(sp + 1);
        std::replace(path.begin(), path.end(), L'/', L'\\');
        if ((bits & (1 << color)) && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) out.push_back(path);
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& x, const std::wstring& y) { return _wcsicmp(PathFindFileNameW(x.c_str()), PathFindFileNameW(y.c_str())) < 0; });
    return out;
}

// ---- File index (built once in the background) ----------------------------
static std::mutex g_fileMx;
static std::vector<std::pair<std::wstring, std::wstring>> g_files;   // lowercase name, full path
static std::atomic<bool> g_indexing{false}, g_indexed{false};

static void ScanDir(const std::wstring& dir, int depth, std::vector<std::pair<std::wstring, std::wstring>>& out) {
    if (depth < 0 || out.size() > 8000) return;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        out.push_back({ToLower(fd.cFileName), full});
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            ScanDir(full, depth - 1, out);
    } while (FindNextFileW(f, &fd) && out.size() <= 8000);
    FindClose(f);
}

static std::atomic<double> g_indexTime{0};

// Indexes the user folders in the background; again when the index is older than 5 minutes.
static void StartIndex() {
    if (g_indexed && NowSeconds() - g_indexTime.load() < 300) return;
    if (g_indexing.exchange(true)) return;
    std::thread([] {
        std::vector<std::pair<std::wstring, std::wstring>> out;
        const KNOWNFOLDERID* ids[] = {&FOLDERID_Desktop, &FOLDERID_Documents, &FOLDERID_Downloads, &FOLDERID_Pictures,
                                      &FOLDERID_Music, &FOLDERID_Videos};
        for (auto id : ids) {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &p))) { ScanDir(p, 3, out); CoTaskMemFree(p); }
        }
        std::lock_guard<std::mutex> l(g_fileMx);
        g_files = std::move(out);
        g_indexed = true;
        g_indexTime = NowSeconds();
        g_indexing = false;
    }).detach();
}

// ---- Results --------------------------------------------------------------
struct Result {
    std::wstring section, title, subtitle, icon;
    int glyph = 0;                    // 0 icon, 1 calculator, 2 web, 3 settings, 4 Quasar, 5 clipboard text, 6 clipboard picture
    std::vector<uint32_t> thumb;      // clipboard picture preview (premultiplied BGRA)
    int tw = 0, th = 0;
    std::function<void()> open;
    bool keepOpen = false;            // the action keeps Spotlight open (Ask Quasar)
};

static int Score(const std::wstring& name, const std::wstring& q) {
    std::wstring n = ToLower(name);
    size_t p = n.find(q);
    if (p == std::wstring::npos) return -1;
    if (p == 0) return 100 - (int)std::min<size_t>(n.size(), 60);
    if (n[p - 1] == L' ' || n[p - 1] == L'-' || n[p - 1] == L'.') return 70 - (int)std::min<size_t>(n.size(), 60);
    return 30 - (int)std::min<size_t>(n.size(), 30);
}

struct SettingEntry { const wchar_t* de; const wchar_t* en; const wchar_t* uri; };
// i18n-table: {de, en} pairs below are translated with T()
static const SettingEntry kSettings[] = {
    {L"WLAN", L"Wi-Fi", L"ms-settings:network-wifi"}, {L"Bluetooth", L"Bluetooth", L"ms-settings:bluetooth"},
    {L"Bildschirm", L"Displays", L"ms-settings:display"}, {L"Ton", L"Sound", L"ms-settings:sound"},
    {L"Hintergrundbild", L"Wallpaper", L"ms-settings:personalization-background"},
    {L"Mitteilungen", L"Notifications", L"ms-settings:notifications"}, {L"Datenschutz", L"Privacy", L"ms-settings:privacy"},
    {L"Softwareupdate", L"Software Update", L"ms-settings:windowsupdate"}, {L"Apps", L"Apps", L"ms-settings:appsfeatures"},
    {L"Maus", L"Mouse", L"ms-settings:mousetouchpad"}, {L"Tastatur", L"Keyboard", L"ms-settings:typing"},
    {L"Energie", L"Energy", L"ms-settings:powersleep"}, {L"Speicher", L"Storage", L"ms-settings:storagesense"},
    {L"Drucker", L"Printers", L"ms-settings:printers"}, {L"Netzwerk", L"Network", L"ms-settings:network"},
    {L"Benutzer", L"Users", L"ms-settings:yourinfo"}, {L"Erscheinungsbild", L"Appearance", L"ms-settings:colors"},
    {L"Datum und Uhrzeit", L"Date & Time", L"ms-settings:dateandtime"}, {L"Sprache", L"Language", L"ms-settings:regionlanguage"},
};

class Spotlight : public Layer {
public:
    TextField field;
    std::vector<Result> results;
    int sel = 0;
    Spring appear, panelH;
    bool open = false;
    double openedAt = 0, closedAt = 0;
    AiAnswerView ai;                  // "Ask Quasar" answer shown in the panel

    float fieldW() const { return S(680); }
    float fieldH() const { return S(56); }
    float rowH() const { return S(42); }
    float headH() const { return S(26); }
    float margin() const { return S(40); }
    float panelTop() const { return margin() + fieldH() + S(10); }

    float contentHeight() const {
        if (ai.active()) return ai.height(fieldW());
        if (results.empty()) return 0;
        float hgt = S(8);
        std::wstring last;
        for (auto& r : results) {
            if (r.section != last) { hgt += headH(); last = r.section; }
            hgt += rowH();
        }
        return hgt + S(8);
    }

    void init() {
        create(L"QuasarOS Spotlight", true);
        RECT m = g.monitor;
        int W = (int)(fieldW() + 2 * margin());
        int H = (int)(margin() * 2 + fieldH() + S(10) + S(560));
        setBounds(m.left + (m.right - m.left - W) / 2, m.top + (int)((m.bottom - m.top) * 0.20f) - (int)margin(), W, H);
        appear.stiffness = 520; appear.damping = 30;   // springy, like macOS
        panelH.stiffness = 600; panelH.damping = 50;
        shell.add(this);
    }

    void toggle() {
        if (open) { close(); return; }
        // A click on the menu bar's search icon first closes Spotlight through the global click,
        // then toggles: do not open it again right away.
        if (NowSeconds() - closedAt < 0.25) return;
        open = true;
        openedAt = NowSeconds();
        ai.cancel();
        field.text.clear();
        results.clear();
        sel = 0;
        appear.snap(0); appear.target = 1;
        panelH.snap(0);
        StartIndex();
        search();   // an empty field shows the clipboard history
        updateRegion();
        show(true, true);
        apps::ForceForeground(hwnd);
        SetFocus(hwnd);
        SetTimer(hwnd, 1, 530, nullptr);
    }

    void close() {
        if (!open) return;
        open = false;
        ai.cancel();
        closedAt = NowSeconds();
        KillTimer(hwnd, 1);
        show(false);
    }

    void updateRegion() {
        float m = margin();
        std::vector<RegionRect> rr{{RectF(m - S(6), m - S(6), fieldW() + S(12), fieldH() + S(12)), fieldH() / 2 + S(6)}};
        float ph = std::max(panelH.x, panelH.target);
        if (ph > 1) rr.push_back({RectF(m - S(6), panelTop() - S(6), fieldW() + S(12), ph + S(12)), S(24)});
        setHitRegion(rr);
    }

    // ---- Quasar Intelligence: the answer streams into the panel ----
    void askQuasar() {
        if (!AiEnabled() || AiTrim(field.text).empty()) return;
        results.clear();
        sel = 0;
        ai.start(field.text, [this] {
            panelH.target = std::min(contentHeight(), S(560));
            updateRegion();
            invalidate();
        });
        panelH.target = std::min(contentHeight(), S(560));
        updateRegion();
        invalidate();
    }

    void search() {
        if (ai.active()) ai.cancel();
        results.clear();
        sel = 0;
        std::wstring q = ToLower(field.text);
        while (!q.empty() && q.back() == L' ') q.pop_back();
        while (!q.empty() && q.front() == L' ') q.erase(q.begin());
        if (q.empty() && SettingI(L"clipHistory", 1)) {
            // like macOS 26: what was copied lately, Return puts it back on the clipboard
            int n = 0;
            for (auto& e : clip::Items()) {
                if (n++ >= 8) break;
                results.push_back(ClipResult(e));
            }
        }
        if (!q.empty()) {
            std::wstring calc;
            if (TryCalc(field.text, calc)) {
                Result r;
                r.section = T(L"Rechner", L"Calculator");
                r.title = L"= " + calc;
                r.subtitle = T(L"Eingabetaste kopiert das Ergebnis", L"Return copies the result");
                r.glyph = 1;
                r.open = [calc] { CopyToClipboard(calc); };
                results.push_back(r);
            }
            std::wstring conv, from;
            if (TryConvert(field.text, conv, from)) {
                Result r;
                r.section = T(L"Umrechnen", L"Conversion");
                r.title = conv;
                r.subtitle = from + L" \u00B7 " + T(L"Eingabetaste kopiert das Ergebnis", L"Return copies the result");
                r.glyph = 1;
                r.open = [conv] { CopyToClipboard(conv); };
                results.push_back(r);
            }
            // Apps
            std::vector<std::pair<int, const AppEntry*>> hits;
            for (auto& a : apps::All()) {
                int s = Score(a.name, q);
                if (s >= 0) hits.push_back({s, &a});
            }
            std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first > b.first; });
            int n = 0;
            for (auto& [s, a] : hits) {
                if (n++ >= 6) break;
                Result r;
                r.section = n == 1 ? T(L"Top-Treffer", L"Top Hit") : T(L"Programme", L"Applications");
                r.title = a->name;
                r.subtitle = T(L"Programm", L"Application");
                r.icon = a->iconPath;
                AppEntry copy = *a;
                r.open = [copy] { apps::Launch(copy); };
                results.push_back(r);
            }
            // Settings
            int ns = 0;
            for (auto& se : kSettings) {
                std::wstring name = T(se.de, se.en);
                if ((Score(name, q) < 0 && Score(se.en, q) < 0) || ns >= 3) continue;   // translated or English name
                ++ns;
                Result r;
                r.section = T(L"Systemeinstellungen", L"System Settings");
                r.title = name;
                r.subtitle = T(L"Systemeinstellungen", L"System Settings");
                r.glyph = 3;
                std::wstring uri = se.uri;
                r.open = [uri] { apps::Open(uri); };
                results.push_back(r);
            }
            // 3.0: notes, reminders and events
            if (q.size() >= 2) {
                for (auto& h : notes::Search(field.text, 3)) {
                    Result r;
                    r.section = T(L"Notizen", L"Notes");
                    r.title = h.title;
                    r.subtitle = h.snippet;
                    r.icon = L"quasaros:notes";
                    std::wstring id = h.id;
                    r.open = [id] { qapps::Open(L"notes", id); };
                    results.push_back(r);
                }
                for (auto& h : reminders::Search(field.text, 3)) {
                    Result r;
                    r.section = T(L"Erinnerungen", L"Reminders");
                    r.title = h.title;
                    r.subtitle = h.list + (h.due > 0 ? L" \u00B7 " + store::ShortDate(h.due) : L"");
                    r.icon = L"quasaros:reminders";
                    std::wstring id = h.id;
                    r.open = [id] { qapps::Open(L"reminders", id); };
                    results.push_back(r);
                }
                for (auto& h : shortcuts::Search(field.text, 3)) {   // 3.1: run a shortcut
                    Result r;
                    r.section = T(L"Kurzbefehle", L"Shortcuts");
                    r.title = h.name;
                    r.subtitle = T(L"Kurzbefehl ausführen", L"Run shortcut");
                    r.icon = L"quasaros:shortcuts";
                    std::wstring id = h.id;
                    r.open = [id] { shortcuts::Run(id); };
                    results.push_back(r);
                }
                for (auto& o : calendar::Search(field.text, 3)) {
                    Result r;
                    r.section = T(L"Kalender", L"Calendar");
                    r.title = o.title;
                    r.subtitle = store::LongDate(o.start, !o.allDay) + (o.location.empty() ? L"" : L" \u00B7 " + o.location);
                    r.icon = L"quasaros:calendar";
                    std::wstring day = store::DayKey(o.start);
                    r.open = [day] { qapps::Open(L"calendar", day); };
                    results.push_back(r);
                }
            }
            // Tagged files (Dateien's colour tags)
            if (int tc = TagColorOf(q); tc >= 0) {
                for (auto& path : TaggedFiles(tc, 6)) {
                    Result r;
                    r.section = std::wstring(T(L"Tags", L"Tags")) + L" \u00B7 " + T(kTagNames[tc][0], kTagNames[tc][1]);
                    r.title = PathFindFileNameW(path.c_str());
                    r.subtitle = path.substr(0, path.find_last_of(L'\\'));
                    r.icon = path;
                    r.open = [path] { apps::Open(path); };
                    results.push_back(r);
                }
            }
            // Files
            if (q.size() >= 2 && g_indexed) {
                std::vector<std::pair<int, std::wstring>> fh;
                {
                    std::lock_guard<std::mutex> l(g_fileMx);
                    for (auto& [name, path] : g_files) {
                        int s = Score(name, q);
                        if (s >= 0) fh.push_back({s, path});
                        if (fh.size() > 400) break;
                    }
                }
                std::stable_sort(fh.begin(), fh.end(), [](auto& a, auto& b) { return a.first > b.first; });
                int nf = 0;
                for (auto& [s, path] : fh) {
                    if (nf++ >= 5) break;
                    Result r;
                    r.section = T(L"Dokumente", L"Documents");
                    r.title = PathFindFileNameW(path.c_str());
                    std::wstring dir = path.substr(0, path.find_last_of(L'\\'));
                    r.subtitle = dir;
                    r.icon = path;
                    r.open = [path] { apps::Open(path); };
                    results.push_back(r);
                }
            }
            // Clipboard history
            if (SettingI(L"clipHistory", 1)) {
                int nc = 0;
                for (auto& e : clip::Items()) {
                    if (e.image || ToLower(e.text).find(q) == std::wstring::npos) continue;
                    if (nc++ >= 3) break;
                    results.push_back(ClipResult(e));
                }
            }
            // Web
            Result w;
            w.section = T(L"Web", L"Web");
            w.title = TF(L"Im Web suchen: „%s“", L"Search the web for “%s”", field.text);
            w.subtitle = T(L"Standardbrowser", L"Default browser");
            w.glyph = 2;
            std::wstring qs = field.text;
            w.open = [qs] {
                // Percent-encode the UTF-8 bytes; only unreserved characters stay as they are.
                std::string utf8 = WideToUtf8(qs);
                std::wstring u = L"https://www.google.com/search?q=";
                for (unsigned char c : utf8) {
                    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') u += (wchar_t)c;
                    else if (c == ' ') u += L'+';
                    else { wchar_t h[4]; swprintf_s(h, L"%%%02X", c); u += h; }
                }
                apps::Open(u);
            };
            results.push_back(w);
            // Keep sections together in a fixed order after the top hit.
            // Questions: "Ask Quasar" first (Tab asks Quasar for any text).
            if (AiEnabled() && AiLooksLikeQuestion(field.text)) {
                Result ask;
                ask.section = L"Quasar Intelligence";
                ask.title = std::wstring(T(L"Quasar fragen: „", L"Ask Quasar: “")) + field.text + T(L"“", L"”");
                ask.subtitle = T(L"Tab", L"Tab");
                ask.glyph = 4;
                ask.keepOpen = true;
                ask.open = [this] { askQuasar(); };
                results.insert(results.begin(), ask);
            }
        }
        // No scrolling: drop the last rows (never the web search) until everything fits.
        while (contentHeight() > S(560)) {
            int drop = -1;
            for (int i = (int)results.size() - 1; i >= 0; --i)
                if (results[i].glyph != 2 && results[i].glyph != 1) { drop = i; break; }
            if (drop < 0) break;
            results.erase(results.begin() + drop);
        }
        panelH.target = std::min(contentHeight(), S(560));
        updateRegion();
        invalidate();
    }

    static Result ClipResult(const clip::Entry& e) {
        Result r;
        r.section = T(L"Zwischenablage", L"Clipboard");
        wchar_t tm[16];
        swprintf_s(tm, L"%02d:%02d", e.at.wHour, e.at.wMinute);
        if (e.image) {
            r.title = TF(L"Bild %s", L"Picture %s", std::to_wstring(e.w) + L" × " + std::to_wstring(e.h));
            r.glyph = 6;
            r.thumb = e.thumb; r.tw = e.tw; r.th = e.th;
        } else {
            std::wstring t = e.text;
            for (auto& c : t) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            size_t a = t.find_first_not_of(L' ');
            t = a == std::wstring::npos ? L"" : t.substr(a);
            if (t.size() > 90) t = t.substr(0, 90) + L"…";
            r.title = t;
            r.glyph = 5;
        }
        r.subtitle = tm;
        int id = e.id;
        r.open = [id] { clip::Restore(id); };
        return r;
    }

    bool animating() const override { return !appear.settled() || !panelH.settled() || ai.busy(); }
    float appearScale() const override { return 0.94f + 0.06f * appear.x; }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F((float)w / 2, margin() + fieldH() / 2); }
    void update(float dt) override {
        appear.step(dt);
        bool was = panelH.settled();
        panelH.step(dt);
        if (!was || !panelH.settled()) updateRegion();
    }

    void glassShapes(std::vector<GlassShape>& out) override {
        float m = margin();
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        GlassShape f;
        f.rect = RectF(m, m, fieldW(), fieldH());
        f.radius = fieldH() / 2;
        f.opacity = a;
        f.regular = true;
        f.tintBoost = 0.40f;
        f.blurPx = 7;
        f.group = 0;
        out.push_back(f);
        if (panelH.x > 2) {
            GlassShape p;
            p.rect = RectF(m, panelTop(), fieldW(), panelH.x);
            p.radius = S(24);
            p.opacity = a;
            p.regular = true;
            p.tintBoost = 0.52f;
            p.blurPx = 9;
            p.group = 1;
            out.push_back(p);
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        float m = margin();
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.86f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.5f * a) : Rgba(0, 0, 0, 0.45f * a);
        D2D1_COLOR_F accent = Accent(a);
        glyph::Search(dc, m + S(30), m + fieldH() / 2, S(20), sub);
        D2D1_RECT_F tr = D2D1::RectF(m + S(52), m, m + fieldW() - S(20), m + fieldH());
        auto* f = Font(S(22));
        if (field.text.empty()) DrawText(dc, T(L"Spotlight-Suche", L"Spotlight Search"), f, tr, sub);
        else DrawText(dc, field.text, f, tr, label, true);
        if (field.caretOn) {
            float tw = field.text.empty() ? 0 : MeasureText(field.text, f).width;
            float cx = std::min(tr.left + tw + S(1), tr.right);
            dc->FillRectangle(D2D1::RectF(cx, m + S(16), cx + S(2), m + fieldH() - S(16)), Brush(dc, accent));
        }
        if (panelH.x < 4) return;
        dc->PushAxisAlignedClip(RectF(m, panelTop(), fieldW(), panelH.x), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (ai.active()) {
            ai.draw(dc, RectF(m, panelTop(), fieldW(), std::max(panelH.x, ai.height(fieldW()))), a);
            dc->PopAxisAlignedClip();
            return;
        }
        float yy = panelTop() + S(8);
        std::wstring last;
        for (int i = 0; i < (int)results.size(); ++i) {
            auto& r = results[i];
            if (r.section != last) {
                DrawText(dc, r.section, Font(S(11), Weight::Semibold), D2D1::RectF(m + S(20), yy, m + fieldW() - S(20), yy + headH()), sub);
                yy += headH();
                last = r.section;
            }
            bool hot = i == sel;
            if (hot) {
                D2D1_ROUNDED_RECT rr{D2D1::RectF(m + S(8), yy, m + fieldW() - S(8), yy + rowH()), S(10), S(10)};
                dc->FillRoundedRectangle(rr, Brush(dc, accent));
            }
            D2D1_COLOR_F tc = hot ? Rgba(1, 1, 1, a) : label;
            D2D1_COLOR_F sc = hot ? Rgba(1, 1, 1, 0.75f * a) : sub;
            D2D1_RECT_F ir = RectF(m + S(16), yy + S(5), S(32), S(32));
            if (r.glyph == 0 && !r.icon.empty()) DrawAppIcon(dc, r.icon, ir, a);
            else if (r.glyph == 6 && !r.thumb.empty()) {
                // the copied picture itself
                ComPtr<ID2D1Bitmap> bmp;
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(r.tw, r.th), r.thumb.data(), r.tw * 4, bp, &bmp))) {
                    float k = std::min(S(32) / r.tw, S(32) / r.th), iw = r.tw * k, ih = r.th * k;
                    float cx = ir.left + S(16), cy = ir.top + S(16);
                    dc->DrawBitmap(bmp.Get(), D2D1::RectF(cx - iw / 2, cy - ih / 2, cx + iw / 2, cy + ih / 2), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            } else if (r.glyph == 5) {
                // a text page
                FillSquircle(dc, ir, S(8), g.dark ? Rgba(1, 1, 1, 0.16f * a) : Rgba(0, 0, 0, 0.08f * a));
                D2D1_COLOR_F lc = hot ? Rgba(1, 1, 1, 0.9f * a) : sub;
                for (int k = 0; k < 4; ++k) {
                    float y = ir.top + S(9) + k * S(5);
                    dc->DrawLine(D2D1::Point2F(ir.left + S(9), y), D2D1::Point2F(ir.right - S(k == 3 ? 15 : 9), y), Brush(dc, lc), S(1.6f));
                }
            } else {
                FillSquircle(dc, ir, S(8), r.glyph == 1 ? Hex(0xFF9F0A, a) : r.glyph == 2 ? Hex(0x0A84FF, a) : r.glyph == 4 ? Hex(0x5E5CE6, a) : Hex(0x8E8E93, a));
                float cx = ir.left + S(16), cy = ir.top + S(16);
                if (r.glyph == 4) AiDrawSparkle(dc, cx, cy, S(20), Rgba(1, 1, 1, a));
                if (r.glyph == 1) DrawText(dc, L"=", Font(S(18), Weight::Bold, true), ir, Rgba(1, 1, 1, a));
                if (r.glyph == 2) glyph::Search(dc, cx, cy, S(18), Rgba(1, 1, 1, a));
                if (r.glyph == 3) glyph::ControlCenter(dc, cx, cy, S(18), Rgba(1, 1, 1, a));
            }
            float tx = m + S(58);
            float sw = std::min(MeasureText(r.subtitle, Font(S(12))).width, fieldW() * 0.4f);
            DrawText(dc, r.title, Font(S(14)), D2D1::RectF(tx, yy, m + fieldW() - S(30) - sw, yy + rowH()), tc, true);
            DrawText(dc, r.subtitle, Font(S(12)), D2D1::RectF(m + fieldW() - S(20) - sw, yy, m + fieldW() - S(16), yy + rowH()), sc, true);
            yy += rowH();
        }
        dc->PopAxisAlignedClip();
    }

    void activateSelected() {
        if (sel < 0 || sel >= (int)results.size()) return;
        auto fn = results[sel].open;
        if (results[sel].keepOpen) { if (fn) fn(); return; }
        close();
        if (fn) fn();
    }

    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_TAB) { askQuasar(); return true; }
        if (ai.active()) {
            if (vk == VK_ESCAPE) { search(); return true; }   // back to the results
            if (vk == VK_RETURN) {
                if (!ai.busy() && !ai.text().empty()) { CopyToClipboard(ai.text()); close(); }
                return true;
            }
            if (vk == VK_UP || vk == VK_DOWN) return true;
        }
        if (vk == VK_ESCAPE) { close(); return true; }
        if (vk == VK_RETURN) { activateSelected(); return true; }
        if (vk == VK_DOWN) { if (sel + 1 < (int)results.size()) ++sel; invalidate(); return true; }
        if (vk == VK_UP) { if (sel > 0) --sel; invalidate(); return true; }
        if (field.onKey(vk)) search();
        return false;
    }
    void onChar(wchar_t c) override {
        if (field.onChar(c)) search();
    }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.3) close();
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || !open) return;
        float m = margin();
        float yy = panelTop() + S(8);
        std::wstring last;
        for (int i = 0; i < (int)results.size(); ++i) {
            if (results[i].section != last) { yy += headH(); last = results[i].section; }
            if (mx >= m && mx < m + fieldW() && my >= yy && my < yy + rowH()) { sel = i; activateSelected(); return; }
            yy += rowH();
        }
    }
    void onMouseMove(float mx, float my) override {
        float m = margin();
        float yy = panelTop() + S(8);
        std::wstring last;
        for (int i = 0; i < (int)results.size(); ++i) {
            if (results[i].section != last) { yy += headH(); last = results[i].section; }
            if (mx >= m && mx < m + fieldW() && my >= yy && my < yy + rowH()) {
                if (sel != i) { sel = i; invalidate(); }
                return;
            }
            yy += rowH();
        }
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            field.caretOn = !field.caretOn;
            invalidate();
            handled = true;
        }
        return 0;
    }
};

static Spotlight* g_spot = nullptr;

void ToggleSpotlight() {
    if (!g_spot) { g_spot = new Spotlight(); g_spot->init(); }
    g_spot->toggle();
}

void SpotlightOnGlobalClick(POINT p) {
    if (!g_spot || !g_spot->open) return;
    RECT r{g_spot->x, g_spot->y, g_spot->x + g_spot->w, g_spot->y + g_spot->h};
    if (!PtInRect(&r, p)) g_spot->close();
}

} // namespace q
