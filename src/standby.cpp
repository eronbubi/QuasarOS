// QuasarOS - StandBy like on the iPhone, freely designed (2.6).
//
// After a few minutes without input a full screen shows one of six pages: a clock, widgets, a photo
// slideshow, the music playing, a world clock or the calendar. Arrow keys or the mouse wheel switch
// the page; any other key, a click or moving the mouse ends it. A right click opens the editor:
// the page is shown smaller at the top and a panel below sets everything: eight ready designs and
// four own slots, clock style (digital, stacked, flip, analog with four dials, words, dot matrix,
// outline), font and weight, colours, background (also animated), the arrangement (the clock, date,
// weather, battery and music can be dragged; the wheel changes their size), animations (how digits
// change, page transitions, gliding seconds, breathing, burn-in protection), the pages and their
// order, widgets, photos and the night look.
//
// Not over full-screen apps, games or videos, nor while an app keeps the display on. Display off
// and sleep stay as Windows has them. Settings: standby, standbyMin, standbyDesign (the design as
// "key=value|..."), standbySlot1..4 (own designs), standbyPage.
#include "widgetkit.h"
#include "system.h"
#include "apps.h"
#include "popup.h"
#include <powerbase.h>
#include <d2d1effects.h>
#include <shobjidl.h>
#include <algorithm>
#include <sstream>
#include <thread>
#include <atomic>
#include <map>
#include <random>
#include <memory>
#pragma comment(lib, "powrprof.lib")

namespace q {
void DrawWidgetInto(ID2D1DeviceContext* dc, int type, bool wide, const D2D1_RECT_F& box);   // widgets.cpp

namespace media {
struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };
void SetPolling(bool on);
Info Get();
void Command(int c);
}

namespace standby {

namespace {

const int kPages = 6;   // clock, widgets, photos, music, world clock, calendar
const int kElems = 5;   // on the clock page: clock, date, weather, battery, music
const int kPresets = 8;
const int kSlots = 4;

// ---- The design --------------------------------------------------------------------------------

struct Design {
    int clock = 0;          // 0 digital, 1 stacked, 2 flip, 3 analog, 4 words, 5 dot matrix, 6 outline
    int face = 1;           // analog: 0 classic, 1 minimal, 2 sport, 3 roman
    std::wstring font = L"Segoe UI Variable Display";
    int weight = 200, size = 100, h24 = 1, secs = 0;
    int dateFmt = 0;        // 0 weekday and date, 1 weekday, 2 short date
    int cClock = 0xFFFFFF, cDate = 0x98989D, cAccent = 0xFF9F0A, cBg = 0x000000, shift = 0;
    int bg = 0;             // 0 black, 1 colour, 2 wallpaper, 3 wallpaper blurred, 4 stars, 5 lines, 6 floating dots
    int bgDim = 45;         // darkening of the wallpaper, %
    // elements: centre in 1/1000 of the screen, size in %
    int ex[kElems] = {500, 500, 280, 720, 500};
    int ey[kElems] = {540, 250, 860, 860, 930};
    int es[kElems] = {100, 100, 100, 100, 100};
    int eon[kElems] = {1, 1, 0, 0, 0};
    int digit = 3;          // 0 none, 1 roll, 2 flip, 3 fade, 4 slide, 5 spring
    int pageFx = 0;         // 0 swipe, 1 fade, 2 zoom
    int smooth = 1, blink = 0, breathe = 0, burn = 1;
    int pages = 0x3F;       // a bit per page
    std::wstring order = L"012345";
    int wCount = 2, wLayout = 0, wDark = 1;   // layout: 0 side by side, 1 big and small, 2 stack
    int wt[3] = {1, 6, 57};
    std::wstring photoDir, cities = L"0,1,2,3";
    int photoFx = 1, photoSec = 12, shuffle = 1, photoClock = 1;   // fx: fade, Ken Burns, slide; clock: off, left, right, centre
    int night = 1, nightFrom = 22, nightTo = 6, cNight = 0xFF453A;   // 0 off, 1 dim, 2 red, 3 own colour
};

struct IntField { const wchar_t* k; int Design::* p; };
const IntField kInts[] = {
    {L"clock", &Design::clock}, {L"face", &Design::face}, {L"weight", &Design::weight}, {L"size", &Design::size},
    {L"h24", &Design::h24}, {L"secs", &Design::secs}, {L"dateFmt", &Design::dateFmt}, {L"cClock", &Design::cClock},
    {L"cDate", &Design::cDate}, {L"cAccent", &Design::cAccent}, {L"cBg", &Design::cBg}, {L"shift", &Design::shift},
    {L"bg", &Design::bg}, {L"bgDim", &Design::bgDim}, {L"digit", &Design::digit}, {L"pageFx", &Design::pageFx},
    {L"smooth", &Design::smooth}, {L"blink", &Design::blink}, {L"breathe", &Design::breathe}, {L"burn", &Design::burn},
    {L"pages", &Design::pages}, {L"wCount", &Design::wCount}, {L"wLayout", &Design::wLayout}, {L"wDark", &Design::wDark},
    {L"photoFx", &Design::photoFx}, {L"photoSec", &Design::photoSec}, {L"shuffle", &Design::shuffle},
    {L"photoClock", &Design::photoClock}, {L"night", &Design::night}, {L"nightFrom", &Design::nightFrom},
    {L"nightTo", &Design::nightTo}, {L"cNight", &Design::cNight},
};

std::wstring Encode(const Design& d) {
    std::wstring s;
    auto put = [&](const std::wstring& k, const std::wstring& v) { s += k + L"=" + v + L"|"; };
    for (auto& f : kInts) put(f.k, std::to_wstring(d.*(f.p)));
    for (int i = 0; i < kElems; ++i) {
        put(L"ex" + std::to_wstring(i), std::to_wstring(d.ex[i]));
        put(L"ey" + std::to_wstring(i), std::to_wstring(d.ey[i]));
        put(L"es" + std::to_wstring(i), std::to_wstring(d.es[i]));
        put(L"eon" + std::to_wstring(i), std::to_wstring(d.eon[i]));
    }
    for (int i = 0; i < 3; ++i) put(L"wt" + std::to_wstring(i), std::to_wstring(d.wt[i]));
    put(L"font", d.font);
    put(L"order", d.order);
    put(L"cities", d.cities);
    put(L"dir", d.photoDir);   // a path never contains "|"
    return s;
}

Design Decode(const std::wstring& s) {
    Design d;
    std::map<std::wstring, std::wstring> kv;
    for (size_t a = 0; a < s.size();) {
        size_t e = s.find(L'|', a);
        if (e == std::wstring::npos) e = s.size();
        std::wstring item = s.substr(a, e - a);
        size_t eq = item.find(L'=');
        if (eq != std::wstring::npos) kv[item.substr(0, eq)] = item.substr(eq + 1);
        a = e + 1;
    }
    auto geti = [&](const std::wstring& k, int& v) { auto it = kv.find(k); if (it != kv.end() && !it->second.empty()) v = _wtoi(it->second.c_str()); };
    for (auto& f : kInts) geti(f.k, d.*(f.p));
    for (int i = 0; i < kElems; ++i) {
        geti(L"ex" + std::to_wstring(i), d.ex[i]);
        geti(L"ey" + std::to_wstring(i), d.ey[i]);
        geti(L"es" + std::to_wstring(i), d.es[i]);
        geti(L"eon" + std::to_wstring(i), d.eon[i]);
    }
    for (int i = 0; i < 3; ++i) geti(L"wt" + std::to_wstring(i), d.wt[i]);
    if (kv.count(L"font") && !kv[L"font"].empty()) d.font = kv[L"font"];
    if (kv.count(L"order") && kv[L"order"].size() == (size_t)kPages) d.order = kv[L"order"];
    if (kv.count(L"cities") && !kv[L"cities"].empty()) d.cities = kv[L"cities"];
    if (kv.count(L"dir")) d.photoDir = kv[L"dir"];
    d.clock = std::clamp(d.clock, 0, 6);
    d.face = std::clamp(d.face, 0, 3);
    d.weight = std::clamp(d.weight / 100 * 100, 100, 900);
    d.size = std::clamp(d.size, 40, 200);
    d.bg = std::clamp(d.bg, 0, 6);
    d.bgDim = std::clamp(d.bgDim, 0, 90);
    d.digit = std::clamp(d.digit, 0, 5);
    d.pageFx = std::clamp(d.pageFx, 0, 2);
    d.wCount = std::clamp(d.wCount, 1, 3);
    d.wLayout = std::clamp(d.wLayout, 0, 2);
    d.night = std::clamp(d.night, 0, 3);
    d.nightFrom = std::clamp(d.nightFrom, 0, 23);
    d.nightTo = std::clamp(d.nightTo, 0, 23);
    d.photoSec = std::clamp(d.photoSec, 3, 600);
    d.photoFx = std::clamp(d.photoFx, 0, 2);
    d.photoClock = std::clamp(d.photoClock, 0, 3);
    d.eon[0] = 1;
    d.pages |= 1;   // the clock page is always there
    for (int i = 0; i < kElems; ++i) {
        d.ex[i] = std::clamp(d.ex[i], 0, 1000);
        d.ey[i] = std::clamp(d.ey[i], 0, 1000);
        d.es[i] = std::clamp(d.es[i], 30, 300);
    }
    return d;
}

std::wstring PresetName(int i) {
    switch (i) {
    case 0: return T(L"Minimal", L"Minimal");
    case 1: return T(L"Kräftig", L"Bold");
    case 2: return T(L"Retro-Flip", L"Retro Flip");
    case 3: return T(L"Editorial", L"Editorial");
    case 4: return T(L"Sport", L"Sport");
    case 5: return T(L"Terminal", L"Terminal");
    case 6: return T(L"Pastell", L"Pastel");
    default: return T(L"Mono", L"Mono");
    }
}

// The look of a ready design; pages, widgets, photos, night and the shown elements stay as they are.
void ApplyPreset(Design& d, int i) {
    Design p;
    switch (i) {
    case 0:
        p.weight = 200; p.digit = 3;
        break;
    case 1:
        p.clock = 1; p.weight = 900; p.size = 112; p.cClock = 0xFFD60A; p.cAccent = 0xFF375F; p.cDate = 0xFFFFFF;
        p.cBg = 0x0B0B0C; p.bg = 1; p.digit = 5;
        p.ex[0] = 330; p.ey[0] = 500; p.ex[1] = 760; p.ey[1] = 430; p.ex[2] = 760; p.ey[2] = 540; p.ex[3] = 760; p.ey[3] = 630; p.ex[4] = 760; p.ey[4] = 720;
        break;
    case 2:
        p.clock = 2; p.font = L"Bahnschrift"; p.weight = 700; p.cBg = 0x101012; p.bg = 1; p.digit = 2; p.cDate = 0xB0B0B5;
        p.ey[1] = 830;
        break;
    case 3:
        p.clock = 4; p.font = L"Georgia"; p.weight = 400; p.cClock = 0xF2EDE4; p.cAccent = 0xE0A458; p.cDate = 0xB7AE9F;
        p.cBg = 0x17130F; p.bg = 1; p.digit = 3; p.ey[1] = 170;
        break;
    case 4:
        p.clock = 3; p.face = 2; p.font = L"Bahnschrift"; p.weight = 700; p.cAccent = 0x30D158; p.digit = 4;
        p.ex[0] = 360; p.ex[1] = 770; p.ey[1] = 440; p.ex[2] = 770; p.ey[2] = 540; p.ex[3] = 770; p.ey[3] = 630; p.ex[4] = 770; p.ey[4] = 720;
        break;
    case 5:
        p.clock = 5; p.font = L"Cascadia Mono"; p.weight = 400; p.cClock = 0x33FF66; p.cDate = 0x22B04F; p.cAccent = 0x33FF66;
        p.cBg = 0x020A04; p.bg = 1; p.blink = 1; p.digit = 1; p.dateFmt = 2; p.ey[1] = 760;
        break;
    case 6:
        p.weight = 600; p.cBg = 0xF4DCE6; p.bg = 6; p.cClock = 0x3B2F5C; p.cDate = 0x6E5F8F; p.cAccent = 0x8E6CF0; p.digit = 5; p.breathe = 1;
        break;
    default:
        p.clock = 6; p.weight = 800; p.cAccent = 0x8E8E93; p.cDate = 0x8E8E93; p.bg = 4; p.digit = 4;
        p.ex[0] = 360; p.ey[0] = 620; p.ex[1] = 360; p.ey[1] = 370;
        break;
    }
    d.clock = p.clock; d.face = p.face; d.font = p.font; d.weight = p.weight; d.size = p.size; d.dateFmt = p.dateFmt;
    d.cClock = p.cClock; d.cDate = p.cDate; d.cAccent = p.cAccent; d.cBg = p.cBg; d.shift = p.shift; d.bg = p.bg;
    d.digit = p.digit; d.blink = p.blink; d.breathe = p.breathe;
    for (int k = 0; k < kElems; ++k) { d.ex[k] = p.ex[k]; d.ey[k] = p.ey[k]; d.es[k] = p.es[k]; }
}

// The look of an own slot (pages, widgets, photos and night stay).
void ApplyLook(Design& d, const Design& s) {
    d.clock = s.clock; d.face = s.face; d.font = s.font; d.weight = s.weight; d.size = s.size; d.h24 = s.h24;
    d.secs = s.secs; d.dateFmt = s.dateFmt; d.cClock = s.cClock; d.cDate = s.cDate; d.cAccent = s.cAccent;
    d.cBg = s.cBg; d.shift = s.shift; d.bg = s.bg; d.bgDim = s.bgDim; d.digit = s.digit; d.pageFx = s.pageFx;
    d.smooth = s.smooth; d.blink = s.blink; d.breathe = s.breathe; d.burn = s.burn;
    for (int k = 0; k < kElems; ++k) { d.ex[k] = s.ex[k]; d.ey[k] = s.ey[k]; d.es[k] = s.es[k]; d.eon[k] = s.eon[k]; }
}

// Arrangements of the clock page.
std::wstring LayoutName(int i) {
    switch (i) {
    case 0: return T(L"Mitte", L"Centre");
    case 1: return T(L"Links", L"Left");
    case 2: return T(L"Rechts", L"Right");
    case 3: return T(L"Oben", L"Top");
    default: return T(L"Ecke", L"Corner");
    }
}
void ApplyLayout(Design& d, int i) {
    static const int L[5][kElems][2] = {
        {{500, 540}, {500, 250}, {280, 860}, {720, 860}, {500, 930}},
        {{330, 500}, {760, 400}, {760, 510}, {760, 600}, {760, 690}},
        {{670, 500}, {240, 400}, {240, 510}, {240, 600}, {240, 690}},
        {{500, 360}, {500, 650}, {330, 800}, {670, 800}, {500, 900}},
        {{300, 700}, {300, 470}, {820, 140}, {820, 220}, {300, 880}},
    };
    for (int k = 0; k < kElems; ++k) { d.ex[k] = L[i][k][0]; d.ey[k] = L[i][k][1]; d.es[k] = 100; }
}

// ---- Colours -----------------------------------------------------------------------------------

D2D1_COLOR_F Col(int rgb, float a = 1.0f) { return Rgba(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, a); }

void ToHsv(int rgb, float& h, float& s, float& v) {
    float r = ((rgb >> 16) & 255) / 255.0f, g2 = ((rgb >> 8) & 255) / 255.0f, b = (rgb & 255) / 255.0f;
    float mx = std::max({r, g2, b}), mn = std::min({r, g2, b}), dd = mx - mn;
    v = mx;
    s = mx > 0 ? dd / mx : 0;
    if (dd <= 0) h = 0;
    else if (mx == r) h = 60 * fmodf((g2 - b) / dd + 6, 6);
    else if (mx == g2) h = 60 * ((b - r) / dd + 2);
    else h = 60 * ((r - g2) / dd + 4);
}
int FromHsv(float h, float s, float v) {
    h = fmodf(fmodf(h, 360) + 360, 360);
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60, 2) - 1)), m = v - c, r = 0, g2 = 0, b = 0;
    if (h < 60) { r = c; g2 = x; } else if (h < 120) { r = x; g2 = c; } else if (h < 180) { g2 = c; b = x; }
    else if (h < 240) { g2 = x; b = c; } else if (h < 300) { r = x; b = c; } else { r = c; b = x; }
    auto q8 = [](float f) { return std::clamp((int)std::lround(f * 255), 0, 255); };
    return (q8(r + m) << 16) | (q8(g2 + m) << 8) | q8(b + m);
}
int ShiftHue(int rgb, float deg) { float h, s, v; ToHsv(rgb, h, s, v); return s < 0.05f ? rgb : FromHsv(h + deg, s, v); }
int Mix(int a, int b, float t) {
    auto ch = [&](int sh) { return (int)std::lround(((a >> sh) & 255) * (1 - t) + ((b >> sh) & 255) * t) << sh; };
    return ch(16) | ch(8) | ch(0);
}

