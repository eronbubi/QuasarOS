// QuasarOS - Control Center: network, focus, appearance, display brightness, sound, now playing.
#include "shell.h"
#include "island.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <wlanapi.h>
#include <thread>
#include <atomic>

#pragma comment(lib, "dxva2.lib")

namespace q {

namespace media {
struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };
void SetPolling(bool on);
Info Get();
int Version();
void Command(int c);
}

// ---- Volume ---------------------------------------------------------------
static ComPtr<IAudioEndpointVolume> Endpoint() {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return nullptr;
    ComPtr<IMMDevice> dev;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return nullptr;
    ComPtr<IAudioEndpointVolume> v;
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)v.GetAddressOf());
    return v;
}

// ---- Brightness (DDC/CI for external monitors) ------------------------------
static std::atomic<int> g_bright{-1};       // 0..100, -1 unknown / unsupported
static std::atomic<int> g_brightWant{-1};
static std::atomic<bool> g_brightThread{false};

static void BrightnessWorker() {
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DWORD n = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(mon, &n) || !n) { g_bright = -2; return; }
    std::vector<PHYSICAL_MONITOR> pm(n);
    if (!GetPhysicalMonitorsFromHMONITOR(mon, n, pm.data())) { g_bright = -2; return; }
    DWORD mn = 0, cur = 0, mx = 100;
    if (!GetMonitorBrightness(pm[0].hPhysicalMonitor, &mn, &cur, &mx) || mx <= mn) {
        g_bright = -2;
        DestroyPhysicalMonitors(n, pm.data());
        return;
    }
    g_bright = (int)((cur - mn) * 100 / (mx - mn));
    for (;;) {
        Sleep(120);
        int want = g_brightWant.exchange(-1);
        if (want >= 0) {
            SetMonitorBrightness(pm[0].hPhysicalMonitor, mn + (DWORD)(want * (mx - mn) / 100));
            g_bright = want;
        }
    }
}

// ---- Network status -------------------------------------------------------
static std::wstring WifiName() {
    HANDLE h = nullptr;
    DWORD ver = 0;
    std::wstring name;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return name;
    PWLAN_INTERFACE_INFO_LIST list = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &list) == ERROR_SUCCESS && list) {
        for (DWORD i = 0; i < list->dwNumberOfItems && name.empty(); ++i) {
            if (list->InterfaceInfo[i].isState != wlan_interface_state_connected) continue;
            PWLAN_CONNECTION_ATTRIBUTES ca = nullptr;
            DWORD sz = 0;
            if (WlanQueryInterface(h, &list->InterfaceInfo[i].InterfaceGuid, wlan_intf_opcode_current_connection, nullptr, &sz,
                                   (PVOID*)&ca, nullptr) == ERROR_SUCCESS && ca) {
                auto& ssid = ca->wlanAssociationAttributes.dot11Ssid;
                name = Utf8ToWide(std::string((const char*)ssid.ucSSID, ssid.uSSIDLength));
                WlanFreeMemory(ca);
            }
        }
        WlanFreeMemory(list);
    }
    WlanCloseHandle(h, nullptr);
    return name;
}

static void SetDarkMode(bool dark) { SetSystemDarkMode(dark); }

class ControlCenter : public Layer {
public:
    bool open = false;
    double openedAt = 0;
    Spring appear;
    int anchorRight = 0;
    float volume = 0.5f;
    bool muted = false;
    std::wstring wifi;
    int dragging = 0;          // 1 display, 2 sound
    int mediaVersion = -1;

    struct Mod { D2D1_RECT_F r; int id; };
    std::vector<Mod> mods;
    enum { mNet, mFocus, mAppearance, mDisplay, mSound, mMedia };

    float panelW() const { return S(332); }
    float margin() const { return S(36); }

    void init() {
        create(L"QuasarOS Control Center", true);
        appear.stiffness = 520; appear.damping = 32;
        shell.add(this);
    }

