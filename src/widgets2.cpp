// QuasarOS - the 50 desktop widgets added in 2.3 (time, calendar, weather, system, files, apps,
// productivity, media). Frame, gallery and weather data are in widgets.cpp (widgetkit.h).
// Small own data (reminders, counter, habits, water, countdown) is kept in widgets-data.ini.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "widgetkit.h"
#include "hwmon.h"
#include "iconstyle.h"
#include "textfield.h"
#include "apps.h"
#include "windowfx.h"
#include "island.h"
#include "ai.h"
#include "qapps.h"
#include "notes.h"
#include "reminders.h"
#include "shortcuts.h"
#include "calendar.h"
#include "screentime.h"
#include <iphlpapi.h>
#include <netioapi.h>
#include <wlanapi.h>
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <shellapi.h>
#include "clock.h"
#include <shlobj.h>
#include <deque>
#include <map>
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "wlanapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace q {
namespace media {
struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };
void SetPolling(bool on);
Info Get();
void Command(int c);
}

namespace wk {
namespace {

enum X {
    xHourly, xDaily, xUv, xAir, xSun, xWind, xCpu, xRam, xDrives, xNet, xWifi, xIp, xUptime, xTop, xDisplay, xWinVer,
    xRecent, xDownloads, xShots, xTrash, xFolders, xStorage, xFavs, xRecentApps, xShortcuts, xSwitches, xAsk,
    xReminders, xPomodoro, xCounter, xWorld, xDigital, xStopwatch, xTimer, xCountdown, xWeekNo, xYear, xDay, xMoon,
    xBigDay, xWeek, xHolidays, xHabits, xWater, xQuote, xVolume, xPhotos, xMusicBig, xAudioOut, xMic,
    xHardware,
    // 3.0: the built-in apps
    xEvents, xNotes, xScreenTime,
    // 3.1
    xAlarms,
    xCount
};
// widgets.ini entries with a higher type are dropped on load: the count must cover every widget
static_assert(xCount == kExtraCount, "kExtraCount in widgetkit.h must match the widget list");

bool g_dataLoaded = false;
KeyFile& Data() {
    static KeyFile k;
    if (!g_dataLoaded) { g_dataLoaded = true; k = KeyFile(); k.load(g.dataDir + L"\\widgets-data.ini"); }
    return k;
}
void SaveData() { Data().save(g.dataDir + L"\\widgets-data.ini"); }

std::wstring Today() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t b[16];
    swprintf_s(b, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
    return b;
}

// ---- small drawing helpers ----
void Title(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& t, D2D1_COLOR_F c) {
    DrawText(dc, t, Font(S(12), Weight::Bold), D2D1::RectF(r.left + S(16), r.top + S(12), r.right - S(16), r.top + S(28)), c, true);
}
void Center(ID2D1DeviceContext* dc, const std::wstring& t, float size, Weight w, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    DrawText(dc, t, Font(size, w, true), r, c, true);
}
void Pill(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& t, const Pal& p, bool on = false) {
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, (r.bottom - r.top) / 2, (r.bottom - r.top) / 2), Brush(dc, on ? p.accent : Rgba(p.fg.r, p.fg.g, p.fg.b, 0.12f)));
    Center(dc, t, S(11.5f), Weight::Semibold, r, on ? Rgba(1, 1, 1, 1) : p.fg);
}
bool Hit(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
D2D1_RECT_F Local(const D2D1_RECT_F& r, float l, float t, float rr, float b) { return D2D1::RectF(r.left + l, r.top + t, r.left + rr, r.top + b); }
std::wstring Fmt(const wchar_t* f, double v) { wchar_t b[64]; swprintf_s(b, f, v); return b; }
std::wstring Bytes(double b) {
    if (b >= 1e12) return Fmt(L"%.1f TB", b / 1e12);
    if (b >= 1e9) return Fmt(L"%.0f GB", b / 1e9);
    if (b >= 1e6) return Fmt(L"%.0f MB", b / 1e6);
    return Fmt(L"%.0f KB", b / 1e3);
}
std::wstring Deg(double v) { return std::to_wstring((int)std::lround(v)) + L"°"; }
std::wstring Two(int v) { wchar_t b[8]; swprintf_s(b, L"%02d", v); return b; }

void Graph(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::deque<float>& v, D2D1_COLOR_F c, const Pal& p) {
    dc->DrawLine(D2D1::Point2F(r.left, r.bottom), D2D1::Point2F(r.right, r.bottom), Brush(dc, p.line), S(1));
    if (v.size() < 2) return;
    ComPtr<ID2D1PathGeometry> g2;
    gfx.d2d->CreatePathGeometry(&g2);
    ComPtr<ID2D1GeometrySink> k;
    g2->Open(&k);
    float n = 59;
    auto pt = [&](size_t i) { size_t off = 60 - v.size(); return D2D1::Point2F(r.left + (r.right - r.left) * (off + i) / n, r.bottom - (r.bottom - r.top) * std::clamp(v[i], 0.0f, 1.0f)); };
    k->BeginFigure(D2D1::Point2F(pt(0).x, r.bottom), D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i = 0; i < v.size(); ++i) k->AddLine(pt(i));
    k->AddLine(D2D1::Point2F(r.right, r.bottom));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    dc->FillGeometry(g2.Get(), Brush(dc, Rgba(c.r, c.g, c.b, 0.25f)));
    for (size_t i = 1; i < v.size(); ++i) dc->DrawLine(pt(i - 1), pt(i), Brush(dc, c), S(1.8f));
}

// ---- data sampled once per second (only for the widgets shown) ----
std::deque<float> g_cpuHist, g_ramHist;
FILETIME g_i0{}, g_k0{}, g_u0{};
double g_down = 0, g_up = 0;
uint64_t g_inOct = 0, g_outOct = 0;
double g_netAt = 0;
std::wstring g_ssid; int g_signal = -1; double g_wifiAt = -100;
std::wstring g_ip; double g_ipAt = -100;
struct TopApp { std::wstring name; double cpu; };
std::vector<TopApp> g_top; std::map<DWORD, uint64_t> g_procTimes; double g_topAt = 0, g_topWall = 0;
struct FileRow { std::wstring path, name; };
std::vector<FileRow> g_recent, g_downloads; std::wstring g_shot; double g_filesAt = -100;
long long g_trashCount = 0, g_trashSize = 0;
std::vector<std::wstring> g_photos; size_t g_photoIdx = 0; double g_photoAt = 0;
float g_volume = 0; bool g_muted = false, g_micMuted = false; std::wstring g_outName; double g_audioAt = -100;

void SampleCpu() {
    FILETIME i, k, u;
    if (!GetSystemTimes(&i, &k, &u)) return;
    auto v = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    uint64_t di = v(i) - v(g_i0), dk = v(k) - v(g_k0), du = v(u) - v(g_u0);
    if (v(g_k0) && dk + du > 0) { g_cpuHist.push_back((float)std::clamp(1.0 - (double)di / (double)(dk + du), 0.0, 1.0)); if (g_cpuHist.size() > 60) g_cpuHist.pop_front(); }
    g_i0 = i; g_k0 = k; g_u0 = u;
    MEMORYSTATUSEX ms{sizeof(ms)};
    GlobalMemoryStatusEx(&ms);
    g_ramHist.push_back(ms.dwMemoryLoad / 100.0f);
    if (g_ramHist.size() > 60) g_ramHist.pop_front();
}

void SampleNet() {
    MIB_IF_TABLE2* t = nullptr;
    if (GetIfTable2(&t) != NO_ERROR || !t) return;
    uint64_t in = 0, out = 0;
    for (ULONG i = 0; i < t->NumEntries; ++i) {
        auto& r = t->Table[i];
        if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || r.OperStatus != IfOperStatusUp || !r.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        in += r.InOctets; out += r.OutOctets;
    }
    FreeMibTable(t);
    double now = NowSeconds();
    if (g_netAt > 0 && now > g_netAt) { g_down = (double)(in - g_inOct) / (now - g_netAt); g_up = (double)(out - g_outOct) / (now - g_netAt); }
    g_inOct = in; g_outOct = out; g_netAt = now;
}

void SampleWifi() {
    g_ssid.clear(); g_signal = -1;
    HANDLE h = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return;
    WLAN_INTERFACE_INFO_LIST* list = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &list) == ERROR_SUCCESS && list) {
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            if (list->InterfaceInfo[i].isState != wlan_interface_state_connected) continue;
            DWORD sz = 0;
            WLAN_CONNECTION_ATTRIBUTES* ca = nullptr;
            if (WlanQueryInterface(h, &list->InterfaceInfo[i].InterfaceGuid, wlan_intf_opcode_current_connection, nullptr, &sz, (void**)&ca, nullptr) == ERROR_SUCCESS && ca) {
                auto& ss = ca->wlanAssociationAttributes.dot11Ssid;
                g_ssid = Utf8ToWide(std::string((const char*)ss.ucSSID, ss.uSSIDLength));
                g_signal = (int)ca->wlanAssociationAttributes.wlanSignalQuality;
                WlanFreeMemory(ca);
                break;
            }
        }
        WlanFreeMemory(list);
    }
    WlanCloseHandle(h, nullptr);
}

void SampleIp() {
    g_ip.clear();
    ULONG sz = 32 * 1024;
    std::vector<BYTE> buf;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && rc == ERROR_BUFFER_OVERFLOW; ++tries) {
        buf.resize(sz);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS, nullptr,
                                  (IP_ADAPTER_ADDRESSES*)buf.data(), &sz);
    }
    if (rc != NO_ERROR) return;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->FirstGatewayAddress) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            const BYTE* b = (const BYTE*)&((sockaddr_in*)u->Address.lpSockaddr)->sin_addr;
            wchar_t s[32];
            swprintf_s(s, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            g_ip = s;
            return;
        }
    }
}

void SampleTop() {
    double now = NowSeconds();
    std::map<DWORD, uint64_t> cur;
    std::map<DWORD, std::wstring> names;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!h) continue;
        FILETIME c, e, k, u;
        if (GetProcessTimes(h, &c, &e, &k, &u)) {
            cur[pe.th32ProcessID] = (((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime);
            names[pe.th32ProcessID] = pe.szExeFile;
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    if (g_topWall > 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        double wall = (now - g_topWall) * 1e7 * si.dwNumberOfProcessors;
        std::map<std::wstring, double> byName;
        for (auto& [pid, t] : cur) {
            auto it = g_procTimes.find(pid);
            if (it == g_procTimes.end() || pid == 0) continue;
            std::wstring n = names[pid];
            if (n.size() > 4 && ToLower(n.substr(n.size() - 4)) == L".exe") n = n.substr(0, n.size() - 4);
            byName[n] += (double)(t - it->second) / wall;
        }
        g_top.clear();
        for (auto& [n, c] : byName) g_top.push_back({n, c});
        std::sort(g_top.begin(), g_top.end(), [](const TopApp& a, const TopApp& b) { return a.cpu > b.cpu; });
        if (g_top.size() > 3) g_top.resize(3);
    }
    g_procTimes = cur;
    g_topWall = now;
}

std::wstring Known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

std::vector<FileRow> Newest(const std::wstring& dir, const std::wstring& pattern, size_t n, bool byCreation, bool stripLnk) {
    struct E { FileRow r; uint64_t t; };
    std::vector<E> v;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        std::wstring nm = fd.cFileName;
        if (nm == L"." || nm == L".." || ToLower(nm) == L"desktop.ini") continue;
        FILETIME ft = byCreation ? fd.ftCreationTime : fd.ftLastWriteTime;
        std::wstring shown = nm;
        if (stripLnk && shown.size() > 4 && ToLower(shown.substr(shown.size() - 4)) == L".lnk") shown = shown.substr(0, shown.size() - 4);
        v.push_back({{dir + L"\\" + nm, shown}, ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(v.begin(), v.end(), [](const E& a, const E& b) { return a.t > b.t; });
    std::vector<FileRow> out;
    for (size_t i = 0; i < v.size() && i < n; ++i) out.push_back(v[i].r);
    return out;
}

void SampleFiles() {
    std::wstring recentDir = Known(FOLDERID_Recent);
    g_recent = Newest(recentDir, L"*.lnk", 4, false, true);
    g_downloads = Newest(Known(FOLDERID_Downloads), L"*", 4, true, false);
    std::vector<FileRow> shots = Newest(Known(FOLDERID_Desktop), L"Bildschirmfoto*", 1, true, false);
    auto more = Newest(Known(FOLDERID_Desktop), L"Screenshot*", 1, true, false);
    auto pics = Newest(Known(FOLDERID_Pictures) + L"\\Screenshots", L"*.png", 1, true, false);
    g_shot = !shots.empty() ? shots[0].path : !more.empty() ? more[0].path : !pics.empty() ? pics[0].path : L"";
    SHQUERYRBINFO rb{sizeof(rb)};
    if (SUCCEEDED(SHQueryRecycleBinW(nullptr, &rb))) { g_trashCount = rb.i64NumItems; g_trashSize = rb.i64Size; }
}

void SamplePhotos() {
    g_photos.clear();
    std::wstring pics = Known(FOLDERID_Pictures);
    for (const std::wstring& d : {pics, pics + L"\\Screenshots", pics + L"\\Camera Roll", pics + L"\\Eigene Aufnahmen"})
        for (const wchar_t* pat : {L"*.jpg", L"*.jpeg", L"*.png", L"*.heic", L"*.webp"})
            for (auto& r : Newest(d, pat, 30, false, false)) g_photos.push_back(r.path);
}

ComPtr<IAudioEndpointVolume> Endpoint(EDataFlow flow) {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioEndpointVolume> v;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return v;
    if (FAILED(en->GetDefaultAudioEndpoint(flow, eConsole, &dev))) return v;
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)v.GetAddressOf());
    if (flow == eRender) {
        ComPtr<IPropertyStore> ps;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) g_outName = pv.pwszVal;
            PropVariantClear(&pv);
        }
    }
    return v;
}

