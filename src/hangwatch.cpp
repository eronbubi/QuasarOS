// QuasarOS - diagnostics: logs the UI thread's call stack if it stops responding.
#include "common.h"
#include <thread>
#include <atomic>


namespace q {

static std::atomic<double> g_beat{0};
static HANDLE g_uiThread = nullptr;
static std::atomic<bool> g_run{false};

void HangBeat() { g_beat = NowSeconds(); }

// The UI thread is suspended only to read its registers and copy the top of its stack. Walking the
// frames needs ntdll's function tables, whose locks the frozen thread might hold, so the walk
// runs on the copy after the thread is running again. Frames are logged as module+offset.
static void DumpStack() {
    DWORD64 pcs[40];
    int n = 0;
    static const size_t kCopy = 64 * 1024;
    static std::vector<uint8_t> stackCopy(kCopy);
    if (SuspendThread(g_uiThread) == (DWORD)-1) return;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    bool haveCtx = GetThreadContext(g_uiThread, &ctx) != 0;
    size_t copied = 0;
    DWORD64 stackBase = haveCtx ? ctx.Rsp : 0;
    if (haveCtx) {
        // Copy up to 64 KB of the stack from Rsp upwards (within its committed region).
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((LPCVOID)ctx.Rsp, &mbi, sizeof(mbi))) {
            size_t avail = (size_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - (uint8_t*)ctx.Rsp);
            copied = std::min(avail, kCopy);
            memcpy(stackCopy.data(), (const void*)ctx.Rsp, copied);
        }
    }
    ResumeThread(g_uiThread);
    if (haveCtx && copied) {
        // Unwind against the copy: stack addresses are translated into it.
        DWORD64 delta = (DWORD64)stackCopy.data() - stackBase;
        auto toCopy = [&](DWORD64 a) { return (a >= stackBase && a < stackBase + copied) ? a + delta : a; };
        auto inCopy = [&](DWORD64 a) { return a >= (DWORD64)stackCopy.data() && a + 8 <= (DWORD64)stackCopy.data() + copied; };
        ctx.Rsp = toCopy(ctx.Rsp);
        for (; n < 40 && ctx.Rip && inCopy(ctx.Rsp); ++n) {
            pcs[n] = ctx.Rip;
            ctx.Rbp = toCopy(ctx.Rbp);
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (fe) {
                PVOID handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fe, &ctx, &handler, &frame, nullptr);
                ctx.Rsp = toCopy(ctx.Rsp);
            } else {
                ctx.Rip = *(DWORD64*)ctx.Rsp;   // leaf function
                ctx.Rsp += 8;
            }
        }
    }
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
