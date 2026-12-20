// QuasarOS - hardware values (see hwmon.h). One background thread samples once a second while a
// widget shows the values and ends a few seconds after the last widget is gone.
#include "hwmon.h"
#include <winternl.h>
#include <d3dkmthk.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wbemidl.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <map>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dxgi.lib")

namespace q::hw {

namespace {

std::mutex g_mx;
Stats g_stats;
std::atomic<double> g_lastPoll{0};
std::atomic<bool> g_running{false};

template <class F>
void ReadArray(PDH_HCOUNTER c, DWORD fmt, F f) {
    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(c, fmt, &size, &count, nullptr) != PDH_MORE_DATA || !size) return;
    std::vector<BYTE> buf(size);
    auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
    if (PdhGetFormattedCounterArrayW(c, fmt, &size, &count, items) != ERROR_SUCCESS) return;
    for (DWORD i = 0; i < count; ++i)
        if (items[i].FmtValue.CStatus == ERROR_SUCCESS) f(items[i].szName, items[i].FmtValue.doubleValue);
}

// Graphics load and memory from the performance counters, like the Task Manager: the load is the
// busiest engine type of the busiest adapter, summed over all processes.
struct GpuCounters {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER eng = nullptr, mem = nullptr;
    void init() {
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &eng) != ERROR_SUCCESS) eng = nullptr;
        if (PdhAddEnglishCounterW(q, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &mem) != ERROR_SUCCESS) mem = nullptr;
        PdhCollectQueryData(q);
    }
    void read(float& load, double& vram) {
        if (!q || PdhCollectQueryData(q) != ERROR_SUCCESS) return;
        if (eng) {
            std::map<std::wstring, double> perType;
            ReadArray(eng, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, [&](const wchar_t* name, double v) {
                std::wstring n = name;
                size_t l = n.find(L"luid_"), t = n.find(L"engtype_");
                std::wstring key = (l != std::wstring::npos ? n.substr(l, 28) : L"") + L"|" + (t != std::wstring::npos ? n.substr(t + 8) : L"");
                perType[key] += v;
            });
            double best = 0;
            for (auto& kv : perType) best = std::max(best, kv.second);
            load = (float)std::min(100.0, best);
        }
        if (mem) {
            double used = -1;
            ReadArray(mem, PDH_FMT_DOUBLE, [&](const wchar_t*, double v) { used = std::max(used, v); });
            if (used >= 0) vram = used;
        }
    }
    void close() { if (q) PdhCloseQuery(q); q = nullptr; }
};

struct Adapter { LUID luid{}; std::wstring name; double vram = 0; };

// The graphics card with the most own memory (the dedicated one in laptops with two).
Adapter MainAdapter() {
    Adapter best;
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return best;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        if ((double)d.DedicatedVideoMemory > best.vram) { best.luid = d.AdapterLuid; best.name = d.Description; best.vram = (double)d.DedicatedVideoMemory; }
    }
    return best;
}

// The temperature the display driver reports (Task Manager shows the same), -1 if none.
float GpuTemperature(const LUID& luid) {
    D3DKMT_OPENADAPTERFROMLUID o{};
    o.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&o) != 0) return -1;
    D3DKMT_ADAPTER_PERFDATA pd{};
    pd.PhysicalAdapterIndex = 0;
    D3DKMT_QUERYADAPTERINFO qi{};
    qi.hAdapter = o.hAdapter;
    qi.Type = KMTQAITYPE_ADAPTERPERFDATA;
    qi.pPrivateDriverData = &pd;
    qi.PrivateDriverDataSize = sizeof(pd);
    NTSTATUS st = D3DKMTQueryAdapterInfo(&qi);
    D3DKMT_CLOSEADAPTER c{};
    c.hAdapter = o.hAdapter;
    D3DKMTCloseAdapter(&c);
    if (st != 0 || pd.Temperature == 0) return -1;
    return pd.Temperature / 10.0f;
}

// HWiNFO's shared memory ("Shared Memory Support" in its settings).
#pragma pack(push, 1)
struct HwHeader { DWORD sig, ver, rev; __int64 pollTime; DWORD offSensor, sizeSensor, numSensor, offReading, sizeReading, numReading; };
struct HwReading { DWORD type, sensorIndex, id; char labelOrig[128], labelUser[128], unit[16]; double value, vmin, vmax, vavg; };
#pragma pack(pop)

float HwinfoCpuTemp() {
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\HWiNFO_SENS_SM2");
    if (!m) return -1;
    float best = -1;
    int bestRank = 99;
    if (auto* base = (const BYTE*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0)) {
        MEMORY_BASIC_INFORMATION mi{};
        VirtualQuery(base, &mi, sizeof(mi));
        auto* h = (const HwHeader*)base;
        if (mi.RegionSize >= sizeof(HwHeader) && h->sig != 0x44414544 /* 'DEAD': HWiNFO stopped */ && h->sizeReading >= sizeof(HwReading)) {
            for (DWORD i = 0; i < h->numReading && i < 4096; ++i) {
                size_t off = (size_t)h->offReading + (size_t)i * h->sizeReading;
                if (off + sizeof(HwReading) > mi.RegionSize) break;
                auto* r = (const HwReading*)(base + off);
                if (r->type != 1) continue;   // temperatures
                std::string l(r->labelOrig, strnlen(r->labelOrig, sizeof(r->labelOrig)));
                int rank = l.rfind("CPU Package", 0) == 0 ? 0 : l.find("Tctl") != std::string::npos ? 1 : l.rfind("CPU Die", 0) == 0 ? 2 : l.rfind("CPU", 0) == 0 ? 3 : 99;
                if (rank < bestRank && r->value > 0 && r->value < 150) { bestRank = rank; best = (float)r->value; }
            }
        }
        UnmapViewOfFile(base);
    }
    CloseHandle(m);
    return best;
}

