// QuasarOS - offscreen tests (--headless "<script>" <outdir>).
// The layers are created as usual but never shown: a fixed picture stands in for the screen, input
// is simulated by calling the layers directly and every "shot" composites the visible layers into
// a PNG. Nothing appears on the screen, nothing takes the focus and Windows is not changed, so it
// can run while the user is using the PC.
//
// Script commands (separated by ';'):
//   frames <n>                 advance animations by n frames of 1/60 s
//   wait <ms>                  keep running for a while (icons and the app list load meanwhile)
//   shot <name.png>            save the current picture
//   dock-move <x> <y> | dock-down <x> <y> | dock-up <x> <y> | dock-leave   (screen pixels)
//   menu <index>               open a menu bar menu
//   spotlight                  open Spotlight;  type <text>  types into it
//   control                    open Control Center
//   settings <page>            open the settings window
//   fx <genie|genie-out|zoom|fly> <0..1>   a frame of a window animation
//   update                     the "new version" card
//   app <id> [command]         open a built-in app (notes, reminders, calendar, calculator, activity,
//                              screentime, account) or send it a test command
//   aisetup                    the "set up Quasar Intelligence" card (plan in the log, nothing installed)
//   key <vk>                   a key press to the newest visible layer (e.g. 27 = Esc)
//   lang <en|de|ru|zh|hi|ar>   switch the UI language at run time (saved like the settings do)
//   langmenu                   open the language pop-up of the settings window (General page)
//   island <tokens> | island-move/-down/-up <x> <y> | island-leave | island-outside | island-copy <text> ...
//                              Dynamic Island (see IslandHeadlessCommand in island.cpp)
//   Quasar Intelligence (aidemo.cpp; actions are only logged):
//   writing <text> | writing-run <action> | assistant <question> | assistant-open | assistant-close |
//   ai-wait <seconds> | voice-render <file.wav>|<language>|<text>
#include "shell.h"
#include "capture.h"
#include "snapshot.h"
#include "menubar.h"
#include "dock.h"
#include "windowfx.h"
#include "island.h"
#include "ai.h"
#include "aisetup.h"
#include "winarrange.h"
#include "switcher.h"
#include "iconstyle.h"
#include "widgetkit.h"
#include "clipboard.h"
#include "qapps.h"
#include "quicklook.h"
#include "emoji.h"
#include "stage.h"
#include "setup.h"
#include "markup.h"
#include "livetext.h"
#include "islandint.h"
namespace q::standby { void TestShow(int page); void TestCmd(const std::wstring& cmd); }
namespace q { void ControlCenterTestEdit(); void HeadlessUpdateInfo(int which); }
namespace q { void ToggleNotificationCenter(); void ShowDownloadsStack(int, int); void ShowDesktopWidgetsGallery(); void WidgetsTestCategory(int, bool); void WidgetsTestTick(); void WidgetsTestEdit(int, int, int, int, int); void WidgetsTestStack(int, int, int); void WidgetsTestArrange(); namespace macdesk { void AppyTest(const std::wstring&, int); void ApplySettings(); } namespace macdesk { void Start(); } }
#include <sstream>

namespace q {

void HeadlessUpdateCard();   // update.cpp
void SettingsTestAction(const std::wstring& action);   // settings.cpp

static void Frames(int n) {
    for (int i = 0; i < n; ++i) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        auto copy = shell.layers;
        for (Layer* l : copy) { l->update(1.0f / 60.0f); l->stepGlass(1.0f / 60.0f); }
        Sleep(1);
    }
}

static bool Shot(const std::wstring& path) {
    std::vector<uint8_t> img;
    int W = 0, H = 0;
    if (!capture.readback(img, W, H)) return false;
    RECT desk = capture.desktopRect();
    for (Layer* l : shell.layers) {
        if (!l->visible()) continue;
        std::vector<uint8_t> px;
        if (!RenderLayerPixels(l, px)) continue;
        int ox = l->x - desk.left, oy = l->y - desk.top;
        for (int y = 0; y < l->h; ++y) {
            int dy = oy + y;
            if (dy < 0 || dy >= H) continue;
            for (int x = 0; x < l->w; ++x) {
                int dx = ox + x;
                if (dx < 0 || dx >= W) continue;
                const uint8_t* s = px.data() + ((size_t)y * l->w + x) * 4;
                uint8_t* d = img.data() + ((size_t)dy * W + dx) * 4;
                float a = s[3] / 255.0f;
                for (int c = 0; c < 3; ++c) d[c] = (uint8_t)std::clamp(s[c] + d[c] * (1.0f - a), 0.0f, 255.0f);
            }
        }
    }
    for (size_t i = 3; i < img.size(); i += 4) img[i] = 255;
    return SavePng(path, img.data(), W, H, W * 4);
}

