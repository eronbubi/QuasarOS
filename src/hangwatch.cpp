// QuasarOS - diagnostics: logs the UI thread's call stack if it stops responding.
#include "common.h"
#include <thread>
#include <atomic>


namespace q {

static std::atomic<double> g_beat{0};
static HANDLE g_uiThread = nullptr;
static std::atomic<bool> g_run{false};

void HangBeat() { g_beat = NowSeconds(); }

// The UI thread is suspended only for the few microseconds it takes to copy its return
// addresses. Frames are logged as module+offset: loading debug symbols here once held the
// loader lock for 20+ seconds while the graphics driver was loading at sign-in.
static void DumpStack() {
    DWORD64 pcs[40];
    int n = 0;
    if (SuspendThread(g_uiThread) == (DWORD)-1) return;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(g_uiThread, &ctx)) {
        for (; n < 40 && ctx.Rip; ++n) {
            pcs[n] = ctx.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (fe) {
                PVOID handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fe, &ctx, &handler, &frame, nullptr);
            } else {
                ctx.Rip = *(DWORD64*)ctx.Rsp;   // leaf function
                ctx.Rsp += 8;
            }
        }
    }
    ResumeThread(g_uiThread);
    for (int i = 0; i < n; ++i) {
        HMODULE m = nullptr;
        wchar_t name[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)pcs[i], &m) && m)
            GetModuleFileNameW(m, name, MAX_PATH);
        Log(L"  hang#%d %s+0x%llX", i, PathFindFileNameW(name), (unsigned long long)(pcs[i] - (DWORD64)m));
    }
}

void HangWatchStart() {
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_uiThread,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    HangBeat();
    g_run = true;
    std::thread([] {
        bool reported = false;
        while (g_run) {
            Sleep(500);
            double age = NowSeconds() - g_beat.load();
            if (age > 2.0 && !reported) {
                Log(L"UI thread not responding for %.1f s, stack:", age);
                DumpStack();
                reported = true;
            }
            if (age < 1.0) reported = false;
        }
    }).detach();
}

void HangWatchStop() { g_run = false; }

} // namespace q
