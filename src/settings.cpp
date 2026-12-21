// QuasarOS - settings app in the style of macOS System Settings.
// A normal app window (Alt+Tab, Dock, menu bar) drawn by QuasarOS: sidebar with pages on the left,
// grouped rows with switches, sliders and pickers on the right. Every change is saved to
// settings.ini / glass.ini and applied to the running shell at once.
#include "shell.h"
#include "popup.h"
#include "textfield.h"
#include "system.h"
#include "update.h"
#include "ai.h"
#include "ear.h"
#include "iconstyle.h"
#include "clipboard.h"
namespace q::standby { void ShowNow(); void ShowEditor(); }
#include "voice.h"
#include "aisetup.h"
#include "backup.h"
#include "setup.h"
#include "account.h"
#include "qapps.h"

namespace q {
void ShowDesktopWidgetsGallery();

static const wchar_t* const& kVersion = kQuasarVersion;

// ---- Small drawing helpers ---------------------------------------------------------
static IDWriteTextFormat* WrapFont(float size) {
    static std::map<int, ComPtr<IDWriteTextFormat>> cache;
    int k = (int)std::lround(size * 4) * 16 + (int)g.lang;   // one format per UI language
    auto it = cache.find(k);
    if (it != cache.end()) return it->second.Get();
    wchar_t fam[64] = L"Segoe UI";
    Font(size)->GetFontFamilyName(fam, 64);
    ComPtr<IDWriteTextFormat> f;
    gfx.dw->CreateTextFormat(fam, nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                             size, LocaleName(), &f);
    if (f) {
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    cache[k] = f;
    return f.Get();
}

// Wrapped paragraph (row explanations, footers); mirrored and right-to-left for Arabic.
static void DrawWrapped(ID2D1DeviceContext* dc, const std::wstring& s, float size, const D2D1_RECT_F& r, const D2D1_COLOR_F& c) {
    if (TextMirrored() || StartsRtl(s)) { DrawText(dc, s, WrapFont(size), r, c); return; }
    dc->DrawText(s.c_str(), (UINT32)s.size(), WrapFont(size), r, Brush(dc, c));
}

static float WrapHeight(const std::wstring& s, float size, float maxW) {
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), WrapFont(size), maxW, 2000.0f, &l))) return size * 1.4f;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.height;
}

// Picture file scaled and centre-cropped to w x h (cached).
static ID2D1Bitmap* Thumb(ID2D1DeviceContext* dc, const std::wstring& path, int w, int h) {
    static std::map<std::wstring, ComPtr<ID2D1Bitmap>> cache;
    std::wstring key = path + L"|" + std::to_wstring(w) + L"x" + std::to_wstring(h);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap>& slot = cache[key];
    if (path.empty()) return nullptr;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(gfx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return nullptr;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(0, &fr))) return nullptr;
    UINT iw = 0, ih = 0;
    fr->GetSize(&iw, &ih);
    if (!iw || !ih) return nullptr;
    double sc = std::max((double)w / iw, (double)h / ih);
    UINT sw = std::max<UINT>(w, (UINT)std::ceil(iw * sc)), sh = std::max<UINT>(h, (UINT)std::ceil(ih * sc));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICFormatConverter> conv;
    gfx.wic->CreateBitmapScaler(&scaler);
    gfx.wic->CreateBitmapClipper(&clip);
    gfx.wic->CreateFormatConverter(&conv);
    if (!scaler || !clip || !conv) return nullptr;
    scaler->Initialize(fr.Get(), sw, sh, WICBitmapInterpolationModeFant);
    WICRect rc{(INT)(sw - w) / 2, (INT)(sh - h) / 2, w, h};
    clip->Initialize(scaler.Get(), &rc);
    if (FAILED(conv->Initialize(clip.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    static_cast<ID2D1RenderTarget*>(dc)->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &slot);
    return slot.Get();
}

static D2D1_RECT_F Inflate(const D2D1_RECT_F& r, float d) { return D2D1::RectF(r.left - d, r.top - d, r.right + d, r.bottom + d); }
static D2D1_ROUNDED_RECT RR(const D2D1_RECT_F& r, float rad) { return D2D1::RoundedRect(r, rad, rad); }

// Sidebar icons: white symbol on a coloured rounded square.
enum Icon { icGeneral, icAppearance, icGlass, icDock, icMenuBar, icWallpaper, icLock, icKeyboard, icIsland, icAI };

static void DrawPageIcon(ID2D1DeviceContext* dc, int icon, const D2D1_RECT_F& r, uint32_t color) {
    if (g.dark && color == 0x1D1D1F) color = 0x48484A;
    FillSquircle(dc, r, (r.right - r.left) * 0.25f, Hex(color));
    float W = r.right - r.left;
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    auto* wb = Brush(dc, Rgba(1, 1, 1, 1));
    float sw = std::max(1.0f, W * 0.075f);
    switch (icon) {
    case icGeneral: {
        float ro = W * 0.30f, ri = W * 0.21f;
        for (int i = 0; i < 8; ++i) {
            float a = i * 3.14159265f / 4;
            dc->DrawLine(D2D1::Point2F(cx + std::cos(a) * ri, cy + std::sin(a) * ri), D2D1::Point2F(cx + std::cos(a) * ro, cy + std::sin(a) * ro), wb, W * 0.11f);
        }
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), W * 0.19f, W * 0.19f), wb, sw * 1.2f);
        break;
    }
    case icAppearance: {
        float rad = W * 0.28f;
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), wb, sw);
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        s->BeginFigure(D2D1::Point2F(cx, cy - rad), D2D1_FIGURE_BEGIN_FILLED);
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy + rad), D2D1::SizeF(rad, rad), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        dc->FillGeometry(p.Get(), wb);
        break;
    }
    case icGlass: {
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), W * 0.28f, W * 0.28f), wb, sw);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - W * 0.09f, cy - W * 0.09f), W * 0.07f, W * 0.07f), wb);
        break;
    }
    case icDock: {
        dc->DrawRoundedRectangle(RR(D2D1::RectF(cx - W * 0.30f, cy - W * 0.24f, cx + W * 0.30f, cy + W * 0.22f), W * 0.06f), wb, sw);
        dc->FillRoundedRectangle(RR(D2D1::RectF(cx - W * 0.20f, cy + W * 0.06f, cx + W * 0.20f, cy + W * 0.14f), W * 0.03f), wb);
        break;
    }
    case icMenuBar: {
        dc->DrawRoundedRectangle(RR(D2D1::RectF(cx - W * 0.30f, cy - W * 0.24f, cx + W * 0.30f, cy + W * 0.22f), W * 0.06f), wb, sw);
        dc->FillRectangle(D2D1::RectF(cx - W * 0.30f, cy - W * 0.24f, cx + W * 0.30f, cy - W * 0.12f), wb);
        break;
    }
    case icWallpaper: {
        dc->DrawRoundedRectangle(RR(D2D1::RectF(cx - W * 0.30f, cy - W * 0.24f, cx + W * 0.30f, cy + W * 0.22f), W * 0.06f), wb, sw);
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        s->BeginFigure(D2D1::Point2F(cx - W * 0.24f, cy + W * 0.16f), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(D2D1::Point2F(cx - W * 0.06f, cy - W * 0.06f));
        s->AddLine(D2D1::Point2F(cx + W * 0.06f, cy + W * 0.06f));
        s->AddLine(D2D1::Point2F(cx + W * 0.13f, cy - W * 0.01f));
        s->AddLine(D2D1::Point2F(cx + W * 0.24f, cy + W * 0.16f));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        dc->FillGeometry(p.Get(), wb);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + W * 0.14f, cy - W * 0.12f), W * 0.05f, W * 0.05f), wb);
        break;
    }
    case icLock: {
        dc->FillRoundedRectangle(RR(D2D1::RectF(cx - W * 0.22f, cy - W * 0.04f, cx + W * 0.22f, cy + W * 0.26f), W * 0.05f), wb);
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        float rad = W * 0.14f;
        s->BeginFigure(D2D1::Point2F(cx - rad, cy - W * 0.04f), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine(D2D1::Point2F(cx - rad, cy - W * 0.12f));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + rad, cy - W * 0.12f), D2D1::SizeF(rad, rad), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(cx + rad, cy - W * 0.04f));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
        dc->DrawGeometry(p.Get(), wb, sw * 1.1f);
        break;
    }
    case icAI: AiDrawSparkle(dc, cx, cy, W * 0.66f, Rgba(1, 1, 1, 1)); break;
    case icKeyboard: {
        dc->DrawRoundedRectangle(RR(D2D1::RectF(cx - W * 0.32f, cy - W * 0.20f, cx + W * 0.32f, cy + W * 0.20f), W * 0.06f), wb, sw);
        for (int row = 0; row < 2; ++row)
            for (int i = 0; i < 4; ++i)
                dc->FillRectangle(RectF(cx - W * 0.22f + i * W * 0.13f, cy - W * 0.10f + row * W * 0.10f, W * 0.06f, W * 0.05f), wb);
        dc->FillRectangle(D2D1::RectF(cx - W * 0.14f, cy + W * 0.10f, cx + W * 0.14f, cy + W * 0.14f), wb);
        break;
    }
    case icIsland: {   // QuasarOS 2.0: phone outline with the island
        dc->DrawRoundedRectangle(RR(D2D1::RectF(cx - W * 0.22f, cy - W * 0.32f, cx + W * 0.22f, cy + W * 0.32f), W * 0.09f), wb, sw);
        dc->FillRoundedRectangle(RR(D2D1::RectF(cx - W * 0.10f, cy - W * 0.22f, cx + W * 0.10f, cy - W * 0.14f), W * 0.04f), wb);
        break;
    }
    }
}

// ---- Model ------------------------------------------------------------------
struct SRow {
    enum Kind { Toggle, Slider, Choice, Button, Info, Accent, Tiles, Note };
    Kind kind = Info;
    std::wstring label, sub;
    std::function<bool()> getB;
    std::function<void(bool)> setB;
    std::function<float()> getF;
    std::function<void(float)> setF;
    std::function<void()> commit;
    float lo = 0, hi = 1;
    const wchar_t* fmt = L"%.2f";
    std::vector<std::wstring> options;
    std::function<int()> getI;
    std::function<void(int)> setI;
    std::wstring button;
    bool danger = false;
    std::function<void()> click;
    std::function<std::wstring()> value;
    int tileKind = 0;                 // 0 appearance, 1 wallpaper
    std::function<bool()> enabled;
    Spring anim;                      // toggle knob
    bool animInit = false;
    // filled while drawing (layer coordinates)
    D2D1_RECT_F r{}, ctl{};
    std::vector<D2D1_RECT_F> parts;
    bool isEnabled() const { return !enabled || enabled(); }
};

struct SSection {
    std::wstring title, footer;
    std::vector<SRow> rows;
};

struct SPage {
    std::wstring id, title;
    int icon = 0;
    uint32_t color = 0x8E8E93;
    bool gapBefore = false;
    std::vector<SSection> sections;
};

static std::wstring WindowsVersionText() {
    auto reg = [](const wchar_t* name) {
        wchar_t buf[128] = {};
        DWORD sz = sizeof(buf);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ, nullptr, buf, &sz);
        return std::wstring(buf);
    };
    std::wstring prod = reg(L"ProductName"), disp = reg(L"DisplayVersion"), build = reg(L"CurrentBuild");
    DWORD ubr = 0, sz = sizeof(ubr);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &sz);
    if (_wtoi(build.c_str()) >= 22000) {
        size_t p = prod.find(L"Windows 10");
        if (p != std::wstring::npos) prod.replace(p, 10, L"Windows 11");
    }
    std::wstring r = prod;
    if (!disp.empty()) r += L" " + disp;
    if (!build.empty()) r += L" (Build " + build + L"." + std::to_wstring(ubr) + L")";
    return r;
}

static std::wstring ComputerName() {
    wchar_t buf[256] = {};
    DWORD n = 256;
    GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &n);
    return buf;
}

// ---- The window -------------------------------------------------------------------
class SettingsApp : public Layer {
public:
    std::vector<SPage> pages;
    int page = 0;
    TextField field;
    bool searchFocus = false;
    float scroll = 0, contentH = 0;
    int hoverSide = -1;
    bool hoverLights = false;
    int pressLight = -1;
    SRow* dragRow = nullptr;
    SRow* pressRow = nullptr;
    int pressPart = -1;
    PopupMenu menu;
    KeyFile ini;
    int deskIcon = 48;
    bool deskVisible = true, deskOk = false;
    std::vector<D2D1_RECT_F> sideRects;     // per visible page
    std::vector<int> sideIndex;
    D2D1_RECT_F searchRect{}, headerRect{};

