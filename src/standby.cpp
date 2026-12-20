// QuasarOS - StandBy like on the iPhone: after a few minutes without input a full screen with a big
// clock, two widgets or a slideshow of the Pictures folder. Arrow keys or the mouse wheel switch the
// page; any other key, a click or moving the mouse ends it. Not over full-screen apps, games or
// videos (nor while an app keeps the display on). At night (22 to 6 h) everything is dimmed red.
// Settings: standby, standbyMin, standbyClock (0 digital, 1 analog, 2 thin), standbyColor,
// standbyLeft / standbyRight (widgets), standbyNight, standbyPage.
#include "shell.h"
#include "system.h"
#include "apps.h"
#include <powerbase.h>
#include <thread>
#include <atomic>
#pragma comment(lib, "powrprof.lib")

namespace q {
void DrawWidgetInto(ID2D1DeviceContext* dc, int type, bool wide, const D2D1_RECT_F& box);   // widgets.cpp

namespace standby {

namespace {

const int kPages = 3;   // clock, widgets, photos

struct WidgetChoice { int type; bool wide; const wchar_t* de; const wchar_t* en; };
const WidgetChoice kWidgets[] = {
    {1, false, L"Kalender", L"Calendar"}, {0, false, L"Uhr", L"Clock"}, {6, true, L"Wetter", L"Weather"},
    {4, false, L"Musik", L"Music"}, {57, true, L"Hardware", L"Hardware"}, {37, true, L"Weltuhr", L"World Clock"},
};

D2D1_COLOR_F ClockColor() {
    switch (SettingI(L"standbyColor", 1)) {
    case 0: return Hex(0xFFFFFF);
    case 2: return Hex(0xFF9F0A);
    case 3: return Hex(0xFFD60A);
    case 4: return Hex(0x30D158);
    case 5: return Hex(0x0A84FF);
    case 6: return Hex(0xBF5AF2);
    default: return Hex(0xFF453A);
    }
}

bool Night() {
    if (!SettingI(L"standbyNight", 1)) return false;
    SYSTEMTIME st;
    GetLocalTime(&st);
    return st.wHour >= 22 || st.wHour < 6;
}

// pictures of the Pictures folder, loaded in the background at screen size
struct Photo { std::vector<uint8_t> px; int w = 0, h = 0; };

class StandBy : public Layer {
public:
    bool open = false;
    Spring appear;
    int page = 0;
    POINT startPt{};
    HWND before = nullptr;
    double shownAt = 0, photoAt = 0;
    std::vector<std::wstring> photos;
    size_t photoIdx = 0;
    ComPtr<ID2D1Bitmap> photoBmp;
    std::shared_ptr<Photo> pending;     // loaded, turned into a bitmap at the next draw
    std::atomic<bool> loading{false};

    void init() {
        create(L"QuasarOS StandBy", true);
        appear.stiffness = 260; appear.damping = 30;
        shell.add(this);
    }
    void showNow(int pg, bool test) {
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        page = pg >= 0 ? pg % kPages : std::clamp(SettingI(L"standbyPage", 0), 0, kPages - 1);
        open = true;
        shownAt = NowSeconds();
        GetCursorPos(&startPt);
        before = GetForegroundWindow();
        appear.snap(test ? 1.0f : 0.0f);
        appear.target = 1;
        show(true, true);
        if (!test) {
            apps::ForceForeground(hwnd);
            SetTimer(hwnd, 1, 100, nullptr);    // the mouse moved: end
            SetTimer(hwnd, 2, 1000, nullptr);   // the clock
        }
        if (page == 2) nextPhoto();
        Log(L"standby: shown (page %d)", page);
    }
    void hide() {
        if (!open) return;
        open = false;
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        appear.target = 0;
        SetSettingI(L"standbyPage", page);
        if (before && IsWindow(before) && !g.headless) apps::ForceForeground(before);
        invalidate();
    }
    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) { show(false); photoBmp.Reset(); }
    }
    bool animating() const override { return !appear.settled(); }
    bool usesGlass() const override { return false; }