// LibreHardwareMonitor / OpenHardwareMonitor publish their sensors in WMI while they run.
struct WmiTemps {
    ComPtr<IWbemServices> svc;
    std::wstring source;
    double retryAt = 0;
    bool connect() {
        ComPtr<IWbemLocator> loc;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&loc)))) return false;
        const wchar_t* spaces[2][2] = {{L"ROOT\\LibreHardwareMonitor", L"LibreHardwareMonitor"}, {L"ROOT\\OpenHardwareMonitor", L"OpenHardwareMonitor"}};
        for (auto& sp : spaces) {
            BSTR ns = SysAllocString(sp[0]);
            HRESULT hr = loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
            SysFreeString(ns);
            if (SUCCEEDED(hr) && svc) {
                CoSetProxyBlanket(svc.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
                source = sp[1];
                return true;
            }
            svc.Reset();
        }
        return false;
    }
    float read() {
        if (!svc) {
            if (NowSeconds() < retryAt) return -1;
            retryAt = NowSeconds() + 30;
            if (!connect()) return -1;
        }
        BSTR lang = SysAllocString(L"WQL"), query = SysAllocString(L"SELECT Name, Value, Parent FROM Sensor WHERE SensorType='Temperature'");
        ComPtr<IEnumWbemClassObject> en;
        HRESULT hr = svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
        SysFreeString(lang);
        SysFreeString(query);
        if (FAILED(hr) || !en) { svc.Reset(); return -1; }
        float best = -1;
        int bestRank = 99;
        IWbemClassObject* o = nullptr;
        ULONG n = 0;
        while (en->Next(2000, 1, &o, &n) == S_OK && n) {
            VARIANT vn, vv, vp;
            VariantInit(&vn); VariantInit(&vv); VariantInit(&vp);
            o->Get(L"Name", 0, &vn, nullptr, nullptr);
            o->Get(L"Value", 0, &vv, nullptr, nullptr);
            o->Get(L"Parent", 0, &vp, nullptr, nullptr);
            std::wstring name = vn.vt == VT_BSTR && vn.bstrVal ? ToLower(vn.bstrVal) : L"";
            std::wstring parent = vp.vt == VT_BSTR && vp.bstrVal ? ToLower(vp.bstrVal) : L"";
            double value = -1;
            if (SUCCEEDED(VariantChangeType(&vv, &vv, 0, VT_R8))) value = vv.dblVal;
            if (parent.find(L"cpu") != std::wstring::npos && value > 0 && value < 150) {
                int rank = name.find(L"package") != std::wstring::npos ? 0 : name.find(L"tctl") != std::wstring::npos ? 1
                         : name.find(L"average") != std::wstring::npos ? 2 : 3;
                if (rank < bestRank) { bestRank = rank; best = (float)value; }
            }
            VariantClear(&vn); VariantClear(&vv); VariantClear(&vp);
            o->Release();
        }
        return best;
    }
};

void Worker() {
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    GpuCounters gpu;
    gpu.init();
    Adapter main = MainAdapter();
    WmiTemps wmi;
    FILETIME i0{}, k0{}, u0{};
    bool haveCpu = false;
    double nextTemp = 0, nextWmi = 0;
    float gpuTemp = -1, cpuTemp = -1;
    std::wstring cpuSource;
    while (NowSeconds() - g_lastPoll.load() < 8) {
        Stats st;
        FILETIME i, k, u;
        if (GetSystemTimes(&i, &k, &u)) {
            auto v = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
            uint64_t di = v(i) - v(i0), dk = v(k) - v(k0), du = v(u) - v(u0);
            if (haveCpu && dk + du > 0) st.cpu = (float)std::clamp(100.0 * (1.0 - (double)di / (double)(dk + du)), 0.0, 100.0);
            i0 = i; k0 = k; u0 = u;
            haveCpu = true;
        }
        MEMORYSTATUSEX ms{sizeof(ms)};
        if (GlobalMemoryStatusEx(&ms)) { st.ramTotal = (double)ms.ullTotalPhys; st.ramUsed = (double)(ms.ullTotalPhys - ms.ullAvailPhys); }
        gpu.read(st.gpu, st.vramUsed);
        st.vramTotal = main.vram > 0 ? main.vram : -1;
        st.gpuName = main.name;
        double now = NowSeconds();
        if (now >= nextTemp) {
            nextTemp = now + 2;
            gpuTemp = GpuTemperature(main.luid);
            float hwinfo = HwinfoCpuTemp();
            if (hwinfo > 0) { cpuTemp = hwinfo; cpuSource = L"HWiNFO"; }
            else if (now >= nextWmi) {
                nextWmi = now + 3;
                cpuTemp = wmi.read();
                cpuSource = cpuTemp > 0 ? wmi.source : L"";
            }
        }
        st.gpuTemp = gpuTemp;
        st.cpuTemp = cpuTemp;
        st.cpuTempSource = cpuSource;
        {
            std::lock_guard<std::mutex> l(g_mx);
            if (st.cpu < 0) st.cpu = g_stats.cpu;
            g_stats = st;
        }
        Sleep(1000);
    }
    gpu.close();
    wmi.svc.Reset();
    g_running = false;
    if (SUCCEEDED(co)) CoUninitialize();
}

} // namespace

Stats Get() {
    std::lock_guard<std::mutex> l(g_mx);
    return g_stats;
}

void Poll() {
    g_lastPoll = NowSeconds();
    if (!g_running.exchange(true)) std::thread(Worker).detach();
}

} // namespace q::hw