    float M() const { return S(40); }                     // room for the shadow
    D2D1_RECT_F win() const { return RectF(M(), M(), S(790), S(600)); }
    D2D1_RECT_F side() const { auto w = win(); return D2D1::RectF(w.left + S(8), w.top + S(8), w.left + S(8) + S(218), w.bottom - S(8)); }
    D2D1_RECT_F body() const { auto w = win(); auto sb = side(); return D2D1::RectF(sb.right + S(18), w.top + S(54), w.right - S(22), w.bottom - S(6)); }
    float winRadius() const { return S(18); }

    bool open(const std::wstring& pageId) {
        if (!hwnd) {
            if (!create(L"QuasarOS-Einstellungen", true, false, false)) return false;
            makeAppWindow();
            SetWindowTextW(hwnd, T(L"QuasarOS-Einstellungen", L"QuasarOS Settings"));
            HICON iconBig = sys::MakeLogoIcon(GetSystemMetrics(SM_CXICON)), iconSmall = sys::MakeLogoIcon(GetSystemMetrics(SM_CXSMICON));
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)iconBig);
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)iconSmall);
            RECT m = g.monitor;
            int W = (int)(S(790) + 2 * M()), H = (int)(S(600) + 2 * M());
            setBounds(m.left + (m.right - m.left - W) / 2, m.top + std::max(0, (int)((m.bottom - m.top - H) / 2) - Si(20)), W, H);
            setHitRegion({{win(), winRadius()}});
        }
        ini = KeyFile();
        ini.load(SettingsPath());
        build();
        if (!pageId.empty())
            for (int i = 0; i < (int)pages.size(); ++i)
                if (pages[i].id == pageId) { page = i; scroll = 0; }
        if (page >= 0 && page < (int)pages.size() && pages[page].id == L"ai") AiRefreshStatus([this] { invalidate(); });
        if (std::find(shell.layers.begin(), shell.layers.end(), (Layer*)this) == shell.layers.end()) shell.add(this);
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        show(true, true);
        apps::ForceForeground(hwnd);
        refreshDesk();
        invalidate();
        RefreshDock();
        return true;
    }

    void hide() {
        menu.close();
        KillTimer(hwnd, 1);   // caret blink
        show(false);
        searchFocus = false;
        RefreshDock();
    }

    void refreshDesk() {
        desk::QueryState([this](int size, bool vis, bool ok) {
            deskIcon = size; deskVisible = vis; deskOk = ok;
            invalidate();
        });
    }

    // ---- settings.ini access ----
    int geti(const wchar_t* k, int def) const { return ini.geti(k, def); }
    void seti(const wchar_t* k, int v) {
        ini.seti(k, v);
        KeyFile f;
        f.load(SettingsPath());
        f.seti(k, v);
        f.save(SettingsPath());
        ApplySettingChange(k);
        invalidate();
    }
    SRow toggle(const std::wstring& label, const wchar_t* key, int def, const std::wstring& sub = L"") {
        SRow r;
        r.kind = SRow::Toggle;
        r.label = label;
        r.sub = sub;
        r.getB = [this, key, def] { return geti(key, def) != 0; };
        r.setB = [this, key](bool v) { seti(key, v ? 1 : 0); };
        return r;
    }
    SRow slider(const std::wstring& label, float* v, float lo, float hi, const wchar_t* fmt = L"%.2f") {
        SRow r;
        r.kind = SRow::Slider;
        r.label = label;
        r.lo = lo; r.hi = hi; r.fmt = fmt;
        r.getF = [v] { return *v; };
        r.setF = [v](float x) {
            *v = x;
            for (Layer* l : shell.layers) l->invalidate();
        };
        r.commit = [] { glassParams.save(); };
        return r;
    }
    SRow info(const std::wstring& label, std::function<std::wstring()> value) {
        SRow r;
        r.kind = SRow::Info;
        r.label = label;
        r.value = std::move(value);
        return r;
    }
    SRow button(const std::wstring& label, const std::wstring& text, std::function<void()> f, const std::wstring& sub = L"") {
        SRow r;
        r.kind = SRow::Button;
        r.label = label;
        r.sub = sub;
        r.button = text;
        r.click = std::move(f);
        return r;
    }

    void build() {
        dragRow = nullptr;
        pressRow = nullptr;
        pages.clear();
        GlassParams& gp = glassParams;
        // General
        {
            SPage p{L"general", T(L"Allgemein", L"General"), icGeneral, 0x8E8E93};
            SSection about{T(L"Info", L"About")};
            about.rows.push_back(info(L"QuasarOS", [] { return std::wstring(T(L"Version ", L"Version ")) + kVersion; }));
            static std::wstring winText = WindowsVersionText();
            static std::wstring pcName = ComputerName();
            about.rows.push_back(info(L"Windows", [] { return winText; }));
            about.rows.push_back(info(T(L"Gerätename", L"Computer name"), [] { return pcName; }));
            p.sections.push_back(about);
            SSection lang;   // UI language (i18n.cpp), applied at once
            lang.rows.push_back(button(T(L"Sprache", L"Language"), std::wstring(LangNativeName(g.lang)) + L"  \u2304", [this] { openLanguageMenu(); }));
            p.sections.push_back(lang);
            SSection start{T(L"Start", L"Startup")};
            SRow as;
            as.kind = SRow::Toggle;
            as.label = T(L"Bei der Anmeldung starten", L"Open at login");
            as.sub = T(L"QuasarOS startet automatisch, wenn du dich bei Windows anmeldest.", L"QuasarOS starts when you sign in to Windows.");
            as.getB = [] { return g.autostart; };   // cached: drawing must not ask Task Scheduler
            as.setB = [this](bool v) { SetAutostart(v); invalidate(); };
            start.rows.push_back(as);
            start.rows.push_back(toggle(T(L"Win-Taste öffnet Apps", L"Win key opens Apps"), L"winkey", 1,
                                        T(L"Sonst öffnet die Win-Taste das Windows-Startmenü.", L"Otherwise the Win key opens the Windows Start menu.")));
            p.sections.push_back(start);
            SSection upd{T(L"Softwareupdate", L"Software Update")};
            upd.rows.push_back(toggle(T(L"Automatisch nach Updates suchen", L"Check for updates automatically"), L"updateCheck", 1,
                                      T(L"Eine neue Version zeigt QuasarOS oben rechts an.", L"QuasarOS shows a new version at the top right.")));
            upd.rows.push_back(button(T(L"Nach Updates suchen", L"Check for Updates"), T(L"Jetzt suchen", L"Check Now"), [] { CheckForUpdates(true); }));
            p.sections.push_back(upd);
            SSection snd{T(L"Ton", L"Sound")};
            snd.rows.push_back(toggle(T(L"Toneffekte der Oberfläche", L"Play user interface sound effects"), L"uiSounds", 1,
                                      T(L"Ein leises Klicken bei der Lautstärke, ein Auslöser beim Bildschirmfoto und ein Puff im Dock.",
                                        L"A soft click for the volume, a shutter for screenshots and a poof in the Dock.")));
            p.sections.push_back(snd);
            SSection acc{T(L"QuasarOS-Account", L"QuasarOS Account"),
                         T(L"Einstellungen, Dock, Widgets, Notizen, Erinnerungen und Kalender auf allen deinen PCs, Ende-zu-Ende verschlüsselt.",
                           L"Settings, Dock, widgets, notes, reminders and calendars on all your PCs, end-to-end encrypted.")};
            {
                account::Start();
                std::wstring e = account::Email();
                acc.rows.push_back(button(e.empty() ? T(L"Nicht angemeldet", L"Not signed in") : e,
                                          e.empty() ? T(L"Anmelden …", L"Sign In…") : T(L"Öffnen …", L"Open…"), [] { qapps::Open(L"account"); }));
            }
            p.sections.push_back(acc);
            SSection bak{T(L"Sichern und übertragen", L"Back Up and Transfer"),
                         T(L"Eine Datei mit Einstellungen, Dock, Widgets, Notizen, Erinnerungen und Kalendern, zum Beispiel für einen anderen PC. Mit dem QuasarOS-Account geht das automatisch.",
                           L"One file with settings, Dock, widgets, notes, reminders and calendars, for example for another PC. With the QuasarOS Account this happens automatically.")};
            bak.rows.push_back(button(T(L"Sicherung", L"Backup"), T(L"Sichern …", L"Back Up…"), [this] { backup::ExportDialog(hwnd); }));
            bak.rows.push_back(button(T(L"Aus einer Sicherung", L"From a backup"), T(L"Wiederherstellen …", L"Restore…"), [this] { backup::ImportDialog(hwnd); }));
            p.sections.push_back(bak);
            SSection more;
            more.rows.push_back(button(T(L"Einrichtungsassistent", L"Setup Assistant"), T(L"Öffnen …", L"Open…"), [] { CloseSettings(); setup::Show(true); }));
            more.rows.push_back(button(T(L"Windows-Einstellungen", L"Windows Settings"), T(L"Öffnen …", L"Open…"), [] { apps::Open(L"ms-settings:"); }));
            SRow quit = button(T(L"QuasarOS beenden", L"Quit QuasarOS"), T(L"Beenden", L"Quit"), [] { QuitQuasar(); },
                               T(L"Windows sieht danach wieder genau so aus wie vorher.", L"Windows looks exactly as before afterwards."));
            quit.danger = true;
            quit.enabled = [] { return g.shellRunning; };
            more.rows.push_back(quit);
            p.sections.push_back(more);
            pages.push_back(p);
        }
        // Appearance
        {
            SPage p{L"appearance", T(L"Erscheinungsbild", L"Appearance"), icAppearance, 0x1D1D1F};
            SSection s;
            SRow tiles;
            tiles.kind = SRow::Tiles;
            tiles.tileKind = 0;
            tiles.label = T(L"Erscheinungsbild", L"Appearance");
            tiles.options = {T(L"Hell", L"Light"), T(L"Dunkel", L"Dark")};
            tiles.getI = [] { return g.dark ? 1 : 0; };
            tiles.setI = [this](int i) {
                bool d = i == 1;
                if (d == g.dark) return;
                SetSystemDarkMode(d);
                g.dark = d;
                ClearIconCache();
                for (Layer* l : shell.layers) l->invalidate();
            };
            s.rows.push_back(tiles);
            SRow acc;
            acc.kind = SRow::Accent;
            acc.label = T(L"Akzentfarbe", L"Accent colour");
            acc.getI = [] { return g.accent; };
            acc.setI = [this](int i) { seti(L"accent", i); };
            s.rows.push_back(acc);
            s.rows.push_back(button(T(L"Symbole und Widgets", L"Icons and widgets"), T(L"Anpassen …", L"Customize…"), [] { style::ShowCustomize(); },
                                    T(L"Standard, Dunkel, Klar oder Getönt, mit eigener Farbe; auch Hell, Dunkel oder Auto.",
                                      L"Default, Dark, Clear or Tinted, in your own colour; also Light, Dark or Auto.")));
            p.sections.push_back(s);
            SSection w{T(L"Fenster", L"Windows")};
            w.rows.push_back(toggle(T(L"Mac-Titelleisten und Ampeln", L"Mac title bars and traffic lights"), L"titlebars", 1,
                                    T(L"Ersetzt – □ × durch Rot, Gelb und Grün, auch in Explorer, Chrome und Co.",
                                      L"Replaces – □ × with red, yellow and green, also in Explorer, Chrome and others.")));
            {
                SRow green = toggle(T(L"Grüner Knopf: Vollbild", L"Green button: full screen"), L"greenFullScreen", 1,
                                    T(L"Wie am Mac; Dock und Menüleiste erscheinen am Bildschirmrand. Mit Alt-Klick vergrößert er wie unter Windows. Bleibt der Zeiger auf dem Knopf, erscheint das Menü zum Anordnen.",
                                      L"Like on the Mac; the Dock and menu bar appear at the screen edge. Alt-click maximises like Windows. Resting the pointer on it shows the arrange menu."));
                green.enabled = [this] { return geti(L"titlebars", 1) != 0; };
                w.rows.push_back(green);
            }
            w.rows.push_back(toggle(T(L"Mac-App-Umschalter", L"Mac app switcher"), L"macAltTab", 1,
                                    T(L"Alt + Tab zeigt die Apps als Symbole; Alt + ^ wechselt zwischen den Fenstern einer App.",
                                      L"Alt + Tab shows the apps as icons; Alt + ` switches between the windows of an app.")));
            w.rows.push_back(toggle(T(L"Mac-Mauszeiger", L"Mac pointers"), L"cursors", 1));
            w.rows.push_back(toggle(T(L"In Bildschirmfotos und Aufnahmen zeigen", L"Show in screenshots and recordings"), L"captureVisible", 1,
                                    T(L"QuasarOS erscheint in OBS, Snipping Tool und beim Bildschirm teilen.",
                                      L"QuasarOS appears in OBS, Snipping Tool and screen sharing.")));
            p.sections.push_back(w);
            pages.push_back(p);
        }
        // Liquid Glass
        {
            SPage p{L"glass", L"Liquid Glass", icGlass, 0x32ADE6};
            SSection s{T(L"Glas", L"Glass"), T(L"Änderungen siehst du sofort an Dock, Menüs und Kontrollzentrum.",
                                                 L"Changes show up right away in the Dock, menus and Control Center.")};
            s.rows.push_back(slider(T(L"Lichtbrechung", L"Refraction"), &gp.refraction, 0, 3));
            s.rows.push_back(slider(T(L"Randbreite", L"Bezel"), &gp.bezel, 2, 40, L"%.0f"));
            s.rows.push_back(slider(T(L"Farbtrennung", L"Dispersion"), &gp.dispersion, 0, 1));
            s.rows.push_back(slider(T(L"Glanz", L"Specular"), &gp.specular, 0, 1.5f));
            s.rows.push_back(slider(T(L"Tönung", L"Tint"), &gp.tint, 0, 0.9f));
            s.rows.push_back(slider(T(L"Sättigung", L"Saturation"), &gp.saturation, 0.5f, 2.5f));
            s.rows.push_back(slider(T(L"Unschärfe Dock", L"Dock blur"), &gp.blur, 0, 20, L"%.1f"));
            s.rows.push_back(slider(T(L"Unschärfe Menüs", L"Menu blur"), &gp.frost, 0, 20, L"%.1f"));
            p.sections.push_back(s);
            SSection l{T(L"Licht und Schatten", L"Light and shadow")};
            l.rows.push_back(slider(T(L"Schatten", L"Shadow"), &gp.shadow, 0, 0.6f));
            l.rows.push_back(slider(T(L"Schattenweite", L"Shadow radius"), &gp.shadowRadius, 0, 60, L"%.0f"));
            l.rows.push_back(slider(T(L"Lichtwinkel", L"Light angle"), &gp.lightAngle, -180, 180, L"%.0f°"));
            l.rows.push_back(slider(T(L"Verschmelzen", L"Morph radius"), &gp.smooth, 0, 40, L"%.0f"));
            p.sections.push_back(l);
            SSection lv{T(L"Hintergrund", L"Background")};
            lv.rows.push_back(toggle(T(L"Fenster hinter dem Glas zeigen", L"Show windows behind the glass"), L"glassLive", 1,
                                     T(L"Dock, Menüleiste und Menüs zeigen live, was dahinter liegt, auch Fenster. Aus: nur das Hintergrundbild, etwas weniger Grafikleistung.",
                                       L"The Dock, menu bar and menus show live what is behind them, windows included. Off: only the wallpaper, a little less graphics load.")));
            p.sections.push_back(lv);
            SSection r;
            r.rows.push_back(button(T(L"Glas-Einstellungen", L"Glass settings"), T(L"Standard wiederherstellen", L"Restore Defaults"), [] {
                glassParams = GlassParams();
                glassParams.save();
                for (Layer* l : shell.layers) l->invalidate();
            }));
            p.sections.push_back(r);
            pages.push_back(p);
        }
        // Desktop & Dock
        {
            SPage p{L"desktop", T(L"Schreibtisch & Dock", L"Desktop & Dock"), icDock, 0x1D1D1F, true};
            SSection d{T(L"Schreibtisch", L"Desktop"), T(L"Mit Alt + Rechtsklick erscheint jederzeit das Windows-Menü.",
                                                         L"Alt + right click always shows the Windows menu.")};
            d.rows.push_back(toggle(T(L"Mac-Schreibtisch", L"Mac desktop"), L"macDesktop", 1,
                                    T(L"Ordner und Dateien im Mac-Look, Widgets, Stapel, Ziehen und Ablegen. Aus: die Symbole von Windows.",
                                      L"Folders and files in the Mac look, widgets, stacks, drag and drop. Off: the Windows icons.")));
            {
                SRow stk = toggle(T(L"Stapel verwenden", L"Use Stacks"), L"deskStacks", 0,
                                  T(L"Sortiert die Dateien auf dem Schreibtisch nach Art in Stapel; ein Klick öffnet einen Stapel.",
                                    L"Sorts the files on the desktop by kind into stacks; a click opens a stack."));
                stk.enabled = [this] { return geti(L"macDesktop", 1) != 0; };
                d.rows.push_back(stk);
                SRow wg = button(T(L"Widgets", L"Widgets"), T(L"Bearbeiten …", L"Edit…"), [] { ShowDesktopWidgetsGallery(); },
                                 T(L"Oder Rechtsklick auf den Schreibtisch: „Widgets bearbeiten …“", L"Or right-click the desktop: “Edit Widgets…”"));
                wg.enabled = [this] { return geti(L"macDesktop", 1) != 0; };
                d.rows.push_back(wg);
                SRow only = toggle(T(L"Schreibtisch nur in DesktopAppy", L"Desktop only in DesktopAppy"), L"deskAppy", 0,
                                   T(L"Der Schreibtisch zeigt nur Hintergrundbild und Widgets; Dateien, Ordner und Apps liegen im Fenster DesktopAppy. Verschoben wird nichts.",
                                     L"The desktop shows only the wallpaper and widgets; files, folders and apps are in the DesktopAppy window. Nothing is moved."));
                only.enabled = [this] { return geti(L"macDesktop", 1) != 0; };
                d.rows.push_back(only);
                d.rows.push_back(toggle(T(L"DesktopAppy im Dock", L"DesktopAppy in the Dock"), L"appyDock", 1));
            }
            d.rows.push_back(toggle(T(L"Mac-Rechtsklickmenü", L"Mac context menu"), L"deskmenu", 1));
            SRow size;
            size.kind = SRow::Choice;
            size.label = T(L"Symbolgröße", L"Icon size");
            size.options = {T(L"Klein", L"Small"), T(L"Mittel", L"Medium"), T(L"Groß", L"Large")};
            size.getI = [this] { return deskIcon <= 40 ? 0 : deskIcon <= 72 ? 1 : 2; };
            size.setI = [this](int i) {
                const int px[3] = {32, 48, 96};
                deskIcon = px[i];
                desk::SetIconSize(px[i]);
                invalidate();
            };
            size.enabled = [this] { return deskOk && geti(L"macDesktop", 1) == 0; };
            d.rows.push_back(size);
            SRow vis;
            vis.kind = SRow::Toggle;
            vis.label = T(L"Symbole auf dem Schreibtisch", L"Show icons on the desktop");
            vis.getB = [this] { return deskVisible; };
            vis.setB = [this](bool v) { deskVisible = v; desk::SetIconsVisible(v); invalidate(); };
            vis.enabled = [this] { return deskOk && geti(L"macDesktop", 1) == 0; };
            d.rows.push_back(vis);
            p.sections.push_back(d);
            SSection fm{T(L"Dateimanager", L"File manager"),
                        T(L"„Dateien“ ist der QuasarOS-Dateimanager: Explorer-Aufbau, macOS-Farben und -Symbole.",
                          L"“Files” is the QuasarOS file manager: Explorer layout, macOS colours and icons.")};
            SRow fmOn = toggle(T(L"„Dateien“ verwenden", L"Use “Files”"), L"filemanager", 1,
                               T(L"Dock, Downloads und Ordner auf dem Schreibtisch öffnen sich in „Dateien“.",
                                 L"The Dock, Downloads and desktop folders open in “Files”."));
            fmOn.enabled = [] { return !apps::FilesExe().empty(); };
            fm.rows.push_back(fmOn);
            SRow redirect = toggle(T(L"Explorer-Fenster ersetzen", L"Replace Explorer windows"), L"filesRedirect", 1,
                                   T(L"Neue Explorer-Fenster für normale Ordner öffnen sich in „Dateien“. Papierkorb, Systemsteuerung und Netzwerk bleiben im Explorer.",
                                     L"New Explorer windows for normal folders open in “Files”. Recycle Bin, Control Panel and network stay in Explorer."));
            redirect.enabled = [this] { return !apps::FilesExe().empty() && geti(L"filemanager", 1) != 0; };
            fm.rows.push_back(redirect);
            p.sections.push_back(fm);
            SSection k{T(L"Dock", L"Dock")};   // Chinese: 程序坞
            k.rows.push_back(toggle(T(L"Vergrößerung", L"Magnification"), L"dockMagnify", 1,
                                    T(L"Symbole unter dem Zeiger werden größer.", L"Icons under the pointer get bigger.")));
            {
                SRow mz;
                mz.kind = SRow::Slider;
                mz.label = T(L"Stärke der Vergrößerung", L"Magnification size");
                mz.lo = 1.2f; mz.hi = 2.2f; mz.fmt = L"%.1f×";
                mz.getF = [this] { return geti(L"dockMagnifySize", 165) / 100.0f; };
                mz.setF = [this](float x) { seti(L"dockMagnifySize", (int)std::lround(x * 100)); };
                mz.enabled = [this] { return geti(L"dockMagnify", 1) != 0; };
                k.rows.push_back(mz);
            }
            k.rows.push_back(toggle(T(L"Öffnen von Apps animieren", L"Animate opening applications"), L"dockBounce", 1));
            k.rows.push_back(toggle(T(L"Zeiger durch Schütteln finden", L"Shake mouse pointer to locate"), L"shakeCursor", 1));
            k.rows.push_back(toggle(T(L"Fenster-Animationen", L"Window animations"), L"windowAnimations", 1,
                                    T(L"Genie beim Minimieren ins Dock, Zoom beim Öffnen, Schreibtisch zeigen mit Win+D.",
                                      L"Genie when minimising into the Dock, zoom when opening, Show Desktop with Win+D.")));
            k.rows.push_back(toggle(T(L"Anzeige für geöffnete Apps einblenden", L"Show indicators for open applications"), L"dockDots", 1));
            k.rows.push_back(toggle(T(L"Zuletzt benutzte Apps im Dock zeigen", L"Show recent apps in Dock"), L"dockRecents", 1,
                                    T(L"Bis zu drei zuletzt geschlossene Apps erscheinen hinter einer Trennlinie.", L"Up to three recently closed apps appear behind a divider.")));
            k.rows.push_back(toggle(T(L"Kennzeichen an App-Symbolen", L"Badges on app icons"), L"dockBadges", 1,
                                    T(L"Erinnerungen zeigt die Zahl der heute fälligen.", L"Reminders shows how many are due today.")));
            k.rows.push_back(toggle(T(L"Downloads als Stapel", L"Show Downloads as a stack"), L"downloadsStack", 1,
                                    T(L"Ein Klick auf Downloads zeigt die neuesten Dateien über dem Symbol.", L"A click on Downloads shows the newest files above the icon.")));
            p.sections.push_back(k);
            SSection hc{T(L"Aktive Ecken", L"Hot Corners"), T(L"Bleibt der Zeiger kurz in einer Bildschirmecke, startet die gewählte Aktion. Nicht in Spielen und Vollbild-Videos.",
                                                              L"When the pointer rests in a screen corner, the chosen action starts. Not in games and fullscreen videos.")};
            {
                const wchar_t* keys[4] = {L"corner.tl", L"corner.tr", L"corner.bl", L"corner.br"};
                std::wstring names[4] = {T(L"Oben links", L"Top left"), T(L"Oben rechts", L"Top right"), T(L"Unten links", L"Bottom left"), T(L"Unten rechts", L"Bottom right")};
                for (int i = 0; i < 4; ++i) {
                    const wchar_t* key = keys[i];
                    int def = i == 3 ? 3 : 0;
                    hc.rows.push_back(button(names[i], cornerName(geti(key, def)) + L"  \u2304", [this, key, def] { cornerMenu(key, def); }));
                }
            }
            p.sections.push_back(hc);
            pages.push_back(p);
        }
        // Menu bar
        {
            SPage p{L"menubar", T(L"Menüleiste", L"Menu Bar"), icMenuBar, 0x007AFF};
            SSection c{T(L"Uhr", L"Clock")};
            c.rows.push_back(toggle(T(L"Wochentag anzeigen", L"Show the day of the week"), L"clockWeekday", 1));
            c.rows.push_back(toggle(T(L"Datum anzeigen", L"Show date"), L"clockDate", 1));
            c.rows.push_back(toggle(T(L"Sekunden anzeigen", L"Display the time with seconds"), L"clockSeconds", 0));
            p.sections.push_back(c);
            SSection ex{T(L"Symbole", L"Icons"), T(L"Ein Klick auf die Uhr öffnet die Mitteilungszentrale.", L"A click on the clock opens Notification Center.")};
            ex.rows.push_back(toggle(T(L"Symbole von Apps", L"App icons"), L"menuExtras", 1,
                                     T(L"Die Symbole aus dem Infobereich der Taskleiste, etwa Discord, Steam oder OneDrive. Zu viele landen hinter »",
                                       L"The icons from the taskbar's notification area, such as Discord, Steam or OneDrive. Too many go behind »")));
            p.sections.push_back(ex);
            SSection bat{T(L"Batterie", L"Battery")};
            bat.rows.push_back(toggle(T(L"Prozent anzeigen", L"Show percentage"), L"batteryPercent", 1));
            {
                SRow ps;
                ps.kind = SRow::Choice;
                ps.label = T(L"Stromsparmodus", L"Low Power Mode");
                ps.sub = T(L"Weniger Bilder pro Sekunde für Animationen und Glas, damit die Batterie länger hält.",
                           L"Fewer frames per second for animations and glass, so the battery lasts longer.");
                ps.options = {T(L"Aus", L"Never"), T(L"Mit Batterie", L"On battery"), T(L"Immer", L"Always")};
                ps.getI = [this] { return std::clamp(geti(L"powerSave", 1), 0, 2); };
                ps.setI = [this](int i) { seti(L"powerSave", i); };
                bat.rows.push_back(ps);
            }
            p.sections.push_back(bat);
            pages.push_back(p);
        }
        // ---- QuasarOS 2.0: Dynamic Island ----
        {
            SPage p{L"island", T(L"Dynamic Island", L"Dynamic Island"), icIsland, 0x1D1D1F};
            auto islandOn = [this] { return geti(L"islandOn", 1) != 0; };
            SSection s{L"", T(L"Klick auf die Form öffnet die große Ansicht mit Steuerung. Esc oder ein Klick daneben schließt sie.",
                              L"Click the shape for the large view with controls. Esc or a click elsewhere closes it.")};
            s.rows.push_back(toggle(T(L"Dynamic Island", L"Dynamic Island"), L"islandOn", 1,
                                    T(L"Schwarze Form oben in der Mitte für Musik, Timer, Mitteilungen und mehr.",
                                      L"Black shape at the top centre for music, timers, notifications and more.")));
            SRow style;
            style.kind = SRow::Choice;
            style.label = T(L"Stil", L"Style");
            // islandStyle: 0 new island (iPhone 18 Pro), 1 MacBook notch, 2 classic island (iPhone 14 to 17 Pro)
            style.options = {T(L"Neue Island", L"New island"), T(L"Alte Island", L"Classic island"), T(L"MacBook-Notch", L"MacBook notch")};
            style.getI = [this] { int v = std::clamp(geti(L"islandStyle", 0), 0, 2); return v == 0 ? 0 : v == 2 ? 1 : 2; };
            style.setI = [this](int i) { seti(L"islandStyle", i == 0 ? 0 : i == 1 ? 2 : 1); };
            style.enabled = islandOn;
            s.rows.push_back(style);
            p.sections.push_back(s);
            SSection c{T(L"Anzeigen", L"Show")};
            auto item = [&](const wchar_t* de, const wchar_t* en, const wchar_t* key, const wchar_t* subDe = nullptr, const wchar_t* subEn = nullptr) {
                SRow r = toggle(T(de, en), key, 1, subDe ? std::wstring(T(subDe, subEn)) : std::wstring());
                r.enabled = islandOn;
                c.rows.push_back(r);
            };
            item(L"Musikwiedergabe", L"Now playing", L"islandMusic");
            item(L"Lautstärke und Helligkeit", L"Volume and brightness", L"islandVolume",
                 L"Die Lautstärketasten zeigen den Pegel hier statt im Windows-Fenster.", L"Volume keys show the level here instead of the Windows flyout.");
            item(L"Laden", L"Charging", L"islandBattery");
            item(L"Audiogeräte", L"Audio devices", L"islandAudio");
            item(L"Bildschirmfotos", L"Screenshots", L"islandShot");
            item(L"Kopieren in „Dateien“", L"Copying in Files", L"islandCopy");
            item(L"Timer und Stoppuhr", L"Timer and stopwatch", L"islandTimer");
            item(L"Mikrofon und Kamera", L"Microphone and camera", L"islandPrivacy");
            item(L"Feststelltaste und Fokus", L"Caps Lock and Focus", L"islandKeys");
            item(L"Mitteilungen", L"Notifications", L"islandNotify");
            SRow ban = toggle(T(L"Banner oben rechts", L"Banners at the top right"), L"islandBanners", 1);
            ban.enabled = [this] { return geti(L"islandOn", 1) != 0 && geti(L"islandNotify", 1) != 0; };
            c.rows.push_back(ban);
            p.sections.push_back(c);
            pages.push_back(p);
        }
        // Wallpaper
        {
            SPage p{L"wallpaper", T(L"Hintergrundbild", L"Wallpaper"), icWallpaper, 0x5AC8FA};
            SSection s{L"", T(L"Diashows und Windows-Blickpunkt bleiben unverändert.", L"Slideshows and Windows Spotlight are left alone.")};
            SRow tiles;
            tiles.kind = SRow::Tiles;
            tiles.tileKind = 1;
            tiles.label = T(L"Hintergrundbild", L"Wallpaper");
            // the QuasarOS pictures, then the picture Windows had
            tiles.options = {T(L"Kugeln", L"Spheres"), T(L"Blau", L"Blue"), T(L"Silber", L"Silver"), T(L"Blüte", L"Blossom"), T(L"Brücke", L"Bridge"), T(L"Prisma", L"Prism"), T(L"Azur", L"Azure"), L"Windows"};
            tiles.getI = [this] { return geti(L"wallpaper", 1) ? std::clamp(geti(L"wallpaperPick", 0), 0, sys::QuasarWallpaperCount() - 1) : sys::QuasarWallpaperCount(); };
            tiles.setI = [this](int i) {
                if (i >= sys::QuasarWallpaperCount()) { seti(L"wallpaper", 0); return; }
                bool on = geti(L"wallpaper", 1) != 0;
                seti(L"wallpaperPick", i);
                if (!on) seti(L"wallpaper", 1);
            };
            s.rows.push_back(tiles);
            SRow dyn = toggle(T(L"Dynamisch", L"Dynamic"), L"wallpaperDynamic", 0,
                              T(L"Das Licht des QuasarOS-Bilds folgt der Tageszeit: rosig am Morgen, golden am Abend, dunkelblau in der Nacht.",
                                L"The light of the QuasarOS picture follows the time of day: rosy in the morning, golden in the evening, dark blue at night."));
            dyn.enabled = [this] { return geti(L"wallpaper", 1) != 0; };
            s.rows.push_back(dyn);
            p.sections.push_back(s);
            SSection o;
            o.rows.push_back(button(T(L"Eigene Bilder", L"Own pictures"), T(L"Windows-Einstellungen …", L"Windows Settings…"),
                                    [] { apps::Open(L"ms-settings:personalization-background"); },
                                    T(L"Wähle dort ein Bild und stelle oben „Windows“ ein.", L"Pick a picture there and choose “Windows” above.")));
            p.sections.push_back(o);
            pages.push_back(p);
        }
        // Lock screen
        {
            SPage p{L"lockscreen", T(L"Sperrbildschirm", L"Lock Screen"), icLock, 0x1D1D1F};
            SSection s{L"", T(L"Uhr, Anmeldefeld und Startlogo gestaltet Windows selbst, die lassen sich nicht ändern.",
                              L"Windows draws the clock, the sign-in box and the boot logo itself; they cannot be changed.")};
            s.rows.push_back(toggle(T(L"QuasarOS-Bild auf dem Sperrbildschirm", L"QuasarOS picture on the lock screen"), L"lockscreen", 0,
                                    T(L"Für das Bild beim Hochfahren fragt Windows einmal nach Administratorrechten. Dieses Bild bleibt auch nach dem Beenden von QuasarOS, bis du die Option hier ausschaltest. Wenn vorher Windows-Blickpunkt lief, musst du es danach selbst wieder einschalten.",
                                      L"For the picture at startup Windows asks once for administrator rights. That picture stays after quitting QuasarOS until you switch this option off here. If Windows Spotlight was on before, you have to switch it back on yourself afterwards.")));
            p.sections.push_back(s);
            // StandBy (standby.cpp)
            SSection sb{L"StandBy", T(L"Nach einer Pause zeigt der Bildschirm eine Uhr, Widgets, Fotos, Musik, eine Weltuhr oder den Kalender. Pfeiltasten oder Mausrad wechseln die Seite, jede andere Taste, ein Klick oder die Maus beendet StandBy, ein Rechtsklick öffnet den Editor. Nicht über Vollbild-Apps, Spielen und Videos.",
                                      L"After a pause the screen shows a clock, widgets, photos, music, a world clock or the calendar. Arrow keys or the mouse wheel switch the page; any other key, a click or the mouse ends StandBy, a right click opens the editor. Not over full-screen apps, games and videos.")};
            sb.rows.push_back(toggle(L"StandBy", L"standby", 1));
            {
                static const int mins[] = {2, 5, 10, 15, 30};
                SRow r;
                r.kind = SRow::Choice;
                r.label = T(L"Nach", L"After");
                r.options = {L"2 min", L"5 min", L"10 min", L"15 min", L"30 min"};
                r.getI = [this] { int v = geti(L"standbyMin", 5), best = 0; for (int i = 0; i < 5; ++i) if (std::abs(mins[i] - v) < std::abs(mins[best] - v)) best = i; return best; };
                r.setI = [this](int i) { seti(L"standbyMin", mins[i]); };
                r.enabled = [this] { return geti(L"standby", 1) != 0; };
                sb.rows.push_back(r);
            }
            sb.rows.push_back(button(T(L"Aussehen", L"Look"), T(L"StandBy gestalten …", L"Design StandBy…"), [] { CloseSettings(); standby::ShowEditor(); },
                                     T(L"Uhr, Schrift, Farben, Hintergrund, Anordnung, Animationen, Seiten und Nacht. Auch per Rechtsklick in StandBy.",
                                       L"Clock, font, colours, background, layout, animations, pages and night. Also by right-clicking in StandBy.")));
            sb.rows.push_back(button(T(L"Vorschau", L"Preview"), T(L"StandBy zeigen", L"Show StandBy"), [] { CloseSettings(); standby::ShowNow(); }));
            p.sections.push_back(sb);
            pages.push_back(p);
        }
        // Keyboard
        {
            SPage p{L"keyboard", T(L"Tastatur", L"Keyboard"), icKeyboard, 0x8E8E93, true};
            SSection s{T(L"Tastenkürzel", L"Keyboard Shortcuts")};
            auto sc = [&](const wchar_t* de, const wchar_t* en, const wchar_t* keys) {
                std::wstring k = keys;
                s.rows.push_back(info(T(de, en), [k] { return k; }));
            };
            sc(L"Apps", L"Apps", L"Win");
            sc(L"Spotlight", L"Spotlight", T(L"Alt + Leertaste", L"Alt + Space"));
            sc(L"Mission Control", L"Mission Control", L"Win + Tab");
            sc(L"Bildschirmfoto", L"Screenshot", L"Win + Shift + 3");
            sc(L"Bildschirmfoto von einem Bereich", L"Screenshot of an area", L"Win + Shift + 4");
            sc(L"Windows-Menü auf dem Schreibtisch", L"Windows menu on the desktop", T(L"Alt + Rechtsklick", L"Alt + right click"));
            sc(L"QuasarOS sofort beenden", L"Quit QuasarOS at once", T(L"Strg + Alt + Shift + Q", L"Ctrl + Alt + Shift + Q"));
            sc(L"Schreibwerkzeuge", L"Writing Tools", T(L"Strg + Alt + W", L"Ctrl + Alt + W"));
            sc(L"Quasar-Assistent", L"Quasar assistant", T(L"Strg zweimal drücken", L"Press Ctrl twice"));
            sc(L"Mit Quasar sprechen", L"Talk to Quasar", T(L"Strg zweimal drücken und halten", L"Press Ctrl twice and hold"));
            sc(L"App wechseln", L"Switch apps", L"Alt + Tab");
            sc(L"Fenster einer App wechseln", L"Switch windows of an app", T(L"Alt + ^", L"Alt + `"));
            p.sections.push_back(s);
            SSection t;
            t.rows.push_back(toggle(T(L"Win-Taste öffnet Apps", L"Win key opens Apps"), L"winkey", 1));
            t.rows.push_back(toggle(T(L"Quick Look in Explorer", L"Quick Look in Explorer"), L"quickLook", 1,
                                    T(L"Die Leertaste zeigt die ausgewählte Datei, ohne sie zu öffnen (auf dem Schreibtisch und in DesktopAppy immer).",
                                      L"The space bar shows the selected file without opening it (always on the desktop and in DesktopAppy).")));
            t.rows.push_back(toggle(T(L"Emojis mit Strg + Win + Leertaste", L"Emoji with Ctrl + Win + Space"), L"emojiKey", 1));
            p.sections.push_back(t);
            SSection cb{T(L"Zwischenablage", L"Clipboard"), T(L"Spotlight zeigt beim Öffnen, was du zuletzt kopiert hast. Der Verlauf liegt nur im Arbeitsspeicher und verschwindet beim Beenden; Kopien aus Passwort-Managern werden übersprungen.",
                                                             L"Spotlight shows what you copied lately when it opens. The history stays in memory only and is gone when QuasarOS quits; copies from password managers are skipped.")};
            cb.rows.push_back(toggle(T(L"Verlauf der Zwischenablage", L"Clipboard history"), L"clipHistory", 1));
            cb.rows.push_back(button(T(L"Verlauf", L"History"), T(L"Löschen", L"Clear"), [] { clip::Clear(); }));
            p.sections.push_back(cb);
            pages.push_back(p);
        }
        // Quasar Intelligence (ai.h): local AI through Ollama
        {
            SPage p{L"ai", L"Quasar Intelligence", icAI, 0x5E5CE6};
            SSection s{L"", T(L"Läuft komplett auf diesem PC mit Ollama. Nichts wird ins Internet gesendet.",
                              L"Runs entirely on this PC with Ollama. Nothing is sent to the internet.")};
            s.rows.push_back(toggle(L"Quasar Intelligence", L"aiEnabled", 1,
                                    T(L"Schreibwerkzeuge, Assistent und „Quasar fragen“ in Spotlight.",
                                      L"Writing Tools, the assistant and Ask Quasar in Spotlight.")));
            p.sections.push_back(s);
            SRow auto_ = button(T(L"Alles einrichten", L"Set up everything"), T(L"Einrichten", L"Set up"), [] { AiSetupStart(); },
                                T(L"Ollama, Quasar-1.0 und die Stimme, passend zu diesem PC.", L"Ollama, Quasar-1.0 and the voice, sized for this PC."));
            auto_.enabled = [] { return !AiSetupRunning(); };
            SSection mo{T(L"Modell", L"Model")};
            mo.rows.push_back(auto_);
            mo.rows.push_back(info(T(L"Modell", L"Model"), [] { return AiModel(); }));
            SRow pick = button(T(L"Anderes Modell", L"Other model"), T(L"Wählen …", L"Choose…"), [this] { aiModelMenu(); });
            pick.enabled = [] { return AiGetStatus().running; };
            mo.rows.push_back(pick);
            mo.rows.push_back(info(L"Ollama", [] {
                AiStatus st = AiGetStatus();
                if (!st.checked) return std::wstring(T(L"Wird geprüft …", L"Checking…"));
                if (!st.running) return std::wstring(T(L"Läuft nicht", L"Not running"));
                return std::wstring(T(L"Läuft", L"Running")) + (st.version.empty() ? L"" : L" (" + st.version + L")");
            }));
            mo.rows.push_back(info(T(L"Modellstatus", L"Model status"), [] {
                if (AiPulling()) {
                    float pr = AiPullProgress();
                    wchar_t b[32] = L"";
                    if (pr >= 0) swprintf_s(b, L" (%.0f %%)", pr * 100);
                    return AiPullText() + b;
                }
                AiStatus st = AiGetStatus();
                if (!st.checked || !st.running) return std::wstring(L"–");
                return std::wstring(st.hasModel ? T(L"Geladen", L"Installed") : T(L"Nicht geladen", L"Not downloaded"));
            }));
            SRow dl = button(T(L"Modell laden", L"Download model"), T(L"Laden", L"Download"), [this] {
                AiPullModel([this] { invalidate(); });
                invalidate();
            }, T(L"Einmalig, etwa 800 MB.", L"Once, about 800 MB."));
            dl.enabled = [] { AiStatus st = AiGetStatus(); return st.running && !st.hasModel && !AiPulling(); };
            mo.rows.push_back(dl);
            SRow get = button(T(L"Ollama fehlt?", L"No Ollama?"), T(L"ollama.com …", L"ollama.com…"), [] { apps::Open(L"https://ollama.com/download"); });
            get.enabled = [] { AiStatus st = AiGetStatus(); return st.checked && !st.running; };
            mo.rows.push_back(get);
            p.sections.push_back(mo);
            // Voice: Qwen3-TTS (natural, graphics card) or Piper (fast, processor), local workers (voice.h)
            SSection vo{T(L"Stimme", L"Voice"), T(L"Liest die Antworten des Assistenten vor, ganz auf diesem PC.",
                                                  L"Reads the assistant's answers aloud, entirely on this PC.")};
            vo.rows.push_back(toggle(T(L"Antworten vorlesen", L"Speak answers"), L"aiVoice", 1));
            vo.rows.push_back(info(T(L"Status", L"Status"), [] { return VoiceStatusText(); }));
            {
                std::wstring e = VoiceEngine();
                std::wstring name = e == L"piper" ? T(L"Schnell (Piper)", L"Fast (Piper)") : e == L"qwen" ? T(L"Natürlich (Qwen3-TTS)", L"Natural (Qwen3-TTS)") : T(L"Keine", L"None");
                SRow eng = button(T(L"Art", L"Kind"), name + L" \u2026", [this] { voiceEngineMenu(); },
                                  T(L"Natürlich klingt am besten und braucht die Grafikkarte; Schnell antwortet sofort und läuft auf dem Prozessor.",
                                    L"Natural sounds best and needs the graphics card; Fast answers at once and runs on the processor."));
                eng.enabled = [] { return VoiceNaturalAvailable() && VoiceFastAvailable(); };
                vo.rows.push_back(eng);
            }
            SRow spk = button(T(L"Stimme", L"Voice"), SettingS(L"voiceSpeaker", L"Ryan") + L" \u2026", [this] { voiceMenu(); });
            spk.enabled = [] { return VoiceEngine() == L"qwen"; };
            vo.rows.push_back(spk);
            SRow setup = button(T(L"Einrichten", L"Set up"), T(L"Anleitung …", L"Guide…"), [] {
                apps::Open(L"https://github.com/eronbubi/QuasarOS#stimme-voice");
            }, T(L"Oder oben „Alles einrichten“: richtet die passende Stimme für diesen PC ein.", L"Or \u201cSet up everything\u201d above: sets up the right voice for this PC."));
            setup.enabled = [] { return !VoiceAvailable(); };
            vo.rows.push_back(setup);
            p.sections.push_back(vo);
            SSection sp{T(L"Spracheingabe", L"Speech input"), T(L"Whisper erkennt Deutsch, Englisch und viele weitere Sprachen auf diesem PC. Das Mikrofon ist nur an, während du sprichst.",
                                                                L"Whisper recognises English, German and many other languages on this PC. The microphone is only on while you speak.")};
            sp.rows.push_back(info(T(L"Status", L"Status"), [] {
                return std::wstring(ear::Available() ? T(L"Bereit", L"Ready") : T(L"Nicht eingerichtet", L"Not set up"));
            }));
            {
                SRow set = button(T(L"Spracheingabe einrichten", L"Set up speech input"), T(L"Einrichten", L"Set up"), [] { AiSetupStart(); },
                                  T(L"Lädt whisper.cpp und das Whisper-Modell, etwa 190 MB.", L"Downloads whisper.cpp and the Whisper model, about 190 MB."));
                set.enabled = [] { return !ear::Available() && !AiSetupRunning(); };
                sp.rows.push_back(set);
            }
            p.sections.push_back(sp);
            SSection k{T(L"Tastenkürzel", L"Keyboard Shortcuts")};
            k.rows.push_back(info(T(L"Schreibwerkzeuge", L"Writing Tools"), [] { return std::wstring(T(L"Strg + Alt + W", L"Ctrl + Alt + W")); }));
            k.rows.push_back(toggle(T(L"Assistent: Strg zweimal drücken", L"Assistant: press Ctrl twice"), L"aiCtrlTwice", 1,
                                    T(L"Nicht in Vollbild-Apps und Spielen.", L"Not in fullscreen apps and games.")));
            k.rows.push_back(info(T(L"Quasar fragen in Spotlight", L"Ask Quasar in Spotlight"), [] { return std::wstring(T(L"Tab", L"Tab")); }));
            p.sections.push_back(k);
            pages.push_back(p);
        }
        page = std::clamp(page, 0, (int)pages.size() - 1);
    }

    // Hot corners: one action per corner (shell.cpp, LoadCorners).
    static std::wstring cornerName(int a) {
        switch (a) {
        case 1: return L"Mission Control";
        case 2: return T(L"Apps", L"Apps");
        case 3: return T(L"Schreibtisch", L"Desktop");
        case 4: return L"Spotlight";
        case 5: return T(L"Mitteilungszentrale", L"Notification Center");
        case 6: return T(L"Bildschirm sperren", L"Lock Screen");
        case 7: return T(L"Quasar-Assistent", L"Quasar assistant");
        case 8: return L"DesktopAppy";
        case 9: return T(L"Schnelle Notiz", L"Quick Note");
        default: return L"–";
        }
    }
    void cornerMenu(const wchar_t* key, int def) {
        int cur = geti(key, def);
        std::vector<MenuItem> items;
        for (int a = 0; a <= 9; ++a) {
            MenuItem it;
            it.text = cornerName(a);
            it.checked = cur == a;
            std::wstring k = key;
            it.action = [this, k, a] { seti(k.c_str(), a); rebuildPending = true; invalidate(); };
            items.push_back(it);
        }
        POINT pt;
        GetCursorPos(&pt);
        menu.open(items, pt.x, pt.y);
    }

    // Voice kind: natural (Qwen3-TTS) or fast (Piper); only what is installed can be picked.
    void voiceEngineMenu() {
        std::wstring cur = VoiceEngine();
        std::vector<MenuItem> items;
        auto add = [&](const wchar_t* label, const wchar_t* value, bool there) {
            MenuItem it;
            it.text = label;
            it.checked = cur == value;
            it.disabled = !there;
            std::wstring v = value;
            it.action = [this, v] { SetSettingS(L"voiceEngine", v); VoiceStop(); rebuildPending = true; invalidate(); };
            items.push_back(it);
        };
        add(T(L"Natürlich (Qwen3-TTS)", L"Natural (Qwen3-TTS)"), L"qwen", VoiceNaturalAvailable());
        add(T(L"Schnell (Piper)", L"Fast (Piper)"), L"piper", VoiceFastAvailable());
        POINT pt;
        GetCursorPos(&pt);
        menu.open(items, pt.x, pt.y);
    }

    // Speaker picker of the Quasar Intelligence page (Qwen3-TTS CustomVoice speakers).
    void voiceMenu() {
        static const wchar_t* speakers[] = {L"Ryan", L"Aiden", L"Eric", L"Dylan", L"Serena", L"Vivian", L"Ono_Anna", L"Sohee", L"Uncle_Fu"};
        std::wstring cur = SettingS(L"voiceSpeaker", L"Ryan");
        std::vector<MenuItem> items;
        for (auto* sp : speakers) {
            MenuItem it;
            it.text = sp;
            it.checked = cur == sp;
            std::wstring v = sp;
            it.action = [this, v] { SetSettingS(L"voiceSpeaker", v); rebuildPending = true; invalidate(); };
            items.push_back(it);
        }
        POINT pt;
        GetCursorPos(&pt);
        menu.open(items, pt.x, pt.y);
    }

    // Model picker of the Quasar Intelligence page: installed Ollama models.
    void aiModelMenu() {
        AiStatus st = AiGetStatus();
        std::wstring cur = ToLower(AiModel());
        auto norm = [](std::wstring m) {
            m = ToLower(m);
            if (m.size() > 7 && m.compare(m.size() - 7, 7, L":latest") == 0) m.resize(m.size() - 7);
            return m;
        };
        std::vector<MenuItem> items;
        MenuItem def;
        def.text = std::wstring(kAiDefaultModel) + T(L" (Standard)", L" (default)");
        def.checked = norm(cur) == norm(kAiDefaultModel);
        def.action = [this] { AiSetModel(kAiDefaultModel); AiRefreshStatus([this] { invalidate(); }); invalidate(); };
        items.push_back(def);
        if (!st.models.empty()) items.push_back(MenuItem::Sep());
        for (auto& m : st.models) {
            if (norm(m) == norm(kAiDefaultModel)) continue;
            MenuItem it;
            it.text = m;
            it.checked = norm(m) == norm(cur);
            it.action = [this, m] { AiSetModel(m); AiRefreshStatus([this] { invalidate(); }); invalidate(); };
            items.push_back(it);
        }
        POINT pt;
        GetCursorPos(&pt);
        menu.open(items, pt.x, pt.y);
    }

    // ---- Language pop-up (General page) ----
    bool rebuildPending = false;

    void openLanguageMenu() {
        D2D1_RECT_F a{};
        std::wstring label = T(L"Sprache", L"Language");
        for (auto& s : pages[page].sections)
            for (auto& r : s.rows)
                if (r.kind == SRow::Button && r.label == label) a = r.ctl;
        std::vector<MenuItem> items;
        for (int i = 0; i < kLangCount; ++i) {
            MenuItem mi;
            mi.text = LangNativeName((Lang)i);
            mi.checked = (int)g.lang == i;
            mi.action = [this, i] { setLanguage((Lang)i); };
            items.push_back(mi);
        }
        if (IsRtl()) menu.open(std::move(items), x + (int)(w - a.left), y + (int)a.bottom + Si(4), nullptr, true);   // mirrored
        else menu.open(std::move(items), x + (int)a.left, y + (int)a.bottom + Si(4));
    }

    void setLanguage(Lang l) {
        if (l == g.lang) return;
        SetLanguage(l);
        SetSettingS(L"language", LangCode(l));
        ApplySettingChange(L"language");
        SetWindowTextW(hwnd, T(L"QuasarOS-Einstellungen", L"QuasarOS Settings"));
        rebuildPending = true;   // the pages are rebuilt in update(), not inside a row's callback
        invalidate();
    }

    // Pages matching the search text.
    std::vector<int> visiblePages() const {
        std::vector<int> out;
        std::wstring q = ToLower(field.text);
        for (int i = 0; i < (int)pages.size(); ++i) {
            if (q.empty()) { out.push_back(i); continue; }
            bool hit = ToLower(pages[i].title).find(q) != std::wstring::npos;
            for (auto& s : pages[i].sections)
                for (auto& r : s.rows) hit |= ToLower(r.label).find(q) != std::wstring::npos;
            if (hit) out.push_back(i);
        }
        return out;
    }

    // ---- Layer ----
    bool usesGlass() const override { return false; }

    bool animating() const override {
        if (page < 0 || page >= (int)pages.size()) return false;
        for (auto& s : pages[page].sections)
            for (auto& r : s.rows)
                if (r.kind == SRow::Toggle && r.animInit && !r.anim.settled()) return true;
        return false;
    }

    void update(float dt) override {
        if (rebuildPending) { rebuildPending = false; build(); invalidate(); }
        if (page < 0 || page >= (int)pages.size()) return;
        for (auto& s : pages[page].sections)
            for (auto& r : s.rows)
                if (r.kind == SRow::Toggle && r.animInit) r.anim.step(dt);
    }

    struct Pal {
        D2D1_COLOR_F win, border, side, group, groupBorder, sep, text, sub, off, track, seg, segSel, field, hover;
    };
    Pal pal() const {
        if (g.dark)
            return {Hex(0x1E1E1E), Rgba(1, 1, 1, 0.14f), Hex(0x2A2A2C), Hex(0x2A2A2C), Rgba(1, 1, 1, 0.05f), Rgba(1, 1, 1, 0.08f),
                    Hex(0xF5F5F7), Hex(0x98989D), Hex(0x48484A), Hex(0x48484A), Hex(0x3A3A3C), Hex(0x636366), Hex(0x3A3A3C),
                    Rgba(1, 1, 1, 0.06f)};
        return {Hex(0xFBFBFB), Rgba(0, 0, 0, 0.14f), Hex(0xEEEEF0), Hex(0xF1F1F3), Rgba(0, 0, 0, 0.05f), Rgba(0, 0, 0, 0.08f),
                Hex(0x1D1D1F), Hex(0x86868B), Hex(0xE0E0E5), Hex(0xD8D8DD), Hex(0xE4E4E8), Hex(0xFFFFFF), Hex(0xE4E4E8),
                Rgba(0, 0, 0, 0.05f)};
    }

    D2D1_POINT_2F lightCenter(int i) const {
        auto sb = side();
        return D2D1::Point2F(sb.left + S(16) + i * S(20), sb.top + S(17));
    }

    bool isActive() const { return GetForegroundWindow() == hwnd; }

    void drawShadow(ID2D1DeviceContext* dc) {
        auto w = win();
        const int n = 14;
        float base = g.dark ? 0.050f : 0.024f;
        for (int i = n; i >= 1; --i) {
            float t = (float)i / n;
            float grow = S(26) * t;
            D2D1_RECT_F r = Inflate(w, grow);
            r.top += S(12) * t; r.bottom += S(12) * t;
            dc->FillRoundedRectangle(RR(r, winRadius() + grow), Brush(dc, Rgba(0, 0, 0, base * (1.0f - t * 0.75f))));
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        // Arabic: the whole window is mirrored like macOS does it (sidebar and lights on the right).
        bool mirror = IsRtl();
        if (mirror) { dc->SetTransform(MirrorTransform((float)this->w)); SetTextMirror(true, (float)this->w); }
        Pal P = pal();
        auto w = win();
        drawShadow(dc);
        dc->FillRoundedRectangle(RR(w, winRadius()), Brush(dc, P.win));
        dc->DrawRoundedRectangle(RR(Inflate(w, -0.5f), winRadius()), Brush(dc, P.border), 1.0f);
        drawSidebar(dc, P);
        drawContent(dc, P);
        if (mirror) { SetTextMirror(false, 0); dc->SetTransform(D2D1::Matrix3x2F::Identity()); }
    }

    void drawSidebar(ID2D1DeviceContext* dc, const Pal& P) {
        auto sb = side();
        dc->FillRoundedRectangle(RR(sb, S(12)), Brush(dc, P.side));
        dc->DrawRoundedRectangle(RR(Inflate(sb, -0.5f), S(12)), Brush(dc, P.groupBorder), 1.0f);
        // Traffic lights (zoom is not available, like in System Settings)
        bool act = isActive();
        const uint32_t fill[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
        for (int i = 0; i < 3; ++i) {
            auto c = lightCenter(i);
            bool on = (act || hoverLights) && i < 2;
            D2D1_COLOR_F fc = on ? Hex(fill[i]) : (g.dark ? Hex(0x4C4C4E) : Hex(0xD6D6D8));
            if (pressLight == i) { fc.r *= 0.82f; fc.g *= 0.82f; fc.b *= 0.82f; }
            dc->FillEllipse(D2D1::Ellipse(c, S(6), S(6)), Brush(dc, fc));
            if (hoverLights && i == 0) {
                auto* b = Brush(dc, Rgba(0.3f, 0, 0, 0.62f));
                float k = S(2.6f);
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y - k), D2D1::Point2F(c.x + k, c.y + k), b, S(1.1f));
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y + k), D2D1::Point2F(c.x + k, c.y - k), b, S(1.1f));
            }
            if (hoverLights && i == 1)
                dc->DrawLine(D2D1::Point2F(c.x - S(3.2f), c.y), D2D1::Point2F(c.x + S(3.2f), c.y), Brush(dc, Rgba(0.45f, 0.25f, 0, 0.75f)), S(1.2f));
        }
        // Search field
        searchRect = D2D1::RectF(sb.left + S(10), sb.top + S(36), sb.right - S(10), sb.top + S(36) + S(28));
        dc->FillRoundedRectangle(RR(searchRect, S(8)), Brush(dc, P.field));
        if (searchFocus) dc->DrawRoundedRectangle(RR(Inflate(searchRect, S(1.5f)), S(9.5f)), Brush(dc, Accent(0.55f)), S(3));
        glyph::Search(dc, searchRect.left + S(14), (searchRect.top + searchRect.bottom) / 2, S(12), P.sub);
        D2D1_RECT_F tr = D2D1::RectF(searchRect.left + S(26), searchRect.top, searchRect.right - S(8), searchRect.bottom);
        if (field.text.empty() && !searchFocus) DrawText(dc, T(L"Suchen", L"Search"), Font(S(13)), tr, P.sub, true);
        else {
            DrawText(dc, field.text, Font(S(13)), tr, P.text, true);
            if (searchFocus && field.caretOn) {
                float cw = MeasureText(field.text, Font(S(13))).width;
                float cx = std::min(tr.left + cw + S(1), tr.right);
                if (TextMirrored() && !StartsRtl(field.text)) cx = tr.left + S(1);   // Latin text in the mirrored field ends on the right
                dc->FillRectangle(D2D1::RectF(cx, tr.top + S(7), cx + S(1.5f), tr.bottom - S(7)), Brush(dc, Accent()));
            }
        }
        // Header card: QuasarOS
        headerRect = D2D1::RectF(sb.left + S(6), sb.top + S(74), sb.right - S(6), sb.top + S(74) + S(48));
        float lc = headerRect.left + S(26), lcy = (headerRect.top + headerRect.bottom) / 2;
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lc, lcy), S(17), S(17)), Brush(dc, Accent()));
        glyph::Logo(dc, lc, lcy, S(22), Rgba(1, 1, 1, 1));
        DrawText(dc, L"QuasarOS", Font(S(13), Weight::Semibold), D2D1::RectF(lc + S(26), lcy - S(17), sb.right - S(10), lcy + S(1)), P.text, true);
        DrawText(dc, std::wstring(T(L"Version ", L"Version ")) + kVersion, Font(S(11)), D2D1::RectF(lc + S(26), lcy, sb.right - S(10), lcy + S(16)), P.sub, true);
        // Pages
        sideRects.clear();
        sideIndex.clear();
        float yy = sb.top + S(132);
        auto vis = visiblePages();
        bool first = true;
        for (int i : vis) {
            auto& pg = pages[i];
            if (pg.gapBefore && !first && field.text.empty()) yy += S(12);
            first = false;
            D2D1_RECT_F rr = D2D1::RectF(sb.left + S(6), yy, sb.right - S(6), yy + S(30));
            bool sel = i == page;
            if (sel) dc->FillRoundedRectangle(RR(rr, S(7)), Brush(dc, Accent()));
            else if ((int)sideRects.size() == hoverSide) dc->FillRoundedRectangle(RR(rr, S(7)), Brush(dc, P.hover));
            DrawPageIcon(dc, pg.icon, RectF(rr.left + S(8), yy + S(5), S(20), S(20)), pg.color);
            DrawText(dc, pg.title, Font(S(13)), D2D1::RectF(rr.left + S(36), yy, rr.right - S(6), yy + S(30)), sel ? Rgba(1, 1, 1, 1) : P.text, true);
            sideRects.push_back(rr);
            sideIndex.push_back(i);
            yy += S(30);
        }
        if (vis.empty())
            DrawText(dc, T(L"Keine Treffer", L"No Results"), Font(S(13), Weight::Regular, true), D2D1::RectF(sb.left, yy, sb.right, yy + S(30)), P.sub);
    }

    float rowHeight(const SRow& r, float width) const {
        switch (r.kind) {
        case SRow::Slider: return S(44);
        case SRow::Tiles: {
            // as many tiles per line as fit, more lines when needed
            int per = std::max(1, (int)((width - S(28) + S(18)) / (S(104) + S(18))));
            int lines = ((int)r.options.size() + per - 1) / per;
            return S(36) + lines * S(96);
        }
        case SRow::Note: return WrapHeight(r.label, S(12), width - S(28)) + S(20);
        default: break;
        }
        if (r.sub.empty()) return S(40);
        float subW = width - S(28) - S(200);
        return S(30) + WrapHeight(r.sub, S(11), std::max(S(120), subW));
    }

    void drawContent(ID2D1DeviceContext* dc, const Pal& P) {
        auto b = body();
        auto w = win();
        if (page < 0 || page >= (int)pages.size()) return;
        auto& pg = pages[page];
        // Toolbar: back / forward and the page title
        float ty = w.top + S(14);
        D2D1_COLOR_F chev = g.dark ? Rgba(1, 1, 1, 0.25f) : Rgba(0, 0, 0, 0.22f);
        auto* cb = Brush(dc, chev);
        for (int i = 0; i < 2; ++i) {
            float cx = b.left + S(8) + i * S(26), cy = ty + S(13);
            float d = i == 0 ? 1.0f : -1.0f;
            dc->DrawLine(D2D1::Point2F(cx + d * S(3), cy - S(6)), D2D1::Point2F(cx - d * S(3), cy), cb, S(2));
            dc->DrawLine(D2D1::Point2F(cx - d * S(3), cy), D2D1::Point2F(cx + d * S(3), cy + S(6)), cb, S(2));
        }
        DrawText(dc, pg.title, Font(S(15), Weight::Bold), D2D1::RectF(b.left + S(62), ty, b.right, ty + S(26)), P.text, true);

        dc->PushAxisAlignedClip(b, D2D1_ANTIALIAS_MODE_ALIASED);
        float yy = b.top + S(6) - scroll;
        float width = b.right - b.left;
        for (auto& s : pg.sections) {
            if (!s.title.empty()) {
                DrawText(dc, s.title, Font(S(13), Weight::Semibold), D2D1::RectF(b.left + S(4), yy, b.right, yy + S(22)), P.text, true);
                yy += S(26);
            }
            float gh = 0;
            for (auto& r : s.rows) gh += rowHeight(r, width);
            D2D1_RECT_F gr = D2D1::RectF(b.left, yy, b.right, yy + gh);
            dc->FillRoundedRectangle(RR(gr, S(12)), Brush(dc, P.group));
            dc->DrawRoundedRectangle(RR(Inflate(gr, -0.5f), S(12)), Brush(dc, P.groupBorder), 1.0f);
            float ry = yy;
            for (size_t i = 0; i < s.rows.size(); ++i) {
                auto& r = s.rows[i];
                float rh = rowHeight(r, width);
                r.r = D2D1::RectF(gr.left, ry, gr.right, ry + rh);
                if (i > 0) dc->FillRectangle(D2D1::RectF(gr.left + S(14), ry, gr.right - S(14), ry + 1), Brush(dc, P.sep));
                drawRow(dc, r, P);
                ry += rh;
            }
            yy += gh;
            if (!s.footer.empty()) {
                yy += S(8);
                float fh = WrapHeight(s.footer, S(11), width - S(8));
                DrawWrapped(dc, s.footer, S(11), D2D1::RectF(b.left + S(4), yy, b.right - S(4), yy + fh + S(4)), P.sub);
                yy += fh;
            }
            yy += S(20);
        }
        contentH = yy + scroll - b.top;
        dc->PopAxisAlignedClip();
    }

    void drawRow(ID2D1DeviceContext* dc, SRow& r, const Pal& P) {
        bool en = r.isEnabled();
        float a = en ? 1.0f : 0.45f;
        D2D1_COLOR_F text = P.text;
        text.a *= a;
        D2D1_COLOR_F sub = P.sub;
        sub.a *= a;
        float L = r.r.left + S(14), R = r.r.right - S(14);
        float cy = (r.r.top + r.r.bottom) / 2;
        r.parts.clear();
        if (r.kind == SRow::Note) {
            DrawWrapped(dc, r.label, S(12), D2D1::RectF(L, r.r.top + S(10), R, r.r.bottom), sub);
            return;
        }
        if (r.kind == SRow::Tiles) {
            DrawText(dc, r.label, Font(S(13)), D2D1::RectF(L, r.r.top + S(8), R, r.r.top + S(30)), text, true);
            float tw = S(104), th = S(66), gap = S(18);
            int sel = r.getI ? r.getI() : 0;
            int per = std::max(1, (int)((R - L + gap) / (tw + gap)));
            for (int i = 0; i < (int)r.options.size(); ++i) {
                D2D1_RECT_F t = RectF(L + (i % per) * (tw + gap), r.r.top + S(36) + (i / per) * S(96), tw, th);
                r.parts.push_back(D2D1::RectF(t.left, t.top, t.right, t.bottom + S(24)));
                drawTile(dc, r.tileKind, i, t);
                if (i == sel) dc->DrawRoundedRectangle(RR(Inflate(t, S(3)), S(11)), Brush(dc, Accent()), S(2.5f));
                DrawText(dc, r.options[i], Font(S(12), i == sel ? Weight::Semibold : Weight::Regular, true),
                         D2D1::RectF(t.left - S(10), t.bottom + S(6), t.right + S(10), t.bottom + S(24)), text, true);
            }
            return;
        }
        // Label (+ optional explanation below)
        float ctlW = 0;
        switch (r.kind) {
        case SRow::Toggle: ctlW = S(38); break;
        case SRow::Slider: ctlW = S(290); break;
        default: ctlW = S(200); break;
        }
        if (r.sub.empty()) {
            DrawText(dc, r.label, Font(S(13)), D2D1::RectF(L, r.r.top, R - ctlW - S(10), r.r.bottom), text, true);
        } else {
            DrawText(dc, r.label, Font(S(13)), D2D1::RectF(L, r.r.top + S(8), R - S(60), r.r.top + S(28)), text, true);
            float subW = std::max(S(120), (r.r.right - r.r.left) - S(28) - S(200));
            DrawWrapped(dc, r.sub, S(11), D2D1::RectF(L, r.r.top + S(27), L + subW, r.r.bottom), sub);
        }
        switch (r.kind) {
        case SRow::Toggle: {
            bool on = r.getB && r.getB();
            if (!r.animInit) { r.anim.stiffness = 600; r.anim.damping = 45; r.anim.snap(on ? 1.0f : 0.0f); r.animInit = true; }
            r.anim.target = on ? 1.0f : 0.0f;
            float t = std::clamp(r.anim.x, 0.0f, 1.0f);
            float tw = S(38), th = S(22);
            r.ctl = D2D1::RectF(R - tw, cy - th / 2, R, cy + th / 2);
            D2D1_COLOR_F off = P.off, onc = Accent();
            D2D1_COLOR_F c{off.r + (onc.r - off.r) * t, off.g + (onc.g - off.g) * t, off.b + (onc.b - off.b) * t, a};
            dc->FillRoundedRectangle(RR(r.ctl, th / 2), Brush(dc, c));
            float kx = r.ctl.left + th / 2 + (tw - th) * t;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy + S(0.5f)), th / 2 - S(1.5f), th / 2 - S(1.5f)), Brush(dc, Rgba(0, 0, 0, 0.12f * a)));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), th / 2 - S(2), th / 2 - S(2)), Brush(dc, Rgba(1, 1, 1, a)));
            break;
        }
        case SRow::Slider: {
            float v = r.getF ? r.getF() : 0;
            float t = std::clamp((v - r.lo) / (r.hi - r.lo), 0.0f, 1.0f);
            float x0 = R - S(230), x1 = R - S(9);
            r.ctl = D2D1::RectF(x0 - S(9), cy - S(12), x1 + S(9), cy + S(12));
            dc->FillRoundedRectangle(RR(D2D1::RectF(x0, cy - S(2), x1, cy + S(2)), S(2)), Brush(dc, P.track));
            float kx = x0 + (x1 - x0) * t;
            dc->FillRoundedRectangle(RR(D2D1::RectF(x0, cy - S(2), kx, cy + S(2)), S(2)), Brush(dc, Accent(a)));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy + S(0.6f)), S(9.5f), S(9.5f)), Brush(dc, Rgba(0, 0, 0, 0.16f)));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), S(9), S(9)), Brush(dc, Rgba(1, 1, 1, 1)));
            wchar_t buf[32];
            swprintf_s(buf, r.fmt, v);
            float vw = MeasureText(buf, Font(S(12))).width + S(2);
            DrawText(dc, buf, Font(S(12)), D2D1::RectF(x0 - S(16) - vw, r.r.top, x0 - S(14), r.r.bottom), sub, true);
            break;
        }
        case SRow::Choice: {
            int sel = r.getI ? r.getI() : 0;
            float segH = S(24);
            std::vector<float> ws;
            float total = 0;
            for (auto& o : r.options) { float ww = MeasureText(o, Font(S(12))).width + S(26); ws.push_back(ww); total += ww; }
            float x = R - total;
            r.ctl = D2D1::RectF(x, cy - segH / 2, R, cy + segH / 2);
            dc->FillRoundedRectangle(RR(r.ctl, S(7)), Brush(dc, P.seg));
            for (size_t i = 0; i < r.options.size(); ++i) {
                D2D1_RECT_F sr = D2D1::RectF(x, r.ctl.top, x + ws[i], r.ctl.bottom);
                r.parts.push_back(sr);
                if ((int)i == sel) {
                    D2D1_RECT_F in = Inflate(sr, -S(2));
                    dc->FillRoundedRectangle(RR(D2D1::RectF(in.left, in.top + S(0.6f), in.right, in.bottom + S(0.6f)), S(5.5f)), Brush(dc, Rgba(0, 0, 0, 0.08f)));
                    dc->FillRoundedRectangle(RR(in, S(5.5f)), Brush(dc, P.segSel));
                }
                DrawText(dc, r.options[i], Font(S(12), (int)i == sel ? Weight::Medium : Weight::Regular, true), sr, text, true);
                x += ws[i];
            }
            break;
        }
        case SRow::Button: {
            float bw = MeasureText(r.button, Font(S(13))).width + S(28);
            r.ctl = D2D1::RectF(R - bw, cy - S(12), R, cy + S(12));
            if (!r.sub.empty()) r.ctl = D2D1::RectF(R - bw, r.r.top + S(8), R, r.r.top + S(32));
            bool pressed = pressRow == &r;
            D2D1_COLOR_F bg = g.dark ? Hex(pressed ? 0x6A6A6E : 0x5A5A5E) : Hex(pressed ? 0xE8E8EA : 0xFFFFFF);
            dc->FillRoundedRectangle(RR(D2D1::RectF(r.ctl.left, r.ctl.top + S(0.6f), r.ctl.right, r.ctl.bottom + S(0.6f)), S(6)), Brush(dc, Rgba(0, 0, 0, 0.10f)));
            dc->FillRoundedRectangle(RR(r.ctl, S(6)), Brush(dc, bg));
            if (!g.dark) dc->DrawRoundedRectangle(RR(Inflate(r.ctl, -0.5f), S(6)), Brush(dc, Rgba(0, 0, 0, 0.10f)), 1.0f);
            D2D1_COLOR_F bt = r.danger ? Hex(g.dark ? 0xFF453A : 0xFF3B30, a) : text;
            DrawText(dc, r.button, Font(S(13), Weight::Regular, true), r.ctl, bt, true);
            break;
        }
        case SRow::Info: {
            std::wstring v = r.value ? r.value() : L"";
            float vw = std::min(MeasureText(v, Font(S(13))).width + S(2), S(360));
            DrawText(dc, v, Font(S(13)), D2D1::RectF(R - vw, r.r.top, R, r.r.bottom), sub, true);
            break;
        }
        case SRow::Accent: {
            int sel = r.getI ? r.getI() : 0;
            float d = S(18), gap = S(9);
            float x = R - kAccentCount * d - (kAccentCount - 1) * gap;
            r.ctl = D2D1::RectF(x, cy - d / 2, R, cy + d / 2);
            for (int i = 0; i < kAccentCount; ++i) {
                D2D1_POINT_2F c = D2D1::Point2F(x + d / 2, cy);
                r.parts.push_back(D2D1::RectF(x - gap / 2, cy - d, x + d + gap / 2, cy + d));
                dc->FillEllipse(D2D1::Ellipse(c, d / 2, d / 2), Brush(dc, Hex(AccentRgb(i, g.dark))));
                dc->DrawEllipse(D2D1::Ellipse(c, d / 2 - S(0.5f), d / 2 - S(0.5f)), Brush(dc, Rgba(0, 0, 0, 0.10f)), 1.0f);
                if (i == sel) dc->FillEllipse(D2D1::Ellipse(c, S(3.2f), S(3.2f)), Brush(dc, Rgba(1, 1, 1, 1)));
                x += d + gap;
            }
            break;
        }
        default: break;
        }
    }

    void drawTile(ID2D1DeviceContext* dc, int kind, int i, const D2D1_RECT_F& t) {
        float rad = S(8);
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        gfx.d2d->CreateRoundedRectangleGeometry(RR(t, rad), &clip);
        if (kind == 0) {
            bool dark = i == 1;
            dc->FillRoundedRectangle(RR(t, rad), Brush(dc, dark ? Hex(0x2C3550) : Hex(0xA9C3F0)));
            D2D1_RECT_F wr = D2D1::RectF(t.left + S(14), t.top + S(12), t.right - S(14), t.bottom - S(10));
            dc->FillRoundedRectangle(RR(wr, S(4)), Brush(dc, dark ? Hex(0x1E1E1E) : Hex(0xFFFFFF)));
            dc->FillRoundedRectangle(RR(D2D1::RectF(wr.left, wr.top, wr.left + S(24), wr.bottom), S(4)), Brush(dc, dark ? Hex(0x2C2C2E) : Hex(0xEDEDF0)));
            const uint32_t fill[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
            for (int k = 0; k < 3; ++k)
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(wr.left + S(5) + k * S(6), wr.top + S(5)), S(1.8f), S(1.8f)), Brush(dc, Hex(fill[k])));
            for (int k = 0; k < 3; ++k)
                dc->FillRoundedRectangle(RR(RectF(wr.left + S(30), wr.top + S(9) + k * S(9), S(36) - k * S(8), S(4)), S(2)),
                                         Brush(dc, dark ? Rgba(1, 1, 1, 0.25f) : Rgba(0, 0, 0, 0.15f)));
            dc->DrawRoundedRectangle(RR(Inflate(t, -0.5f), rad), Brush(dc, Rgba(0, 0, 0, 0.12f)), 1.0f);
            return;
        }
        std::wstring path = i < sys::QuasarWallpaperCount() ? sys::QuasarWallpaperFile(i) : sys::OriginalWallpaperPath();
        ID2D1Bitmap* bm = Thumb(dc, path, (int)(t.right - t.left), (int)(t.bottom - t.top));
        if (bm) {
            dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
            DrawBitmapUnmirrored(dc, bm, t);
            dc->PopLayer();
        } else {
            dc->FillRoundedRectangle(RR(t, rad), Brush(dc, g.dark ? Hex(0x3A3A3C) : Hex(0xE4E4E8)));
            DrawText(dc, L"Windows", Font(S(11), Weight::Regular, true), t, g.dark ? Rgba(1, 1, 1, 0.5f) : Rgba(0, 0, 0, 0.45f));
        }
        dc->DrawRoundedRectangle(RR(Inflate(t, -0.5f), rad), Brush(dc, Rgba(0, 0, 0, 0.12f)), 1.0f);
    }

    // ---- Input ----
    SRow* rowAt(float mx, float my, int* part = nullptr) {
        if (page < 0 || page >= (int)pages.size()) return nullptr;
        if (!PtIn(body(), mx, my)) return nullptr;
        for (auto& s : pages[page].sections)
            for (auto& r : s.rows) {
                if (!PtIn(r.r, mx, my)) continue;
                if (part) {
                    *part = -1;
                    for (int i = 0; i < (int)r.parts.size(); ++i)
                        if (PtIn(r.parts[i], mx, my)) *part = i;
                }
                return &r;
            }
        return nullptr;
    }

    int lightAt(float mx, float my) const {
        for (int i = 0; i < 2; ++i) {
            auto c = lightCenter(i);
            if (std::fabs(mx - c.x) <= S(9) && std::fabs(my - c.y) <= S(9)) return i;
        }
        return -1;
    }

    void setSlider(SRow& r, float mx) {
        float R = r.r.right - S(14);
        float x0 = R - S(230), x1 = R - S(9);
        float t = std::clamp((mx - x0) / (x1 - x0), 0.0f, 1.0f);
        r.setF(r.lo + (r.hi - r.lo) * t);
        invalidate();
    }

    void onMouseMove(float mx, float my) override {
        if (IsRtl()) mx = (float)w - mx;   // mirrored layout (Arabic)
        if (dragRow) { setSlider(*dragRow, mx); return; }
        bool hl = mx >= lightCenter(0).x - S(10) && mx <= lightCenter(2).x + S(10) && std::fabs(my - lightCenter(0).y) <= S(10);
        int hs = -1;
        for (int i = 0; i < (int)sideRects.size(); ++i)
            if (PtIn(sideRects[i], mx, my)) hs = i;
        if (hl != hoverLights || hs != hoverSide) { hoverLights = hl; hoverSide = hs; invalidate(); }
    }
    void onMouseLeave() override {
        if (hoverLights || hoverSide >= 0) { hoverLights = false; hoverSide = -1; invalidate(); }
    }

    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (IsRtl()) mx = (float)w - mx;   // mirrored layout (Arabic)
        menu.close();
        int l = lightAt(mx, my);
        if (l >= 0) { pressLight = l; invalidate(); return; }
        if (PtIn(searchRect, mx, my)) { searchFocus = true; field.caretOn = true; SetTimer(hwnd, 1, 530, nullptr); invalidate(); return; }
        if (searchFocus) { searchFocus = false; KillTimer(hwnd, 1); invalidate(); }
        if (PtIn(headerRect, mx, my)) { selectPage(0); return; }
        for (int i = 0; i < (int)sideRects.size(); ++i)
            if (PtIn(sideRects[i], mx, my)) { selectPage(sideIndex[i]); return; }
        int part = -1;
        SRow* r = rowAt(mx, my, &part);
        if (!r || !r->isEnabled()) return;
        switch (r->kind) {
        case SRow::Toggle:
            if (PtIn(Inflate(r->ctl, S(4)), mx, my) && r->setB) r->setB(!r->getB());
            break;
        case SRow::Slider:
            if (PtIn(r->ctl, mx, my)) { dragRow = r; setSlider(*r, mx); }
            break;
        case SRow::Choice:
        case SRow::Accent:
        case SRow::Tiles:
            if (part >= 0 && r->setI) { r->setI(part); invalidate(); }
            break;
        case SRow::Button:
            if (PtIn(r->ctl, mx, my)) { pressRow = r; invalidate(); }
            break;
        default: break;
        }
    }

    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        if (IsRtl()) mx = (float)w - mx;   // mirrored layout (Arabic)
        if (pressLight >= 0) {
            int l = lightAt(mx, my), was = pressLight;
            pressLight = -1;
            invalidate();
            if (l == was && l == 0) CloseSettings();
            if (l == was && l == 1) ShowWindow(hwnd, SW_MINIMIZE);
            return;
        }
        if (dragRow) {
            if (dragRow->commit) dragRow->commit();
            dragRow = nullptr;
            return;
        }
        if (pressRow) {
            SRow* r = pressRow;
            pressRow = nullptr;
            invalidate();
            if (PtIn(r->ctl, mx, my) && r->click) r->click();
        }
    }

    void onWheel(float delta) override {
        scroll -= delta * S(60);
        clampScroll();
        invalidate();
    }

    void clampScroll() {
        auto b = body();
        float maxS = std::max(0.0f, contentH - (b.bottom - b.top) + S(10));
        scroll = std::clamp(scroll, 0.0f, maxS);
    }

    void selectPage(int i) {
        if (i == page) return;
        page = i;
        scroll = 0;
        if (pages[i].id == L"desktop") refreshDesk();
        if (pages[i].id == L"ai") AiRefreshStatus([this] { invalidate(); });
        invalidate();
    }

    void applySearch() {
        auto vis = visiblePages();
        if (!vis.empty() && std::find(vis.begin(), vis.end(), page) == vis.end()) { page = vis.front(); scroll = 0; }
        invalidate();
    }

    bool onKey(UINT vk, bool down) override {
        if (!down) return false;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if ((ctrl && vk == 'W') || (vk == VK_ESCAPE && !searchFocus)) { CloseSettings(); return true; }
        if (vk == VK_ESCAPE && searchFocus) {
            field.text.clear();
            searchFocus = false;
            KillTimer(hwnd, 1);
            applySearch();
            return true;
        }
        if (ctrl && vk == 'F') { searchFocus = true; SetTimer(hwnd, 1, 530, nullptr); invalidate(); return true; }
        if (searchFocus && field.onKey(vk)) { applySearch(); return true; }
        if (!searchFocus && (vk == VK_UP || vk == VK_DOWN)) {
            auto vis = visiblePages();
            auto it = std::find(vis.begin(), vis.end(), page);
            if (it != vis.end()) {
                if (vk == VK_UP && it != vis.begin()) selectPage(*(it - 1));
                if (vk == VK_DOWN && it + 1 != vis.end()) selectPage(*(it + 1));
            }
            return true;
        }
        return false;
    }

    void onChar(wchar_t c) override {
        if (c < 32 || c == 127) return;
        if (!searchFocus) { searchFocus = true; SetTimer(hwnd, 1, 530, nullptr); }
        if (field.onChar(c)) applySearch();
    }

    void onActivate(bool active) override {
        if (!active) {
            menu.close();
            if (dragRow && dragRow->commit) dragRow->commit();   // keep a slider value that is already in effect
            dragRow = nullptr;
        }
        invalidate();
    }

    void onCloseRequest() override { CloseSettings(); }

    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            field.caretOn = !field.caretOn;
            invalidate();
            handled = true;
            return 0;
        }
        if (msg == WM_NCHITTEST) {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            float mx = (float)(p.x - x), my = (float)(p.y - y);
            if (IsRtl()) mx = (float)this->w - mx;   // mirrored layout (Arabic)
            auto w = win();
            auto sb = side();
            handled = true;
            if (!PtIn(w, mx, my)) return HTTRANSPARENT;
            bool lights = lightAt(mx, my) >= 0;
            bool toolbar = mx > sb.right && my < w.top + S(50);
            bool sideTop = PtIn(sb, mx, my) && my < sb.top + S(32) && !lights;
            if (toolbar || sideTop || (my < w.top + S(8)) || mx < sb.left || mx > w.right - S(8) || my > w.bottom - S(6))
                return HTCAPTION;
            return HTCLIENT;
        }
        if (msg == WM_NCLBUTTONDBLCLK) { handled = true; return 0; }   // no zoom, like System Settings
        if (msg == WM_NCRBUTTONUP) { handled = true; return 0; }
        return 0;
    }
};

