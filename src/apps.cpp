// QuasarOS - installed apps, running windows, launching and activating.
#include "apps.h"
#include "qapps.h"
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>

#pragma comment(lib, "propsys.lib")

namespace q::apps {

static std::vector<AppEntry> g_all;
static bool g_loaded = false;

static std::wstring ExpandKnownFolderPrefix(const std::wstring& p) {
    if (p.size() < 40 || p[0] != L'{') return p;
    size_t close = p.find(L'}');
    if (close == std::wstring::npos) return p;
    GUID id{};
    if (FAILED(CLSIDFromString(p.substr(0, close + 1).c_str(), &id))) return p;
    PWSTR base = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &base))) return p;
    std::wstring r = std::wstring(base) + p.substr(close + 1);
    CoTaskMemFree(base);
    return r;
}

static bool LooksLikeJunk(const std::wstring& name, const std::wstring& parsing) {
    std::wstring n = ToLower(name), p = ToLower(parsing);
    const wchar_t* bad[] = {L"uninstall", L"deinstall", L"readme", L"liesmich", L"release notes", L"documentation",
                            L"help", L"hilfe", L"website", L"license", L"lizenz"};
    for (auto b : bad)
        if (n.find(b) != std::wstring::npos) return true;
    const wchar_t* ext[] = {L".txt", L".html", L".htm", L".url", L".chm", L".pdf", L".rtf", L".ini", L".log"};
    for (auto e : ext)
        if (p.size() > wcslen(e) && p.compare(p.size() - wcslen(e), wcslen(e), e) == 0) return true;
    if (p.rfind(L"http", 0) == 0) return true;
    return false;
}

static std::wstring ItemString(IShellItem2* it, REFPROPERTYKEY k) {
    PWSTR s = nullptr;
    std::wstring r;
    if (SUCCEEDED(it->GetString(k, &s)) && s) { r = s; CoTaskMemFree(s); }
    return r;
}

static std::vector<AppEntry> LoadList();
static bool g_loading = false;

void LoadAllAsync(std::function<void()> done) {
    if (g_loaded || g_loading) return;
    g_loading = true;
    RunInBackground([done] {
        auto list = std::make_shared<std::vector<AppEntry>>(LoadList());
        PostToMain([list, done] {
            g_all = std::move(*list);
            for (auto& e : qapps::Entries()) g_all.push_back(e);
            g_loaded = true;
            g_loading = false;
            Log(L"apps: %d entries", (int)g_all.size());
            if (done) done();
        });
    }, true);
}

bool Loading() { return g_loading; }

const std::vector<AppEntry>& All(bool refresh) {
    if (g_loading) return g_all;   // still loading in the background: what we have so far
    if (g_loaded && !refresh) return g_all;
    g_all = LoadList();
    for (auto& e : qapps::Entries()) g_all.push_back(e);   // the built-in apps
    g_loaded = true;
    Log(L"apps: %d entries", (int)g_all.size());
    return g_all;
}

static std::vector<AppEntry> LoadList() {
    std::vector<AppEntry> g_all;   // local list (same name keeps the code below unchanged)
    ComPtr<IShellItem> folder;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder)))) return g_all;
    ComPtr<IEnumShellItems> en;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en)))) return g_all;
    ComPtr<IShellItem> item;
    std::map<std::wstring, bool> seen;
    while (en->Next(1, &item, nullptr) == S_OK) {
        PWSTR dn = nullptr, pn = nullptr;
        item->GetDisplayName(SIGDN_NORMALDISPLAY, &dn);
        item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &pn);
        if (dn && pn) {
            AppEntry a;
            a.name = dn;
            a.parsing = pn;
            if (!LooksLikeJunk(a.name, a.parsing)) {
                std::wstring expanded = ExpandKnownFolderPrefix(a.parsing);
                bool isPath = expanded.find(L'\\') != std::wstring::npos;
                a.launch = isPath ? expanded : (L"shell:AppsFolder\\" + a.parsing);
                a.iconPath = L"shell:AppsFolder\\" + a.parsing;
                a.key = ToLower(isPath ? expanded : a.parsing);
                if (!seen[a.key]) { seen[a.key] = true; g_all.push_back(a); }
            }
        }
        if (dn) CoTaskMemFree(dn);
        if (pn) CoTaskMemFree(pn);
        item.Reset();
    }
    std::sort(g_all.begin(), g_all.end(), [](const AppEntry& a, const AppEntry& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, a.name.c_str(), -1, b.name.c_str(), -1,
                               nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    return g_all;
}

const AppEntry* ByKey(const std::wstring& key) {
    for (auto& a : All())
        if (a.key == key) return &a;
    return nullptr;
}

std::vector<AppEntry> TaskbarPins() {
    std::vector<AppEntry> out;
    PWSTR rd = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &rd))) return out;
    std::wstring dir = std::wstring(rd) + L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar";
    CoTaskMemFree(rd);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring lnk = dir + L"\\" + fd.cFileName;
        ComPtr<IShellItem2> it;
        if (FAILED(SHCreateItemFromParsingName(lnk.c_str(), nullptr, IID_PPV_ARGS(&it)))) continue;
        std::wstring aumid = ItemString(it.Get(), PKEY_AppUserModel_ID);
        std::wstring target = ItemString(it.Get(), PKEY_Link_TargetParsingPath);
        AppEntry e;
        const AppEntry* known = nullptr;
        if (!aumid.empty()) known = ByKey(ToLower(aumid));
        if (!known && !target.empty()) known = ByKey(ToLower(target));
        if (known) e = *known;
        else {
            std::wstring name = fd.cFileName;
            name = name.substr(0, name.size() - 4);
            e.name = name;
            e.parsing = lnk;
            e.launch = lnk;
            e.iconPath = lnk;
            e.key = ToLower(!aumid.empty() ? aumid : (!target.empty() ? target : lnk));
        }
        bool dup = false;
        for (auto& o : out) dup |= o.key == e.key;
        if (!dup) out.push_back(e);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return out;
}

