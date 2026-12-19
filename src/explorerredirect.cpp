// QuasarOS - opens new Explorer windows in the QuasarOS file manager ("Dateien").
// When Explorer shows a new folder window for a normal folder (or "This PC" / "Home"), the window
// is hidden at once, the folder is opened in Dateien and the Explorer window is closed. Special
// places (Recycle Bin, Control Panel, network, libraries without a path) stay in Explorer.
#include "shell.h"
#include <exdisp.h>
#include <set>

namespace q {

static std::set<HWND> g_seen;

enum class Target { Unknown, Folder, ThisPc, Keep };

struct Found {
    Target kind = Target::Unknown;
    std::wstring path;      // folder, or the selected item inside it
};

static std::wstring ParsingName(PCIDLIST_ABSOLUTE pidl) {
    PWSTR s = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_DESKTOPABSOLUTEPARSING, &s)) && s) { r = s; CoTaskMemFree(s); }
    return r;
}

// Looks the window up in the shell's window list (MTA background thread).
static Found Inspect(HWND h) {
    Found f;
    ComPtr<IShellWindows> sw;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&sw)))) return f;
    long n = 0;
    sw->get_Count(&n);
    for (long i = 0; i < n; ++i) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_I4;
        v.lVal = i;
        ComPtr<IDispatch> d;
        if (FAILED(sw->Item(v, &d)) || !d) continue;
        ComPtr<IWebBrowserApp> wb;
        if (FAILED(d.As(&wb))) continue;
        SHANDLE_PTR hw = 0;
        if (FAILED(wb->get_HWND(&hw)) || (HWND)hw != h) continue;
        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> sb;
        ComPtr<IShellView> sv;
        ComPtr<IFolderView> fv;
        ComPtr<IPersistFolder2> pf;
        if (FAILED(wb.As(&sp)) || FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&sb))) ||
            FAILED(sb->QueryActiveShellView(&sv)) || !sv || FAILED(sv.As(&fv)) || FAILED(fv->GetFolder(IID_PPV_ARGS(&pf))))
            return f;   // still navigating
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(pf->GetCurFolder(&pidl)) || !pidl) return f;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD attr = INVALID_FILE_ATTRIBUTES;
        bool gotPath = SHGetPathFromIDListEx(pidl, path, MAX_PATH * 2, GPFIDL_DEFAULT) && path[0];
        if (gotPath) attr = GetFileAttributesW(path);
        if (gotPath && attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            // A .zip or .cab opened as a folder: only Explorer can show its contents.
            f.kind = Target::Keep;
        } else if (gotPath) {
            f.kind = Target::Folder;
            f.path = path;
            // Keep a selection (e.g. "Show in Explorer" / explorer /select,...).
            ComPtr<IEnumIDList> en;
            if (SUCCEEDED(fv->Items(SVGIO_SELECTION, IID_PPV_ARGS(&en))) && en) {
                PITEMID_CHILD c = nullptr;
                if (en->Next(1, &c, nullptr) == S_OK && c) {
                    PIDLIST_ABSOLUTE full = ILCombine(pidl, c);
                    wchar_t sel[MAX_PATH * 2] = {};
                    if (full && SHGetPathFromIDListEx(full, sel, MAX_PATH * 2, GPFIDL_DEFAULT) && sel[0]) f.path = sel;
                    if (full) ILFree(full);
                    CoTaskMemFree(c);
                }
            }
        } else {
            std::wstring pn = ToLower(ParsingName(pidl));
            bool pc = pn.find(L"20d04fe0-3aea-1069-a2d8-08002b30309d") != std::wstring::npos;     // This PC
            bool home = pn.find(L"f874310e-b6b7-47dc-bc84-b9e6b38f5903") != std::wstring::npos;   // Home
            f.kind = (pc || home) ? Target::ThisPc : Target::Keep;
        }
        CoTaskMemFree(pidl);
        return f;
    }
    return f;
}

void ExplorerRedirectOnShow(HWND h) {
    // The class check comes first: this runs for every window shown anywhere (tooltips, menus).
    wchar_t cls[32] = {};
    GetClassNameW(h, cls, 32);
    if (wcscmp(cls, L"CabinetWClass") != 0) return;
    if (!g.shellRunning || !apps::FilesEnabled() || !SettingI(L"filesRedirect", 1)) return;
    if (!g_seen.insert(h).second) return;
    // Hide right away so the Explorer window does not flash; shown again if it stays.
    ShowWindow(h, SW_HIDE);
    RunInBackground([h] {
        Found f;
        for (int i = 0; i < 30 && f.kind == Target::Unknown && IsWindow(h); ++i) {
            f = Inspect(h);
            if (f.kind == Target::Unknown) Sleep(70);
        }
        PostToMain([h, f] {
            if (!IsWindow(h)) return;
            if (f.kind == Target::Folder || f.kind == Target::ThisPc) {
                Log(L"explorer window -> Dateien: %s", f.path.c_str());
                apps::OpenInFiles(f.kind == Target::Folder ? f.path : L"");
                PostMessageW(h, WM_CLOSE, 0, 0);
            } else {
                ShowWindow(h, SW_SHOW);
                apps::ForceForeground(h);
            }
        });
    });
}

void ExplorerRedirectOnDestroy(HWND h) { g_seen.erase(h); }

} // namespace q
