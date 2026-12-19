// QuasarOS - macOS desktop context menu.
//
// The mouse hook swallows right clicks on the desktop and posts WM_Q_DESKMENU. A worker thread
// then asks UI Automation which icon is under the pointer and talks to Explorer's desktop view
// (IFolderView, the documented way to work with desktop icons) to select it and read the view
// state. The menu itself is a QuasarOS glass menu; every action uses the normal Windows shell
// APIs (recycle bin with undo, property sheets, "Open with", clipboard).
// Alt + right click shows the Windows menu.
#include "shell.h"
#include "popup.h"
#include <uiautomation.h>
#include <exdisp.h>
#include <propkey.h>
#include <shobjidl.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <atomic>

#pragma comment(lib, "uuid.lib")

namespace q {

// ---- Worker thread ------------------------------------------------------------
struct DeskCtx {
    ComPtr<IUIAutomation> ua;
    ComPtr<IUIAutomationCacheRequest> cr;
    ComPtr<IShellView> sv;
    ComPtr<IFolderView> fv;
    ComPtr<IFolderView2> fv2;
    ComPtr<IShellFolder> folder;
    HWND defView = nullptr, listView = nullptr;

    bool ensureView() {
        if (fv) {
            int n = 0;
            if (SUCCEEDED(fv->ItemCount(SVGIO_ALLVIEW, &n)) && IsWindow(defView)) return true;
            sv.Reset(); fv.Reset(); fv2.Reset(); folder.Reset();
        }
        ComPtr<IShellWindows> sw;
        if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&sw)))) return false;
        VARIANT loc;
        VariantInit(&loc);
        loc.vt = VT_I4;
        loc.lVal = CSIDL_DESKTOP;
        VARIANT empty;
        VariantInit(&empty);
        long hw = 0;
        ComPtr<IDispatch> disp;
        if (FAILED(sw->FindWindowSW(&loc, &empty, SWC_DESKTOP, &hw, SWFO_NEEDDISPATCH, &disp)) || !disp) return false;
        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> browser;
        if (FAILED(disp.As(&sp)) || FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser)))) return false;
        if (FAILED(browser->QueryActiveShellView(&sv)) || !sv) return false;
        if (FAILED(sv.As(&fv))) { sv.Reset(); return false; }
        sv.As(&fv2);   // optional (sorting, icon size)
        fv->GetFolder(IID_PPV_ARGS(&folder));
        sv->GetWindow(&defView);
        listView = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
        return folder != nullptr;
    }

    bool ensureUia() {
        if (ua) return true;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ua)))) return false;
        ComPtr<IUIAutomation2> u2;
        if (SUCCEEDED(ua.As(&u2))) { u2->put_ConnectionTimeout(1000); u2->put_TransactionTimeout(1000); }
        ua->CreateCacheRequest(&cr);
        cr->AddProperty(UIA_ControlTypePropertyId);
        cr->AddProperty(UIA_NamePropertyId);
        return true;
    }

    std::wstring displayName(PCUITEMID_CHILD child) {
        STRRET sr{};
        if (FAILED(folder->GetDisplayNameOf(child, SHGDN_NORMAL, &sr))) return L"";
        PWSTR s = nullptr;
        std::wstring r;
        if (SUCCEEDED(StrRetToStrW(&sr, child, &s)) && s) { r = s; CoTaskMemFree(s); }
        return r;
    }

    bool same(PCUITEMID_CHILD a, PCUITEMID_CHILD b) {
        return folder && (short)HRESULT_CODE(folder->CompareIDs(0, a, b)) == 0;
    }

    // Child IDs of the current selection (caller frees with CoTaskMemFree).
    std::vector<PITEMID_CHILD> selection() {
        std::vector<PITEMID_CHILD> out;
        ComPtr<IEnumIDList> en;
        if (FAILED(fv->Items(SVGIO_SELECTION, IID_PPV_ARGS(&en))) || !en) return out;
        PITEMID_CHILD c = nullptr;
        while (en->Next(1, &c, nullptr) == S_OK) out.push_back(c);
        return out;
    }
};