// ---- Fonts -------------------------------------------------------------------------------------

const std::vector<std::wstring>& Fonts() {
    static std::vector<std::wstring> v;
    if (v.empty()) {
        const wchar_t* want[] = {L"Segoe UI Variable Display", L"Segoe UI", L"Bahnschrift", L"Arial Black", L"Impact", L"Georgia",
                                 L"Sitka Banner", L"Cambria", L"Cascadia Mono", L"Consolas", L"Candara", L"Corbel", L"Trebuchet MS",
                                 L"Franklin Gothic Medium", L"Ink Free", L"Segoe Print", L"Gabriola", L"Courier New"};
        ComPtr<IDWriteFontCollection> col;
        if (gfx.dw) gfx.dw->GetSystemFontCollection(&col);
        for (auto* f : want) {
            UINT32 i = 0;
            BOOL ex = FALSE;
            if (col && SUCCEEDED(col->FindFamilyName(f, &i, &ex)) && ex) v.push_back(f);
        }
        if (v.empty()) v.push_back(L"Segoe UI");
    }
    return v;
}

// Glyph outlines (digits, colon) of one font, so every digit can be moved, folded and outlined.
struct Glyph { ComPtr<ID2D1PathGeometry> geo; float adv = 0; };   // at an em size of 100
struct Face {
    ComPtr<IDWriteFontFace> face;
    float upm = 2048, cap = 1434;
    float digitAdv = 60;
    std::map<wchar_t, Glyph> glyphs;
    const Glyph& get(wchar_t c) {
        auto it = glyphs.find(c);
        if (it != glyphs.end()) return it->second;
        Glyph gl;
        if (face) {
            UINT32 cp = c;
            UINT16 gi = 0;
            face->GetGlyphIndices(&cp, 1, &gi);
            DWRITE_GLYPH_METRICS gm{};
            face->GetDesignGlyphMetrics(&gi, 1, &gm);
            gl.adv = gm.advanceWidth * 100.0f / upm;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(gfx.d2d->CreatePathGeometry(&gl.geo)) && SUCCEEDED(gl.geo->Open(&sink))) {
                face->GetGlyphRunOutline(100.0f, &gi, nullptr, nullptr, 1, FALSE, FALSE, sink.Get());
                sink->Close();
            }
        }
        return glyphs[c] = gl;
    }
    float capPx(float em) const { return cap / upm * em; }
};

std::map<std::wstring, std::unique_ptr<Face>> g_faces;

Face& FaceOf(const std::wstring& family, int weight) {
    std::wstring key = family + L"#" + std::to_wstring(weight);
    auto it = g_faces.find(key);
    if (it != g_faces.end()) return *it->second;
    if (g_faces.size() > 96) g_faces.clear();
    auto f = std::make_unique<Face>();
    ComPtr<IDWriteFontCollection> col;
    if (gfx.dw) gfx.dw->GetSystemFontCollection(&col);
    UINT32 idx = 0;
    BOOL ex = FALSE;
    if (col) col->FindFamilyName(family.c_str(), &idx, &ex);
    if (col && !ex) col->FindFamilyName(L"Segoe UI", &idx, &ex);
    ComPtr<IDWriteFontFamily> fam;
    ComPtr<IDWriteFont> font;
    if (col && ex && SUCCEEDED(col->GetFontFamily(idx, &fam)) &&
        SUCCEEDED(fam->GetFirstMatchingFont((DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)))
        font->CreateFontFace(&f->face);
    if (f->face) {
        DWRITE_FONT_METRICS m{};
        f->face->GetMetrics(&m);
        f->upm = m.designUnitsPerEm ? m.designUnitsPerEm : 2048;
        f->cap = m.capHeight ? m.capHeight : m.ascent * 0.7f;
    }
    float mx = 0;
    for (wchar_t c = L'0'; c <= L'9'; ++c) mx = std::max(mx, f->get(c).adv);
    f->digitAdv = mx > 0 ? mx : 60;
    Face& ref = *f;
    g_faces[key] = std::move(f);
    return ref;
}

// Text formats of the chosen font (date, words, names).
std::map<std::wstring, ComPtr<IDWriteTextFormat>> g_fmts;
IDWriteTextFormat* Fmt(const std::wstring& family, int weight, float size, int align = 1) {
    size = std::max(1.0f, size);
    std::wstring key = family + L"#" + std::to_wstring(weight) + L"#" + std::to_wstring((int)(size * 2)) + L"#" + std::to_wstring(align);
    auto it = g_fmts.find(key);
    if (it != g_fmts.end()) return it->second.Get();
    if (g_fmts.size() > 400) g_fmts.clear();
    ComPtr<IDWriteTextFormat> f;
    if (FAILED(gfx.dw->CreateTextFormat(family.c_str(), nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, size, LocaleName(), &f)))
        return Font(size);
    f->SetTextAlignment(align == 0 ? DWRITE_TEXT_ALIGNMENT_LEADING : align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    g_fmts[key] = f;
    return f.Get();
}

// Centred text; returns its box.
D2D1_RECT_F TextAt(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, float cx, float cy, D2D1_COLOR_F c, float size) {
    D2D1_SIZE_F m = MeasureText(s, f);
    D2D1_RECT_F r = D2D1::RectF(cx - m.width / 2 - size, cy - size, cx + m.width / 2 + size, cy + size);
    if (c.a > 0.003f) DrawText(dc, s, f, r, c);
    return D2D1::RectF(cx - m.width / 2, cy - m.height / 2, cx + m.width / 2, cy + m.height / 2);
}

ComPtr<ID2D1StrokeStyle> g_round;
ID2D1StrokeStyle* Round() {
    if (!g_round) gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &g_round);
    return g_round.Get();
}

// ---- Time --------------------------------------------------------------------------------------

struct Clock {
    SYSTEMTIME st{};
    float secF = 0;     // seconds with the fraction
};
Clock NowClock() {
    Clock c;
    GetLocalTime(&c.st);
    c.secF = c.st.wSecond + c.st.wMilliseconds / 1000.0f;
    return c;
}
int Hour12(int h, bool h24) { if (h24) return h; h %= 12; return h ? h : 12; }

// Words for the time, rounded to five minutes (German and English; other languages show digits).
bool Phrase(const SYSTEMTIME& st, std::wstring out[3]) {
    int m = (st.wMinute + 2) / 5 * 5, h = st.wHour;
    if (m == 60) { m = 0; ++h; }
    int hh = h % 12, nx = (h + 1) % 12;
    if (g.lang == Lang::de) {
        static const wchar_t* n[] = {L"zwölf", L"eins", L"zwei", L"drei", L"vier", L"fünf", L"sechs", L"sieben", L"acht", L"neun", L"zehn", L"elf"};
        static const wchar_t* pre[] = {L"", L"fünf nach", L"zehn nach", L"Viertel nach", L"zwanzig nach", L"fünf vor halb", L"halb",
                                       L"fünf nach halb", L"zwanzig vor", L"Viertel vor", L"zehn vor", L"fünf vor"};
        out[0] = L"Es ist";
        out[1] = pre[m / 5];
        out[2] = m == 0 ? std::wstring(hh == 1 ? L"ein" : n[hh]) + L" Uhr" : std::wstring(n[m >= 25 ? nx : hh]);
        return true;
    }
    if (g.lang == Lang::en) {
        static const wchar_t* n[] = {L"twelve", L"one", L"two", L"three", L"four", L"five", L"six", L"seven", L"eight", L"nine", L"ten", L"eleven"};
        static const wchar_t* pre[] = {L"", L"five past", L"ten past", L"quarter past", L"twenty past", L"twenty-five past", L"half past",
                                       L"twenty-five to", L"twenty to", L"quarter to", L"ten to", L"five to"};
        out[0] = L"It's";
        out[1] = pre[m / 5];
        out[2] = m == 0 ? std::wstring(n[hh]) + L" o'clock" : std::wstring(n[m > 30 ? nx : hh]);
        return true;
    }
    return false;
}

std::wstring DateText(const SYSTEMTIME& st, int fmt) {
    wchar_t b[96] = {};
    if (fmt == 1) GetDateFormatEx(LocaleName(), 0, &st, L"dddd", b, 96, nullptr);
    else if (fmt == 2) GetDateFormatEx(LocaleName(), DATE_SHORTDATE, &st, nullptr, b, 96, nullptr);
    else if (g.lang == Lang::de) GetDateFormatEx(LocaleName(), 0, &st, L"dddd, d. MMMM", b, 96, nullptr);
    else if (g.lang == Lang::en) GetDateFormatEx(LocaleName(), 0, &st, L"dddd, MMMM d", b, 96, nullptr);
    else GetDateFormatEx(LocaleName(), DATE_LONGDATE, &st, nullptr, b, 96, nullptr);
    return b;
}

// ---- Digits with animations --------------------------------------------------------------------

// The text a group of digits showed before and when it changed.
struct Roll { std::wstring prev, cur; double at = -100; };

float Ease(float p) { p = std::clamp(p, 0.0f, 1.0f); return 1 - (1 - p) * (1 - p) * (1 - p); }
float SpringCurve(float p) { p = std::clamp(p, 0.0f, 1.0f); return 1 - expf(-6 * p) * cosf(11 * p); }
float RollDuration(int fx) { return fx == 5 ? 0.9f : fx == 2 ? 0.5f : 0.55f; }

void Advance(Roll* r, const std::wstring& txt, double now) {
    if (!r || r->cur == txt) return;
    r->prev = r->cur.empty() ? txt : r->cur;
    r->cur = txt;
    r->at = r->prev == txt ? -100 : now;
}

void DrawGlyph(ID2D1DeviceContext* dc, Face& f, wchar_t ch, float x, float base, float em, D2D1_COLOR_F c, bool outline,
               float sx = 1, float sy = 1, float pivotY = 0) {
    const Glyph& gl = f.get(ch);
    if (!gl.geo || c.a <= 0.003f) return;
    float k = em / 100;
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(x, base);
    if (sx != 1 || sy != 1) m = m * D2D1::Matrix3x2F::Scale(sx, sy, D2D1::Point2F(x + gl.adv * k / 2, pivotY));
    dc->SetTransform(m * old);
    if (outline) dc->DrawGeometry(gl.geo.Get(), Brush(dc, c), 2.4f);
    else dc->FillGeometry(gl.geo.Get(), Brush(dc, c));
    dc->SetTransform(old);
}

float CellW(Face& f, wchar_t ch, float em) { return ch == L':' ? f.get(L':').adv * em / 100 * 0.92f : f.digitAdv * em / 100; }
float DigitsWidth(Face& f, const std::wstring& t, float em) { float w = 0; for (wchar_t c : t) w += CellW(f, c, em); return w; }

// Digits and colons centred at (cx, cy) with the chosen change animation; returns the box.
D2D1_RECT_F Digits(ID2D1DeviceContext* dc, Face& f, const std::wstring& txt, float em, float cx, float cy, D2D1_COLOR_F c,
                   int fx, Roll* roll, double now, bool outline, float colonA) {
    float capPx = f.capPx(em), base = cy + capPx / 2, total = DigitsWidth(f, txt, em), x = cx - total / 2;
    Advance(roll, txt, now);
    float p = roll ? (float)((now - roll->at) / RollDuration(fx)) : 1.0f, e = Ease(p);
    const std::wstring& prev = roll ? roll->prev : txt;
    for (size_t i = 0; i < txt.size(); ++i) {
        wchar_t ch = txt[i];
        // compare from the right: minutes stay in place when the hour gets a digit more
        size_t back = txt.size() - 1 - i;
        wchar_t old = back < prev.size() ? prev[prev.size() - 1 - back] : L' ';
        float cw = CellW(f, ch, em), gx = x + cw / 2 - f.get(ch).adv * em / 200, ogx = x + cw / 2 - f.get(old).adv * em / 200;
        D2D1_COLOR_F cc = c;
        if (ch == L':') cc.a *= colonA;
        if (fx == 0 || p >= 1 || old == ch) {
            DrawGlyph(dc, f, ch, gx, base, em, cc, outline);
        } else if (fx == 1) {   // roll: like a counter, inside the cell
            D2D1_RECT_F clip = D2D1::RectF(x - em * 0.05f, base - capPx * 1.08f, x + cw + em * 0.05f, base + capPx * 0.1f);
            dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (old != L' ') DrawGlyph(dc, f, old, ogx, base - e * capPx * 1.5f, em, cc, outline);
            DrawGlyph(dc, f, ch, gx, base + (1 - e) * capPx * 1.5f, em, cc, outline);
            dc->PopAxisAlignedClip();
        } else if (fx == 2) {   // flip: folds over its middle
            if (p < 0.5f) { if (old != L' ') DrawGlyph(dc, f, old, ogx, base, em, cc, outline, 1, 1 - 2 * p, base - capPx / 2); }
            else DrawGlyph(dc, f, ch, gx, base, em, cc, outline, 1, 2 * p - 1, base - capPx / 2);
        } else if (fx == 3) {   // fade
            D2D1_COLOR_F o = cc; o.a *= 1 - e;
            D2D1_COLOR_F n = cc; n.a *= e;
            if (old != L' ') DrawGlyph(dc, f, old, ogx, base, em, o, outline, 1 + 0.08f * e, 1 + 0.08f * e, base - capPx / 2);
            DrawGlyph(dc, f, ch, gx, base, em, n, outline, 0.92f + 0.08f * e, 0.92f + 0.08f * e, base - capPx / 2);
        } else if (fx == 4) {   // slide up
            D2D1_COLOR_F o = cc; o.a *= 1 - e;
            D2D1_COLOR_F n = cc; n.a *= e;
            if (old != L' ') DrawGlyph(dc, f, old, ogx, base - e * capPx * 0.5f, em, o, outline);
            DrawGlyph(dc, f, ch, gx, base + (1 - e) * capPx * 0.5f, em, n, outline);
        } else {                // spring
            D2D1_COLOR_F o = cc; o.a *= std::max(0.0f, 1 - 3 * p);
            D2D1_COLOR_F n = cc; n.a *= std::min(1.0f, 3 * p);
            float s = 0.35f + 0.65f * SpringCurve(p);
            if (old != L' ') DrawGlyph(dc, f, old, ogx, base, em, o, outline, 1 - 0.3f * p, 1 - 0.3f * p, base - capPx / 2);
            DrawGlyph(dc, f, ch, gx, base, em, n, outline, s, s, base - capPx / 2);
        }
        x += cw;
    }
    return D2D1::RectF(cx - total / 2, base - capPx, cx + total / 2, base);
}

bool Animating(const Roll& r, int fx, double now) { return now - r.at < RollDuration(fx) + 0.4; }

// 5 x 7 dot font
const char* kDotFont[11][7] = {
    {"01110", "10001", "10011", "10101", "11001", "10001", "01110"}, {"00100", "01100", "00100", "00100", "00100", "00100", "01110"},
    {"01110", "10001", "00001", "00010", "00100", "01000", "11111"}, {"11111", "00010", "00100", "00010", "00001", "10001", "01110"},
    {"00010", "00110", "01010", "10010", "11111", "00010", "00010"}, {"11111", "10000", "11110", "00001", "00001", "10001", "01110"},
    {"00110", "01000", "10000", "11110", "10001", "10001", "01110"}, {"11111", "00001", "00010", "00100", "01000", "01000", "01000"},
    {"01110", "10001", "10001", "01110", "10001", "10001", "01110"}, {"01110", "10001", "10001", "01111", "00001", "00010", "01100"},
    {"0", "0", "1", "0", "1", "0", "0"},
};
bool DotOn(wchar_t ch, int col, int row) {
    if (ch == L':') return col == 0 && kDotFont[10][row][0] == '1';
    if (ch < L'0' || ch > L'9') return false;
    return kDotFont[ch - L'0'][row][col] == '1';
}

D2D1_RECT_F DotDigits(ID2D1DeviceContext* dc, const std::wstring& txt, float pitch, float cx, float cy, D2D1_COLOR_F c,
                      bool animate, Roll* roll, double now, float colonA) {
    int cols = 0;
    for (size_t i = 0; i < txt.size(); ++i) cols += (txt[i] == L':' ? 1 : 5) + (i + 1 < txt.size() ? 1 : 0);
    float w = cols * pitch, h = 7 * pitch, x0 = cx - w / 2 + pitch / 2, y0 = cy - h / 2 + pitch / 2;
    Advance(roll, txt, now);
    float p = roll && animate ? (float)((now - roll->at) / 0.7) : 1.0f;
    const std::wstring& prev = roll ? roll->prev : txt;
    D2D1_COLOR_F dim = c;
    dim.a *= 0.09f;
    int col = 0;
    for (size_t i = 0; i < txt.size(); ++i) {
        wchar_t ch = txt[i];
        size_t back = txt.size() - 1 - i;
        wchar_t old = back < prev.size() ? prev[prev.size() - 1 - back] : L' ';
        int n = ch == L':' ? 1 : 5;
        for (int cc = 0; cc < n; ++cc)
            for (int r = 0; r < 7; ++r) {
                float on = DotOn(ch, cc, r) ? 1.0f : 0.0f;
                if (p < 1 && old != ch) {
                    float lp = std::clamp(p * 1.7f - r * 0.1f, 0.0f, 1.0f);   // a wave from the top
                    float was = DotOn(old, cc, r) ? 1.0f : 0.0f;
                    on = was + (on - was) * lp;
                }
                if (ch == L':') on *= colonA;
                D2D1_POINT_2F pt = D2D1::Point2F(x0 + (col + cc) * pitch, y0 + r * pitch);
                dc->FillEllipse(D2D1::Ellipse(pt, pitch * 0.4f, pitch * 0.4f), Brush(dc, dim));
                if (on > 0.01f) { D2D1_COLOR_F lit = c; lit.a *= on; dc->FillEllipse(D2D1::Ellipse(pt, pitch * 0.42f, pitch * 0.42f), Brush(dc, lit)); }
            }
        col += n + 1;
    }
    return D2D1::RectF(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2);
}

// ---- Pictures ----------------------------------------------------------------------------------

struct Picture { std::vector<uint8_t> px; int w = 0, h = 0; };

// Loads a picture so it covers W x H (times "over" for room to zoom).
std::shared_ptr<Picture> LoadPicture(const std::wstring& path, int W, int H, float over) {
    auto ph = std::make_shared<Picture>();
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICBitmapScaler> sc;
    ComPtr<IWICFormatConverter> cv;
    UINT iw = 0, ih = 0;
    if (gfx.wic && SUCCEEDED(gfx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw && ih) {
        float k = std::max((float)W / iw, (float)H / ih) * over;
        UINT tw = std::max(1u, (UINT)(iw * k)), th = std::max(1u, (UINT)(ih * k));
        if (SUCCEEDED(gfx.wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr.Get(), tw, th, WICBitmapInterpolationModeFant)) &&
            SUCCEEDED(gfx.wic->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            ph->px.resize((size_t)tw * th * 4);
            if (SUCCEEDED(cv->CopyPixels(nullptr, tw * 4, (UINT)ph->px.size(), ph->px.data()))) { ph->w = (int)tw; ph->h = (int)th; }
        }
    }
    return ph;
}
ComPtr<ID2D1Bitmap> ToBitmap(ID2D1DeviceContext* dc, const Picture& p) {
    ComPtr<ID2D1Bitmap> b;
    if (p.w <= 0) return b;
    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    dc->CreateBitmap(D2D1::SizeU(p.w, p.h), p.px.data(), p.w * 4, bp, &b);
    return b;
}

// The desktop picture for the background (loaded once per path).
std::wstring g_wallPath;
ComPtr<ID2D1Bitmap> g_wall;
ComPtr<ID2D1Effect> g_blur;
ID2D1Bitmap* Wallpaper(ID2D1DeviceContext* dc) {
    wchar_t path[MAX_PATH * 2] = {};
    SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH * 2, path, 0);
    if (path != g_wallPath) {
        g_wallPath = path;
        g_wall.Reset();
        if (path[0]) {
            auto p = LoadPicture(path, g.monitor.right - g.monitor.left, g.monitor.bottom - g.monitor.top, 1.0f);
            g_wall = ToBitmap(dc, *p);
        }
    }
    return g_wall.Get();
}

// ---- Backgrounds -------------------------------------------------------------------------------

// Animation time in seconds since the first frame: small numbers stay exact as float.
float Tm(double now) { static double t0 = now; return (float)(now - t0); }

struct Star { float x, y, r, ph, sp; };
const std::vector<Star>& Stars() {
    static std::vector<Star> v;
    if (v.empty()) {
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> u(0, 1);
        for (int i = 0; i < 240; ++i) v.push_back({u(rng), u(rng), 0.5f + 1.4f * u(rng) * u(rng), u(rng) * 6.28f, 0.3f + u(rng)});
    }
    return v;
}
struct Blob { float x, y, r, sp, ph, a; };
const std::vector<Blob>& Blobs() {
    static std::vector<Blob> v;
    if (v.empty()) {
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> u(0, 1);
        for (int i = 0; i < 34; ++i) v.push_back({u(rng), u(rng), 0.012f + 0.05f * u(rng) * u(rng), 0.4f + u(rng), u(rng) * 6.28f, 0.08f + 0.14f * u(rng)});
    }
    return v;
}

void DrawBackground(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now, int accent) {
    D2D1_RECT_F all = D2D1::RectF(0, 0, W, H);
    dc->FillRectangle(all, Brush(dc, Col(d.bg == 0 ? 0 : d.cBg)));
    float u = H / 1080.0f;
    switch (d.bg) {
    case 2:
    case 3:
        if (ID2D1Bitmap* b = Wallpaper(dc)) {
            D2D1_SIZE_F bs = b->GetSize();
            float k = std::max(W / bs.width, H / bs.height);
            D2D1_RECT_F r = D2D1::RectF((W - bs.width * k) / 2, (H - bs.height * k) / 2, (W + bs.width * k) / 2, (H + bs.height * k) / 2);
            if (d.bg == 3) {
                if (!g_blur) dc->CreateEffect(CLSID_D2D1GaussianBlur, &g_blur);
                if (g_blur) {
                    g_blur->SetInput(0, b);
                    g_blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 26.0f);
                    g_blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
                    D2D1_MATRIX_3X2_F old;
                    dc->GetTransform(&old);
                    dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(r.left, r.top) * old);
                    dc->DrawImage(g_blur.Get());
                    dc->SetTransform(old);
                }
            } else {
                dc->DrawBitmap(b, r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        }
        dc->FillRectangle(all, Brush(dc, Rgba(0, 0, 0, d.bgDim / 100.0f)));
        break;
    case 4: {
        int tint = Mix(0xFFFFFF, d.cClock, 0.25f);
        for (auto& s : Stars()) {
            float x = fmodf(s.x + Tm(now) * 0.0015f * s.sp, 1.0f);
            float a = 0.2f + 0.65f * (0.5f + 0.5f * sinf(Tm(now) * s.sp * 1.4f + s.ph));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x * W, s.y * H), s.r * u * 1.3f, s.r * u * 1.3f), Brush(dc, Col(tint, a)));
        }
        break;
    }
    case 5:
        for (int i = 0; i < 7; ++i) {
            ComPtr<ID2D1PathGeometry> geo;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(gfx.d2d->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) break;
            float y0 = H * (0.2f + i * 0.1f), amp = H * (0.035f + 0.01f * (i % 3)), ph = Tm(now) * (0.18f + 0.04f * i) + i;
            for (int k = 0; k <= 80; ++k) {
                float x = W * k / 80.0f;
                float y = y0 + amp * sinf(x / W * 6.283f * (1.1f + 0.15f * i) + ph) + amp * 0.4f * sinf(x / W * 15.0f - ph * 1.7f);
                if (k == 0) sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_HOLLOW);
                else sink->AddLine(D2D1::Point2F(x, y));
            }
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            dc->DrawGeometry(geo.Get(), Brush(dc, Col(accent, 0.10f + 0.035f * i)), 2.0f * u);
        }
        break;
    case 6:
        for (auto& b : Blobs()) {
            float y = b.y - Tm(now) * 0.012f * b.sp;
            y = y - floorf(y / 1.2f) * 1.2f - 0.1f;   // rises and comes back from below
            float x = b.x + 0.02f * sinf(Tm(now) * 0.3f * b.sp + b.ph);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x * W, y * H), b.r * H, b.r * H), Brush(dc, Col(accent, b.a)));
        }
        break;
    default: break;
    }
}