void SampleAudio() {
    if (auto v = Endpoint(eRender)) { BOOL m = FALSE; v->GetMasterVolumeLevelScalar(&g_volume); v->GetMute(&m); g_muted = m != FALSE; }
    if (auto c = Endpoint(eCapture)) { BOOL m = FALSE; c->GetMute(&m); g_micMuted = m != FALSE; }
}

// ---- time helpers ----
struct Zone { const wchar_t* key; const wchar_t* de; const wchar_t* en; DYNAMIC_TIME_ZONE_INFORMATION tz; bool ok; };
std::vector<Zone>& Zones() {
    static std::vector<Zone> z = {{L"Eastern Standard Time", L"New York", L"New York", {}, false},
                                  {L"GMT Standard Time", L"London", L"London", {}, false},
                                  {L"Tokyo Standard Time", L"Tokio", L"Tokyo", {}, false},
                                  {L"AUS Eastern Standard Time", L"Sydney", L"Sydney", {}, false},
                                  {L"Pacific Standard Time", L"Los Angeles", L"Los Angeles", {}, false},
                                  {L"W. Europe Standard Time", L"Zürich", L"Zurich", {}, false},
                                  {L"Russian Standard Time", L"Moskau", L"Moscow", {}, false},
                                  {L"Arabian Standard Time", L"Dubai", L"Dubai", {}, false},
                                  {L"India Standard Time", L"Mumbai", L"Mumbai", {}, false},
                                  {L"China Standard Time", L"Peking", L"Beijing", {}, false},
                                  {L"Singapore Standard Time", L"Singapur", L"Singapore", {}, false},
                                  {L"E. South America Standard Time", L"São Paulo", L"São Paulo", {}, false},
                                  // 3.1 (Clock app): appended, so the numbers saved in settings stay valid
                                  {L"W. Europe Standard Time", L"Berlin", L"Berlin", {}, false},
                                  {L"Romance Standard Time", L"Paris", L"Paris", {}, false},
                                  {L"Romance Standard Time", L"Madrid", L"Madrid", {}, false},
                                  {L"Turkey Standard Time", L"Istanbul", L"Istanbul", {}, false},
                                  {L"Egypt Standard Time", L"Kairo", L"Cairo", {}, false},
                                  {L"South Africa Standard Time", L"Johannesburg", L"Johannesburg", {}, false},
                                  {L"E. Africa Standard Time", L"Nairobi", L"Nairobi", {}, false},
                                  {L"SE Asia Standard Time", L"Bangkok", L"Bangkok", {}, false},
                                  {L"Korea Standard Time", L"Seoul", L"Seoul", {}, false},
                                  {L"China Standard Time", L"Hongkong", L"Hong Kong", {}, false},
                                  {L"Eastern Standard Time", L"Toronto", L"Toronto", {}, false},
                                  {L"Central Standard Time", L"Chicago", L"Chicago", {}, false},
                                  {L"Central Standard Time (Mexico)", L"Mexiko-Stadt", L"Mexico City", {}, false},
                                  {L"Hawaiian Standard Time", L"Honolulu", L"Honolulu", {}, false},
                                  {L"New Zealand Standard Time", L"Auckland", L"Auckland", {}, false},
                                  {L"Argentina Standard Time", L"Buenos Aires", L"Buenos Aires", {}, false}};
    static bool init = false;
    if (!init) {
        init = true;
        DYNAMIC_TIME_ZONE_INFORMATION d{};
        for (DWORD i = 0; EnumDynamicTimeZoneInformation(i, &d) == ERROR_SUCCESS; ++i)
            for (auto& zz : z) if (!wcscmp(d.TimeZoneKeyName, zz.key)) { zz.tz = d; zz.ok = true; }
    }
    return z;
}

std::vector<int> CitiesOf(const std::wstring& opt) {
    std::vector<int> v;
    for (size_t a = 0; a < opt.size();) {
        size_t e = opt.find(L',', a);
        if (e == std::wstring::npos) e = opt.size();
        int c = _wtoi(opt.substr(a, e - a).c_str());
        if (e > a && c >= 0 && c < (int)Zones().size() && std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
        a = e + 1;
    }
    if (v.empty()) v = {0, 1, 2, 3};
    return v;
}

int DayOfYear(const SYSTEMTIME& st) {
    static const int cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    bool leap = (st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0;
    return cum[st.wMonth - 1] + st.wDay + (leap && st.wMonth > 2 ? 1 : 0);
}
int64_t DayNumber(int y, int m, int d) {   // days since 1601-01-01
    SYSTEMTIME s{};
    s.wYear = (WORD)y; s.wMonth = (WORD)m; s.wDay = (WORD)d;
    FILETIME ft;
    SystemTimeToFileTime(&s, &ft);
    return (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 864000000000ULL);
}
int64_t TodayNumber() { SYSTEMTIME st; GetLocalTime(&st); return DayNumber(st.wYear, st.wMonth, st.wDay); }
int IsoWeek(const SYSTEMTIME& st) {
    int64_t dn = DayNumber(st.wYear, st.wMonth, st.wDay);
    int wd = (int)((dn + 0) % 7);   // 1601-01-01 was a Monday: 0 = Monday
    int64_t thursday = dn - wd + 3;
    SYSTEMTIME t{};
    FILETIME ft;
    uint64_t v = (uint64_t)thursday * 864000000000ULL;
    ft.dwLowDateTime = (DWORD)v; ft.dwHighDateTime = (DWORD)(v >> 32);
    FileTimeToSystemTime(&ft, &t);
    return (int)((thursday - DayNumber(t.wYear, 1, 1)) / 7) + 1;
}
void Easter(int y, int& m, int& d) {
    int a = y % 19, b = y / 100, c = y % 100, dd = b / 4, e = b % 4, f = (b + 8) / 25, g2 = (b - f + 1) / 3;
    int h = (19 * a + b - dd - g2 + 15) % 30, i = c / 4, k = c % 4, l = (32 + 2 * e + 2 * i - h - k) % 7, mm = (a + 11 * h + 22 * l) / 451;
    m = (h + l - 7 * mm + 114) / 31;
    d = ((h + l - 7 * mm + 114) % 31) + 1;
}
struct Holiday { int64_t day; std::wstring name; };
std::vector<Holiday> Holidays() {
    std::vector<Holiday> v;
    SYSTEMTIME st;
    GetLocalTime(&st);
    for (int y = st.wYear; y <= st.wYear + 1; ++y) {
        int em, ed;
        Easter(y, em, ed);
        int64_t e = DayNumber(y, em, ed);
        v.push_back({DayNumber(y, 1, 1), T(L"Neujahr", L"New Year's Day")});
        v.push_back({DayNumber(y, 1, 2), T(L"Berchtoldstag", L"Berchtold's Day")});
        v.push_back({e - 2, T(L"Karfreitag", L"Good Friday")});
        v.push_back({e + 1, T(L"Ostermontag", L"Easter Monday")});
        v.push_back({e + 39, T(L"Auffahrt", L"Ascension Day")});
        v.push_back({e + 50, T(L"Pfingstmontag", L"Whit Monday")});
        v.push_back({DayNumber(y, 8, 1), T(L"Bundesfeier", L"Swiss National Day")});
        v.push_back({DayNumber(y, 12, 25), T(L"Weihnachten", L"Christmas Day")});
        v.push_back({DayNumber(y, 12, 26), T(L"Stephanstag", L"St Stephen's Day")});
    }
    int64_t t = TodayNumber();
    std::vector<Holiday> out;
    for (auto& h : v) if (h.day >= t) out.push_back(h);
    std::sort(out.begin(), out.end(), [](const Holiday& a, const Holiday& b) { return a.day < b.day; });
    return out;
}
std::wstring DateOf(int64_t day, const wchar_t* fmt) {
    uint64_t v = (uint64_t)day * 864000000000ULL;
    FILETIME ft{(DWORD)v, (DWORD)(v >> 32)};
    SYSTEMTIME s;
    FileTimeToSystemTime(&ft, &s);
    wchar_t b[64] = {};
    GetDateFormatEx(LocaleName(), 0, &s, fmt, b, 64, nullptr);
    return b;
}

// ---- timers ----
// The Timer and Stopwatch widgets show the Clock app's timer and stopwatch (one of each, like on
// the Mac); g_tmLeft is only the widget's preset for the next start.
double g_tmLeft = 300;
double g_pmEnd = 0, g_pmLeft = 25 * 60; bool g_pmRun = false, g_pmBreak = false;
TextField g_remEdit; bool g_remEditing = false;

std::wstring Clock(double secs, bool tenths = false) {
    if (secs < 0) secs = 0;
    int s = (int)secs;
    wchar_t b[32];
    if (tenths) swprintf_s(b, L"%02d:%02d,%d", s / 60, s % 60, (int)((secs - s) * 10));
    else if (s >= 3600) swprintf_s(b, L"%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else swprintf_s(b, L"%02d:%02d", s / 60, s % 60);
    return b;
}

const std::vector<std::pair<const wchar_t*, const wchar_t*>>& Quotes() {
    // short sayings of authors long in the public domain (own wording of the translations)
    static const std::vector<std::pair<const wchar_t*, const wchar_t*>> q = {
        {L"Eine Reise von tausend Meilen beginnt mit dem ersten Schritt. – Laozi", L"A journey of a thousand miles begins with a single step. – Laozi"},
        {L"Nichts ist so beständig wie der Wandel. – Heraklit", L"The only constant in life is change. – Heraclitus"},
        {L"Ich weiß, dass ich nichts weiß. – Sokrates", L"I know that I know nothing. – Socrates"},
        {L"Gut gemacht ist besser als gut gesagt. – Benjamin Franklin", L"Well done is better than well said. – Benjamin Franklin"},
        {L"Nicht weil es schwer ist, wagen wir es nicht, sondern weil wir es nicht wagen, ist es schwer. – Seneca", L"It is not because things are difficult that we do not dare; it is because we do not dare that they are difficult. – Seneca"},
        {L"Während man es aufschiebt, verrinnt das Leben. – Seneca", L"While we put things off, life speeds by. – Seneca"},
        {L"Das Glück deines Lebens hängt von deinen Gedanken ab. – Marc Aurel", L"The happiness of your life depends upon the quality of your thoughts. – Marcus Aurelius"},
        {L"Rede nicht darüber, was ein guter Mensch ist. Sei einer. – Marc Aurel", L"Waste no more time arguing what a good man should be. Be one. – Marcus Aurelius"},
        {L"Nicht die Dinge beunruhigen uns, sondern unsere Meinungen über sie. – Epiktet", L"Men are disturbed not by things, but by the views they take of them. – Epictetus"},
        {L"Es ist nicht wichtig, wie langsam du gehst, solange du nicht stehen bleibst. – Konfuzius", L"It does not matter how slowly you go as long as you do not stop. – Confucius"},
        {L"Genie ist ein Prozent Inspiration und neunundneunzig Prozent Transpiration. – Thomas Edison", L"Genius is one percent inspiration and ninety-nine percent perspiration. – Thomas Edison"},
        {L"Wer gar zu viel bedenkt, wird wenig leisten. – Friedrich Schiller", L"He who weighs too much will achieve little. – Friedrich Schiller"},
        {L"Es ist nicht genug zu wissen, man muss auch anwenden. – Goethe", L"Knowing is not enough; we must apply. – Goethe"},
        {L"Die Zeit ist das kostbarste Gut. – Theophrast", L"Time is the most valuable thing a man can spend. – Theophrastus"},
        {L"Wer kämpft, kann verlieren. Wer nicht kämpft, hat schon verloren. – Bertolt Brecht zugeschrieben", L"Who fights can lose. Who does not fight has already lost. – attributed to Brecht"},
        {L"Das Leben ist kurz, die Kunst ist lang. – Hippokrates", L"Life is short, art is long. – Hippocrates"},
        {L"Wissen ist Macht. – Francis Bacon", L"Knowledge is power. – Francis Bacon"},
        {L"Der Anfang ist die Hälfte des Ganzen. – Aristoteles", L"The beginning is half of the whole. – Aristotle"},
    };
    return q;
}

// 3.0: the reminders of this widget moved into the Reminders app (once)
void MigrateReminders() {
    if (SettingI(L"remMigrated", 0)) return;
    SetSettingI(L"remMigrated", 1);
    std::vector<std::wstring> v;
    int n = Data().geti(L"rem.count", 0);
    for (int i = 0; i < n; ++i) v.push_back(Data().get(L"rem." + std::to_wstring(i), L""));
    for (auto& t : v) if (!t.empty()) reminders::Add(t);
    Data().seti(L"rem.count", 0);
    SaveData();
}

std::vector<std::wstring> Reminders() {
    std::vector<std::wstring> v;
    int n = Data().geti(L"rem.count", 0);
    for (int i = 0; i < n; ++i) v.push_back(Data().get(L"rem." + std::to_wstring(i), L""));
    return v;
}
void SetReminders(const std::vector<std::wstring>& v) {
    Data().seti(L"rem.count", (int)v.size());
    for (size_t i = 0; i < v.size(); ++i) Data().set(L"rem." + std::to_wstring(i), v[i]);
    SaveData();
}

const wchar_t* kHabits[3][2] = {{L"Bewegung", L"Exercise"}, {L"Lesen", L"Reading"}, {L"Meditation", L"Meditation"}};

struct App4 { std::wstring name, launch, icon, key; };
std::vector<App4> Pins() {
    std::vector<App4> v;
    KeyFile k;
    if (!k.load(g.dataDir + L"\\dock.ini")) return v;
    for (int i = 0; i < 64 && v.size() < 4; ++i) {
        std::wstring s = k.get(L"pin." + std::to_wstring(i));
        if (s.empty()) break;
        std::vector<std::wstring> parts;
        size_t a = 0, b;
        while ((b = s.find(L'|', a)) != std::wstring::npos) { parts.push_back(s.substr(a, b - a)); a = b + 1; }
        parts.push_back(s.substr(a));
        if (parts.size() < 4) continue;
        if (parts[3] == L"quasar.files") parts[2] = apps::FilesExe();
        if (parts[3] == L"quasaros.settings") parts[2] = g.exeDir + L"\\QuasarOS.exe";
        v.push_back({parts[0], parts[1], parts[2], parts[3]});
    }
    return v;
}

// Files and folders keep their own picture; only app icons follow the style.
void PlainIcon(ID2D1DeviceContext* dc, const std::wstring& path, const D2D1_RECT_F& r) {
    if (ID2D1Bitmap* b = IconFor(dc, path, (int)std::max(r.right - r.left, r.bottom - r.top))) style::DrawIcon(dc, b, r, 1.0f, style::kDefault);
}

void DrawIconCell(ID2D1DeviceContext* dc, const std::wstring& icon, const D2D1_RECT_F& c) {
    float s = std::min(c.right - c.left, c.bottom - c.top) - S(14);
    float cx = (c.left + c.right) / 2, cy = (c.top + c.bottom) / 2;
    DrawAppIcon(dc, icon, D2D1::RectF(cx - s / 2, cy - s / 2, cx + s / 2, cy + s / 2), 1.0f);
}
D2D1_RECT_F Quad(const D2D1_RECT_F& r, int i) {
    float pad = S(12), w = (r.right - r.left - 2 * pad) / 2, h = (r.bottom - r.top - 2 * pad) / 2;
    return D2D1::RectF(r.left + pad + (i % 2) * w, r.top + pad + (i / 2) * h, r.left + pad + (i % 2 + 1) * w, r.top + pad + (i / 2 + 1) * h);
}

void Rows(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, const std::vector<FileRow>& rows, const std::wstring& empty) {
    if (rows.empty()) { DrawText(dc, empty, Font(S(12)), D2D1::RectF(r.left + S(16), r.top + S(40), r.right - S(12), r.top + S(58)), p.sub, true); return; }
    for (size_t i = 0; i < rows.size() && i < 4; ++i) {
        float y = r.top + S(34) + i * S(28);
        PlainIcon(dc, rows[i].path, D2D1::RectF(r.left + S(14), y, r.left + S(36), y + S(22)));
        DrawText(dc, rows[i].name, Font(S(12)), D2D1::RectF(r.left + S(42), y, r.right - S(12), y + S(22)), p.fg, true);
    }
}

void Moon(ID2D1DeviceContext* dc, float cx, float cy, float rad, double phase, const Pal& p) {
    D2D1_COLOR_F lit = p.dim ? p.fg : Rgba(0.96f, 0.95f, 0.88f, 1), dark = Rgba(0.2f, 0.2f, 0.22f, 0.9f);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), Brush(dc, dark));
    bool waxing = phase < 0.5;
    ComPtr<ID2D1PathGeometry> half;
    gfx.d2d->CreatePathGeometry(&half);
    ComPtr<ID2D1GeometrySink> k;
    half->Open(&k);
    k->BeginFigure(D2D1::Point2F(cx, cy - rad), D2D1_FIGURE_BEGIN_FILLED);
    k->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy + rad), D2D1::SizeF(rad, rad), 0, waxing ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    dc->FillGeometry(half.Get(), Brush(dc, lit));
    double illum = (1 - cos(phase * 2 * 3.14159265)) / 2;
    float rx = rad * (float)std::fabs(cos(phase * 2 * 3.14159265));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, rad), Brush(dc, illum < 0.5 ? dark : lit));
}
double MoonPhase() {
    SYSTEMTIME st;
    GetSystemTime(&st);
    double days = (double)(DayNumber(st.wYear, st.wMonth, st.wDay) - DayNumber(2000, 1, 6)) + (st.wHour + st.wMinute / 60.0) / 24.0 - 18.25 / 24.0;
    double ph = std::fmod(days / 29.530588853, 1.0);
    return ph < 0 ? ph + 1 : ph;
}
std::wstring MoonName(double ph) {
    int i = (int)std::floor(ph * 8 + 0.5) % 8;
    static const wchar_t* n[8][2] = {{L"Neumond", L"New Moon"}, {L"Zunehmende Sichel", L"Waxing Crescent"}, {L"Erstes Viertel", L"First Quarter"},
                                     {L"Zunehmender Mond", L"Waxing Gibbous"}, {L"Vollmond", L"Full Moon"}, {L"Abnehmender Mond", L"Waning Gibbous"},
                                     {L"Letztes Viertel", L"Last Quarter"}, {L"Abnehmende Sichel", L"Waning Crescent"}};
    return T(n[i][0], n[i][1]);
}

