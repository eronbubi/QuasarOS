// QuasarOS - Setup Assistant (3.0): language, appearance, wallpaper, desktop and Dock, Quasar
// Intelligence and the QuasarOS Account, step by step like on a new Mac. New users see it at the
// first start; users of earlier versions see once what is new in 3.0. Settings → General opens it.
#include "layer.h"
#include "setup.h"
#include "appwin.h"
#include "shell.h"
#include "system.h"
#include "aisetup.h"
#include "qapps.h"
#include <sstream>

namespace q { void SettingsTestAction(const std::wstring& action); }

namespace q::setup {

enum Step { sHello, sLang, sLook, sWall, sDesk, sAi, sAccount, sNew, sCount };

class Assistant : public Layer {
public:
    int step = 0;
    bool whatsNewOnly = false;
    bool only31 = false;              // saw 3.0 already: the page shows what 3.1 adds
    Spring appear, slide;
    double t0 = 0;
    float mx = -1, my = -1;
    struct Hit { D2D1_RECT_F r; int id; };
    std::vector<Hit> hits;
    D2D1_RECT_F next{}, back{}, skip{};

    void init() {
        create(L"QuasarOS Setup", true, true);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        appear.stiffness = 260; appear.damping = 30;
        slide.stiffness = 360; slide.damping = 36;
        shell.add(this);
    }
    void open(bool full) {
        whatsNewOnly = !full;
        only31 = whatsNewOnly && SettingI(L"seen30", 0) && !SettingI(L"seen31", 0);
        step = full ? sHello : sNew;
        t0 = NowSeconds();
        appear.snap(0);
        appear.target = 1;
        slide.snap(0);
        show(true, true);
        if (!g.headless) { apps_ForceFront(); SetTimer(hwnd, 1, 50, nullptr); }
    }
    void apps_ForceFront() { SetForegroundWindow(hwnd); SetFocus(hwnd); }
    void finish() {
        // coming from 2.x: the 3.0 page was shown, the 3.1 page follows
        if (whatsNewOnly && !only31 && !SettingI(L"seen31", 0)) {
            SetSettingI(L"seen30", 1);
            only31 = true;
            slide.snap(0);
            invalidate();
            return;
        }
        SetSettingI(L"setupDone", 1);
        SetSettingI(L"seen30", 1);
        SetSettingI(L"seen31", 1);
        appear.target = 0;
        if (!g.headless) KillTimer(hwnd, 1);
    }
    bool animating() const override { return !appear.settled() || !slide.settled() || step == sHello; }
    void update(float dt) override {
        appear.step(dt);
        slide.step(dt);
        if (appear.target == 0 && appear.x < 0.02f && visible()) show(false);
    }
    bool usesGlass() const override { return false; }
    bool darkContent() const override { return g.dark; }

    D2D1_RECT_F card() const {
        float W = S(780), H = S(540);
        return RectF(((float)w - W) / 2, ((float)h - H) / 2, W, H);
    }

    void go(int to) {
        if (to < 0 || to >= sCount) return;
        slide.snap(to > step ? 1.0f : -1.0f);
        slide.target = 0;
        step = to;
        t0 = NowSeconds();
        invalidate();
    }

    void title(ID2D1DeviceContext* dc, const D2D1_RECT_F& c, const std::wstring& t, const std::wstring& sub) {
        AppPal p = Pal();
        DrawText(dc, t, Font(S(28), Weight::Bold, true), D2D1::RectF(c.left + S(40), c.top + S(46), c.right - S(40), c.top + S(84)), p.text, true);
        if (!sub.empty()) {
            ComPtr<IDWriteTextLayout> lay;
            IDWriteTextFormat* f = EditFont(S(14), true);
            gfx.dw->CreateTextLayout(sub.c_str(), (UINT32)sub.size(), f, c.right - c.left - S(160), S(60), &lay);
            if (lay) {
                lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                dc->DrawTextLayout(D2D1::Point2F(c.left + S(80), c.top + S(92)), lay.Get(), Brush(dc, p.sub));
            }
        }
    }