bool AnimatedBackground(const Design& d) { return d.bg >= 4; }

// ---- The night look ----------------------------------------------------------------------------

bool NightNow(const Design& d) {
    if (!d.night) return false;
    SYSTEMTIME st;
    GetLocalTime(&st);
    int h = st.wHour;
    return d.nightFrom <= d.nightTo ? (h >= d.nightFrom && h < d.nightTo) : (h >= d.nightFrom || h < d.nightTo);
}
void DrawNight(ID2D1DeviceContext* dc, const Design& d, float W, float H) {
    D2D1_RECT_F all = D2D1::RectF(0, 0, W, H);
    if (d.night == 1) { dc->FillRectangle(all, Brush(dc, Rgba(0, 0, 0, 0.62f))); return; }
    // red or an own colour: white becomes that colour (dimmed), black stays black
    int c = d.night == 2 ? 0x8C0D0A : Mix(0, d.cNight, 0.6f);
    dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_MIN);
    dc->FillRectangle(all, Brush(dc, Col(c)));
    dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

// ---- The clock page ----------------------------------------------------------------------------

struct Look { D2D1_COLOR_F clock, date, accent; int clockRgb, accentRgb; };
Look LookOf(const Design& d, double now) {
    float sh = d.shift ? (float)fmod(now * 3.0, 360.0) : 0.0f;
    Look l;
    l.clockRgb = sh ? ShiftHue(d.cClock, sh) : d.cClock;
    l.accentRgb = sh ? ShiftHue(d.cAccent, sh) : d.cAccent;
    l.clock = Col(l.clockRgb);
    l.date = Col(sh ? ShiftHue(d.cDate, sh) : d.cDate);
    l.accent = Col(l.accentRgb);
    return l;
}

struct Rolls { Roll r[10]; };

std::wstring TimeText(const Design& d, const SYSTEMTIME& st, bool twoDigitHour) {
    wchar_t t[24];
    int h = Hour12(st.wHour, d.h24 != 0);
    if (d.secs) swprintf_s(t, twoDigitHour ? L"%02d:%02d:%02d" : L"%d:%02d:%02d", h, st.wMinute, st.wSecond);
    else swprintf_s(t, twoDigitHour ? L"%02d:%02d" : L"%d:%02d", h, st.wMinute);
    return t;
}

float ColonAlpha(const Design& d, const SYSTEMTIME& st) {
    if (!d.blink) return 1.0f;
    return 0.3f + 0.7f * (0.5f + 0.5f * cosf(6.2831853f * st.wMilliseconds / 1000.0f));
}

void Hand(ID2D1DeviceContext* dc, float cx, float cy, float ang, float from, float to, float wdt, D2D1_COLOR_F c) {
    float s = sinf(ang), co = cosf(ang);
    dc->DrawLine(D2D1::Point2F(cx + s * from, cy - co * from), D2D1::Point2F(cx + s * to, cy - co * to), Brush(dc, c), wdt, Round());
}

D2D1_RECT_F Analog(ID2D1DeviceContext* dc, const Design& d, const Look& lk, const Clock& ck, float cx, float cy, float R, int bgRgb) {
    const float TAU = 6.2831853f;
    float secF = d.smooth ? ck.secF : (float)ck.st.wSecond;
    float minF = ck.st.wMinute + secF / 60, hourF = ck.st.wHour % 12 + minF / 60;
    D2D1_COLOR_F faint = lk.date;
    faint.a *= 0.55f;
    if (d.face == 0 || d.face == 2) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R), Brush(dc, Col(lk.clockRgb, 0.07f)));
    if (d.face == 0) {
        for (int i = 0; i < 60; ++i) {
            bool five = i % 5 == 0;
            float a = i * TAU / 60, l = five ? R * 0.09f : R * 0.04f, s = sinf(a), c = cosf(a);
            dc->DrawLine(D2D1::Point2F(cx + s * (R * 0.95f - l), cy - c * (R * 0.95f - l)), D2D1::Point2F(cx + s * R * 0.95f, cy - c * R * 0.95f),
                         Brush(dc, five ? lk.clock : faint), five ? R * 0.018f : R * 0.007f);
        }
        IDWriteTextFormat* f = Fmt(d.font, d.weight, R * 0.15f);
        for (int i = 1; i <= 12; ++i) {
            float a = i * TAU / 12;
            TextAt(dc, std::to_wstring(i), f, cx + sinf(a) * R * 0.72f, cy - cosf(a) * R * 0.72f, lk.clock, R * 0.15f);
        }
    } else if (d.face == 1) {
        for (int i = 0; i < 12; ++i) {
            float a = i * TAU / 12, s = sinf(a), c = cosf(a);
            dc->DrawLine(D2D1::Point2F(cx + s * R * 0.9f, cy - c * R * 0.9f), D2D1::Point2F(cx + s * R, cy - c * R),
                         Brush(dc, i % 3 ? faint : lk.date), R * 0.014f, Round());
        }
    } else if (d.face == 2) {
        for (int i = 0; i < 60; ++i) {
            float a = i * TAU / 60;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + sinf(a) * R * 0.86f, cy - cosf(a) * R * 0.86f), R * 0.009f, R * 0.009f), Brush(dc, faint));
        }
        // the seconds as an arc on the rim
        float frac = secF / 60;
        if (frac > 0.002f) {
            ComPtr<ID2D1PathGeometry> geo;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(gfx.d2d->CreatePathGeometry(&geo)) && SUCCEEDED(geo->Open(&sink))) {
                float rr = R * 0.96f, a = frac * TAU;
                sink->BeginFigure(D2D1::Point2F(cx, cy - rr), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + sinf(a) * rr, cy - cosf(a) * rr), D2D1::SizeF(rr, rr), 0,
                                              D2D1_SWEEP_DIRECTION_CLOCKWISE, frac > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                dc->DrawGeometry(geo.Get(), Brush(dc, lk.accent), R * 0.035f, Round());
            }
        }
        IDWriteTextFormat* f = Fmt(d.font, std::max(d.weight, 700), R * 0.26f);
        const wchar_t* nums[4] = {L"12", L"3", L"6", L"9"};
        for (int i = 0; i < 4; ++i) {
            float a = i * TAU / 4;
            TextAt(dc, nums[i], f, cx + sinf(a) * R * 0.64f, cy - cosf(a) * R * 0.64f, lk.clock, R * 0.26f);
        }
    } else {
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R), Brush(dc, lk.clock), R * 0.008f);
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R * 0.93f, R * 0.93f), Brush(dc, faint), R * 0.005f);
        static const wchar_t* rom[12] = {L"XII", L"I", L"II", L"III", L"IV", L"V", L"VI", L"VII", L"VIII", L"IX", L"X", L"XI"};
        std::wstring serif = std::find(Fonts().begin(), Fonts().end(), L"Georgia") != Fonts().end() ? L"Georgia" : d.font;
        IDWriteTextFormat* f = Fmt(serif, 400, R * 0.13f);
        for (int i = 0; i < 12; ++i) {
            float a = i * TAU / 12;
            TextAt(dc, rom[i], f, cx + sinf(a) * R * 0.78f, cy - cosf(a) * R * 0.78f, lk.clock, R * 0.13f);
        }
    }
    float thick = d.face == 2 ? 1.4f : d.face == 1 ? 0.75f : 1.0f;
    Hand(dc, cx, cy, hourF / 12 * TAU, 0, R * 0.5f, R * 0.045f * thick, lk.clock);
    Hand(dc, cx, cy, minF / 60 * TAU, 0, R * 0.78f, R * 0.03f * thick, lk.clock);
    if (d.secs || d.face != 3) Hand(dc, cx, cy, secF / 60 * TAU, -R * 0.15f, R * 0.88f, R * 0.012f, lk.accent);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R * 0.035f, R * 0.035f), Brush(dc, lk.accent));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R * 0.014f, R * 0.014f), Brush(dc, Col(bgRgb)));
    return D2D1::RectF(cx - R, cy - R, cx + R, cy + R);
}

// One flip card: the top half shows the new digits, the flap folds down over the middle.
void FlipCard(ID2D1DeviceContext* dc, Face& f, const std::wstring& txt, Roll* roll, double now, bool animate, float em,
              const D2D1_RECT_F& card, D2D1_COLOR_F cardCol, D2D1_COLOR_F txtCol, int bgRgb) {
    Advance(roll, txt, now);
    float p = roll && animate ? (float)((now - roll->at) / 0.6) : 1.0f;
    float mid = (card.top + card.bottom) / 2, cx = (card.left + card.right) / 2, rad = (card.bottom - card.top) * 0.08f;
    auto half = [&](const std::wstring& t, bool top, float sy) {
        if (sy <= 0.001f) return;
        D2D1_MATRIX_3X2_F old;
        dc->GetTransform(&old);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(1, sy, D2D1::Point2F(cx, mid)) * old);
        D2D1_RECT_F clip = top ? D2D1::RectF(card.left, card.top, card.right, mid) : D2D1::RectF(card.left, mid, card.right, card.bottom);
        dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        dc->FillRoundedRectangle(D2D1::RoundedRect(card, rad, rad), Brush(dc, cardCol));
        Digits(dc, f, t, em, cx, mid, txtCol, 0, nullptr, now, false, 1);
        if (sy < 1) dc->FillRectangle(clip, Brush(dc, Rgba(0, 0, 0, (1 - sy) * 0.45f)));
        dc->PopAxisAlignedClip();
        dc->SetTransform(old);
    };
    const std::wstring& prev = roll ? roll->prev : txt;
    if (p >= 1 || prev == txt) { half(txt, true, 1); half(txt, false, 1); }
    else {
        half(txt, true, 1);
        half(prev, false, 1);
        if (p < 0.5f) half(prev, true, 1 - 2 * p);
        else half(txt, false, 2 * p - 1);
    }
    float hw = (card.bottom - card.top) * 0.012f;
    dc->FillRectangle(D2D1::RectF(card.left, mid - hw, card.right, mid + hw), Brush(dc, Col(bgRgb)));
}

