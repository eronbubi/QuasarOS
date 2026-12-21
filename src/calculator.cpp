// QuasarOS - Calculator: basic and scientific mode, the typed expression and its live result,
// memory, degrees/radians, history. Keyboard input like on the Mac.
#include "appwin.h"
#include "qapps.h"
#include "textfield.h"
#include "units.h"
#include "popup.h"
#include <cmath>
#include <random>
#include <sstream>

namespace q::calculator {

static const double kPi = 3.14159265358979323846;

// ---- evaluation ----------------------------------------------------------------------------
// Internal expression: digits, '.', 'E' (exponent), + - * / ^ ( ) % ! , names (sin cos tan asin acos
// atan sinh cosh tanh asinh acosh atanh ln log sqrt cbrt), 'p' = pi, 'e' = Euler's number.
struct Parser {
    const std::wstring& s;
    size_t i = 0;
    bool deg = true;
    bool ok = true;
    explicit Parser(const std::wstring& str) : s(str) {}

    wchar_t peek() const { return i < s.size() ? s[i] : 0; }
    bool startsPrimary() const {
        wchar_t c = peek();
        return iswdigit(c) || c == L'.' || c == L'(' || c == L'p' || iswalpha(c);
    }
    double expr() {
        double v = term();
        while (ok) {
            wchar_t c = peek();
            if (c == L'+') { ++i; v += term(); }
            else if (c == L'-') { ++i; v -= term(); }
            else break;
        }
        return v;
    }
    double term() {
        double v = unary();
        while (ok) {
            wchar_t c = peek();
            if (c == L'*') { ++i; v *= unary(); }
            else if (c == L'/') { ++i; double d = unary(); if (d == 0) { ok = false; return 0; } v /= d; }
            else if (startsPrimary()) v *= power();   // 2p, 3(4), 2sin(30)
            else break;
        }
        return v;
    }
    // -3^2 = -9 and 2^-1 = 0.5, as in maths
    double unary() {
        if (peek() == L'-') { ++i; return -unary(); }
        if (peek() == L'+') { ++i; return unary(); }
        return power();
    }
    double power() {
        double b = postfix();
        if (ok && peek() == L'^') { ++i; double e = unary(); return std::pow(b, e); }
        return b;
    }
    double postfix() {
        double v = primary();
        while (ok) {
            if (peek() == L'!') {
                ++i;
                if (v < 0 || v > 170 || v != std::floor(v)) { v = std::tgamma(v + 1); if (!std::isfinite(v)) ok = false; }
                else { double f = 1; for (int k = 2; k <= (int)v; ++k) f *= k; v = f; }
            } else if (peek() == L'%') { ++i; v /= 100.0; }
            else break;
        }
        return v;
    }
    double primary() {
        wchar_t c = peek();
        if (c == L'(') {
            ++i;
            double v = expr();
            if (peek() == L')') ++i;   // a missing ')' is closed at the end
            return v;
        }
        if (iswdigit(c) || c == L'.') {
            size_t st = i;
            while (iswdigit(peek()) || peek() == L'.') ++i;
            if (peek() == L'E') {
                ++i;
                if (peek() == L'-' || peek() == L'+') ++i;
                while (iswdigit(peek())) ++i;
            }
            std::wstring num = s.substr(st, i - st);
            if (std::count(num.begin(), num.end(), L'.') > 1) { ok = false; return 0; }
            return _wtof(num.c_str());
        }
        if (c == L'p') { ++i; return kPi; }
        if (iswalpha(c)) {
            size_t st = i;
            while (iswalpha(peek()) || iswdigit(peek())) ++i;
            std::wstring name = s.substr(st, i - st);
            if (name == L"e") return std::exp(1.0);
            double a = 0;
            if (peek() == L'(') { ++i; a = expr(); if (peek() == L')') ++i; }
            else a = unary();
            double r = deg ? kPi / 180.0 : 1.0;
            if (name == L"sin") return Clean(std::sin(a * r));
            if (name == L"cos") return Clean(std::cos(a * r));
            if (name == L"tan") { double v = std::tan(a * r); if (deg && std::fmod(std::fabs(a), 180.0) == 90.0) { ok = false; return 0; } return Clean(v); }
            if (name == L"asin") return std::asin(a) / r;
            if (name == L"acos") return std::acos(a) / r;
            if (name == L"atan") return std::atan(a) / r;
            if (name == L"sinh") return std::sinh(a);
            if (name == L"cosh") return std::cosh(a);
            if (name == L"tanh") return std::tanh(a);
            if (name == L"asinh") return std::asinh(a);
            if (name == L"acosh") return std::acosh(a);
            if (name == L"atanh") return std::atanh(a);
            if (name == L"ln") { if (a <= 0) { ok = false; return 0; } return std::log(a); }
            if (name == L"log") { if (a <= 0) { ok = false; return 0; } return std::log10(a); }
            if (name == L"log2") { if (a <= 0) { ok = false; return 0; } return std::log2(a); }
            if (name == L"sqrt") { if (a < 0) { ok = false; return 0; } return std::sqrt(a); }
            if (name == L"cbrt") return std::cbrt(a);
            ok = false;
            return 0;
        }
        ok = false;
        return 0;
    }
    static double Clean(double v) { return std::fabs(v) < 1e-12 ? 0.0 : v; }
};

static bool Eval(const std::wstring& e, bool deg, double& out) {
    if (e.empty()) return false;
    Parser p(e);
    p.deg = deg;
    double v = p.expr();
    if (!p.ok || p.i != e.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

static wchar_t Dec() { return g.lang == Lang::de || g.lang == Lang::ru ? L',' : L'.'; }
static wchar_t Group() { return g.lang == Lang::de ? L'.' : g.lang == Lang::ru ? L'\u00A0' : L','; }

// 12 significant digits, grouped thousands, scientific notation for very large or small numbers
std::wstring Format(double v) {
    if (!std::isfinite(v)) return T(L"Fehler", L"Error");
    if (v == 0) return L"0";
    double a = std::fabs(v);
    wchar_t buf[64];
    if (a >= 1e15 || a < 1e-9) {
        swprintf_s(buf, L"%.9e", v);
        std::wstring s = buf;
        size_t ep = s.find(L'e');
        std::wstring mant = s.substr(0, ep), ex = s.substr(ep + 1);
        while (!mant.empty() && mant.back() == L'0') mant.pop_back();
        if (!mant.empty() && mant.back() == L'.') mant.pop_back();
        for (auto& c : mant) if (c == L'.') c = Dec();
        int exn = _wtoi(ex.c_str());
        return mant + L"e" + std::to_wstring(exn);
    }
    swprintf_s(buf, L"%.12g", v);
    std::wstring s = buf;
    if (s.find(L'e') != std::wstring::npos) {   // %.12g chose exponent form: print fixed
        swprintf_s(buf, L"%.10f", v);
        s = buf;
        while (s.find(L'.') != std::wstring::npos && (s.back() == L'0' || s.back() == L'.')) { bool dot = s.back() == L'.'; s.pop_back(); if (dot) break; }
    }
    bool neg = !s.empty() && s[0] == L'-';
    if (neg) s.erase(0, 1);
    size_t dot = s.find(L'.');
    std::wstring ip = s.substr(0, dot), fp = dot == std::wstring::npos ? L"" : s.substr(dot + 1);
    std::wstring grouped;
    for (size_t k = 0; k < ip.size(); ++k) {
        if (k > 0 && (ip.size() - k) % 3 == 0) grouped += Group();
        grouped += ip[k];
    }
    return (neg ? L"-" : L"") + grouped + (fp.empty() ? L"" : std::wstring(1, Dec()) + fp);
}

// expression for the display: * / - p become × ÷ − π, the decimal point follows the language
static std::wstring Pretty(const std::wstring& e) {
    std::wstring o;
    for (size_t k = 0; k < e.size(); ++k) {
        wchar_t c = e[k];
        if (c == L'*') o += L"\u00D7";
        else if (c == L'/') o += L"\u00F7";
        else if (c == L'-') o += L"\u2212";
        else if (c == L'p' && (k + 1 >= e.size() || !iswalpha(e[k + 1])) && (k == 0 || !iswalpha(e[k - 1]))) o += L"\u03C0";
        else if (c == L'.') o += Dec();
        else if (c == L'E') o += L"E";
        else if (c == L'^') o += L"^";
        else o += c;
    }
    return o;
}

struct Key {
    std::wstring label;     // shown
    std::wstring id;        // action
    int kind;               // 0 digit, 1 function (top row), 2 operator, 3 scientific
    bool wide = false;
};

class CalcApp : public AppWindow {
public:
    std::wstring ex;            // internal expression
    bool justEvaluated = false;
    bool deg = true, second = false, sci = false, showHistory = false;
    double memory = 0;
    bool hasMemory = false;
    bool error = false;
    struct Hist { std::wstring expr, result; };
    std::vector<Hist> history;
    std::vector<std::pair<D2D1_RECT_F, std::wstring>> keyHits;
    std::vector<std::pair<D2D1_RECT_F, int>> histHits;
    D2D1_RECT_F modeSeg{}, histBtn{}, clearHistBtn{}, convBtn{};
    // Convert mode (3.1): the shown value in another unit (units.cpp)
    bool conv = false;
    int convCat = 0, convFrom = -1, convTo = -1;
    D2D1_RECT_F catRc{}, fromRc{}, toRc{}, swapRc{};
    std::wstring pressed;
    double pressedAt = 0;

    CalcApp() {
        key = L"quasaros.calculator";
        toolbarH = 40;
        applySize();
        loadHistory();
    }
    std::wstring windowTitle() const override { return T(L"Rechner", L"Calculator"); }

    void applySize() {
        contentW = (sci ? 620.0f : 264.0f) + (showHistory ? 230.0f : 0.0f);
        contentH = 470 + (conv ? 52.0f : 0.0f);
        sidebarW = showHistory ? 230.0f : 0.0f;
    }
    void resizeKeep() {
        applySize();
        if (!hwnd) return;
        int Wi = (int)(S(contentW) + 2 * M()), Hi = (int)(S(contentH) + 2 * M());
        int nx = x + (w - Wi) / 2, ny = y;   // grows around its middle
        nx = std::clamp(nx, (int)g.monitor.left, std::max((int)g.monitor.left, (int)g.monitor.right - Wi));
        setBounds(nx, ny, Wi, Hi);
        setHitRegion({{win(), S(14)}});
        invalidate();
    }

    std::wstring histPath() const { return store::Path(L"calculator-history.txt"); }
    void loadHistory() {
        history.clear();
        for (auto& l : store::ReadLines(histPath())) {
            auto f = store::Split(l);
            if (f.size() >= 2) history.push_back({store::Unesc(f[0]), store::Unesc(f[1])});
        }
        deg = SettingI(L"calcDeg", 1) != 0;
        sci = SettingI(L"calcSci", 0) != 0;
        conv = SettingI(L"calcConv", 0) != 0;
        convCat = std::clamp(SettingI(L"calcConvCat", 0), 0, units::kCategories - 1);
        convFrom = units::IndexOf(SettingS(L"calcConvFrom", L""));
        convTo = units::IndexOf(SettingS(L"calcConvTo", L""));
        fixUnits();
        applySize();
    }
    // From and to belong to the category; defaults are the first two units of it (km -> mi for length).
    void fixUnits() {
        auto list = units::UnitsOf(convCat);
        if (list.size() < 2) return;
        auto in = [&](int i) { return std::find(list.begin(), list.end(), i) != list.end(); };
        static const wchar_t* defFrom[units::kCategories] = {L"km", L"kg", L"l", L"km/h", L"m²", L"GB", L"h", L"°C", L"kcal", L"bar"};
        static const wchar_t* defTo[units::kCategories] = {L"mi", L"lb", L"gal", L"mph", L"ft²", L"MB", L"min", L"°F", L"kJ", L"psi"};
        if (!in(convFrom)) convFrom = units::IndexOf(defFrom[convCat]);
        if (!in(convTo) || convTo == convFrom) convTo = units::IndexOf(defTo[convCat]);
        if (!in(convFrom)) convFrom = list[0];
        if (!in(convTo) || convTo == convFrom) convTo = list[convFrom == list[0] ? 1 : 0];
    }
    void saveConv() {
        SetSettingI(L"calcConv", conv ? 1 : 0);
        SetSettingI(L"calcConvCat", convCat);
        SetSettingS(L"calcConvFrom", units::Get(convFrom).symbol);
        SetSettingS(L"calcConvTo", units::Get(convTo).symbol);
    }
    void unitMenu(bool from, float px, float py) {
        std::vector<MenuItem> items;
        for (int i : units::UnitsOf(convCat)) {
            MenuItem m;
            m.text = units::Get(i).symbol;
            m.checked = i == (from ? convFrom : convTo);
            m.action = [this, i, from] {
                if (from) { if (i == convTo) convTo = convFrom; convFrom = i; }
                else { if (i == convFrom) convFrom = convTo; convTo = i; }
                saveConv();
                invalidate();
            };
            items.push_back(m);
        }
        popup(items, px, py);
    }
    void catMenu(float px, float py) {
        std::vector<MenuItem> items;
        for (int c = 0; c < units::kCategories; ++c) {
            MenuItem m;
            m.text = units::CategoryName(c);
            m.checked = c == convCat;
            m.action = [this, c] { convCat = c; convFrom = convTo = -1; fixUnits(); saveConv(); invalidate(); };
            items.push_back(m);
        }
        popup(items, px, py);
    }

    void saveHistory() {
        std::vector<std::wstring> lines;
        size_t from = history.size() > 100 ? history.size() - 100 : 0;
        for (size_t k = from; k < history.size(); ++k) lines.push_back(store::Esc(history[k].expr) + L"\t" + store::Esc(history[k].result));
        store::WriteLines(histPath(), lines);
    }

    std::vector<std::vector<Key>> basicKeys() const {
        bool showAC = ex.empty() || justEvaluated;
        return {
            {{showAC ? L"AC" : L"\u232B", showAC ? L"ac" : L"back", 1}, {L"\u00B1", L"neg", 1}, {L"%", L"%", 1}, {L"\u00F7", L"/", 2}},
            {{L"7", L"7", 0}, {L"8", L"8", 0}, {L"9", L"9", 0}, {L"\u00D7", L"*", 2}},
            {{L"4", L"4", 0}, {L"5", L"5", 0}, {L"6", L"6", 0}, {L"\u2212", L"-", 2}},
            {{L"1", L"1", 0}, {L"2", L"2", 0}, {L"3", L"3", 0}, {L"+", L"+", 2}},
            {{L"0", L"0", 0, true}, {std::wstring(1, Dec()), L".", 0}, {L"=", L"=", 2}},
        };
    }
    std::vector<std::vector<Key>> sciKeys() const {
        return {
            {{L"(", L"(", 3}, {L")", L")", 3}, {L"mc", L"mc", 3}, {L"m+", L"m+", 3}, {L"m\u2212", L"m-", 3}, {L"mr", L"mr", 3}},
            {{L"2nd", L"2nd", 3}, {L"x\u00B2", L"sq", 3}, {L"x\u00B3", L"cube", 3}, {L"x\u02B8", L"^", 3}, {L"e\u02E3", L"exp", 3}, {L"10\u02E3", L"pow10", 3}},
            {{L"1/x", L"inv", 3}, {L"\u00B2\u221Ax", L"sqrt", 3}, {L"\u00B3\u221Ax", L"cbrt", 3}, {L"\u02B8\u221Ax", L"yroot", 3}, {L"ln", L"ln", 3}, {L"log\u2081\u2080", L"log", 3}},
            {{L"x!", L"!", 3}, {second ? L"sin\u207B\u00B9" : L"sin", L"sin", 3}, {second ? L"cos\u207B\u00B9" : L"cos", L"cos", 3}, {second ? L"tan\u207B\u00B9" : L"tan", L"tan", 3}, {L"e", L"e", 3}, {L"EE", L"EE", 3}},
            {{deg ? L"Rad" : L"Deg", L"rad", 3}, {second ? L"sinh\u207B\u00B9" : L"sinh", L"sinh", 3}, {second ? L"cosh\u207B\u00B9" : L"cosh", L"cosh", 3}, {second ? L"tanh\u207B\u00B9" : L"tanh", L"tanh", 3}, {L"\u03C0", L"pi", 3}, {L"Rand", L"rand", 3}},
        };
    }

    static bool IsOp(wchar_t c) { return c == L'+' || c == L'-' || c == L'*' || c == L'/' || c == L'^'; }

    // the number at the end of the expression (for ± and the memory keys)
    size_t lastNumberStart() const {
        size_t k = ex.size();
        while (k > 0 && (iswdigit(ex[k - 1]) || ex[k - 1] == L'.' || ex[k - 1] == L'E')) --k;
        return k;
    }

    void press(const std::wstring& id) {
        pressed = id;
        pressedAt = NowSeconds();
        error = false;
        auto startFresh = [&](bool keepResult) {
            if (justEvaluated) { if (!keepResult) ex.clear(); justEvaluated = false; }
        };
        if (id.size() == 1 && (iswdigit(id[0]) || id == L".")) {
            startFresh(false);
            if (id == L".") {
                size_t st = lastNumberStart();
                if (ex.substr(st).find(L'.') != std::wstring::npos) return;
                if (st == ex.size()) ex += L"0";
            }
            ex += id;
            return;
        }
        if (id == L"ac") { ex.clear(); justEvaluated = false; return; }
        if (id == L"back") { startFresh(true); if (!ex.empty()) { ex.pop_back(); while (!ex.empty() && iswalpha(ex.back()) && ex.back() != L'p' && ex.back() != L'e' && ex.back() != L'E') ex.pop_back(); } return; }
        if (id == L"+" || id == L"-" || id == L"*" || id == L"/" || id == L"^") {
            startFresh(true);
            if (ex.empty()) { if (id == L"-") ex = L"-"; else ex = L"0" + id; return; }
            if (IsOp(ex.back()) && !(id == L"-" && ex.back() != L'-')) ex.pop_back();
            if (ex.empty() || ex.back() == L'(') { if (id == L"-") ex += id; return; }
            ex += id;
            return;
        }
        if (id == L"=") {
            if (ex.empty()) return;
            std::wstring full = closed();
            double v;
            if (Eval(full, deg, v)) {
                std::wstring res = Format(v);
                history.push_back({Pretty(full), res});
                saveHistory();
                wchar_t buf[64];
                swprintf_s(buf, L"%.15g", v);
                ex = buf;
                for (auto& c : ex) if (c == L'e') c = L'E';
                if (ex.find(L"E+") != std::wstring::npos) ex.erase(ex.find(L"E+") + 1, 1);
                if (!ex.empty() && ex[0] == L'-') ex = L"0" + ex;
                justEvaluated = true;
            } else error = true;
            return;
        }
        if (id == L"neg") {
            startFresh(true);
            size_t st = lastNumberStart();
            if (st == ex.size()) { ex += L"-"; return; }
            if (st > 0 && ex[st - 1] == L'-' && (st == 1 || ex[st - 2] == L'(' || IsOp(ex[st - 2]))) ex.erase(st - 1, 1);
            else if (st > 0 && ex[st - 1] == L'-' && st >= 2 && ex[st - 2] == L'0' && st == 2) ex.erase(0, 2);
            else ex.insert(st, st == 0 ? L"0-" : L"(-");
            return;
        }
        if (id == L"%") { startFresh(true); ex += L"%"; return; }
        if (id == L"(" || id == L")") { startFresh(id == L")"); ex += id; return; }
        if (id == L"2nd") { second = !second; return; }
        if (id == L"rad") { deg = !deg; SetSettingI(L"calcDeg", deg ? 1 : 0); return; }
        if (id == L"mc") { memory = 0; hasMemory = false; return; }
        if (id == L"m+" || id == L"m-") {
            double v;
            if (Eval(closed(), deg, v)) { memory += id == L"m+" ? v : -v; hasMemory = true; }
            return;
        }
        if (id == L"mr") {
            startFresh(false);
            wchar_t buf[64];
            swprintf_s(buf, L"%.15g", memory);
            std::wstring m = buf;
            for (auto& c : m) if (c == L'e') c = L'E';
            if (!ex.empty() && !IsOp(ex.back()) && ex.back() != L'(') ex += L"*";
            ex += memory < 0 ? L"(" + m + L")" : m;
            return;
        }
        if (id == L"sq") { startFresh(true); ex += L"^2"; return; }
        if (id == L"cube") { startFresh(true); ex += L"^3"; return; }
        if (id == L"exp") { startFresh(false); ex += L"e^("; return; }
        if (id == L"pow10") { startFresh(false); ex += L"10^("; return; }
        if (id == L"inv") { startFresh(true); ex = ex.empty() ? L"1/(" : L"1/(" + ex + L")"; return; }
        if (id == L"sqrt" || id == L"cbrt" || id == L"ln" || id == L"log") { startFresh(false); ex += id + L"("; return; }
        if (id == L"yroot") { startFresh(true); ex += L"^(1/"; return; }
        if (id == L"!") { startFresh(true); ex += L"!"; return; }
        if (id == L"sin" || id == L"cos" || id == L"tan" || id == L"sinh" || id == L"cosh" || id == L"tanh") {
            startFresh(false);
            ex += (second ? L"a" : L"") + id + L"(";
            return;
        }
        if (id == L"e") { startFresh(false); ex += L"e"; return; }
        if (id == L"pi") { startFresh(false); ex += L"p"; return; }
        if (id == L"EE") { startFresh(true); if (!ex.empty() && iswdigit(ex.back())) ex += L"E"; return; }
        if (id == L"rand") {
            startFresh(false);
            static std::mt19937 rng{std::random_device{}()};
            wchar_t buf[32];
            swprintf_s(buf, L"%.10f", std::uniform_real_distribution<double>(0, 1)(rng));
            ex += buf;
            return;
        }
    }

    std::wstring closed() const {
        std::wstring e = ex;
        while (!e.empty() && (IsOp(e.back()) || e.back() == L'E')) e.pop_back();
        int open = 0;
        for (wchar_t c : e) { if (c == L'(') ++open; else if (c == L')') --open; }
        while (open-- > 0) e += L")";
        return e;
    }

    bool toolbarControl(float px, float py) const override { return PtIn(modeSeg, px, py) || PtIn(histBtn, px, py) || PtIn(convBtn, px, py); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2;
        histBtn = D2D1::RectF(r.right - S(40), cy - S(13), r.right - S(10), cy + S(13));
        if (hot(histBtn) || showHistory) dc->FillRoundedRectangle(D2D1::RoundedRect(histBtn, S(6), S(6)), Brush(dc, showHistory ? p.sel : p.hover));
        // clock glyph
        D2D1_POINT_2F c = D2D1::Point2F((histBtn.left + histBtn.right) / 2, cy);
        dc->DrawEllipse(D2D1::Ellipse(c, S(7), S(7)), Brush(dc, p.sub), S(1.4f));
        dc->DrawLine(c, D2D1::Point2F(c.x, c.y - S(4)), Brush(dc, p.sub), S(1.4f));
        dc->DrawLine(c, D2D1::Point2F(c.x + S(3), c.y + S(1.5f)), Brush(dc, p.sub), S(1.4f));
        // Convert mode: two arrows
        convBtn = D2D1::RectF(histBtn.left - S(36), cy - S(13), histBtn.left - S(6), cy + S(13));
        if (hot(convBtn) || conv) dc->FillRoundedRectangle(D2D1::RoundedRect(convBtn, S(6), S(6)), Brush(dc, conv ? p.sel : p.hover));
        {
            D2D1_POINT_2F m = D2D1::Point2F((convBtn.left + convBtn.right) / 2, cy);
            auto* br = Brush(dc, p.sub);
            dc->DrawLine(D2D1::Point2F(m.x - S(7), m.y - S(3)), D2D1::Point2F(m.x + S(7), m.y - S(3)), br, S(1.4f));
            dc->DrawLine(D2D1::Point2F(m.x + S(7), m.y - S(3)), D2D1::Point2F(m.x + S(4), m.y - S(6)), br, S(1.4f));
            dc->DrawLine(D2D1::Point2F(m.x + S(7), m.y + S(3)), D2D1::Point2F(m.x - S(7), m.y + S(3)), br, S(1.4f));
            dc->DrawLine(D2D1::Point2F(m.x - S(7), m.y + S(3)), D2D1::Point2F(m.x - S(4), m.y + S(6)), br, S(1.4f));
        }
        float segW = sci ? S(220) : S(150);
        float right = convBtn.left - S(6);
        float left = std::max(r.left + (sidebarW > 0 ? S(14) : S(72)), right - segW);
        modeSeg = D2D1::RectF(left, cy - S(12), right, cy + S(12));
        DrawSegments(dc, modeSeg, {T(L"Standard", L"Basic"), sci ? T(L"Wissenschaftlich", L"Scientific") : T(L"Wiss.", L"Sci.")}, sci ? 1 : 0);
    }

    void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        histHits.clear();
        DrawText(dc, T(L"Verlauf", L"History"), Font(S(13), Weight::Bold), D2D1::RectF(r.left + S(16), r.top + S(6), r.right, r.top + S(26)), p.text, true);
        float y = r.top + S(36);
        int shown = 0;
        for (int k = (int)history.size() - 1; k >= 0 && y < r.bottom - S(60); --k, ++shown) {
            D2D1_RECT_F rr = D2D1::RectF(r.left + S(8), y, r.right - S(8), y + S(46));
            if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(7), S(7)), Brush(dc, p.hover));
            DrawTextRight(dc, history[k].expr, Font(S(11.5f)), D2D1::RectF(rr.left + S(8), rr.top + S(5), rr.right - S(10), rr.top + S(22)), p.sub, true);
            DrawTextRight(dc, history[k].result, Font(S(16), Weight::Medium), D2D1::RectF(rr.left + S(8), rr.top + S(21), rr.right - S(10), rr.bottom - S(2)), p.text, true);
            histHits.push_back({rr, k});
            y += S(50);
        }
        if (history.empty())
            DrawText(dc, T(L"Noch keine Rechnungen", L"No calculations yet"), Font(S(12.5f), Weight::Regular, true), D2D1::RectF(r.left, r.top + S(60), r.right, r.top + S(90)), p.sub);
        clearHistBtn = history.empty() ? D2D1_RECT_F{} : D2D1::RectF(r.left + S(14), r.bottom - S(40), r.right - S(14), r.bottom - S(12));
        if (!history.empty()) DrawPushButton(dc, clearHistBtn, T(L"Verlauf löschen", L"Clear History"), false, hot(clearHistBtn));
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        keyHits.clear();
        // display
        float dispH = S(110) + (conv ? S(52) : 0);
        D2D1_RECT_F disp = D2D1::RectF(b.left + S(16), b.top + S(6), b.right - S(18), b.top + dispH - (conv ? S(52) : 0));
        std::wstring shownExpr = Pretty(ex);
        double v = 0;
        bool live = Eval(closed(), deg, v);
        std::wstring big = error ? T(L"Fehler", L"Error") : ex.empty() ? L"0" : justEvaluated ? Format(v) : live ? Format(v) : Format(0);
        if (!ex.empty() && !justEvaluated && !live && !error) big = L"";
        // Convert mode keeps room on the left for the category pill (top) and the unit pill (big number)
        float exprLeft = disp.left, bigLeft = disp.left;
        if (conv && convFrom >= 0 && convTo >= 0) {
            auto pillW = [&](const std::wstring& t) { return MeasureText(t + L"  \u2304", Font(S(12), Weight::Medium)).width + S(14); };
            exprLeft = disp.left + S(62) + pillW(units::CategoryName(convCat)) + S(10);
            bigLeft = disp.left + pillW(units::Get(convFrom).symbol) + S(10);
        }
        if (!justEvaluated) {
            auto* ef = Font(S(16));
            DrawTextRight(dc, shownExpr, ef, D2D1::RectF(exprLeft, disp.top + S(6), disp.right, disp.top + S(30)), p.sub, true);
        } else if (!history.empty()) {
            DrawTextRight(dc, history.back().expr, Font(S(16)), D2D1::RectF(exprLeft, disp.top + S(6), disp.right, disp.top + S(30)), p.sub, true);
        }
        float fs = 52;
        while (fs > 20 && MeasureText(big, Font(S(fs), Weight::Regular)).width > disp.right - bigLeft) fs -= 2;
        DrawTextRight(dc, big, Font(S(fs), Weight::Regular), D2D1::RectF(bigLeft, disp.bottom - S(70), disp.right, disp.bottom - S(4)), p.text, true);
        // Convert mode: the category, the unit of the value above and the value in the other unit
        catRc = fromRc = toRc = swapRc = {};
        if (conv && convFrom >= 0 && convTo >= 0) {
            double shownV = (error || ex.empty() || (!justEvaluated && !live)) ? 0 : v;
            auto pill = [&](const std::wstring& t, float x0, float y0, float h) {
                float w2 = MeasureText(t + L"  \u2304", Font(S(12), Weight::Medium)).width + S(14);
                D2D1_RECT_F r2 = D2D1::RectF(x0, y0, x0 + w2, y0 + h);
                dc->FillRoundedRectangle(D2D1::RoundedRect(r2, h / 2, h / 2), Brush(dc, hot(r2) ? p.hover : Rgba(p.text.r, p.text.g, p.text.b, 0.07f)));
                DrawText(dc, t + L"  \u2304", Font(S(12), Weight::Medium), D2D1::RectF(r2.left + S(7), r2.top, r2.right, r2.bottom), p.text, true);
                return r2;
            };
            // the unit of the big number, left of it
            fromRc = pill(units::Get(convFrom).symbol, disp.left, disp.bottom - S(44), S(24));
            catRc = pill(units::CategoryName(convCat), disp.left + S(62), disp.top + S(4), S(22));
            float y2 = disp.bottom + S(6);
            dc->FillRectangle(D2D1::RectF(disp.left, y2 - S(4), disp.right, y2 - S(3)), Brush(dc, Rgba(p.text.r, p.text.g, p.text.b, 0.1f)));
            toRc = pill(units::Get(convTo).symbol, disp.left, y2 + S(10), S(24));
            double out = 0;
            std::wstring conv2 = units::Convert(shownV, convFrom, convTo, out) ? Format(out) : L"–";
            float fs2 = 30;
            float avail = disp.right - toRc.right - S(10);
            while (fs2 > 14 && MeasureText(conv2, Font(S(fs2), Weight::Regular)).width > avail) fs2 -= 2;
            DrawTextRight(dc, conv2, Font(S(fs2), Weight::Regular), D2D1::RectF(toRc.right + S(6), y2, disp.right, y2 + S(44)), p.sub, true);
        }
        // indicators
        std::wstring ind;
        if (sci) ind = deg ? L"Deg" : L"Rad";
        if (hasMemory) ind += ind.empty() ? L"M" : L"  M";
        if (!ind.empty()) DrawText(dc, ind, Font(S(11), Weight::Medium), D2D1::RectF(disp.left, disp.top + S(8), disp.left + S(120), disp.top + S(26)), p.sub, true);
        // keys
        float gap = S(9);
        float area = b.bottom - (b.top + dispH) - S(14);
        float rowH = (area - 4 * gap) / 5;
        float x0 = b.left + S(14);
        auto drawKey = [&](const Key& k, D2D1_RECT_F kr) {
            D2D1_COLOR_F bg, fg;
            bool dk = g.dark;
            if (k.kind == 2) { bg = Hex(0xFF9F0A); fg = Hex(0xFFFFFF); }
            else if (k.kind == 1) { bg = dk ? Hex(0x5C5C5E) : Hex(0xD4D4D8); fg = dk ? Hex(0xFFFFFF) : Hex(0x1D1D1F); }
            else if (k.kind == 3) { bg = dk ? Hex(0x2C2C2E) : Hex(0xE8E8EC); fg = dk ? Hex(0xF5F5F7) : Hex(0x1D1D1F); }
            else { bg = dk ? Hex(0x3A3A3C) : Hex(0xF2F2F4); fg = dk ? Hex(0xFFFFFF) : Hex(0x1D1D1F); }
            bool active = (k.id == L"2nd" && second) || (k.id == L"rad" && false);
            if (active) { bg = dk ? Hex(0x8E8E93) : Hex(0xAEAEB2); }
            bool isPressed = pressed == k.id && NowSeconds() - pressedAt < 0.15;
            if (isPressed) { bg.r = std::min(1.0f, bg.r + 0.18f); bg.g = std::min(1.0f, bg.g + 0.18f); bg.b = std::min(1.0f, bg.b + 0.18f); }
            else if (hot(kr)) { bg.r = std::min(1.0f, bg.r * 1.08f + 0.02f); bg.g = std::min(1.0f, bg.g * 1.08f + 0.02f); bg.b = std::min(1.0f, bg.b * 1.08f + 0.02f); }
            float rad = (kr.bottom - kr.top) / 2;
            dc->FillRoundedRectangle(D2D1::RoundedRect(kr, rad, rad), Brush(dc, bg));
            float fsz = k.kind == 3 ? 14.0f : (k.kind == 2 ? 24.0f : 21.0f);
            if (k.label.size() > 2 && k.kind != 3) fsz = 17;
            if (k.wide) {
                D2D1_RECT_F tr = D2D1::RectF(kr.left + rad * 0.62f, kr.top, kr.left + rad * 1.38f, kr.bottom);
                DrawText(dc, k.label, Font(S(fsz), Weight::Regular, true), tr, fg, true);
            } else DrawText(dc, k.label, Font(S(fsz), k.kind == 2 ? Weight::Medium : Weight::Regular, true), kr, fg, true);
            keyHits.push_back({kr, k.id});
        };
        if (sci) {
            auto sk = sciKeys();
            float cw = S(58);
            for (int rI = 0; rI < 5; ++rI)
                for (int c = 0; c < 6; ++c) {
                    float kx = x0 + c * (cw + gap), ky = b.top + dispH + rI * (rowH + gap);
                    drawKey(sk[rI][c], D2D1::RectF(kx, ky, kx + cw, ky + rowH));
                }
            x0 += 6 * (cw + gap) + S(6);
        }
        auto bk = basicKeys();
        float cw = (b.right - S(14) - x0 - 3 * gap) / 4;
        for (int rI = 0; rI < 5; ++rI) {
            float kx = x0;
            for (auto& k : bk[rI]) {
                float w = k.wide ? cw * 2 + gap : cw;
                float ky = b.top + dispH + rI * (rowH + gap);
                drawKey(k, D2D1::RectF(kx, ky, kx + w, ky + rowH));
                kx += w + gap;
            }
        }
    }