    // a choice tile: picture area + label, selected with an accent ring
    void tile(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& label, bool on, int id, std::function<void(const D2D1_RECT_F&)> pic) {
        AppPal p = Pal();
        D2D1_RECT_F pr = D2D1::RectF(r.left, r.top, r.right, r.bottom - S(26));
        pic(pr);
        if (on) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pr.left - S(3), pr.top - S(3), pr.right + S(3), pr.bottom + S(3)), S(11), S(11)), Brush(dc, Accent()), S(3));
        else if (PtIn(r, mx, my)) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pr.left - S(2), pr.top - S(2), pr.right + S(2), pr.bottom + S(2)), S(10), S(10)), Brush(dc, p.sep), S(2));
        DrawText(dc, label, Font(S(13), on ? Weight::Semibold : Weight::Regular, true), D2D1::RectF(r.left - S(10), r.bottom - S(22), r.right + S(10), r.bottom), p.text, true);
        hits.push_back({r, id});
    }

    void toggleRow(ID2D1DeviceContext* dc, float x, float& y, float w2, const std::wstring& label, const std::wstring& sub, bool on, int id) {
        AppPal p = Pal();
        D2D1_RECT_F r = D2D1::RectF(x, y, x + w2, y + S(58));
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(10), S(10)), Brush(dc, p.card));
        DrawText(dc, label, Font(S(14), Weight::Semibold), D2D1::RectF(r.left + S(16), r.top + S(9), r.right - S(80), r.top + S(29)), p.text, true);
        DrawText(dc, sub, Font(S(12)), D2D1::RectF(r.left + S(16), r.top + S(30), r.right - S(80), r.bottom - S(6)), p.sub, true);
        D2D1_RECT_F sw = D2D1::RectF(r.right - S(60), (r.top + r.bottom) / 2 - S(12), r.right - S(16), (r.top + r.bottom) / 2 + S(12));
        dc->FillRoundedRectangle(D2D1::RoundedRect(sw, S(12), S(12)), Brush(dc, on ? Hex(0x34C759) : p.field));
        float kx = on ? sw.right - S(12) : sw.left + S(12);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (sw.top + sw.bottom) / 2), S(10), S(10)), Brush(dc, Hex(0xFFFFFF)));
        hits.push_back({r, id});
        y += S(66);
    }

    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        hits.clear();
        AppPal p = Pal();
        float a = appear.x;
        dc->FillRectangle(D2D1::RectF(0, 0, (float)w, (float)h), Brush(dc, Rgba(0, 0, 0, 0.5f * a)));
        D2D1_RECT_F c = card();
        float lift = (1 - a) * S(30);
        c.top += lift; c.bottom += lift;
        ComPtr<ID2D1Layer> fade;
        dc->CreateLayer(&fade);
        dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a), fade.Get());
        for (int i = 12; i >= 1; --i) {
            float t = i / 12.0f, gr = S(30) * t;
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.left - gr, c.top - gr + S(14) * t, c.right + gr, c.bottom + gr + S(14) * t), S(20) + gr, S(20) + gr),
                                     Brush(dc, Rgba(0, 0, 0, 0.05f * (1 - t * 0.7f))));
        }
        dc->FillRoundedRectangle(D2D1::RoundedRect(c, S(20), S(20)), Brush(dc, p.bg));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(c, S(20), S(20)), Brush(dc, p.border), 1.0f);
        // the page slides in
        float off = slide.x * S(60);
        ComPtr<ID2D1Layer> pageL;
        dc->CreateLayer(&pageL);
        dc->PushLayer(D2D1::LayerParameters(c, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Translation(off, 0), 1.0f - std::fabs(slide.x) * 0.8f), pageL.Get());
        drawStep(dc, c);
        dc->PopLayer();
        // buttons
        next = D2D1::RectF(c.right - S(36) - S(150), c.bottom - S(64), c.right - S(36), c.bottom - S(28));
        std::wstring nt = step == sNew ? T(L"Los geht’s", L"Get Started") : step == sHello ? T(L"Weiter", L"Continue") : T(L"Weiter", L"Continue");
        DrawPushButton(dc, next, nt, true, PtIn(next, mx, my));
        back = (step > sHello && !whatsNewOnly) ? D2D1::RectF(c.left + S(36), next.top, c.left + S(36) + S(110), next.bottom) : D2D1_RECT_F{};
        if (back.right > 0) DrawPushButton(dc, back, T(L"Zurück", L"Back"), false, PtIn(back, mx, my));
        skip = (!whatsNewOnly && step < sNew) ? D2D1::RectF(c.right - S(36) - S(150) - S(150), next.top, c.right - S(36) - S(162), next.bottom) : D2D1_RECT_F{};
        if (skip.right > 0) DrawText(dc, T(L"Überspringen", L"Skip"), Font(S(13), Weight::Regular, true), skip, PtIn(skip, mx, my) ? Accent() : p.sub, true);
        // step dots
        if (!whatsNewOnly) {
            float dx = (c.left + c.right) / 2 - (sCount - 1) * S(8);
            for (int i = 0; i < sCount; ++i)
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx + i * S(16), next.top + S(18)), S(3.5f), S(3.5f)), Brush(dc, i == step ? p.text : p.faint));
        }
        dc->PopLayer();
    }

    void drawStep(ID2D1DeviceContext* dc, const D2D1_RECT_F& c) {
        AppPal p = Pal();
        float cx = (c.left + c.right) / 2;
        switch (step) {
        case sHello: {
            static const wchar_t* words[] = {L"Hallo", L"Hello", L"Bonjour", L"Hola", L"Ciao", L"Привет", L"你好", L"नमस्ते", L"Grüezi", L"Olá"};
            double t = NowSeconds() - t0;
            int n = (int)(sizeof(words) / sizeof(words[0]));
            int i = (int)(t / 1.6) % n;
            float ph = (float)fmod(t, 1.6) / 1.6f;
            float al = ph < 0.18f ? ph / 0.18f : ph > 0.82f ? (1 - ph) / 0.18f : 1.0f;
            glyph::Logo(dc, cx, c.top + S(130), S(78), Accent());
            D2D1_COLOR_F tc = p.text;
            tc.a = al;
            DrawText(dc, words[i], Font(S(64), Weight::Bold, true), D2D1::RectF(c.left, c.top + S(190), c.right, c.top + S(290)), tc, true);
            DrawText(dc, T(L"Willkommen bei QuasarOS 3.0", L"Welcome to QuasarOS 3.0"), Font(S(17), Weight::Medium, true), D2D1::RectF(c.left, c.top + S(300), c.right, c.top + S(330)), p.sub, true);
            DrawText(dc, T(L"In ein paar Schritten richtest du alles so ein, wie du es magst.", L"A few steps and everything is set up the way you like it."),
                     Font(S(14), Weight::Regular, true), D2D1::RectF(c.left, c.top + S(334), c.right, c.top + S(358)), p.sub, true);
            break;
        }
        case sLang: {
            title(dc, c, T(L"Sprache", L"Language"), T(L"In dieser Sprache zeigt QuasarOS Menüs, Apps und Einstellungen.", L"QuasarOS shows menus, apps and settings in this language."));
            float y = c.top + S(160), w2 = S(300);
            for (int i = 0; i < kLangCount; ++i) {
                Lang l = (Lang)i;
                D2D1_RECT_F r = RectF(cx - w2 / 2, y, w2, S(42));
                bool on = g.lang == l;
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(10), S(10)), Brush(dc, on ? Accent(0.16f) : (PtIn(r, mx, my) ? p.hover : p.card)));
                if (on) dc->DrawRoundedRectangle(D2D1::RoundedRect(r, S(10), S(10)), Brush(dc, Accent()), S(1.5f));
                DrawText(dc, LangNativeName(l), Font(S(15), on ? Weight::Semibold : Weight::Regular), D2D1::RectF(r.left + S(18), r.top, r.right - S(40), r.bottom), p.text, true);
                if (on) DrawCheck(dc, D2D1::Point2F(r.right - S(22), (r.top + r.bottom) / 2), S(9), true, Accent());
                hits.push_back({r, 100 + i});
                y += S(48);
            }
            break;
        }
        case sLook: {
            title(dc, c, T(L"Erscheinungsbild", L"Appearance"), T(L"Hell oder Dunkel, für QuasarOS und für Windows.", L"Light or Dark, for QuasarOS and for Windows."));
            float tw = S(200), th = S(150), gap = S(40);
            float x0 = cx - tw - gap / 2;
            for (int i = 0; i < 2; ++i) {
                bool dk = i == 1;
                tile(dc, RectF(x0 + i * (tw + gap), c.top + S(170), tw, th + S(26)), dk ? T(L"Dunkel", L"Dark") : T(L"Hell", L"Light"), g.dark == dk, 200 + i,
                     [&](const D2D1_RECT_F& r) {
                         dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(9), S(9)), Brush(dc, dk ? Hex(0x1C1C1E) : Hex(0xE8E8ED)));
                         D2D1_RECT_F wnd = D2D1::RectF(r.left + S(26), r.top + S(26), r.right - S(26), r.bottom - S(22));
                         dc->FillRoundedRectangle(D2D1::RoundedRect(wnd, S(6), S(6)), Brush(dc, dk ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
                         for (int k = 0; k < 3; ++k) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(wnd.left + S(10) + k * S(9), wnd.top + S(9)), S(3), S(3)), Brush(dc, Hex(k == 0 ? 0xFF5F57 : k == 1 ? 0xFEBC2E : 0x28C840)));
                         for (int k = 0; k < 3; ++k) dc->FillRoundedRectangle(D2D1::RoundedRect(RectF(wnd.left + S(12), wnd.top + S(24) + k * S(14), (wnd.right - wnd.left) * (0.7f - 0.15f * k), S(6)), S(3), S(3)), Brush(dc, dk ? Hex(0x48484A) : Hex(0xE5E5EA)));
                         dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + S(50), r.bottom - S(16), r.right - S(50), r.bottom - S(6)), S(4), S(4)), Brush(dc, dk ? Hex(0x3A3A3C) : Hex(0xFFFFFF, 0.8f)));
                     });
            }
            break;
        }
        case sWall: {
            title(dc, c, T(L"Hintergrundbild", L"Wallpaper"), T(L"Sieben Bilder von QuasarOS, oder dein bisheriges Bild von Windows.", L"Seven QuasarOS pictures, or your current picture from Windows."));
            // i18n-table: {de, en} pairs below are translated with T()
            const wchar_t* names[8][2] = {{L"Kugeln", L"Spheres"}, {L"Blau", L"Blue"}, {L"Silber", L"Silver"}, {L"Blüte", L"Blossom"}, {L"Brücke", L"Bridge"}, {L"Prisma", L"Prism"}, {L"Azur", L"Azure"}, {L"Windows", L"Windows"}};
            int sel = SettingI(L"wallpaper", 1) ? std::clamp(SettingI(L"wallpaperPick", 0), 0, 6) : 7;
            float tw = S(140), th = S(80), gap = S(22);
            float x0 = cx - (4 * tw + 3 * gap) / 2;
            for (int i = 0; i < 8; ++i) {
                float tx = x0 + (i % 4) * (tw + gap), ty = c.top + S(150) + (i / 4) * (th + S(46));
                std::wstring path = i < 7 ? sys::QuasarWallpaperFile(i) : sys::OriginalWallpaperPath();
                tile(dc, RectF(tx, ty, tw, th + S(26)), T(names[i][0], names[i][1]), sel == i, 300 + i, [&](const D2D1_RECT_F& r) {
                    ComPtr<ID2D1RoundedRectangleGeometry> geo;
                    gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, S(8), S(8)), &geo);
                    ComPtr<ID2D1Layer> l;
                    dc->CreateLayer(&l);
                    dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo.Get()), l.Get());
                    dc->FillRectangle(r, Brush(dc, p.field));
                    if (ID2D1Bitmap* b = ThumbFor(dc, path, (int)S(160))) {
                        D2D1_SIZE_F s = b->GetSize();
                        float k = std::max((r.right - r.left) / s.width, (r.bottom - r.top) / s.height);
                        dc->DrawBitmap(b, RectF((r.left + r.right - s.width * k) / 2, (r.top + r.bottom - s.height * k) / 2, s.width * k, s.height * k));
                    }
                    dc->PopLayer();
                });
            }
            float y = c.top + S(150) + 2 * (th + S(46)) + S(4);
            toggleRow(dc, cx - S(260), y, S(520), T(L"Dynamisch", L"Dynamic"), T(L"Das Licht folgt der Tageszeit.", L"The light follows the time of day."), SettingI(L"wallpaperDynamic", 0) != 0, 310);
            break;
        }
        case sDesk: {
            title(dc, c, T(L"Schreibtisch und Fenster", L"Desktop and Windows"), T(L"Alles lässt sich später in den Einstellungen ändern.", L"Everything can be changed later in Settings."));
            float y = c.top + S(150), x = cx - S(270), w2 = S(540);
            toggleRow(dc, x, y, w2, T(L"Mac-Schreibtisch", L"Mac desktop"), T(L"Ordner und Dateien im Mac-Look, mit Widgets.", L"Folders and files in the Mac look, with widgets."), SettingI(L"macDesktop", 1) != 0, 400);
            toggleRow(dc, x, y, w2, T(L"Stapel", L"Stacks"), T(L"Dateien auf dem Schreibtisch nach Art sortiert.", L"Desktop files sorted by kind."), SettingI(L"deskStacks", 0) != 0, 401);
            toggleRow(dc, x, y, w2, L"Stage Manager", T(L"Die App vorne bleibt, die anderen warten links.", L"The app in front stays, the others wait on the left."), SettingI(L"stageManager", 0) != 0, 402);
            toggleRow(dc, x, y, w2, T(L"Quick Look mit der Leertaste", L"Quick Look with the space bar"), T(L"Dateien ansehen, ohne sie zu öffnen, auch in Explorer.", L"Look at files without opening them, in Explorer too."), SettingI(L"quickLook", 1) != 0, 403);
            break;
        }
        case sAi: {
            title(dc, c, L"Quasar Intelligence", T(L"Schreibwerkzeuge, ein Assistent und eine Stimme, die auf deinem PC laufen, ohne Cloud.",
                                                    L"Writing tools, an assistant and a voice that run on your PC, without the cloud."));
            float y = c.top + S(160);
            struct F { const wchar_t* de; const wchar_t* en; };
            // i18n-table: {de, en} pairs below are translated with T()
            const F feats[] = {{L"Texte umschreiben, kürzen, korrigieren: Strg + Alt + W", L"Rewrite, shorten, proofread text: Ctrl + Alt + W"},
                               {L"Fragen stellen: Strg zweimal drücken", L"Ask anything: press Ctrl twice"},
                               {L"Läuft lokal mit Ollama; der Download ist einige GB groß.", L"Runs locally with Ollama; the download is a few GB."}};
            for (auto& f : feats) {
                DrawCheck(dc, D2D1::Point2F(cx - S(230), y + S(11)), S(9), true, Accent());
                DrawText(dc, T(f.de, f.en), Font(S(14)), D2D1::RectF(cx - S(210), y, cx + S(260), y + S(22)), p.text, true);
                y += S(36);
            }
            D2D1_RECT_F b = RectF(cx - S(110), y + S(20), S(220), S(38));
            DrawPushButton(dc, b, AiSetupRunning() ? T(L"Wird eingerichtet …", L"Setting up …") : T(L"Jetzt einrichten", L"Set Up Now"), false, PtIn(b, mx, my), !AiSetupRunning());
            hits.push_back({b, 500});
            DrawText(dc, T(L"Oder später unter Einstellungen → Quasar Intelligence.", L"Or later in Settings → Quasar Intelligence."), Font(S(12.5f), Weight::Regular, true),
                     D2D1::RectF(c.left, b.bottom + S(12), c.right, b.bottom + S(32)), p.sub, true);
            break;
        }
        case sAccount: {
            title(dc, c, T(L"QuasarOS-Account", L"QuasarOS Account"), T(L"Einstellungen, Notizen, Erinnerungen und Kalender auf allen deinen PCs, Ende-zu-Ende verschlüsselt.",
                                                                          L"Settings, notes, reminders and calendars on all your PCs, end-to-end encrypted."));
            qapps::DrawIcon(dc, L"account", RectF(cx - S(50), c.top + S(170), S(100), S(100)));
            D2D1_RECT_F b = RectF(cx - S(130), c.top + S(300), S(260), S(38));
            DrawPushButton(dc, b, T(L"Anmelden oder Account erstellen", L"Sign In or Create Account"), false, PtIn(b, mx, my));
            hits.push_back({b, 600});
            DrawText(dc, T(L"Freiwillig. Ohne Account bleibt alles nur auf diesem PC.", L"Optional. Without an account everything stays on this PC only."),
                     Font(S(12.5f), Weight::Regular, true), D2D1::RectF(c.left, b.bottom + S(12), c.right, b.bottom + S(32)), p.sub, true);
            break;
        }
        case sNew: {
            if (only31) { drawNew31(dc, c, cx); break; }
            title(dc, c, T(L"Neu in QuasarOS 3.0", L"New in QuasarOS 3.0"), L"");
            struct N { const wchar_t* icon; std::wstring title, sub; };
            const N items[] = {
                {L"notes", T(L"Sieben neue Apps", L"Seven new apps"), T(L"Notizen, Erinnerungen, Kalender, Rechner, Aktivitätsanzeige, Bildschirmzeit, Account", L"Notes, Reminders, Calendar, Calculator, Activity Monitor, Screen Time, Account")},
                {L"calendar", T(L"Kalender mit echten Terminen", L"Calendar with real events"), T(L"Outlook, Google oder iCloud per Link abonnieren, Hinweise in der Dynamic Island", L"Subscribe to Outlook, Google or iCloud by link, alerts in the Dynamic Island")},
                {L"activity", T(L"Stage Manager und Quick Look", L"Stage Manager and Quick Look"), T(L"Fenster aufgeräumt nach Apps; die Leertaste zeigt jede Datei", L"Windows tidied by app; the space bar shows any file")},
                {L"account", T(L"QuasarOS-Account", L"QuasarOS Account"), T(L"Alles auf allen PCs, Ende-zu-Ende verschlüsselt", L"Everything on all PCs, end-to-end encrypted")},
            };
            float y = c.top + S(108), x = cx - S(290);
            for (auto& it : items) {
                qapps::DrawIcon(dc, it.icon, RectF(x, y, S(50), S(50)));
                DrawText(dc, it.title, Font(S(15), Weight::Semibold), D2D1::RectF(x + S(66), y + S(4), x + S(600), y + S(26)), p.text, true);
                DrawText(dc, it.sub, Font(S(12.5f)), D2D1::RectF(x + S(66), y + S(27), x + S(600), y + S(48)), p.sub, true);
                y += S(72);
            }
            DrawText(dc, T(L"Dazu: dynamische Hintergrundbilder, Emojis mit Strg + Win + Leertaste, Sichern und Übertragen.",
                           L"Plus: dynamic wallpapers, emoji with Ctrl + Win + Space, back up and transfer."),
                     Font(S(12.5f), Weight::Regular, true), D2D1::RectF(c.left + S(40), y + S(2), c.right - S(40), y + S(24)), p.sub, true);
            break;
        }
        }
    }

    // What 3.1 adds, for those who already saw the 3.0 page.
    void drawNew31(ID2D1DeviceContext* dc, const D2D1_RECT_F& c, float cx) {
        AppPal p = Pal();
        title(dc, c, T(L"Neu in QuasarOS 3.1", L"New in QuasarOS 3.1"), L"");
        float y = c.top + S(100), x = cx - S(290);
        auto row = [&](int kind, const std::wstring& t1, const std::wstring& t2) {
            D2D1_RECT_F ir = RectF(x, y, S(50), S(50));
            if (kind == 0) qapps::DrawIcon(dc, L"shortcuts", ir);
            else if (kind == 4) qapps::DrawIcon(dc, L"clock", ir);
            else {
                FillSquircle(dc, D2D1::RectF(ir.left + S(3.5f), ir.top + S(3.5f), ir.right - S(3.5f), ir.bottom - S(3.5f)), S(10),
                             kind == 1 ? Hex(0xFF9500) : kind == 3 ? Hex(0x0A84FF) : Hex(0x2C2C2E));
                float mx = (ir.left + ir.right) / 2, my = (ir.top + ir.bottom) / 2;
                if (kind == 1) {   // Markup: a white arrow on orange
                    auto* b = Brush(dc, Hex(0xFFFFFF));
                    dc->DrawLine(D2D1::Point2F(mx - S(11), my + S(11)), D2D1::Point2F(mx + S(9), my - S(9)), b, S(3));
                    dc->DrawLine(D2D1::Point2F(mx + S(11), my - S(11)), D2D1::Point2F(mx + S(1), my - S(10)), b, S(3));
                    dc->DrawLine(D2D1::Point2F(mx + S(11), my - S(11)), D2D1::Point2F(mx + S(10), my - S(1)), b, S(3));
                } else if (kind == 3) {   // Live Text: text lines inside a viewfinder
                    auto* b = Brush(dc, Hex(0xFFFFFF));
                    float k = S(13);
                    dc->DrawLine(D2D1::Point2F(mx - k, my - k), D2D1::Point2F(mx - k + S(6), my - k), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx - k, my - k), D2D1::Point2F(mx - k, my - k + S(6)), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx + k, my + k), D2D1::Point2F(mx + k - S(6), my + k), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx + k, my + k), D2D1::Point2F(mx + k, my + k - S(6)), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx - S(7), my - S(4)), D2D1::Point2F(mx + S(7), my - S(4)), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx - S(7), my + S(1)), D2D1::Point2F(mx + S(7), my + S(1)), b, S(2.2f));
                    dc->DrawLine(D2D1::Point2F(mx - S(7), my + S(6)), D2D1::Point2F(mx + S(2), my + S(6)), b, S(2.2f));
                } else {           // tags: three coloured dots
                    const uint32_t col[3] = {0xFF3B30, 0xFFCC00, 0x0A84FF};
                    for (int i = 0; i < 3; ++i) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx - S(11) + i * S(11), my), S(6), S(6)), Brush(dc, Hex(col[i])));
                }
            }
            DrawText(dc, t1, Font(S(15), Weight::Semibold), D2D1::RectF(x + S(66), y + S(4), x + S(600), y + S(26)), p.text, true);
            DrawText(dc, t2, Font(S(12.5f)), D2D1::RectF(x + S(66), y + S(27), x + S(600), y + S(48)), p.sub, true);
            y += S(64);
        };
        row(1, T(L"Markieren", L"Markup"), T(L"Klick auf das Vorschaubild nach einem Bildschirmfoto: Pfeile, Text, Verpixeln, Zuschneiden",
                                          L"Click the thumbnail after a screenshot: arrows, text, pixelate, crop"));
        row(3, T(L"Live Text", L"Live Text"), T(L"Text aus Bildern und Bildschirmfotos kopieren, erkannt auf dem PC",
                                               L"Copy the text from pictures and screenshots, recognised on the PC"));
        row(0, T(L"Kurzbefehle", L"Shortcuts"), T(L"Mehrere Schritte auf einmal, von Hand, beim Start oder jeden Tag zur gleichen Zeit",
                                               L"Several steps at once, by hand, at start or every day at the same time"));
        row(4, T(L"Uhr", L"Clock"), T(L"Weltuhr, Wecker, Stoppuhr und Timer, der Timer auch in der Dynamic Island",
                                    L"World clock, alarms, stopwatch and timer, the timer also in the Dynamic Island"));
        row(2, T(L"Farb-Tags in Dateien", L"Colour tags in Files"), T(L"Rechtsklick → Tags, mit eigenen Namen; alles mit einer Farbe in der Seitenleiste",
                                                                    L"Right-click > Tags, with your own names; everything with one colour in the sidebar"));
        DrawText(dc, T(L"Dazu: Termine per Maus verschieben, Notizen, Termine und Timer aus Spotlight, Umrechnen, sicherer synchronisieren.",
                       L"Plus: drag events in Calendar, notes, events and timers from Spotlight, conversions, safer syncing."),
                 Font(S(12.5f), Weight::Regular, true), D2D1::RectF(c.left + S(40), y + S(2), c.right - S(40), y + S(24)), p.sub, true);
    }

    void set(const wchar_t* k, int v) { SetSettingI(k, v); ApplySettingChange(k); }

    void click(int id) {
        if (id >= 100 && id < 100 + kLangCount) { SettingsTestAction(std::wstring(L"lang:") + LangCode((Lang)(id - 100))); invalidate(); return; }
        if (id == 200 || id == 201) {
            bool d = id == 201;
            if (d != g.dark) {
                if (!g.headless) SetSystemDarkMode(d);
                g.dark = d;
                ClearIconCache();
                for (Layer* l : shell.layers) l->invalidate();
            }
            return;
        }
        if (id >= 300 && id <= 307) {
            if (id == 307) set(L"wallpaper", 0);
            else { SetSettingI(L"wallpaperPick", id - 300); ApplySettingChange(L"wallpaperPick"); if (!SettingI(L"wallpaper", 1)) set(L"wallpaper", 1); }
            return;
        }
        if (id == 310) { set(L"wallpaperDynamic", SettingI(L"wallpaperDynamic", 0) ? 0 : 1); return; }
        if (id == 400) { set(L"macDesktop", SettingI(L"macDesktop", 1) ? 0 : 1); return; }
        if (id == 401) { set(L"deskStacks", SettingI(L"deskStacks", 0) ? 0 : 1); return; }
        if (id == 402) { set(L"stageManager", SettingI(L"stageManager", 0) ? 0 : 1); return; }
        if (id == 403) { set(L"quickLook", SettingI(L"quickLook", 1) ? 0 : 1); return; }
        if (id == 500) { if (!AiSetupRunning() && !g.headless) AiSetupStart(); return; }
        if (id == 600) { finish(); qapps::Open(L"account"); return; }
    }

    void onMouseMove(float x2, float y2) override { mx = x2; my = y2; invalidate(); }
    void onMouseUp(float x2, float y2, int button) override {
        if (button != 0) return;
        if (PtIn(next, x2, y2)) { if (step == sNew) finish(); else go(step + 1); return; }
        if (PtIn(back, x2, y2)) { go(step - 1); return; }
        if (PtIn(skip, x2, y2)) { go(sNew); return; }
        for (auto& h2 : hits) if (PtIn(h2.r, x2, y2)) { click(h2.id); invalidate(); return; }
    }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_RETURN || vk == VK_RIGHT) { if (step == sNew) finish(); else go(step + 1); }
        else if (vk == VK_LEFT && step > 0 && !whatsNewOnly) go(step - 1);
        else if (vk == VK_ESCAPE) finish();
        return true;
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) { handled = true; if (step == sHello || step == sWall || step == sAi) invalidate(); }
        return 0;
    }
};