int BgRgb(const Design& d) { return d.bg == 0 ? 0 : d.bg == 2 || d.bg == 3 ? 0x101010 : d.cBg; }

// The clock element in its style; returns its box.
D2D1_RECT_F DrawClock(ID2D1DeviceContext* dc, const Design& d, const Look& lk, const Clock& ck, float cx, float cy, float H,
                      float scale, Rolls* rolls, double now, bool animate) {
    float sc = scale * d.size / 100.0f;
    int fx = animate ? d.digit : 0;
    Face& f = FaceOf(d.font, d.weight);
    float colonA = ColonAlpha(d, ck.st);
    int style = d.clock;
    std::wstring words[3];
    if (style == 4 && !Phrase(ck.st, words)) style = 1;   // words in German and English only
    switch (style) {
    case 1: {   // stacked
        float em = H * 0.31f * sc, pitch = f.capPx(em) * 1.2f;
        wchar_t hh[8], mm[8], ss[8];
        swprintf_s(hh, L"%02d", Hour12(ck.st.wHour, d.h24 != 0));
        swprintf_s(mm, L"%02d", ck.st.wMinute);
        swprintf_s(ss, L"%02d", ck.st.wSecond);
        D2D1_RECT_F a = Digits(dc, f, hh, em, cx, cy - pitch / 2, lk.clock, fx, rolls ? &rolls->r[1] : nullptr, now, false, 1);
        D2D1_RECT_F b = Digits(dc, f, mm, em, cx, cy + pitch / 2, lk.accent, fx, rolls ? &rolls->r[2] : nullptr, now, false, 1);
        if (d.secs) Digits(dc, f, ss, em * 0.28f, b.right + DigitsWidth(f, ss, em * 0.28f) / 2 + em * 0.08f, b.bottom - f.capPx(em * 0.28f) / 2,
                           lk.date, fx, rolls ? &rolls->r[3] : nullptr, now, false, 1);
        return D2D1::RectF(std::min(a.left, b.left), a.top, std::max(a.right, b.right), b.bottom);
    }
    case 2: {   // flip cards
        float ch = H * 0.36f * sc, em = ch * 0.58f / (f.cap / f.upm);
        wchar_t hh[8], mm[8], ss[8];
        swprintf_s(hh, L"%02d", Hour12(ck.st.wHour, d.h24 != 0));
        swprintf_s(mm, L"%02d", ck.st.wMinute);
        swprintf_s(ss, L"%02d", ck.st.wSecond);
        float cw = DigitsWidth(f, hh, em) + ch * 0.22f, gap = ch * 0.08f;
        float sw = d.secs ? cw * 0.5f : 0, total = cw * 2 + gap + (d.secs ? gap + sw : 0);
        int bgRgb = BgRgb(d);
        D2D1_COLOR_F card = d.bg == 2 || d.bg == 3 ? Rgba(0.08f, 0.08f, 0.09f, 0.88f) : Col(Mix(bgRgb, lk.clockRgb, 0.11f));
        float x = cx - total / 2;
        FlipCard(dc, f, hh, rolls ? &rolls->r[4] : nullptr, now, fx != 0, em, D2D1::RectF(x, cy - ch / 2, x + cw, cy + ch / 2), card, lk.clock, bgRgb);
        x += cw + gap;
        FlipCard(dc, f, mm, rolls ? &rolls->r[5] : nullptr, now, fx != 0, em, D2D1::RectF(x, cy - ch / 2, x + cw, cy + ch / 2), card, lk.clock, bgRgb);
        if (d.secs) {
            x += cw + gap;
            float sh = ch * 0.5f;
            FlipCard(dc, f, ss, rolls ? &rolls->r[6] : nullptr, now, fx != 0, em * 0.5f, D2D1::RectF(x, cy + ch / 2 - sh, x + sw, cy + ch / 2), card, lk.accent, bgRgb);
        }
        return D2D1::RectF(cx - total / 2, cy - ch / 2, cx + total / 2, cy + ch / 2);
    }
    case 3:
        return Analog(dc, d, lk, ck, cx, cy, H * 0.33f * sc, BgRgb(d));
    case 4: {   // words
        float em = H * 0.085f * sc;
        std::wstring key = words[0] + L"\n" + words[1] + L"\n" + words[2];
        Roll* r = rolls ? &rolls->r[7] : nullptr;
        Advance(r, key, now);
        float p = r && fx ? (float)((now - r->at) / 0.9) : 1.0f, e = Ease(p);
        auto block = [&](const std::wstring& k, float alpha, float dy) {
            std::wstring l[3];
            size_t a = k.find(L'\n'), b = k.find(L'\n', a + 1);
            l[0] = k.substr(0, a); l[1] = k.substr(a + 1, b - a - 1); l[2] = k.substr(b + 1);
            float sizes[3] = {em * 0.55f, em, em * 1.2f};
            int wts[3] = {std::clamp(d.weight, 300, 600), d.weight, std::min(900, d.weight + 300)};
            D2D1_COLOR_F cols[3] = {lk.date, lk.clock, lk.accent};
            float hsum = 0;
            for (int i = 0; i < 3; ++i) if (!l[i].empty()) hsum += sizes[i] * 1.18f;
            float y = cy - hsum / 2 + dy;
            D2D1_RECT_F box = D2D1::RectF(cx, cy, cx, cy);
            for (int i = 0; i < 3; ++i) {
                if (l[i].empty()) continue;
                D2D1_COLOR_F c = cols[i];
                c.a *= alpha;
                D2D1_RECT_F bx = TextAt(dc, l[i], Fmt(d.font, wts[i], sizes[i]), cx, y + sizes[i] * 0.59f, c, sizes[i]);
                box.left = std::min(box.left, bx.left); box.right = std::max(box.right, bx.right);
                y += sizes[i] * 1.18f;
            }
            box.top = cy - hsum / 2; box.bottom = cy + hsum / 2;
            return box;
        };
        if (p < 1 && r && r->prev != key) block(r->prev, 1 - e, -e * em * 0.4f);
        return block(key, p < 1 ? e : 1.0f, p < 1 ? (1 - e) * em * 0.4f : 0);
    }
    case 5: {   // dot matrix
        float pitch = H * 0.03f * sc * (d.secs ? 0.75f : 1.0f);
        return DotDigits(dc, TimeText(d, ck.st, true), pitch, cx, cy, lk.clock, fx != 0, rolls ? &rolls->r[8] : nullptr, now, colonA);
    }
    default: {  // digital and outline
        float em = H * 0.36f * sc * (d.secs ? 0.72f : 1.0f);
        return Digits(dc, f, TimeText(d, ck.st, false), em, cx, cy, lk.clock, fx, rolls ? &rolls->r[0] : nullptr, now, style == 6, colonA);
    }
    }
}

// What the small elements say now (empty: nothing to show).
std::wstring WeatherLine(int& code) {
    const wk::Weather& w = wk::WeatherNow();
    if (!w.ok) return L"";
    code = w.code;
    wchar_t t[32];
    swprintf_s(t, L"%ld°", lround(w.temp));
    return std::wstring(t) + L"  " + wk::WeatherText(w.code);
}
std::wstring BatteryLine(float& level, bool& charging) {
    SYSTEM_POWER_STATUS ps{};
    if (!GetSystemPowerStatus(&ps) || ps.BatteryFlag == 128 || ps.BatteryLifePercent > 100) return L"";
    level = ps.BatteryLifePercent / 100.0f;
    charging = ps.ACLineStatus == 1;
    return std::to_wstring(ps.BatteryLifePercent) + L" %";
}

void DrawClockPage(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now, Rolls* rolls, bool editor,
                   D2D1_RECT_F* boxes, bool animate) {
    Look lk = LookOf(d, now);
    DrawBackground(dc, d, W, H, now, lk.accentRgb);
    Clock ck = NowClock();
    // burn-in protection and breathing move and scale the content, never the background
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    float ox = 0, oy = 0, br = 1;
    if (d.burn && animate) { ox = sinf(Tm(now) / 53) * H * 0.008f; oy = cosf(Tm(now) / 71) * H * 0.008f; }
    if (d.breathe && animate) br = 1 + 0.012f * sinf(Tm(now) * 6.2831853f / 6);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(br, br, D2D1::Point2F(W / 2, H / 2)) * D2D1::Matrix3x2F::Translation(ox, oy) * old);
    for (int i = 0; i < kElems; ++i) {
        D2D1_RECT_F box = D2D1::RectF(0, 0, 0, 0);
        if (d.eon[i]) {
            float cx = d.ex[i] / 1000.0f * W, cy = d.ey[i] / 1000.0f * H, s = d.es[i] / 100.0f;
            if (i == 0) box = DrawClock(dc, d, lk, ck, cx, cy, H, s, rolls, now, animate);
            else if (i == 1) {
                float em = H * 0.042f * s;
                box = TextAt(dc, DateText(ck.st, d.dateFmt), Fmt(d.font, std::clamp(d.weight, 400, 700), em), cx, cy, lk.date, em);
            } else {
                float em = H * 0.036f * s;
                std::wstring txt;
                int code = 0;
                float level = 0;
                bool charging = false, icon = false;
                if (i == 2) { txt = WeatherLine(code); icon = !txt.empty(); if (!icon && editor) txt = T(L"Wetter: Ort im Wetter-Widget eintragen", L"Weather: enter a place in the weather widget"); }
                if (i == 3) { txt = BatteryLine(level, charging); icon = !txt.empty(); if (!icon && editor) txt = T(L"Kein Akku", L"No battery"); }
                if (i == 4) {
                    media::Info mi = media::Get();
                    if (mi.has) txt = L"\u266A  " + mi.title + (mi.artist.empty() ? L"" : L"  \u00B7  " + mi.artist);
                    else if (editor) txt = T(L"Keine Wiedergabe", L"Not Playing");
                }
                if (!txt.empty()) {
                    IDWriteTextFormat* tf = Fmt(d.font, std::clamp(d.weight, 400, 600), em, 0);
                    D2D1_SIZE_F m = MeasureText(txt, tf);
                    float iw = icon ? em * 1.5f : 0, tx = cx - (m.width + iw) / 2 + iw;
                    if (icon && i == 2) {
                        wk::Pal p{Rgba(0, 0, 0, 0), lk.date, lk.date, lk.accent, lk.date, false};
                        wk::DrawWeatherGlyph(dc, tx - iw / 2 - em * 0.1f, cy, em * 1.1f, code, p);
                    }
                    if (icon && i == 3) glyph::Battery(dc, tx - iw / 2 - em * 0.1f, cy, em * 1.2f, lk.date, level, charging);
                    DrawText(dc, txt, tf, D2D1::RectF(tx, cy - em, tx + m.width + em, cy + em), lk.date);
                    box = D2D1::RectF(tx - iw, cy - m.height / 2, tx + m.width, cy + m.height / 2);
                }
            }
        }
        if (boxes) boxes[i] = box;   // page coordinates; the burn-in shift is a few pixels and left out
    }
    dc->SetTransform(old);
}

// ---- Widgets, music, world clock, calendar -----------------------------------------------------

bool WideOf(int type) {
    for (auto& c : wk::Catalog()) if (c.type == type) return c.wide;
    return false;
}
std::wstring WidgetName(int type) {
    for (auto& c : wk::Catalog()) if (c.type == type) return T(c.de, c.en);
    return L"?";
}

void DrawWidgetsPage(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now) {
    DrawBackground(dc, d, W, H, now, LookOf(d, now).accentRgb);
    bool wasDark = g.dark;
    if (d.wDark) g.dark = true;
    int n = std::clamp(d.wCount, 1, 3);
    float gap = W * 0.035f;
    if (d.wLayout == 2 || n == 1) {
        // one big card; with more widgets it turns to the next every eight seconds
        int idx = (int)(now / 8.0) % n, nxt = (idx + 1) % n;
        float ph = (float)fmod(now, 8.0), p = n > 1 && ph > 7.4f ? Ease((ph - 7.4f) / 0.6f) : 0.0f;
        D2D1_RECT_F box = D2D1::RectF(W * 0.2f, H * 0.14f, W * 0.8f, H * 0.86f);
        dc->PushAxisAlignedClip(D2D1::RectF(0, H * 0.06f, W, H * 0.94f), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        auto at = [&](int k, float dy) {
            D2D1_RECT_F b = box;
            b.top += dy; b.bottom += dy;
            DrawWidgetInto(dc, d.wt[k], WideOf(d.wt[k]), b);
        };
        at(idx, -p * H * 0.85f);
        if (p > 0) at(nxt, (1 - p) * H * 0.85f);
        dc->PopAxisAlignedClip();
        if (n > 1)
            for (int i = 0; i < n; ++i)
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(W * 0.86f, H / 2 + (i - (n - 1) / 2.0f) * H * 0.03f), H * 0.006f, H * 0.006f),
                                Brush(dc, Rgba(1, 1, 1, i == idx ? 0.85f : 0.3f)));
    } else if (d.wLayout == 1 && n == 3) {
        float bw = (W - 3 * gap) * 0.58f, sw = W - 3 * gap - bw, top = H * 0.13f, bot = H * 0.87f, mid = (top + bot) / 2;
        DrawWidgetInto(dc, d.wt[0], WideOf(d.wt[0]), D2D1::RectF(gap, top, gap + bw, bot));
        DrawWidgetInto(dc, d.wt[1], WideOf(d.wt[1]), D2D1::RectF(2 * gap + bw, top, 2 * gap + bw + sw, mid - gap / 4));
        DrawWidgetInto(dc, d.wt[2], WideOf(d.wt[2]), D2D1::RectF(2 * gap + bw, mid + gap / 4, 2 * gap + bw + sw, bot));
    } else {
        float cw = (W - (n + 1) * gap) / n, ch = H * 0.62f, top = (H - ch) / 2;
        for (int i = 0; i < n; ++i)
            DrawWidgetInto(dc, d.wt[i], WideOf(d.wt[i]), D2D1::RectF(gap + i * (cw + gap), top, gap + i * (cw + gap) + cw, top + ch));
    }
    g.dark = wasDark;
}

void DrawMusicPage(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now, D2D1_RECT_F btn[3]) {
    Look lk = LookOf(d, now);
    DrawBackground(dc, d, W, H, now, lk.accentRgb);
    media::Info mi = media::Get();
    float art = H * 0.42f, ax = W * 0.12f, ay = (H - art) / 2;
    D2D1_RECT_F ar = D2D1::RectF(ax, ay, ax + art, ay + art);
    FillSquircle(dc, ar, art * 0.08f, Col(lk.accentRgb, 0.16f));
    // equaliser bars while playing
    int bars = 7;
    for (int i = 0; i < bars; ++i) {
        float t = mi.playing ? 0.25f + 0.75f * fabsf(sinf(Tm(now) * (2.2f + i * 0.37f) + i * 1.3f)) : 0.12f;
        float bw = art * 0.07f, gap = art * 0.045f, x = ax + art / 2 - (bars * bw + (bars - 1) * gap) / 2 + i * (bw + gap);
        float bh = art * 0.55f * t, by = ay + art * 0.78f;
        dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, by - bh, x + bw, by), bw / 2, bw / 2), Brush(dc, lk.accent));
    }
    float tx = ax + art + W * 0.06f, tw = W - tx - W * 0.08f;
    std::wstring title = mi.has ? mi.title : std::wstring(T(L"Keine Wiedergabe", L"Not Playing"));
    DrawText(dc, title, Fmt(d.font, std::max(d.weight, 600), H * 0.07f, 0), D2D1::RectF(tx, ay, tx + tw, ay + H * 0.11f), lk.clock, true);
    if (mi.has) DrawText(dc, mi.artist, Fmt(d.font, std::clamp(d.weight, 400, 600), H * 0.045f, 0), D2D1::RectF(tx, ay + H * 0.11f, tx + tw, ay + H * 0.18f), lk.date, true);
    if (mi.has && !mi.app.empty()) DrawText(dc, mi.app, Fmt(d.font, 400, H * 0.028f, 0), D2D1::RectF(tx, ay + H * 0.18f, tx + tw, ay + H * 0.23f), Col(Mix(0, d.cDate, 0.7f)), true);
    float by = ay + art - H * 0.06f, s = H * 0.05f;
    D2D1_COLOR_F bc = mi.has ? lk.clock : lk.date;
    for (int i = 0; i < 3; ++i) {
        float cx = tx + s + i * s * 2.6f;
        if (i == 0) glyph::Next(dc, cx, by, s, bc, true);
        else if (i == 1) { if (mi.playing) glyph::Pause(dc, cx, by, s * 1.15f, bc); else glyph::Play(dc, cx, by, s * 1.15f, bc); }
        else glyph::Next(dc, cx, by, s, bc, false);
        if (btn) btn[i] = D2D1::RectF(cx - s, by - s, cx + s, by + s);
    }
}