bool NeedCity(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p, const std::wstring& title) {
    if (CityEditing()) { DrawCityEdit(dc, r, p); return true; }
    if (SettingS(L"weatherCity", L"").empty()) {
        Title(dc, r, title, p.fg);
        AiDrawWrapped(dc, T(L"Klicken, um einen Ort einzugeben", L"Click to enter a place"), AiWrapFont(S(12)), D2D1::RectF(r.left + S(16), r.top + S(34), r.right - S(14), r.bottom - S(10)), p.sub);
        return true;
    }
    const Weather& w = WeatherNow();
    if (!w.ok) {
        Title(dc, r, title, p.fg);
        DrawText(dc, w.busy ? std::wstring(T(L"Wird geladen …", L"Loading…")) : w.error, Font(S(12)), D2D1::RectF(r.left + S(16), r.top + S(34), r.right - S(12), r.top + S(52)), p.sub, true);
        return true;
    }
    return false;
}

} // namespace

// ---- drawing ----
int WorldClockCityCount() { return (int)Zones().size(); }
std::wstring WorldClockCityName(int i) { auto& z = Zones(); return i >= 0 && i < (int)z.size() ? std::wstring(T(z[i].de, z[i].en)) : L""; }
std::vector<int> WorldClockCities(const std::wstring& opt) { return CitiesOf(opt); }
int WorldClockFind(const std::wstring& lowerName) {
    auto& z = Zones();
    for (int i = 0; i < (int)z.size(); ++i)
        if (lowerName == ToLower(z[i].de) || lowerName == ToLower(z[i].en) || lowerName == ToLower(T(z[i].de, z[i].en))) return i;
    return -1;
}
bool WorldClockTime(int i, SYSTEMTIME& out) {
    auto& z = Zones();
    SYSTEMTIME utc;
    GetSystemTime(&utc);
    out = utc;
    return i >= 0 && i < (int)z.size() && z[i].ok && SystemTimeToTzSpecificLocalTimeEx(&z[i].tz, &utc, &out);
}

