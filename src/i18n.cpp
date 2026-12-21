// QuasarOS - UI languages: English (default), German, Russian, Chinese (Simplified), Hindi, Arabic.
// German and English text is written at each T(de, en) call. The other four languages come from
// the table in i18n_table.inc, looked up by the English text. tools/i18n-check.py lists English
// texts that have no table entry yet.
#include "common.h"
#include <unordered_map>
#include <string_view>

namespace q {

namespace {

struct TrEntry {
    const wchar_t* en;
    const wchar_t* ru;
    const wchar_t* zh;
    const wchar_t* hi;
    const wchar_t* ar;
};

const TrEntry kTable[] = {
#include "i18n_table.inc"
};

using TrMap = std::unordered_map<std::wstring_view, const TrEntry*>;
struct TrMaps { TrMap byEn, byDe; };

// Entries are keyed by the English text. An entry whose key starts with "de:" is keyed by the
// German text instead: it wins over the English key where one English text has two meanings
// ("Lock Screen" is the Apple menu action "Bildschirm sperren" and the page "Sperrbildschirm").
const TrMaps& Maps() {
    // Built once (thread-safe static init) and only read afterwards.
    static const TrMaps maps = [] {
        TrMaps m;
        m.byEn.reserve(sizeof(kTable) / sizeof(kTable[0]) * 2);
        for (const TrEntry& e : kTable) {
            std::wstring_view k(e.en);
            if (k.rfind(L"de:", 0) == 0) m.byDe.emplace(k.substr(3), &e);
            else m.byEn.emplace(k, &e);
        }
        return m;
    }();
    return maps;
}

struct LangInfo { const wchar_t* code; const wchar_t* native; const wchar_t* locale; };
const LangInfo kLangs[kLangCount] = {
    {L"en", L"English", L"en-US"},
    {L"de", L"Deutsch", L"de-DE"},
    {L"ru", L"Русский", L"ru-RU"},
    {L"zh", L"中文", L"zh-CN"},
    {L"hi", L"हिन्दी", L"hi-IN"},
    {L"ar", L"العربية", L"ar-SA"},
};

int Index(Lang l) { return std::clamp((int)l, 0, kLangCount - 1); }

} // namespace

std::vector<std::wstring> AllTranslations(const wchar_t* de, const wchar_t* en) {
    std::vector<std::wstring> v;
    if (de) v.push_back(de);
    if (en) v.push_back(en);
    if (!en) return v;
    const TrMaps& m = Maps();
    const TrEntry* e = nullptr;
    if (de) { auto it = m.byDe.find(std::wstring_view(de)); if (it != m.byDe.end()) e = it->second; }
    if (!e) { auto it = m.byEn.find(std::wstring_view(en)); if (it != m.byEn.end()) e = it->second; }
    if (e) for (const wchar_t* s : {e->ru, e->zh, e->hi, e->ar}) if (s && *s) v.push_back(s);
    return v;
}

const wchar_t* Translate(const wchar_t* de, const wchar_t* en) {
    if (!en) return L"";
    const TrMaps& m = Maps();
    const TrEntry* e = nullptr;
    if (de && !m.byDe.empty()) {
        auto it = m.byDe.find(std::wstring_view(de));
        if (it != m.byDe.end()) e = it->second;
    }
    if (!e) {
        auto it = m.byEn.find(std::wstring_view(en));
        if (it == m.byEn.end()) return en;
        e = it->second;
    }
    const wchar_t* s = nullptr;
    switch (g.lang) {
    case Lang::ru: s = e->ru; break;
    case Lang::zh: s = e->zh; break;
    case Lang::hi: s = e->hi; break;
    case Lang::ar: s = e->ar; break;
    default: return en;
    }
    return (s && *s) ? s : en;
}

// Replaces the "%s" placeholders of a translated template in order (inserted text is not scanned again).
static std::wstring Fill(const wchar_t* tpl, const std::wstring* args, int n) {
    std::wstring out;
    int used = 0;
    for (const wchar_t* p = tpl; *p; ++p) {
        if (p[0] == L'%' && p[1] == L's' && used < n) { out += args[used++]; ++p; }
        else out += *p;
    }
    return out;
}

std::wstring TF(const wchar_t* de, const wchar_t* en, const std::wstring& arg) {
    return Fill(T(de, en), &arg, 1);
}

std::wstring TF2(const wchar_t* de, const wchar_t* en, const std::wstring& a, const std::wstring& b) {
    std::wstring args[2] = {a, b};
    return Fill(T(de, en), args, 2);
}

const wchar_t* LangCode(Lang l) { return kLangs[Index(l)].code; }
const wchar_t* LangNativeName(Lang l) { return kLangs[Index(l)].native; }
const wchar_t* LocaleName() { return kLangs[Index(g.lang)].locale; }

Lang LangFromCode(const std::wstring& code) {
    std::wstring c = ToLower(code);
    for (int i = 0; i < kLangCount; ++i)
        if (c == kLangs[i].code) return (Lang)i;
    return Lang::en;
}

void SetLanguage(Lang l) {
    g.lang = (Lang)Index(l);
    g.german = g.lang == Lang::de;
}

Lang SavedLanguage() { return LangFromCode(SettingS(L"language", L"en")); }

// ---- Dates and times --------------------------------------------------------
static std::wstring DateFmt(const wchar_t* locale, const SYSTEMTIME& st, const wchar_t* pic) {
    wchar_t b[80] = {};
    GetDateFormatEx(locale, 0, &st, pic, b, 80, nullptr);
    return b;
}

static std::wstring TimeFmt(const wchar_t* locale, const SYSTEMTIME& st, bool seconds) {
    wchar_t b[80] = {};
    GetTimeFormatEx(locale, seconds ? 0 : TIME_NOSECONDS, &st, nullptr, b, 80);
    return b;
}

static std::wstring StripDots(std::wstring s) {
    while (!s.empty() && s.back() == L'.') s.pop_back();
    return s;
}

// Arabic-Indic digits, as macOS shows them for Arabic.
static std::wstring ArabicDigits(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'0' && c <= L'9') c = (wchar_t)(0x0660 + (c - L'0'));
    return s;
}

