// QuasarOS - Spotlight: search apps, files, settings, calculate, search the web.
#include "shell.h"
#include "units.h"
#include "island.h"
#include "clipboard.h"
#include "qapps.h"
#include "notes.h"
#include "shortcuts.h"
#include "reminders.h"
#include "calendar.h"
#include "textfield.h"
#include "ai.h"
#include "clock.h"
#include "widgetkit.h"
#include <thread>
#include <map>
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

// ---- Colour tags from Dateien (3.1): typing a tag colour lists its files ----------------
// i18n-table: {de, en} pairs below are translated with T()
static const wchar_t* kTagNames[7][2] = {{L"Rot", L"Red"}, {L"Orange", L"Orange"}, {L"Gelb", L"Yellow"}, {L"Grün", L"Green"},
                                         {L"Blau", L"Blue"}, {L"Lila", L"Purple"}, {L"Grau", L"Grey"}};

// ---- Number bases (3.1): "255 in hex", "0xFF in dec", "42 in bin", or "0x1F" alone ----------------
static bool ParseBaseNumber(const std::wstring& t, uint64_t& v, int& base, bool& neg) {
    std::wstring s = t;
    neg = !s.empty() && s[0] == L'-';
    if (neg) s.erase(0, 1);
    base = 10;
    if (s.size() > 2 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'b' || s[1] == L'o')) { base = s[1] == L'x' ? 16 : s[1] == L'b' ? 2 : 8; s.erase(0, 2); }
    if (s.empty() || s.size() > 64) return false;
    uint64_t r = 0;
    for (wchar_t c : s) {
        int d = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : 99;
        if (d >= base) return false;
        if (r > (~0ULL - (uint64_t)d) / (uint64_t)base) return false;   // does not fit 64 bits
        r = r * (uint64_t)base + (uint64_t)d;
    }
    if (neg && r > (1ULL << 63)) return false;   // below the smallest 64-bit number
    v = neg ? 0 - r : r;
    return true;
}
static std::wstring BaseText(uint64_t v, int base, bool group, bool signedDec = true) {
    if (base == 10) return signedDec ? std::to_wstring((long long)v) : std::to_wstring(v);
    std::wstring d;
    do { int k = (int)(v % (uint64_t)base); d.insert(d.begin(), (wchar_t)(k < 10 ? L'0' + k : L'A' + k - 10)); v /= (uint64_t)base; } while (v);
    if (group && base == 2)
        for (int i = (int)d.size() - 4; i > 0; i -= 4) d.insert((size_t)i, L" ");
    return (base == 16 ? L"0x" : base == 2 ? L"0b" : L"0o") + d;
}
static bool BaseQuery(const std::wstring& text, std::wstring& shown, std::wstring& copy, std::wstring& from) {
    std::wstring q = ToLower(text);
    while (!q.empty() && iswspace(q.back())) q.pop_back();
    while (!q.empty() && iswspace(q.front())) q.erase(q.begin());
    std::wstring num = q, target;
    for (const wchar_t* sep : {L" in ", L" to ", L" nach ", L" als "}) {
        size_t k = q.find(sep);
        if (k != std::wstring::npos) { num = q.substr(0, k); target = q.substr(k + wcslen(sep)); break; }
    }
    uint64_t v;
    int fromBase;
    bool neg = false;
    if (!ParseBaseNumber(num, v, fromBase, neg)) return false;
    int to = 0;
    if (target.empty()) { if (fromBase == 10) return false; to = 10; }   // "0x1F" alone: its decimal value
    else if (target == L"hex" || target == L"hexadezimal" || target == L"hexadecimal") to = 16;
    else if (target == L"bin" || target == L"binär" || target == L"binary" || target == L"dual") to = 2;
    else if (target == L"oct" || target == L"okt" || target == L"oktal" || target == L"octal") to = 8;
    else if (target == L"dec" || target == L"dez" || target == L"dezimal" || target == L"decimal") to = 10;
    else return false;
    if (to == fromBase) return false;   // nothing to convert
    // decimals signed only when a negative number was typed ("0xFFFFFFFFFFFFFFFF" is 18446744073709551615)
    shown = BaseText(v, to, true, neg);
    copy = BaseText(v, to, false, neg);
    from = neg ? L"-" + BaseText(0 - v, fromBase, true, false) : BaseText(v, fromBase, true, false);   // as typed
    return true;
}