class DeskWorker {
public:
    void run(std::function<void(DeskCtx&)> job) {
        {
            std::lock_guard<std::mutex> l(mx_);
            if (!started_) {
                started_ = true;
                std::thread([this] { threadMain(); }).detach();
            }
            q_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

private:
    void threadMain() {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS desktop");
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DeskCtx ctx;
        for (;;) {
            std::function<void(DeskCtx&)> job;
            {
                std::unique_lock<std::mutex> l(mx_);
                cv_.wait(l, [this] { return !q_.empty(); });
                job = std::move(q_.front());
                q_.pop_front();
            }
            job(ctx);
        }
    }
    std::mutex mx_;
    std::condition_variable cv_;
    std::deque<std::function<void(DeskCtx&)>> q_;
    bool started_ = false;
};

static DeskWorker g_worker;

// ---- Data collected for one menu ------------------------------------------------
struct DeskItem {
    std::wstring name, parsing;
    SFGAOF attrs = 0;
    PIDLIST_ABSOLUTE abs = nullptr;   // relative to the desktop root = absolute
    bool isFile() const { return (attrs & SFGAO_FILESYSTEM) && !(attrs & SFGAO_FOLDER); }
};

struct DeskInfo {
    POINT pt{};
    bool ok = false;
    bool onItem = false;
    std::vector<DeskItem> sel;
    bool hasFv2 = false;
    UINT iconSize = 48;
    bool iconsVisible = true;
    bool autoArrange = false;
    int sortCol = -1;                 // 0 name, 1 kind, 2 date, 3 size
    struct Handler { std::wstring ui, name; };
    std::vector<Handler> openWith;
    ~DeskInfo() {
        for (auto& i : sel) if (i.abs) CoTaskMemFree(i.abs);
    }
};

static const PROPERTYKEY* SortKey(int col) {
    switch (col) {
    case 0: return &PKEY_ItemNameDisplay;
    case 1: return &PKEY_ItemTypeText;
    case 2: return &PKEY_DateModified;
    case 3: return &PKEY_Size;
    default: return nullptr;
    }
}

static std::wstring DesktopPath() {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p))) { r = p; CoTaskMemFree(p); }
    return r;
}

static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// "Name", "Name 2", "Name 3", ... (macOS numbering)
static std::wstring UniquePath(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext) {
    std::wstring p = dir + L"\\" + stem + ext;
    for (int i = 2; Exists(p) && i < 1000; ++i) p = dir + L"\\" + stem + L" " + std::to_wstring(i) + ext;
    return p;
}

static ComPtr<IShellItemArray> ItemArray(const std::vector<DeskItem>& sel) {
    std::vector<PCIDLIST_ABSOLUTE> ids;
    for (auto& i : sel) if (i.abs) ids.push_back(i.abs);
    ComPtr<IShellItemArray> arr;
    if (!ids.empty()) SHCreateShellItemArrayFromIDLists((UINT)ids.size(), ids.data(), &arr);
    return arr;
}

// Shows the normal Windows menu at the point (injected clicks pass the hook).
static void ShowWindowsMenu(POINT pt) {
    SetCursorPos(pt.x, pt.y);
    INPUT in[2]{};
    in[0].type = INPUT_MOUSE; in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    in[1].type = INPUT_MOUSE; in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    SendInput(2, in, sizeof(INPUT));
}

// ---- Desktop operations ---------------------------------------------------------
namespace desk {

void SetIconSize(int px) {
    g_worker.run([px](DeskCtx& c) {
        if (!c.ensureView() || !c.fv2) return;
        HRESULT hr = c.fv2->SetViewModeAndIconSize(FVM_ICON, px);
        Log(L"desktop icon size %d: 0x%08X", px, hr);
    });
}

void SetIconsVisible(bool on) {
    g_worker.run([on](DeskCtx& c) {
        if (!c.ensureView() || !c.fv2) return;
        HRESULT hr = c.fv2->SetCurrentFolderFlags(FWF_NOICONS, on ? 0 : FWF_NOICONS);
        Log(L"desktop icons %d: 0x%08X", on, hr);
    });
}

// ---- Icon positions ----------------------------------------------------------------
// Reserving or freeing screen space (menu bar, Dock) makes Explorer re-arrange the desktop
// icons. Their positions are saved before such a change and put back afterwards, so the
// desktop stays exactly as the user arranged it.
struct IconPos { std::vector<BYTE> id; POINT pt; };
static std::vector<IconPos> g_icons;
static std::mutex g_iconsMx;

static bool WaitFlag(std::shared_ptr<std::atomic<bool>> f, int ms) {
    for (int i = 0; i < ms / 10 && !*f; ++i) Sleep(10);
    return *f;
}

bool SaveIconPositions(int waitMs) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    g_worker.run([done](DeskCtx& c) {
        std::vector<IconPos> v;
        ComPtr<IEnumIDList> en;
        if (c.ensureView() && SUCCEEDED(c.fv->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&en))) && en) {
            PITEMID_CHILD ch = nullptr;
            while (en->Next(1, &ch, nullptr) == S_OK) {
                POINT p{};
                if (SUCCEEDED(c.fv->GetItemPosition(ch, &p))) {
                    UINT sz = ILGetSize((PCUIDLIST_RELATIVE)ch);
                    IconPos ip;
                    ip.id.assign((BYTE*)ch, (BYTE*)ch + sz);
                    ip.pt = p;
                    v.push_back(std::move(ip));
                }
                CoTaskMemFree(ch);
            }
        }
        if (!v.empty()) {
            std::lock_guard<std::mutex> l(g_iconsMx);
            g_icons = std::move(v);
        }
        Log(L"desktop icons saved: %d", (int)g_icons.size());
        *done = true;
    });
    return WaitFlag(done, waitMs);
}