AppEntry FromWindow(const WinInfo& w) {
    AppEntry e;
    if (const AppEntry* k = ByKey(w.key)) return *k;
    e.key = w.key;
    e.parsing = w.exe;
    e.launch = w.exe;
    e.iconPath = w.exe.empty() ? std::wstring(L"C:\\Windows\\explorer.exe") : w.exe;
    e.name = w.exe.empty() ? w.title : FileDisplayName(w.exe);
    return e;
}

std::wstring KeyForWindow(HWND h, std::wstring* exeOut) {
    std::wstring exe = GetWindowExePath(h);
    if (exeOut) *exeOut = exe;
    ComPtr<IPropertyStore> ps;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(h, IID_PPV_ARGS(&ps)))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &v)) && v.vt == VT_LPWSTR && v.pwszVal && *v.pwszVal) {
            std::wstring id = v.pwszVal;
            PropVariantClear(&v);
            return ToLower(id);
        }
        PropVariantClear(&v);
    }
    // Explorer windows belong to the File Explorer app entry.
    std::wstring le = ToLower(exe);
    if (le.size() >= 15 && le.compare(le.size() - 15, 15, L"quasarfiles.exe") == 0) return L"quasar.files";
    if (le.size() >= 12 && le.compare(le.size() - 12, 12, L"explorer.exe") == 0) return L"microsoft.windows.explorer";
    return le;
}

bool IsSwitchable(HWND h) {
    if (!IsWindowVisible(h) || IsWindowCloaked(h)) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return false;
    if (ex & WS_EX_NOACTIVATE) return false;
    if (GetWindow(h, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return false;
    if (GetWindowTextLengthW(h) == 0) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[64];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
        !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
        return false;
    return true;
}

std::vector<WinInfo> Windows() {
    std::vector<HWND> hs;
    EnumWindows([](HWND h, LPARAM p) -> BOOL { ((std::vector<HWND>*)p)->push_back(h); return TRUE; }, (LPARAM)&hs);
    std::vector<WinInfo> out;
    for (HWND h : hs) {
        if (!IsSwitchable(h)) continue;
        WinInfo w;
        w.hwnd = h;
        w.title = GetWindowTitle(h);
        w.key = KeyForWindow(h, &w.exe);
        w.minimized = IsIconic(h) != 0;
        out.push_back(w);
    }
    return out;
}

void Launch(const AppEntry& a) {
    if (a.launch.rfind(L"quasaros:", 0) == 0) { qapps::Open(a.launch.substr(9)); return; }
    Log(L"launch %s", a.launch.c_str());
    SHELLEXECUTEINFOW si{sizeof(si)};
    si.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
    si.lpVerb = L"open";
    si.lpFile = a.launch.c_str();
    si.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&si);
}

std::wstring FilesExe() {
    std::wstring p = g.exeDir + L"\\QuasarFiles.exe";
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES ? p : L"";
}

bool FilesEnabled() { return !FilesExe().empty() && SettingI(L"filemanager", 1) != 0; }

void OpenInFiles(const std::wstring& path) {
    std::wstring exe = FilesExe();
    if (exe.empty()) { Open(path.empty() ? L"explorer.exe" : path); return; }
    std::wstring args = path.empty() ? L"::pc" : L"\"" + path + L"\"";
    ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
}

void Open(const std::wstring& p) {
    ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ForceForeground(HWND h) {
    if (g.headless) return;   // offscreen tests never take the focus
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    if (SetForegroundWindow(h) && GetForegroundWindow() == h) return;
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD me = GetCurrentThreadId();
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, FALSE);
}

void Activate(HWND h) { ForceForeground(h); }

void ActivateApp(const std::wstring& key) {
    auto ws = Windows();
    std::vector<HWND> mine, minimized;
    for (auto& w : ws)
        if (w.key == key) (w.minimized ? minimized : mine).push_back(w.hwnd);
    if (mine.empty() && !minimized.empty()) { ForceForeground(minimized.front()); return; }
    if (mine.empty()) return;
    // Bring all of the app's windows forward, keeping their order.
    for (auto it = mine.rbegin(); it != mine.rend(); ++it)
        SetWindowPos(*it, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    ForceForeground(mine.front());
}

void CloseApp(const std::wstring& key) {
    for (auto& w : Windows())
        if (w.key == key) PostMessageW(w.hwnd, WM_CLOSE, 0, 0);
}

} // namespace q::apps