void DrawWorldPage(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now) {
    Look lk = LookOf(d, now);
    DrawBackground(dc, d, W, H, now, lk.accentRgb);
    std::vector<int> cities = wk::WorldClockCities(d.cities);
    int n = (int)cities.size();
    if (!n) return;
    SYSTEMTIME local;
    GetLocalTime(&local);
    float cw = W / (n + 0.5f), R = std::min(cw * 0.36f, H * 0.2f), cy = H * 0.44f;
    Design dd = d;
    dd.face = 1;
    dd.secs = 0;
    for (int i = 0; i < n; ++i) {
        float cx = W / 2 + (i - (n - 1) / 2.0f) * cw;
        Clock ck;
        if (!wk::WorldClockTime(cities[i], ck.st)) ck.st = local;
        ck.secF = ck.st.wSecond + local.wMilliseconds / 1000.0f;
        // day: a light dial with dark hands; night: a dark dial with light hands (on light backgrounds the clock colour)
        bool day = ck.st.wHour >= 7 && ck.st.wHour < 19;
        float hb, sb, vb;
        ToHsv(BgRgb(d), hb, sb, vb);
        bool lightBg = vb > 0.6f && sb < 0.5f;
        int disc = day ? 0xF2F2F7 : lightBg ? lk.clockRgb : Mix(0, lk.clockRgb, 0.14f);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), R, R), Brush(dc, Col(disc)));
        Look l2 = lk;
        if (day) { l2.clock = Col(0x1C1C1E); l2.clockRgb = 0x1C1C1E; l2.date = Col(0x48484A); }
        else if (lightBg) { l2.clock = Col(0xFFFFFF); l2.clockRgb = 0xFFFFFF; l2.date = Col(0xD1D1D6); }
        Analog(dc, dd, l2, ck, cx, cy, R * 0.86f, disc);
        TextAt(dc, wk::WorldClockCityName(cities[i]), Fmt(d.font, std::clamp(d.weight + 200, 500, 800), H * 0.04f), cx, cy + R + H * 0.06f, lk.clock, H * 0.04f);
        int dayDiff = 0;
        if (ck.st.wDay != local.wDay) dayDiff = (ck.st.wYear * 400 + ck.st.wMonth * 32 + ck.st.wDay) > (local.wYear * 400 + local.wMonth * 32 + local.wDay) ? 24 : -24;
        int diff = dayDiff + ck.st.wHour - local.wHour;
        wchar_t t[48];
        swprintf_s(t, L"%d:%02d  \u00B7  %s%d h", Hour12(ck.st.wHour, d.h24 != 0), ck.st.wMinute, diff >= 0 ? L"+" : L"", diff);
        TextAt(dc, t, Fmt(d.font, 400, H * 0.03f), cx, cy + R + H * 0.11f, lk.date, H * 0.03f);
    }
}

SYSTEMTIME AddDays(const SYSTEMTIME& st, int days) {
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart += (LONGLONG)days * 864000000000LL;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    SYSTEMTIME out{};
    FileTimeToSystemTime(&ft, &out);
    return out;
}

void DrawCalendarPage(ID2D1DeviceContext* dc, const Design& d, float W, float H, double now) {
    Look lk = LookOf(d, now);
    DrawBackground(dc, d, W, H, now, lk.accentRgb);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t wd[64] = {}, my[64] = {};
    GetDateFormatEx(LocaleName(), 0, &st, L"dddd", wd, 64, nullptr);
    GetDateFormatEx(LocaleName(), 0, &st, L"MMMM yyyy", my, 64, nullptr);
    float lx = W * 0.27f;
    TextAt(dc, wd, Fmt(d.font, std::max(d.weight, 600), H * 0.06f), lx, H * 0.27f, lk.accent, H * 0.06f);
    Face& f = FaceOf(d.font, std::max(d.weight, 500));
    Digits(dc, f, std::to_wstring(st.wDay), H * 0.42f, lx, H * 0.53f, lk.clock, 0, nullptr, now, d.clock == 6, 1);
    TextAt(dc, my, Fmt(d.font, std::clamp(d.weight, 400, 600), H * 0.04f), lx, H * 0.78f, lk.date, H * 0.04f);
    // the month, Monday first
    float gx = W * 0.52f, gw = W * 0.4f, cell = gw / 7, gy = H * 0.22f;
    SYSTEMTIME first = st;
    first.wDay = 1;
    first = AddDays(first, 0);   // fills in the weekday
    int lead = (first.wDayOfWeek + 6) % 7;
    int days = 28;
    while (days < 31 && AddDays(first, days).wMonth == st.wMonth) ++days;
    IDWriteTextFormat* hf = Fmt(d.font, 600, cell * 0.28f);
    for (int i = 0; i < 7; ++i) {
        SYSTEMTIME x = AddDays(first, i - lead);
        wchar_t dn[16] = {};
        GetDateFormatEx(LocaleName(), 0, &x, L"ddd", dn, 16, nullptr);
        TextAt(dc, dn, hf, gx + cell * (i + 0.5f), gy, lk.date, cell * 0.28f);
    }
    IDWriteTextFormat* nf = Fmt(d.font, std::clamp(d.weight, 400, 700), cell * 0.36f);
    int bg = BgRgb(d);
    for (int dday = 1; dday <= days; ++dday) {
        int pos = lead + dday - 1, row = pos / 7, col = pos % 7;
        float cx = gx + cell * (col + 0.5f), cy = gy + cell * 0.85f + row * cell * 0.92f;
        bool today = dday == st.wDay;
        if (today) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), cell * 0.34f, cell * 0.34f), Brush(dc, lk.accent));
        TextAt(dc, std::to_wstring(dday), nf, cx, cy, today ? Col(bg) : (col >= 5 ? lk.date : lk.clock), cell * 0.36f);
    }
}

std::wstring PageName(int p) {
    switch (p) {
    case 0: return T(L"Uhr", L"Clock");
    case 1: return T(L"Widgets", L"Widgets");
    case 2: return T(L"Fotos", L"Photos");
    case 3: return T(L"Musik", L"Music");
    case 4: return T(L"Weltuhr", L"World Clock");
    default: return T(L"Kalender", L"Calendar");
    }
}

// ---- The StandBy layer -------------------------------------------------------------------------

class StandBy : public Layer {
public:
    bool open = false, editing = false, editFromSettings = false, testMode = false;
    Spring appear;
    Design d;
    int page = 0;            // page id
    int fromPage = -1;       // page transition
    double pageAt = -100;
    int pageDir = 1;
    POINT startPt{};
    HWND before = nullptr;
    double shownAt = 0;
    Rolls rolls;
    D2D1_RECT_F elemBox[kElems]{};
    D2D1_RECT_F musicBtn[3]{};

    // photos
    std::vector<std::wstring> photos;
    std::wstring photosFrom = L"\x01";
    size_t photoIdx = 0;
    ComPtr<ID2D1Bitmap> photoCur, photoPrev;
    double curAt = -100, prevAt = -100, transAt = -100, nextAt = 0;
    int curKb = 0, prevKb = 0;
    std::shared_ptr<Picture> pending;
    std::atomic<bool> loading{false};

    void init() {
        create(L"QuasarOS StandBy", true);
        appear.stiffness = 260; appear.damping = 30;
        shell.add(this);
    }

    std::vector<int> visiblePages() const {
        std::vector<int> v;
        for (wchar_t c : d.order) {
            int p = c - L'0';
            if (p >= 0 && p < kPages && (d.pages & (1 << p))) v.push_back(p);
        }
        if (v.empty()) v.push_back(0);
        return v;
    }