void DrawExtra(ID2D1DeviceContext* dc, int type, const D2D1_RECT_F& r, const Pal& p, const std::wstring& opt) {
    int x = type - kFirstExtra;
    float W = r.right - r.left, H = r.bottom - r.top;
    SYSTEMTIME st;
    GetLocalTime(&st);
    switch (x) {
    case xHourly: {
        if (NeedCity(dc, r, p, T(L"Stündlich", L"Hourly"))) break;
        const Weather& w = WeatherNow();
        Title(dc, r, w.city, p.fg);
        size_t n = std::min<size_t>(6, w.hourTemp.size());
        for (size_t i = 0; i < n; ++i) {
            float cx = r.left + S(16) + (W - S(32)) * (i + 0.5f) / 6;
            Center(dc, w.hourLabel[i], S(11), Weight::Semibold, D2D1::RectF(cx - S(26), r.top + S(40), cx + S(26), r.top + S(56)), p.sub);
            DrawWeatherGlyph(dc, cx, r.top + S(82), S(30), w.hourCode[i], p);
            Center(dc, Deg(w.hourTemp[i]), S(14), Weight::Semibold, D2D1::RectF(cx - S(26), r.top + S(108), cx + S(26), r.top + S(128)), p.fg);
        }
        break;
    }
    case xDaily: {
        if (NeedCity(dc, r, p, T(L"5 Tage", L"5 Days"))) break;
        const Weather& w = WeatherNow();
        size_t n = std::min<size_t>(5, w.dayMax.size());
        for (size_t i = 0; i < n; ++i) {
            float y = r.top + S(14) + i * S(26);
            DrawText(dc, w.dayLabel[i], Font(S(12), Weight::Semibold), D2D1::RectF(r.left + S(16), y, r.left + S(86), y + S(22)), p.fg, true);
            DrawWeatherGlyph(dc, r.left + S(110), y + S(11), S(20), w.dayCode[i], p);
            DrawTextRight(dc, Deg(w.dayMin[i]), Font(S(12)), D2D1::RectF(r.left + S(130), y, r.left + S(180), y + S(22)), p.sub);
            float bx0 = r.left + S(190), bx1 = r.right - S(58);
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, y + S(9), bx1, y + S(13)), S(2), S(2)), Brush(dc, p.line));
            double lo = 100, hi = -100;
            for (size_t j = 0; j < n; ++j) { lo = std::min(lo, w.dayMin[j]); hi = std::max(hi, w.dayMax[j]); }
            float f0 = (float)((w.dayMin[i] - lo) / std::max(1.0, hi - lo)), f1 = (float)((w.dayMax[i] - lo) / std::max(1.0, hi - lo));
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0 + (bx1 - bx0) * f0, y + S(9), bx0 + (bx1 - bx0) * f1, y + S(13)), S(2), S(2)), Brush(dc, p.dim ? p.fg : Hex(0xFF9F0A)));
            DrawText(dc, Deg(w.dayMax[i]), Font(S(12), Weight::Semibold), D2D1::RectF(r.right - S(50), y, r.right - S(12), y + S(22)), p.fg);
        }
        break;
    }
    case xUv: {
        if (NeedCity(dc, r, p, T(L"UV-Index", L"UV Index"))) break;
        double uv = WeatherNow().uv;
        Title(dc, r, T(L"UV-Index", L"UV Index"), p.fg);
        Center(dc, Fmt(L"%.0f", uv), S(40), Weight::Regular, D2D1::RectF(r.left, r.top + S(32), r.right, r.top + S(84)), p.fg);
        std::wstring lvl = uv < 3 ? T(L"Niedrig", L"Low") : uv < 6 ? T(L"Mäßig", L"Moderate") : uv < 8 ? T(L"Hoch", L"High") : uv < 11 ? T(L"Sehr hoch", L"Very High") : T(L"Extrem", L"Extreme");
        Center(dc, lvl, S(13), Weight::Semibold, D2D1::RectF(r.left, r.top + S(88), r.right, r.top + S(106)), p.fg);
        float bx0 = r.left + S(18), bx1 = r.right - S(18), by = r.bottom - S(26);
        D2D1_GRADIENT_STOP gs[4] = {{0, Hex(0x34C759)}, {0.35f, Hex(0xFFCC00)}, {0.7f, Hex(0xFF3B30)}, {1, Hex(0xAF52DE)}};
        ComPtr<ID2D1GradientStopCollection> col;
        dc->CreateGradientStopCollection(gs, 4, &col);
        ComPtr<ID2D1LinearGradientBrush> b;
        if (col) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(bx0, 0), D2D1::Point2F(bx1, 0)), col.Get(), &b);
        if (b) dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by, bx1, by + S(5)), S(2.5f), S(2.5f)), b.Get());
        float kx = bx0 + (bx1 - bx0) * (float)std::clamp(uv / 11.0, 0.0, 1.0);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, by + S(2.5f)), S(5), S(5)), Brush(dc, Rgba(1, 1, 1, 1)));
        break;
    }
    case xAir: {
        if (NeedCity(dc, r, p, T(L"Luftqualität", L"Air Quality"))) break;
        double a = WeatherNow().aqi;
        Title(dc, r, T(L"Luftqualität", L"Air Quality"), p.fg);
        if (a < 0) { DrawText(dc, L"–", Font(S(30)), Local(r, S(16), S(40), W - S(16), S(80)), p.fg); break; }
        std::wstring lvl = a <= 20 ? T(L"Gut", L"Good") : a <= 40 ? T(L"Angemessen", L"Fair") : a <= 60 ? T(L"Mäßig", L"Moderate") : a <= 80 ? T(L"Schlecht", L"Poor") : T(L"Sehr schlecht", L"Very Poor");
        uint32_t c = a <= 20 ? 0x34C759 : a <= 40 ? 0x8BD346 : a <= 60 ? 0xFFCC00 : a <= 80 ? 0xFF9500 : 0xFF3B30;
        Ring(dc, r.left + W / 2, r.top + S(80), S(32), (float)std::clamp(a / 100.0, 0.02, 1.0), p.dim ? p.fg : Hex(c), p.line, S(6));
        Center(dc, Fmt(L"%.0f", a), S(18), Weight::Semibold, D2D1::RectF(r.left, r.top + S(68), r.right, r.top + S(92)), p.fg);
        Center(dc, lvl, S(12), Weight::Semibold, D2D1::RectF(r.left, r.bottom - S(32), r.right, r.bottom - S(14)), p.fg);
        break;
    }
    case xSun: {
        if (NeedCity(dc, r, p, T(L"Sonne", L"Sun"))) break;
        const Weather& w = WeatherNow();
        Title(dc, r, T(L"Sonne", L"Sun"), p.fg);
        DrawWeatherGlyph(dc, r.left + W / 2, r.top + S(58), S(34), 0, p);
        DrawText(dc, T(L"Aufgang", L"Sunrise"), Font(S(11)), Local(r, S(16), S(92), W / 2, S(108)), p.sub);
        DrawText(dc, w.sunrise, Font(S(17), Weight::Semibold), Local(r, S(16), S(108), W / 2, S(132)), p.fg);
        DrawText(dc, T(L"Untergang", L"Sunset"), Font(S(11)), Local(r, W / 2 + S(4), S(92), W - S(12), S(108)), p.sub);
        DrawText(dc, w.sunset, Font(S(17), Weight::Semibold), Local(r, W / 2 + S(4), S(108), W - S(12), S(132)), p.fg);
        break;
    }
    case xWind: {
        if (NeedCity(dc, r, p, T(L"Wind", L"Wind"))) break;
        const Weather& w = WeatherNow();
        Title(dc, r, T(L"Wind", L"Wind"), p.fg);
        float cx = r.left + W / 2, cy = r.top + S(78), rad = S(34);
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), Brush(dc, p.line), S(2));
        float a = (float)((w.windDir + 180) * 3.14159265 / 180);   // the arrow points where the wind blows to
        dc->DrawLine(D2D1::Point2F(cx - sinf(a) * rad * 0.7f, cy + cosf(a) * rad * 0.7f), D2D1::Point2F(cx + sinf(a) * rad * 0.8f, cy - cosf(a) * rad * 0.8f), Brush(dc, p.accent), S(3));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + sinf(a) * rad * 0.8f, cy - cosf(a) * rad * 0.8f), S(4), S(4)), Brush(dc, p.accent));
        Center(dc, Fmt(L"%.0f km/h", w.wind), S(15), Weight::Semibold, D2D1::RectF(r.left, r.bottom - S(32), r.right, r.bottom - S(12)), p.fg);
        break;
    }
    case xCpu:
    case xRam: {
        bool cpu = x == xCpu;
        auto& h = cpu ? g_cpuHist : g_ramHist;
        Title(dc, r, cpu ? T(L"Prozessor", L"Processor") : T(L"Arbeitsspeicher", L"Memory"), p.fg);
        float v = h.empty() ? 0 : h.back();
        DrawTextRight(dc, Fmt(L"%.0f %%", v * 100), Font(S(16), Weight::Semibold), Local(r, W / 2, S(10), W - S(16), S(32)), p.fg);
        Graph(dc, Local(r, S(16), S(46), W - S(16), H - S(16)), h, p.dim ? p.fg : (cpu ? Hex(0x0A84FF) : Hex(0x34C759)), p);
        break;
    }
    case xDrives: {
        Title(dc, r, T(L"Laufwerke", L"Drives"), p.fg);
        wchar_t buf[256] = {};
        GetLogicalDriveStringsW(255, buf);
        int n = 0;
        for (wchar_t* d = buf; *d && n < 3; d += wcslen(d) + 1) {
            if (GetDriveTypeW(d) != DRIVE_FIXED) continue;
            ULARGE_INTEGER fr{}, tot{};
            if (!GetDiskFreeSpaceExW(d, nullptr, &tot, &fr) || !tot.QuadPart) continue;
            float y = r.top + S(36) + n * S(38);
            float used = 1.0f - (float)fr.QuadPart / tot.QuadPart;
            DrawText(dc, std::wstring(d).substr(0, 2), Font(S(12), Weight::Semibold), Local(r, S(16), y - r.top, S(50), y - r.top + S(16)), p.fg);
            DrawTextRight(dc, Bytes((double)fr.QuadPart) + T(L" frei", L" free"), Font(S(11)), Local(r, S(50), y - r.top, W - S(16), y - r.top + S(16)), p.sub);
            D2D1_RECT_F bar = Local(r, S(16), y - r.top + S(20), W - S(16), y - r.top + S(26));
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, p.line));
            bar.right = bar.left + (bar.right - bar.left) * used;
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, p.dim ? p.fg : (used > 0.9f ? Hex(0xFF3B30) : Hex(0x0A84FF))));
            ++n;
        }
        break;
    }
    case xNet: {
        Title(dc, r, T(L"Netzwerk", L"Network"), p.fg);
        auto rate = [](double b) { return b >= 1e6 ? Fmt(L"%.1f MB/s", b / 1e6) : Fmt(L"%.0f KB/s", b / 1e3); };
        DrawText(dc, L"\u2193", Font(S(22), Weight::Bold), Local(r, S(16), S(40), S(40), S(70)), p.dim ? p.fg : Hex(0x0A84FF));
        DrawText(dc, rate(g_down), Font(S(17), Weight::Semibold), Local(r, S(42), S(44), W - S(10), S(68)), p.fg);
        DrawText(dc, L"\u2191", Font(S(22), Weight::Bold), Local(r, S(16), S(84), S(40), S(114)), p.dim ? p.fg : Hex(0x34C759));
        DrawText(dc, rate(g_up), Font(S(17), Weight::Semibold), Local(r, S(42), S(88), W - S(10), S(112)), p.fg);
        break;
    }
    case xWifi: {
        Title(dc, r, T(L"WLAN", L"Wi-Fi"), p.fg);
        float cx = r.left + W / 2, cy = r.top + S(84);
        int bars = g_signal < 0 ? 0 : g_signal > 75 ? 3 : g_signal > 45 ? 2 : 1;
        for (int i = 1; i <= 3; ++i) {
            float rr = S(10) * i + S(4);
            ComPtr<ID2D1PathGeometry> g2;
            gfx.d2d->CreatePathGeometry(&g2);
            ComPtr<ID2D1GeometrySink> k;
            g2->Open(&k);
            k->BeginFigure(D2D1::Point2F(cx - rr * 0.7f, cy - rr * 0.7f), D2D1_FIGURE_BEGIN_HOLLOW);
            k->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + rr * 0.7f, cy - rr * 0.7f), D2D1::SizeF(rr, rr), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            k->EndFigure(D2D1_FIGURE_END_OPEN);
            k->Close();
            dc->DrawGeometry(g2.Get(), Brush(dc, i <= bars ? p.fg : p.line), S(3.5f));
        }
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + S(2)), S(3.5f), S(3.5f)), Brush(dc, bars ? p.fg : p.line));
        Center(dc, g_ssid.empty() ? std::wstring(T(L"Kein WLAN", L"No Wi-Fi")) : g_ssid, S(13), Weight::Semibold, D2D1::RectF(r.left + S(10), r.bottom - S(40), r.right - S(10), r.bottom - S(22)), p.fg);
        if (g_signal >= 0) Center(dc, std::to_wstring(g_signal) + L" %", S(11), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(22), r.right, r.bottom - S(8)), p.sub);
        break;
    }
    case xIp: {
        Title(dc, r, T(L"IP-Adresse", L"IP Address"), p.fg);
        wchar_t host[256] = {};
        DWORD n = 256;
        GetComputerNameExW(ComputerNameDnsHostname, host, &n);
        Center(dc, g_ip.empty() ? std::wstring(L"–") : g_ip, S(19), Weight::Semibold, D2D1::RectF(r.left + S(8), r.top + S(56), r.right - S(8), r.top + S(84)), p.fg);
        Center(dc, host, S(12), Weight::Regular, D2D1::RectF(r.left + S(8), r.top + S(88), r.right - S(8), r.top + S(106)), p.sub);
        break;
    }
    case xUptime: {
        Title(dc, r, T(L"Betriebszeit", L"Uptime"), p.fg);
        ULONGLONG s = GetTickCount64() / 1000;
        int d = (int)(s / 86400), h = (int)(s / 3600 % 24), m = (int)(s / 60 % 60);
        std::wstring t = d ? std::to_wstring(d) + T(L" T ", L" d ") + std::to_wstring(h) + L" h" : std::to_wstring(h) + L" h " + std::to_wstring(m) + L" min";
        Center(dc, t, S(22), Weight::Semibold, D2D1::RectF(r.left, r.top + S(52), r.right, r.top + S(86)), p.fg);
        Center(dc, T(L"seit dem letzten Start", L"since the last start"), S(11), Weight::Regular, D2D1::RectF(r.left, r.top + S(90), r.right, r.top + S(106)), p.sub);
        break;
    }
    case xTop: {
        Title(dc, r, T(L"Top-Apps", L"Top Apps"), p.fg);
        if (g_top.empty()) { DrawText(dc, T(L"Wird gemessen …", L"Measuring…"), Font(S(12)), Local(r, S(16), S(40), W - S(12), S(58)), p.sub); break; }
        for (size_t i = 0; i < g_top.size(); ++i) {
            float y = S(38) + i * S(34);
            DrawText(dc, g_top[i].name, Font(S(12), Weight::Semibold), Local(r, S(16), y, W - S(56), y + S(16)), p.fg, true);
            DrawTextRight(dc, Fmt(L"%.0f %%", g_top[i].cpu * 100), Font(S(11)), Local(r, W - S(60), y, W - S(16), y + S(16)), p.sub);
            D2D1_RECT_F bar = Local(r, S(16), y + S(19), W - S(16), y + S(24));
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(2.5f), S(2.5f)), Brush(dc, p.line));
            bar.right = bar.left + (bar.right - bar.left) * (float)std::clamp(g_top[i].cpu, 0.02, 1.0);
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(2.5f), S(2.5f)), Brush(dc, p.dim ? p.fg : Hex(0xFF9F0A)));
        }
        break;
    }
    case xDisplay: {
        Title(dc, r, T(L"Bildschirm", L"Display"), p.fg);
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
        Center(dc, std::to_wstring(dm.dmPelsWidth) + L" × " + std::to_wstring(dm.dmPelsHeight), S(18), Weight::Semibold, D2D1::RectF(r.left, r.top + S(46), r.right, r.top + S(72)), p.fg);
        Center(dc, std::to_wstring(dm.dmDisplayFrequency) + L" Hz", S(14), Weight::Medium, D2D1::RectF(r.left, r.top + S(76), r.right, r.top + S(96)), p.fg);
        Center(dc, T(L"Skalierung ", L"Scale ") + std::to_wstring(GetDpiForSystem() * 100 / 96) + L" %", S(11), Weight::Regular, D2D1::RectF(r.left, r.top + S(102), r.right, r.top + S(118)), p.sub);
        break;
    }
    case xWinVer: {
        Title(dc, r, L"Windows", p.fg);
        auto reg = [](const wchar_t* name) {
            wchar_t b[128] = {};
            DWORD sz = sizeof(b);
            RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ, nullptr, b, &sz);
            return std::wstring(b);
        };
        DWORD ubr = 0, sz = sizeof(ubr);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &sz);
        std::wstring edition = reg(L"EditionID"), ver = reg(L"DisplayVersion"), build = reg(L"CurrentBuild");
        Center(dc, L"Windows 11", S(17), Weight::Semibold, D2D1::RectF(r.left, r.top + S(44), r.right, r.top + S(68)), p.fg);
        Center(dc, edition + L" " + ver, S(12), Weight::Medium, D2D1::RectF(r.left + S(6), r.top + S(72), r.right - S(6), r.top + S(90)), p.fg);
        Center(dc, L"Build " + build + L"." + std::to_wstring(ubr), S(11), Weight::Regular, D2D1::RectF(r.left, r.top + S(94), r.right, r.top + S(110)), p.sub);
        break;
    }
    case xRecent: Title(dc, r, T(L"Zuletzt geöffnet", L"Recent Files"), p.fg); Rows(dc, r, p, g_recent, T(L"Noch nichts", L"Nothing yet")); break;
    case xDownloads: Title(dc, r, T(L"Downloads", L"Downloads"), p.fg); Rows(dc, r, p, g_downloads, T(L"Keine Dateien", L"No Files")); break;
    case xShots: {
        if (g_shot.empty()) { Title(dc, r, T(L"Bildschirmfotos", L"Screenshots"), p.fg); DrawText(dc, L"Win + Shift + 3", Font(S(12)), Local(r, S(16), S(40), W - S(12), S(58)), p.sub); break; }
        if (ID2D1Bitmap* b = ThumbFor(dc, g_shot, 256)) {
            D2D1_SIZE_F bs = b->GetSize();
            float k = std::max(W / bs.width, H / bs.height);
            float iw = bs.width * k, ih = bs.height * k;
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, S(22), S(22)), &clip);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
            dc->DrawBitmap(b, D2D1::RectF(r.left + (W - iw) / 2, r.top + (H - ih) / 2, r.left + (W + iw) / 2, r.top + (H + ih) / 2), p.dim ? 0.5f : 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            dc->PopLayer();
        }
        DrawText(dc, T(L"Neuestes Bildschirmfoto", L"Latest Screenshot"), Font(S(11), Weight::Semibold), Local(r, S(14), H - S(24), W - S(10), H - S(8)), Rgba(1, 1, 1, 0.95f), true);
        break;
    }
    case xTrash: {
        Title(dc, r, T(L"Papierkorb", L"Trash"), p.fg);
        PlainIcon(dc, L"::{645FF040-5081-101B-9F08-00AA002F954E}", Local(r, W / 2 - S(24), S(32), W / 2 + S(24), S(80)));
        Center(dc, g_trashCount ? std::to_wstring(g_trashCount) + T(L" Objekte · ", L" items · ") + Bytes((double)g_trashSize) : std::wstring(T(L"Leer", L"Empty")), S(12), Weight::Medium,
               Local(r, S(6), S(84), W - S(6), S(102)), p.fg);
        if (g_trashCount) Pill(dc, Local(r, W / 2 - S(44), H - S(36), W / 2 + S(44), H - S(12)), T(L"Leeren …", L"Empty…"), p);
        break;
    }
    case xFolders: {
        Title(dc, r, T(L"Ordner", L"Folders"), p.fg);
        const wchar_t* nm[4][2] = {{L"Schreibtisch", L"Desktop"}, {L"Dokumente", L"Documents"}, {L"Downloads", L"Downloads"}, {L"Bilder", L"Pictures"}};
        const KNOWNFOLDERID ids[4] = {FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Downloads, FOLDERID_Pictures};
        for (int i = 0; i < 4; ++i) {
            float y = S(34) + i * S(28);
            PlainIcon(dc, Known(ids[i]), Local(r, S(14), y, S(36), y + S(22)));
            DrawText(dc, T(nm[i][0], nm[i][1]), Font(S(12.5f), Weight::Medium), Local(r, S(44), y, W - S(10), y + S(22)), p.fg, true);
        }
        break;
    }
    case xStorage: {
        ULARGE_INTEGER fr{}, tot{};
        GetDiskFreeSpaceExW(L"C:\\", nullptr, &tot, &fr);
        float used = tot.QuadPart ? 1.0f - (float)fr.QuadPart / tot.QuadPart : 0;
        Title(dc, r, T(L"Speicherplatz", L"Storage"), p.fg);
        Ring(dc, r.left + W / 2, r.top + S(80), S(34), used, p.dim ? p.fg : Hex(0x0A84FF), p.line, S(7));
        Center(dc, Fmt(L"%.0f %%", used * 100), S(15), Weight::Semibold, D2D1::RectF(r.left, r.top + S(70), r.right, r.top + S(90)), p.fg);
        Center(dc, Bytes((double)fr.QuadPart) + T(L" frei", L" free"), S(11), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(30), r.right, r.bottom - S(12)), p.sub);
        break;
    }
    case xFavs: {
        auto v = Pins();
        for (size_t i = 0; i < v.size(); ++i) DrawIconCell(dc, v[i].icon, Quad(r, (int)i));
        if (v.empty()) DrawText(dc, T(L"Apps im Dock behalten", L"Keep apps in the Dock"), Font(S(12)), Local(r, S(16), S(40), W - S(12), S(58)), p.sub, true);
        break;
    }
    case xRecentApps: {
        std::vector<std::wstring> keys, exes;
        for (auto& w : apps::Windows()) {
            if (std::find(keys.begin(), keys.end(), w.key) != keys.end()) continue;
            keys.push_back(w.key);
            exes.push_back(w.exe);
            if (keys.size() == 4) break;
        }
        for (size_t i = 0; i < exes.size(); ++i) DrawIconCell(dc, exes[i], Quad(r, (int)i));
        break;
    }
    case xShortcuts:
        if (auto tiles = shortcuts::Tiles(4); !tiles.empty()) {   // 3.1: the user's own shortcuts
            for (size_t i = 0; i < tiles.size(); ++i) {
                D2D1_RECT_F c = Quad(r, (int)i);
                D2D1_RECT_F b = D2D1::RectF(c.left + S(4), c.top + S(4), c.right - S(4), c.bottom - S(4));
                dc->FillRoundedRectangle(D2D1::RoundedRect(b, S(14), S(14)), Brush(dc, p.dim ? Rgba(p.fg.r, p.fg.g, p.fg.b, 0.12f) : Hex(tiles[i].color)));
                // the name on up to two lines
                ComPtr<IDWriteTextLayout> lay;
                const std::wstring& nm = tiles[i].name;
                gfx.dw->CreateTextLayout(nm.c_str(), (UINT32)nm.size(), Font(S(11), Weight::Semibold), b.right - b.left - S(8), b.bottom - b.top - S(6), &lay);
                if (lay) {
                    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                    lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    ComPtr<IDWriteInlineObject> dots;
                    gfx.dw->CreateEllipsisTrimmingSign(lay.Get(), &dots);
                    lay->SetTrimming(&trim, dots.Get());
                    dc->DrawTextLayout(D2D1::Point2F(b.left + S(4), b.top + S(3)), lay.Get(), Brush(dc, p.dim ? p.fg : Rgba(1, 1, 1, 1)), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
            break;
        }
        [[fallthrough]];
    case xSwitches: {
        bool sw = x == xSwitches;
        const wchar_t* n1[4][2] = {{L"Sperren", L"Lock"}, {L"Foto", L"Capture"}, {L"Schreibtisch", L"Desktop"}, {L"Suchen", L"Search"}};
        const wchar_t* n2[4][2] = {{L"Dunkel", L"Dark"}, {L"Live-Glas", L"Live Glass"}, {L"Töne", L"Sounds"}, {L"Sparen", L"Saver"}};
        bool on[4] = {g.dark, SettingI(L"glassLive", 1) != 0, SettingI(L"uiSounds", 1) != 0, SettingI(L"powerSave", 1) == 2};
        for (int i = 0; i < 4; ++i) {
            D2D1_RECT_F c = Quad(r, i);
            D2D1_RECT_F b = D2D1::RectF(c.left + S(4), c.top + S(4), c.right - S(4), c.bottom - S(4));
            bool lit = sw && on[i];
            dc->FillRoundedRectangle(D2D1::RoundedRect(b, S(14), S(14)), Brush(dc, lit ? p.accent : Rgba(p.fg.r, p.fg.g, p.fg.b, 0.12f)));
            Center(dc, sw ? T(n2[i][0], n2[i][1]) : T(n1[i][0], n1[i][1]), S(12), Weight::Semibold, b, lit ? Rgba(1, 1, 1, 1) : p.fg);
        }
        break;
    }
    case xAsk: {
        AiDrawLogo(dc, r.left + W / 2, r.top + S(62), S(24), NowSeconds(), 0.4f, 1.0f);
        Center(dc, T(L"Quasar fragen", L"Ask Quasar"), S(15), Weight::Semibold, D2D1::RectF(r.left, r.top + S(98), r.right, r.top + S(120)), p.fg);
        Center(dc, T(L"oder zweimal Strg", L"or Ctrl twice"), S(11), Weight::Regular, D2D1::RectF(r.left, r.top + S(122), r.right, r.top + S(138)), p.sub);
        break;
    }
    case xReminders: {
        MigrateReminders();
        Title(dc, r, T(L"Erinnerungen", L"Reminders"), p.dim ? p.fg : Hex(0x0A84FF));
        auto v = reminders::OpenList(4);
        size_t n = v.size();
        for (size_t i = 0; i < n; ++i) {
            float y = S(34) + i * S(24);
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + S(24), r.top + y + S(9)), S(7), S(7)), Brush(dc, p.dim ? p.sub : Hex(v[i].color)), S(1.5f));
            DrawText(dc, v[i].title, Font(S(12)), Local(r, S(38), y, W - S(10), y + S(18)), p.fg, true);
        }
        float y = S(34) + n * S(24);
        if (n < 4 || g_remEditing) {
            if (g_remEditing) DrawText(dc, g_remEdit.text + L"|", Font(S(12)), Local(r, S(38), y, W - S(10), y + S(18)), p.fg, true);
            else DrawText(dc, T(L"+ Neue Erinnerung", L"+ New Reminder"), Font(S(12)), Local(r, S(16), y, W - S(10), y + S(18)), p.sub, true);
        }
        break;
    }
    case xPomodoro: {
        double left = g_pmRun ? g_pmEnd - NowSeconds() : g_pmLeft;
        double total = g_pmBreak ? 5 * 60 : 25 * 60;
        Title(dc, r, g_pmBreak ? T(L"Pause", L"Break") : T(L"Fokus", L"Focus"), p.dim ? p.fg : (g_pmBreak ? Hex(0x34C759) : Hex(0xFF3B30)));
        Ring(dc, r.left + W / 2, r.top + S(82), S(38), (float)(1.0 - left / total), p.dim ? p.fg : (g_pmBreak ? Hex(0x34C759) : Hex(0xFF3B30)), p.line, S(6));
        Center(dc, Clock(left), S(16), Weight::Semibold, D2D1::RectF(r.left, r.top + S(72), r.right, r.top + S(92)), p.fg);
        Center(dc, g_pmRun ? T(L"Klicken: Pause", L"Click: pause") : T(L"Klicken: Start", L"Click: start"), S(10.5f), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(22), r.right, r.bottom - S(8)), p.sub);
        break;
    }
    case xCounter: {
        Title(dc, r, T(L"Zähler", L"Counter"), p.fg);
        Center(dc, std::to_wstring(Data().geti(L"counter", 0)), S(40), Weight::Regular, D2D1::RectF(r.left, r.top + S(38), r.right, r.top + S(92)), p.fg);
        Pill(dc, Local(r, S(14), H - S(40), W / 2 - S(4), H - S(14)), L"−", p);
        Pill(dc, Local(r, W / 2 + S(4), H - S(40), W - S(14), H - S(14)), L"+", p, true);
        break;
    }
    case xWorld: {
        SYSTEMTIME utc;
        GetSystemTime(&utc);
        auto& zones = Zones();
        std::vector<int> pick = CitiesOf(opt);
        for (size_t i = 0; i < pick.size(); ++i) {
            const Zone& zz = zones[pick[i]];
            float cx = r.left + S(14) + (W - S(28)) * (i + 0.5f) / pick.size();
            SYSTEMTIME lt = utc;
            if (zz.ok) SystemTimeToTzSpecificLocalTimeEx(&zz.tz, &utc, &lt);
            bool day = lt.wHour >= 7 && lt.wHour < 19;
            float rad = std::min(S(26), (W - S(28)) / pick.size() / 2 - S(4));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, r.top + S(52)), rad, rad), Brush(dc, day ? Rgba(1, 1, 1, p.dim ? 0.15f : 0.9f) : Rgba(0.1f, 0.1f, 0.12f, 0.9f)));
            double mins = lt.wMinute, hrs = (lt.wHour % 12) + mins / 60;
            D2D1_COLOR_F hc = day && !p.dim ? Rgba(0, 0, 0, 0.85f) : Rgba(1, 1, 1, 0.9f);
            float a1 = (float)(hrs / 12 * 2 * 3.14159265), a2 = (float)(mins / 60 * 2 * 3.14159265);
            D2D1_POINT_2F c0 = D2D1::Point2F(cx, r.top + S(52));
            dc->DrawLine(c0, D2D1::Point2F(cx + sinf(a1) * rad * 0.5f, c0.y - cosf(a1) * rad * 0.5f), Brush(dc, hc), S(2.5f));
            dc->DrawLine(c0, D2D1::Point2F(cx + sinf(a2) * rad * 0.8f, c0.y - cosf(a2) * rad * 0.8f), Brush(dc, hc), S(1.8f));
            Center(dc, T(zz.de, zz.en), S(11.5f), Weight::Semibold, D2D1::RectF(cx - S(40), r.top + S(88), cx + S(40), r.top + S(104)), p.fg);
            Center(dc, Two(lt.wHour) + L":" + Two(lt.wMinute), S(11), Weight::Regular, D2D1::RectF(cx - S(40), r.top + S(106), cx + S(40), r.top + S(122)), p.sub);
        }
        break;
    }
    case xDigital: {
        Center(dc, Two(st.wHour) + L":" + Two(st.wMinute), S(44), Weight::Semibold, D2D1::RectF(r.left, r.top + S(34), r.right, r.top + S(94)), p.fg);
        wchar_t d[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"dddd, d. MMMM", d, 64, nullptr);
        Center(dc, d, S(12), Weight::Medium, D2D1::RectF(r.left + S(6), r.top + S(98), r.right - S(6), r.top + S(116)), p.sub);
        break;
    }
    case xStopwatch: {
        double t = clock::StopwatchElapsed();
        bool g_swRun = clock::StopwatchRunning();
        Title(dc, r, T(L"Stoppuhr", L"Stopwatch"), p.dim ? p.fg : Hex(0xFF9F0A));
        Center(dc, Clock(t, true), S(28), Weight::Semibold, D2D1::RectF(r.left, r.top + S(46), r.right, r.top + S(86)), p.fg);
        Pill(dc, Local(r, S(14), H - S(40), W / 2 - S(4), H - S(14)), T(L"Zurück", L"Reset"), p);
        Pill(dc, Local(r, W / 2 + S(4), H - S(40), W - S(14), H - S(14)), g_swRun ? T(L"Stopp", L"Stop") : T(L"Start", L"Start"), p, true);
        break;
    }
    case xTimer: {
        bool active = clock::TimerActive(), g_tmRun = clock::TimerRunning();
        double left = active ? clock::TimerLeft() : g_tmLeft;
        Title(dc, r, T(L"Timer", L"Timer"), p.dim ? p.fg : Hex(0xFF9F0A));
        Center(dc, Clock(left), S(30), Weight::Semibold, D2D1::RectF(r.left, r.top + S(44), r.right, r.top + S(86)), p.fg);
        if (!active) {
            Pill(dc, Local(r, S(14), S(88), W / 2 - S(4), S(108)), T(L"−1 Min", L"−1 min"), p);
            Pill(dc, Local(r, W / 2 + S(4), S(88), W - S(14), S(108)), T(L"+1 Min", L"+1 min"), p);
        }
        Pill(dc, Local(r, S(14), H - S(36), W - S(14), H - S(12)), g_tmRun ? T(L"Pause", L"Pause") : active ? T(L"Fortsetzen", L"Resume") : T(L"Start", L"Start"), p, true);
        break;
    }
    case xCountdown: {
        int which = Data().geti(L"countdown", 0);
        int64_t t = TodayNumber(), target;
        std::wstring name;
        if (which == 1) { target = DayNumber(st.wYear, 12, 24); if (target < t) target = DayNumber(st.wYear + 1, 12, 24); name = T(L"Heiligabend", L"Christmas Eve"); }
        else if (which == 2) { target = DayNumber(st.wYear, 6, 21); if (target < t) target = DayNumber(st.wYear + 1, 6, 21); name = T(L"Sommeranfang", L"Summer"); }
        else { target = DayNumber(st.wYear + 1, 1, 1); name = T(L"Neujahr", L"New Year"); }
        Title(dc, r, name, p.accent);
        Center(dc, std::to_wstring(target - t), S(44), Weight::Regular, D2D1::RectF(r.left, r.top + S(36), r.right, r.top + S(94)), p.fg);
        Center(dc, target - t == 1 ? T(L"Tag", L"day") : T(L"Tage", L"days"), S(13), Weight::Medium, D2D1::RectF(r.left, r.top + S(96), r.right, r.top + S(114)), p.sub);
        Center(dc, T(L"Klicken zum Wechseln", L"Click to switch"), S(10), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(22), r.right, r.bottom - S(8)), p.sub);
        break;
    }
    case xWeekNo: {
        Title(dc, r, T(L"Kalenderwoche", L"Week"), p.accent);
        Center(dc, std::to_wstring(IsoWeek(st)), S(52), Weight::Regular, D2D1::RectF(r.left, r.top + S(34), r.right, r.top + S(100)), p.fg);
        int64_t dn = TodayNumber(), mon = dn - (dn % 7);
        Center(dc, DateOf(mon, L"d. MMM") + L" – " + DateOf(mon + 6, L"d. MMM"), S(11.5f), Weight::Medium, D2D1::RectF(r.left, r.top + S(104), r.right, r.top + S(122)), p.sub);
        break;
    }
    case xYear:
    case xDay: {
        float f;
        std::wstring big, title;
        if (x == xYear) {
            bool leap = (st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0;
            f = (DayOfYear(st) - 1 + (st.wHour / 24.0f)) / (leap ? 366.0f : 365.0f);
            title = std::to_wstring(st.wYear);
            big = T(L"noch ", L"") + std::to_wstring((leap ? 366 : 365) - DayOfYear(st)) + T(L" Tage", L" days left");
        } else {
            f = (st.wHour * 3600 + st.wMinute * 60 + st.wSecond) / 86400.0f;
            title = T(L"Heute", L"Today");
            big = T(L"noch ", L"") + std::to_wstring(23 - st.wHour) + L" h " + std::to_wstring(59 - st.wMinute) + T(L" min", L" min left");
        }
        Title(dc, r, title, p.fg);
        Ring(dc, r.left + W / 2, r.top + S(78), S(34), f, p.accent, p.line, S(7));
        Center(dc, Fmt(L"%.0f %%", f * 100), S(16), Weight::Semibold, D2D1::RectF(r.left, r.top + S(68), r.right, r.top + S(90)), p.fg);
        Center(dc, big, S(11), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(30), r.right, r.bottom - S(12)), p.sub);
        break;
    }
    case xMoon: {
        double ph = MoonPhase();
        Title(dc, r, T(L"Mond", L"Moon"), p.fg);
        Moon(dc, r.left + W / 2, r.top + S(76), S(32), ph, p);
        Center(dc, MoonName(ph), S(12), Weight::Semibold, D2D1::RectF(r.left + S(6), r.bottom - S(34), r.right - S(6), r.bottom - S(16)), p.fg);
        break;
    }
    case xBigDay: {
        wchar_t wd[64] = {}, mo[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"dddd", wd, 64, nullptr);
        GetDateFormatEx(LocaleName(), 0, &st, L"MMMM", mo, 64, nullptr);
        std::wstring day = wd;
        for (auto& c : day) c = (wchar_t)towupper(c);
        Center(dc, day, S(12), Weight::Bold, D2D1::RectF(r.left, r.top + S(16), r.right, r.top + S(32)), p.accent);
        Center(dc, std::to_wstring(st.wDay), S(60), Weight::Regular, D2D1::RectF(r.left, r.top + S(30), r.right, r.top + S(110)), p.fg);
        Center(dc, mo, S(13), Weight::Medium, D2D1::RectF(r.left, r.top + S(112), r.right, r.top + S(130)), p.sub);
        break;
    }
    case xWeek: {
        int64_t dn = TodayNumber(), mon = dn - (dn % 7);
        wchar_t mo[64] = {};
        GetDateFormatEx(LocaleName(), 0, &st, L"MMMM yyyy", mo, 64, nullptr);
        Title(dc, r, mo, p.accent);
        for (int i = 0; i < 7; ++i) {
            float cx = r.left + S(16) + (W - S(32)) * (i + 0.5f) / 7;
            bool today = mon + i == dn;
            Center(dc, DateOf(mon + i, L"ddd"), S(11), Weight::Semibold, D2D1::RectF(cx - S(22), r.top + S(48), cx + S(22), r.top + S(64)), p.sub);
            if (today) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, r.top + S(88)), S(17), S(17)), Brush(dc, p.accent));
            Center(dc, DateOf(mon + i, L"d"), S(16), today ? Weight::Bold : Weight::Medium, D2D1::RectF(cx - S(22), r.top + S(76), cx + S(22), r.top + S(100)), today ? Rgba(1, 1, 1, 1) : p.fg);
        }
        break;
    }
    case xHolidays: {
        Title(dc, r, T(L"Feiertage (CH)", L"Holidays (CH)"), p.accent);
        auto v = Holidays();
        int64_t t = TodayNumber();
        for (size_t i = 0; i < v.size() && i < 3; ++i) {
            float y = S(36) + i * S(36);
            DrawText(dc, v[i].name, Font(S(12), Weight::Semibold), Local(r, S(16), y, W - S(10), y + S(16)), p.fg, true);
            int64_t d = v[i].day - t;
            std::wstring when = d == 0 ? T(L"heute", L"today") : d == 1 ? T(L"morgen", L"tomorrow") : T(L"in ", L"in ") + std::to_wstring(d) + T(L" Tagen", L" days");
            DrawText(dc, DateOf(v[i].day, L"d. MMM") + L" · " + when, Font(S(11)), Local(r, S(16), y + S(16), W - S(10), y + S(31)), p.sub, true);
        }
        break;
    }
    case xHabits: {
        Title(dc, r, T(L"Gewohnheiten", L"Habits"), p.fg);
        int64_t t = TodayNumber();
        for (int h = 0; h < 3; ++h) {
            float y = S(40) + h * S(34);
            DrawText(dc, T(kHabits[h][0], kHabits[h][1]), Font(S(11.5f), Weight::Semibold), Local(r, S(16), y, S(80), y + S(16)), p.fg, true);
            for (int d = 0; d < 5; ++d) {
                int64_t day = t - 4 + d;
                bool done = Data().geti(L"habit." + std::to_wstring(h) + L"." + std::to_wstring(day), 0) != 0;
                float cx = r.left + S(88) + d * S(14);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, r.top + y + S(8)), S(5), S(5)), Brush(dc, done ? (p.dim ? p.fg : Hex(0x34C759)) : p.line));
                if (d == 4) dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, r.top + y + S(8)), S(7), S(7)), Brush(dc, p.sub), S(1));
            }
        }
        DrawText(dc, T(L"Klick auf heute (rechts)", L"Click today (right)"), Font(S(10)), Local(r, S(16), H - S(20), W - S(10), H - S(6)), p.sub, true);
        break;
    }
    case xWater: {
        int n = Data().get(L"water.day", L"") == Today() ? Data().geti(L"water", 0) : 0;
        Title(dc, r, T(L"Wasser", L"Water"), p.dim ? p.fg : Hex(0x5AC8FA));
        for (int i = 0; i < 8; ++i) {
            float cx = r.left + S(22) + (i % 4) * ((W - S(44)) / 3), cy = r.top + S(58) + (i / 4) * S(36);
            D2D1_RECT_F gl = D2D1::RectF(cx - S(8), cy - S(12), cx + S(8), cy + S(12));
            dc->DrawRoundedRectangle(D2D1::RoundedRect(gl, S(3), S(3)), Brush(dc, p.sub), S(1.5f));
            if (i < n) dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(gl.left + S(2), gl.top + S(6), gl.right - S(2), gl.bottom - S(2)), S(2), S(2)), Brush(dc, p.dim ? p.fg : Hex(0x5AC8FA)));
        }
        Center(dc, std::to_wstring(n) + L" / 8", S(12), Weight::Semibold, D2D1::RectF(r.left, r.bottom - S(26), r.right, r.bottom - S(10)), p.fg);
        break;
    }
    case xQuote: {
        auto& q = Quotes();
        int idx = (int)(TodayNumber() % (int64_t)q.size());
        Title(dc, r, T(L"Zitat des Tages", L"Quote of the Day"), p.accent);
        AiDrawWrapped(dc, T(q[idx].first, q[idx].second), AiWrapFont(S(13.5f)), D2D1::RectF(r.left + S(16), r.top + S(36), r.right - S(16), r.bottom - S(10)), p.fg);
        break;
    }
    case xVolume: {
        Title(dc, r, T(L"Lautstärke", L"Volume"), p.fg);
        Center(dc, g_muted ? std::wstring(T(L"Stumm", L"Muted")) : Fmt(L"%.0f %%", g_volume * 100), S(26), Weight::Semibold, D2D1::RectF(r.left, r.top + S(44), r.right, r.top + S(80)), p.fg);
        D2D1_RECT_F bar = Local(r, S(16), S(98), W - S(16), S(110));
        dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(6), S(6)), Brush(dc, p.line));
        D2D1_RECT_F f = bar;
        f.right = bar.left + (bar.right - bar.left) * (g_muted ? 0 : g_volume);
        dc->FillRoundedRectangle(D2D1::RoundedRect(f, S(6), S(6)), Brush(dc, p.dim ? p.fg : p.accent));
        Center(dc, T(L"Klick auf die Leiste stellt ein", L"Click the bar to set"), S(10), Weight::Regular, D2D1::RectF(r.left, r.bottom - S(24), r.right, r.bottom - S(8)), p.sub);
        break;
    }
    case xPhotos: {
        if (g_photos.empty()) { Title(dc, r, T(L"Fotos", L"Photos"), p.fg); DrawText(dc, T(L"Keine Bilder in „Bilder“", L"No pictures in Pictures"), Font(S(12)), Local(r, S(16), S(40), W - S(10), S(58)), p.sub, true); break; }
        const std::wstring& ph = g_photos[g_photoIdx % g_photos.size()];
        if (ID2D1Bitmap* b = ThumbFor(dc, ph, 256)) {
            D2D1_SIZE_F bs = b->GetSize();
            float k = std::max(W / bs.width, H / bs.height);
            float iw = bs.width * k, ih = bs.height * k;
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, S(22), S(22)), &clip);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
            dc->DrawBitmap(b, D2D1::RectF(r.left + (W - iw) / 2, r.top + (H - ih) / 2, r.left + (W + iw) / 2, r.top + (H + ih) / 2), p.dim ? 0.5f : 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            dc->PopLayer();
        }
        break;
    }
    case xMusicBig: {
        media::Info mi = media::Get();
        Title(dc, r, T(L"Musik", L"Music"), p.dim ? p.fg : Hex(0xFA2D48));
        DrawText(dc, mi.has ? mi.title : std::wstring(T(L"Nicht gestartet", L"Not Playing")), Font(S(17), Weight::Semibold), Local(r, S(16), S(36), W - S(16), S(60)), p.fg, true);
        DrawText(dc, mi.artist, Font(S(13)), Local(r, S(16), S(60), W - S(16), S(80)), p.sub, true);
        const wchar_t* glyphs[3] = {L"\u23EE", mi.playing ? L"\u23F8" : L"\u25B6", L"\u23ED"};
        for (int i = 0; i < 3; ++i) {
            float cx = r.left + W / 2 + (i - 1) * S(60);
            Center(dc, glyphs[i], S(22), Weight::Regular, D2D1::RectF(cx - S(24), r.bottom - S(56), cx + S(24), r.bottom - S(20)), p.fg);
        }
        break;
    }
    case xAudioOut: {
        Title(dc, r, T(L"Audioausgabe", L"Sound Output"), p.fg);
        Center(dc, L"\U0001F50A", S(30), Weight::Regular, D2D1::RectF(r.left, r.top + S(38), r.right, r.top + S(80)), p.fg);
        AiDrawWrapped(dc, g_outName.empty() ? std::wstring(L"–") : g_outName, AiWrapFont(S(12), false, Weight::Semibold), D2D1::RectF(r.left + S(16), r.top + S(88), r.right - S(12), r.bottom - S(8)), p.fg);
        break;
    }
    case xEvents: {
        Title(dc, r, T(L"Nächste Termine", L"Up Next"), p.dim ? p.fg : Hex(0xFF3B30));
        auto v = calendar::Upcoming(W > S(200) ? 3 : 3, 14);
        if (v.empty()) { Center(dc, T(L"Keine Termine in den nächsten zwei Wochen", L"No events in the next two weeks"), S(11.5f), Weight::Regular, D2D1::RectF(r.left + S(10), r.top + S(60), r.right - S(10), r.top + S(80)), p.sub); break; }
        for (size_t i = 0; i < v.size(); ++i) {
            float y = S(34) + i * S(34);
            dc->FillRoundedRectangle(D2D1::RoundedRect(Local(r, S(16), y + S(2), S(19), y + S(28)), S(1.5f), S(1.5f)), Brush(dc, p.dim ? p.fg : Hex(v[i].color)));
            DrawText(dc, v[i].title, Font(S(12), Weight::Semibold), Local(r, S(26), y, W - S(12), y + S(16)), p.fg, true);
            double now = store::Now();
            std::wstring day;
            if (store::DayKey(v[i].start) == store::DayKey(now)) day = T(L"Heute", L"Today");
            else if (store::DayKey(v[i].start) == store::DayKey(now + 86400)) day = T(L"Morgen", L"Tomorrow");
            else if (v[i].start - now < 6 * 86400) {
                SYSTEMTIME st2 = store::ToLocal(v[i].start);
                wchar_t wd[32] = L"";
                GetDateFormatEx(LocaleName(), 0, &st2, L"dddd", wd, 32, nullptr);
                day = wd;
            } else day = store::ShortDate(v[i].start);
            std::wstring when = v[i].allDay ? day : day + L", " + store::TimeText(v[i].start);
            if (!v[i].location.empty() && W > S(200)) when += L" \u00B7 " + v[i].location;
            DrawText(dc, when, Font(S(11)), Local(r, S(26), y + S(15), W - S(12), y + S(30)), p.sub, true);
        }
        break;
    }
    case xNotes: {
        Title(dc, r, T(L"Notizen", L"Notes"), p.dim ? p.fg : Hex(0xE5A50A));
        auto v = notes::Recent(3);
        if (v.empty()) { Center(dc, T(L"Noch keine Notizen", L"No notes yet"), S(11.5f), Weight::Regular, D2D1::RectF(r.left, r.top + S(60), r.right, r.top + S(80)), p.sub); break; }
        for (size_t i = 0; i < v.size(); ++i) {
            float y = S(34) + i * S(36);
            DrawText(dc, v[i].title, Font(S(12), Weight::Semibold), Local(r, S(16), y, W - S(12), y + S(16)), p.fg, true);
            DrawText(dc, store::ShortDate(v[i].modified) + L"  " + v[i].snippet, Font(S(11)), Local(r, S(16), y + S(16), W - S(12), y + S(31)), p.sub, true);
        }
        break;
    }
    case xScreenTime: {
        Title(dc, r, T(L"Bildschirmzeit", L"Screen Time"), p.dim ? p.fg : Hex(0x5E5CE6));
        double tot = screentime::Today();
        int mins = (int)(tot / 60);
        wchar_t hm[24];
        swprintf_s(hm, L"%d:%02d", mins / 60, mins % 60);
        std::wstring big = mins >= 60 ? std::wstring(hm) + T(L" Std.", L" h") : std::to_wstring(mins) + T(L" Min.", L" min");
        DrawText(dc, big, Font(S(24), Weight::Bold), Local(r, S(16), S(32), W - S(12), S(62)), p.fg, true);
        DrawText(dc, T(L"Heute", L"Today"), Font(S(11)), Local(r, S(16), S(62), W - S(12), S(76)), p.sub, true);
        auto top = screentime::TopToday(3);
        double mx = top.empty() ? 1 : std::max(1.0, top[0].secs);
        for (size_t i = 0; i < top.size(); ++i) {
            float y = S(84) + i * S(22);
            DrawText(dc, top[i].name, Font(S(11)), Local(r, S(16), y, W * 0.5f, y + S(14)), p.fg, true);
            D2D1_RECT_F bar = Local(r, W * 0.52f, y + S(4), W * 0.52f + (W * 0.44f - S(12)) * (float)(top[i].secs / mx), y + S(10));
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, p.dim ? p.fg : Hex(0x5E5CE6)));
        }
        break;
    }
    case xAlarms: {
        Title(dc, r, T(L"Wecker", L"Alarms"), p.dim ? p.fg : Hex(0xFF9F0A));
        int h = 0, m = 0;
        std::wstring label;
        double in = 0;
        if (!clock::NextAlarm(h, m, label, in)) {
            Center(dc, T(L"Kein Wecker an", L"No alarm on"), S(12), Weight::Regular, D2D1::RectF(r.left + S(8), r.top + S(58), r.right - S(8), r.top + S(76)), p.sub);
            Center(dc, T(L"Klick öffnet die Uhr", L"Click to open Clock"), S(10.5f), Weight::Regular, D2D1::RectF(r.left + S(8), r.top + S(80), r.right - S(8), r.top + S(96)), p.sub);
            break;
        }
        wchar_t hm[8];
        swprintf_s(hm, L"%02d:%02d", h, m);
        DrawText(dc, hm, Font(S(32), Weight::Semibold), Local(r, S(16), S(34), W - S(10), S(74)), p.fg, true);
        DrawText(dc, label.empty() ? std::wstring(T(L"Wecker", L"Alarm")) : label, Font(S(12), Weight::Medium), Local(r, S(16), S(78), W - S(10), S(94)), p.fg, true);
        int mins = (int)std::ceil(in / 60);
        std::wstring when = mins < 60 ? TF(L"in %s Min.", L"in %s min", std::to_wstring(mins))
                                      : TF(L"in %s Std.", L"in %s h", std::to_wstring(mins / 60) + (mins % 60 ? L":" + std::wstring(mins % 60 < 10 ? L"0" : L"") + std::to_wstring(mins % 60) : L""));
        DrawText(dc, when, Font(S(11)), Local(r, S(16), S(96), W - S(10), S(112)), p.sub, true);
        int more = clock::AlarmsOn() - 1;
        if (more > 0) DrawText(dc, TF(L"und %s weitere", L"and %s more", std::to_wstring(more)), Font(S(10.5f)), Local(r, S(16), H - S(24), W - S(10), H - S(10)), p.sub, true);
        break;
    }
    case xHardware: {
        hw::Poll();
        hw::Stats h = hw::Get();
        auto tempColor = [&](float t) { return p.dim ? p.fg : t < 60 ? Hex(0x34C759) : t < 80 ? Hex(0xFF9F0A) : Hex(0xFF3B30); };
        auto tempText = [](float t) { return t > 0 ? std::to_wstring((int)std::lround(t)) + L" °C" : std::wstring(L"– °C"); };
        auto gb = [](double b) { return Fmt(L"%.1f", b / 1073741824.0); };
        float ram = h.ramTotal > 0 ? (float)(h.ramUsed / h.ramTotal) : 0;
        if (W < S(200)) {
            // small: three rows with bars
            Title(dc, r, L"Hardware", p.fg);
            struct Row { const wchar_t* name; float frac; std::wstring right; D2D1_COLOR_F c; };
            Row rows[3] = {{L"CPU", h.cpu / 100, (h.cpu >= 0 ? Fmt(L"%.0f %%", h.cpu) : std::wstring(L"–")) + L" · " + tempText(h.cpuTemp), p.dim ? p.fg : Hex(0x0A84FF)},
                           {L"GPU", h.gpu / 100, (h.gpu >= 0 ? Fmt(L"%.0f %%", h.gpu) : std::wstring(L"–")) + L" · " + tempText(h.gpuTemp), p.dim ? p.fg : Hex(0x30D158)},
                           {L"RAM", ram, gb(h.ramUsed) + L" / " + gb(h.ramTotal) + L" GB", p.dim ? p.fg : Hex(0xFF9F0A)}};
            for (int i = 0; i < 3; ++i) {
                float y = S(36) + i * S(38);
                DrawText(dc, rows[i].name, Font(S(11.5f), Weight::Semibold), Local(r, S(16), y, S(60), y + S(16)), p.fg);
                DrawTextRight(dc, rows[i].right, Font(S(10.5f)), Local(r, S(46), y, W - S(14), y + S(16)), p.sub);
                D2D1_RECT_F bar = Local(r, S(16), y + S(20), W - S(14), y + S(26));
                dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, p.line));
                bar.right = bar.left + (bar.right - bar.left) * std::clamp(rows[i].frac, 0.0f, 1.0f);
                dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(3), S(3)), Brush(dc, rows[i].c));
            }
            break;
        }
        Title(dc, r, L"Hardware", p.fg);
        if (!h.gpuName.empty()) DrawTextRight(dc, h.gpuName, Font(S(10.5f)), Local(r, W * 0.4f, S(13), W - S(16), S(28)), p.sub);
        struct Col { const wchar_t* name; float frac; std::wstring big, line1, line2; D2D1_COLOR_F c, c1; };
        Col cols[3] = {
            {L"CPU", h.cpu / 100, h.cpu >= 0 ? Fmt(L"%.0f%%", h.cpu) : L"–", tempText(h.cpuTemp), h.cpuTemp > 0 ? h.cpuTempSource : std::wstring(T(L"Temp. mit HWiNFO", L"Temp. via HWiNFO")),
             p.dim ? p.fg : Hex(0x0A84FF), h.cpuTemp > 0 ? tempColor(h.cpuTemp) : p.sub},
            {L"GPU", h.gpu / 100, h.gpu >= 0 ? Fmt(L"%.0f%%", h.gpu) : L"–", tempText(h.gpuTemp), h.vramUsed >= 0 ? L"VRAM " + gb(h.vramUsed) + (h.vramTotal > 0 ? L" / " + gb(h.vramTotal) : L"") + L" GB" : L"",
             p.dim ? p.fg : Hex(0x30D158), h.gpuTemp > 0 ? tempColor(h.gpuTemp) : p.sub},
            {L"RAM", ram, Fmt(L"%.0f%%", ram * 100), gb(h.ramUsed) + L" / " + gb(h.ramTotal) + L" GB", L"", p.dim ? p.fg : Hex(0xFF9F0A), p.fg}};
        for (int i = 0; i < 3; ++i) {
            float cx = r.left + S(14) + (W - S(28)) * (i + 0.5f) / 3, cy = r.top + S(66);
            Ring(dc, cx, cy, S(25), std::clamp(cols[i].frac, 0.01f, 1.0f), cols[i].c, p.line, S(5.5f));
            Center(dc, cols[i].big, S(12.5f), Weight::Semibold, D2D1::RectF(cx - S(25), cy - S(9), cx + S(25), cy + S(9)), p.fg);
            Center(dc, cols[i].name, S(11.5f), Weight::Bold, D2D1::RectF(cx - S(52), r.top + S(96), cx + S(52), r.top + S(112)), p.fg);
            Center(dc, cols[i].line1, S(11), Weight::Semibold, D2D1::RectF(cx - S(56), r.top + S(112), cx + S(56), r.top + S(127)), cols[i].c1);
            if (!cols[i].line2.empty()) Center(dc, cols[i].line2, S(9.5f), Weight::Regular, D2D1::RectF(cx - S(56), r.top + S(127), cx + S(56), r.top + S(141)), p.sub);
        }
        break;
    }
    case xMic: {
        Title(dc, r, T(L"Mikrofon", L"Microphone"), p.fg);
        float cx = r.left + W / 2, cy = r.top + S(74);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), S(30), S(30)), Brush(dc, g_micMuted ? Hex(0xFF3B30) : (p.dim ? Rgba(1, 1, 1, 0.2f) : p.accent)));
        D2D1_RECT_F cap = D2D1::RectF(cx - S(7), cy - S(16), cx + S(7), cy + S(4));
        dc->FillRoundedRectangle(D2D1::RoundedRect(cap, S(7), S(7)), Brush(dc, Rgba(1, 1, 1, 1)));
        dc->DrawLine(D2D1::Point2F(cx, cy + S(9)), D2D1::Point2F(cx, cy + S(15)), Brush(dc, Rgba(1, 1, 1, 1)), S(2));
        if (g_micMuted) dc->DrawLine(D2D1::Point2F(cx - S(14), cy - S(14)), D2D1::Point2F(cx + S(14), cy + S(14)), Brush(dc, Rgba(1, 1, 1, 1)), S(2.5f));
        Center(dc, g_micMuted ? T(L"Stumm", L"Muted") : T(L"An", L"On"), S(13), Weight::Semibold, D2D1::RectF(r.left, r.bottom - S(32), r.right, r.bottom - S(14)), p.fg);
        break;
    }
    default: break;
    }
}