bool RestoreIconPositions(int waitMs) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    g_worker.run([done](DeskCtx& c) {
        std::vector<IconPos> v;
        {
            std::lock_guard<std::mutex> l(g_iconsMx);
            v = g_icons;
        }
        DWORD fl = 0;
        if (!v.empty() && c.ensureView() && !(c.fv2 && SUCCEEDED(c.fv2->GetCurrentFolderFlags(&fl)) && (fl & FWF_AUTOARRANGE))) {
            std::vector<PCUITEMID_CHILD> ids;
            std::vector<POINT> pts;
            for (auto& ip : v) { ids.push_back((PCUITEMID_CHILD)ip.id.data()); pts.push_back(ip.pt); }
            HRESULT hr = c.fv->SelectAndPositionItems((UINT)ids.size(), ids.data(), pts.data(), SVSI_POSITIONITEM);
            Log(L"desktop icons put back: %d (0x%08X)", (int)ids.size(), hr);
        }
        *done = true;
    });
    return WaitFlag(done, waitMs);
}

// Developer tool: "dump" writes name<TAB>x<TAB>y lines; "arrange" reads them and moves the icons.
int IconTool(const std::wstring& mode, const std::wstring& file) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int rc = 1;
    {
        DeskCtx c;
        if (c.ensureView()) {
            POINT sp{};
            c.fv->GetSpacing(&sp);
            if (mode == L"dump") {
                std::wstring out = L"#spacing\t" + std::to_wstring(sp.x) + L"\t" + std::to_wstring(sp.y) + L"\n";
                ComPtr<IEnumIDList> en;
                if (SUCCEEDED(c.fv->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&en))) && en) {
                    PITEMID_CHILD ch = nullptr;
                    while (en->Next(1, &ch, nullptr) == S_OK) {
                        POINT p{};
                        c.fv->GetItemPosition(ch, &p);
                        out += c.displayName(ch) + L"\t" + std::to_wstring(p.x) + L"\t" + std::to_wstring(p.y) + L"\n";
                        CoTaskMemFree(ch);
                    }
                }
                std::string u = WideToUtf8(out);
                FILE* f = nullptr;
                if (!_wfopen_s(&f, file.c_str(), L"wb") && f) { fwrite(u.data(), 1, u.size(), f); fclose(f); rc = 0; }
            } else if (mode == L"arrange") {
                FILE* f = nullptr;
                std::string u;
                if (!_wfopen_s(&f, file.c_str(), L"rb") && f) {
                    char buf[4096];
                    size_t n;
                    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) u.append(buf, n);
                    fclose(f);
                }
                std::map<std::wstring, POINT> want;
                std::wstring text = Utf8ToWide(u);
                size_t pos = 0;
                while (pos < text.size()) {
                    size_t e = text.find(L'\n', pos);
                    std::wstring line = text.substr(pos, e == std::wstring::npos ? std::wstring::npos : e - pos);
                    pos = e == std::wstring::npos ? text.size() : e + 1;
                    if (!line.empty() && line.back() == L'\r') line.pop_back();
                    size_t t1 = line.find(L'\t'), t2 = line.rfind(L'\t');
                    if (line.empty() || line[0] == L'#' || t1 == std::wstring::npos || t1 == t2) continue;
                    want[line.substr(0, t1)] = POINT{_wtoi(line.c_str() + t1 + 1), _wtoi(line.c_str() + t2 + 1)};
                }
                std::vector<PITEMID_CHILD> ids;
                std::vector<POINT> pts;
                ComPtr<IEnumIDList> en;
                if (SUCCEEDED(c.fv->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&en))) && en) {
                    PITEMID_CHILD ch = nullptr;
                    while (en->Next(1, &ch, nullptr) == S_OK) {
                        auto it = want.find(c.displayName(ch));
                        if (it != want.end()) { ids.push_back(ch); pts.push_back(it->second); }
                        else CoTaskMemFree(ch);
                    }
                }
                if (!ids.empty()) {
                    std::vector<PCUITEMID_CHILD> cids(ids.begin(), ids.end());
                    HRESULT hr = c.fv->SelectAndPositionItems((UINT)cids.size(), cids.data(), pts.data(), SVSI_POSITIONITEM);
                    Log(L"desktop arrange: %d of %d icons (0x%08X)", (int)ids.size(), (int)want.size(), hr);
                    rc = SUCCEEDED(hr) ? 0 : 2;
                }
                for (auto* p : ids) CoTaskMemFree(p);
            }
        }
    }
    CoUninitialize();
    return rc;
}