static SettingsApp* g_settings = nullptr;

void OpenSettings(const std::wstring& pageId) {
    if (!g_settings) g_settings = new SettingsApp();
    g_settings->open(pageId);
}

void CloseSettings() {
    if (!g_settings) return;
    g_settings->hide();
    if (!g.shellRunning) PostQuitMessage(0);   // standalone settings window
}

bool SettingsOpen() { return g_settings && g_settings->visible(); }
HWND SettingsWindow() { return SettingsOpen() ? g_settings->hwnd : nullptr; }

// Offscreen tests (headless.cpp): "langmenu" opens the language pop-up of the open settings window,
// "lang:<code>" picks a language at run time like the pop-up does.
void SettingsTestAction(const std::wstring& action) {
    bool open = g_settings && g_settings->hwnd && g_settings->visible();
    if (action == L"langmenu") { if (open) g_settings->openLanguageMenu(); return; }
    if (action.rfind(L"lang:", 0) != 0) return;
    Lang l = LangFromCode(action.substr(5));
    if (open) { g_settings->setLanguage(l); return; }
    if (l == g.lang) return;
    SetLanguage(l);
    SetSettingS(L"language", LangCode(l));
    ApplySettingChange(L"language");
}

// Settings without a running shell (QuasarOS.exe --settings): only files and Windows options change.
bool RunLab() {
    OpenSettings(L"");
    return g_settings && g_settings->hwnd;
}

} // namespace q