    void layout() {
        mods.clear();
        float m = margin(), gap = S(10), half = (panelW() - gap) / 2;
        float yy = m;
        mods.push_back({RectF(m, yy, half, S(150)), mNet});
        mods.push_back({RectF(m + half + gap, yy, half, S(70)), mFocus});
        mods.push_back({RectF(m + half + gap, yy + S(80), half, S(70)), mAppearance});
        yy += S(160);
        if (g_bright >= 0 || g_bright == -1) { mods.push_back({RectF(m, yy, panelW(), S(64)), mDisplay}); yy += S(74); }
        mods.push_back({RectF(m, yy, panelW(), S(64)), mSound});
        yy += S(74);
        mods.push_back({RectF(m, yy, panelW(), S(76)), mMedia});
        yy += S(76);
        int W = (int)(panelW() + 2 * m), H = (int)(yy + m);
        RECT mon = g.monitor;
        int lx = std::min(anchorRight + (int)m - W + Si(8), (int)mon.right - W + (int)m - Si(8));
        setBounds(lx, mon.top + Si(26) + Si(4) - (int)m, W, H);
        std::vector<RegionRect> rr;
        for (auto& md : mods) rr.push_back({D2D1::RectF(md.r.left - S(4), md.r.top - S(4), md.r.right + S(4), md.r.bottom + S(4)), S(24)});
        setHitRegion(rr);
    }

    void refresh() {
        if (auto ep = Endpoint()) {
            ep->GetMasterVolumeLevelScalar(&volume);
            BOOL mu = FALSE;
            ep->GetMute(&mu);
            muted = mu != 0;
        }
        wifi = WifiName();
    }

    void toggle(int anchor) {
        if (open) { close(); return; }
        anchorRight = anchor;
        if (!g_brightThread.exchange(true)) std::thread(BrightnessWorker).detach();
        refresh();
        media::SetPolling(true);
        layout();
        open = true;
        openedAt = NowSeconds();
        appear.snap(0);
        appear.target = 1;
        show(true, true);
        apps::ForceForeground(hwnd);
        SetTimer(hwnd, 2, 500, nullptr);
    }

    void close() {
        if (!open) return;
        open = false;
        KillTimer(hwnd, 2);
        media::SetPolling(false);
        show(false);
    }

