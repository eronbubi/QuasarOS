// QuasarOS - Dynamic Island: system monitors.
//   volume      IAudioEndpointVolume (+ change callback), volume keys set it directly
//   audio out   IMMNotificationClient: the default output device changed (headphones ...)
//   battery     GetSystemPowerStatus: power plugged in
//   mic/camera  CapabilityAccessManager consent store: LastUsedTimeStop == 0 means "in use"
//   Focus       WNF quiet hours state (read only)
//   Caps Lock   toggled by the keyboard hook, synced from a fresh input queue
#include "islandint.h"
#include "shell.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <appmodel.h>
#include <thread>
#include <atomic>
#include <set>

namespace q::isl {

// GUID passed with our own volume changes, so the change callback can tell them apart.
static const GUID kOwnCtx = {0x8c1a3f52, 0x6b0e, 0x4d4b, {0x9a, 0x51, 0x2e, 0x6f, 0x11, 0x4a, 0x7d, 0x03}};

// PKEY_AudioEndpoint_FormFactor (defined here: the SDK only declares it without INITGUID).
static const PROPERTYKEY kFormFactor = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};

static ComPtr<IMMDeviceEnumerator> g_enum;
static ComPtr<IAudioEndpointVolume> g_vol;
static ComPtr<IAudioMeterInformation> g_meter;
static std::wstring g_defaultId;
static bool g_running = false;
static bool g_battery = false, g_charging = false, g_powerKnown = false;
static int g_batteryPct = 0;
static int g_focus = -2;

void DefaultDeviceChanged(const std::wstring& id);

class VolumeCallback : public IAudioEndpointVolumeCallback {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** p) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IAudioEndpointVolumeCallback)) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA d) override {
        if (!d || d->guidEventContext == kOwnCtx) return S_OK;
        float lvl = d->fMasterVolume;
        bool mu = d->bMuted != FALSE;
        PostToMain([lvl, mu] {
            // A change from another app (Windows settings, sndvol); not from our own Control Center.
            HWND fg = GetForegroundWindow();
            bool own = fg && IsOwnWindow(fg);
            OnVolume(lvl, mu, !own);
        });
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

class DeviceCallback : public IMMNotificationClient {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref_; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** p) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override {
        if (flow != eRender || role != eConsole) return S_OK;
        std::wstring s = id ? id : L"";
        PostToMain([s] { DefaultDeviceChanged(s); });
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
private:
    std::atomic<ULONG> ref_{1};
};

static VolumeCallback* g_volCb = nullptr;
static DeviceCallback* g_devCb = nullptr;

static void ReleaseEndpoint() {
    if (g_vol && g_volCb) g_vol->UnregisterControlChangeNotify(g_volCb);
    g_vol.Reset();
    g_meter.Reset();
}

static void BindEndpoint() {
    ReleaseEndpoint();
    if (!g_enum) return;
    ComPtr<IMMDevice> dev;
    if (FAILED(g_enum->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return;
    LPWSTR id = nullptr;
    if (SUCCEEDED(dev->GetId(&id)) && id) { g_defaultId = id; CoTaskMemFree(id); }
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)g_vol.GetAddressOf());
    dev->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, (void**)g_meter.GetAddressOf());
    if (g_vol && g_volCb) g_vol->RegisterControlChangeNotify(g_volCb);
}

// "Kopfhörer (WH-1000XM4 Stereo)" -> "WH-1000XM4 Stereo"
static std::wstring ShortDeviceName(const std::wstring& n) {
    size_t a = n.find(L'('), b = n.rfind(L')');
    if (a != std::wstring::npos && b != std::wstring::npos && b > a + 1) return n.substr(a + 1, b - a - 1);
    return n;
}