    void showNow(int pg, bool test, bool edit) {
        d = Decode(SettingS(L"standbyDesign", L""));
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        auto vis = visiblePages();
        int want = pg >= 0 ? pg : SettingI(L"standbyPage", 0);
        page = std::find(vis.begin(), vis.end(), want) != vis.end() ? want : vis[0];
        if (pg >= 0) page = std::clamp(pg, 0, kPages - 1);
        fromPage = -1;
        open = true;
        testMode = test;
        editing = edit;
        shownAt = NowSeconds();
        GetCursorPos(&startPt);
        before = GetForegroundWindow();
        appear.snap(test ? 1.0f : 0.0f);
        appear.target = 1;
        show(true, true);
        media::SetPolling(true);
        if (!test) {
            apps::ForceForeground(hwnd);
            SetTimer(hwnd, 1, 100, nullptr);    // the mouse moved: end
            SetTimer(hwnd, 2, 1000, nullptr);   // the clock, photos
        }
        if (page == 2) nextPhoto();
        Log(L"standby: shown (page %d%s)", page, edit ? L", editor" : L"");
    }
    void hide() {
        if (!open) return;
        if (editing) saveDesign();
        open = false;
        editing = false;
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        media::SetPolling(false);
        appear.target = 0;
        SetSettingI(L"standbyPage", page);
        if (before && IsWindow(before) && !g.headless) apps::ForceForeground(before);
        invalidate();
    }
    void saveDesign() { SetSettingS(L"standbyDesign", Encode(d)); }

    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) { show(false); photoCur.Reset(); photoPrev.Reset(); }
    }
    bool needsFrames() const {
        double now = NowSeconds();
        if (editing || now - pageAt < 0.7) return true;
        if (AnimatedBackground(d) || d.shift) return true;
        if (page == 0) {
            if (d.breathe || (d.clock == 3 && d.smooth) || d.blink) return true;
            for (auto& r : rolls.r) if (Animating(r, d.digit == 0 ? 3 : d.digit, now)) return true;
        }
        if (page == 1 && (d.wLayout == 2 || d.wCount == 1) && d.wCount > 1) return true;
        if (page == 2 && (d.photoFx == 1 || now - transAt < 1.5 || Animating(rolls.r[9], d.digit, now))) return true;
        if (page == 3 && media::Get().playing) return true;
        if (page == 4) return d.smooth != 0;
        return false;
    }
    bool animating() const override { return !appear.settled() || (open && needsFrames()); }
    bool usesGlass() const override { return false; }

    // ---- photos ----
    void scanPhotos() {
        if (photosFrom == d.photoDir) return;
        photosFrom = d.photoDir;
        photos.clear();
        photoIdx = 0;
        std::vector<std::wstring> dirs;
        if (!d.photoDir.empty()) dirs.push_back(d.photoDir);
        else {
            PWSTR p = nullptr;
            std::wstring dir;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &p))) dir = p;
            CoTaskMemFree(p);
            dirs = {dir, dir + L"\\Camera Roll", dir + L"\\Eigene Aufnahmen", dir + L"\\Saved Pictures", dir + L"\\Screenshots"};
        }
        for (const std::wstring& dd : dirs)
            for (const wchar_t* pat : {L"*.jpg", L"*.jpeg", L"*.png", L"*.webp", L"*.bmp"}) {
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW((dd + L"\\" + pat).c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) photos.push_back(dd + L"\\" + fd.cFileName); } while (FindNextFileW(h, &fd) && photos.size() < 2000);
                FindClose(h);
            }
        if (d.shuffle) std::shuffle(photos.begin(), photos.end(), std::mt19937((unsigned)GetTickCount()));
    }
    void nextPhoto() {
        scanPhotos();
        if (photos.empty() || loading.exchange(true)) return;
        std::wstring path = photos[photoIdx++ % photos.size()];
        int W = w, H = h;
        float over = d.photoFx == 1 ? 1.12f : 1.0f;
        auto job = [this, path, W, H, over] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            auto ph = LoadPicture(path, W, H, over);
            CoUninitialize();
            auto done = [this, ph] {
                loading = false;
                if (ph->w > 0) pending = ph;
                nextAt = NowSeconds() + d.photoSec;
                invalidate();
            };
            if (g.headless) done(); else PostToMain(done);
        };
        if (g.headless) job(); else std::thread(job).detach();
    }
    void takePending(ID2D1DeviceContext* dc) {
        if (!pending) return;
        ComPtr<ID2D1Bitmap> b = ToBitmap(dc, *pending);
        pending.reset();
        if (!b) return;
        photoPrev = photoCur; prevAt = curAt; prevKb = curKb;
        photoCur = b; curAt = NowSeconds(); curKb = (curKb + 1) % 4;
        transAt = photoPrev ? curAt : -100;
    }
    void drawPhoto(ID2D1DeviceContext* dc, ID2D1Bitmap* b, double at, int kb, float alpha, float dx, float W, float H, double now) {
        if (!b || alpha <= 0.003f) return;
        D2D1_SIZE_F bs = b->GetSize();
        float s = std::max(W / bs.width, H / bs.height), px = 0, py = 0;   // covers the screen
        if (d.photoFx == 1) {
            // Ken Burns: slowly closer and sideways; the picture was loaded 12 % larger for this
            float t = std::clamp((float)((now - at) / (d.photoSec + 2.0)), 0.0f, 1.0f);
            s *= 1.0f + 0.12f * t;
            px = (kb & 1 ? 1 : -1) * t * W * 0.025f;
            py = (kb & 2 ? 1 : -1) * t * H * 0.02f;
        }
        float sw = bs.width * s, sh = bs.height * s;
        float x = (W - sw) / 2 + px + dx, y = (H - sh) / 2 + py;
        dc->DrawBitmap(b, D2D1::RectF(x, y, x + sw, y + sh), alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    void drawPhotosPage(ID2D1DeviceContext* dc, float W, float H, double now) {
        dc->FillRectangle(D2D1::RectF(0, 0, W, H), Brush(dc, Col(0)));
        takePending(dc);
        if (!photoCur) {
            scanPhotos();
            TextAt(dc, photos.empty() ? T(L"Keine Bilder im gewählten Ordner", L"No pictures in the chosen folder") : T(L"Wird geladen …", L"Loading…"),
                   Font(H * 0.024f, Weight::Semibold, true), W / 2, H / 2, Rgba(1, 1, 1, 0.6f), H * 0.03f);
            return;
        }
        float tp = transAt > 0 ? (float)((now - transAt) / (d.photoFx == 2 ? 0.8 : 1.3)) : 1.0f, e = Ease(tp);
        if (tp < 1 && photoPrev) {
            if (d.photoFx == 2) {
                drawPhoto(dc, photoPrev.Get(), prevAt, prevKb, 1, -e * W, W, H, now);
                drawPhoto(dc, photoCur.Get(), curAt, curKb, 1, (1 - e) * W, W, H, now);
            } else {
                drawPhoto(dc, photoPrev.Get(), prevAt, prevKb, 1, 0, W, H, now);
                drawPhoto(dc, photoCur.Get(), curAt, curKb, e, 0, W, H, now);
            }
        } else {
            drawPhoto(dc, photoCur.Get(), curAt, curKb, 1, 0, W, H, now);
        }
        if (d.photoClock) {
            Face& f = FaceOf(d.font, std::max(d.weight, 500));
            Clock ck = NowClock();
            Design t = d;
            t.secs = 0;
            std::wstring txt = TimeText(t, ck.st, false);
            float em = H * 0.16f, tw = DigitsWidth(f, txt, em);
            float cx = d.photoClock == 1 ? H * 0.06f + tw / 2 : d.photoClock == 2 ? W - H * 0.06f - tw / 2 : W / 2;
            float cy = d.photoClock == 3 ? H / 2 : H - H * 0.13f;
            Digits(dc, f, txt, em, cx, cy + H * 0.003f, Rgba(0, 0, 0, 0.35f), 0, nullptr, now, false, 1);
            Digits(dc, f, txt, em, cx, cy, Rgba(1, 1, 1, 0.96f), d.digit, &rolls.r[9], now, false, ColonAlpha(d, ck.st));
        }
    }

    void drawPage(ID2D1DeviceContext* dc, int pg, float W, float H, double now) {
        switch (pg) {
        case 0: DrawClockPage(dc, d, W, H, now, &rolls, editing, elemBox, true); break;
        case 1: DrawWidgetsPage(dc, d, W, H, now); break;
        case 2: drawPhotosPage(dc, W, H, now); break;
        case 3: DrawMusicPage(dc, d, W, H, now, musicBtn); break;
        case 4: DrawWorldPage(dc, d, W, H, now); break;
        default: DrawCalendarPage(dc, d, W, H, now); break;
        }
    }

    // The current page with its transition, the page dots and the night look.
    void drawStage(ID2D1DeviceContext* dc, float W, float H, double now, bool nightLook) {
        float p = (float)((now - pageAt) / 0.6), e = Ease(p);
        if (fromPage >= 0 && p < 1) {
            D2D1_MATRIX_3X2_F old;
            dc->GetTransform(&old);
            if (d.pageFx == 0) {
                dc->SetTransform(D2D1::Matrix3x2F::Translation(-pageDir * e * W, 0) * old);
                drawPage(dc, fromPage, W, H, now);
                dc->SetTransform(D2D1::Matrix3x2F::Translation(pageDir * (1 - e) * W, 0) * old);
                drawPage(dc, page, W, H, now);
            } else {
                if (d.pageFx == 2) dc->SetTransform(D2D1::Matrix3x2F::Scale(1 + 0.12f * e, 1 + 0.12f * e, D2D1::Point2F(W / 2, H / 2)) * old);
                drawPage(dc, fromPage, W, H, now);
                if (d.pageFx == 2) dc->SetTransform(D2D1::Matrix3x2F::Scale(0.9f + 0.1f * e, 0.9f + 0.1f * e, D2D1::Point2F(W / 2, H / 2)) * old);
                else dc->SetTransform(old);
                dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), e), nullptr);
                drawPage(dc, page, W, H, now);
                dc->PopLayer();
            }
            dc->SetTransform(old);
        } else {
            fromPage = -1;
            drawPage(dc, page, W, H, now);
        }
        auto vis = visiblePages();
        if (vis.size() > 1) {
            size_t at = std::find(vis.begin(), vis.end(), page) - vis.begin();
            for (size_t i = 0; i < vis.size(); ++i)
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(W / 2 + (i - (vis.size() - 1) / 2.0f) * H * 0.016f, H - H * 0.025f), H * 0.0037f, H * 0.0037f),
                                Brush(dc, Rgba(1, 1, 1, i == at ? 0.85f : 0.3f)));
        }
        if (nightLook) DrawNight(dc, d, W, H);
    }

    void turn(int dir) {
        auto vis = visiblePages();
        size_t at = std::find(vis.begin(), vis.end(), page) - vis.begin();
        if (at >= vis.size()) at = 0;
        int next = vis[(at + dir + vis.size()) % vis.size()];
        if (next == page) return;
        fromPage = page;
        page = next;
        pageDir = dir;
        pageAt = NowSeconds();
        if (page == 2 && !photoCur) nextPhoto();
        invalidate();
    }
    void jumpTo(int p) {
        if (page == p) return;
        fromPage = -1;
        page = p;
        if (p == 2 && !photoCur) nextPhoto();
    }

    // ================================ The editor ================================
    int tab = 0, colorTarget = 0;
    bool nightPreview = false;
    struct Ctrl { D2D1_RECT_F r; std::function<void(float, float)> act; bool drag = false; std::function<void()> menu; };
    std::vector<Ctrl> ctrls;
    int dragCtrl = -1;
    Ctrl dragCopy;
    int dragElem = -1;
    float dragDX = 0, dragDY = 0;
    float guideX = -1, guideY = -1;
    D2D1_RECT_F pv{};        // the preview on screen
    float pk = 1;            // its scale
    ID2D1DeviceContext* edc = nullptr;
    PopupMenu* menu = nullptr;

    float panelH() const { return S(318); }
    void layoutPreview() {
        float top = S(56), bottom = (float)h - panelH() - S(18);
        pk = std::min((bottom - top) / h, 0.92f);
        float pw = w * pk, ph = h * pk;
        pv = D2D1::RectF((w - pw) / 2, top, (w + pw) / 2, top + ph);
    }
    bool toPage(float mx, float my, float& px, float& py) const {
        if (!PtIn(pv, mx, my)) return false;
        px = (mx - pv.left) / pk;
        py = (my - pv.top) / pk;
        return true;
    }

    // -- controls --
    D2D1_COLOR_F txt() const { return Rgba(1, 1, 1, 0.92f); }
    D2D1_COLOR_F sub() const { return Rgba(1, 1, 1, 0.5f); }
    struct Col2 { float x, w, y; };
    D2D1_RECT_F row(Col2& c, const std::wstring& label, float hgt = 0) {
        if (hgt <= 0) hgt = S(42);
        DrawText(edc, label, Font(S(12.5f)), D2D1::RectF(c.x, c.y, c.x + S(150), c.y + hgt), sub(), true);
        D2D1_RECT_F r = D2D1::RectF(c.x + S(150), c.y + (hgt - S(30)) / 2, c.x + c.w, c.y + (hgt + S(30)) / 2);
        c.y += hgt + S(4);
        return r;
    }
    void seg(const D2D1_RECT_F& r, const std::vector<std::wstring>& opts, int sel, std::function<void(int)> set, bool enabled = true) {
        float a = enabled ? 1.0f : 0.35f;
        edc->FillRoundedRectangle(D2D1::RoundedRect(r, S(8), S(8)), Brush(edc, Rgba(1, 1, 1, 0.07f * a)));
        int n = (int)opts.size();
        float cw = (r.right - r.left) / n;
        for (int i = 0; i < n; ++i) {
            D2D1_RECT_F c = D2D1::RectF(r.left + i * cw, r.top, r.left + (i + 1) * cw, r.bottom);
            if (i == sel) edc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.left + S(2), c.top + S(2), c.right - S(2), c.bottom - S(2)), S(6), S(6)),
                                                    Brush(edc, Rgba(1, 1, 1, 0.2f * a)));
            DrawText(edc, opts[i], Font(S(12), i == sel ? Weight::Semibold : Weight::Regular, true), c, Rgba(1, 1, 1, (i == sel ? 0.95f : 0.7f) * a), true);
        }
        if (enabled) ctrls.push_back({r, [set, n](float fx, float) { set(std::clamp((int)(fx * n), 0, n - 1)); }});
    }
    void toggle(const D2D1_RECT_F& r0, bool on, std::function<void(bool)> set) {
        D2D1_RECT_F r = D2D1::RectF(r0.left, r0.top + S(3), r0.left + S(46), r0.bottom - S(3));
        float hh = r.bottom - r.top;
        edc->FillRoundedRectangle(D2D1::RoundedRect(r, hh / 2, hh / 2), Brush(edc, on ? Col(0x34C759) : Rgba(1, 1, 1, 0.16f)));
        float kx = on ? r.right - hh / 2 : r.left + hh / 2;
        edc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (r.top + r.bottom) / 2), hh / 2 - S(2), hh / 2 - S(2)), Brush(edc, Rgba(1, 1, 1, 1)));
        ctrls.push_back({r, [set, on](float, float) { set(!on); }});
    }
    // kind 0 plain, 1 hue strip, 2 tinted from c0 to c1
    void slider(const D2D1_RECT_F& r0, float v, std::function<void(float)> set, int kind = 0, int c0 = 0, int c1 = 0, const std::wstring& valueText = L"") {
        float vw = valueText.empty() ? 0 : S(60);
        D2D1_RECT_F r = D2D1::RectF(r0.left + S(4), r0.top + S(9), r0.right - vw, r0.bottom - S(9));
        float hh = r.bottom - r.top;
        if (kind == 1 || kind == 2) {
            int n = 48;
            float sw = (r.right - r.left) / n;
            ComPtr<ID2D1RoundedRectangleGeometry> geo;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, hh / 2, hh / 2), &geo);
            edc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get()), nullptr);
            for (int i = 0; i < n; ++i) {
                int c = kind == 1 ? FromHsv(i * 360.0f / n, 0.85f, 1) : Mix(c0, c1, (i + 0.5f) / n);
                edc->FillRectangle(D2D1::RectF(r.left + i * sw, r.top, r.left + (i + 1) * sw + 1, r.bottom), Brush(edc, Col(c)));
            }
            edc->PopLayer();
        } else {
            edc->FillRoundedRectangle(D2D1::RoundedRect(r, hh / 2, hh / 2), Brush(edc, Rgba(1, 1, 1, 0.14f)));
            edc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, r.top, r.left + std::max(hh, (r.right - r.left) * v), r.bottom), hh / 2, hh / 2), Brush(edc, Accent(1)));
        }
        float kx = r.left + (r.right - r.left) * std::clamp(v, 0.0f, 1.0f);
        edc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (r.top + r.bottom) / 2), S(9), S(9)), Brush(edc, Rgba(1, 1, 1, 1)));
        edc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (r.top + r.bottom) / 2), S(9), S(9)), Brush(edc, Rgba(0, 0, 0, 0.25f)), 1);
        if (!valueText.empty()) DrawText(edc, valueText, Font(S(12), Weight::Regular, true), D2D1::RectF(r.right, r0.top, r0.right, r0.bottom), sub(), true);
        D2D1_RECT_F hit = D2D1::RectF(r.left - S(8), r0.top, r.right + S(8), r0.bottom);
        float l = r.left, wdt = r.right - r.left, hl = hit.left, hwd = hit.right - hit.left;
        ctrls.push_back({hit, [set, l, wdt, hl, hwd](float fx, float) { set(std::clamp((hl + fx * hwd - l) / wdt, 0.0f, 1.0f)); }, true});
    }
    void button(const D2D1_RECT_F& r, const std::wstring& text, std::function<void()> f, bool primary = false) {
        edc->FillRoundedRectangle(D2D1::RoundedRect(r, S(8), S(8)), Brush(edc, primary ? Accent(1) : Rgba(1, 1, 1, 0.1f)));
        DrawText(edc, text, Font(S(12.5f), Weight::Semibold, true), r, Rgba(1, 1, 1, 0.95f), true);
        ctrls.push_back({r, [f](float, float) { f(); }});
    }
    void changed() { invalidate(); }

    // A small picture of the clock page with another design (designs, backgrounds, arrangements).
    void miniPage(const D2D1_RECT_F& r, const Design& dd, bool selected, const std::wstring& label, double now) {
        float tw = r.right - r.left, th = tw * h / w;
        D2D1_RECT_F pr = D2D1::RectF(r.left, r.top, r.right, r.top + th);
        D2D1_MATRIX_3X2_F old;
        edc->GetTransform(&old);
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(pr, S(8), S(8)), &geo);
        edc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get()), nullptr);
        edc->SetTransform(D2D1::Matrix3x2F::Scale(tw / w, tw / w) * D2D1::Matrix3x2F::Translation(pr.left, pr.top) * old);
        DrawClockPage(edc, dd, (float)w, (float)h, now, nullptr, false, nullptr, false);
        edc->SetTransform(old);
        edc->PopLayer();
        edc->DrawRoundedRectangle(D2D1::RoundedRect(pr, S(8), S(8)), Brush(edc, selected ? Accent(1) : Rgba(1, 1, 1, 0.14f)), selected ? S(2.5f) : S(1));
        DrawText(edc, label, Font(S(11.5f), selected ? Weight::Semibold : Weight::Regular, true), D2D1::RectF(r.left - S(6), pr.bottom + S(2), r.right + S(6), pr.bottom + S(22)),
                 selected ? txt() : sub(), true);
    }

    void openMenu(std::vector<MenuItem> items) {
        if (!menu) menu = new PopupMenu();
        POINT p;
        GetCursorPos(&p);
        menu->open(std::move(items), p.x, p.y);
    }

    void pickFolder() {
        ComPtr<IFileOpenDialog> fd;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fd)))) return;
        DWORD o = 0;
        fd->GetOptions(&o);
        fd->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        fd->SetTitle(T(L"Ordner für StandBy-Fotos", L"Folder for StandBy photos"));
        if (SUCCEEDED(fd->Show(hwnd))) {
            ComPtr<IShellItem> it;
            PWSTR p = nullptr;
            if (SUCCEEDED(fd->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                d.photoDir = p;
                CoTaskMemFree(p);
                photoCur.Reset();
                photoPrev.Reset();
                if (page == 2) nextPhoto();
            }
        }
        apps::ForceForeground(hwnd);
        changed();
    }

    std::vector<std::wstring> tabNames() const {
        return {T(L"Designs", L"Designs"), T(L"Uhr", L"Clock"), T(L"Schrift", L"Font"), T(L"Farbe", L"Colour"), T(L"Hintergrund", L"Background"),
                T(L"Anordnung", L"Layout"), T(L"Animation", L"Animation"), T(L"Seiten", L"Pages"), T(L"Widgets", L"Widgets"), T(L"Fotos", L"Photos"),
                T(L"Nacht", L"Night")};
    }
    void selectTab(int i) {
        tab = i;
        if (i <= 6) jumpTo(0);        // the look is set on the clock page
        else if (i == 8) jumpTo(1);
        else if (i == 9) jumpTo(2);
        changed();
    }

    int& colorRef() {
        switch (colorTarget) {
        case 0: return d.cClock;
        case 1: return d.cDate;
        case 2: return d.cAccent;
        case 3: return d.cBg;
        default: return d.cNight;
        }
    }

    void drawEditor(ID2D1DeviceContext* dc, double now) {
        edc = dc;
        ctrls.clear();
        float W = (float)w, H = (float)h;
        layoutPreview();
        dc->FillRectangle(D2D1::RectF(0, 0, W, H), Brush(dc, Col(0x0E0E10)));
        // the page, smaller, with rounded corners
        {
            D2D1_MATRIX_3X2_F old;
            dc->GetTransform(&old);
            ComPtr<ID2D1RoundedRectangleGeometry> geo;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(pv, S(18), S(18)), &geo);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get()), nullptr);
            dc->SetTransform(D2D1::Matrix3x2F::Scale(pk, pk) * D2D1::Matrix3x2F::Translation(pv.left, pv.top) * old);
            drawStage(dc, W, H, now, nightPreview && d.night);
            if (page == 0) {
                for (int i = 0; i < kElems; ++i) {
                    if (!d.eon[i] || elemBox[i].right <= elemBox[i].left) continue;
                    float pad = H * 0.012f;
                    D2D1_RECT_F b = D2D1::RectF(elemBox[i].left - pad, elemBox[i].top - pad, elemBox[i].right + pad, elemBox[i].bottom + pad);
                    dc->DrawRoundedRectangle(D2D1::RoundedRect(b, H * 0.012f, H * 0.012f), Brush(dc, dragElem == i ? Accent(1) : Rgba(1, 1, 1, 0.22f)),
                                             (dragElem == i ? 3.0f : 1.5f) / pk);
                }
                if (guideX >= 0) dc->DrawLine(D2D1::Point2F(guideX, 0), D2D1::Point2F(guideX, H), Brush(dc, Accent(0.9f)), 1.5f / pk);
                if (guideY >= 0) dc->DrawLine(D2D1::Point2F(0, guideY), D2D1::Point2F(W, guideY), Brush(dc, Accent(0.9f)), 1.5f / pk);
            }
            dc->SetTransform(old);
            dc->PopLayer();
        }
        // page name, hint and arrows
        DrawText(dc, PageName(page), Font(S(15), Weight::Semibold, true), D2D1::RectF(pv.left, S(14), pv.right, S(46)), txt());
        if (page == 0)
            DrawText(dc, T(L"Elemente ziehen, Mausrad ändert die Größe", L"Drag elements, the mouse wheel changes their size"), Font(S(11.5f)),
                     D2D1::RectF(pv.left, S(14), pv.left + S(420), S(46)), sub(), true);
        for (int dir : {-1, 1}) {
            float cx = dir < 0 ? pv.left - S(34) : pv.right + S(34), cy = (pv.top + pv.bottom) / 2;
            D2D1_RECT_F r = D2D1::RectF(cx - S(20), cy - S(20), cx + S(20), cy + S(20));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(20), S(20)), Brush(dc, Rgba(1, 1, 1, 0.1f)));
            DrawText(dc, dir < 0 ? L"\u2039" : L"\u203A", Font(S(22), Weight::Semibold, true), D2D1::RectF(r.left, r.top - S(3), r.right, r.bottom - S(3)), txt());
            ctrls.push_back({r, [this, dir](float, float) { turn(dir); }});
        }
        // the panel
        D2D1_RECT_F panel = D2D1::RectF(0, H - panelH(), W, H);
        dc->FillRectangle(panel, Brush(dc, Col(0x1C1C1E)));
        dc->FillRectangle(D2D1::RectF(0, panel.top, W, panel.top + 1), Brush(dc, Rgba(1, 1, 1, 0.08f)));
        auto names = tabNames();
        float tx = S(20), ty = panel.top + S(12);
        for (int i = 0; i < (int)names.size(); ++i) {
            float tw = MeasureText(names[i], Font(S(13), Weight::Semibold)).width + S(24);
            D2D1_RECT_F r = D2D1::RectF(tx, ty, tx + tw, ty + S(32));
            if (i == tab) dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(16), S(16)), Brush(dc, Rgba(1, 1, 1, 0.16f)));
            DrawText(dc, names[i], Font(S(13), i == tab ? Weight::Semibold : Weight::Regular, true), r, i == tab ? txt() : sub());
            ctrls.push_back({r, [this, i](float, float) { selectTab(i); }});
            tx += tw + S(4);
        }
        button(D2D1::RectF(W - S(20) - S(110), ty, W - S(20), ty + S(32)), T(L"Fertig", L"Done"), [this] { finishEditor(); }, true);
        float contentTop = panel.top + S(60);
        Col2 L{S(24), W / 2 - S(48), contentTop}, R{W / 2 + S(12), W / 2 - S(36), contentTop};
        switch (tab) {
        case 0: tabDesigns(contentTop, now); break;
        case 1:
            seg(row(L, T(L"Stil", L"Style")), {T(L"Digital", L"Digital"), T(L"Gestapelt", L"Stacked"), T(L"Flip", L"Flip"), T(L"Analog", L"Analog"),
                                               T(L"Wörter", L"Words"), T(L"Punkte", L"Dots"), T(L"Umriss", L"Outline")},
                d.clock, [this](int i) { d.clock = i; changed(); });
            seg(row(L, T(L"Zifferblatt", L"Dial")), {T(L"Klassisch", L"Classic"), T(L"Minimal", L"Minimal"), T(L"Sport", L"Sport"), T(L"Römisch", L"Roman")},
                d.face, [this](int i) { d.face = i; changed(); }, d.clock == 3);
            toggle(row(L, T(L"24 Stunden", L"24-hour")), d.h24 != 0, [this](bool v) { d.h24 = v; changed(); });
            toggle(row(L, T(L"Sekunden", L"Seconds")), d.secs != 0, [this](bool v) { d.secs = v; changed(); });
            slider(row(R, T(L"Größe", L"Size")), (d.size - 40) / 160.0f, [this](float v) { d.size = 40 + (int)std::lround(v * 160); changed(); }, 0, 0, 0,
                   std::to_wstring(d.size) + L" %");
            toggle(row(R, T(L"Datum", L"Date")), d.eon[1] != 0, [this](bool v) { d.eon[1] = v; changed(); });
            seg(row(R, T(L"Datumsformat", L"Date format")), {T(L"Lang", L"Long"), T(L"Wochentag", L"Weekday"), T(L"Kurz", L"Short")}, d.dateFmt,
                [this](int i) { d.dateFmt = i; changed(); });
            if (d.clock == 4 && g.lang != Lang::de && g.lang != Lang::en)
                DrawText(dc, T(L"Wörter gibt es auf Deutsch und Englisch, sonst zeigt die Uhr Ziffern.", L"Words exist in German and English; otherwise the clock shows digits."),
                         Font(S(11.5f)), D2D1::RectF(R.x, R.y, R.x + R.w, R.y + S(30)), sub(), true);
            break;
        case 2: tabFonts(contentTop); break;
        case 3: tabColours(L, R); break;
        case 4: {
            std::wstring bgn[7] = {T(L"Schwarz", L"Black"), T(L"Farbe", L"Colour"), T(L"Hintergrundbild", L"Wallpaper"), T(L"Unscharf", L"Blurred"),
                                   T(L"Sterne", L"Stars"), T(L"Linien", L"Lines"), T(L"Punkte", L"Dots")};
            float tw = std::min(S(150), (W * 0.62f - S(24) - 6 * S(12)) / 7);
            for (int i = 0; i < 7; ++i) {
                Design dd = d;
                dd.bg = i;
                if (i == 1 && dd.cBg == 0) dd.cBg = 0x1C2A3A;
                D2D1_RECT_F r = D2D1::RectF(S(24) + i * (tw + S(12)), contentTop, S(24) + i * (tw + S(12)) + tw, contentTop + tw * h / w + S(24));
                miniPage(r, dd, d.bg == i, bgn[i], now);
                ctrls.push_back({r, [this, i](float, float) { d.bg = i; if (i == 1 && d.cBg == 0) d.cBg = 0x1C2A3A; changed(); }});
            }
            Col2 C{W * 0.64f, W * 0.36f - S(24), contentTop};
            slider(row(C, T(L"Abdunkeln", L"Darken")), d.bgDim / 85.0f, [this](float v) { d.bgDim = (int)std::lround(v * 85); changed(); }, 0, 0, 0,
                   std::to_wstring(d.bgDim) + L" %");
            button(row(C, T(L"Hintergrundfarbe", L"Background colour")), T(L"Farbe wählen", L"Choose Colour"), [this] { tab = 3; colorTarget = 3; changed(); });
            break;
        }
        case 5: {
            float tw = std::min(S(150), (W * 0.62f - S(24) - 4 * S(12)) / 5);
            for (int i = 0; i < 5; ++i) {
                Design dd = d;
                ApplyLayout(dd, i);
                bool same = true;
                for (int k = 0; k < kElems; ++k) same = same && dd.ex[k] == d.ex[k] && dd.ey[k] == d.ey[k];
                D2D1_RECT_F r = D2D1::RectF(S(24) + i * (tw + S(12)), contentTop, S(24) + i * (tw + S(12)) + tw, contentTop + tw * h / w + S(24));
                miniPage(r, dd, same, LayoutName(i), now);
                ctrls.push_back({r, [this, i](float, float) { ApplyLayout(d, i); changed(); }});
            }
            Col2 C{W * 0.64f, W * 0.36f - S(24), contentTop};
            toggle(row(C, T(L"Datum", L"Date")), d.eon[1] != 0, [this](bool v) { d.eon[1] = v; changed(); });
            toggle(row(C, T(L"Wetter", L"Weather")), d.eon[2] != 0, [this](bool v) { d.eon[2] = v; changed(); });
            toggle(row(C, T(L"Akku", L"Battery")), d.eon[3] != 0, [this](bool v) { d.eon[3] = v; changed(); });
            toggle(row(C, T(L"Musik", L"Music")), d.eon[4] != 0, [this](bool v) { d.eon[4] = v; changed(); });
            break;
        }
        case 6:
            seg(row(L, T(L"Ziffernwechsel", L"Digit change")), {T(L"Aus", L"Off"), T(L"Rollen", L"Roll"), T(L"Klappen", L"Flip"), T(L"Überblenden", L"Fade"),
                                                                 T(L"Schieben", L"Slide"), T(L"Federn", L"Spring")},
                d.digit, [this](int i) { d.digit = i; demoRoll(); changed(); });
            seg(row(L, T(L"Seitenwechsel", L"Page change")), {T(L"Wischen", L"Swipe"), T(L"Überblenden", L"Fade"), T(L"Zoom", L"Zoom")}, d.pageFx,
                [this](int i) { d.pageFx = i; changed(); });
            button(row(L, T(L"Ausprobieren", L"Try it")), T(L"Ziffern wechseln", L"Change Digits"), [this] { demoRoll(); changed(); });
            toggle(row(R, T(L"Sekunden gleiten", L"Gliding seconds")), d.smooth != 0, [this](bool v) { d.smooth = v; changed(); });
            toggle(row(R, T(L"Doppelpunkt blinkt", L"Blinking colon")), d.blink != 0, [this](bool v) { d.blink = v; changed(); });
            toggle(row(R, T(L"Atmen", L"Breathing")), d.breathe != 0, [this](bool v) { d.breathe = v; changed(); });
            toggle(row(R, T(L"Einbrennschutz", L"Burn-in protection")), d.burn != 0, [this](bool v) { d.burn = v; changed(); });
            break;
        case 7: tabPages(L, R); break;
        case 8:
            seg(row(L, T(L"Anzahl", L"Count")), {L"1", L"2", L"3"}, d.wCount - 1, [this](int i) { d.wCount = i + 1; changed(); });
            seg(row(L, T(L"Aufteilung", L"Layout")), {T(L"Nebeneinander", L"Side by side"), T(L"Groß und klein", L"Big and small"), T(L"Stapel", L"Stack")},
                d.wLayout, [this](int i) { d.wLayout = i; changed(); });
            toggle(row(L, T(L"Dunkle Widgets", L"Dark widgets")), d.wDark != 0, [this](bool v) { d.wDark = v; changed(); });
            for (int k = 0; k < 3; ++k) {
                D2D1_RECT_F r = row(R, TF(L"Widget %s", L"Widget %s", std::to_wstring(k + 1)));
                if (k < d.wCount) button(D2D1::RectF(r.left, r.top, std::min(r.right, r.left + S(300)), r.bottom), WidgetName(d.wt[k]) + L"  \u25BE", [this, k] { widgetMenu(k); });
                else DrawText(dc, L"\u2013", Font(S(13)), r, sub());
            }
            break;
        case 9: {
            std::wstring folder = d.photoDir.empty() ? std::wstring(T(L"Bilder", L"Pictures")) : d.photoDir.substr(d.photoDir.find_last_of(L'\\') + 1);
            D2D1_RECT_F fr = row(L, T(L"Ordner", L"Folder"));
            button(D2D1::RectF(fr.left, fr.top, std::min(fr.right, fr.left + S(300)), fr.bottom), folder + L" \u2026", [this] { pickFolder(); });
            seg(row(L, T(L"Übergang", L"Transition")), {T(L"Überblenden", L"Fade"), T(L"Ken Burns", L"Ken Burns"), T(L"Schieben", L"Slide")}, d.photoFx,
                [this](int i) { d.photoFx = i; photoCur.Reset(); photoPrev.Reset(); nextPhoto(); changed(); });
            static const int secs[4] = {5, 12, 30, 60};
            int si = 0;
            for (int i = 0; i < 4; ++i) if (std::abs(secs[i] - d.photoSec) < std::abs(secs[si] - d.photoSec)) si = i;
            seg(row(L, T(L"Wechsel alle", L"Change every")), {L"5 s", L"12 s", L"30 s", L"1 min"}, si, [this](int i) { d.photoSec = secs[i]; changed(); });
            toggle(row(R, T(L"Zufällig", L"Shuffle")), d.shuffle != 0, [this](bool v) { d.shuffle = v; photosFrom = L"\x01"; changed(); });
            seg(row(R, T(L"Uhr darauf", L"Clock on top")), {T(L"Aus", L"Off"), T(L"Links", L"Left"), T(L"Rechts", L"Right"), T(L"Mitte", L"Centre")}, d.photoClock,
                [this](int i) { d.photoClock = i; changed(); });
            D2D1_RECT_F nr = row(R, T(L"Nächstes Foto", L"Next Photo"));
            button(D2D1::RectF(nr.left, nr.top, nr.left + S(120), nr.bottom), T(L"Weiter", L"Next"), [this] { nextPhoto(); });
            break;
        }
        default: tabNight(L, R); break;
        }
        edc = nullptr;
    }

    void demoRoll() { for (auto& r : rolls.r) { for (auto& c : r.cur) if (c >= L'0' && c <= L'9') c = L'0'; r.at = -100; } }

    void tabDesigns(float top, double now) {
        float W = (float)w;
        int n = kPresets + kSlots;
        float tw = std::min(S(150), (W - S(56) - (n - 1) * S(10)) / n);
        std::wstring cur = Encode(d);
        for (int i = 0; i < kPresets; ++i) {
            Design dd = d;
            ApplyPreset(dd, i);
            D2D1_RECT_F r = D2D1::RectF(S(24) + i * (tw + S(10)), top, S(24) + i * (tw + S(10)) + tw, top + tw * h / w + S(24));
            miniPage(r, dd, Encode(dd) == cur, PresetName(i), now);
            ctrls.push_back({r, [this, i](float, float) { ApplyPreset(d, i); for (auto& rr : rolls.r) rr = Roll(); changed(); }});
        }
        for (int s = 0; s < kSlots; ++s) {
            float x = S(24) + (kPresets + s) * (tw + S(10)) + S(8);
            D2D1_RECT_F r = D2D1::RectF(x, top, x + tw, top + tw * h / w + S(24));
            std::wstring key = L"standbySlot" + std::to_wstring(s + 1), saved = SettingS(key.c_str(), L"");
            std::wstring label = TF(L"Eigenes %s", L"Own %s", std::to_wstring(s + 1));
            if (!saved.empty()) {
                Design sd = d;
                ApplyLook(sd, Decode(saved));
                miniPage(r, sd, Encode(sd) == cur, label, now);
                Ctrl c;
                c.r = r;
                c.act = [this, saved](float, float) { ApplyLook(d, Decode(saved)); for (auto& rr : rolls.r) rr = Roll(); changed(); };
                c.menu = [this, key] {
                    MenuItem save, clear;
                    save.text = T(L"Aktuelles Design hier speichern", L"Save Current Design Here");
                    save.action = [this, key] { SetSettingS(key.c_str(), Encode(d)); changed(); };
                    clear.text = T(L"Platz leeren", L"Clear Slot");
                    clear.action = [this, key] { SetSettingS(key.c_str(), L""); changed(); };
                    openMenu({save, clear});
                };
                ctrls.push_back(c);
            } else {
                float th = tw * h / w;
                D2D1_RECT_F pr = D2D1::RectF(r.left, r.top, r.right, r.top + th);
                edc->FillRoundedRectangle(D2D1::RoundedRect(pr, S(8), S(8)), Brush(edc, Rgba(1, 1, 1, 0.05f)));
                edc->DrawRoundedRectangle(D2D1::RoundedRect(pr, S(8), S(8)), Brush(edc, Rgba(1, 1, 1, 0.18f)), S(1));
                DrawText(edc, L"+", Font(S(24), Weight::Regular, true), pr, sub());
                DrawText(edc, label, Font(S(11.5f), Weight::Regular, true), D2D1::RectF(r.left - S(6), pr.bottom + S(2), r.right + S(6), pr.bottom + S(22)), sub(), true);
                ctrls.push_back({r, [this, key](float, float) { SetSettingS(key.c_str(), Encode(d)); changed(); }});
            }
        }
        DrawText(edc, T(L"Ein Design ändert nur das Aussehen. Ein leerer Platz speichert das aktuelle Design, Rechtsklick auf einen eigenen Platz überschreibt oder leert ihn.",
                        L"A design changes only the look. An empty slot saves the current design; right-click an own slot to overwrite or clear it."),
                 Font(S(11.5f)), D2D1::RectF(S(24), top + tw * h / w + S(34), W - S(24), top + tw * h / w + S(60)), sub(), true);
    }

    void tabFonts(float top) {
        float W = (float)w;
        auto& fonts = Fonts();
        int cols = 6;
        float area = W * 0.62f - S(24), tw = (area - (cols - 1) * S(8)) / cols, th = S(58);
        for (size_t i = 0; i < fonts.size(); ++i) {
            int c = (int)i % cols, r = (int)i / cols;
            if (r > 2) break;
            D2D1_RECT_F b = D2D1::RectF(S(24) + c * (tw + S(8)), top + r * (th + S(8)), S(24) + c * (tw + S(8)) + tw, top + r * (th + S(8)) + th);
            bool sel = fonts[i] == d.font;
            edc->FillRoundedRectangle(D2D1::RoundedRect(b, S(8), S(8)), Brush(edc, Rgba(1, 1, 1, sel ? 0.16f : 0.06f)));
            if (sel) edc->DrawRoundedRectangle(D2D1::RoundedRect(b, S(8), S(8)), Brush(edc, Accent(1)), S(2));
            Face& f = FaceOf(fonts[i], d.weight);
            Digits(edc, f, L"12:30", S(30), (b.left + b.right) / 2, b.top + S(22), txt(), 0, nullptr, 0, false, 1);
            DrawText(edc, fonts[i], Font(S(10.5f), Weight::Regular, true), D2D1::RectF(b.left + S(4), b.bottom - S(20), b.right - S(4), b.bottom - S(2)), sub(), true);
            std::wstring fam = fonts[i];
            ctrls.push_back({b, [this, fam](float, float) { d.font = fam; changed(); }});
        }
        Col2 C{W * 0.64f, W * 0.36f - S(24), top};
        slider(row(C, T(L"Stärke", L"Weight")), (d.weight - 100) / 800.0f, [this](float v) { d.weight = 100 + (int)std::lround(v * 8) * 100; changed(); }, 0, 0, 0,
               std::to_wstring(d.weight));
        slider(row(C, T(L"Größe", L"Size")), (d.size - 40) / 160.0f, [this](float v) { d.size = 40 + (int)std::lround(v * 160); changed(); }, 0, 0, 0,
               std::to_wstring(d.size) + L" %");
        DrawText(edc, T(L"Nicht jede Schrift hat jede Stärke; Windows nimmt dann die nächste.", L"Not every font has every weight; Windows then takes the nearest."),
                 Font(S(11.5f)), D2D1::RectF(C.x, C.y, C.x + C.w, C.y + S(40)), sub(), true);
    }

    void tabColours(Col2& L, Col2& R) {
        seg(row(L, T(L"Für", L"For")), {T(L"Uhr", L"Clock"), T(L"Datum", L"Date"), T(L"Akzent", L"Accent"), T(L"Hintergrund", L"Background"), T(L"Nacht", L"Night")},
            colorTarget, [this](int i) { colorTarget = i; changed(); });
        D2D1_RECT_F sw = row(L, T(L"Vorlagen", L"Presets"));
        static const int swatches[] = {0xFFFFFF, 0xD1D1D6, 0x8E8E93, 0x1C1C1E, 0x000000, 0xFF453A, 0xFF9F0A, 0xFFD60A, 0x30D158, 0x64D2FF,
                                       0x0A84FF, 0x5E5CE6, 0xBF5AF2, 0xFF375F, 0xF4DCE6, 0xF2EDE4};
        int ns = (int)(sizeof(swatches) / sizeof(swatches[0]));
        float sz = std::min(S(30), (sw.right - sw.left) / ns - S(4));
        for (int i = 0; i < ns; ++i) {
            D2D1_RECT_F c = D2D1::RectF(sw.left + i * (sz + S(4)), sw.top, sw.left + i * (sz + S(4)) + sz, sw.top + sz);
            edc->FillRoundedRectangle(D2D1::RoundedRect(c, sz / 2, sz / 2), Brush(edc, Col(swatches[i])));
            bool sel = colorRef() == swatches[i];
            edc->DrawRoundedRectangle(D2D1::RoundedRect(c, sz / 2, sz / 2), Brush(edc, sel ? Accent(1) : Rgba(1, 1, 1, 0.25f)), sel ? S(2.5f) : S(1));
            int v = swatches[i];
            ctrls.push_back({c, [this, v](float, float) { colorRef() = v; changed(); }});
        }
        toggle(row(L, T(L"Farbe wandert", L"Colour drifts")), d.shift != 0, [this](bool v) { d.shift = v; changed(); });
        float hh, ss, vv;
        ToHsv(colorRef(), hh, ss, vv);
        slider(row(R, T(L"Farbton", L"Hue")), hh / 360.0f, [this, ss, vv](float v) { colorRef() = FromHsv(v * 359.9f, std::max(ss, 0.05f), std::max(vv, 0.05f)); changed(); }, 1);
        slider(row(R, T(L"Sättigung", L"Saturation")), ss, [this, hh, vv](float v) { colorRef() = FromHsv(hh, v, vv); changed(); }, 2, FromHsv(hh, 0, vv), FromHsv(hh, 1, vv));
        slider(row(R, T(L"Helligkeit", L"Brightness")), vv, [this, hh, ss](float v) { colorRef() = FromHsv(hh, ss, v); changed(); }, 2, 0, FromHsv(hh, ss, 1));
        wchar_t hex[16];
        swprintf_s(hex, L"#%06X", colorRef());
        D2D1_RECT_F hr = row(R, T(L"Farbe", L"Colour"));
        edc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(hr.left + S(4), hr.top, hr.left + S(64), hr.bottom), S(6), S(6)), Brush(edc, Col(colorRef())));
        edc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(hr.left + S(4), hr.top, hr.left + S(64), hr.bottom), S(6), S(6)), Brush(edc, Rgba(1, 1, 1, 0.2f)), 1);
        DrawText(edc, hex, Font(S(12.5f)), D2D1::RectF(hr.left + S(76), hr.top, hr.right, hr.bottom), txt());
    }

    void tabPages(Col2& L, Col2& R) {
        for (int k = 0; k < kPages; ++k) {
            int pid = d.order[k] - L'0';
            Col2& C = k < 3 ? L : R;
            D2D1_RECT_F r = row(C, PageName(pid));
            if (pid == 0) DrawText(edc, T(L"immer an", L"always on"), Font(S(12)), D2D1::RectF(r.left, r.top, r.left + S(80), r.bottom), sub());
            else toggle(r, (d.pages & (1 << pid)) != 0, [this, pid](bool v) { if (v) d.pages |= 1 << pid; else d.pages &= ~(1 << pid); changed(); });
            float bx = r.left + S(90);
            if (k > 0) button(D2D1::RectF(bx, r.top, bx + S(36), r.bottom), L"\u2191", [this, k] { std::swap(d.order[k], d.order[k - 1]); changed(); });
            if (k < kPages - 1) button(D2D1::RectF(bx + S(42), r.top, bx + S(78), r.bottom), L"\u2193", [this, k] { std::swap(d.order[k], d.order[k + 1]); changed(); });
            if (pid == 4) button(D2D1::RectF(bx + S(90), r.top, bx + S(230), r.bottom), T(L"Städte …", L"Cities…"), [this] { citiesMenu(); });
        }
    }

    void tabNight(Col2& L, Col2& R) {
        seg(row(L, T(L"Nachts", L"At night")), {T(L"Aus", L"Off"), T(L"Dimmen", L"Dim"), T(L"Rot", L"Red"), T(L"Eigene Farbe", L"Own colour")}, d.night,
            [this](int i) { d.night = i; nightPreview = i != 0; changed(); });
        auto stepper = [this](const D2D1_RECT_F& r, int* v) {
            wchar_t t[16];
            swprintf_s(t, L"%02d:00", *v);
            button(D2D1::RectF(r.left, r.top, r.left + S(36), r.bottom), L"\u2212", [this, v] { *v = (*v + 23) % 24; changed(); });
            DrawText(edc, t, Font(S(13), Weight::Semibold, true), D2D1::RectF(r.left + S(36), r.top, r.left + S(116), r.bottom), txt());
            button(D2D1::RectF(r.left + S(116), r.top, r.left + S(152), r.bottom), L"+", [this, v] { *v = (*v + 1) % 24; changed(); });
        };
        stepper(row(L, T(L"Von", L"From")), &d.nightFrom);
        stepper(row(L, T(L"Bis", L"Until")), &d.nightTo);
        toggle(row(R, T(L"Vorschau", L"Preview")), nightPreview, [this](bool v) { nightPreview = v; changed(); });
        D2D1_RECT_F cr = row(R, T(L"Nachtfarbe", L"Night colour"));
        button(D2D1::RectF(cr.left, cr.top, cr.left + S(160), cr.bottom), T(L"Farbe wählen", L"Choose Colour"),
               [this] { tab = 3; colorTarget = 4; if (d.night < 3) d.night = 3; nightPreview = true; changed(); });
        DrawText(edc, T(L"Dimmen macht alles dunkler. Rot und eigene Farbe färben helle Teile ein, Schwarz bleibt schwarz.",
                        L"Dim makes everything darker. Red and an own colour tint the bright parts; black stays black."),
                 Font(S(11.5f)), D2D1::RectF(R.x, R.y, R.x + R.w, R.y + S(40)), sub(), true);
    }

    void widgetMenu(int k) {
        std::vector<MenuItem> cats;
        for (int c = 0; c < wk::cCats; ++c) {
            MenuItem cat;
            cat.text = wk::CatName(c);
            for (auto& info : wk::Catalog()) {
                if (info.cat != c) continue;
                MenuItem mi;
                mi.text = T(info.de, info.en);
                mi.checked = info.type == d.wt[k];
                int type = info.type;
                mi.action = [this, k, type] { d.wt[k] = type; changed(); };
                cat.sub.push_back(mi);
            }
            if (!cat.sub.empty()) cats.push_back(cat);
        }
        openMenu(std::move(cats));
    }
    void citiesMenu() {
        std::vector<int> cur = wk::WorldClockCities(d.cities);
        std::vector<MenuItem> items;
        for (int i = 0; i < wk::WorldClockCityCount(); ++i) {
            MenuItem mi;
            mi.text = wk::WorldClockCityName(i);
            mi.checked = std::find(cur.begin(), cur.end(), i) != cur.end();
            mi.disabled = !mi.checked && cur.size() >= 4;
            mi.action = [this, i] {
                std::vector<int> c = wk::WorldClockCities(d.cities);
                auto it = std::find(c.begin(), c.end(), i);
                if (it != c.end()) { if (c.size() > 1) c.erase(it); } else if (c.size() < 4) c.push_back(i);
                std::wstring s;
                for (int x : c) s += (s.empty() ? L"" : L",") + std::to_wstring(x);
                d.cities = s;
                changed();
            };
            items.push_back(mi);
        }
        openMenu(std::move(items));
    }

    void finishEditor() {
        saveDesign();
        if (editFromSettings || testMode) { editing = false; hide(); return; }
        editing = false;
        GetCursorPos(&startPt);
        invalidate();
    }
    void enterEditor(bool fromSettings) {
        editing = true;
        editFromSettings = fromSettings;
        tab = 0;
        nightPreview = false;
        jumpTo(0);
        invalidate();
    }

    // ================================ Drawing and input ================================
    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        double now = NowSeconds();
        if (a < 0.999f) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a), nullptr);
        if (editing) drawEditor(dc, now);
        else drawStage(dc, (float)w, (float)h, now, NightNow(d));
        if (a < 0.999f) dc->PopLayer();
    }

    int ctrlAt(float px, float py) const {
        for (int i = (int)ctrls.size() - 1; i >= 0; --i) if (PtIn(ctrls[i].r, px, py)) return i;
        return -1;
    }
    int elemAt(float px, float py) const {
        float pad = h * 0.015f;
        for (int i = kElems - 1; i >= 0; --i) {
            const D2D1_RECT_F& b = elemBox[i];
            if (d.eon[i] && b.right > b.left && px >= b.left - pad && px <= b.right + pad && py >= b.top - pad && py <= b.bottom + pad) return i;
        }
        return -1;
    }

    void onMouseDown(float mx, float my, int btn) override {
        if (!editing) {
            if (btn == 1) { enterEditor(false); return; }
            if (page == 3) {
                for (int i = 0; i < 3; ++i)
                    if (PtIn(musicBtn[i], mx, my)) { media::Command(i == 0 ? 3 : i == 1 ? 1 : 2); GetCursorPos(&startPt); invalidate(); return; }
            }
            hide();
            return;
        }
        int c = ctrlAt(mx, my);
        if (c >= 0) {
            Ctrl ct = ctrls[c];
            float fx = (mx - ct.r.left) / std::max(1.0f, ct.r.right - ct.r.left), fy = (my - ct.r.top) / std::max(1.0f, ct.r.bottom - ct.r.top);
            if (btn == 1) { if (ct.menu) ct.menu(); return; }
            if (ct.drag) { dragCtrl = c; dragCopy = ct; SetCapture(hwnd); }
            if (ct.act) ct.act(fx, fy);
            return;
        }
        float px, py;
        if (btn == 0 && page == 0 && toPage(mx, my, px, py)) {
            int e = elemAt(px, py);
            if (e >= 0) {
                dragElem = e;
                dragDX = px - d.ex[e] / 1000.0f * w;
                dragDY = py - d.ey[e] / 1000.0f * h;
                SetCapture(hwnd);
                invalidate();
            }
        }
    }
    void onMouseMove(float mx, float my) override {
        if (!editing) return;
        if (dragCtrl >= 0) {
            float fx = (mx - dragCopy.r.left) / std::max(1.0f, dragCopy.r.right - dragCopy.r.left);
            if (dragCopy.act) dragCopy.act(std::clamp(fx, 0.0f, 1.0f), 0);
            return;
        }
        if (dragElem >= 0) {
            float W = (float)w, H = (float)h;
            float px = (mx - pv.left) / pk - dragDX, py = (my - pv.top) / pk - dragDY;
            float tol = S(10) / pk;
            guideX = guideY = -1;
            std::vector<float> xs = {W / 2, W / 3, W * 2 / 3}, ys = {H / 2, H / 3, H * 2 / 3};
            for (int i = 0; i < kElems; ++i) if (i != dragElem && d.eon[i]) { xs.push_back(d.ex[i] / 1000.0f * W); ys.push_back(d.ey[i] / 1000.0f * H); }
            for (float gx : xs) if (std::fabs(px - gx) < tol) { px = gx; guideX = gx; break; }
            for (float gy : ys) if (std::fabs(py - gy) < tol) { py = gy; guideY = gy; break; }
            d.ex[dragElem] = std::clamp((int)std::lround(px / W * 1000), 0, 1000);
            d.ey[dragElem] = std::clamp((int)std::lround(py / H * 1000), 0, 1000);
            invalidate();
        }
    }
    void onMouseUp(float, float, int) override {
        if (dragCtrl >= 0 || dragElem >= 0) ReleaseCapture();
        dragCtrl = -1;
        dragElem = -1;
        guideX = guideY = -1;
        invalidate();
    }
    void onCaptureLost() override { dragCtrl = -1; dragElem = -1; guideX = guideY = -1; }
    void onWheel(float delta) override {
        if (!editing) { turn(delta < 0 ? 1 : -1); GetCursorPos(&startPt); return; }
        POINT p;
        GetCursorPos(&p);
        float px, py;
        if (page == 0 && toPage((float)(p.x - x), (float)(p.y - y), px, py)) {
            int e = elemAt(px, py);
            if (e >= 0) { d.es[e] = std::clamp(d.es[e] + (delta > 0 ? 8 : -8), 30, 300); invalidate(); }
        }
    }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (editing) {
            if (vk == VK_ESCAPE || vk == VK_RETURN) finishEditor();
            else if (vk == VK_LEFT) turn(-1);
            else if (vk == VK_RIGHT) turn(1);
            return true;
        }
        if (vk == VK_LEFT || vk == VK_UP) turn(-1);
        else if (vk == VK_RIGHT || vk == VK_DOWN || vk == VK_SPACE) turn(1);
        else hide();
        return true;
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1 && open) {
            handled = true;
            if (editing) return 0;
            POINT p;
            GetCursorPos(&p);
            if (std::abs(p.x - startPt.x) > Si(14) || std::abs(p.y - startPt.y) > Si(14)) hide();
        }
        if (msg == WM_TIMER && wp == 2 && open) {
            handled = true;
            if (page == 2 && NowSeconds() >= nextAt && !loading) nextPhoto();
            invalidate();
        }
        return 0;
    }
    void onActivate(bool active) override {
        // another window came to the front (a notification, a call): StandBy steps aside; not while
        // editing (menus and the folder dialog take the focus for a moment)
        if (!active && open && !editing && NowSeconds() - shownAt > 1.0) hide();
    }
};