    bool animating() const override { return !appear.settled(); }
    void update(float dt) override { appear.step(dt); }
    float appearScale() const override { return 0.94f + 0.06f * appear.x; }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F((float)w, 0); }   // grows from the menu bar icon

    void glassShapes(std::vector<GlassShape>& out) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        int gid = 0;
        for (auto& md : mods) {
            GlassShape s;
            float k = (1.0f - a) * S(10);
            s.rect = D2D1::RectF(md.r.left + k, md.r.top + k * 0.5f, md.r.right - k, md.r.bottom - k * 0.5f);
            s.radius = S(22);
            s.opacity = a;
            s.regular = true;
            s.tintBoost = 0.34f;
            s.blurPx = 6;
            s.group = gid++ % 4;
            out.push_back(s);
        }
    }

    void slider(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& title, float v, int icon, float a) {
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a);
        DrawText(dc, title, Font(S(13), Weight::Semibold), D2D1::RectF(r.left + S(16), r.top + S(4), r.right, r.top + S(26)), label);
        D2D1_RECT_F tr = D2D1::RectF(r.left + S(14), r.top + S(30), r.right - S(14), r.top + S(54));
        float th = tr.bottom - tr.top;
        dc->FillRoundedRectangle(D2D1_ROUNDED_RECT{tr, th / 2, th / 2}, Brush(dc, g.dark ? Rgba(1, 1, 1, 0.14f * a) : Rgba(0, 0, 0, 0.16f * a)));
        float fw = std::max(th, (tr.right - tr.left) * std::clamp(v, 0.0f, 1.0f));
        D2D1_RECT_F fr = D2D1::RectF(tr.left, tr.top, tr.left + fw, tr.bottom);
        dc->FillRoundedRectangle(D2D1_ROUNDED_RECT{fr, th / 2, th / 2}, Brush(dc, Rgba(1, 1, 1, 0.97f * a)));
        // Knob outline so the white fill reads on light backgrounds too.
        dc->DrawRoundedRectangle(D2D1_ROUNDED_RECT{D2D1::RectF(fr.left + 0.5f, fr.top + 0.5f, fr.right - 0.5f, fr.bottom - 0.5f), th / 2, th / 2},
                                 Brush(dc, Rgba(0, 0, 0, 0.10f * a)), 1.0f);
        D2D1_COLOR_F ic = Rgba(0.35f, 0.35f, 0.37f, a);
        if (icon == 0) glyph::Sun(dc, tr.left + th / 2 + S(2), tr.top + th / 2, S(16), ic);
        else glyph::Speaker(dc, tr.left + th / 2 + S(3), tr.top + th / 2, S(16), ic, muted ? 0.0f : v);
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.55f * a) : Rgba(0, 0, 0, 0.5f * a);
        D2D1_COLOR_F blue = Accent(a);
        D2D1_COLOR_F off = g.dark ? Rgba(1, 1, 1, 0.16f * a) : Rgba(0, 0, 0, 0.10f * a);
        for (auto& md : mods) {
            auto& r = md.r;
            switch (md.id) {
            case mNet: {
                struct Row { const wchar_t* t; std::wstring s; bool on; int g; };
                Row rows[3] = {{T(L"WLAN", L"Wi-Fi"), wifi.empty() ? std::wstring(T(L"Ethernet", L"Ethernet")) : wifi, true, 0},
                               {T(L"Bluetooth", L"Bluetooth"), T(L"Einstellungen", L"Settings"), true, 1},   // Chinese: 蓝牙
                               {T(L"Nahfreigabe", L"Nearby Sharing"), T(L"Einstellungen", L"Settings"), false, 2}};
                for (int i = 0; i < 3; ++i) {
                    float cy = r.top + S(28) + i * S(47);
                    float cx = r.left + S(30);
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(15), S(15)), Brush(dc, rows[i].on ? blue : off));
                    D2D1_COLOR_F gc = rows[i].on ? Rgba(1, 1, 1, a) : label;
                    if (rows[i].g == 0) glyph::Wifi(dc, cx, cy, S(15), gc, 3);
                    else if (rows[i].g == 1) DrawText(dc, L"\u16D2", Font(S(14), Weight::Bold, true), RectF(cx - S(15), cy - S(15), S(30), S(30)), gc);
                    else { auto* b = Brush(dc, gc); dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(6), S(6)), b, S(1.6f)); dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(10), S(10)), b, S(1.2f)); }
                    DrawText(dc, rows[i].t, Font(S(13), Weight::Semibold), D2D1::RectF(cx + S(22), cy - S(17), r.right - S(8), cy), label, true);
                    DrawText(dc, rows[i].s, Font(S(11.5f)), D2D1::RectF(cx + S(22), cy - S(1), r.right - S(8), cy + S(15)), sub, true);
                }
                break;
            }
            case mFocus: {
                float cx = r.left + S(30), cy = (r.top + r.bottom) / 2;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(15), S(15)), Brush(dc, off));
                glyph::Moon(dc, cx, cy, S(16), label);
                DrawText(dc, T(L"Fokus", L"Focus"), Font(S(13), Weight::Semibold), D2D1::RectF(cx + S(22), r.top, r.right - S(6), r.bottom), label);
                break;
            }
            case mAppearance: {
                float cx = r.left + S(30), cy = (r.top + r.bottom) / 2;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(15), S(15)), Brush(dc, g.dark ? blue : off));
                if (g.dark) glyph::Moon(dc, cx, cy, S(16), Rgba(1, 1, 1, a));
                else glyph::Sun(dc, cx, cy, S(18), label);
                DrawText(dc, g.dark ? T(L"Dunkel", L"Dark") : T(L"Hell", L"Light"), Font(S(13), Weight::Semibold),
                         D2D1::RectF(cx + S(22), r.top, r.right - S(6), r.bottom), label);
                break;
            }
            case mDisplay:
                slider(dc, r, T(L"Bildschirm", L"Display"), g_bright >= 0 ? g_bright / 100.0f : 0.5f, 0, g_bright >= 0 ? a : a * 0.4f);
                break;
            case mSound:
                slider(dc, r, T(L"Ton", L"Sound"), volume, 1, a);
                break;
            case mMedia: {
                auto in = media::Get();
                float art = S(52);
                D2D1_RECT_F ar = RectF(r.left + S(12), r.top + (r.bottom - r.top - art) / 2, art, art);
                FillSquircle(dc, ar, S(10), g.dark ? Rgba(1, 1, 1, 0.12f * a) : Rgba(0, 0, 0, 0.08f * a));
                DrawText(dc, L"\u266A", Font(S(22), Weight::Regular, true), ar, sub);
                float tx = ar.right + S(12);
                DrawText(dc, in.has ? in.title : T(L"Keine Wiedergabe", L"Not Playing"), Font(S(13), Weight::Semibold),
                         D2D1::RectF(tx, r.top + S(16), r.right - S(110), r.top + S(36)), label, true);
                if (in.has) DrawText(dc, in.artist, Font(S(12)), D2D1::RectF(tx, r.top + S(36), r.right - S(110), r.top + S(56)), sub, true);
                float bx = r.right - S(92), by = (r.top + r.bottom) / 2;
                D2D1_COLOR_F bc = in.has ? label : sub;
                glyph::Next(dc, bx, by, S(16), bc, true);
                if (in.playing) glyph::Pause(dc, bx + S(32), by, S(18), bc);
                else glyph::Play(dc, bx + S(32), by, S(18), bc);
                glyph::Next(dc, bx + S(64), by, S(16), bc, false);
                break;
            }
            }
        }
    }

    const Mod* modAt(float mx, float my) const {
        for (auto& md : mods)
            if (PtIn(md.r, mx, my)) return &md;
        return nullptr;
    }

    float sliderValue(const D2D1_RECT_F& r, float mx) const {
        float l = r.left + S(14), rr = r.right - S(14);
        return std::clamp((mx - l) / (rr - l), 0.0f, 1.0f);
    }

    void applySlider(int which, float v) {
        if (which == 1) {
            g_brightWant = (int)std::lround(v * 100);
            g_bright = (int)std::lround(v * 100);
            IslandBrightness(v);   // QuasarOS 2.0: level in the Dynamic Island
        }
        if (which == 2) {
            volume = v;
            if (auto ep = Endpoint()) { ep->SetMasterVolumeLevelScalar(v, nullptr); if (muted && v > 0) { ep->SetMute(FALSE, nullptr); muted = false; } }
        }
        invalidate();
    }

    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        const Mod* md = modAt(mx, my);
        if (!md) return;
        if (md->id == mDisplay && g_bright >= 0) { dragging = 1; applySlider(1, sliderValue(md->r, mx)); }
        if (md->id == mSound) { dragging = 2; applySlider(2, sliderValue(md->r, mx)); }
    }
    void onMouseMove(float mx, float) override {
        if (!dragging) return;
        for (auto& md : mods)
            if ((dragging == 1 && md.id == mDisplay) || (dragging == 2 && md.id == mSound)) applySlider(dragging, sliderValue(md.r, mx));
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        if (dragging) { dragging = 0; return; }
        const Mod* md = modAt(mx, my);
        if (!md) return;
        switch (md->id) {
        case mNet: {
            int row = (int)((my - md->r.top - S(6)) / S(47));
            const wchar_t* uris[3] = {L"ms-settings:network-wifi", L"ms-settings:bluetooth", L"ms-settings:crossdevice"};
            if (wifi.empty()) uris[0] = L"ms-settings:network-ethernet";
            close();
            apps::Open(uris[std::clamp(row, 0, 2)]);
            break;
        }
        case mFocus: close(); apps::Open(L"ms-settings:notifications"); break;
        case mAppearance: SetDarkMode(!g.dark); break;
        case mMedia: {
            float bx = md->r.right - S(92);
            if (std::fabs(mx - bx) < S(14)) media::Command(3);
            else if (std::fabs(mx - (bx + S(32))) < S(14)) media::Command(1);
            else if (std::fabs(mx - (bx + S(64))) < S(14)) media::Command(2);
            break;
        }
        default: break;
        }
    }
    bool onKey(UINT vk, bool down) override {
        if (down && vk == VK_ESCAPE) { close(); return true; }
        return false;
    }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.3) close();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 2) {
            handled = true;
            int v = media::Version();
            if (v != mediaVersion) { mediaVersion = v; invalidate(); }
            static int lastBright = -3;
            if (g_bright != lastBright) {
                bool relayout = (lastBright == -1 && g_bright == -2);
                lastBright = g_bright;
                if (relayout) layout();
                invalidate();
            }
        }
        return 0;
    }
};

static ControlCenter* g_cc = nullptr;

void ToggleControlCenter(int anchorRight) {
    if (!g_cc) { g_cc = new ControlCenter(); g_cc->init(); }
    g_cc->toggle(anchorRight);
}

void ControlCenterOnGlobalClick(POINT p) {
    if (!g_cc || !g_cc->open) return;
    RECT r{g_cc->x, g_cc->y, g_cc->x + g_cc->w, g_cc->y + g_cc->h};
    if (!PtInRect(&r, p)) g_cc->close();
}

} // namespace q