void DefaultDeviceChanged(const std::wstring& id) {
    if (!g_running || id == g_defaultId) return;
    BindEndpoint();
    if (!g_enum || id.empty()) return;
    ComPtr<IMMDevice> dev;
    if (FAILED(g_enum->GetDevice(id.c_str(), &dev))) return;
    ComPtr<IPropertyStore> ps;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &ps))) return;
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring name;
    if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
    PropVariantClear(&v);
    int kind = 0;
    if (SUCCEEDED(ps->GetValue(kFormFactor, &v)) && v.vt == VT_UI4)
        kind = (v.ulVal == Headphones || v.ulVal == Headset) ? 1 : 0;
    PropVariantClear(&v);
    std::wstring low = ToLower(name);
    for (const wchar_t* k : {L"headphone", L"kopfh", L"headset", L"airpods", L"buds", L"earphone"})
        if (low.find(k) != std::wstring::npos) kind = 1;
    Log(L"island: default output -> %s", name.c_str());
    OnAudioDevice(ShortDeviceName(name), kind);
}

void SysStart() {
    if (g_running) return;
    g_running = true;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&g_enum)))) {
        if (!g_volCb) g_volCb = new VolumeCallback();
        if (!g_devCb) g_devCb = new DeviceCallback();
        g_enum->RegisterEndpointNotificationCallback(g_devCb);
        BindEndpoint();
    }
    if (g_vol) {
        float l = 0;
        BOOL m = FALSE;
        g_vol->GetMasterVolumeLevelScalar(&l);
        g_vol->GetMute(&m);
        OnVolume(l, m != FALSE, false);
    }
    g_powerKnown = false;
    g_focus = -2;
    SysPoll();
}

void SysStop() {
    if (!g_running) return;
    g_running = false;
    ReleaseEndpoint();
    if (g_enum && g_devCb) g_enum->UnregisterEndpointNotificationCallback(g_devCb);
    g_enum.Reset();
}

void SysVolumeKey(int dir) {
    if (!g_vol) BindEndpoint();
    if (!g_vol) return;
    float l = 0;
    BOOL m = FALSE;
    g_vol->GetMasterVolumeLevelScalar(&l);
    g_vol->GetMute(&m);
    if (dir == 0) {
        m = !m;
        g_vol->SetMute(m, &kOwnCtx);
    } else {
        // Windows steps by 2 %; snap to the grid so repeated presses land on even values.
        l = std::clamp(std::round(l * 50.0f + dir) / 50.0f, 0.0f, 1.0f);
        g_vol->SetMasterVolumeLevelScalar(l, &kOwnCtx);
        if (m) { m = FALSE; g_vol->SetMute(FALSE, &kOwnCtx); }
    }
    OnVolume(l, m != FALSE, true);
    if (!m) PlayUiSound(UiSound::Pop);   // like macOS: a soft pop at the new volume
}

float SysPeak() {
    float p = 0;
    if (g_meter && FAILED(g_meter->GetPeakValue(&p))) p = 0;
    return p;
}

bool SysHasBattery() { return demo ? true : g_battery; }
int SysBatteryPercent() { return demo ? 64 : g_batteryPct; }

// ---- microphone / camera -------------------------------------------------------------------
// Running processes: full path, package family and start time. An entry in the consent store
// counts as "in use" only when the very same program (full path, not just the file name: old
// versions of Discord or Medal leave entries behind in other folders) runs now and was started
// before the entry was written. Entries of apps that crashed or were updated stay "in use"
// forever otherwise.
struct ProcInfo { std::wstring path, family; ULONGLONG created; };
static std::vector<ProcInfo> RunningProcesses() {
    std::vector<ProcInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!h) continue;
        ProcInfo p{};
        wchar_t buf[MAX_PATH * 2];
        DWORD n = MAX_PATH * 2;
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) p.path = ToLower(buf);
        wchar_t fam[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1];
        UINT32 fn = PACKAGE_FAMILY_NAME_MAX_LENGTH + 1;
        if (GetPackageFamilyName(h, &fn, fam) == ERROR_SUCCESS) p.family = ToLower(fam);
        FILETIME c{}, e{}, k{}, u{};
        if (GetProcessTimes(h, &c, &e, &k, &u)) p.created = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CloseHandle(h);
        if (!p.path.empty() || !p.family.empty()) out.push_back(std::move(p));
    }
    CloseHandle(snap);
    return out;
}