StandBy* g_sb = nullptr;
DWORD g_shownForInput = 0;

StandBy* Get() {
    if (!g_sb) { g_sb = new StandBy(); g_sb->init(); }
    return g_sb;
}

} // namespace

bool Active() { return g_sb && g_sb->open; }

void ShowNow() { Get()->showNow(-1, false, false); }

// Settings → "Design StandBy…": opens StandBy right in the editor.
void ShowEditor() {
    StandBy* s = Get();
    s->showNow(0, false, true);
    s->enterEditor(true);
}

void Hide() { if (g_sb) g_sb->hide(); }

// Once a second (shell clock timer).
void Tick() {
    if (g.testMode || g.headless || Active()) return;
    if (!SettingI(L"standby", 1)) return;
    LASTINPUTINFO li{sizeof(li)};
    if (!GetLastInputInfo(&li)) return;
    DWORD idle = GetTickCount() - li.dwTime;
    DWORD need = (DWORD)std::clamp(SettingI(L"standbyMin", 5), 1, 240) * 60000u;
    if (idle < need || li.dwTime == g_shownForInput) return;   // once per pause
    HWND fg = GetForegroundWindow();
    if (fg && !IsOwnWindow(fg) && sys::IsFullscreenWindow(fg)) return;   // games, videos, presentations
    EXECUTION_STATE es = 0;
    if (CallNtPowerInformation(SystemExecutionState, nullptr, 0, &es, sizeof(es)) == 0 && (es & ES_DISPLAY_REQUIRED)) return;   // an app keeps the display on
    g_shownForInput = li.dwTime;
    ShowNow();
}