// The real screen (Desktop Duplication) with the live pictures of what is behind painted into r,
// as the glass sees it there (wincap.h). masked=false: the plain screen. No window appears.
static bool LiveCap(const RECT& r, const std::wstring& path, bool masked) {
    capture.setMasked(true);
    capture.forgetFrame();
    if (!capture.start(g.mainWnd)) return false;
    auto pump = [](double secs) {
        double end = NowSeconds() + secs;
        while (NowSeconds() < end) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            Sleep(15);
        }
    };
    if (masked) capture.setMasks({r}, {}, {}, {});
    else capture.setMasks({}, {}, {}, {});
    pump(1.0);
    capture.loadWallpaper();
    pump(2.0);
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    bool ok = capture.readback(px, w, h);
    capture.stop();
    capture.setMasked(false);
    if (!ok) return false;
    RECT d = capture.desktopRect();
    int x0 = std::clamp<int>(r.left - d.left, 0, w), y0 = std::clamp<int>(r.top - d.top, 0, h);
    int x1 = std::clamp<int>(r.right - d.left, 0, w), y1 = std::clamp<int>(r.bottom - d.top, 0, h);
    if (x1 <= x0 || y1 <= y0) return false;
    return SavePng(path, px.data() + ((size_t)y0 * w + x0) * 4, x1 - x0, y1 - y0, w * 4);
}

// GPU time of the glass pass alone, per visible glass layer (median of n runs, in the log).
static void GlassBench(int n) {
    for (Layer* l : shell.layers) {
        if (!l->visible() || !l->usesGlass()) continue;
        std::vector<GlassShape> shapes;
        l->glassShapes(shapes);
        if (shapes.empty()) continue;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = l->w; td.Height = l->h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11Query> dj, t0, t1;
        if (FAILED(gfx.dev->CreateTexture2D(&td, nullptr, &tex))) continue;
        gfx.dev->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        gfx.dev->CreateQuery(&qd, &dj);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        gfx.dev->CreateQuery(&qd, &t0);
        gfx.dev->CreateQuery(&qd, &t1);
        std::vector<double> us;
        for (int i = 0; i < n; ++i) {
            GpuLock lock;
            auto* c = gfx.ctx.Get();
            c->Begin(dj.Get());
            c->End(t0.Get());
            for (int k = 0; k < 8; ++k) l->renderGlass(rtv.Get());
            c->End(t1.Get());
            c->End(dj.Get());
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            UINT64 a = 0, b = 0;
            while (c->GetData(dj.Get(), &d, sizeof(d), 0) == S_FALSE) Sleep(0);
            while (c->GetData(t0.Get(), &a, sizeof(a), 0) == S_FALSE) Sleep(0);
            while (c->GetData(t1.Get(), &b, sizeof(b), 0) == S_FALSE) Sleep(0);
            if (!d.Disjoint && d.Frequency) us.push_back((double)(b - a) * 1e6 / (double)d.Frequency / 8);
        }
        if (us.empty()) continue;
        std::sort(us.begin(), us.end());
        wchar_t nm[128] = {};
        GetWindowTextW(l->hwnd, nm, 128);
        Log(L"glass-bench: %s %dx%d, %d shapes: median %.1f us, best %.1f us", nm, l->w, l->h, (int)shapes.size(), us[us.size() / 2], us.front());
    }
}

static Layer* Newest() {
    for (auto it = shell.layers.rbegin(); it != shell.layers.rend(); ++it)
        if ((*it)->visible() && *it != (Layer*)menubar && *it != (Layer*)dock) return *it;
    return nullptr;
}

