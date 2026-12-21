// QuasarOS - Activity Monitor: all processes with processor, memory, graphics and disk use, the
// network, graphs of the last minutes, and quitting a process (after asking).
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include "appwin.h"
#include "qapps.h"
#include "hwmon.h"
#include "island.h"
#include <tlhelp32.h>
#include <psapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <sstream>
#include <mutex>
#include <thread>
#include <atomic>
#include <unordered_map>
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace q::activity {

struct Proc {
    DWORD pid = 0;
    std::wstring name, path;
    float cpu = 0, gpu = 0;
    double cpuTime = 0;          // seconds
    uint64_t mem = 0;
    double readRate = 0, writeRate = 0;
    uint64_t readTotal = 0, writeTotal = 0;
    int threads = 0;
};

struct Snapshot {
    std::vector<Proc> procs;
    float sysCpu = 0, userCpu = 0;
    double ramUsed = 0, ramTotal = 0, ramCached = 0, commit = 0;
    float gpu = -1, gpuTemp = -1;
    double vramUsed = -1, vramTotal = -1;
    double rxRate = 0, txRate = 0, rxTotal = 0, txTotal = 0;
    double diskRead = 0, diskWrite = 0;
    int threads = 0, procCount = 0;
};

static std::mutex g_mx;
static Snapshot g_snap;
static std::vector<float> g_histCpu, g_histUser, g_histRam, g_histGpu, g_histRx, g_histTx, g_histRd, g_histWr;
static std::atomic<bool> g_run{false};
static std::atomic<int> g_gen{0};

static void Push(std::vector<float>& v, float x) {
    v.push_back(x);
    if (v.size() > 120) v.erase(v.begin());
}

static uint64_t Ft(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

// One sampling thread while the window is open.
static void Sampler(HWND notify) {
    struct Prev { uint64_t cpu = 0, rd = 0, wr = 0; };
    std::unordered_map<DWORD, Prev> prev;
    uint64_t pIdle = 0, pKern = 0, pUser = 0;
    double pRx = -1, pTx = -1;
    double lastT = NowSeconds();
    int cores = 1;
    { SYSTEM_INFO si; GetSystemInfo(&si); cores = std::max(1, (int)si.dwNumberOfProcessors); }
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER gc = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) == ERROR_SUCCESS) {
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gc) != ERROR_SUCCESS) gc = nullptr;
        PdhCollectQueryData(q);
    }
    std::wstring self = L"";
    bool first = true;
    while (g_run) {
        double now = NowSeconds(), dt = std::max(0.2, now - lastT);
        lastT = now;
        Snapshot s;
        // system processor
        FILETIME fi, fk, fu;
        if (GetSystemTimes(&fi, &fk, &fu)) {
            uint64_t i = Ft(fi), k = Ft(fk), u = Ft(fu);
            if (pKern) {
                double di = (double)(i - pIdle), dk = (double)(k - pKern), du = (double)(u - pUser);
                double tot = dk + du;
                if (tot > 0) { s.sysCpu = (float)((dk - di) / tot * 100.0); s.userCpu = (float)(du / tot * 100.0); }
            }
            pIdle = i; pKern = k; pUser = u;
        }
        // per process graphics (Task Manager's engine counters, instance names carry the pid)
        std::unordered_map<DWORD, std::unordered_map<std::wstring, double>> gpu;
        if (q && gc && PdhCollectQueryData(q) == ERROR_SUCCESS) {
            DWORD bytes = 0, count = 0;
            if (PdhGetFormattedCounterArrayW(gc, PDH_FMT_DOUBLE, &bytes, &count, nullptr) == PDH_MORE_DATA) {
                std::vector<BYTE> buf(bytes);
                auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
                if (PdhGetFormattedCounterArrayW(gc, PDH_FMT_DOUBLE, &bytes, &count, items) == ERROR_SUCCESS) {
                    for (DWORD n = 0; n < count; ++n) {
                        std::wstring name = items[n].szName ? items[n].szName : L"";
                        size_t pp = name.find(L"pid_"), ep = name.find(L"engtype_");
                        if (pp == std::wstring::npos || ep == std::wstring::npos) continue;
                        DWORD pid = (DWORD)_wtoi(name.c_str() + pp + 4);
                        gpu[pid][name.substr(ep + 8)] += items[n].FmtValue.doubleValue;
                    }
                }
            }
        }
        // processes
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        std::unordered_map<DWORD, Prev> next;
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{sizeof(pe)};
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
                Proc p;
                p.pid = pe.th32ProcessID;
                p.name = pe.szExeFile;
                p.threads = (int)pe.cntThreads;
                s.threads += p.threads;
                if (p.pid == 0) { p.name = T(L"Leerlauf", L"Idle"); }
                if (p.name.size() > 4 && _wcsicmp(p.name.c_str() + p.name.size() - 4, L".exe") == 0) p.name.resize(p.name.size() - 4);
                HANDLE h = p.pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid) : nullptr;
                Prev pv;
                if (h) {
                    wchar_t path[MAX_PATH];
                    DWORD n = MAX_PATH;
                    if (QueryFullProcessImageNameW(h, 0, path, &n)) p.path = path;
                    FILETIME c, e, k, u;
                    if (GetProcessTimes(h, &c, &e, &k, &u)) {
                        pv.cpu = Ft(k) + Ft(u);
                        p.cpuTime = pv.cpu / 1e7;
                        auto it = prev.find(p.pid);
                        if (it != prev.end() && pv.cpu >= it->second.cpu)
                            p.cpu = (float)((pv.cpu - it->second.cpu) / 1e7 / dt / cores * 100.0);
                    }
                    PROCESS_MEMORY_COUNTERS_EX pm{sizeof(pm)};
                    if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS*)&pm, sizeof(pm))) p.mem = pm.PrivateUsage ? std::min<uint64_t>(pm.PrivateUsage, pm.WorkingSetSize ? pm.WorkingSetSize : pm.PrivateUsage) : pm.WorkingSetSize;
                    IO_COUNTERS io{};
                    if (GetProcessIoCounters(h, &io)) {
                        pv.rd = io.ReadTransferCount; pv.wr = io.WriteTransferCount;
                        p.readTotal = pv.rd; p.writeTotal = pv.wr;
                        auto it = prev.find(p.pid);
                        if (it != prev.end()) {
                            if (pv.rd >= it->second.rd) p.readRate = (pv.rd - it->second.rd) / dt;
                            if (pv.wr >= it->second.wr) p.writeRate = (pv.wr - it->second.wr) / dt;
                        }
                    }
                    CloseHandle(h);
                }
                auto gi = gpu.find(p.pid);
                if (gi != gpu.end()) { double mx = 0; for (auto& e : gi->second) mx = std::max(mx, e.second); p.gpu = (float)std::min(100.0, mx); }
                s.diskRead += p.readRate;
                s.diskWrite += p.writeRate;
                next[p.pid] = pv;
                s.procs.push_back(std::move(p));
            }
            CloseHandle(snap);
        }
        prev.swap(next);
        s.procCount = (int)s.procs.size();
        // memory
        MEMORYSTATUSEX ms{sizeof(ms)};
        if (GlobalMemoryStatusEx(&ms)) { s.ramTotal = (double)ms.ullTotalPhys; s.ramUsed = (double)(ms.ullTotalPhys - ms.ullAvailPhys); s.commit = (double)(ms.ullTotalPageFile - ms.ullAvailPageFile); }
        PERFORMANCE_INFORMATION pi{sizeof(pi)};
        if (GetPerformanceInfo(&pi, sizeof(pi))) s.ramCached = (double)pi.SystemCache * pi.PageSize;
        // graphics
        hw::Poll();
        hw::Stats hs = hw::Get();
        s.gpu = hs.gpu; s.gpuTemp = hs.gpuTemp; s.vramUsed = hs.vramUsed; s.vramTotal = hs.vramTotal;
        // network: all adapters that are up, without loopback
        PMIB_IF_TABLE2 tab = nullptr;
        if (GetIfTable2(&tab) == NO_ERROR && tab) {
            double rx = 0, tx = 0;
            for (ULONG n = 0; n < tab->NumEntries; ++n) {
                auto& r = tab->Table[n];
                if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || r.OperStatus != IfOperStatusUp || !r.InterfaceAndOperStatusFlags.HardwareInterface) continue;
                rx += (double)r.InOctets; tx += (double)r.OutOctets;
            }
            FreeMibTable(tab);
            if (pRx >= 0) { s.rxRate = std::max(0.0, (rx - pRx) / dt); s.txRate = std::max(0.0, (tx - pTx) / dt); }
            pRx = rx; pTx = tx;
            s.rxTotal = rx; s.txTotal = tx;
        }
        {
            std::lock_guard<std::mutex> l(g_mx);
            g_snap = std::move(s);
            if (!first) {
                Push(g_histCpu, g_snap.sysCpu + g_snap.userCpu);
                Push(g_histUser, g_snap.userCpu);
                Push(g_histRam, g_snap.ramTotal > 0 ? (float)(g_snap.ramUsed / g_snap.ramTotal * 100.0) : 0);
                Push(g_histGpu, std::max(0.0f, g_snap.gpu));
                Push(g_histRx, (float)g_snap.rxRate);
                Push(g_histTx, (float)g_snap.txRate);
                Push(g_histRd, (float)g_snap.diskRead);
                Push(g_histWr, (float)g_snap.diskWrite);
            }
        }
        if (first) Log(L"activity: sample %d took %.0f ms (%d processes)", g_gen.load(), (NowSeconds() - now) * 1000, (int)g_snap.procs.size());
        first = false;
        ++g_gen;
        if (notify) PostMessageW(notify, WM_APP + 77, 0, 0);
        for (int k = 0; k < 15 && g_run; ++k) Sleep(100);
    }
    if (q) PdhCloseQuery(q);
}

