// QuasarOS - Control Center: network, focus, appearance, display brightness, sound, now playing,
// and since 2.5 more controls (screenshot, lock, Low Power Mode, live glass, sounds, DesktopAppy,
// microphone, calculator, show desktop, StandBy). "Edit Controls" removes, adds and reorders them
// (setting ccItems).
#include "shell.h"
#include "island.h"
#include "windowfx.h"
#include "qapps.h"
#include "clock.h"
#include "emoji.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <wlanapi.h>
#include <map>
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

namespace macdesk { void ShowAppy(); }
namespace standby { void ShowNow(); }

// ---- Volume ---------------------------------------------------------------
static ComPtr<IAudioEndpointVolume> Endpoint(EDataFlow flow = eRender) {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return nullptr;
    ComPtr<IMMDevice> dev;
    if (FAILED(en->GetDefaultAudioEndpoint(flow, eConsole, &dev))) return nullptr;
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
    std::vector<Mod> mods, chips;       // chips: controls that can be added (while editing)
    enum { mNet, mFocus, mAppearance, mDisplay, mSound, mMedia,
           mShot, mLock, mSaver, mGlass, mSounds, mAppy, mMic, mCalc, mDesk, mStandby, mStage, mEmoji,
           mTimer,   // 3.1: appended, the ids are saved in ccItems
           mCount };
    std::vector<int> items;             // the controls shown, in order
    bool editing = false, micMuted = false;
    D2D1_RECT_F editBtn{};
    int dragMod = -1, dropAt = -1;      // reordering while editing
    float pressX = 0, pressY = 0;
    // Movement: every control is a drop of glass that comes out of the menu bar icon, slides to a
    // new place, and melts with its neighbours on the way.
    struct Slide { Spring x, y; };
    std::map<int, Slide> slides;        // by control: how far it still is from its place
    D2D1_RECT_F seed{};                 // the icon in the menu bar
    bool lifted = false;                // the control dragMod follows the pointer
    float liftX = 0, liftY = 0;
    std::vector<RegionRect> region;
    bool wide = false;                  // the window region is the whole layer while something moves

    static std::vector<int> DefaultItems() { return {mNet, mFocus, mAppearance, mDisplay, mSound, mMedia}; }
    void loadItems() {
        items.clear();
        std::wstring v = SettingS(L"ccItems", L"");
        for (size_t a = 0; a < v.size();) {
            size_t e = v.find(L',', a);
            if (e == std::wstring::npos) e = v.size();
            int id = _wtoi(v.substr(a, e - a).c_str());
            if (e > a && id >= 0 && id < mCount && std::find(items.begin(), items.end(), id) == items.end()) items.push_back(id);
            a = e + 1;
        }
        if (items.empty()) items = DefaultItems();
    }
    void saveItems() {
        std::wstring v;
        for (int id : items) v += (v.empty() ? L"" : L",") + std::to_wstring(id);
        SetSettingS(L"ccItems", v);
    }
    static std::wstring ItemName(int id) {
        switch (id) {
        case mNet: return T(L"Netzwerk", L"Network");
        case mFocus: return T(L"Fokus", L"Focus");
        case mAppearance: return T(L"Erscheinungsbild", L"Appearance");
        case mDisplay: return T(L"Bildschirm", L"Display");
        case mSound: return T(L"Ton", L"Sound");
        case mMedia: return T(L"Musik", L"Music");
        case mShot: return T(L"Bildschirmfoto", L"Screenshot");
        case mLock: return T(L"Sperren", L"Lock");
        case mSaver: return T(L"Stromsparmodus", L"Low Power Mode");
        case mGlass: return T(L"Live-Glas", L"Live Glass");
        case mSounds: return T(L"Töne", L"Sounds");
        case mAppy: return L"DesktopAppy";
        case mMic: return T(L"Mikrofon", L"Microphone");
        case mCalc: return T(L"Rechner", L"Calculator");
        case mDesk: return T(L"Schreibtisch", L"Desktop");
        case mStage: return L"Stage Manager";
        case mEmoji: return L"Emoji";
        case mTimer:   // the time left while the Clock timer runs
            return clock::TimerActive() ? std::wstring(T(L"Timer", L"Timer")) + L" " + clock::DurationText(clock::TimerLeft()) : std::wstring(T(L"Timer", L"Timer"));
        default: return L"StandBy";
        }
    }
    bool itemOn(int id) const {
        switch (id) {
        case mSaver: return SettingI(L"powerSave", 1) == 2;
        case mGlass: return SettingI(L"glassLive", 1) != 0;
        case mSounds: return SettingI(L"uiSounds", 1) != 0;
        case mMic: return !micMuted;
        case mStage: return SettingI(L"stageManager", 0) != 0;
        case mTimer: return clock::TimerActive();
        default: return false;
        }
    }
    // Simple own glyphs for the extra controls.
    void itemGlyph(ID2D1DeviceContext* dc, int id, float cx, float cy, float s, D2D1_COLOR_F c) {
        auto* b = Brush(dc, c);
        float k = s / 16;
        switch (id) {
        case mShot:
            for (int i = 0; i < 4; ++i) {
                float sx = i % 2 ? 1.0f : -1.0f, sy = i / 2 ? 1.0f : -1.0f;
                D2D1_POINT_2F p0 = D2D1::Point2F(cx + sx * 7 * k, cy + sy * 6 * k);
                dc->DrawLine(p0, D2D1::Point2F(p0.x - sx * 4 * k, p0.y), b, 1.6f * k);
                dc->DrawLine(p0, D2D1::Point2F(p0.x, p0.y - sy * 4 * k), b, 1.6f * k);
            }
            break;
        case mLock:
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f * k, cy - 1 * k, cx + 5.5f * k, cy + 7 * k), 1.5f * k, 1.5f * k), b);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 3.5f * k, cy - 7 * k, cx + 3.5f * k, cy + 2 * k), 3.5f * k, 3.5f * k), b, 1.6f * k);
            break;
        case mSaver: glyph::Battery(dc, cx, cy, s * 1.1f, c, 0.35f, false, true); break;
        case mGlass:
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.5f * k, 6.5f * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx - 3 * k, cy - 2.5f * k), D2D1::Point2F(cx - 0.5f * k, cy - 4.5f * k), b, 1.6f * k);
            break;
        case mSounds: glyph::Speaker(dc, cx, cy, s, c, 0.7f); break;
        case mAppy:
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 7 * k, cy - 6 * k, cx + 7 * k, cy + 3 * k), 1.5f * k, 1.5f * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx - 3 * k, cy + 6.5f * k), D2D1::Point2F(cx + 3 * k, cy + 6.5f * k), b, 1.6f * k);
            break;
        case mMic:
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 2.8f * k, cy - 7 * k, cx + 2.8f * k, cy + 2 * k), 2.8f * k, 2.8f * k), b);
            dc->DrawLine(D2D1::Point2F(cx, cy + 4.5f * k), D2D1::Point2F(cx, cy + 7.5f * k), b, 1.6f * k);
            if (micMuted) dc->DrawLine(D2D1::Point2F(cx - 6 * k, cy - 7 * k), D2D1::Point2F(cx + 6 * k, cy + 7 * k), b, 1.6f * k);
            break;
        case mCalc:
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f * k, cy - 7 * k, cx + 5.5f * k, cy + 7 * k), 1.5f * k, 1.5f * k), b, 1.5f * k);
            for (int i = 0; i < 6; ++i) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.5f * k + (i % 2) * 5 * k, cy - 1 * k + (i / 2) * 3 * k), 0.9f * k, 0.9f * k), b);
            dc->DrawLine(D2D1::Point2F(cx - 3 * k, cy - 4 * k), D2D1::Point2F(cx + 3 * k, cy - 4 * k), b, 1.4f * k);
            break;
        case mDesk:
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 7 * k, cy - 6 * k, cx + 7 * k, cy + 6 * k), 1.5f * k, 1.5f * k), b, 1.6f * k);
            dc->FillRectangle(D2D1::RectF(cx - 7 * k, cy + 2.5f * k, cx + 7 * k, cy + 6 * k), b);
            break;
        case mStage:   // a big window and three small ones on the left
            for (int i = 0; i < 3; ++i) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 8 * k, cy - 6 * k + i * 4.5f * k, cx - 4.5f * k, cy - 3.2f * k + i * 4.5f * k), 0.8f * k, 0.8f * k), b, 1.2f * k);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 2 * k, cy - 6 * k, cx + 8 * k, cy + 6 * k), 1.5f * k, 1.5f * k), b, 1.6f * k);
            break;
        case mEmoji:   // a smiling face
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 7 * k, 7 * k), b, 1.6f * k);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.5f * k, cy - 2 * k), 1.1f * k, 1.1f * k), b);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.5f * k, cy - 2 * k), 1.1f * k, 1.1f * k), b);
            dc->DrawLine(D2D1::Point2F(cx - 3 * k, cy + 2 * k), D2D1::Point2F(cx, cy + 3.8f * k), b, 1.4f * k);
            dc->DrawLine(D2D1::Point2F(cx, cy + 3.8f * k), D2D1::Point2F(cx + 3 * k, cy + 2 * k), b, 1.4f * k);
            break;
        case mTimer:   // a stopwatch
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 1 * k), 6.5f * k, 6.5f * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx - 2 * k, cy - 7.5f * k), D2D1::Point2F(cx + 2 * k, cy - 7.5f * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx, cy + 1 * k), D2D1::Point2F(cx + 2.5f * k, cy - 2 * k), b, 1.6f * k);
            break;
        default:   // StandBy: a clock
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 7 * k, 7 * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx, cy), D2D1::Point2F(cx, cy - 4.5f * k), b, 1.6f * k);
            dc->DrawLine(D2D1::Point2F(cx, cy), D2D1::Point2F(cx + 3.5f * k, cy + 1.5f * k), b, 1.6f * k);
            break;
        }
    }
    void runItem(int id) {
        switch (id) {
        case mShot: close(); TakeScreenshot(false); break;
        case mLock: close(); LockWorkStation(); break;
        case mSaver: SetSettingI(L"powerSave", SettingI(L"powerSave", 1) == 2 ? 1 : 2); ApplySettingChange(L"powerSave"); break;
        case mGlass: SetSettingI(L"glassLive", SettingI(L"glassLive", 1) ? 0 : 1); ApplySettingChange(L"glassLive"); break;
        case mSounds: SetSettingI(L"uiSounds", SettingI(L"uiSounds", 1) ? 0 : 1); ApplySettingChange(L"uiSounds"); break;
        case mAppy: close(); macdesk::ShowAppy(); break;
        case mMic:
            if (auto c = Endpoint(eCapture)) { BOOL m = FALSE; c->GetMute(&m); c->SetMute(!m, nullptr); micMuted = !m; }
            break;
        case mCalc: close(); qapps::Open(L"calculator"); break;
        case mDesk: close(); fx::ToggleShowDesktop(); break;
        case mStandby: close(); standby::ShowNow(); break;
        case mStage: SetSettingI(L"stageManager", SettingI(L"stageManager", 0) ? 0 : 1); ApplySettingChange(L"stageManager"); break;
        case mEmoji: close(); emoji::Toggle(); break;
        case mTimer: close(); qapps::Open(L"clock", L"timer"); break;
        default: break;
        }
        invalidate();
    }

    float panelW() const { return S(332); }
    float margin() const { return S(36); }

    void init() {
        create(L"QuasarOS Control Center", true);
        appear.stiffness = 520; appear.damping = 32;
        shell.add(this);
    }

    D2D1_POINT_2F shiftOf(int id) const {
        D2D1_POINT_2F p{0, 0};
        auto it = slides.find(id);
        if (it != slides.end()) p = {it->second.x.x, it->second.y.x};
        if (lifted && dragMod >= 0 && dragMod < (int)mods.size() && mods[dragMod].id == id) { p.x += liftX; p.y += liftY; }
        return p;
    }
    // 0..1 (a little more while the spring swings out): the controls come one after the other.
    float opening(int index) const {
        float lag = 0.30f * index / std::max<size_t>(1, mods.size() + chips.size());
        return std::max(0.0f, appear.x * (1 + lag) - lag);
    }
    D2D1_RECT_F tileRect(const Mod& md, int index) const {
        D2D1_POINT_2F s = shiftOf(md.id);
        return MixRect(seed, D2D1::RectF(md.r.left + s.x, md.r.top + s.y, md.r.right + s.x, md.r.bottom + s.y), opening(index));
    }
    bool sliding() const {
        for (auto& s : slides) if (!s.second.x.settled() || !s.second.y.settled()) return true;
        return false;
    }
    void updateRegion() {
        wide = lifted || !appear.settled() || sliding();
        setHitRegion(wide ? std::vector<RegionRect>{} : region);
    }

    void layout() {
        // Where the controls are now: they slide from there to their new places.
        std::map<int, D2D1_POINT_2F> was;
        if (open)
            for (auto* v : {&mods, &chips})
                for (auto& md : *v) { D2D1_POINT_2F s = shiftOf(md.id); was[md.id] = {md.r.left + s.x, md.r.top + s.y}; }
        lifted = false;
        dragMod = dropAt = -1;
        mods.clear();
        chips.clear();
        float m = margin(), gap = S(10), half = (panelW() - gap) / 2;
        // Two columns: half-width controls go into the shorter column, sliders and music span both.
        float colH[2] = {m, m};
        bool brightness = g_bright >= 0 || g_bright == -1;
        for (int id : items) {
            if (id == mDisplay && !brightness) continue;
            bool full = id == mDisplay || id == mSound || id == mMedia;
            float hgt = id == mNet ? S(150) : id == mMedia ? S(76) : full ? S(64) : S(70);
            if (full) {
                float y = std::max(colH[0], colH[1]);
                mods.push_back({RectF(m, y, panelW(), hgt), id});
                colH[0] = colH[1] = y + hgt + gap;
            } else {
                int c = colH[1] < colH[0] ? 1 : 0;
                mods.push_back({RectF(m + c * (half + gap), colH[c], half, hgt), id});
                colH[c] += hgt + gap;
            }
        }
        float yy = std::max(colH[0], colH[1]);
        editBtn = RectF(m, yy, panelW(), S(34));
        yy += S(34);
        if (editing) {
            // what can be added, as small chips
            yy += S(14);
            int n = 0;
            for (int id = 0; id < mCount; ++id) {
                if (std::find(items.begin(), items.end(), id) != items.end() || (id == mDisplay && !brightness)) continue;
                chips.push_back({RectF(m + (n % 2) * (half + gap), yy + (n / 2) * S(52), half, S(44)), id});
                ++n;
            }
            yy += ((n + 1) / 2) * S(52);
        }
        int W = (int)(panelW() + 2 * m), H = (int)(yy + m);
        RECT mon = g.monitor;
        int lx = std::min(anchorRight + (int)m - W + Si(8), (int)mon.right - W + (int)m - Si(8));
        setBounds(lx, mon.top + Si(26) + Si(4) - (int)m, W, H);
        slides.clear();
        for (auto* v : {&mods, &chips})
            for (auto& md : *v) {
                auto it = was.find(md.id);
                if (it == was.end()) continue;
                float dx = it->second.x - md.r.left, dy = it->second.y - md.r.top;
                if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) continue;
                Slide& sl = slides[md.id];
                sl.x.stiffness = sl.y.stiffness = 340; sl.x.damping = sl.y.damping = 27;
                sl.x.snap(dx); sl.x.target = 0;
                sl.y.snap(dy); sl.y.target = 0;
            }
        float ix = (float)(anchorRight - x) - S(15), iy = (float)(mon.top - y) + S(14);
        seed = RectF(std::min(ix, (float)w - S(28)) - S(11), std::max(iy, S(12)) - S(11), S(22), S(22));
        std::vector<RegionRect> rr;
        for (auto& md : mods) rr.push_back({D2D1::RectF(md.r.left - S(12), md.r.top - S(12), md.r.right + S(4), md.r.bottom + S(4)), S(24)});
        for (auto& md : chips) rr.push_back({D2D1::RectF(md.r.left - S(4), md.r.top - S(4), md.r.right + S(4), md.r.bottom + S(4)), S(18)});
        rr.push_back({D2D1::RectF(editBtn.left - S(4), editBtn.top - S(4), editBtn.right + S(4), editBtn.bottom + S(4)), S(18)});
        region = std::move(rr);
        updateRegion();
        invalidate();
    }

    void refresh() {
        if (auto c = Endpoint(eCapture)) { BOOL m = FALSE; c->GetMute(&m); micMuted = m != FALSE; }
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
        loadItems();
        editing = false;
        refresh();
        media::SetPolling(true);
        appear.snap(0);
        appear.target = 1;
        layout();
        open = true;
        openedAt = NowSeconds();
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

    bool animating() const override { return !appear.settled() || sliding(); }
    void update(float dt) override {
        appear.step(dt);
        for (auto& s : slides) { s.second.x.step(dt); s.second.y.step(dt); }
        if (wide != (lifted || animating())) updateRegion();
    }
    D2D1_RECT_F inkRect() const override {
        float m = margin();
        return D2D1::RectF(m, m, m + panelW(), editBtn.bottom);
    }

    void glassShapes(std::vector<GlassShape>& out) override {
        float merge = std::clamp(1.0f - appear.x, 0.0f, 1.0f) * 1.8f;   // one drop at first, apart at rest
        int index = 0;
        auto add = [&](const Mod& md) {
            GlassShape s;
            s.rect = tileRect(md, index);
            float t = std::clamp(opening(index++), 0.0f, 1.0f), round = (seed.right - seed.left) / 2;
            s.radius = round + ((md.id < 0 ? S(17) : S(22)) - round) * t;
            s.opacity = std::clamp(t * 5, 0.0f, 1.0f);
            s.regular = true;
            s.tintBoost = 0.22f;
            s.melt = merge;
            D2D1_POINT_2F sh = shiftOf(md.id);
            s.melter = std::clamp(std::hypot(sh.x, sh.y) / S(30), 0.0f, 1.0f) * 1.4f;
            out.push_back(s);
        };
        for (auto& md : mods) add(md);
        add({editBtn, -1});
        for (auto& c : chips) add(c);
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
        D2D1_MATRIX_3X2_F base;
        dc->GetTransform(&base);
        float a = 1;
        D2D1_COLOR_F label, sub, blue, off;
        // Content of one control: moved and scaled like its glass, visible once the drop is big enough.
        auto place = [&](const Mod& md, int index) {
            D2D1_RECT_F c = tileRect(md, index);
            float k = std::min((c.right - c.left) / (md.r.right - md.r.left), (c.bottom - c.top) / (md.r.bottom - md.r.top));
            D2D1_POINT_2F from = D2D1::Point2F((md.r.left + md.r.right) / 2, (md.r.top + md.r.bottom) / 2);
            dc->SetTransform(D2D1::Matrix3x2F::Scale(k, k, from) *
                             D2D1::Matrix3x2F::Translation((c.left + c.right) / 2 - from.x, (c.top + c.bottom) / 2 - from.y) * base);
            a = std::clamp((opening(index) - 0.45f) / 0.5f, 0.0f, 1.0f);
            label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a);
            sub = g.dark ? Rgba(1, 1, 1, 0.55f * a) : Rgba(0, 0, 0, 0.5f * a);
            blue = Accent(a);
            off = g.dark ? Rgba(1, 1, 1, 0.16f * a) : Rgba(0, 0, 0, 0.10f * a);
            return a > 0;
        };
        // Controls on the move are drawn on top, the farthest from its place last.
        std::vector<int> order;
        for (int i = 0; i < (int)mods.size(); ++i) order.push_back(i);
        auto away = [&](int i) { D2D1_POINT_2F s = shiftOf(mods[i].id); return std::hypot(s.x, s.y); };
        std::stable_sort(order.begin(), order.end(), [&](int l, int r) { return away(l) < away(r); });
        for (int mi : order) {
            auto& md = mods[mi];
            if (!place(md, mi)) continue;
            auto& r = md.r;
            float cover = std::clamp(away(mi) / S(30), 0.0f, 1.0f) * a;   // hides the controls it passes over
            if (cover > 0.01f)
                dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(22), S(22)), Brush(dc, g.dark ? Rgba(0.13f, 0.13f, 0.14f, 0.88f * cover) : Rgba(0.95f, 0.95f, 0.96f, 0.88f * cover)));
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
                bool dark = SystemDark();   // the setting, not the glass
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(15), S(15)), Brush(dc, dark ? blue : off));
                if (dark) glyph::Moon(dc, cx, cy, S(16), Rgba(1, 1, 1, a));
                else glyph::Sun(dc, cx, cy, S(18), label);
                DrawText(dc, dark ? T(L"Dunkel", L"Dark") : T(L"Hell", L"Light"), Font(S(13), Weight::Semibold),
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
            default: {
                // the extra controls: round button and name, like Focus
                float cx = r.left + S(30), cy = (r.top + r.bottom) / 2;
                bool on = itemOn(md.id);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(15), S(15)), Brush(dc, on ? blue : off));
                itemGlyph(dc, md.id, cx, cy, S(16), on ? Rgba(1, 1, 1, a) : label);
                DrawText(dc, ItemName(md.id), Font(S(13), Weight::Semibold), D2D1::RectF(cx + S(22), r.top, r.right - S(6), r.bottom), label, true);
                break;
            }
            }
            if (editing) {
                // remove badge; the control being moved is marked
                if (dragMod >= 0 && dragMod < (int)mods.size() && &md == &mods[dragMod])
                    dc->DrawRoundedRectangle(D2D1::RoundedRect(md.r, S(22), S(22)), Brush(dc, Accent(a)), S(2));
                if (dropAt >= 0 && dropAt < (int)mods.size() && &md == &mods[dropAt] && dropAt != dragMod)
                    dc->DrawRoundedRectangle(D2D1::RoundedRect(md.r, S(22), S(22)), Brush(dc, Accent(0.5f * a)), S(2));
                D2D1_POINT_2F bc = D2D1::Point2F(md.r.left + S(2), md.r.top + S(2));
                dc->FillEllipse(D2D1::Ellipse(bc, S(9), S(9)), Brush(dc, Hex(0xFF3B30, a)));
                dc->DrawLine(D2D1::Point2F(bc.x - S(4), bc.y), D2D1::Point2F(bc.x + S(4), bc.y), Brush(dc, Rgba(1, 1, 1, a)), S(2));
            }
        }
        // "Edit Controls" / "Done"
        int index = (int)mods.size();
        if (place({editBtn, -1}, index++)) DrawText(dc, editing ? T(L"Fertig", L"Done") : T(L"Steuerelemente bearbeiten …", L"Edit Controls…"), Font(S(12.5f), Weight::Semibold, true), editBtn, editing ? blue : label);
        for (auto& c : chips) {
            if (!place(c, index++)) continue;
            float cx = c.r.left + S(22), cy = (c.r.top + c.r.bottom) / 2;
            itemGlyph(dc, c.id, cx, cy, S(14), label);
            DrawText(dc, ItemName(c.id), Font(S(12)), D2D1::RectF(cx + S(16), c.r.top, c.r.right - S(26), c.r.bottom), label, true);
            float px = c.r.right - S(16);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, cy), S(9), S(9)), Brush(dc, Hex(0x34C759, a)));
            dc->DrawLine(D2D1::Point2F(px - S(4), cy), D2D1::Point2F(px + S(4), cy), Brush(dc, Rgba(1, 1, 1, a)), S(2));
            dc->DrawLine(D2D1::Point2F(px, cy - S(4)), D2D1::Point2F(px, cy + S(4)), Brush(dc, Rgba(1, 1, 1, a)), S(2));
        }
        dc->SetTransform(base);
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
        if (editing) {
            pressX = mx; pressY = my;
            dragMod = -1;
            for (int i = 0; i < (int)mods.size(); ++i)
                if (PtIn(mods[i].r, mx, my) && std::hypot(mx - mods[i].r.left, my - mods[i].r.top) > S(14)) dragMod = i;
            if (dragMod >= 0) SetCapture(hwnd);
            return;
        }
        const Mod* md = modAt(mx, my);
        if (!md) return;
        if (md->id == mDisplay && g_bright >= 0) { dragging = 1; applySlider(1, sliderValue(md->r, mx)); }
        if (md->id == mSound) { dragging = 2; applySlider(2, sliderValue(md->r, mx)); }
    }
    void onMouseMove(float mx, float my) override {
        if (editing) {
            if (dragMod < 0 || (!lifted && std::hypot(mx - pressX, my - pressY) < S(6))) return;
            lifted = true;
            liftX = mx - pressX; liftY = my - pressY;
            dropAt = -1;
            for (int i = 0; i < (int)mods.size(); ++i) if (PtIn(mods[i].r, mx, my)) dropAt = i;
            if (!wide) updateRegion();
            invalidate();
            return;
        }
        if (!dragging) return;
        for (auto& md : mods)
            if ((dragging == 1 && md.id == mDisplay) || (dragging == 2 && md.id == mSound)) applySlider(dragging, sliderValue(md.r, mx));
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        if (PtIn(editBtn, mx, my) && dragMod < 0) {
            editing = !editing;
            if (!editing) saveItems();
            layout();
            return;
        }
        if (editing) {
            int from = lifted ? dragMod : -1, to = dropAt;   // read first: losing the capture ends the drag
            ReleaseCapture();
            if (from >= 0) {
                if (to >= 0 && from != to) {
                    // move the control to where it was let go
                    int id = mods[from].id, target = mods[to].id;
                    items.erase(std::find(items.begin(), items.end(), id));
                    auto pos = std::find(items.begin(), items.end(), target);
                    items.insert(from < to ? (pos == items.end() ? pos : pos + 1) : pos, id);
                    saveItems();
                }
                layout();   // everything slides to its place from where it is
                return;
            }
            dragMod = dropAt = -1;
            for (int i = 0; i < (int)mods.size(); ++i)
                if (std::hypot(mx - (mods[i].r.left + S(2)), my - (mods[i].r.top + S(2))) < S(12)) {
                    items.erase(std::find(items.begin(), items.end(), mods[i].id));
                    saveItems();
                    layout();
                    return;
                }
            for (auto& c : chips)
                if (PtIn(c.r, mx, my)) { items.push_back(c.id); saveItems(); layout(); return; }
            invalidate();
            return;
        }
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
        case mDisplay: case mSound: break;
        case mMedia: {
            float bx = md->r.right - S(92);
            if (std::fabs(mx - bx) < S(14)) media::Command(3);
            else if (std::fabs(mx - (bx + S(32))) < S(14)) media::Command(1);
            else if (std::fabs(mx - (bx + S(64))) < S(14)) media::Command(2);
            break;
        }
        default: runItem(md->id); break;
        }
    }
    bool onKey(UINT vk, bool down) override {
        if (down && vk == VK_ESCAPE) { close(); return true; }
        return false;
    }
    void onCaptureLost() override { if (lifted) layout(); }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.3) close();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 2) {
            handled = true;
            int v = media::Version();
            if (v != mediaVersion) { mediaVersion = v; invalidate(); }
            static bool timerWas = false;   // the Timer tile: the time left, and its end or cancel elsewhere
            bool timerNow = clock::TimerActive();
            if ((clock::TimerRunning() || timerNow != timerWas) && std::find(items.begin(), items.end(), (int)mTimer) != items.end()) invalidate();
            timerWas = timerNow;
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

// Tests (headless): the panel in edit mode.
void ControlCenterTestEdit() { if (g_cc && g_cc->open) { g_cc->editing = true; g_cc->layout(); } }

void ControlCenterOnGlobalClick(POINT p) {
    if (!g_cc || !g_cc->open) return;
    RECT r{g_cc->x, g_cc->y, g_cc->x + g_cc->w, g_cc->y + g_cc->h};
    if (!PtInRect(&r, p)) g_cc->close();
}

} // namespace q