// Own names the user gave the colours in Dateien (file-tag-names.txt: "<index> <name>" per line).
// The files Dateien writes, read again only when they change: Spotlight asks on every keystroke.
static const std::wstring& DataFileText(const std::wstring& name) {
    struct Entry { FILETIME t{}; ULONGLONG size = ~0ULL; bool exists = false; std::wstring text; };
    static std::map<std::wstring, Entry> cache;
    Entry& e = cache[name];
    std::wstring path = g.dataDir + L"\\" + name;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) { e.exists = false; e.text.clear(); return e.text; }
    ULONGLONG size = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    if (e.exists && size == e.size && CompareFileTime(&fad.ftLastWriteTime, &e.t) == 0) return e.text;
    std::string bytes;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return e.text;   // busy (Dateien replaces it): the last text, read again next time
    bool ok = true;
    if (size > 0 && size < 8 * 1024 * 1024) {
        bytes.resize((size_t)size);
        DWORD got = 0;
        ok = ReadFile(f, bytes.data(), (DWORD)bytes.size(), &got, nullptr) && got == bytes.size();
        bytes.resize(got);
    }
    CloseHandle(f);
    if (!ok) return e.text;
    e.text = Utf8ToWide(bytes);
    e.t = fad.ftLastWriteTime;
    e.size = size;
    e.exists = true;
    return e.text;
}

static std::wstring OwnTagName(int color) {
    const std::wstring& text = DataFileText(L"file-tag-names.txt");
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find(L'\n', a);
        std::wstring line = text.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t sp = line.find(L' ');
        if (sp != std::wstring::npos && _wtoi(line.substr(0, sp).c_str()) == color && sp > 0 && iswdigit(line[0])) return line.substr(sp + 1);
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    return L"";
}

static std::wstring TagLabel(int color) {
    std::wstring own = OwnTagName(color);
    return own.empty() ? std::wstring(T(kTagNames[color][0], kTagNames[color][1])) : own;
}

// The colour a query names ("rot", "#red", "tag blau", or the colour's own name), or -1.
static int TagColorOf(std::wstring q) {
    if (!q.empty() && q[0] == L'#') q.erase(0, 1);
    if (q.rfind(L"tag ", 0) == 0) q.erase(0, 4);
    if (q.size() < 3) return -1;
    for (int i = 0; i < 7; ++i)
        if (q == ToLower(T(kTagNames[i][0], kTagNames[i][1])) || q == ToLower(kTagNames[i][0]) || q == ToLower(kTagNames[i][1]) ||
            (i == 6 && q == L"gray"))
            return i;
    for (int i = 0; i < 7; ++i) {
        std::wstring own = OwnTagName(i);
        if (!own.empty() && q == ToLower(own)) return i;
    }
    return -1;
}