    void nextPhoto() {
        if (photos.empty()) {
            PWSTR p = nullptr;
            std::wstring dir;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &p))) dir = p;
            CoTaskMemFree(p);
            for (const std::wstring& d : {dir, dir + L"\\Camera Roll", dir + L"\\Eigene Aufnahmen", dir + L"\\Saved Pictures", dir + L"\\Screenshots"}) {
                for (const wchar_t* pat : {L"*.jpg", L"*.jpeg", L"*.png", L"*.webp"}) {
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileW((d + L"\\" + pat).c_str(), &fd);
                    if (h == INVALID_HANDLE_VALUE) continue;
                    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) photos.push_back(d + L"\\" + fd.cFileName); } while (FindNextFileW(h, &fd) && photos.size() < 400);
                    FindClose(h);
                }
            }
        }
        if (photos.empty() || loading.exchange(true)) return;
        std::wstring path = photos[photoIdx++ % photos.size()];
        int W = w, H = h;
        auto job = [this, path, W, H] {
            auto ph = std::make_shared<Photo>();
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ComPtr<IWICBitmapDecoder> dec;
            ComPtr<IWICBitmapFrameDecode> fr;
            ComPtr<IWICBitmapScaler> sc;
            ComPtr<IWICFormatConverter> cv;
            UINT iw = 0, ih = 0;
            if (SUCCEEDED(gfx.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw && ih) {
                float k = std::max((float)W / iw, (float)H / ih);   // fills the screen
                UINT tw = std::max(1u, (UINT)(iw * k)), th = std::max(1u, (UINT)(ih * k));
                if (SUCCEEDED(gfx.wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr.Get(), tw, th, WICBitmapInterpolationModeFant)) &&
                    SUCCEEDED(gfx.wic->CreateFormatConverter(&cv)) &&
                    SUCCEEDED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                    ph->px.resize((size_t)tw * th * 4);
                    if (SUCCEEDED(cv->CopyPixels(nullptr, tw * 4, (UINT)ph->px.size(), ph->px.data()))) { ph->w = (int)tw; ph->h = (int)th; }
                }
            }
            CoUninitialize();
            auto done = [this, ph] {
                loading = false;
                photoAt = NowSeconds();
                if (ph->w > 0) pending = ph;
                invalidate();
            };
            if (g.headless) done(); else PostToMain(done);
        };
        if (g.headless) job(); else std::thread(job).detach();
    }

    void drawClock(ID2D1DeviceContext* dc, D2D1_COLOR_F c, float a) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        float W = (float)w, H = (float)h;
        wchar_t date[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"dddd, d. MMMM", date, 64, nullptr);
        int style = std::clamp(SettingI(L"standbyClock", 0), 0, 2);
        D2D1_COLOR_F soft = Rgba(c.r, c.g, c.b, 0.7f * a);
        c.a = a;
        if (style == 1) {
            // analog: a big face on the left, the date on the right
            float cx = W * 0.32f, cy = H / 2, rad = H * 0.38f;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), Brush(dc, Rgba(1, 1, 1, 0.06f * a)));
            for (int i = 0; i < 60; ++i) {
                float an = i * 3.14159265f / 30, l = i % 5 ? rad * 0.04f : rad * 0.10f;
                dc->DrawLine(D2D1::Point2F(cx + sinf(an) * (rad - l - rad * 0.04f), cy - cosf(an) * (rad - l - rad * 0.04f)),
                             D2D1::Point2F(cx + sinf(an) * (rad - rad * 0.04f), cy - cosf(an) * (rad - rad * 0.04f)), Brush(dc, i % 5 ? soft : c), i % 5 ? S(2) : S(5));
            }
            double hr = (st.wHour % 12) + st.wMinute / 60.0, mn = st.wMinute + st.wSecond / 60.0;
            float ah = (float)(hr / 12 * 6.2831853), am = (float)(mn / 60 * 6.2831853), as = (float)(st.wSecond / 60.0 * 6.2831853);
            dc->DrawLine(D2D1::Point2F(cx, cy), D2D1::Point2F(cx + sinf(ah) * rad * 0.5f, cy - cosf(ah) * rad * 0.5f), Brush(dc, Rgba(1, 1, 1, a)), S(12));
            dc->DrawLine(D2D1::Point2F(cx, cy), D2D1::Point2F(cx + sinf(am) * rad * 0.78f, cy - cosf(am) * rad * 0.78f), Brush(dc, Rgba(1, 1, 1, a)), S(8));
            dc->DrawLine(D2D1::Point2F(cx - sinf(as) * rad * 0.12f, cy + cosf(as) * rad * 0.12f), D2D1::Point2F(cx + sinf(as) * rad * 0.86f, cy - cosf(as) * rad * 0.86f), Brush(dc, c), S(3));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(9), S(9)), Brush(dc, c));
            DrawText(dc, date, Font(H * 0.06f, Weight::Semibold), D2D1::RectF(W * 0.62f, H * 0.40f, W - S(40), H * 0.50f), c, true);
            wchar_t t[16];
            swprintf_s(t, L"%02d:%02d", st.wHour, st.wMinute);
            DrawText(dc, t, Font(H * 0.12f, Weight::Bold), D2D1::RectF(W * 0.62f, H * 0.50f, W - S(40), H * 0.66f), Rgba(1, 1, 1, a), true);
            return;
        }
        wchar_t t[16];
        swprintf_s(t, L"%d:%02d", st.wHour, st.wMinute);
        float size = H * (style == 2 ? 0.44f : 0.40f);
        DrawText(dc, date, Font(H * 0.05f, Weight::Semibold, true), D2D1::RectF(0, H * 0.14f, W, H * 0.24f), soft);
        DrawText(dc, t, Font(size, style == 2 ? Weight::Regular : Weight::Bold, true), D2D1::RectF(0, H * 0.22f, W, H * 0.82f), c);
    }

    void drawWidgets(ID2D1DeviceContext* dc, float a) {
        float W = (float)w, H = (float)h, gap = W * 0.04f;
        int n = (int)(sizeof(kWidgets) / sizeof(kWidgets[0]));
        int l = std::clamp(SettingI(L"standbyLeft", 0), 0, n - 1), r = std::clamp(SettingI(L"standbyRight", 2), 0, n - 1);
        float cw = (W - 3 * gap) / 2, chh = H * 0.62f, top = (H - chh) / 2;
        if (a < 0.999f) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a), nullptr);
        bool wasDark = g.dark;
        g.dark = true;   // on black the widgets are dark too, like StandBy on the iPhone
        DrawWidgetInto(dc, kWidgets[l].type, kWidgets[l].wide, D2D1::RectF(gap, top, gap + cw, top + chh));
        DrawWidgetInto(dc, kWidgets[r].type, kWidgets[r].wide, D2D1::RectF(2 * gap + cw, top, 2 * gap + 2 * cw, top + chh));
        g.dark = wasDark;
        if (a < 0.999f) dc->PopLayer();
    }

    void drawPhotos(ID2D1DeviceContext* dc, float a) {
        float W = (float)w, H = (float)h;
        if (pending) {
            ComPtr<ID2D1Bitmap> b;
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(pending->w, pending->h), pending->px.data(), pending->w * 4, bp, &b))) photoBmp = b;
            pending.reset();
        }
        if (!photoBmp) {
            DrawText(dc, photos.empty() ? T(L"Keine Bilder im Ordner „Bilder“", L"No pictures in the Pictures folder") : T(L"Wird geladen …", L"Loading…"),
                     Font(S(22), Weight::Semibold, true), D2D1::RectF(0, H / 2 - S(20), W, H / 2 + S(20)), Rgba(1, 1, 1, 0.6f * a));
            return;
        }
        D2D1_SIZE_F bs = photoBmp->GetSize();
        dc->DrawBitmap(photoBmp.Get(), D2D1::RectF((W - bs.width) / 2, (H - bs.height) / 2, (W + bs.width) / 2, (H + bs.height) / 2), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t t[16];
        swprintf_s(t, L"%d:%02d", st.wHour, st.wMinute);
        for (auto o : {D2D1::Point2F(0, S(2)), D2D1::Point2F(0, 0)})
            DrawText(dc, t, Font(H * 0.10f, Weight::Bold), D2D1::RectF(S(48) + o.x, H - H * 0.17f + o.y, W, H - S(30) + o.y), o.y > 0 ? Rgba(0, 0, 0, 0.35f * a) : Rgba(1, 1, 1, a));
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        dc->Clear(D2D1::ColorF(0, 0, 0, a));
        if (page == 0) drawClock(dc, ClockColor(), a);
        else if (page == 1) drawWidgets(dc, a);
        else drawPhotos(dc, a);
        // page dots
        float W = (float)w, H = (float)h;
        for (int i = 0; i < kPages; ++i)
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(W / 2 + (i - 1) * S(16), H - S(26)), S(4), S(4)), Brush(dc, Rgba(1, 1, 1, (i == page ? 0.85f : 0.3f) * a)));
        if (Night()) {
            // night: white becomes a dim red, black stays black
            dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_MIN);
            dc->FillRectangle(D2D1::RectF(0, 0, W, H), Brush(dc, Rgba(0.55f, 0.05f, 0.04f, 1)));
            dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        }
    }

    void turn(int d) {
        page = (page + d + kPages) % kPages;
        if (page == 2 && !photoBmp) nextPhoto();
        invalidate();
    }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_LEFT || vk == VK_UP) turn(-1);
        else if (vk == VK_RIGHT || vk == VK_DOWN || vk == VK_SPACE) turn(1);
        else hide();
        return true;
    }
    void onWheel(float delta) override { turn(delta < 0 ? 1 : -1); GetCursorPos(&startPt); }
    void onMouseDown(float, float, int) override { hide(); }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1 && open) {
            POINT p;
            GetCursorPos(&p);
            if (std::abs(p.x - startPt.x) > Si(14) || std::abs(p.y - startPt.y) > Si(14)) hide();
            handled = true;
        }
        if (msg == WM_TIMER && wp == 2 && open) {
            if (page == 2 && NowSeconds() - photoAt > 12) nextPhoto();
            invalidate();
            handled = true;
        }
        return 0;
    }
    void onActivate(bool active) override {
        // another window came to the front (a notification, a call): StandBy steps aside
        if (!active && open && NowSeconds() - shownAt > 1.0) hide();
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

void ShowNow() { Get()->showNow(-1, false); }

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

void TestShow(int page) { Get()->showNow(page, true); }

} // namespace standby
} // namespace q