// Redraw checks, the tone of the glass, the settings file and the window regions while glass moves.
static int GlassSelfTest(const std::wstring& outDir, const std::wstring& background) {
    int bad = 0;
    auto check = [&](const wchar_t* what, bool ok) { Log(L"glass-selftest: %s %s", ok ? L"ok" : L"FAILED", what); if (!ok) ++bad; };
    bool wasDark = g.dark;
    auto fill = [&](uint8_t v, const wchar_t* name) {
        std::vector<uint8_t> px(64 * 64 * 4, v);
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
        SavePng(outDir + L"\\" + name, px.data(), 64, 64, 64 * 4);
        capture.loadStatic(outDir + L"\\" + name);
        for (Layer* l : shell.layers) l->checkInk();
        Frames(60);
    };
    g.dark = false;
    fill(20, L"st-dark.png");

    // Only changes the glass can see redraw it.
    RECT mon = g.monitor;
    int band = mon.bottom - dock->reservedHeight();
    D2D1_RECT_F bar = dock->barRect();
    LONG mid = dock->x + (LONG)((bar.left + bar.right) / 2);
    check(L"Dock: a window above it does not redraw it", !dock->glassTouched({RECT{mon.left, mon.top, mon.right, band}}));
    check(L"Dock: a change behind it does", dock->glassTouched({RECT{mid - 5, band + 10, mid + 5, band + 20}}));

    menubar->testOpen(0);
    Frames(2);
    Layer* menu = Newest();
    std::vector<uint8_t> px;
    if (menu) RenderLayerPixels(menu, px);   // on the screen show() draws the first frame
    check(L"menu: takes the whole layer while it grows", menu && menu->hitRegion().empty());
    check(L"menu: dark glass over a dark picture", menu && menu->inkDark());
    Frames(60);
    check(L"menu: window region is the menu again", menu && menu->hitRegion().size() == 1);
    if (menu && menu->hitRegion().size() == 1) {
        D2D1_RECT_F r = menu->hitRegion()[0].r;
        LONG right = menu->x + (LONG)r.right, top = menu->y + (LONG)r.top;
        check(L"menu: a change next to it redraws it", menu->glassTouched({RECT{right + 5, top + 20, right + 10, top + 30}}));
        check(L"menu: a change far away does not", !menu->glassTouched({RECT{right + Si(200), top + 20, right + Si(210), top + 30}}));
    }
    fill(235, L"st-bright.png");
    check(L"menu: light glass over a bright picture", menu && !menu->inkDark());
    check(L"Dock: dark ink over a bright picture", !dock->inkDark());
    g.dark = true;
    fill(235, L"st-bright.png");
    check(L"menu: stays dark in dark mode", menu && menu->inkDark());
    check(L"Dock: dark ink over a bright picture in dark mode", !dock->inkDark());
    g.dark = false;
    fill(20, L"st-dark.png");
    if (menu) RenderLayerPixels(menu, px);
    check(L"the system theme is untouched by drawing", !g.dark && !SystemDark());

    // Light and press of the pointer come and go.
    if (menu) {
        menu->pointer((float)menu->w / 2, (float)menu->h / 2, true, false);
        check(L"pointer: moving while the light comes up", menu->moving());
        Frames(90);
        check(L"pointer: at rest afterwards", !menu->moving());
        menu->pointerGone();
        Frames(90);
        check(L"pointer: at rest after it left", !menu->moving());
    }
    CloseAllPopups();

    // glass.ini: the old default becomes the value menus really had, a chosen one stays.
    std::wstring dir = g.dataDir;
    GlassParams keep = glassParams;
    g.dataDir = outDir;
    auto roundTrip = [&](float frost, int version) {
        KeyFile k;
        k.setf(L"frost", frost);
        if (version) k.seti(L"version", version);
        k.save(outDir + L"\\glass.ini");
        GlassParams p;
        p.load();
        return p.frost;
    };
    float oldDefault = roundTrip(2.5f, 0), none = roundTrip(0.0f, 0), chosen = roundTrip(2.5f, 2);
    GlassParams saved;
    saved.frost = 2.5f;
    saved.save();
    GlassParams again;
    again.load();
    DeleteFileW((outDir + L"\\glass.ini").c_str());
    g.dataDir = dir;   // the log is there too
    glassParams = keep;
    check(L"menu blur: old default 2.5 becomes 6", std::fabs(oldDefault - 6.0f) < 0.01f);
    check(L"menu blur: 0 stays 0", none < 0.01f);
    check(L"menu blur: 2.5 chosen in 3.2 stays", std::fabs(chosen - 2.5f) < 0.01f);
    check(L"menu blur: saved and read back", std::fabs(again.frost - 2.5f) < 0.01f);
    g.dark = wasDark;
    DeleteFileW((outDir + L"\\st-dark.png").c_str());
    DeleteFileW((outDir + L"\\st-bright.png").c_str());
    capture.loadStatic(background);
    for (Layer* l : shell.layers) l->checkInk();
    Frames(30);
    Log(L"glass-selftest: %d problem(s)", bad);
    return bad;
}