static bool InUseBy(const std::vector<ProcInfo>& procs, const std::wstring& path, const std::wstring& family, ULONGLONG start) {
    const ULONGLONG slack = 5ULL * 10000000ULL;   // 5 s of clock difference
    for (auto& p : procs) {
        bool same = !path.empty() ? p.path == path : (!family.empty() && p.family == family);
        if (same && p.created != 0 && p.created <= start + slack) return true;
    }
    return false;
}

static std::wstring PackageDisplay(const std::wstring& pfn) {
    // "Microsoft.WindowsCamera_8wekyb3d8bbwe" -> "WindowsCamera"
    std::wstring s = pfn.substr(0, pfn.find(L'_'));
    size_t dot = s.rfind(L'.');
    if (dot != std::wstring::npos && dot + 1 < s.size()) s = s.substr(dot + 1);
    return s;
}

static void ScanStore(const wchar_t* cap, std::vector<std::wstring>& out, const std::vector<ProcInfo>& procs) {
    std::wstring base = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\") + cap;
    auto scan = [&](const std::wstring& path, bool nonPackaged) {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return;
        wchar_t name[512];
        for (DWORD i = 0;; ++i) {
            DWORD n = 512;
            if (RegEnumKeyExW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            if (!nonPackaged && !wcscmp(name, L"NonPackaged")) continue;
            ULONGLONG start = 0, stop = 1;
            DWORD sz = sizeof(start);
            if (RegGetValueW(k, name, L"LastUsedTimeStart", RRF_RT_REG_QWORD, nullptr, &start, &sz) != ERROR_SUCCESS) continue;
            sz = sizeof(stop);
            if (RegGetValueW(k, name, L"LastUsedTimeStop", RRF_RT_REG_QWORD, nullptr, &stop, &sz) != ERROR_SUCCESS) continue;
            if (start == 0 || stop != 0) continue;
            std::wstring disp;
            if (nonPackaged) {
                std::wstring exe = name;
                std::replace(exe.begin(), exe.end(), L'#', L'\\');
                if (!InUseBy(procs, ToLower(exe), L"", start)) continue;   // left over (crash, old version)
                disp = FileDisplayName(exe);
            } else {
                if (!InUseBy(procs, L"", ToLower(name), start)) continue;
                disp = PackageDisplay(name);
            }
            if (!disp.empty() && std::find(out.begin(), out.end(), disp) == out.end()) out.push_back(disp);
        }
        RegCloseKey(k);
    };
    scan(base, false);
    scan(base + L"\\NonPackaged", true);
}

// ---- Focus (quiet hours) ----------------------------------------------------------------------
// Windows switches Focus ("Do not disturb") on and off by itself: while a game or a full-screen
// app runs, while the display is duplicated, after updates. Those changes are not shown. The
// info appears only when the user switched it: Windows' notification center, quick settings or
// the Settings app was in front shortly before.
static double g_shellUiAt = -100;
void SysTrackForeground() {
    static HWND last = nullptr;
    static bool lastIsShell = false;
    HWND fg = GetForegroundWindow();
    if (fg != last) {
        last = fg;
        lastIsShell = false;
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
            wchar_t buf[MAX_PATH * 2];
            DWORD n = MAX_PATH * 2;
            if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
                std::wstring exe = ToLower(PathFindFileNameW(buf));
                lastIsShell = exe == L"shellexperiencehost.exe" || exe == L"shellhost.exe" || exe == L"systemsettings.exe";
            }
            CloseHandle(h);
        }
    }
    if (lastIsShell) g_shellUiAt = NowSeconds();
}