static std::wstring Bytes(double b, bool rate = false) {
    const wchar_t* u[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    int i = 0;
    while (b >= 1024 && i < 4) { b /= 1024; ++i; }
    wchar_t buf[48];
    if (i == 0) swprintf_s(buf, L"%.0f %s", b, u[i]);
    else swprintf_s(buf, b < 10 ? L"%.2f %s" : b < 100 ? L"%.1f %s" : L"%.0f %s", b, u[i]);
    std::wstring s = buf;
    if (g.lang == Lang::de) for (auto& c : s) if (c == L'.') c = L',';
    return rate ? s + L"/s" : s;
}

static std::wstring Pct(float v) {
    wchar_t buf[24];
    swprintf_s(buf, L"%.1f", v);
    std::wstring s = buf;
    if (g.lang == Lang::de) for (auto& c : s) if (c == L'.') c = L',';
    return s;
}

static std::wstring Dur(double sec) {
    int h = (int)(sec / 3600), m = (int)(fmod(sec, 3600) / 60);
    double s = fmod(sec, 60);
    wchar_t buf[32];
    if (h > 0) swprintf_s(buf, L"%d:%02d:%05.2f", h, m, s);
    else swprintf_s(buf, L"%d:%05.2f", m, s);
    std::wstring r = buf;
    if (g.lang == Lang::de) for (auto& c : r) if (c == L'.') c = L',';
    return r;
}

class ActivityApp : public AppWindow {
public:
    int tab = 0;                 // 0 CPU, 1 memory, 2 GPU, 3 disk, 4 network
    int sortCol = 1;
    bool sortDesc = true;
    DWORD selPid = 0;
    float scroll = 0;
    TextEdit search;
    std::thread th;
    D2D1_RECT_F tabsRect{}, stopBtn{}, searchBox{}, infoBtn{};
    std::vector<std::pair<D2D1_RECT_F, int>> headHits;
    std::vector<std::pair<D2D1_RECT_F, DWORD>> rowHits;
    // confirmation sheet
    bool confirm = false;
    DWORD confirmPid = 0;
    std::wstring confirmName;
    D2D1_RECT_F cancelBtn{}, quitBtn{};

    ActivityApp() {
        key = L"quasaros.activity";
        contentW = 920; contentH = 620;
        search.multiline = false;
    }
    ~ActivityApp() { stop(); }
    std::wstring windowTitle() const override { return T(L"Aktivitätsanzeige", L"Activity Monitor"); }

    void opened() override {
        if (!g_run) {
            g_run = true;
            if (th.joinable()) th.join();
            th = std::thread(Sampler, g.headless ? nullptr : hwnd);
        }
    }
    void stop() { g_run = false; if (th.joinable()) th.join(); }
    void closed() override { stop(); confirm = false; }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        if (msg == WM_APP + 77) { handled = true; invalidate(); return 0; }
        return AppWindow::onOtherMessage(msg, wp, lp, handled);
    }

    struct Col { const wchar_t* de; const wchar_t* en; float w; bool right; };
    std::vector<Col> cols() const {
        switch (tab) {
        // i18n-table: {de, en} pairs below are translated with T()
        case 0: return {{L"Prozessname", L"Process Name", 0, false}, {L"% CPU", L"% CPU", 90, true}, {L"CPU-Zeit", L"CPU Time", 110, true}, {L"Threads", L"Threads", 80, true}, {L"PID", L"PID", 80, true}};
        // i18n-table: {de, en} pairs below are translated with T()
        case 1: return {{L"Prozessname", L"Process Name", 0, false}, {L"Speicher", L"Memory", 120, true}, {L"Threads", L"Threads", 80, true}, {L"PID", L"PID", 80, true}};
        // i18n-table: {de, en} pairs below are translated with T()
        case 2: return {{L"Prozessname", L"Process Name", 0, false}, {L"% GPU", L"% GPU", 90, true}, {L"% CPU", L"% CPU", 90, true}, {L"PID", L"PID", 80, true}};
        // i18n-table: {de, en} pairs below are translated with T()
        case 3: return {{L"Prozessname", L"Process Name", 0, false}, {L"Gelesen/s", L"Read/s", 110, true}, {L"Geschrieben/s", L"Written/s", 120, true}, {L"Gelesen", L"Read", 100, true}, {L"Geschrieben", L"Written", 110, true}, {L"PID", L"PID", 70, true}};
        // i18n-table: {de, en} pairs below are translated with T()
        default: return {{L"Prozessname", L"Process Name", 0, false}, {L"% CPU", L"% CPU", 90, true}, {L"Speicher", L"Memory", 120, true}, {L"PID", L"PID", 80, true}};
        }
    }
    double value(const Proc& p, int col) const {
        switch (tab) {
        case 0: return col == 1 ? p.cpu : col == 2 ? p.cpuTime : col == 3 ? p.threads : p.pid;
        case 1: return col == 1 ? (double)p.mem : col == 2 ? p.threads : p.pid;
        case 2: return col == 1 ? p.gpu : col == 2 ? p.cpu : p.pid;
        case 3: return col == 1 ? p.readRate : col == 2 ? p.writeRate : col == 3 ? (double)p.readTotal : col == 4 ? (double)p.writeTotal : p.pid;
        default: return col == 1 ? p.cpu : col == 2 ? (double)p.mem : p.pid;
        }
    }
    std::wstring text(const Proc& p, int col) const {
        switch (tab) {
        case 0: return col == 1 ? Pct(p.cpu) : col == 2 ? Dur(p.cpuTime) : col == 3 ? std::to_wstring(p.threads) : std::to_wstring(p.pid);
        case 1: return col == 1 ? Bytes((double)p.mem) : col == 2 ? std::to_wstring(p.threads) : std::to_wstring(p.pid);
        case 2: return col == 1 ? Pct(p.gpu) : col == 2 ? Pct(p.cpu) : std::to_wstring(p.pid);
        case 3: return col == 1 ? Bytes(p.readRate, true) : col == 2 ? Bytes(p.writeRate, true) : col == 3 ? Bytes((double)p.readTotal) : col == 4 ? Bytes((double)p.writeTotal) : std::to_wstring(p.pid);
        default: return col == 1 ? Pct(p.cpu) : col == 2 ? Bytes((double)p.mem) : std::to_wstring(p.pid);
        }
    }

    bool toolbarControl(float px, float py) const override { return PtIn(tabsRect, px, py) || PtIn(stopBtn, px, py) || PtIn(searchBox, px, py); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        DrawText(dc, windowTitle(), Font(S(14), Weight::Bold), D2D1::RectF(r.left + S(84), r.top + S(8), r.left + S(300), r.top + S(27)), p.text, true);
        DrawText(dc, T(L"Alle Prozesse", L"All Processes"), Font(S(11)), D2D1::RectF(r.left + S(84), r.top + S(27), r.left + S(300), r.top + S(44)), p.sub, true);
        float cy = (r.top + r.bottom) / 2;
        stopBtn = D2D1::RectF(r.left + S(250), cy - S(14), r.left + S(282), cy + S(14));
        bool can = selPid != 0;
        if (hot(stopBtn) && can) dc->FillRoundedRectangle(D2D1::RoundedRect(stopBtn, S(6), S(6)), Brush(dc, p.hover));
        // stop glyph: an octagon with an x
        D2D1_POINT_2F c = D2D1::Point2F((stopBtn.left + stopBtn.right) / 2, cy);
        D2D1_COLOR_F gc = can ? p.text : p.faint;
        dc->DrawEllipse(D2D1::Ellipse(c, S(8), S(8)), Brush(dc, gc), S(1.4f));
        dc->DrawLine(D2D1::Point2F(c.x - S(3), c.y - S(3)), D2D1::Point2F(c.x + S(3), c.y + S(3)), Brush(dc, gc), S(1.4f));
        dc->DrawLine(D2D1::Point2F(c.x - S(3), c.y + S(3)), D2D1::Point2F(c.x + S(3), c.y - S(3)), Brush(dc, gc), S(1.4f));
        searchBox = D2D1::RectF(r.right - S(14) - S(170), cy - S(14), r.right - S(14), cy + S(14));
        DrawSearchField(dc, searchBox, search, T(L"Suchen", L"Search"));
        float tw = S(380);
        tabsRect = D2D1::RectF(searchBox.left - S(16) - tw, cy - S(13), searchBox.left - S(16), cy + S(13));
        DrawSegments(dc, tabsRect, {L"CPU", T(L"Speicher", L"Memory"), L"GPU", T(L"Festplatte", L"Disk"), T(L"Netzwerk", L"Network")}, tab);
    }

    void drawGraph(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::vector<float>& a, const std::vector<float>& b, D2D1_COLOR_F ca, D2D1_COLOR_F cb, float maxV, bool stacked) {
        AppPal p = Pal();
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, S(6), S(6)), Brush(dc, g.dark ? Hex(0x161618) : Hex(0xFAFAFC)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(r, S(6), S(6)), Brush(dc, p.sep), 1.0f);
        for (int k = 1; k < 4; ++k) {
            float y = r.top + (r.bottom - r.top) * k / 4;
            dc->DrawLine(D2D1::Point2F(r.left, y), D2D1::Point2F(r.right, y), Brush(dc, p.sep), 1.0f);
        }
        if (maxV <= 0) maxV = 1;
        auto line = [&](const std::vector<float>& v, D2D1_COLOR_F c, bool fill) {
            if (v.size() < 2) return;
            float W = r.right - r.left - S(4), H = r.bottom - r.top - S(4);
            int n = 120;
            ComPtr<ID2D1PathGeometry> pg;
            gfx.d2d->CreatePathGeometry(&pg);
            ComPtr<ID2D1GeometrySink> sk;
            pg->Open(&sk);
            size_t st = v.size() > (size_t)n ? v.size() - n : 0;
            float x0 = r.right - S(2) - W * (float)(v.size() - st - 1) / (n - 1);
            sk->BeginFigure(D2D1::Point2F(x0, r.bottom - S(2)), fill ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
            for (size_t k = st; k < v.size(); ++k) {
                float xx = r.right - S(2) - W * (float)(v.size() - 1 - k) / (n - 1);
                float yy = r.bottom - S(2) - H * std::clamp(v[k] / maxV, 0.0f, 1.0f);
                if (k == st && !fill) sk->EndFigure(D2D1_FIGURE_END_OPEN), sk->BeginFigure(D2D1::Point2F(xx, yy), D2D1_FIGURE_BEGIN_HOLLOW);
                else sk->AddLine(D2D1::Point2F(xx, yy));
            }
            if (fill) sk->AddLine(D2D1::Point2F(r.right - S(2), r.bottom - S(2)));
            sk->EndFigure(fill ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            sk->Close();
            if (fill) { D2D1_COLOR_F f = c; f.a = 0.35f; dc->FillGeometry(pg.Get(), Brush(dc, f)); }
            else dc->DrawGeometry(pg.Get(), Brush(dc, c), S(1.4f));
        };
        dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (stacked) { line(a, ca, true); line(a, ca, false); line(b, cb, true); line(b, cb, false); }
        else { line(a, ca, false); line(b, cb, false); }
        dc->PopAxisAlignedClip();
    }

    void stat(ID2D1DeviceContext* dc, float x, float& y, const std::wstring& label, const std::wstring& val, D2D1_COLOR_F dot = {0, 0, 0, 0}) {
        AppPal p = Pal();
        float lx = x;
        if (dot.a > 0) { dc->FillRectangle(D2D1::RectF(x, y + S(5), x + S(8), y + S(13)), Brush(dc, dot)); lx += S(14); }
        DrawText(dc, label, Font(S(12)), D2D1::RectF(lx, y, x + S(170), y + S(18)), p.sub, true);
        DrawTextRight(dc, val, Font(S(12), Weight::Semibold), D2D1::RectF(x + S(100), y, x + S(250), y + S(18)), p.text, true);
        y += S(21);
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        Snapshot s;
        std::vector<float> hc, hu, hr, hg, hrx, htx, hrd, hwr;
        {
            std::lock_guard<std::mutex> l(g_mx);
            s = g_snap;
            hc = g_histCpu; hu = g_histUser; hr = g_histRam; hg = g_histGpu; hrx = g_histRx; htx = g_histTx; hrd = g_histRd; hwr = g_histWr;
        }
        float panelH = S(150);
        D2D1_RECT_F table = D2D1::RectF(b.left, b.top, b.right, b.bottom - panelH);
        D2D1_RECT_F panel = D2D1::RectF(b.left, b.bottom - panelH, b.right, b.bottom);
        // table
        auto cs = cols();
        float fixed = 0;
        for (auto& c : cs) fixed += S(c.w);
        float nameW = (table.right - table.left) - fixed - S(24);
        float hy = table.top, hh = S(28);
        dc->FillRectangle(D2D1::RectF(table.left, hy, table.right, hy + hh), Brush(dc, p.bg));
        headHits.clear();
        float cx = table.left + S(12);
        for (int k = 0; k < (int)cs.size(); ++k) {
            float w = k == 0 ? nameW : S(cs[k].w);
            D2D1_RECT_F hr2 = D2D1::RectF(cx, hy, cx + w, hy + hh);
            bool on = sortCol == k;
            std::wstring label = T(cs[k].de, cs[k].en);
            if (on) label = cs[k].right ? (sortDesc ? L"\u25BE " : L"\u25B4 ") + label : label + (sortDesc ? L" \u25BE" : L" \u25B4");
            D2D1_RECT_F tr = D2D1::RectF(hr2.left + S(6), hr2.top, hr2.right - S(8), hr2.bottom);
            if (cs[k].right) DrawTextRight(dc, label, Font(S(12), on ? Weight::Semibold : Weight::Medium), tr, on ? p.text : p.sub, true);
            else DrawText(dc, label, Font(S(12), on ? Weight::Semibold : Weight::Medium), tr, on ? p.text : p.sub, true);
            if (k > 0) dc->DrawLine(D2D1::Point2F(hr2.left, hy + S(6)), D2D1::Point2F(hr2.left, hy + hh - S(6)), Brush(dc, p.sep), 1.0f);
            headHits.push_back({hr2, k});
            cx += w;
        }
        dc->DrawLine(D2D1::Point2F(table.left, hy + hh), D2D1::Point2F(table.right, hy + hh), Brush(dc, p.sep), 1.0f);
        // rows
        std::vector<const Proc*> v;
        std::wstring q = ToLower(search.text);
        for (auto& pr : s.procs) if (q.empty() || ToLower(pr.name).find(q) != std::wstring::npos || std::to_wstring(pr.pid) == q) v.push_back(&pr);
        int sc = sortCol;
        bool desc = sortDesc;
        std::sort(v.begin(), v.end(), [&](const Proc* a, const Proc* c) {
            if (sc == 0) { int r = _wcsicmp(a->name.c_str(), c->name.c_str()); return desc ? r > 0 : r < 0; }
            double va = value(*a, sc), vc = value(*c, sc);
            if (va != vc) return desc ? va > vc : va < vc;
            return a->pid < c->pid;
        });
        rowHits.clear();
        D2D1_RECT_F rows = D2D1::RectF(table.left, hy + hh + 1, table.right, table.bottom);
        float rh = S(24);
        float total = rh * v.size();
        scroll = std::clamp(scroll, 0.0f, std::max(0.0f, total - (rows.bottom - rows.top)));
        dc->PushAxisAlignedClip(rows, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        int first = (int)(scroll / rh);
        for (int k = first; k < (int)v.size(); ++k) {
            float y = rows.top + k * rh - scroll;
            if (y > rows.bottom) break;
            const Proc& pr = *v[k];
            D2D1_RECT_F rr = D2D1::RectF(rows.left, y, rows.right, y + rh);
            bool sel = pr.pid == selPid && selPid != 0;
            if (sel) dc->FillRectangle(rr, Brush(dc, Accent(g.dark ? 0.55f : 0.9f)));
            else if (k % 2) dc->FillRectangle(rr, Brush(dc, g.dark ? Rgba(1, 1, 1, 0.03f) : Rgba(0, 0, 0, 0.025f)));
            D2D1_COLOR_F tc = sel ? Hex(0xFFFFFF) : p.text;
            float x = rows.left + S(18);
            if (!pr.path.empty()) {
                if (ID2D1Bitmap* bmp = IconFor(dc, pr.path, (int)S(16))) dc->DrawBitmap(bmp, D2D1::RectF(x, y + S(4), x + S(16), y + S(20)));
            }
            DrawText(dc, pr.name, Font(S(12.5f)), D2D1::RectF(x + S(22), y, rows.left + S(12) + nameW - S(4), y + rh), tc, true);
            float xx = rows.left + S(12) + nameW;
            for (int c = 1; c < (int)cs.size(); ++c) {
                float w = S(cs[c].w);
                DrawTextRight(dc, text(pr, c), Font(S(12.5f)), D2D1::RectF(xx, y, xx + w - S(8), y + rh), tc, true);
                xx += w;
            }
            rowHits.push_back({rr, pr.pid});
        }
        if (s.procs.empty()) DrawText(dc, T(L"Prozesse werden gelesen …", L"Reading processes …"), Font(S(13), Weight::Regular, true), D2D1::RectF(rows.left, rows.top + S(40), rows.right, rows.top + S(70)), p.sub);
        dc->PopAxisAlignedClip();
        // bottom panel
        dc->FillRectangle(panel, Brush(dc, p.side));
        dc->DrawLine(D2D1::Point2F(panel.left, panel.top), D2D1::Point2F(panel.right, panel.top), Brush(dc, p.sep), 1.0f);
        float px0 = panel.left + S(20), py0 = panel.top + S(16);
        D2D1_RECT_F graph = D2D1::RectF(panel.left + (panel.right - panel.left) * 0.36f, panel.top + S(16), panel.left + (panel.right - panel.left) * 0.66f, panel.bottom - S(16));
        float rx = graph.right + S(24), ry = py0;
        float y = py0;
        const D2D1_COLOR_F cRed = Hex(0xFF453A), cBlue = Hex(0x0A84FF), cGreen = Hex(0x30D158), cPurple = Hex(0xBF5AF2);
        float mx2 = 1;
        switch (tab) {
        case 0:
            stat(dc, px0, y, T(L"System:", L"System:"), Pct(s.sysCpu) + L" %", cRed);
            stat(dc, px0, y, T(L"Benutzer:", L"User:"), Pct(s.userCpu) + L" %", cBlue);
            stat(dc, px0, y, T(L"Inaktiv:", L"Idle:"), Pct(std::max(0.0f, 100 - s.sysCpu - s.userCpu)) + L" %");
            drawGraph(dc, graph, hc, hu, cRed, cBlue, 100, true);
            stat(dc, rx, ry, T(L"Threads:", L"Threads:"), std::to_wstring(s.threads));
            stat(dc, rx, ry, T(L"Prozesse:", L"Processes:"), std::to_wstring(s.procCount));
            break;
        case 1:
            stat(dc, px0, y, T(L"Physischer Speicher:", L"Physical Memory:"), Bytes(s.ramTotal));
            stat(dc, px0, y, T(L"Benutzter Speicher:", L"Memory Used:"), Bytes(s.ramUsed), cGreen);
            stat(dc, px0, y, T(L"Im Cache:", L"Cached Files:"), Bytes(s.ramCached));
            stat(dc, px0, y, T(L"Zugesichert:", L"Committed:"), Bytes(s.commit));
            DrawText(dc, T(L"Speicherauslastung", L"Memory Pressure"), Font(S(11), Weight::Semibold), D2D1::RectF(graph.left, graph.top - S(15), graph.right, graph.top), p.sub, true);
            drawGraph(dc, graph, hr, {}, cGreen, cGreen, 100, true);
            break;
        case 2:
            stat(dc, px0, y, T(L"Grafikchip:", L"Graphics:"), s.gpu >= 0 ? Pct(s.gpu) + L" %" : L"\u2013", cPurple);
            stat(dc, px0, y, T(L"Temperatur:", L"Temperature:"), s.gpuTemp >= 0 ? Pct(s.gpuTemp) + L" \u00B0C" : L"\u2013");
            stat(dc, px0, y, T(L"Grafikspeicher:", L"Video Memory:"), s.vramUsed >= 0 ? Bytes(s.vramUsed) + L" / " + Bytes(s.vramTotal) : L"\u2013");
            drawGraph(dc, graph, hg, {}, cPurple, cPurple, 100, true);
            break;
        case 3:
            for (float v2 : hrd) mx2 = std::max(mx2, v2);
            for (float v2 : hwr) mx2 = std::max(mx2, v2);
            stat(dc, px0, y, T(L"Gelesen/s:", L"Read/s:"), Bytes(s.diskRead, true), cBlue);
            stat(dc, px0, y, T(L"Geschrieben/s:", L"Written/s:"), Bytes(s.diskWrite, true), cRed);
            drawGraph(dc, graph, hrd, hwr, cBlue, cRed, mx2 * 1.15f, false);
            break;
        default:
            for (float v2 : hrx) mx2 = std::max(mx2, v2);
            for (float v2 : htx) mx2 = std::max(mx2, v2);
            stat(dc, px0, y, T(L"Empfangen/s:", L"Received/s:"), Bytes(s.rxRate, true), cBlue);
            stat(dc, px0, y, T(L"Gesendet/s:", L"Sent/s:"), Bytes(s.txRate, true), cRed);
            stat(dc, px0, y, T(L"Empfangen:", L"Received:"), Bytes(s.rxTotal));
            stat(dc, px0, y, T(L"Gesendet:", L"Sent:"), Bytes(s.txTotal));
            drawGraph(dc, graph, hrx, htx, cBlue, cRed, mx2 * 1.15f, false);
            break;
        }
        if (tab != 0) {
            stat(dc, rx, ry, L"CPU:", Pct(s.sysCpu + s.userCpu) + L" %");
            stat(dc, rx, ry, T(L"Speicher:", L"Memory:"), s.ramTotal > 0 ? Pct((float)(s.ramUsed / s.ramTotal * 100)) + L" %" : L"");
        }
        if (confirm) drawConfirm(dc, b);
    }

    void drawConfirm(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, Rgba(0, 0, 0, 0.25f)));
        float W = S(380), H = S(170);
        D2D1_RECT_F box = RectF((b.left + b.right - W) / 2, b.top + S(40), W, H);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, p.border), 1.0f);
        DrawText(dc, TF(L"„%s“ wirklich beenden?", L"Are you sure you want to quit \u201C%s\u201D?", confirmName), Font(S(14), Weight::Bold),
                 D2D1::RectF(box.left + S(20), box.top + S(18), box.right - S(20), box.top + S(40)), p.text, true);
        D2D1_RECT_F tr = D2D1::RectF(box.left + S(20), box.top + S(46), box.right - S(20), box.top + S(110));
        ComPtr<IDWriteTextLayout> lay;
        std::wstring msg = T(L"Nicht gesicherte Änderungen in diesem Prozess gehen verloren. Prozesse von Windows können nicht immer beendet werden.",
                             L"Unsaved changes in this process are lost. Windows processes cannot always be quit.");
        IDWriteTextFormat* f = EditFont(S(12.5f), true);
        gfx.dw->CreateTextLayout(msg.c_str(), (UINT32)msg.size(), f, tr.right - tr.left, tr.bottom - tr.top, &lay);
        if (lay) dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top), lay.Get(), Brush(dc, p.sub));
        quitBtn = D2D1::RectF(box.right - S(20) - S(130), box.bottom - S(46), box.right - S(20), box.bottom - S(18));
        cancelBtn = D2D1::RectF(quitBtn.left - S(10) - S(110), quitBtn.top, quitBtn.left - S(10), quitBtn.bottom);
        DrawPushButton(dc, cancelBtn, T(L"Abbrechen", L"Cancel"), false, hot(cancelBtn));
        DrawPushButton(dc, quitBtn, T(L"Sofort beenden", L"Force Quit"), true, hot(quitBtn));
    }

    void askQuit(DWORD pid) {
        std::lock_guard<std::mutex> l(g_mx);
        for (auto& pr : g_snap.procs) if (pr.pid == pid) { confirmName = pr.name; break; }
        confirmPid = pid;
        confirm = true;
    }
    void doQuit() {
        confirm = false;
        if (!confirmPid || confirmPid == GetCurrentProcessId()) return;
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, confirmPid);
        bool ok = h && TerminateProcess(h, 1);
        if (h) CloseHandle(h);
        Log(L"activity: quit pid %u %s", confirmPid, ok ? L"ok" : L"refused");
        if (!ok) IslandNotify(T(L"Aktivitätsanzeige", L"Activity Monitor"), TF(L"„%s“ konnte nicht beendet werden", L"Could not quit \u201C%s\u201D", confirmName),
                              T(L"Windows erlaubt es nicht (Systemprozess oder fehlende Rechte).", L"Windows does not allow it (system process or missing rights)."), L"quasaros:activity");
        selPid = 0;
    }

    void down(float px, float py, int button) override {
        if (confirm) {
            if (PtIn(quitBtn, px, py)) doQuit();
            else if (PtIn(cancelBtn, px, py)) confirm = false;
            return;
        }
        if (PtIn(searchBox, px, py)) { focus(&search); return; }
        if (focused == &search) focus(nullptr);
        int t = SegmentAt(tabsRect, 5, px, py);
        if (t >= 0) { if (t != tab) { tab = t; sortCol = 1; sortDesc = true; scroll = 0; } return; }
        if (PtIn(stopBtn, px, py)) { if (selPid) askQuit(selPid); return; }
        for (auto& h : headHits)
            if (PtIn(h.first, px, py)) {
                if (sortCol == h.second) sortDesc = !sortDesc;
                else { sortCol = h.second; sortDesc = h.second != 0; }
                return;
            }
        for (auto& r : rowHits)
            if (PtIn(r.first, px, py)) {
                selPid = r.second;
                if (button == 1) {
                    std::vector<MenuItem> m;
                    DWORD pid = r.second;
                    MenuItem q; q.text = T(L"Prozess beenden …", L"Quit Process …");
                    q.action = [this, pid] { askQuit(pid); invalidate(); };
                    m.push_back(q);
                    MenuItem loc; loc.text = T(L"Im Ordner zeigen", L"Show in Folder");
                    std::wstring path;
                    { std::lock_guard<std::mutex> l(g_mx); for (auto& pr : g_snap.procs) if (pr.pid == pid) path = pr.path; }
                    loc.disabled = path.empty();
                    loc.action = [path] { ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL); };
                    m.push_back(loc);
                    popup(m, px, py);
                }
                return;
            }
    }
    void wheel(float delta) override { scroll -= delta * S(72); }
    bool keyDown(UINT vk) override {
        if (confirm) {
            if (vk == VK_ESCAPE) { confirm = false; return true; }
            if (vk == VK_RETURN) { doQuit(); return true; }
            return true;
        }
        if (focused == &search && vk == VK_ESCAPE) { search.text.clear(); focus(nullptr); return true; }
        if (GetKeyState(VK_CONTROL) < 0 && vk == 'F') { focus(&search); return true; }
        return false;
    }
};

static ActivityApp* g_app = nullptr;

void Open(const std::wstring&) {
    if (!g_app) g_app = new ActivityApp();
    g_app->openApp();
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new ActivityApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    g_app->openApp();
    if (op == L"tab") { int t = 0; ws >> t; g_app->tab = std::clamp(t, 0, 4); g_app->sortCol = 1; g_app->sortDesc = true; }
    else if (op == L"confirm") {
        std::lock_guard<std::mutex> l(g_mx);
        if (!g_snap.procs.empty()) { g_app->confirmName = L"notepad"; g_app->confirmPid = 0; g_app->confirm = true; }
    }
    g_app->invalidate();
}

} // namespace q::activity