void QueryState(std::function<void(int iconSize, bool visible, bool ok)> cb) {
    g_worker.run([cb](DeskCtx& c) {
        int size = 48;
        bool vis = true, ok = false;
        if (c.ensureView() && c.fv2) {
            FOLDERVIEWMODE m{};
            int sz = 48;
            DWORD fl = 0;
            if (SUCCEEDED(c.fv2->GetViewModeAndIconSize(&m, &sz))) { size = sz; ok = true; }
            if (SUCCEEDED(c.fv2->GetCurrentFolderFlags(&fl))) vis = !(fl & FWF_NOICONS);
        }
        PostToMain([cb, size, vis, ok] { cb(size, vis, ok); });
    });
}

static void Sort(int col, bool keepSorted) {
    g_worker.run([col, keepSorted](DeskCtx& c) {
        if (!c.ensureView() || !c.fv2) return;
        if (col < 0) { c.fv2->SetCurrentFolderFlags(FWF_AUTOARRANGE, 0); return; }
        if (keepSorted) c.fv2->SetCurrentFolderFlags(FWF_AUTOARRANGE, FWF_AUTOARRANGE);
        SORTCOLUMN sc{*SortKey(col), (col >= 2) ? SORT_DESCENDING : SORT_ASCENDING};
        HRESULT hr = c.fv2->SetSortColumns(&sc, 1);
        Log(L"desktop sort %d (keep %d): 0x%08X", col, keepSorted, hr);
    });
}

static void CleanUp() {
    g_worker.run([](DeskCtx& c) {
        if (!c.ensureView() || !c.fv2) return;
        DWORD fl = 0;
        c.fv2->GetCurrentFolderFlags(&fl);
        if (fl & FWF_SNAPTOGRID) return;   // already on the grid
        // Snapping aligns every icon; switching it off again keeps the user's setting.
        c.fv2->SetCurrentFolderFlags(FWF_SNAPTOGRID, FWF_SNAPTOGRID);
        Sleep(80);
        c.fv2->SetCurrentFolderFlags(FWF_SNAPTOGRID, 0);
    });
}

static void Rename(PIDLIST_ABSOLUTE abs) {
    PIDLIST_ABSOLUTE id = ILClone(abs);
    g_worker.run([id](DeskCtx& c) {
        if (c.ensureView()) {
            if (c.defView) {
                HWND top = GetAncestor(c.defView, GA_ROOT);
                PostToMain([top] { SetForegroundWindow(top); });
                Sleep(60);
            }
            HRESULT hr = c.sv->SelectItem(ILFindLastID(id), SVSI_EDIT | SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_FOCUSED | SVSI_ENSUREVISIBLE);
            Log(L"desktop rename: 0x%08X", hr);
        }
        ILFree(id);
    });
}

static void NewFolder(POINT screenPt) {
    std::wstring dir = DesktopPath();
    if (dir.empty()) return;
    std::wstring path = UniquePath(dir, T(L"Neuer Ordner", L"untitled folder"), L"");
    if (!CreateDirectoryW(path.c_str(), nullptr)) { Log(L"new folder failed %u", GetLastError()); return; }
    SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHW | SHCNF_FLUSH, path.c_str(), nullptr);
    g_worker.run([path, screenPt](DeskCtx& c) {
        if (!c.ensureView()) return;
        PIDLIST_ABSOLUTE abs = nullptr;
        if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &abs, 0, nullptr)) || !abs) return;
        PCUITEMID_CHILD child = ILFindLastID(abs);
        POINT pt = screenPt;
        if (c.listView) ScreenToClient(c.listView, &pt);
        POINT sp{};
        if (SUCCEEDED(c.fv->GetSpacing(&sp))) { pt.x -= sp.x / 2; pt.y -= Si(16); }
        pt.x = std::max(0L, pt.x);
        pt.y = std::max(0L, pt.y);
        // The view learns about the folder asynchronously: wait until it can be placed.
        bool placed = false;
        for (int i = 0; i < 40 && !placed; ++i) {
            placed = SUCCEEDED(c.fv->SelectAndPositionItems(1, &child, &pt,
                                   SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_FOCUSED | SVSI_ENSUREVISIBLE | SVSI_POSITIONITEM));
            if (!placed) Sleep(50);
        }
        if (placed) {
            if (c.defView) {
                HWND top = GetAncestor(c.defView, GA_ROOT);
                PostToMain([top] { SetForegroundWindow(top); });
                Sleep(60);
            }
            c.sv->SelectItem(child, SVSI_EDIT);
        }
        Log(L"new folder %s placed=%d", path.c_str(), placed);
        CoTaskMemFree(abs);
    });
}

} // namespace desk

// ---- Actions on the selection (STA threads with a message loop) ----------------
static void OpenItems(std::shared_ptr<DeskInfo> info) {
    bool files = apps::FilesEnabled();
    RunInBackground([info, files] {
        for (auto& i : info->sel) {
            // Folders open in the QuasarOS file manager.
            if (files && (i.attrs & SFGAO_FOLDER) && (i.attrs & SFGAO_FILESYSTEM) && !(i.attrs & SFGAO_STREAM) && !i.parsing.empty()) {
                apps::OpenInFiles(i.parsing);
                continue;
            }
            SHELLEXECUTEINFOW si{sizeof(si)};
            si.fMask = SEE_MASK_INVOKEIDLIST;
            si.lpIDList = i.abs;
            si.nShow = SW_SHOWNORMAL;
            ShellExecuteExW(&si);
        }
    }, true);
}