static Assistant* g_as = nullptr;

void Show(bool full) {
    if (!g_as) { g_as = new Assistant(); g_as->init(); }
    g_as->open(full);
}

bool IsOpen() { return g_as && g_as->visible(); }

static bool g_newUser = false;
void NoteFirstRun() { g_newUser = GetFileAttributesW((g.dataDir + L"\\settings.ini").c_str()) == INVALID_FILE_ATTRIBUTES; }

void MaybeShowAtStart() {
    bool newUser = g_newUser;
    if (g.testMode || g.headless) return;
    if (newUser && !SettingI(L"setupDone", 0)) { Show(true); return; }
    if (!newUser && (!SettingI(L"seen30", 0) || !SettingI(L"seen31", 0))) { SetSettingI(L"setupDone", 1); Show(false); }
}

void TestCmd(const std::wstring& cmd) {
    std::wistringstream ws(cmd);
    int st = 0;
    ws >> st;
    if (!g_as) { g_as = new Assistant(); g_as->init(); }
    g_as->open(true);
    g_as->step = std::clamp(st, 0, (int)sCount - 1);
    g_as->only31 = st == 99;   // "setup 99": the 3.1 page
    if (st == 99) { g_as->step = sNew; g_as->whatsNewOnly = true; }
    g_as->appear.snap(1);
    g_as->slide.snap(0);
    g_as->invalidate();
}

} // namespace q::setup