// ---- clicks ----
bool ClickExtra(int type, float lx, float ly, const D2D1_RECT_F& r) {
    int x = type - kFirstExtra;
    float W = r.right - r.left, H = r.bottom - r.top;
    D2D1_RECT_F l = D2D1::RectF(0, 0, W, H);
    auto refresh = [] { Refresh(); };
    switch (x) {
    case xHourly: case xDaily: case xUv: case xAir: case xSun: case xWind:
        if (SettingS(L"weatherCity", L"").empty() || !CityEditing()) StartCityEdit();
        break;
    case xDrives: case xStorage: apps::OpenInFiles(L""); break;
    case xNet: case xWifi: case xIp: apps::Open(L"ms-settings:network"); break;
    case xTop: case xUptime: ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL); break;
    case xDisplay: apps::Open(L"ms-settings:display"); break;
    case xWinVer: apps::Open(L"ms-settings:about"); break;
    case xCpu: case xRam: ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL); break;
    case xRecent: case xDownloads: {
        auto& rows = x == xRecent ? g_recent : g_downloads;
        int i = (int)((ly - S(34)) / S(28));
        if (ly >= S(34) && i >= 0 && i < (int)rows.size()) apps::Open(rows[i].path);
        break;
    }
    case xShots: if (!g_shot.empty()) apps::Open(g_shot); break;
    case xTrash:
        if (g_trashCount && Hit(D2D1::RectF(W / 2 - S(44), H - S(36), W / 2 + S(44), H - S(12)), lx, ly)) {
            SHEmptyRecycleBinW(nullptr, nullptr, 0);   // Windows asks before anything is deleted
            SampleFiles();
        } else {
            ShellExecuteW(nullptr, L"open", L"shell:RecycleBinFolder", nullptr, nullptr, SW_SHOWNORMAL);
        }
        break;
    case xFolders: {
        int i = (int)((ly - S(34)) / S(28));
        const KNOWNFOLDERID ids[4] = {FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Downloads, FOLDERID_Pictures};
        if (ly >= S(34) && i >= 0 && i < 4) {
            std::wstring pth = Known(ids[i]);
            if (apps::FilesEnabled()) apps::OpenInFiles(pth); else apps::Open(pth);
        }
        break;
    }
    case xFavs: {
        auto v = Pins();
        for (int i = 0; i < (int)v.size(); ++i) {
            if (!Hit(Quad(l, i), lx, ly)) continue;
            if (v[i].key == L"quasar.files") apps::OpenInFiles(L"");
            else if (v[i].key == L"quasaros.settings") OpenSettings(L"");
            else apps::Open(v[i].launch);
        }
        break;
    }
    case xRecentApps: {
        std::vector<std::wstring> keys;
        for (auto& w : apps::Windows()) {
            if (std::find(keys.begin(), keys.end(), w.key) != keys.end()) continue;
            keys.push_back(w.key);
            if (keys.size() == 4) break;
        }
        for (int i = 0; i < (int)keys.size(); ++i) if (Hit(Quad(l, i), lx, ly)) apps::ActivateApp(keys[i]);
        break;
    }
    case xShortcuts:
        if (auto tiles = shortcuts::Tiles(4); !tiles.empty()) {
            for (size_t i = 0; i < tiles.size(); ++i) if (Hit(Quad(l, (int)i), lx, ly)) shortcuts::Run(tiles[i].id);
            break;
        }
        for (int i = 0; i < 4; ++i) {
            if (!Hit(Quad(l, i), lx, ly)) continue;
            if (i == 0) LockWorkStation();
            else if (i == 1) TakeScreenshot(false);
            else if (i == 2) fx::ToggleShowDesktop();
            else ToggleSpotlight();
        }
        break;
    case xSwitches:
        for (int i = 0; i < 4; ++i) {
            if (!Hit(Quad(l, i), lx, ly)) continue;
            if (i == 0) { bool d = !g.dark; SetSystemDarkMode(d); g.dark = d; ClearIconCache(); for (Layer* ly2 : shell.layers) ly2->invalidate(); }
            else if (i == 1) { SetSettingI(L"glassLive", SettingI(L"glassLive", 1) ? 0 : 1); ApplySettingChange(L"glassLive"); }
            else if (i == 2) { SetSettingI(L"uiSounds", SettingI(L"uiSounds", 1) ? 0 : 1); ApplySettingChange(L"uiSounds"); }
            else { SetSettingI(L"powerSave", SettingI(L"powerSave", 1) == 2 ? 1 : 2); ApplySettingChange(L"powerSave"); }
        }
        break;
    case xAsk: AiAssistantToggleFromMenu(); break;
    case xReminders: {
        auto v = reminders::OpenList(4);
        size_t n = v.size();
        int i = (int)((ly - S(34)) / S(24));
        if (ly >= S(34) && i >= 0 && i < (int)n) {
            if (lx < S(36)) reminders::Complete(v[i].id);   // the circle: done
            else qapps::Open(L"reminders", v[i].id);
        } else if (ly < S(34)) qapps::Open(L"reminders");
        else if (ly >= S(34) && i == (int)n && n < 4) {
            g_remEditing = true;
            g_remEdit.text.clear();
        }
        break;
    }
    case xPomodoro:
        if (g_pmRun) { g_pmLeft = g_pmEnd - NowSeconds(); g_pmRun = false; }
        else { g_pmEnd = NowSeconds() + g_pmLeft; g_pmRun = true; }
        break;
    case xCounter: {
        int v = Data().geti(L"counter", 0);
        if (ly > H - S(44)) { v += lx < W / 2 ? -1 : 1; Data().seti(L"counter", v); SaveData(); }
        else if (ly < S(34)) { Data().seti(L"counter", 0); SaveData(); }
        break;
    }
    case xStopwatch:
        if (ly > H - S(44) && lx < W / 2) clock::StopwatchReset();
        else clock::StopwatchToggle();
        break;
    case xTimer:
        if (!clock::TimerActive() && ly >= S(88) && ly < S(108)) { g_tmLeft = std::max(60.0, g_tmLeft + (lx < W / 2 ? -60 : 60)); }
        else if (ly > H - S(40)) {
            if (clock::TimerRunning()) clock::PauseTimer(true);
            else if (clock::TimerActive()) clock::PauseTimer(false);
            else clock::StartTimer(g_tmLeft < 1 ? 300 : g_tmLeft);   // rings in the Clock app's Tick
        }
        break;
    case xCountdown: Data().seti(L"countdown", (Data().geti(L"countdown", 0) + 1) % 3); SaveData(); break;
    case xWeek: case xBigDay: case xHolidays: case xWeekNo: ShellExecuteW(nullptr, L"open", L"outlookcal:", nullptr, nullptr, SW_SHOWNORMAL); break;
    case xHabits: {
        int h = (int)((ly - S(40)) / S(34));
        if (ly >= S(40) && h >= 0 && h < 3 && lx > S(80)) {
            int d = std::clamp((int)std::lround((lx - S(88)) / S(14)), 0, 4);
            int64_t day = TodayNumber() - 4 + d;
            std::wstring k = L"habit." + std::to_wstring(h) + L"." + std::to_wstring(day);
            Data().seti(k, Data().geti(k, 0) ? 0 : 1);
            SaveData();
        }
        break;
    }
    case xWater: {
        int n = Data().get(L"water.day", L"") == Today() ? Data().geti(L"water", 0) : 0;
        n = ly > H - S(30) ? std::max(0, n - 1) : std::min(8, n + 1);
        Data().set(L"water.day", Today());
        Data().seti(L"water", n);
        SaveData();
        break;
    }
    case xVolume:
        if (ly >= S(90) && ly <= S(118)) {
            float f = std::clamp((lx - S(16)) / (W - S(32)), 0.0f, 1.0f);
            if (auto v = Endpoint(eRender)) { v->SetMasterVolumeLevelScalar(f, nullptr); v->SetMute(FALSE, nullptr); }
        } else if (auto v = Endpoint(eRender)) {
            BOOL m = FALSE;
            v->GetMute(&m);
            v->SetMute(!m, nullptr);
        }
        SampleAudio();
        break;
    case xPhotos:
        if (!g_photos.empty()) apps::Open(g_photos[g_photoIdx % g_photos.size()]);
        break;
    case xMusicBig:
        if (ly > H - S(60)) {
            float rel = lx - W / 2;
            media::Command(rel < -S(30) ? 3 : rel > S(30) ? 2 : 1);
        }
        break;
    case xAudioOut: apps::Open(L"ms-settings:sound"); break;
    case xMic:
        if (auto c = Endpoint(eCapture)) { BOOL m = FALSE; c->GetMute(&m); c->SetMute(!m, nullptr); }
        SampleAudio();
        break;
    case xHardware: qapps::Open(L"activity"); break;
    case xEvents: {
        auto v = calendar::Upcoming(3, 14);
        int i = (int)((ly - S(34)) / S(34));
        if (ly >= S(34) && i >= 0 && i < (int)v.size()) qapps::Open(L"calendar", store::DayKey(v[i].start));
        else qapps::Open(L"calendar");
        break;
    }
    case xNotes: {
        auto v = notes::Recent(3);
        int i = (int)((ly - S(34)) / S(36));
        if (ly >= S(34) && i >= 0 && i < (int)v.size()) qapps::Open(L"notes", v[i].id);
        else qapps::Open(L"notes");
        break;
    }
    case xScreenTime: qapps::Open(L"screentime"); break;
    case xAlarms: qapps::Open(L"clock", L"alarm"); break;
    case xQuote: case xMoon: case xYear: case xDay: case xDigital: case xWorld: break;
    default: return false;
    }
    refresh();
    return true;
}