static void OpenWith(std::shared_ptr<DeskInfo> info, std::wstring handlerName) {
    RunInBackground([info, handlerName] {
        if (info->sel.empty()) return;
        auto& it = info->sel[0];
        if (handlerName.empty()) {
            OPENASINFO oai{};
            oai.pcszFile = it.parsing.c_str();
            oai.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
            SHOpenWithDialog(nullptr, &oai);
            return;
        }
        std::wstring ext = PathFindExtensionW(it.parsing.c_str());
        ComPtr<IEnumAssocHandlers> en;
        if (FAILED(SHAssocEnumHandlers(ext.c_str(), ASSOC_FILTER_NONE, &en))) return;
        ComPtr<IAssocHandler> h;
        ULONG got = 0;
        while (en->Next(1, &h, &got) == S_OK && got) {
            PWSTR n = nullptr;
            bool match = SUCCEEDED(h->GetName(&n)) && n && handlerName == n;
            if (n) CoTaskMemFree(n);
            if (match) {
                ComPtr<IShellItem> si;
                ComPtr<IDataObject> dobj;
                if (SUCCEEDED(SHCreateItemFromIDList(it.abs, IID_PPV_ARGS(&si))) &&
                    SUCCEEDED(si->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&dobj))))
                    h->Invoke(dobj.Get());
                return;
            }
            h.Reset();
        }
    }, true);
}

static void Trash(std::shared_ptr<DeskInfo> info) {
    RunInBackground([info] {
        ComPtr<IFileOperation> op;
        auto arr = ItemArray(info->sel);
        if (!arr || FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return;
        // Recycle without asking (like the macOS trash); warn if something cannot be recycled.
        op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD);
        op->DeleteItems(arr.Get());
        HRESULT hr = op->PerformOperations();
        Log(L"move to trash: 0x%08X", hr);
    }, true);
}

static void Properties(std::shared_ptr<DeskInfo> info) {
    RunInBackground([info] {
        if (info->sel.size() == 1) {
            SHELLEXECUTEINFOW si{sizeof(si)};
            si.fMask = SEE_MASK_INVOKEIDLIST;
            si.lpVerb = L"properties";
            si.lpIDList = info->sel[0].abs;
            si.nShow = SW_SHOWNORMAL;
            ShellExecuteExW(&si);
            return;
        }
        auto arr = ItemArray(info->sel);
        ComPtr<IDataObject> dobj;
        if (arr && SUCCEEDED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&dobj)))) SHMultiFileProperties(dobj.Get(), 0);
    }, true);
}

static void DesktopProperties() {
    RunInBackground([] {
        std::wstring p = DesktopPath();
        SHELLEXECUTEINFOW si{sizeof(si)};
        si.fMask = SEE_MASK_INVOKEIDLIST;
        si.lpVerb = L"properties";
        si.lpFile = p.c_str();
        si.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&si);
    }, true);
}

static void Duplicate(std::shared_ptr<DeskInfo> info) {
    RunInBackground([info] {
        ComPtr<IFileOperation> op;
        if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return;
        op->SetOperationFlags(FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION | FOFX_ADDUNDORECORD);
        int n = 0;
        for (auto& i : info->sel) {
            if (!(i.attrs & SFGAO_FILESYSTEM) || i.parsing.empty()) continue;
            std::wstring dir = i.parsing.substr(0, i.parsing.find_last_of(L'\\'));
            std::wstring file = PathFindFileNameW(i.parsing.c_str());
            std::wstring stem = file, ext;
            if (!(i.attrs & SFGAO_FOLDER)) {
                size_t dot = file.rfind(L'.');
                if (dot != std::wstring::npos && dot > 0) { stem = file.substr(0, dot); ext = file.substr(dot); }
            }
            std::wstring target = UniquePath(dir, stem + T(L" Kopie", L" copy"), ext);
            ComPtr<IShellItem> src, dst;
            if (FAILED(SHCreateItemFromIDList(i.abs, IID_PPV_ARGS(&src))) ||
                FAILED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&dst))))
                continue;
            op->CopyItem(src.Get(), dst.Get(), PathFindFileNameW(target.c_str()), nullptr);
            ++n;
        }
        if (n) op->PerformOperations();
    }, true);
}