// Paths with that colour from file-tags.txt (written by Dateien), only those that still exist.
static std::vector<std::wstring> TaggedFiles(int color, size_t max) {
    std::vector<std::wstring> out;
    const std::wstring& text = DataFileText(L"file-tags.txt");
    // a file on a network share is listed without asking the share: an offline NAS would hold the UI for seconds
    int remote[26];
    for (int& r : remote) r = -1;
    auto isRemote = [&](const std::wstring& p) {
        if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
        if (p.size() >= 2 && p[1] == L':' && iswalpha(p[0])) {
            int k = towupper(p[0]) - L'A';
            if (k < 0 || k >= 26) return false;
            if (remote[k] < 0) { wchar_t root[4] = {(wchar_t)towupper(p[0]), L':', L'\\', 0}; remote[k] = GetDriveTypeW(root) == DRIVE_REMOTE ? 1 : 0; }
            return remote[k] == 1;
        }
        return false;
    };
    size_t a = 0;
    while (a < text.size() && out.size() < max) {
        size_t b = text.find(L'\n', a);
        std::wstring line = text.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
        a = b == std::wstring::npos ? text.size() : b + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t sp = line.find(L' ');
        if (sp == std::wstring::npos) continue;
        int bits = _wtoi(line.substr(0, sp).c_str());
        if (!(bits & (1 << color))) continue;
        std::wstring path = line.substr(sp + 1);
        std::replace(path.begin(), path.end(), L'/', L'\\');
        if (path.size() == 2 && path[1] == L':') path += L'\\';   // a drive root ("C:" alone means the current folder)
        if (isRemote(path) || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) out.push_back(path);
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
    int glyph = 0;                    // 0 icon, 1 calculator, 2 web, 3 settings, 4 Quasar, 5 clipboard text, 6 clipboard picture, 7 weather
    int weatherCode = 0;              // glyph 7: the WMO code of the sky to draw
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
    bool weatherWaiting = false;      // "Wetter" was typed while the forecast was still loading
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
        weatherWaiting = false;   // the answer must not be cancelled by a weather rerun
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
        weatherWaiting = false;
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
            std::wstring bS0, bC0, bF0;
            if (!BaseQuery(field.text, bS0, bC0, bF0) && TryCalc(field.text, calc)) {   // "0x10" is a number base, not 0 times 10
                Result r;
                r.section = T(L"Rechner", L"Calculator");
                r.title = L"= " + calc;
                r.subtitle = T(L"Eingabetaste kopiert das Ergebnis", L"Return copies the result");
                r.glyph = 1;
                r.open = [calc] { CopyToClipboard(calc); };
                results.push_back(r);
            }
            // Actions (3.1): "Notiz: Milch kaufen" makes a note, "Erinnerung: Zahnarzt anrufen" a reminder.
            // Without the colon the text may just as well be a search ("note 8 manual"): those two
            // actions then come last, above the web search, so Return still opens the top hit.
            std::vector<Result> lateActions;
            {
                std::wstring t = field.text;
                while (!t.empty() && iswspace(t[0])) t.erase(0, 1);
                std::wstring lt = ToLower(t);
                auto after = [&](const std::wstring& word) -> std::wstring {
                    std::wstring w = ToLower(word);
                    if (w.empty() || lt.rfind(w, 0) != 0 || lt.size() <= w.size()) return L"";
                    wchar_t c = lt[w.size()];
                    if (c != L':' && !iswspace(c)) return L"";
                    std::wstring rest = t.substr(w.size() + 1);
                    while (!rest.empty() && iswspace(rest[0])) rest.erase(0, 1);
                    while (!rest.empty() && iswspace(rest.back())) rest.pop_back();
                    return rest;
                };
                bool colon = false;
                auto first = [&](std::initializer_list<std::wstring> words) {
                    for (auto& w : words)
                        if (auto r = after(w); !r.empty()) { colon = lt[ToLower(w).size()] == L':'; return r; }
                    return std::wstring();
                };
                std::wstring note = first({T(L"Notiz", L"Note"), L"notiz", L"note"});
                bool noteColon = colon;
                std::wstring rem = first({T(L"Erinnerung", L"Reminder"), L"erinnerung", L"reminder", T(L"Erinnere mich", L"Remind me"), L"erinnere mich", L"remind me"});
                bool remColon = colon;
                std::wstring evText = first({T(L"Termin", L"Event"), L"termin", L"event"});
                bool evColon = colon;
                if (!note.empty()) {
                    Result r;
                    r.section = T(L"Aktionen", L"Actions");
                    r.title = TF(L"Neue Notiz: „%s“", L"New note: “%s”", note);
                    r.subtitle = T(L"Eingabetaste legt die Notiz an", L"Return creates the note");
                    r.icon = L"quasaros:notes";
                    r.open = [note] { std::wstring id = notes::Add(note); qapps::Open(L"notes", id); };
                    (noteColon ? results : lateActions).push_back(r);
                }
                // "Termin morgen 10 Uhr Zahnarzt"
                std::wstring evTitle;
                double evStart = 0, evEnd = 0;
                bool evAllDay = false;
                if (!evText.empty() && calendar::ParseQuick(evText, evTitle, evStart, evEnd, evAllDay)) {
                    Result r;
                    r.section = T(L"Aktionen", L"Actions");
                    r.title = TF(L"Neuer Termin: „%s“", L"New event: “%s”", evTitle);
                    std::wstring when = calendar::WhenText(evStart, evEnd, evAllDay);
                    r.subtitle = when;   // Return adds it, like the other actions
                    r.icon = L"quasaros:calendar";
                    std::wstring day = store::DayKey(evStart);
                    r.open = [evTitle, evStart, evEnd, evAllDay, when, day] {
                        calendar::AddEvent(evTitle, evStart, evEnd, evAllDay);
                        IslandNotify(T(L"Kalender", L"Calendar"), T(L"Termin angelegt", L"Event added"), evTitle + L", " + when, L"quasaros:calendar",
                                     [day] { qapps::Open(L"calendar", day); });
                    };
                    (evColon ? results : lateActions).push_back(r);
                }
                // "Timer 10 min", "Wecker 7:30"
                std::wstring tm = first({L"timer", L"countdown"});
                double secs = 0;
                if (!tm.empty() && clock::ParseDuration(tm, secs)) {
                    Result r;
                    r.section = T(L"Aktionen", L"Actions");
                    r.title = TF(L"Timer starten: %s", L"Start a timer: %s", clock::DurationText(secs));
                    r.subtitle = T(L"Eingabetaste startet den Timer in der App Uhr", L"Return starts the timer in the Clock app");
                    r.icon = L"quasaros:clock";
                    r.open = [secs] {
                        clock::StartTimer(secs);
                        IslandNotify(T(L"Uhr", L"Clock"), T(L"Timer läuft", L"Timer started"), clock::DurationText(secs), L"quasaros:clock");
                    };
                    results.push_back(r);
                }
                std::wstring al = first({T(L"Wecker", L"Alarm"), L"wecker", L"alarm"});
                if (!al.empty()) {
                    std::wstring when = al, label;
                    size_t sp = al.find_first_of(L" \t");
                    if (sp != std::wstring::npos) { when = al.substr(0, sp); label = al.substr(sp + 1); }
                    int h = -1, m = -1;
                    bool ok = false;
                    {
                        wchar_t tail = 0;
                        ok = (swscanf_s(when.c_str(), L"%d:%d%c", &h, &m, &tail, 1) == 2 || swscanf_s(when.c_str(), L"%d.%d%c", &h, &m, &tail, 1) == 2) &&
                             h >= 0 && h < 24 && m >= 0 && m < 60;
                    }
                    if (ok) {
                        wchar_t hm[8];
                        swprintf_s(hm, L"%02d:%02d", h, m);
                        std::wstring hmS = hm;
                        Result r;
                        r.section = T(L"Aktionen", L"Actions");
                        r.title = TF(L"Wecker stellen: %s", L"Set an alarm: %s", hmS) + (label.empty() ? L"" : L" \u00B7 " + label);
                        r.subtitle = T(L"Eingabetaste stellt einen einmaligen Wecker", L"Return sets a one-time alarm");
                        r.icon = L"quasaros:clock";
                        r.open = [when, label, hmS] {
                            int hh, mm;
                            if (clock::AddAlarm(when, label, hh, mm))
                                IslandNotify(T(L"Uhr", L"Clock"), T(L"Wecker gestellt", L"Alarm set"), hmS + (label.empty() ? L"" : L" \u00B7 " + label), L"quasaros:clock");
                        };
                        results.push_back(r);
                    }
                }
                if (!rem.empty()) {
                    // "Erinnerung morgen 9 Uhr Zahnarzt anrufen": the same day and time words as events
                    std::wstring remTitle = rem, remWhen;
                    double due = 0, dueEnd = 0;
                    bool dayOnly = false;
                    if (calendar::ParseQuick(rem, remTitle, due, dueEnd, dayOnly)) remWhen = calendar::WhenText(due, due, dayOnly);
                    else { remTitle = rem; due = 0; }
                    Result r;
                    r.section = T(L"Aktionen", L"Actions");
                    r.title = TF(L"Neue Erinnerung: „%s“", L"New reminder: “%s”", remTitle);
                    r.subtitle = remWhen.empty() ? std::wstring(T(L"Eingabetaste legt die Erinnerung an", L"Return creates the reminder")) : remWhen;
                    r.icon = L"quasaros:reminders";
                    r.open = [remTitle, due, dayOnly, remWhen] {
                        reminders::Add(remTitle, due, !dayOnly);
                        IslandNotify(T(L"Erinnerungen", L"Reminders"), T(L"Erinnerung angelegt", L"Reminder added"), remTitle + (remWhen.empty() ? L"" : L", " + remWhen), L"quasaros:reminders");
                    };
                    (remColon ? results : lateActions).push_back(r);
                }
            }
            // "Wetter" / "Weather": the weather of the widgets' place (no place set: nothing to show)
            {
                std::wstring lq = ToLower(field.text);
                while (!lq.empty() && iswspace(lq.back())) lq.pop_back();
                while (!lq.empty() && iswspace(lq.front())) lq.erase(lq.begin());
                if (lq == L"wetter" || lq == L"weather" || lq == ToLower(T(L"Wetter", L"Weather"))) {
                    // a failed attempt (offline, unknown place) is not retried for a minute
                    static double lastTry = -1e9;   // NowSeconds() counts from boot
                    const wk::Weather& peek = wk::WeatherPeek();
                    bool failedLately = !peek.ok && !peek.busy && NowSeconds() - lastTry < 60;
                    if (!failedLately && !peek.ok && !peek.busy) lastTry = NowSeconds();
                    const wk::Weather& w = failedLately ? peek : wk::WeatherNow();
                    weatherWaiting = !w.ok && w.busy;   // the caret timer searches again once the attempt is over
                    if (weatherWaiting) {
                        Result r;
                        r.section = T(L"Wetter", L"Weather");
                        r.title = T(L"Wetter wird geladen …", L"Loading the weather …");
                        r.glyph = 7;
                        r.open = [] {};
                        r.keepOpen = true;
                        results.push_back(r);
                    }
                    if (w.ok) {
                        Result r;
                        r.section = T(L"Wetter", L"Weather");
                        r.title = w.city + L": " + std::to_wstring((int)std::lround(w.temp)) + L"\u00B0, " + wk::WeatherText(w.code);
                        wchar_t hl[64];   // as the weather widget writes it
                        swprintf_s(hl, g.lang == Lang::en ? L"H:%d\u00B0  L:%d\u00B0" : L"H:%d\u00B0  T:%d\u00B0", (int)std::lround(w.hi), (int)std::lround(w.lo));
                        r.subtitle = hl;
                        r.glyph = 7;
                        r.weatherCode = w.code;
                        std::wstring city = w.city;
                        r.open = [city] {   // the forecast on the web, as the widgets have no window of their own
                            std::string utf8 = WideToUtf8(std::wstring(T(L"Wetter", L"Weather")) + L" " + city);
                            std::wstring u = L"https://www.google.com/search?q=";
                            for (unsigned char c : utf8) {
                                if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') u += (wchar_t)c;
                                else if (c == ' ') u += L'+';
                                else { wchar_t h[4]; swprintf_s(h, L"%%%02X", c); u += h; }
                            }
                            apps::Open(u);
                        };
                        results.push_back(r);
                    }
                }
            }
            // "Uhrzeit in Tokio", "time in London": the time there, from the Clock's world clock cities
            {
                std::wstring lq = ToLower(field.text);
                while (!lq.empty() && iswspace(lq.back())) lq.pop_back();
                while (!lq.empty() && iswspace(lq.front())) lq.erase(lq.begin());
                std::wstring city;
                for (const wchar_t* pre : {L"uhrzeit in ", L"zeit in ", L"wie spät ist es in ", L"time in ", L"what time is it in ", L"uhrzeit ", L"time "}) {
                    std::wstring p = pre;
                    if (lq.size() > p.size() && lq.compare(0, p.size(), p) == 0) { city = lq.substr(p.size()); break; }
                }
                while (!city.empty() && (city.back() == L'?' || iswspace(city.back()))) city.pop_back();
                int ci = city.empty() ? -1 : wk::WorldClockFind(city);
                SYSTEMTIME there;
                if (ci >= 0 && wk::WorldClockTime(ci, there)) {
                    SYSTEMTIME here;
                    GetLocalTime(&here);
                    // the difference in hours (also half hours, e.g. Mumbai)
                    FILETIME a, b;
                    SystemTimeToFileTime(&there, &a);
                    SystemTimeToFileTime(&here, &b);
                    long long d = ((long long)ULARGE_INTEGER{{a.dwLowDateTime, a.dwHighDateTime}}.QuadPart - (long long)ULARGE_INTEGER{{b.dwLowDateTime, b.dwHighDateTime}}.QuadPart) / 10000000LL;
                    long long mins = (d + (d >= 0 ? 30 : -30)) / 60;
                    wchar_t hm[8], diff[32];
                    swprintf_s(hm, L"%02d:%02d", there.wHour, there.wMinute);
                    long long am = mins < 0 ? -mins : mins;   // the sign apart: -0:30 has no negative hours
                    wchar_t sign = mins < 0 ? L'-' : L'+';
                    if (mins == 0) diff[0] = 0;
                    else if (am % 60 == 0) swprintf_s(diff, L"%c%lld Std.", sign, am / 60);
                    else swprintf_s(diff, L"%c%lld:%02lld Std.", sign, am / 60, am % 60);
                    std::wstring diffS = diff;
                    if (g.lang == Lang::en) for (size_t k = diffS.find(L" Std."); k != std::wstring::npos; k = std::wstring::npos) diffS.replace(k, 5, L" h");
                    double dayKey = store::Now() + (double)d;
                    Result r;
                    r.section = T(L"Uhrzeit", L"Time");
                    r.title = std::wstring(hm) + L" \u00B7 " + wk::WorldClockCityName(ci);
                    r.subtitle = store::LongDate(dayKey, false) + (diffS.empty() ? std::wstring(T(L" \u00B7 gleiche Zeit wie hier", L" \u00B7 same time as here")) : L" \u00B7 " + diffS);
                    r.icon = L"quasaros:clock";
                    r.open = [] { qapps::Open(L"clock", L"world"); };
                    results.push_back(r);
                }
            }
            std::wstring bShown, bCopy, bFrom;
            if (BaseQuery(field.text, bShown, bCopy, bFrom)) {
                Result r;
                r.section = T(L"Umrechnen", L"Conversion");
                r.title = bShown;
                r.subtitle = bFrom + L" \u00B7 " + T(L"Eingabetaste kopiert das Ergebnis", L"Return copies the result");
                r.glyph = 1;
                r.open = [bCopy] { CopyToClipboard(bCopy); };
                results.push_back(r);
            }
            std::wstring conv, from;
            if (units::TryQuery(field.text, conv, from)) {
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
            // equal scores: QuasarOS's own apps first ("Uhr" and "Rechner" exist in Windows too)
            auto own = [](const AppEntry* e) { return e->iconPath.rfind(L"quasaros:", 0) == 0; };
            std::stable_sort(hits.begin(), hits.end(), [&](auto& a, auto& b) { return a.first != b.first ? a.first > b.first : own(a.second) && !own(b.second); });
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
                // "heute" / "today" / "morgen" / "tomorrow" alone: that day's events
                {
                    std::wstring lq = ToLower(field.text);
                    while (!lq.empty() && iswspace(lq.back())) lq.pop_back();
                    while (!lq.empty() && iswspace(lq.front())) lq.erase(lq.begin());
                    int off = -1;
                    if (lq == L"heute" || lq == L"today" || lq == ToLower(T(L"Heute", L"Today"))) off = 0;
                    else if (lq == L"morgen" || lq == L"tomorrow" || lq == ToLower(T(L"Morgen", L"Tomorrow"))) off = 1;
                    if (off >= 0) {
                        SYSTEMTIME st;
                        GetLocalTime(&st);
                        st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
                        double d0 = store::FromLocal(st) + off * 86400.0;
                        SYSTEMTIME dst = store::ToLocal(d0 + 3 * 3600);   // the day itself (a clock change moves midnight by an hour)
                        dst.wHour = dst.wMinute = dst.wSecond = dst.wMilliseconds = 0;
                        d0 = store::FromLocal(dst);
                        std::wstring dayLabel = off == 0 ? std::wstring(T(L"Heute", L"Today")) : std::wstring(T(L"Morgen", L"Tomorrow"));
                        auto occ = calendar::Between(d0, d0 + 86400);
                        int shown = 0;
                        for (auto& o : occ) {
                            if (!o.allDay && o.end <= d0) continue;
                            if (++shown > 6) break;
                            Result r;
                            r.section = std::wstring(T(L"Kalender", L"Calendar")) + L" \u00B7 " + dayLabel;
                            r.title = o.title;
                            r.subtitle = (o.allDay ? std::wstring(T(L"ganztägig", L"all-day")) : store::TimeText(o.start) + L"\u2013" + store::TimeText(o.end)) +
                                         (o.location.empty() ? L"" : L" \u00B7 " + o.location);
                            r.icon = L"quasaros:calendar";
                            std::wstring day = store::DayKey(d0 + 3600);   // the listed day (an event may have started earlier)
                            r.open = [day] { qapps::Open(L"calendar", day); };
                            results.push_back(r);
                        }
                        if (shown == 0) {
                            Result r;
                            r.section = std::wstring(T(L"Kalender", L"Calendar")) + L" \u00B7 " + dayLabel;
                            r.title = T(L"Keine Termine", L"No events");
                            r.icon = L"quasaros:calendar";
                            std::wstring day = store::DayKey(d0 + 3600);
                            r.open = [day] { qapps::Open(L"calendar", day); };
                            results.push_back(r);
                        }
                        if (off == 0) {   // today: the reminders due today first, then the overdue ones
                            auto due = reminders::Today(1000);   // all of them: Today() keeps the oldest first
                            std::stable_sort(due.begin(), due.end(), [&](const reminders::Item& x, const reminders::Item& y) { return (x.due >= d0) > (y.due >= d0); });
                            double now = store::Now();
                            int n = 0;
                            for (auto& it : due) {
                                if (++n > 4) break;
                                Result r;
                                r.section = std::wstring(T(L"Erinnerungen", L"Reminders")) + L" \u00B7 " + dayLabel;
                                r.title = it.title.empty() ? std::wstring(T(L"Neue Erinnerung", L"New Reminder")) : it.title;
                                bool overdue = it.hasTime ? it.due < now : it.due < d0;   // as the Reminders app counts it
                                r.subtitle = overdue ? std::wstring(T(L"überfällig", L"overdue")) : it.hasTime ? store::TimeText(it.due) : std::wstring(T(L"heute", L"today"));
                                r.icon = L"quasaros:reminders";
                                std::wstring rid = it.id;
                                r.open = [rid] { reminders::Open(rid); };
                                results.push_back(r);
                            }
                        }
                    }
                }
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
                    r.section = std::wstring(T(L"Tags", L"Tags")) + L" \u00B7 " + TagLabel(tc);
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
            for (auto& a : lateActions) results.push_back(a);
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
        f.tintBoost = 0.26f;
        f.frostScale = 1.15f;
        out.push_back(f);
        if (panelH.x > 2) {
            GlassShape p;
            p.rect = RectF(m, panelTop(), fieldW(), panelH.x);
            p.radius = S(24);
            p.opacity = a;
            p.regular = true;
            p.tintBoost = 0.34f;
            p.frostScale = 1.5f;
            p.melt = std::clamp(std::fabs(panelH.x - panelH.target) / S(60), 0.0f, 1.0f) * 1.3f;   // the results drip out of the field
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
            } else if (r.glyph == 7) {
                // the sky now on a blue square
                FillSquircle(dc, ir, S(8), Hex(0x3A8DDE, a));
                wk::Pal wp{Hex(0x3A8DDE), Rgba(1, 1, 1, a), Rgba(1, 1, 1, 0.7f * a), Hex(0xFFCC00), Rgba(1, 1, 1, 0.3f), false};
                wk::DrawWeatherGlyph(dc, ir.left + S(16), ir.top + S(16), S(20), r.weatherCode, wp);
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
            if (weatherWaiting && !ai.active() && !wk::WeatherPeek().busy) { weatherWaiting = false; search(); }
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