bool KeyExtra(UINT vk) {
    if (!g_remEditing) return false;
    if (vk == VK_ESCAPE) { g_remEditing = false; return true; }
    if (vk == VK_RETURN) {
        g_remEditing = false;
        std::wstring t = g_remEdit.text;
        if (!t.empty()) reminders::Add(t);
        return true;
    }
    g_remEdit.onKey(vk);
    return true;
}
// 3.0: the QuasarOS Account replaced widgets-data.ini
void ReloadData() { g_dataLoaded = false; Refresh(); }

bool CharExtra(wchar_t c) { return g_remEditing && g_remEdit.onChar(c); }

bool LiveExtra(int type) {
    int x = type - kFirstExtra;
    switch (x) {
    case xCpu: case xRam: case xNet: case xTop: case xWorld: case xDigital: case xStopwatch: case xTimer: case xPomodoro: case xDay:
    case xVolume: case xMic: case xMusicBig: case xPhotos: case xRecentApps: case xWifi: case xUptime: case xHardware:
    case xEvents: case xNotes: case xScreenTime: case xAlarms:
        return true;
    default: return g_remEditing;
    }
}

void TickExtra(const std::vector<int>& types) {
    auto has = [&](int x) { return std::find(types.begin(), types.end(), x + kFirstExtra) != types.end(); };
    double now = NowSeconds();
    if (has(xCpu) || has(xRam)) SampleCpu();
    if (has(xNet)) SampleNet();
    if (has(xWifi) && now - g_wifiAt > 10) { g_wifiAt = now; SampleWifi(); }
    if (has(xIp) && now - g_ipAt > 30) { g_ipAt = now; SampleIp(); }
    if (has(xTop) && now - g_topAt > 3) { g_topAt = now; SampleTop(); }
    if ((has(xRecent) || has(xDownloads) || has(xShots) || has(xTrash)) && now - g_filesAt > 10) { g_filesAt = now; SampleFiles(); }
    if (has(xPhotos)) {
        if (g_photos.empty() && now - g_photoAt > 60) { g_photoAt = now; SamplePhotos(); }
        else if (now - g_photoAt > 8 && !g_photos.empty()) { g_photoAt = now; g_photoIdx++; }
    }
    if ((has(xVolume) || has(xMic) || has(xAudioOut)) && now - g_audioAt > 1) { g_audioAt = now; SampleAudio(); }
    if (has(xMusicBig)) media::SetPolling(true);
    // timers that end
    if (g_pmRun && g_pmEnd - now <= 0) {
        g_pmBreak = !g_pmBreak;
        g_pmLeft = g_pmBreak ? 5 * 60 : 25 * 60;
        g_pmRun = false;
        IslandNotify(L"Pomodoro", g_pmBreak ? T(L"Zeit für eine Pause", L"Time for a break") : T(L"Weiter geht's", L"Back to focus"),
                     g_pmBreak ? T(L"5 Minuten Pause.", L"5 minutes break.") : T(L"25 Minuten Fokus.", L"25 minutes of focus."));
        PlayUiSound(UiSound::Pop);
    }
}

} // namespace wk
} // namespace q