static void MakeAlias(std::shared_ptr<DeskInfo> info) {
    RunInBackground([info] {
        std::wstring dir = DesktopPath();
        for (auto& i : info->sel) {
            ComPtr<IShellLinkW> link;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return;
            link->SetIDList(i.abs);
            ComPtr<IPersistFile> pf;
            if (FAILED(link.As(&pf))) continue;
            std::wstring stem = i.name;
            for (wchar_t& ch : stem) if (wcschr(L"\\/:*?\"<>|", ch)) ch = L'_';
            std::wstring p = UniquePath(dir, stem + L" Alias", L".lnk");
            pf->Save(p.c_str(), TRUE);
        }
    }, true);
}

static void CopyToClipboard(std::shared_ptr<DeskInfo> info) {
    RunInBackground([info] {
        auto arr = ItemArray(info->sel);
        ComPtr<IDataObject> dobj;
        if (!arr || FAILED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&dobj)))) return;
        if (SUCCEEDED(OleSetClipboard(dobj.Get()))) OleFlushClipboard();
    }, true);
}

static void PasteOnDesktop() {
    RunInBackground([] {
        ComPtr<IDataObject> dobj;
        if (FAILED(OleGetClipboard(&dobj)) || !dobj) return;
        DWORD effect = DROPEFFECT_COPY;
        FORMATETC fe{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM sm{};
        if (SUCCEEDED(dobj->GetData(&fe, &sm))) {
            if (auto* d = (DWORD*)GlobalLock(sm.hGlobal)) { effect = *d; GlobalUnlock(sm.hGlobal); }
            ReleaseStgMedium(&sm);
        }
        ComPtr<IShellItemArray> arr;
        ComPtr<IShellItem> dst;
        ComPtr<IFileOperation> op;
        std::wstring dir = DesktopPath();
        if (FAILED(SHCreateShellItemArrayFromDataObject(dobj.Get(), IID_PPV_ARGS(&arr))) ||
            FAILED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&dst))) ||
            FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))))
            return;
        op->SetOperationFlags(FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION | FOFX_ADDUNDORECORD);
        bool move = (effect & DROPEFFECT_MOVE) != 0;
        if (move) op->MoveItems(arr.Get(), dst.Get());
        else op->CopyItems(arr.Get(), dst.Get());
        if (SUCCEEDED(op->PerformOperations()) && move) OleSetClipboard(nullptr);
    }, true);
}

// ---- The menus --------------------------------------------------------------------
static PopupMenu* g_menu = nullptr;

static MenuItem Act(const std::wstring& t, std::function<void()> f, bool disabled = false) {
    MenuItem m;
    m.text = t;
    m.action = std::move(f);
    m.disabled = disabled;
    return m;
}

static std::vector<MenuItem> SortItems(std::shared_ptr<DeskInfo> info, bool keepSorted) {
    const wchar_t* names[4] = {T(L"Name", L"Name"), T(L"Art", L"Kind"), T(L"Änderungsdatum", L"Date Modified"), T(L"Größe", L"Size")};
    std::vector<MenuItem> sub;
    if (keepSorted) {
        MenuItem none = Act(T(L"Keine", L"None"), [] { desk::Sort(-1, false); });
        none.checked = !info->autoArrange;
        sub.push_back(none);
        sub.push_back(MenuItem::Sep());
    }
    for (int i = 0; i < 4; ++i) {
        MenuItem m = Act(names[i], [i, keepSorted] { desk::Sort(i, keepSorted); });
        if (keepSorted) m.checked = info->autoArrange && info->sortCol == i;
        sub.push_back(m);
    }
    return sub;
}

static std::vector<MenuItem> BackgroundMenu(std::shared_ptr<DeskInfo> info) {
    std::vector<MenuItem> m;
    POINT pt = info->pt;
    m.push_back(Act(T(L"Neuer Ordner", L"New Folder"), [pt] { desk::NewFolder(pt); }));
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"Informationen", L"Get Info"), [] { DesktopProperties(); }));
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Objekt einsetzen", L"Paste Item"), [] { PasteOnDesktop(); }));
    }
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"Hintergrundbild ändern …", L"Change Wallpaper…"), [] { OpenSettings(L"wallpaper"); }));
    m.push_back(MenuItem::Sep());
    if (info->hasFv2) {
        MenuItem sortBy = Act(T(L"Sortieren nach", L"Sort By"), nullptr);
        sortBy.sub = SortItems(info, true);
        m.push_back(sortBy);
        m.push_back(Act(T(L"Aufräumen", L"Clean Up"), [] { desk::CleanUp(); }, info->autoArrange));
        MenuItem cleanBy = Act(T(L"Aufräumen nach", L"Clean Up By"), nullptr);
        cleanBy.sub = SortItems(info, false);
        cleanBy.disabled = info->autoArrange;
        m.push_back(cleanBy);
    }
    m.push_back(Act(T(L"Darstellungsoptionen einblenden", L"Show View Options"), [] { OpenSettings(L"desktop"); }));
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"QuasarOS-Einstellungen …", L"QuasarOS Settings…"), [] { OpenSettings(L""); }));
    return m;
}