int RunHeadless(const std::wstring& script, const std::wstring& outDir, const std::wstring& background) {
    g.headless = true;
    g.testMode = true;
    CreateDirectoryW(outDir.c_str(), nullptr);
    if (!capture.loadStatic(background)) { Log(L"headless: background %s not loaded", background.c_str()); return 2; }
    menubar = new MenuBar();
    dock = new Dock();
    if (!menubar->init() || !dock->init()) { Log(L"headless: init failed"); return 3; }
    shell.add(menubar);
    shell.add(dock);
    g.shellRunning = true;   // features check this; nothing of Windows is changed in headless mode
    Frames(10);
    std::wstringstream all(script);
    std::wstring cmd;
    int fails = 0;
    while (std::getline(all, cmd, L';')) {
        while (!cmd.empty() && cmd.front() == L' ') cmd.erase(cmd.begin());
        while (!cmd.empty() && cmd.back() == L' ') cmd.pop_back();
        if (cmd.empty()) continue;
        std::wstringstream ws(cmd);
        std::wstring op;
        ws >> op;
        auto rest = [&] { std::wstring r; std::getline(ws, r); if (!r.empty() && r[0] == L' ') r.erase(0, 1); return r; };
        auto local = [&](float sx, float sy, float& lx, float& ly) { lx = sx - dock->x; ly = sy - dock->y; };
        if (op == L"frames") { int n = 1; ws >> n; Frames(n); }
        else if (op == L"wait") {   // lets background work finish (icons, app list)
            int ms = 0;
            ws >> ms;
            double end = NowSeconds() + ms / 1000.0;
            while (NowSeconds() < end) Frames(1);
        }
        else if (op == L"shot") {
            std::wstring name = rest();
            bool ok = Shot(outDir + L"\\" + name);
            Log(L"headless: shot %s %s", name.c_str(), ok ? L"ok" : L"FAILED");
            if (!ok) ++fails;
        }
        else if (op == L"livecap" || op == L"rawcap") {   // livecap x y w h name.png
            int x = 0, y = 0, cw = 0, chh = 0;
            std::wstring name;
            ws >> x >> y >> cw >> chh >> name;
            bool ok = LiveCap(RECT{x, y, x + cw, y + chh}, outDir + L"\\" + name, op == L"livecap");
            Log(L"headless: %s %s %s (live pictures %d)", op.c_str(), name.c_str(), ok ? L"ok" : L"FAILED", (int)capture.live());
            if (!ok) ++fails;
        }
        else if (op == L"dock-move" || op == L"dock-down" || op == L"dock-up") {
            float sx = 0, sy = 0, lx, ly;
            ws >> sx >> sy;
            local(sx, sy, lx, ly);
            if (op == L"dock-move") dock->onMouseMove(lx, ly);
            else if (op == L"dock-down") dock->onMouseDown(lx, ly, 0);
            else dock->onMouseUp(lx, ly, 0);
        }
        else if (op == L"dock-leave") dock->onMouseLeave();
        else if (op == L"dock-items") { if (dock) dock->logItems(); }
        else if (op == L"dock-selftest") { if (dock) fails += dock->selfTest(); }
        else if (op == L"dock-refresh") { if (dock) { dock->applySettings(); dock->refresh(); } }   // settings + what the refresh timer does (headless has none)
        else if (op == L"pointer") {   // pointer <x> <y> [down|up]: over the newest layer (screen pixels), with its light and press
            float px = 0, py = 0;
            std::wstring act;
            ws >> px >> py >> act;
            if (Layer* l = Newest()) {
                px -= l->x; py -= l->y;
                l->pointer(px, py, act == L"down", act == L"up");
                l->onMouseMove(px, py);
                if (act == L"down") l->onMouseDown(px, py, 0);
                if (act == L"up") l->onMouseUp(px, py, 0);
            }
        }
        else if (op == L"banner") {   // a made-up notification banner
            isl::NotifyItem ni;
            ni.app = L"Messages"; ni.title = L"Anna"; ni.text = rest(); ni.at = NowSeconds();
            isl::BannerShow(ni);
        }
        else if (op == L"dock-light") { float px = 0, py = 0; int dn = 0; ws >> px >> py >> dn; dock->pointer(px - dock->x, py - dock->y, dn != 0, dn == 0); }
        else if (op == L"bg") {   // another picture behind the glass
            if (!capture.loadStatic(rest())) { Log(L"headless: picture not loaded"); ++fails; }
            for (Layer* l : shell.layers) { l->checkInk(); l->invalidate(); }
        }
        else if (op == L"glass") { std::wstring k; float v = 0; ws >> k >> v; glassParams.set(k, v); }   // for this run only
        else if (op == L"glass-selftest") fails += GlassSelfTest(outDir, background);
        else if (op == L"glass-bench") { int n = 200; ws >> n; GlassBench(std::max(1, n)); }
        else if (op == L"menu") { int i = 0; ws >> i; menubar->testOpen(i); }
        else if (op == L"tray") { int n = 0; ws >> n; menubar->testTray(n); }
        else if (op == L"battery") { int p = 50, c = 0, l = 0; ws >> p >> c >> l; menubar->testBattery(p, c != 0, l != 0); }
        else if (op == L"batterymenu") menubar->testOpenBattery();
        else if (op == L"switcher") { int n = 1; ws >> n; for (int i = 0; i < n; ++i) switcher::Next(); switcher::ShowNow(); }
        else if (op == L"switcher-close") switcher::Cancel();
        else if (op == L"sounds") {   // the interface sounds as WAV files
            SaveUiSoundWav(UiSound::Pop, outDir + L"\\pop.wav");
            SaveUiSoundWav(UiSound::Shutter, outDir + L"\\shutter.wav");
            SaveUiSoundWav(UiSound::Poof, outDir + L"\\poof.wav");
        }
        else if (op == L"macdesk") macdesk::Start();
        else if (op == L"iconstyle") { int k = 0, hue = 200; ws >> k >> hue; SetSettingI(L"iconStyle", k); SetSettingI(L"iconHue", hue); style::Reload(); }
        else if (op == L"customize") style::ShowCustomize();
        else if (op == L"macdesk-stacks") { SetSettingI(L"deskStacks", 1); macdesk::Start(); }
        else if (op == L"widgets") ShowDesktopWidgetsGallery();
        else if (op == L"widgets-tick") { int n = 1; ws >> n; for (int i = 0; i < n; ++i) { WidgetsTestTick(); double e = NowSeconds() + 1; while (NowSeconds() < e) Frames(1); } }
        else if (op == L"wclick") { int t = 0; float x = 0, y = 0, w = 158; ws >> t >> x >> y >> w; wk::ClickExtra(t, S(x), S(y), D2D1::RectF(0, 0, S(w), S(158))); }
        else if (op == L"wkey") { int vk = 0; ws >> vk; wk::KeyExtra((UINT)vk); }
        else if (op == L"wtype") { for (wchar_t c : rest()) wk::CharExtra(c); }
        else if (op == L"appy") { int so = -1; ws >> so; macdesk::AppyTest(rest(), so); }
        else if (op == L"deskappy") { int on = 0; ws >> on; SetSettingI(L"deskAppy", on); macdesk::ApplySettings(); }
        else if (op == L"wedit") { int i = 0, sc = 100, st = -1, hu = 210, op2 = 100; ws >> i >> sc >> st >> hu >> op2; WidgetsTestEdit(i, sc, st, hu, op2); }
        else if (op == L"wstack") { int a = 0, b = 1, t = 0; ws >> a >> b >> t; WidgetsTestStack(a, b, t); }
        else if (op == L"warrange") WidgetsTestArrange();
        else if (op == L"clip-add") clip::TestAdd(rest(), false);
        else if (op == L"clip-pic") clip::TestAdd(L"", true);
        else if (op == L"standby") { int pg = 0; ws >> pg; standby::TestShow(pg); }
        else if (op == L"sb") standby::TestCmd(rest());
        else if (op == L"app") qapps::TestCmd(rest());
        else if (op == L"ql") quicklook::TestCmd(rest());
        else if (op == L"markup") markup::TestCmd(rest());
        else if (op == L"livetext") livetext::TestCmd(rest());   // livetext <picture>: OCR, the result goes to the log   // markup open <png> | draw ... | save   // ql show <path|path...> | next | close
        else if (op == L"emoji") emoji::TestCmd(rest());
        else if (op == L"stage") stage::TestCmd(rest());
        else if (op == L"setup") setup::TestCmd(rest());
        else if (op == L"dark") { int d = 0; ws >> d; g.dark = d != 0; for (auto* l : shell.layers) l->invalidate(); }   // theme for the test only   // app <id> [command]: the built-in apps (qapps.cpp)
        else if (op == L"cc") { int r = 0; ws >> r; ToggleControlCenter(g.monitor.right - 60); }
        else if (op == L"cc-edit") ControlCenterTestEdit();
        else if (op == L"update-info") { int w = 0; ws >> w; HeadlessUpdateInfo(w); }
        else if (op == L"widgets-cat") { int c = 0; ws >> c; WidgetsTestCategory(c, false); }
        else if (op == L"widgets-place") { int c = 0; ws >> c; WidgetsTestCategory(c, true); }
        else if (op == L"stack") ShowDownloadsStack(g.monitor.right - Si(420), dock->y + (int)dock->barRect().top);
        else if (op == L"nc") {   // Notification Center with three made-up notifications
            IslandNotify(L"Mail", L"Lisa Weber", L"Hast du die Unterlagen für morgen schon angeschaut?", L"C:\\Windows\\explorer.exe");
            IslandNotify(L"Kalender", L"Team-Meeting", L"Beginnt in 15 Minuten", L"C:\\Windows\\explorer.exe");
            IslandNotify(L"QuasarOS", L"Update bereit", L"QuasarOS 2.1 ist da.", L"");
            ToggleNotificationCenter();
        }
        else if (op == L"greenmenu") { int px = 400, py = 300; ws >> px >> py; arrange::ShowMenu(g.mainWnd, POINT{px, py}); }
        else if (op == L"spotlight") ToggleSpotlight();
        else if (op == L"type") { std::wstring t = rest(); if (Layer* l = Newest()) for (wchar_t c : t) l->onChar(c); }
        else if (op == L"key") { int vk = 0; ws >> vk; if (Layer* l = Newest()) { l->onKey((UINT)vk, true); l->onKey((UINT)vk, false); } }
        else if (op == L"control") ToggleControlCenter(g.monitor.right - Si(60));
        else if (op == L"settings") OpenSettings(rest());
        else if (op == L"setting") { std::wstring k; ws >> k; std::wstring v = rest(); while (!v.empty() && v[0] == L' ') v.erase(0, 1); SetSettingS(k.c_str(), v); }
        else if (op == L"fx") { std::wstring kind; float p = 0.5f; ws >> kind >> p; fx::DebugFrame(kind, p); }
        else if (op == L"update") HeadlessUpdateCard();
        else if (op == L"aisetup") HeadlessAiSetupCard();
        else if (op == L"lang") SettingsTestAction(L"lang:" + rest());
        else if (op == L"langmenu") SettingsTestAction(L"langmenu");
        else if (op.rfind(L"island", 0) == 0) {   // Dynamic Island
            if (!IslandHeadlessCommand(op, rest())) { Log(L"headless: unknown command %s", op.c_str()); ++fails; }
        }
        else if (AiHeadlessCommand(op, rest(), fails)) {}   // Quasar Intelligence (ai.h)
        else { Log(L"headless: unknown command %s", op.c_str()); ++fails; }
    }
    Log(L"headless: done, %d problem(s)", fails);
    return fails ? 1 : 0;
}

} // namespace q