typedef LONG(NTAPI* NtQueryWnfStateData_t)(const ULONG64*, const void*, const void*, ULONG*, void*, ULONG*);
static int QueryFocus() {
    static auto fn = (NtQueryWnfStateData_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryWnfStateData");
    if (!fn) return -1;
    const ULONG64 name = 0x0D83063EA3BF1C75ULL;   // WNF_SHEL_QUIETHOURS_ACTIVE_PROFILE_CHANGED
    ULONG stamp = 0, size = 4;
    DWORD val = 0;
    if (fn(&name, nullptr, nullptr, &stamp, &val, &size) < 0) return -1;
    return size >= 4 ? (int)val : 0;
}

void SysPoll() {
    if (!g_running) return;
    // Battery / power
    SYSTEM_POWER_STATUS ps{};
    if (GetSystemPowerStatus(&ps)) {
        g_battery = ps.BatteryFlag != 128 && ps.BatteryFlag != 255;
        g_batteryPct = ps.BatteryLifePercent <= 100 ? ps.BatteryLifePercent : 100;
        bool chg = ps.ACLineStatus == 1;
        if (g_powerKnown && g_battery && chg && !g_charging) OnCharging(true, g_batteryPct, true);
        g_charging = chg;
        g_powerKnown = true;
    }
    // Microphone / camera: registry and process checks on a worker thread (keeps animations smooth)
    static std::atomic<bool> busy{false};
    if (opt.privacy) {
        if (!busy.exchange(true)) {
            std::thread([] {
                std::vector<std::wstring> mic, cam;
                auto procs = RunningProcesses();
                ScanStore(L"microphone", mic, procs);
                ScanStore(L"webcam", cam, procs);
                PostToMain([mic, cam] { if (g_running && opt.privacy) OnPrivacy(mic, cam); });
                busy = false;
            }).detach();
        }
    } else {
        OnPrivacy({}, {});
    }
    // Focus
    int f = QueryFocus();
    if (g_focus == -2) Log(L"island: focus state %d", f);
    if (f >= 0 && g_focus >= 0 && (f != 0) != (g_focus != 0)) {
        if (NowSeconds() - g_shellUiAt < 8) IslandFocusMode(f != 0);
        else { SetFocusQuiet(f != 0); Log(L"island: Focus %s by Windows (not shown)", f ? L"on" : L"off"); }
    } else if (g_focus == -2 && f >= 0) SetFocusQuiet(f != 0);
    g_focus = f;
}

// Read-only check of every source (headless "island-probe"): nothing is changed or shown.
std::wstring SysProbe() {
    std::wstring r;
    wchar_t b[256];
    ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
        ComPtr<IMMDevice> dev;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
            ComPtr<IAudioEndpointVolume> v;
            dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)v.GetAddressOf());
            float l = -1;
            BOOL m = FALSE;
            if (v) { v->GetMasterVolumeLevelScalar(&l); v->GetMute(&m); }
            ComPtr<IPropertyStore> ps;
            std::wstring name;
            int ff = -1;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = pv.pwszVal;
                PropVariantClear(&pv);
                if (SUCCEEDED(ps->GetValue(kFormFactor, &pv)) && pv.vt == VT_UI4) ff = (int)pv.ulVal;
                PropVariantClear(&pv);
            }
            swprintf_s(b, L"volume %.2f mute %d, output \"%s\" (form factor %d); ", l, m, ShortDeviceName(name).c_str(), ff);
            r += b;
        }
    }
    SYSTEM_POWER_STATUS ps{};
    GetSystemPowerStatus(&ps);
    swprintf_s(b, L"battery %s %d %%, AC %d; ", (ps.BatteryFlag != 128 && ps.BatteryFlag != 255) ? L"yes" : L"no", ps.BatteryLifePercent, ps.ACLineStatus);
    r += b;
    std::vector<std::wstring> mic, cam;
    auto procs = RunningProcesses();
    ScanStore(L"microphone", mic, procs);
    ScanStore(L"webcam", cam, procs);
    swprintf_s(b, L"mic in use %d, camera in use %d; focus %d; ", (int)mic.size(), (int)cam.size(), QueryFocus());
    r += b;
    return r;
}

// Caps Lock: a new thread gets an input queue initialised from the current key toggles.
void SysCapsResync() {
    std::thread([] {
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);
        bool on = (GetKeyState(VK_CAPITAL) & 1) != 0;
        PostToMain([on] { SetCapsQuiet(on); });
    }).detach();
}

} // namespace q::isl
