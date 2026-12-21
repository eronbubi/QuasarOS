// QuasarOS - entry point.
#include "layer.h"
#include "setup.h"
#include "update.h"
#include "capture.h"
#include "snapshot.h"
#include "menubar.h"
#include "system.h"
#include "island.h"
#include "markup.h"
#include <shellscalingapi.h>
#include <thread>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace q {
void ToggleSpotlight();
void ToggleApps();
void ToggleMission();
void ToggleControlCenter(int);
bool RunLab();
bool StartShell();
void StopShell(bool endingSession = false);
bool ShellHandleMessage(HWND h, UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);
int RunWatchdog(DWORD pid);
void HangWatchStart();
void HangBeat();
void BootSplashStart();
void BootSplashStop();
void HelloStart();
void HelloFinish(bool wait);
void SetHelloFont(const std::wstring& f);
void SetHelloLook(float tube, float lift, float y);
int RunHeadless(const std::wstring& script, const std::wstring& outDir, const std::wstring& background);
void SetHelloSkew(float deg);
bool HelloPng(const std::wstring& file);
// Quasar Intelligence developer scenarios (ai.h)
bool AiDemoStart(const std::wstring& scenario, const std::wstring& text, const std::wstring& option);
}

using namespace q;

struct Args {
    bool autostart = false;     // started at sign-in: wait for Explorer first
    std::wstring systemLock;    // --system-lockscreen <picture|off> (elevated helper)
    double bootPictureTest = 0; // --boot-picture-test <s>: show only the boot picture (developer)
    double helloTest = 0;       // --hello-test <s>: show only the boot screen (developer)
    std::wstring helloPng;      // --hello-png <file>: save the finished boot screen (developer)
    std::wstring updateSrc, updateDst;   // --apply-update <src> <dst> <pid> (started by the updater)
    DWORD updatePid = 0;
    std::wstring headlessScript, headlessOut, headlessBackground;   // --headless "<script>" <outdir> [background.png]
    std::wstring iconMode, iconFile;   // --desktop-icons dump|arrange <file> (developer)
    bool lab = false;           // --settings (or the old --lab): settings window without the shell
    std::wstring settingsPage;
    bool watchdog = false;
    DWORD watchPid = 0;
    std::wstring snapshot;
    double snapshotDelay = 2.0;
    bool exitAfterSnapshot = false;
    double quitAfter = 0;
    std::vector<std::pair<std::wstring, float>> sets;
    std::wstring openFeature;   // spotlight | apps | mission | control (self-test)
    std::wstring typeText;
    std::wstring islandDemo;    // --island-demo <scenario>: only the Dynamic Island layers (developer)
    // Quasar Intelligence developer flag (no window): --ai-demo <scenario> ["text"] [--ai-option x]
    std::wstring aiDemo, aiText, aiOption;
};
static Args args;

static const UINT_PTR kSnapTimer = 900, kQuitTimer = 901, kOpenTimer = 902, kTypeTimer = 903;

static LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT r = 0;
    if (ShellHandleMessage(h, msg, wp, lp, r)) return r;
    switch (msg) {
    case WM_Q_FRAME: shell.captureChanged(); return 0;
    case WM_Q_CALL: {
        auto* f = (std::function<void()>*)lp;
        if (f) { (*f)(); delete f; }
        return 0;
    }
    case WM_Q_OPENSETTINGS: OpenSettings(); return 0;
    case WM_COPYDATA:   // copy progress from Dateien -> Dynamic Island
        if (IslandHandleCopyData(wp, lp)) return TRUE;
        if (markup::HandleCopyData(wp, lp)) return TRUE;   // Dateien: right-click > Markup
        break;
    case WM_TIMER:
        if (wp == kSnapTimer) {
            KillTimer(h, kSnapTimer);
            shell.frame();
            bool ok = TakeSnapshot(args.snapshot);
            Log(L"snapshot %s -> %s", ok ? L"ok" : L"FAILED", args.snapshot.c_str());
            if (args.exitAfterSnapshot) PostMessageW(h, WM_Q_QUIT, 0, 0);
            return 0;
        }
        if (wp == kQuitTimer) { KillTimer(h, kQuitTimer); PostMessageW(h, WM_Q_QUIT, 0, 0); return 0; }
        if (wp == kOpenTimer) {
            KillTimer(h, kOpenTimer);
            if (args.openFeature == L"spotlight") ToggleSpotlight();
            if (args.openFeature == L"apps") ToggleApps();
            if (args.openFeature == L"mission") ToggleMission();
            if (args.openFeature == L"control") ToggleControlCenter(g.monitor.right - Si(60));
            if (args.openFeature.rfind(L"menu", 0) == 0 && menubar) menubar->testOpen(_wtoi(args.openFeature.c_str() + 4));
            if (args.openFeature.rfind(L"settings", 0) == 0) OpenSettings(args.openFeature.size() > 9 ? args.openFeature.substr(9) : L"");
            if (args.openFeature.rfind(L"deskmenu", 0) == 0) {
                // deskmenu:x,y (screen pixels); default: top right part of the desktop
                POINT p{g.monitor.right - Si(320), g.monitor.top + Si(260)};
                if (args.openFeature.size() > 9) swscanf_s(args.openFeature.c_str() + 9, L"%d,%d", &p.x, &p.y);
                DesktopMenuAt(p, false);
            }
            if (!args.typeText.empty()) SetTimer(h, kTypeTimer, 400, nullptr);
            return 0;
        }
        if (wp == kTypeTimer) {
            KillTimer(h, kTypeTimer);
            HWND fg = GetForegroundWindow();
            for (wchar_t c : args.typeText) SendMessageW(fg, WM_CHAR, c, 0);
            return 0;
        }
        break;
    case WM_Q_QUIT: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void InitGlobals() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    g.exeDir = buf;
    // Portable mode (developer builds): data lives next to the exe.
    if (GetFileAttributesW((g.exeDir + L"\\portable.flag").c_str()) != INVALID_FILE_ATTRIBUTES) {
        g.dataDir = g.exeDir + L"\\data";
        CreateDirectoryW(g.dataDir.c_str(), nullptr);
    } else {
        PWSTR la = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &la))) {
            g.dataDir = std::wstring(la) + L"\\QuasarOS";
            CoTaskMemFree(la);
            CreateDirectoryW(g.dataDir.c_str(), nullptr);
        }
    }
    setup::NoteFirstRun();          // 3.0: a new user gets the Setup Assistant
    SetLanguage(SavedLanguage());   // setting "language", English unless chosen in the settings
    g.dark = IsDarkModeSystem();
    g.accent = std::clamp(SettingI(L"accent", 0), 0, kAccentCount - 1);
    HMONITOR prim = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(prim, &mi);
    g.monitor = mi.rcMonitor;
    UINT dx = 96, dy = 96;
    GetDpiForMonitor(prim, MDT_EFFECTIVE_DPI, &dx, &dy);
    g.scale = dx / 96.0f;
}