// Menu bar clock in the style macOS uses for each language, for example
//   en "Sat Dec 19  9:18 PM"      de "Sa. 19. Dez.  21:18"      ru "Сб 19 дек.  21:18"
//   zh "12月19日 周六  21:18"      hi "शनि 19 दिसम्बर  21:18"    ar "السبت ١٩ ديسمبر  ٩:١٨ م"
std::wstring LocalClockText(const SYSTEMTIME& st, bool weekday, bool date, bool seconds) {
    const wchar_t* loc = LocaleName();
    std::wstring wd = StripDots(DateFmt(loc, st, L"ddd"));
    std::wstring day = std::to_wstring(st.wDay);
    std::wstring out, time = TimeFmt(loc, st, seconds);
    auto add = [&](const std::wstring& s) {
        if (s.empty()) return;
        if (!out.empty()) out += L" ";
        out += s;
    };
    switch (g.lang) {
    case Lang::de: {
        std::wstring mo = StripDots(DateFmt(loc, st, L"MMM"));
        if (weekday) add(wd + L".");
        if (date) add(day + L". " + mo + L".");
        break;
    }
    case Lang::ru: {
        // Short month in the genitive like macOS ("19 дек.", but "19 мая").
        std::wstring mo = StripDots(DateFmt(loc, st, L"MMM"));
        if (st.wMonth == 5) mo = L"мая";
        else mo += L".";
        if (weekday) add(wd);
        if (date) add(day + L" " + mo);
        break;
    }
    case Lang::zh:
        if (date) add(std::to_wstring(st.wMonth) + L"月" + day + L"日");
        if (weekday) add(wd);
        break;
    case Lang::hi: {
        std::wstring mo = StripDots(DateFmt(loc, st, L"MMM"));
        if (weekday) add(wd);
        if (date) add(day + L" " + mo);
        break;
    }
    case Lang::ar: {
        // ar-SA formats dates in the Hijri calendar: the month name comes from the Gregorian
        // Arabic names (ar-EG), like the Gregorian calendar macOS uses by default.
        std::wstring mo = DateFmt(L"ar-EG", st, L"MMMM");
        if (weekday) add(wd);
        if (date) add(day + L" " + mo);
        // "09:18 م" -> "9:18 م"
        if (time.size() > 1 && time[0] == L'0' && iswdigit(time[1])) time.erase(0, 1);
        out = ArabicDigits(out);
        time = ArabicDigits(time);
        break;
    }
    default: {
        std::wstring mo = StripDots(DateFmt(loc, st, L"MMM"));
        if (weekday) add(wd);
        if (date) add(mo + L" " + day);
        break;
    }
    }
    return out.empty() ? time : out + L"  " + time;
}

// File name (without folder) for a screenshot, like macOS: "Screenshot 2026-12-19 at 21.18.05.png".
std::wstring ScreenshotFileName(const SYSTEMTIME& st) {
    wchar_t d[32], t[32];
    swprintf_s(d, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    swprintf_s(t, L"%02d.%02d.%02d", st.wHour, st.wMinute, st.wSecond);
    return TF2(L"Bildschirmfoto %s um %s", L"Screenshot %s at %s", d, t) + L".png";
}

// Decimal separator of the UI language (Spotlight calculator).
wchar_t DecimalSeparator() {
    // Arabic keeps "." because the result uses Latin digits (it is copied to the clipboard).
    return (g.lang == Lang::de || g.lang == Lang::ru) ? L',' : L'.';
}

} // namespace q
