// QuasarOS - units: the unit table and conversions shared by Spotlight ("10 km in mi") and the
// Calculator's Convert mode. Offline, fixed factors. See units.h.
#include "units.h"
#include <algorithm>
#include <cmath>

namespace q::units {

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

bool TryQuery(const std::wstring& query, std::wstring& out, std::wstring& from) {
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
    // (only for a single comma with 1 to 3 digits before it, not "0,125")
    bool thousands = DecimalSeparator() == L'.' && lastDot == std::wstring::npos && lastComma != std::wstring::npos &&
                     num.size() - lastComma == 4 && num.find(L',') == lastComma && lastComma >= 1 && lastComma <= 3 + (num[0] == L'-' ? 1 : 0) &&
                     num[num[0] == L'-' ? 1 : 0] != L'0';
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

int Count() { return (int)(sizeof(kUnits) / sizeof(kUnits[0])); }
const Unit& Get(int i) { return kUnits[std::clamp(i, 0, Count() - 1)]; }

std::vector<int> UnitsOf(int cat) {
    std::vector<int> v;
    for (int i = 0; i < Count(); ++i) if (kUnits[i].cat == cat) v.push_back(i);
    return v;
}

int IndexOf(const std::wstring& symbol) {
    for (int i = 0; i < Count(); ++i) if (symbol == kUnits[i].symbol) return i;
    return -1;
}

std::wstring CategoryName(int cat) {
    // i18n-table: {de, en} pairs below are translated with T(); "Volumen" has its own German-keyed entry
    // (the English "Volume" is the sound volume elsewhere)
    static const wchar_t* names[kCategories][2] = {
        {L"Länge", L"Length"}, {L"Gewicht und Masse", L"Weight and Mass"}, {L"Volumen", L"Volume"}, {L"Tempo", L"Speed"}, {L"Fläche", L"Area"},
        {L"Datenmenge", L"Data"}, {L"Zeit", L"Time"}, {L"Temperatur", L"Temperature"}, {L"Energie oder Arbeit", L"Energy or Work"}, {L"Druck", L"Pressure"}};
    cat = std::clamp(cat, 0, kCategories - 1);
    return T(names[cat][0], names[cat][1]);
}

bool Convert(double v, int from, int to, double& out) {
    const Unit &a = Get(from), &b = Get(to);
    if (a.cat != b.cat || !std::isfinite(v)) return false;
    out = a.cat == 7 ? FromKelvin(ToKelvin(v, a.factor), b.factor) : v * a.factor / b.factor;
    return std::isfinite(out);
}

} // namespace q::units