static void ParseArgs() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--lab" || a == L"--settings") args.lab = true;
        else if (a == L"--settings-page" && i + 1 < argc) { args.lab = true; args.settingsPage = argv[++i]; }
        else if (a == L"--test") g.testMode = true;
        else if (a == L"--autostart") args.autostart = true;
        else if (a == L"--boot-picture-test" && i + 1 < argc) args.bootPictureTest = _wtof(argv[++i]);
        else if (a == L"--hello-test" && i + 1 < argc) args.helloTest = _wtof(argv[++i]);
        else if (a == L"--hello-font" && i + 1 < argc) SetHelloFont(argv[++i]);
        else if (a == L"--hello-png" && i + 1 < argc) args.helloPng = argv[++i];
        else if (a == L"--headless" && i + 2 < argc) {
            args.headlessScript = argv[i + 1]; args.headlessOut = argv[i + 2];
            i += 2;
            if (i + 1 < argc && argv[i + 1][0] != L'-') args.headlessBackground = argv[++i];
        }
        else if (a == L"--apply-update" && i + 3 < argc) {
            args.updateSrc = argv[i + 1]; args.updateDst = argv[i + 2]; args.updatePid = (DWORD)_wtoi(argv[i + 3]);
            i += 3;
        }
        else if (a == L"--hello-skew" && i + 1 < argc) SetHelloSkew((float)_wtof(argv[++i]));
        else if (a == L"--hello-look" && i + 3 < argc) {
            float t = (float)_wtof(argv[i + 1]), l = (float)_wtof(argv[i + 2]), y = (float)_wtof(argv[i + 3]);
            i += 3;
            SetHelloLook(t, l, y);
        }
        else if (a == L"--desktop-icons" && i + 2 < argc) { args.iconMode = argv[++i]; args.iconFile = argv[++i]; }
        else if (a == L"--system-lockscreen" && i + 1 < argc) args.systemLock = argv[++i];
        else if (a == L"--no-exclude") g.excludeFromCapture = false;
        else if (a == L"--watchdog" && i + 1 < argc) { args.watchdog = true; args.watchPid = (DWORD)_wtoi(argv[++i]); }
        else if (a == L"--snapshot" && i + 1 < argc) args.snapshot = argv[++i];
        else if (a == L"--snapshot-delay" && i + 1 < argc) args.snapshotDelay = _wtof(argv[++i]);
        else if (a == L"--exit-after-snapshot") args.exitAfterSnapshot = true;
        else if (a == L"--quit-after" && i + 1 < argc) args.quitAfter = _wtof(argv[++i]);
        else if (a == L"--open" && i + 1 < argc) args.openFeature = argv[++i];
        else if (a == L"--type" && i + 1 < argc) args.typeText = argv[++i];
        else if (a == L"--island-demo" && i + 1 < argc) args.islandDemo = argv[++i];
        else if (a == L"--ai-demo" && i + 1 < argc) {
            args.aiDemo = argv[++i];
            if (i + 1 < argc && wcsncmp(argv[i + 1], L"--", 2) != 0) args.aiText = argv[++i];
        }
        else if (a == L"--ai-option" && i + 1 < argc) args.aiOption = argv[++i];
        else if (a == L"--set" && i + 1 < argc) {
            std::wstring kv = argv[++i];
            size_t eq = kv.find(L'=');
            if (eq != std::wstring::npos) args.sets.push_back({kv.substr(0, eq), (float)_wtof(kv.c_str() + eq + 1)});
        }
    }
    LocalFree(argv);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g.inst = inst;
    ParseArgs();
    InitGlobals();
    if (args.watchdog) return RunWatchdog(args.watchPid);
    if (!args.systemLock.empty()) return sys::RunSystemLockScreen(args.systemLock);
    if (!args.iconMode.empty()) return desk::IconTool(args.iconMode, args.iconFile);
    if (!args.helloPng.empty()) return HelloPng(args.helloPng) ? 0 : 1;
    if (!args.updateSrc.empty()) return ApplyUpdate(args.updateSrc, args.updateDst, args.updatePid);
    if (!args.headlessScript.empty()) {
        // Offscreen tests: no window appears, nothing takes the focus, Windows is not changed.
        if (!gfx.init() || !glass.init()) return 4;
        glassParams.load();
        WNDCLASSEXW hc{sizeof(hc)};
        hc.lpfnWndProc = [](HWND h, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_Q_CALL) {   // results of background work (icons, app list)
                auto* f = (std::function<void()>*)lp;
                if (f) { (*f)(); delete f; }
                return 0;
            }
            return DefWindowProcW(h, msg, wp, lp);
        };
        hc.hInstance = inst; hc.lpszClassName = L"QuasarOSHeadless";
        RegisterClassExW(&hc);
        g.mainWnd = CreateWindowExW(WS_EX_TOOLWINDOW, hc.lpszClassName, L"QuasarOS headless", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
        std::wstring bg = args.headlessBackground.empty() ? sys::QuasarWallpaperFile() : args.headlessBackground;
        int rc = RunHeadless(args.headlessScript, args.headlessOut, bg);
        // Nothing to clean up that matters; skip teardown of half-used objects.
        TerminateProcess(GetCurrentProcess(), (UINT)rc);
        return rc;
    }
    if (args.helloTest > 0) {
        HelloStart();
        Sleep((DWORD)(args.helloTest * 1000));
        HelloFinish(true);
        return 0;
    }
    if (args.bootPictureTest > 0) {
        BootSplashStart();
        Sleep((DWORD)(args.bootPictureTest * 1000));
        BootSplashStop();
        return 0;
    }

    // One shell instance at a time. The settings window opens inside a running shell.
    HANDLE mutex = nullptr;
    if (args.lab) {
        if (HWND other = FindWindowW(L"QuasarOSMain", nullptr)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, WM_Q_OPENSETTINGS, 0, 0);
            return 0;
        }
    } else if (args.aiDemo.empty() && args.islandDemo.empty()) {   // developer demos run next to a normal QuasarOS
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\QuasarOS.Shell");
        if (GetLastError() == ERROR_ALREADY_EXISTS) { Log(L"already running"); return 0; }
    }
    Log(L"QuasarOS start (lab=%d test=%d scale=%.2f dark=%d)", args.lab, g.testMode, g.scale, g.dark);

    // At sign-in: the "Booting QuasarOS" screen covers Windows starting up (no graphics driver needed).
    if (args.autostart && !args.lab) HelloStart();
    auto fail = [&](const wchar_t* de, const wchar_t* en) {
        if (args.autostart && !args.lab) HelloFinish(true);   // the boot screen must not cover the message
        MessageBoxW(nullptr, T(de, en), L"QuasarOS", MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
        return 1;
    };
    if (!gfx.init()) return fail(L"Direct3D 11 konnte nicht gestartet werden.", L"Direct3D 11 could not be started.");
    if (!glass.init()) return fail(L"Der Glas-Shader konnte nicht kompiliert werden.", L"The glass shader could not be compiled.");
    glassParams.load();
    for (auto& [k, v] : args.sets)
        if (!glassParams.set(k, v)) Log(L"unknown --set %s", k.c_str());
    Log(L"graphics ready");

    // At sign-in QuasarOS can start before Explorer: wait for the taskbar (which also means the
    // wallpaper and desktop are set up), so nothing of ours is undone by Explorer starting late.
    // Graphics and the app list start up meanwhile.
    if (args.autostart) {
        double t0 = NowSeconds();
        bool waited = false;
        while (!FindWindowW(L"Shell_TrayWnd", nullptr) && NowSeconds() - t0 < 60) { Sleep(100); waited = true; }
        if (waited) Sleep(1200);
        Log(L"autostart: waited %.1f s for Explorer", NowSeconds() - t0);
    }

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = MainProc; wc.hInstance = inst; wc.lpszClassName = L"QuasarOSMain";
    RegisterClassExW(&wc);
    g.mainWnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"QuasarOS", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    // Dateien reports copy progress with WM_COPYDATA; allow it even if the integrity levels differ.
    ChangeWindowMessageFilterEx(g.mainWnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    // QuasarOS shows in screenshots and recordings unless the user turned it off (capture.h).
    if (g.excludeFromCapture) g.excludeFromCapture = SettingI(L"captureVisible", 1) == 0;
    capture.setMasked(!g.excludeFromCapture);
    if (!capture.start(g.mainWnd)) Log(L"capture start failed");
    // Wait briefly for the first frame so the glass has something to show.
    for (int i = 0; i < 40 && !capture.ready(); ++i) Sleep(25);

    if (args.lab) g.autostart = AutostartEnabled();   // the settings page shows the cached value
    bool ok = !args.aiDemo.empty() ? AiDemoStart(args.aiDemo, args.aiText, args.aiOption)
            : !args.islandDemo.empty() ? IslandDemo(args.islandDemo) : args.lab ? RunLab() : StartShell();
    if (args.autostart && !args.lab) {
        shell.frame();   // real menu bar and Dock are drawn before the boot screen fades out
        HelloFinish(false);
    }
    HangWatchStart();   // only after startup: driver start-up at sign-in is slow, not a hang
    if (args.lab && !args.settingsPage.empty()) OpenSettings(args.settingsPage);
    if (!ok) {
        // Nothing was changed in Windows yet; end instead of staying as an invisible process.
        Log(L"startup failed");
        if (!args.lab) StopShell();
        capture.stop();
        if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
        gfx.wic.Reset();   // COM object: release before CoUninitialize
        CoUninitialize();
        return 1;
    }
    if (!args.snapshot.empty()) SetTimer(g.mainWnd, kSnapTimer, (UINT)(args.snapshotDelay * 1000), nullptr);
    if (args.quitAfter > 0) SetTimer(g.mainWnd, kQuitTimer, (UINT)(args.quitAfter * 1000), nullptr);
    if (!args.openFeature.empty()) SetTimer(g.mainWnd, kOpenTimer, 800, nullptr);

    MSG msg;
    bool running = true;
    double nextFrame = 0;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;
        HangBeat();
        // Power saving mode: animations at about 30 frames a second instead of the display rate.
        double now = NowSeconds();
        if (g.powerSave && now < nextFrame) {
            MsgWaitForMultipleObjectsEx(0, nullptr, (DWORD)std::max(1.0, (nextFrame - now) * 1000.0), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        bool more = shell.frame();
        nextFrame = NowSeconds() + 1.0 / 30.0;
        if (more) { if (!g.powerSave) DwmFlush(); }
        else MsgWaitForMultipleObjectsEx(0, nullptr, shell.waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    if (!args.lab) StopShell();
    capture.stop();
    Log(L"QuasarOS exit");
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    if (g.restartRequested && !args.lab) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    gfx.wic.Reset();   // COM object: release before CoUninitialize (crashed in ~Gfx at exit)
    CoUninitialize();
    return 0;
}