static bool IsRecycleBin(const DeskItem& i) {
    return ToLower(i.parsing).find(L"645ff040-5081-101b-9f08-00aa002f954e") != std::wstring::npos;
}

static std::vector<MenuItem> ItemMenu(std::shared_ptr<DeskInfo> info) {
    std::vector<MenuItem> m;
    POINT pt = info->pt;
    auto more = Act(T(L"Weitere Optionen …", L"More Options…"), [pt] { ShowWindowsMenu(pt); });
    if (info->sel.size() == 1 && IsRecycleBin(info->sel[0])) {
        m.push_back(Act(T(L"Öffnen", L"Open"), [info] { OpenItems(info); }));
        m.push_back(MenuItem::Sep());
        m.push_back(Act(T(L"Papierkorb entleeren …", L"Empty Trash…"), [] { SHEmptyRecycleBinW(nullptr, nullptr, 0); }));
        m.push_back(MenuItem::Sep());
        m.push_back(more);
        return m;
    }
    bool canDelete = true, canCopy = true, anyFs = false;
    for (auto& i : info->sel) {
        canDelete &= (i.attrs & SFGAO_CANDELETE) != 0;
        canCopy &= (i.attrs & SFGAO_CANCOPY) != 0;
        anyFs |= (i.attrs & SFGAO_FILESYSTEM) != 0;
    }
    bool single = info->sel.size() == 1;
    m.push_back(Act(T(L"Öffnen", L"Open"), [info] { OpenItems(info); }));
    if (single && info->sel[0].isFile()) {
        MenuItem with = Act(T(L"Öffnen mit", L"Open With"), nullptr);
        for (auto& h : info->openWith) with.sub.push_back(Act(h.ui, [info, n = h.name] { OpenWith(info, n); }));
        if (!with.sub.empty()) with.sub.push_back(MenuItem::Sep());
        with.sub.push_back(Act(T(L"Andere …", L"Other…"), [info] { OpenWith(info, L""); }));
        m.push_back(with);
    }
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"In den Papierkorb legen", L"Move to Trash"), [info] { Trash(info); }, !canDelete));
    m.push_back(MenuItem::Sep());
    m.push_back(Act(T(L"Informationen", L"Get Info"), [info] { Properties(info); }));
    if (single)
        m.push_back(Act(T(L"Umbenennen", L"Rename"), [info] { desk::Rename(info->sel[0].abs); },
                        !(info->sel[0].attrs & SFGAO_CANRENAME)));
    m.push_back(Act(T(L"Duplizieren", L"Duplicate"), [info] { Duplicate(info); }, !(canCopy && anyFs)));
    m.push_back(Act(T(L"Alias erzeugen", L"Make Alias"), [info] { MakeAlias(info); }));
    m.push_back(MenuItem::Sep());
    std::wstring n = std::to_wstring(info->sel.size());
    std::wstring copyText = single ? (g.german ? L"„" + info->sel[0].name + L"“ kopieren" : L"Copy “" + info->sel[0].name + L"”")
                                   : (g.german ? n + L" Objekte kopieren" : L"Copy " + n + L" Items");
    m.push_back(Act(copyText, [info] { CopyToClipboard(info); }, !canCopy));
    m.push_back(MenuItem::Sep());
    m.push_back(more);
    return m;
}

static void ShowMenu(std::shared_ptr<DeskInfo> info, bool fromUser) {
    Log(L"desktop menu: view=%d item=%d selected=%d folderview2=%d icon=%u autoarrange=%d sort=%d openwith=%d", info->ok,
        info->onItem, (int)info->sel.size(), info->hasFv2, info->iconSize, info->autoArrange, info->sortCol, (int)info->openWith.size());
    if (!info->ok) {
        if (!fromUser) return;
        Log(L"desktop menu: desktop view unavailable, showing the Windows menu");
        ShowWindowsMenu(info->pt);
        return;
    }
    if (!g_menu) g_menu = new PopupMenu();
    auto items = info->onItem && !info->sel.empty() ? ItemMenu(info) : BackgroundMenu(info);
    g_menu->open(std::move(items), info->pt.x, info->pt.y);
}