    void down(float px, float py, int button) override {
        if (PtIn(histBtn, px, py)) { showHistory = !showHistory; resizeKeep(); return; }
        if (PtIn(convBtn, px, py)) { conv = !conv; fixUnits(); saveConv(); resizeKeep(); return; }
        if (conv && PtIn(catRc, px, py)) { catMenu(catRc.left, catRc.bottom + S(4)); return; }
        if (conv && PtIn(fromRc, px, py)) { unitMenu(true, fromRc.left, fromRc.bottom + S(4)); return; }
        if (conv && PtIn(toRc, px, py)) { unitMenu(false, toRc.left, toRc.bottom + S(4)); return; }
        int seg = SegmentAt(modeSeg, 2, px, py);
        if (seg >= 0) { if ((seg == 1) != sci) { sci = seg == 1; SetSettingI(L"calcSci", sci ? 1 : 0); resizeKeep(); } return; }
        if (PtIn(clearHistBtn, px, py)) { history.clear(); saveHistory(); return; }
        for (auto& h : histHits)
            if (PtIn(h.first, px, py)) {
                std::wstring r = history[h.second].result;
                std::wstring internal;
                for (wchar_t c : r) {
                    if (c == Group() || c == L'\u00A0') continue;
                    if (c == Dec()) internal += L'.';
                    else if (c == L'e') internal += L'E';
                    else internal += c;
                }
                if (button == 1) { CopyToClipboard(r); return; }
                if (justEvaluated || ex.empty()) ex = internal;
                else { if (!IsOp(ex.back()) && ex.back() != L'(') ex += L"*"; ex += internal; }
                justEvaluated = false;
                return;
            }
        for (auto& k : keyHits)
            if (PtIn(k.first, px, py)) { press(k.second); return; }
        if (button == 1 && py < body().top + S(110)) {
            std::vector<MenuItem> m;
            MenuItem cp; cp.text = T(L"Ergebnis kopieren", L"Copy Result");
            cp.action = [this] { double v; if (Eval(closed(), deg, v)) CopyToClipboard(Format(v)); };
            m.push_back(cp);
            popup(m, px, py);
        }
    }

