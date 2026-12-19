// QuasarOS - shared helpers.
#include "common.h"
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <psapi.h>
#include <thread>

namespace q {

Globals g;

static CRITICAL_SECTION* LogLock() {
    static CRITICAL_SECTION cs;
    static bool init = false;
    if (!init) { InitializeCriticalSection(&cs); init = true; }
    return &cs;
}

std::recursive_mutex& BackupMutex() {
    static std::recursive_mutex m;
    return m;
}

void Log(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringW(buf);
    OutputDebugStringW(L"\n");
    if (g.dataDir.empty()) return;
    EnterCriticalSection(LogLock());
    std::wstring path = g.dataDir + L"\\quasaros.log";
    // Keep the log small: above 2 MB the old part moves to quasaros.old.log.
    static int checks = 0;
    if (checks++ % 200 == 0) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 2u * 1024 * 1024))
            MoveFileExW(path.c_str(), (g.dataDir + L"\\quasaros.old.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a, ccs=UTF-8") == 0 && f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fwprintf(f, L"%02d:%02d:%02d.%03d %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
        fclose(f);
    }
    LeaveCriticalSection(LogLock());
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string a(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), a.data(), n, nullptr, nullptr);
    return a;
}

std::wstring ToLower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// ---- KeyFile ------------------------------------------------------------
bool KeyFile::load(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream ss; ss << in.rdbuf();
    std::wstring text = Utf8ToWide(ss.str());
    std::wstringstream ws(text);
    std::wstring line;
    while (std::getline(ws, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return true;
}

bool KeyFile::save(const std::wstring& path) const {
    std::wstring text;
    for (auto& [k, v] : kv) text += k + L"=" + v + L"\n";
    std::string u = WideToUtf8(text);
    // Write a temporary file and replace the old one in one step, so a crash or a second writer
    // never leaves a half-written file behind.
    std::wstring tmp = path + L".tmp" + std::to_wstring(GetCurrentThreadId());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(u.data(), (std::streamsize)u.size());
        if (!out) { out.close(); DeleteFileW(tmp.c_str()); return false; }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::wstring KeyFile::get(const std::wstring& k, const std::wstring& def) const {
    auto it = kv.find(k);
    return it == kv.end() ? def : it->second;
}
float KeyFile::getf(const std::wstring& k, float def) const {
    auto it = kv.find(k);
    if (it == kv.end()) return def;
    return (float)_wtof(it->second.c_str());
}
int KeyFile::geti(const std::wstring& k, int def) const {
    auto it = kv.find(k);
    if (it == kv.end()) return def;
    return _wtoi(it->second.c_str());
}
void KeyFile::set(const std::wstring& k, const std::wstring& v) { kv[k] = v; }
void KeyFile::setf(const std::wstring& k, float v) {
    wchar_t b[64]; swprintf_s(b, L"%.4f", v); kv[k] = b;
}
void KeyFile::seti(const std::wstring& k, int v) { kv[k] = std::to_wstring(v); }

// ---- Accent colours, threads, settings ------------------------------------
uint32_t AccentRgb(int i, bool dark) {
    static const uint32_t light[kAccentCount] = {0x007AFF, 0xAF52DE, 0xFF2D55, 0xFF3B30, 0xFF9500, 0xFFCC00, 0x28CD41, 0x8E8E93};
    static const uint32_t darkc[kAccentCount] = {0x0A84FF, 0xBF5AF2, 0xFF375F, 0xFF453A, 0xFF9F0A, 0xFFD60A, 0x32D74B, 0x98989D};
    i = std::clamp(i, 0, kAccentCount - 1);
    return dark ? darkc[i] : light[i];
}

void PostToMain(std::function<void()> f) {
    auto* p = new std::function<void()>(std::move(f));
    if (!g.mainWnd || !PostMessageW(g.mainWnd, WM_Q_CALL, 0, (LPARAM)p)) delete p;
}

static bool ThreadHasVisibleWindows() {
    bool any = false;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM p) -> BOOL {
        if (IsWindowVisible(h)) { *(bool*)p = true; return FALSE; }
        return TRUE;
    }, (LPARAM)&any);
    return any;
}

void RunInBackground(std::function<void()> f, bool sta) {
    std::thread([f = std::move(f), sta] {
        if (sta) OleInitialize(nullptr);
        else CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        f();
        if (sta) {
            // Shell dialogs (property sheets, progress) may live on this thread: keep pumping.
            double start = NowSeconds();
            MSG m;
            for (;;) {
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    HWND top = m.hwnd ? GetAncestor(m.hwnd, GA_ROOT) : nullptr;
                    if (top && IsDialogMessageW(top, &m)) continue;
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                if (NowSeconds() - start > 2.0 && !ThreadHasVisibleWindows()) break;
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
            }
            OleUninitialize();
        } else {
            CoUninitialize();
        }
    }).detach();
}

std::wstring SettingsPath() { return g.dataDir + L"\\settings.ini"; }

int SettingI(const wchar_t* key, int def) {
    KeyFile k;
    k.load(SettingsPath());
    return k.geti(key, def);
}

void SetSettingI(const wchar_t* key, int v) {
    KeyFile k;
    k.load(SettingsPath());
    k.seti(key, v);
    k.save(SettingsPath());
}

std::wstring SettingS(const wchar_t* key, const std::wstring& def) {
    KeyFile k;
    k.load(SettingsPath());
    return k.get(key, def);
}

void SetSettingS(const wchar_t* key, const std::wstring& v) {
    KeyFile k;
    k.load(SettingsPath());
    k.set(key, v);
    k.save(SettingsPath());
}

// ---- Misc ---------------------------------------------------------------
double NowSeconds() {
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

bool IsDarkModeSystem() {
    DWORD v = 1, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS) return false;
    return v == 0;
}

bool IsWindowCloaked(HWND h) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) return cloaked != 0;
    return false;
}

std::wstring GetWindowExePath(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return L"";
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return L"";
    wchar_t buf[MAX_PATH * 2]; DWORD n = MAX_PATH * 2;
    std::wstring r;
    if (QueryFullProcessImageNameW(p, 0, buf, &n)) r.assign(buf, n);
    CloseHandle(p);
    return r;
}

std::wstring GetWindowTitle(HWND h) {
    wchar_t buf[512];
    int n = GetWindowTextW(h, buf, 512);
    return std::wstring(buf, n > 0 ? n : 0);
}

std::wstring FileDisplayName(const std::wstring& path) {
    // Prefer the version resource "FileDescription"; fall back to the file name.
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz) {
        std::vector<BYTE> data(sz);
        if (GetFileVersionInfoW(path.c_str(), 0, sz, data.data())) {
            struct LangCp { WORD lang, cp; } *tr = nullptr;
            UINT trLen = 0;
            if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &trLen) && trLen >= sizeof(LangCp)) {
                wchar_t key[128];
                swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr[0].lang, tr[0].cp);
                wchar_t* val = nullptr; UINT vl = 0;
                if (VerQueryValueW(data.data(), key, (void**)&val, &vl) && vl > 1 && val && *val) {
                    std::wstring s(val);
                    while (!s.empty() && (s.back() == L' ')) s.pop_back();
                    if (!s.empty()) return s;
                }
            }
        }
    }
    std::wstring name = PathFindFileNameW(path.c_str());
    size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos) name = name.substr(0, dot);
    return name;
}

} // namespace q