// Tests (headless).
void TestShow(int page) { Get()->showNow(page, true, false); }
void TestCmd(const std::wstring& cmd) {
    StandBy* s = Get();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    Design base = s->open ? s->d : Decode(SettingS(L"standbyDesign", L""));
    auto store = [&](const Design& dd) { SetSettingS(L"standbyDesign", Encode(dd)); s->d = dd; };
    if (op == L"preset") { int i = 0; ws >> i; ApplyPreset(base, std::clamp(i, 0, kPresets - 1)); store(base); }
    else if (op == L"set") {
        std::wstring k, v;
        ws >> k;
        std::getline(ws, v);
        while (!v.empty() && v[0] == L' ') v.erase(0, 1);
        store(Decode(Encode(base) + k + L"=" + v + L"|"));
    } else if (op == L"layout") { int i = 0; ws >> i; ApplyLayout(base, std::clamp(i, 0, 4)); store(base); }
    else if (op == L"reset") store(Design());
    else if (op == L"edit") { int t = 0; ws >> t; if (!s->open) s->showNow(0, true, true); s->enterEditor(true); s->selectTab(std::clamp(t, 0, 10)); }
    else if (op == L"page") { int p = 0; ws >> p; s->jumpTo(std::clamp(p, 0, kPages - 1)); }
    else if (op == L"turn") { int dir = 1; ws >> dir; s->turn(dir); }
    else if (op == L"night") { int on = 1; ws >> on; s->nightPreview = on != 0; }
    else if (op == L"roll") s->demoRoll();
    s->invalidate();
}

} // namespace standby
} // namespace q