// Worker side: what is under the pointer, select it, read the view state.
static void Inspect(DeskCtx& c, std::shared_ptr<DeskInfo> info) {
    if (!c.ensureView()) return;
    info->ok = true;
    info->hasFv2 = c.fv2 != nullptr;
    std::wstring hitName;
    bool uiaOk = false;
    if (c.ensureUia()) {
        ComPtr<IUIAutomationElement> el;
        if (SUCCEEDED(c.ua->ElementFromPointBuildCache(info->pt, c.cr.Get(), &el)) && el) {
            uiaOk = true;
            CONTROLTYPEID ct = 0;
            el->get_CachedControlType(&ct);
            if (ct == UIA_ListItemControlTypeId) {
                BSTR n = nullptr;
                if (SUCCEEDED(el->get_CachedName(&n)) && n) { hitName = n; SysFreeString(n); }
            }
        }
    }
    POINT lp = info->pt;
    if (c.listView) ScreenToClient(c.listView, &lp);
    POINT spacing{};
    c.fv->GetSpacing(&spacing);
    // Find the icon: by name from UI Automation (nearest one if names repeat), else by position.
    PITEMID_CHILD hit = nullptr;
    ComPtr<IEnumIDList> en;
    if ((uiaOk ? !hitName.empty() : true) && SUCCEEDED(c.fv->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&en))) && en) {
        long bestD = LONG_MAX;
        PITEMID_CHILD ch = nullptr;
        while (en->Next(1, &ch, nullptr) == S_OK) {
            POINT ip{};
            bool keep = false;
            if (SUCCEEDED(c.fv->GetItemPosition(ch, &ip))) {
                long dx = lp.x - (ip.x + spacing.x / 2), dy = lp.y - (ip.y + spacing.y / 2);
                long d = dx * dx + dy * dy;
                bool cand = uiaOk ? c.displayName(ch) == hitName
                                  : (lp.x >= ip.x && lp.x < ip.x + spacing.x && lp.y >= ip.y && lp.y < ip.y + spacing.y);
                if (cand && d < bestD) {
                    bestD = d;
                    if (hit) CoTaskMemFree(hit);
                    hit = ch;
                    keep = true;
                }
            }
            if (!keep) CoTaskMemFree(ch);
        }
    }
    if (hit) {
        info->onItem = true;
        auto sel = c.selection();
        bool selected = false;
        for (auto* s : sel) selected |= c.same(s, hit);
        for (auto* s : sel) CoTaskMemFree(s);
        if (!selected) c.sv->SelectItem(hit, SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_FOCUSED);
        sel = c.selection();
        if (sel.empty()) sel.push_back((PITEMID_CHILD)ILClone(hit));
        for (auto* s : sel) {
            DeskItem di;
            di.abs = (PIDLIST_ABSOLUTE)s;   // a desktop child ID is an absolute ID
            ComPtr<IShellItem> si;
            if (SUCCEEDED(SHCreateItemFromIDList(di.abs, IID_PPV_ARGS(&si)))) {
                PWSTR n = nullptr;
                if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &n)) && n) { di.name = n; CoTaskMemFree(n); }
                if (SUCCEEDED(si->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &n)) && n) { di.parsing = n; CoTaskMemFree(n); }
                si->GetAttributes(SFGAO_CANRENAME | SFGAO_CANDELETE | SFGAO_CANCOPY | SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_LINK | SFGAO_STREAM, &di.attrs);
            }
            info->sel.push_back(std::move(di));
        }
        CoTaskMemFree(hit);
        if (info->sel.size() == 1 && info->sel[0].isFile()) {
            std::wstring ext = PathFindExtensionW(info->sel[0].parsing.c_str());
            ComPtr<IEnumAssocHandlers> eh;
            if (!ext.empty() && SUCCEEDED(SHAssocEnumHandlers(ext.c_str(), ASSOC_FILTER_RECOMMENDED, &eh))) {
                ComPtr<IAssocHandler> h;
                ULONG got = 0;
                while (info->openWith.size() < 10 && eh->Next(1, &h, &got) == S_OK && got) {
                    PWSTR ui = nullptr, nm = nullptr;
                    if (SUCCEEDED(h->GetUIName(&ui)) && SUCCEEDED(h->GetName(&nm)) && ui && nm) info->openWith.push_back({ui, nm});
                    if (ui) CoTaskMemFree(ui);
                    if (nm) CoTaskMemFree(nm);
                    h.Reset();
                }
            }
        }
    } else {
        c.sv->SelectItem(nullptr, SVSI_DESELECTOTHERS);
    }
    if (c.fv2) {
        FOLDERVIEWMODE mode{};
        int sz = 48;
        if (SUCCEEDED(c.fv2->GetViewModeAndIconSize(&mode, &sz))) info->iconSize = (UINT)sz;
        DWORD fl = 0;
        if (SUCCEEDED(c.fv2->GetCurrentFolderFlags(&fl))) {
            info->iconsVisible = !(fl & FWF_NOICONS);
            info->autoArrange = (fl & FWF_AUTOARRANGE) != 0;
        }
        SORTCOLUMN sc{};
        if (SUCCEEDED(c.fv2->GetSortColumns(&sc, 1)))
            for (int i = 0; i < 4; ++i)
                if (IsEqualPropertyKey(sc.propkey, *SortKey(i))) info->sortCol = i;
    }
}

void DesktopMenuAt(POINT pt, bool fromUser) {
    CloseAllPopups();
    auto info = std::make_shared<DeskInfo>();
    info->pt = pt;
    g_worker.run([info, fromUser](DeskCtx& c) {
        Inspect(c, info);
        PostToMain([info, fromUser] { ShowMenu(info, fromUser); });
    });
}

} // namespace q