    bool keyDown(UINT vk) override {
        bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        if (ctrl && vk == 'C') { double v; if (Eval(closed(), deg, v)) CopyToClipboard(Format(v)); return true; }
        if (ctrl && vk == 'V') {
            if (OpenClipboard(nullptr)) {
                std::wstring s;
                if (HANDLE hd = GetClipboardData(CF_UNICODETEXT)) if (auto* pp = (const wchar_t*)GlobalLock(hd)) { s = pp; GlobalUnlock(hd); }
                CloseClipboard();
                for (wchar_t c : s) {
                    if (iswdigit(c)) press(std::wstring(1, c));
                    else if (c == Dec()) press(L".");
                    else if (c == L'+' || c == L'-' || c == L'*' || c == L'/' || c == L'(' || c == L')') press(std::wstring(1, c));
                }
            }
            return true;
        }
        if (ctrl && vk == '1') { sci = false; SetSettingI(L"calcSci", 0); resizeKeep(); return true; }
        if (ctrl && vk == '2') { sci = true; SetSettingI(L"calcSci", 1); resizeKeep(); return true; }
        if (vk == VK_RETURN) { press(L"="); return true; }
        if (vk == VK_BACK) { press(L"back"); return true; }
        if (vk == VK_ESCAPE || vk == VK_DELETE) { press(L"ac"); return true; }
        (void)shift;
        return false;
    }
    void chr(wchar_t c) override {
        if (iswdigit(c)) press(std::wstring(1, c));
        else if (c == L',' || c == L'.') press(L".");
        else if (c == L'+' || c == L'-' || c == L'*' || c == L'/' || c == L'^' || c == L'(' || c == L')' || c == L'%' || c == L'!') press(std::wstring(1, c));
        else if (c == L'x' || c == L'X' || c == L'\u00D7') press(L"*");
        else if (c == L':' || c == L'\u00F7') press(L"/");
        else if (c == L'=') press(L"=");
        else if (c == L'p') press(L"pi");
        else if (c == L'e') press(L"e");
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

static CalcApp* g_app = nullptr;

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new CalcApp();
    g_app->openApp();
    if (!arg.empty()) {   // Spotlight: an expression to continue with
        g_app->ex.clear();
        for (wchar_t c : arg) g_app->chr(c);
        g_app->invalidate();
    }
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new CalcApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    g_app->openApp();
    if (op == L"type") { for (wchar_t c : rest) { if (c == L'=') g_app->press(L"="); else g_app->chr(c); } }
    else if (op == L"press") g_app->press(rest);
    else if (op == L"clicktest") {   // the convert button through the real hit test, then a click
        bool before = g_app->conv;
        int ht = HitAndClick(g_app, g_app->convBtn, true);
        Log(L"calc clicktest: convert button hit %d, conv %d -> %d", ht, before ? 1 : 0, g_app->conv ? 1 : 0);
    }
    else if (op == L"sci") { g_app->sci = rest == L"1"; g_app->resizeKeep(); }
    else if (op == L"history") { g_app->showHistory = rest == L"1"; g_app->resizeKeep(); }
    else if (op == L"conv") {   // conv <0|1> [category] [from] [to]
        std::wistringstream a(rest);
        int on = 0, cat = -1;
        std::wstring f, t;
        a >> on >> cat >> f >> t;
        g_app->conv = on != 0;
        if (cat >= 0) { g_app->convCat = std::clamp(cat, 0, units::kCategories - 1); g_app->convFrom = units::IndexOf(f); g_app->convTo = units::IndexOf(t); }
        g_app->fixUnits();
        g_app->resizeKeep();
        double out = 0;
        units::Convert(1, g_app->convFrom, g_app->convTo, out);
        Log(L"calc conv: 1 %s = %s %s", units::Get(g_app->convFrom).symbol, Format(out).c_str(), units::Get(g_app->convTo).symbol);
    }
    else if (op == L"selftest") {
        struct C { const wchar_t* e; double v; };
        const C cases[] = {{L"1+2*3", 7}, {L"(1+2)*3", 9}, {L"2^10", 1024}, {L"2^3^2", 512}, {L"-3^2", -9}, {L"50%", 0.5}, {L"5!", 120},
                           {L"sin(30)", 0.5}, {L"cos(60)", 0.5}, {L"sqrt(16)", 4}, {L"2p", 2 * kPi}, {L"ln(e)", 1}, {L"log(1000)", 3},
                           {L"1.5E3", 1500}, {L"10/4", 2.5}, {L"3(4+1)", 15}, {L"cbrt(27)", 3}, {L"1/(4)", 0.25}};
        int bad = 0;
        for (auto& c : cases) {
            double v = 0;
            bool ok = Eval(c.e, true, v);
            if (!ok || std::fabs(v - c.v) > 1e-9 * std::max(1.0, std::fabs(c.v))) { ++bad; Log(L"calc selftest FAIL %s = %g", c.e, v); }
        }
        double v;
        if (Eval(L"1/0", true, v)) { ++bad; Log(L"calc selftest FAIL 1/0 accepted"); }
        Log(L"calc selftest: %d of %d failed; format 1234567.891 = %s, 0.1+0.2 = %s", bad, (int)(sizeof(cases) / sizeof(cases[0])) + 1,
            Format(1234567.891).c_str(), [] { double r; Eval(L"0.1+0.2", true, r); return Format(r); }().c_str());
    }
    g_app->invalidate();
}

} // namespace q::calculator
