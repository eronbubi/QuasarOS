// QuasarOS - the macOS desktop: QuasarOS draws the files and folders of the desktop itself
// (Explorer's own desktop icons cannot be restyled without loading code into Explorer, which
// QuasarOS never does). The window sits right above Explorer's desktop window and below every
// app window. Mac folders, document pages and thumbnails, the grid starts at the top right,
// selection box and label pill, drag and drop (also with other apps), rename in place, Stacks,
// glass menus. Explorer's icons are hidden while it runs and come back when QuasarOS quits.
// Setting macDesktop=0: Explorer's icons as before.
// DesktopAppy: the same desktop in an app window (search, sort, scrolling); with deskAppy=1 the
// desktop itself stays empty and its files, folders and apps live only in that window. Nothing is
// moved on disk: the files stay in the Desktop folder.
#include "shell.h"
#include "popup.h"
#include "apps.h"
#include "textfield.h"
#include "windowfx.h"
#include "ai.h"
#include "system.h"
#include "iconstyle.h"
#include "quicklook.h"
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <thread>
#include <atomic>
#include <set>

namespace q {

void ShowDesktopWidgetsGallery();                 // widgets.cpp
void DrawDesktopWidgets(ID2D1DeviceContext* dc, float ox, float oy);
bool DesktopWidgetsMouse(int kind, float sx, float sy, int button);   // screen coordinates
bool DesktopWidgetsEditing();
bool DesktopWidgetsKey(UINT vk);
bool DesktopWidgetsChar(wchar_t c);
bool DesktopWidgetsWheel(float sx, float sy, float delta);   // Smart Stacks
void CloseWidgetsGallery();

namespace macdesk {

void ShowAppy();
void ApplySettings();

namespace {

const UINT WM_Q_DESKSCAN = WM_APP + 140;

struct Item {
    std::wstring path, name, ext;
    bool dir = false;
    uint64_t mtime = 0;
    int kind = 0;           // stack kind (see KindOf)
    int col = -1, row = -1;
    bool isStack = false;   // a stack tile (Stacks on)
    int stackKind = 0;
    int stackCount = 0;
};

enum Kind { kFolder, kImage, kScreenshot, kMovie, kPdf, kDocument, kSheet, kPresentation, kArchive, kApp, kOther, kKinds };

std::wstring KindName(int k) {
    switch (k) {
    case kFolder: return T(L"Ordner", L"Folders");
    case kImage: return T(L"Bilder", L"Images");
    case kScreenshot: return T(L"Bildschirmfotos", L"Screenshots");
    case kMovie: return T(L"Filme", L"Movies");
    case kPdf: return L"PDF";
    case kDocument: return T(L"Dokumente", L"Documents");
    case kSheet: return T(L"Tabellen", L"Spreadsheets");
    case kPresentation: return T(L"Präsentationen", L"Presentations");
    case kArchive: return T(L"Archive", L"Archives");
    case kApp: return T(L"Programme", L"Applications");
    default: return T(L"Andere", L"Other");
    }
}

bool In(const std::wstring& e, std::initializer_list<const wchar_t*> l) {
    for (auto* x : l) if (e == x) return true;
    return false;
}

int KindOf(const std::wstring& name, const std::wstring& ext, bool dir) {
    if (dir) return kFolder;
    std::wstring low = ToLower(name);
    if (In(ext, {L"png", L"jpg", L"jpeg", L"gif", L"bmp", L"webp", L"heic", L"tif", L"tiff", L"ico", L"svg"})) {
        if (low.rfind(L"bildschirmfoto", 0) == 0 || low.rfind(L"screenshot", 0) == 0) return kScreenshot;
        return kImage;
    }
    if (In(ext, {L"mp4", L"mov", L"mkv", L"avi", L"wmv", L"webm", L"m4v"})) return kMovie;
    if (ext == L"pdf") return kPdf;
    if (In(ext, {L"doc", L"docx", L"txt", L"rtf", L"md", L"odt", L"pages"})) return kDocument;
    if (In(ext, {L"xls", L"xlsx", L"csv", L"ods", L"numbers"})) return kSheet;
    if (In(ext, {L"ppt", L"pptx", L"odp", L"key"})) return kPresentation;
    if (In(ext, {L"zip", L"rar", L"7z", L"tar", L"gz", L"iso"})) return kArchive;
    if (In(ext, {L"lnk", L"exe", L"url", L"appref-ms", L"msi"})) return kApp;
    return kOther;
}

bool Thumbable(const std::wstring& ext) {
    return In(ext, {L"png", L"jpg", L"jpeg", L"gif", L"bmp", L"webp", L"heic", L"tif", L"tiff", L"mp4", L"mov", L"mkv", L"avi",
                    L"wmv", L"webm", L"m4v", L"pdf"});
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

// A macOS-style folder (own artwork): blue back with a tab, lighter front.
void DrawMacFolder(ID2D1DeviceContext* dc, const D2D1_RECT_F& box) {
    float w = box.right - box.left, h = (box.bottom - box.top) * 0.80f;
    float l = box.left, t = box.top + (box.bottom - box.top - h) / 2 + S(2), r = box.right, b = t + h;
    float rad = w * 0.07f;
    // colours of the style (Customize): blue, graphite, glass or the chosen hue
    int sk = style::Kind_();
    D2D1_COLOR_F back = Hex(0x3E95DE), top = Hex(0x92CFF7), bottom = Hex(0x5FB0EE);
    if (sk == style::kDark) { back = Hex(0x3A3A3E); top = Hex(0x5A5A60); bottom = Hex(0x46464B); }
    else if (sk == style::kClear) { back = Rgba(1, 1, 1, 0.30f); top = Rgba(1, 1, 1, 0.48f); bottom = Rgba(1, 1, 1, 0.30f); }
    else if (sk == style::kTinted) { back = style::HueColor(0.75f, 0.62f); top = style::HueColor(0.45f, 0.95f); bottom = style::HueColor(0.6f, 0.82f); }
    // back and tab
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l + w * 0.02f, t, l + w * 0.42f, t + h * 0.3f), rad, rad), Brush(dc, back));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l + w * 0.02f, t + h * 0.10f, r - w * 0.02f, b), rad, rad), Brush(dc, back));
    // front with a soft gradient
    D2D1_RECT_F fr = D2D1::RectF(l, t + h * 0.22f, r, b);
    ComPtr<ID2D1GradientStopCollection> gs;
    D2D1_GRADIENT_STOP st[2] = {{0, top}, {1, bottom}};
    dc->CreateGradientStopCollection(st, 2, &gs);
    ComPtr<ID2D1LinearGradientBrush> gb;
    if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, fr.top), D2D1::Point2F(0, fr.bottom)), gs.Get(), &gb);
    if (gb) dc->FillRoundedRectangle(D2D1::RoundedRect(fr, rad, rad), gb.Get());
    dc->DrawLine(D2D1::Point2F(fr.left + rad, fr.top + S(0.8f)), D2D1::Point2F(fr.right - rad, fr.top + S(0.8f)), Brush(dc, Rgba(1, 1, 1, 0.55f)), S(1));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(fr, rad, rad), Brush(dc, Rgba(0.1f, 0.35f, 0.6f, 0.25f)), S(0.6f));
}

// Document page with a folded corner and the file type on a coloured label (own artwork).
void DrawPage(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& ext, const std::wstring& path) {
    float w = (r.right - r.left) * 0.74f, h = r.bottom - r.top;
    float l = (r.left + r.right) / 2 - w / 2, t = r.top, fold = w * 0.26f;
    ComPtr<ID2D1PathGeometry> g;
    gfx.d2d->CreatePathGeometry(&g);
    ComPtr<ID2D1GeometrySink> k;
    g->Open(&k);
    k->BeginFigure(D2D1::Point2F(l, t), D2D1_FIGURE_BEGIN_FILLED);
    k->AddLine(D2D1::Point2F(l + w - fold, t));
    k->AddLine(D2D1::Point2F(l + w, t + fold));
    k->AddLine(D2D1::Point2F(l + w, t + h));
    k->AddLine(D2D1::Point2F(l, t + h));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    dc->FillGeometry(g.Get(), Brush(dc, Hex(0xFFFFFF)));
    dc->DrawGeometry(g.Get(), Brush(dc, Rgba(0, 0, 0, 0.16f)), S(0.8f));
    ComPtr<ID2D1PathGeometry> f;
    gfx.d2d->CreatePathGeometry(&f);
    ComPtr<ID2D1GeometrySink> fk;
    f->Open(&fk);
    fk->BeginFigure(D2D1::Point2F(l + w - fold, t), D2D1_FIGURE_BEGIN_FILLED);
    fk->AddLine(D2D1::Point2F(l + w - fold, t + fold));
    fk->AddLine(D2D1::Point2F(l + w, t + fold));
    fk->EndFigure(D2D1_FIGURE_END_CLOSED);
    fk->Close();
    dc->FillGeometry(f.Get(), Brush(dc, Hex(0xE3E3E6)));
    dc->DrawGeometry(f.Get(), Brush(dc, Rgba(0, 0, 0, 0.14f)), S(0.8f));
    // the app that opens it, small in the middle
    float ai = w * 0.46f;
    if (ID2D1Bitmap* b = IconFor(dc, path, (int)ai)) {
        D2D1_RECT_F ir = D2D1::RectF((l + l + w) / 2 - ai / 2, t + h * 0.30f, (l + l + w) / 2 + ai / 2, t + h * 0.30f + ai);
        dc->DrawBitmap(b, ir, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    if (!ext.empty()) {
        std::wstring e = ext.size() > 4 ? ext.substr(0, 4) : ext;
        for (auto& c : e) c = (wchar_t)towupper(c);
        uint32_t col = In(ext, {L"pdf"}) ? 0xE5483D : In(ext, {L"doc", L"docx", L"rtf", L"odt", L"pages"}) ? 0x2B6CDE
                     : In(ext, {L"xls", L"xlsx", L"csv", L"ods", L"numbers"}) ? 0x2E9E4F : In(ext, {L"ppt", L"pptx", L"odp", L"key"}) ? 0xE07A2E
                     : In(ext, {L"zip", L"rar", L"7z", L"tar", L"gz", L"iso"}) ? 0x8E8E93 : 0x7A5AF0;
        auto* fnt = Font(w * 0.17f, Weight::Bold, true);
        float tw = MeasureText(e, fnt).width + w * 0.14f;
        D2D1_RECT_F lr = D2D1::RectF((l + l + w) / 2 - tw / 2, t + h * 0.74f, (l + l + w) / 2 + tw / 2, t + h * 0.74f + w * 0.24f);
        dc->FillRoundedRectangle(D2D1::RoundedRect(lr, S(2.5f), S(2.5f)), Brush(dc, Hex(col)));
        DrawText(dc, e, fnt, lr, Hex(0xFFFFFF));
    }
}

// Icon names: centred, at most two lines, cut with an ellipsis (like Finder on the desktop).
IDWriteTextFormat* LabelFormat(float size) {
    static ComPtr<IDWriteTextFormat> f;
    static float fs = 0;
    if (!f || fs != size) {
        f.Reset();
        gfx.dw->CreateTextFormat(UiFontFamily().c_str(), nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, size, L"", &f);
        if (!f) return nullptr;
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
        DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ell;
        gfx.dw->CreateEllipsisTrimmingSign(f.Get(), &ell);
        f->SetTrimming(&t, ell.Get());
        fs = size;
    }
    return f.Get();
}

ComPtr<IDWriteTextLayout> LabelLayout(const std::wstring& s, float width, float size, DWRITE_TEXT_METRICS& m) {
    ComPtr<IDWriteTextLayout> l;
    IDWriteTextFormat* f = LabelFormat(size);
    if (!f) return l;
    gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, width, size * 2.7f, &l);
    if (l) l->GetMetrics(&m);
    return l;
}

class Desk : public Layer {
public:
    std::wstring userDir, publicDir;
    std::vector<Item> files;           // everything on the desktop
    std::vector<Item> shown;           // tiles (files or stacks) with grid cells
    std::set<std::wstring> sel;        // selected paths (stacks: "stack:<kind>")
    std::set<int> openStacks;
    bool stacks = false;
    float cw = 0, ch = 0, top = 0, right = 0;
    int rows = 1;
    // pointer
    bool pressing = false, marquee = false, dragStarted = false;
    POINT pressPt{};
    D2D1_POINT_2F mq0{}, mq1{};
    std::wstring pressPath;
    std::set<std::wstring> marqueeBase;
    // rename
    std::wstring renaming;
    TextField edit;
    // drag and drop
    IDropTarget* dropTarget = nullptr;
    bool selfDrag = false;
    std::wstring dropHover;
    // folder watch
    HANDLE stopWatch = nullptr;
    KeyFile pos;
    std::map<std::wstring, std::pair<int, int>> pendingDrop;   // name -> cell for files dropped from other apps
    // DesktopAppy: this desktop in an app window
    bool appMode = false;
    float scrollY = 0, contentH = 0;
    int sortBy = 0;                    // 0 name (folders first), 1 kind, 2 date
    TextField search;
    bool searchFocus = false;
    int pressLight = -1;
    bool hoverLights = false;
    D2D1_RECT_F searchRect{}, sortRect[3]{};

    std::wstring posPath() const { return g.dataDir + L"\\desk-positions.ini"; }
    static std::wstring PosKey(const std::wstring& name) {
        std::wstring k;
        for (wchar_t c : name) { if (c == L'=') k += L"%3D"; else if (c == L'%') k += L"%25"; else k += c; }
        return k;
    }

    void init() {
        if (appMode) {
            create(L"DesktopAppy", true, false, false);
            makeAppWindow();
            SetWindowTextW(hwnd, L"DesktopAppy");
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)sys::MakeLogoIcon(GetSystemMetrics(SM_CXICON)));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sys::MakeLogoIcon(GetSystemMetrics(SM_CXSMICON)));
        } else {
            create(L"QuasarOS Desktop", true, false, false);
        }
        userDir = KnownFolder(FOLDERID_Desktop);
        publicDir = KnownFolder(FOLDERID_PublicDesktop);
        pos.load(posPath());
        shell.add(this);
    }

    // ---- geometry ----
    // DesktopAppy window: room for the shadow around it, toolbar on top, the grid below.
    float M() const { return S(40); }
    D2D1_RECT_F win() const { return D2D1::RectF(M(), M(), (float)w - M(), (float)h - M()); }
    D2D1_RECT_F content() const { auto r = win(); return D2D1::RectF(r.left + S(8), r.top + S(53), r.right - S(8), r.bottom - S(6)); }
    int appCols() const { auto c = content(); return std::max(1, (int)((c.right - c.left - S(8)) / cw)); }
    D2D1_POINT_2F lightCenter(int i) const { auto r = win(); return D2D1::Point2F(r.left + S(20) + i * S(20), r.top + S(26)); }
    int lightAt(float mx, float my) const {
        for (int i = 0; i < 2; ++i) { auto c = lightCenter(i); if (std::hypot(mx - c.x, my - c.y) <= S(8)) return i; }
        return -1;
    }
    static bool InRect(const D2D1_RECT_F& r, float px, float py) { return px >= r.left && px < r.right && py >= r.top && py < r.bottom; }
    void clampScroll() { auto c = content(); scrollY = std::clamp(scrollY, 0.0f, std::max(0.0f, contentH - (c.bottom - c.top))); }

    void place() {
        if (appMode) {
            RECT m = g.monitor;
            float W = std::min(S(900), (float)(m.right - m.left) * 0.8f), H = std::min(S(580), (float)(m.bottom - m.top) * 0.75f);
            int Wi = (int)(W + 2 * M()), Hi = (int)(H + 2 * M());
            setBounds(m.left + (m.right - m.left - Wi) / 2, m.top + std::max(0, (int)((m.bottom - m.top - Hi) / 2) - Si(20)), Wi, Hi);
            setHitRegion({{win(), S(14)}});
            cw = S(100); ch = S(104); top = 0; right = 0;
            rows = 1;
            return;
        }
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        RECT m = g.monitor;
        // the work area of the primary monitor (the bars are reserved there)
        if (wa.right - wa.left < 200) wa = m;
        setBounds(wa.left, wa.top, wa.right - wa.left, wa.bottom - wa.top);
        cw = S(100); ch = S(104); top = S(10); right = S(14);
        rows = std::max(1, (int)((h - top) / ch));
    }
    D2D1_RECT_F cellRect(int c, int r) const {
        if (appMode) {
            auto ct = content();
            float extra = (ct.right - ct.left - S(8) - appCols() * cw) / 2;   // the grid is centred
            float l = ct.left + S(4) + extra + c * cw, t = ct.top + S(8) + r * ch - scrollY;
            return D2D1::RectF(l, t, l + cw, t + ch);
        }
        float l = w - right - (c + 1) * cw, t = top + r * ch;
        return D2D1::RectF(l, t, l + cw, t + ch);
    }
    D2D1_RECT_F iconRect(const D2D1_RECT_F& c) const {
        float s = S(64), cx = (c.left + c.right) / 2;
        return D2D1::RectF(cx - s / 2, c.top + S(6), cx + s / 2, c.top + S(6) + s);
    }
    D2D1_RECT_F labelRect(const D2D1_RECT_F& c) const { return D2D1::RectF(c.left + S(4), c.top + S(74), c.right - S(4), c.bottom); }
    bool cellFromPoint(float x, float y, int& c, int& r) const {
        if (appMode) { c = r = -1; return false; }   // the window has no free places, only an order
        c = (int)std::floor((w - right - x) / cw);
        r = (int)std::floor((y - top) / ch);
        int cols = std::max(1, (int)((w - right) / cw));
        c = std::clamp(c, 0, cols - 1);
        r = std::clamp(r, 0, rows - 1);
        return true;
    }

    // ---- content ----
    void scan() {
        std::vector<Item> v;
        for (const std::wstring& dir : {userDir, publicDir}) {
            if (dir.empty()) continue;
            WIN32_FIND_DATAW fd{};
            HANDLE hf = FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (hf == INVALID_HANDLE_VALUE) continue;
            do {
                std::wstring n = fd.cFileName;
                if (n == L"." || n == L"..") continue;
                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
                if (ToLower(n) == L"desktop.ini") continue;
                Item it;
                it.path = dir + L"\\" + n;
                it.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                size_t dot = n.rfind(L'.');
                if (!it.dir && dot != std::wstring::npos && dot > 0) it.ext = ToLower(n.substr(dot + 1));
                // Shortcuts and links show without their extension, like in Explorer.
                it.name = (!it.dir && In(it.ext, {L"lnk", L"url", L"appref-ms"})) ? n.substr(0, dot) : n;
                it.mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
                it.kind = KindOf(n, it.ext, it.dir);
                v.push_back(std::move(it));
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        }
        files = std::move(v);
        // forget the selection of files that are gone
        for (auto it = sel.begin(); it != sel.end();) {
            bool there = it->rfind(L"stack:", 0) == 0 || std::any_of(files.begin(), files.end(), [&](const Item& f) { return f.path == *it; });
            it = there ? std::next(it) : sel.erase(it);
        }
        layout();
    }

    void layout() {
        shown.clear();
        if (appMode) { layoutApp(); return; }
        if (SettingI(L"deskAppy", 0)) { sel.clear(); invalidate(); return; }   // the desktop lives in DesktopAppy
        std::set<std::pair<int, int>> used;
        auto nextFree = [&](int& c, int& r) {
            for (int cc = 0; cc < 200; ++cc)
                for (int rr = 0; rr < rows; ++rr)
                    if (!used.count({cc, rr})) { c = cc; r = rr; return; }
            c = 0; r = 0;
        };
        if (stacks) {
            // Stacks: one tile per kind (folders stay single), sorted by kind, auto-arranged;
            // an open stack shows its files right after it.
            std::vector<const Item*> byKind[kKinds];
            for (auto& f : files) byKind[f.kind].push_back(&f);
            for (int k = 0; k < kKinds; ++k) {
                auto& list = byKind[k];
                std::sort(list.begin(), list.end(), [](const Item* a, const Item* b) { return a->mtime > b->mtime; });
                auto addTile = [&](Item t) { int c, r; nextFree(c, r); t.col = c; t.row = r; used.insert({c, r}); shown.push_back(std::move(t)); };
                if (k == kFolder || list.size() < 2) { for (auto* f : list) addTile(*f); continue; }
                Item s;
                s.isStack = true;
                s.stackKind = k;
                s.stackCount = (int)list.size();
                s.name = KindName(k);
                s.path = L"stack:" + std::to_wstring(k);
                s.kind = k;
                addTile(s);
                if (openStacks.count(k))
                    for (auto* f : list) addTile(*f);
            }
            return;
        }
        // Saved places first (by name), then the rest from the top right, newest last.
        std::vector<const Item*> rest;
        for (auto& f : files) {
            std::wstring v = pos.get(PosKey(f.name), L"");
            int c = -1, r = -1;
            auto pd = pendingDrop.find(f.name);
            if (pd != pendingDrop.end()) { c = pd->second.first; r = pd->second.second; pendingDrop.erase(pd); pos.set(PosKey(f.name), std::to_wstring(c) + L"," + std::to_wstring(r)); }
            else if (swscanf_s(v.c_str(), L"%d,%d", &c, &r) != 2) c = -1;
            if (c >= 0 && r >= 0 && r < rows && !used.count({c, r})) {
                Item t = f;
                t.col = c; t.row = r;
                used.insert({c, r});
                shown.push_back(std::move(t));
            } else {
                rest.push_back(&f);
            }
        }
        std::sort(rest.begin(), rest.end(), [](const Item* a, const Item* b) {
            if (a->dir != b->dir) return a->dir;
            return a->mtime < b->mtime;
        });
        for (auto* f : rest) {
            Item t = *f;
            nextFree(t.col, t.row);
            used.insert({t.col, t.row});
            pos.set(PosKey(t.name), std::to_wstring(t.col) + L"," + std::to_wstring(t.row));
            shown.push_back(std::move(t));
        }
        pos.save(posPath());
        invalidate();
    }

    // DesktopAppy: filtered by the search, sorted, row by row from the top left.
    void layoutApp() {
        std::wstring q = ToLower(search.text);
        std::vector<const Item*> v;
        for (auto& f : files)
            if (q.empty() || ToLower(f.name).find(q) != std::wstring::npos) v.push_back(&f);
        auto byName = [](const Item* a, const Item* b) {
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a->name.c_str(), -1, b->name.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
        };
        std::sort(v.begin(), v.end(), [&](const Item* a, const Item* b) {
            if (sortBy == 2 && a->mtime != b->mtime) return a->mtime > b->mtime;
            if (sortBy == 1 && a->kind != b->kind) return a->kind < b->kind;
            if (sortBy == 0 && a->dir != b->dir) return a->dir;
            return byName(a, b);
        });
        int cols = appCols();
        for (size_t i = 0; i < v.size(); ++i) {
            Item t = *v[i];
            t.col = (int)(i % cols);
            t.row = (int)(i / cols);
            shown.push_back(std::move(t));
        }
        contentH = (float)((v.size() + cols - 1) / cols) * ch + S(16);
        clampScroll();
        invalidate();
    }

    // Clean up: everything back into the grid from the top right, sorted by name, kind or date.
    void cleanUp(int by) {
        std::vector<Item*> v;
        for (auto& f : files) v.push_back(&f);
        std::sort(v.begin(), v.end(), [by](const Item* a, const Item* b) {
            if (by == 1 && a->kind != b->kind) return a->kind < b->kind;
            if (by == 2) return a->mtime > b->mtime;
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a->name.c_str(), -1, b->name.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
        });
        pos = KeyFile();
        int i = 0;
        for (auto* f : v) { pos.set(PosKey(f->name), std::to_wstring(i / rows) + L"," + std::to_wstring(i % rows)); ++i; }
        pos.save(posPath());
        layout();
    }

    const Item* tileAt(float x, float y) const {
        if (appMode && !InRect(content(), x, y)) return nullptr;
        for (auto& t : shown) {
            D2D1_RECT_F c = cellRect(t.col, t.row), ir = iconRect(c), lr = labelRect(c);
            ir.left -= S(6); ir.right += S(6); ir.top -= S(4); ir.bottom += S(4);
            bool inIcon = x >= ir.left && x < ir.right && y >= ir.top && y < ir.bottom;
            bool inLabel = x >= lr.left && x < lr.right && y >= lr.top && y < lr.top + S(30);
            if (inIcon || inLabel) return &t;
        }
        return nullptr;
    }
    std::vector<std::wstring> selectedFiles() const {
        std::vector<std::wstring> v;
        for (auto& f : files)
            if (sel.count(f.path)) v.push_back(f.path);
        // a selected stack stands for all its files
        for (auto& s : sel)
            if (s.rfind(L"stack:", 0) == 0) {
                int k = _wtoi(s.c_str() + 6);
                for (auto& f : files) if (f.kind == k && std::find(v.begin(), v.end(), f.path) == v.end()) v.push_back(f.path);
            }
        return v;
    }

    // ---- drawing ----
    void drawIcon(ID2D1DeviceContext* dc, const Item& t, const D2D1_RECT_F& ir, float alpha) {
        if (t.isStack) {
            // three files of the stack, fanned slightly
            int n = 0;
            std::vector<const Item*> list;
            for (auto& f : files) if (f.kind == t.stackKind) list.push_back(&f);
            std::sort(list.begin(), list.end(), [](const Item* a, const Item* b) { return a->mtime > b->mtime; });
            for (int i = std::min(2, (int)list.size() - 1); i >= 0; --i, ++n) {
                float o = S(5) * i;
                D2D1_RECT_F r = D2D1::RectF(ir.left + S(4) + o, ir.top + S(4) - o * 0.6f, ir.right - S(8) + o, ir.bottom - S(8) - o * 0.6f);
                drawIcon(dc, *list[i], r, alpha);
            }
            return;
        }
        if (t.dir) { DrawMacFolder(dc, ir); return; }
        if (Thumbable(t.ext)) {
            if (ID2D1Bitmap* b = ThumbFor(dc, t.path, 128)) {
                D2D1_SIZE_F bs = b->GetSize();
                float k = std::min((ir.right - ir.left) / bs.width, (ir.bottom - ir.top) / bs.height);
                float iw = bs.width * k, ih = bs.height * k, cx = (ir.left + ir.right) / 2, cy = (ir.top + ir.bottom) / 2;
                D2D1_RECT_F r = D2D1::RectF(cx - iw / 2, cy - ih / 2, cx + iw / 2, cy + ih / 2);
                dc->FillRectangle(D2D1::RectF(r.left - S(2), r.top - S(2), r.right + S(2), r.bottom + S(2)), Brush(dc, Rgba(1, 1, 1, 0.95f)));
                dc->DrawBitmap(b, r, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                dc->DrawRectangle(D2D1::RectF(r.left - S(2), r.top - S(2), r.right + S(2), r.bottom + S(2)), Brush(dc, Rgba(0, 0, 0, 0.18f)), S(0.8f));
                return;
            }
        }
        if (In(t.ext, {L"lnk", L"exe", L"url", L"appref-ms", L"msi"})) { DrawAppIcon(dc, t.path, ir, alpha); return; }
        DrawPage(dc, ir, t.ext, t.path);
    }

    void draw(ID2D1DeviceContext* dc) override {
        if (appMode) { drawApp(dc); return; }
        DrawDesktopWidgets(dc, (float)x, (float)y);
        drawTiles(dc, true);
        if (marquee) {
            D2D1_RECT_F r = D2D1::RectF(std::min(mq0.x, mq1.x), std::min(mq0.y, mq1.y), std::max(mq0.x, mq1.x), std::max(mq0.y, mq1.y));
            dc->FillRectangle(r, Brush(dc, Rgba(1, 1, 1, 0.16f)));
            dc->DrawRectangle(r, Brush(dc, Rgba(1, 1, 1, 0.55f)), S(1));
        }
    }

    // The icons with their names: white with a shadow on the desktop, normal text in the window.
    void drawTiles(ID2D1DeviceContext* dc, bool onDesktop) {
        D2D1_COLOR_F labelColor = onDesktop || g.dark ? Rgba(1, 1, 1, 1) : Hex(0x1D1D1F);
        for (auto& t : shown) {
            D2D1_RECT_F c = cellRect(t.col, t.row), ir = iconRect(c), lr = labelRect(c);
            bool s = sel.count(t.path) != 0 || (dropHover == t.path && !dropHover.empty());
            if (s) {
                D2D1_RECT_F b = D2D1::RectF(ir.left - S(6), ir.top - S(4), ir.right + S(6), ir.bottom + S(4));
                D2D1_COLOR_F boxFill = onDesktop ? Rgba(0, 0, 0, 0.28f) : (g.dark ? Rgba(1, 1, 1, 0.12f) : Rgba(0, 0, 0, 0.08f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(b, S(6), S(6)), Brush(dc, boxFill));
                if (onDesktop) dc->DrawRoundedRectangle(D2D1::RoundedRect(b, S(6), S(6)), Brush(dc, Rgba(1, 1, 1, 0.35f)), S(1));
            }
            drawIcon(dc, t, ir, 1.0f);
            if (t.isStack) {
                // count badge like a folder stack
                std::wstring n = std::to_wstring(t.stackCount);
                auto* bf = Font(S(10), Weight::Bold, true);
                float bw = std::max(S(18), MeasureText(n, bf).width + S(10));
                D2D1_RECT_F br = D2D1::RectF(ir.right - bw + S(4), ir.top - S(2), ir.right + S(4), ir.top + S(16));
                dc->FillRoundedRectangle(D2D1::RoundedRect(br, S(9), S(9)), Brush(dc, Hex(0x8E8E93)));
                DrawText(dc, n, bf, br, Hex(0xFFFFFF));
            }
            if (renaming == t.path) {
                D2D1_RECT_F er = D2D1::RectF(lr.left - S(6), lr.top, lr.right + S(6), lr.top + S(20));
                dc->FillRectangle(er, Brush(dc, Hex(0xFFFFFF)));
                dc->DrawRectangle(er, Brush(dc, Accent()), S(1.5f));
                auto* ef = Font(S(12));
                std::wstring txt = edit.text;
                float tw = MeasureText(txt, ef).width;
                float off = std::max(0.0f, tw - (er.right - er.left - S(8)));
                dc->PushAxisAlignedClip(er, D2D1_ANTIALIAS_MODE_ALIASED);
                DrawText(dc, txt, ef, D2D1::RectF(er.left + S(4) - off, er.top, er.right + S(400), er.bottom), Hex(0x000000));
                float cx = er.left + S(4) - off + tw + S(1);
                if (edit.caretOn) dc->FillRectangle(D2D1::RectF(cx, er.top + S(3), cx + S(1.3f), er.bottom - S(3)), Brush(dc, Hex(0x000000)));
                dc->PopAxisAlignedClip();
                continue;
            }
            // name: centred, up to two lines, white with a soft shadow; selected on an accent pill
            DWRITE_TEXT_METRICS tm{};
            auto lay = LabelLayout(t.name, lr.right - lr.left, S(12), tm);
            if (!lay) continue;
            if (s) {
                D2D1_RECT_F pr = D2D1::RectF(lr.left + tm.left - S(5), lr.top + tm.top - S(1), lr.left + tm.left + tm.width + S(5), lr.top + tm.top + tm.height + S(1));
                dc->FillRoundedRectangle(D2D1::RoundedRect(pr, S(4), S(4)), Brush(dc, Accent()));
            } else if (onDesktop) {
                // a soft shadow all around keeps white names readable on bright wallpapers
                for (auto o : {D2D1::Point2F(0, S(1)), D2D1::Point2F(S(1), S(1)), D2D1::Point2F(-S(1), S(1)), D2D1::Point2F(0, S(1.6f)), D2D1::Point2F(0, -S(0.6f))})
                    dc->DrawTextLayout(D2D1::Point2F(lr.left + o.x, lr.top + o.y), lay.Get(), Brush(dc, Rgba(0, 0, 0, 0.32f)));
            }
            dc->DrawTextLayout(D2D1::Point2F(lr.left, lr.top), lay.Get(), Brush(dc, s ? Rgba(1, 1, 1, 1) : labelColor));
        }
    }

    // ---- DesktopAppy window ----
    void drawApp(ID2D1DeviceContext* dc) {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        D2D1_RECT_F wr = win();
        float rad = S(14);
        bool dark = g.dark;
        D2D1_COLOR_F bg = dark ? Hex(0x1E1E1E) : Hex(0xFBFBFB), border = dark ? Rgba(1, 1, 1, 0.14f) : Rgba(0, 0, 0, 0.14f);
        D2D1_COLOR_F text = dark ? Hex(0xF5F5F7) : Hex(0x1D1D1F), sub = dark ? Hex(0x98989D) : Hex(0x86868B);
        D2D1_COLOR_F field = dark ? Hex(0x3A3A3C) : Hex(0xE4E4E8), sep = dark ? Rgba(1, 1, 1, 0.08f) : Rgba(0, 0, 0, 0.08f);
        // shadow
        for (int i = 14; i >= 1; --i) {
            float t = i / 14.0f, grow = S(26) * t;
            D2D1_RECT_F r = D2D1::RectF(wr.left - grow, wr.top - grow + S(12) * t, wr.right + grow, wr.bottom + grow + S(12) * t);
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad + grow, rad + grow), Brush(dc, Rgba(0, 0, 0, (dark ? 0.050f : 0.024f) * (1.0f - t * 0.75f))));
        }
        dc->FillRoundedRectangle(D2D1::RoundedRect(wr, rad, rad), Brush(dc, bg));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(wr.left + 0.5f, wr.top + 0.5f, wr.right - 0.5f, wr.bottom - 0.5f), rad, rad), Brush(dc, border), 1.0f);
        dc->DrawLine(D2D1::Point2F(wr.left, wr.top + S(52)), D2D1::Point2F(wr.right, wr.top + S(52)), Brush(dc, sep), 1.0f);
        // traffic lights: close and minimise (no zoom: the window has one size)
        bool act = GetForegroundWindow() == hwnd;
        const uint32_t fill[3] = {0xFF5F57, 0xFEBC2E, 0x28C840};
        for (int i = 0; i < 3; ++i) {
            auto c = lightCenter(i);
            bool on = (act || hoverLights) && i < 2;
            D2D1_COLOR_F fc = on ? Hex(fill[i]) : (dark ? Hex(0x4C4C4E) : Hex(0xD6D6D8));
            if (pressLight == i) { fc.r *= 0.82f; fc.g *= 0.82f; fc.b *= 0.82f; }
            dc->FillEllipse(D2D1::Ellipse(c, S(6), S(6)), Brush(dc, fc));
            if (hoverLights && i == 0) {
                float k = S(2.6f);
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y - k), D2D1::Point2F(c.x + k, c.y + k), Brush(dc, Rgba(0.3f, 0, 0, 0.62f)), S(1.1f));
                dc->DrawLine(D2D1::Point2F(c.x - k, c.y + k), D2D1::Point2F(c.x + k, c.y - k), Brush(dc, Rgba(0.3f, 0, 0, 0.62f)), S(1.1f));
            }
            if (hoverLights && i == 1)
                dc->DrawLine(D2D1::Point2F(c.x - S(3.2f), c.y), D2D1::Point2F(c.x + S(3.2f), c.y), Brush(dc, Rgba(0.45f, 0.25f, 0, 0.75f)), S(1.2f));
        }
        // title and count
        DrawText(dc, L"DesktopAppy", Font(S(14), Weight::Bold), D2D1::RectF(wr.left + S(84), wr.top + S(9), wr.left + S(320), wr.top + S(28)), text, true);
        size_t n = files.size();
        std::wstring count = std::to_wstring(n) + (n == 1 ? T(L" Objekt", L" item") : T(L" Objekte", L" items"));
        if (!search.text.empty()) count = std::to_wstring(shown.size()) + T(L" von ", L" of ") + count;
        DrawText(dc, count, Font(S(11)), D2D1::RectF(wr.left + S(84), wr.top + S(28), wr.left + S(320), wr.top + S(44)), sub, true);
        // search field (right) and sort order (left of it)
        float cy = wr.top + S(26);
        searchRect = D2D1::RectF(wr.right - S(14) - S(200), cy - S(14), wr.right - S(14), cy + S(14));
        dc->FillRoundedRectangle(D2D1::RoundedRect(searchRect, S(8), S(8)), Brush(dc, field));
        if (searchFocus) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(searchRect.left - S(1.5f), searchRect.top - S(1.5f), searchRect.right + S(1.5f), searchRect.bottom + S(1.5f)), S(9.5f), S(9.5f)), Brush(dc, Accent(0.55f)), S(3));
        glyph::Search(dc, searchRect.left + S(14), cy, S(12), sub);
        D2D1_RECT_F tr = D2D1::RectF(searchRect.left + S(26), searchRect.top, searchRect.right - S(8), searchRect.bottom);
        if (search.text.empty() && !searchFocus) DrawText(dc, T(L"Suchen", L"Search"), Font(S(12.5f)), tr, sub, true);
        else {
            auto* f = Font(S(12.5f));
            DrawText(dc, search.text, f, tr, text, true);
            if (searchFocus && search.caretOn) {
                float cx = tr.left + std::min(MeasureText(search.text, f).width, tr.right - tr.left - S(2)) + S(1);
                dc->FillRectangle(D2D1::RectF(cx, cy - S(7), cx + S(1.3f), cy + S(7)), Brush(dc, Accent()));
            }
        }
        const wchar_t* sn[3][2] = {{L"Name", L"Name"}, {L"Art", L"Kind"}, {L"Datum", L"Date"}};
        float segW = S(62), sx = searchRect.left - S(14) - 3 * segW;
        D2D1_RECT_F all = D2D1::RectF(sx, cy - S(13), sx + 3 * segW, cy + S(13));
        dc->FillRoundedRectangle(D2D1::RoundedRect(all, S(7), S(7)), Brush(dc, field));
        for (int i = 0; i < 3; ++i) {
            sortRect[i] = D2D1::RectF(sx + i * segW, all.top, sx + (i + 1) * segW, all.bottom);
            if (sortBy == i)
                dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sortRect[i].left + S(2), sortRect[i].top + S(2), sortRect[i].right - S(2), sortRect[i].bottom - S(2)), S(5.5f), S(5.5f)),
                                         Brush(dc, dark ? Hex(0x636366) : Hex(0xFFFFFF)));
            DrawText(dc, T(sn[i][0], sn[i][1]), Font(S(12), sortBy == i ? Weight::Semibold : Weight::Regular, true), sortRect[i], text);
        }
        // the grid
        D2D1_RECT_F ct = content();
        dc->PushAxisAlignedClip(ct, D2D1_ANTIALIAS_MODE_ALIASED);
        drawTiles(dc, false);
        if (marquee) {
            D2D1_RECT_F r = D2D1::RectF(std::min(mq0.x, mq1.x), std::min(mq0.y, mq1.y), std::max(mq0.x, mq1.x), std::max(mq0.y, mq1.y));
            dc->FillRectangle(r, Brush(dc, Accent(0.14f)));
            dc->DrawRectangle(r, Brush(dc, Accent(0.6f)), S(1));
        }
        dc->PopAxisAlignedClip();
        if (shown.empty()) {
            std::wstring msg = files.empty() ? T(L"Der Schreibtisch ist leer", L"The desktop is empty") : T(L"Keine Treffer", L"No Results");
            DrawText(dc, msg, Font(S(15), Weight::Semibold, true), D2D1::RectF(ct.left, (ct.top + ct.bottom) / 2 - S(20), ct.right, (ct.top + ct.bottom) / 2), sub);
            if (files.empty())
                DrawText(dc, T(L"Dateien hierher ziehen, um sie auf den Schreibtisch zu legen.", L"Drag files here to put them on the desktop."), Font(S(12), Weight::Regular, true),
                         D2D1::RectF(ct.left, (ct.top + ct.bottom) / 2 + S(2), ct.right, (ct.top + ct.bottom) / 2 + S(20)), sub);
        }
        // scroll bar
        float vis = ct.bottom - ct.top;
        if (contentH > vis + 1) {
            float bh = std::max(S(30), vis * vis / contentH), by = ct.top + (vis - bh) * (scrollY / (contentH - vis));
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ct.right - S(7), by, ct.right - S(2), by + bh), S(2.5f), S(2.5f)), Brush(dc, dark ? Rgba(1, 1, 1, 0.28f) : Rgba(0, 0, 0, 0.28f)));
        }
    }
    void hideApp() {
        if (!renaming.empty()) commitRename(true);
        menu.close();
        searchFocus = false;
        KillTimer(hwnd, 1);
        if (stopWatch) { SetEvent(stopWatch); stopWatch = nullptr; }
        show(false);
        RefreshDock();
    }
    bool usesGlass() const override { return false; }

    // ---- actions ----
    void openItem(const Item& t) {
        if (t.isStack) {
            if (openStacks.count(t.stackKind)) openStacks.erase(t.stackKind); else openStacks.insert(t.stackKind);
            layout();
            return;
        }
        if (t.dir && apps::FilesEnabled()) apps::OpenInFiles(t.path);
        else apps::Open(t.path);
    }
    void openSelected() {
        for (auto& t : shown) if (sel.count(t.path)) openItem(t);
    }
    void fileOp(std::function<void(IFileOperation*)> f) {
        ComPtr<IFileOperation> op;
        if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return;
        op->SetOwnerWindow(hwnd);
        op->SetOperationFlags(FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOFX_NOMINIMIZEBOX);
        f(op.Get());
        op->PerformOperations();
    }
    static ComPtr<IShellItem> ShellItem(const std::wstring& p) {
        ComPtr<IShellItem> si;
        SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&si));
        return si;
    }
    void trashSelected() {
        auto v = selectedFiles();
        if (v.empty()) return;
        fileOp([&](IFileOperation* op) { for (auto& p : v) if (auto si = ShellItem(p)) op->DeleteItem(si.Get(), nullptr); });
    }
    void startRename() {
        if (sel.size() != 1 || sel.begin()->rfind(L"stack:", 0) == 0) return;
        auto it = std::find_if(files.begin(), files.end(), [&](const Item& f) { return f.path == *sel.begin(); });
        if (it == files.end()) return;
        renaming = it->path;
        size_t slash = it->path.rfind(L'\\');
        edit.text = it->path.substr(slash + 1);
        SetTimer(hwnd, 1, 530, nullptr);
        SetForegroundWindow(hwnd);
        invalidate();
    }
    void commitRename(bool ok) {
        if (renaming.empty()) return;
        std::wstring from = renaming, to = edit.text;
        renaming.clear();
        KillTimer(hwnd, 1);
        size_t slash = from.rfind(L'\\');
        std::wstring oldName = from.substr(slash + 1);
        if (ok && !to.empty() && to != oldName && to.find_first_of(L"\\/:*?\"<>|") == std::wstring::npos) {
            // keep the place of the icon
            auto it = std::find_if(files.begin(), files.end(), [&](const Item& f) { return f.path == from; });
            if (it != files.end() && !appMode) {
                std::wstring v = pos.get(PosKey(it->name), L"");
                bool link = In(it->ext, {L"lnk", L"url", L"appref-ms"});
                std::wstring newShown = link ? to.substr(0, to.rfind(L'.')) : to;
                if (!v.empty()) { pos.set(PosKey(newShown), v); pos.save(posPath()); }
            }
            fileOp([&](IFileOperation* op) { if (auto si = ShellItem(from)) op->RenameItem(si.Get(), to.c_str(), nullptr); });
            sel.clear();
            sel.insert(from.substr(0, slash + 1) + to);
        }
        invalidate();
    }
    void newFolder(int c, int r) {
        std::wstring base = T(L"Neuer Ordner", L"untitled folder"), name = base;
        for (int i = 2; GetFileAttributesW((userDir + L"\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES; ++i) name = base + L" " + std::to_wstring(i);
        if (!CreateDirectoryW((userDir + L"\\" + name).c_str(), nullptr)) return;
        if (c >= 0) pendingDrop[name] = {c, r};
        scan();
        sel.clear();
        sel.insert(userDir + L"\\" + name);
        startRename();
    }
    void copySelected(bool cut) {
        auto v = selectedFiles();
        if (v.empty()) return;
        std::vector<PIDLIST_ABSOLUTE> ids;
        for (auto& p : v) { PIDLIST_ABSOLUTE id = nullptr; if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr))) ids.push_back(id); }
        ComPtr<IShellItemArray> arr;
        if (!ids.empty() && SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &arr))) {
            ComPtr<IDataObject> d;
            if (SUCCEEDED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&d)))) {
                if (cut) {
                    FORMATETC fe{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
                    STGMEDIUM sm{TYMED_HGLOBAL};
                    sm.hGlobal = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
                    if (DWORD* pe = (DWORD*)GlobalLock(sm.hGlobal)) { *pe = DROPEFFECT_MOVE; GlobalUnlock(sm.hGlobal); }
                    d->SetData(&fe, &sm, TRUE);
                }
                OleSetClipboard(d.Get());
                OleFlushClipboard();
            }
        }
        for (auto id : ids) CoTaskMemFree(id);
    }
    void paste() {
        ComPtr<IDataObject> d;
        if (FAILED(OleGetClipboard(&d))) return;
        dropData(d.Get(), userDir, DROPEFFECT_COPY, -1, -1);
    }
    // Files from the clipboard or another app into a folder (the desktop or a folder on it).
    void dropData(IDataObject* d, const std::wstring& into, DWORD effect, int c, int r) {
        ComPtr<IShellItemArray> arr;
        if (FAILED(SHCreateShellItemArrayFromDataObject(d, IID_PPV_ARGS(&arr)))) return;
        ComPtr<IShellItem> dest = ShellItem(into);
        if (!dest) return;
        DWORD n = 0;
        arr->GetCount(&n);
        // Files that are in that folder already (from DesktopAppy onto the desktop or back): only
        // their place changes, nothing is copied.
        bool allHere = n > 0;
        for (DWORD i = 0; i < n && allHere; ++i) {
            ComPtr<IShellItem> it;
            PWSTR fp = nullptr;
            if (SUCCEEDED(arr->GetItemAt(i, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &fp)) && fp) {
                std::wstring sp = fp;
                size_t sl = sp.rfind(L'\\');
                if (sl == std::wstring::npos || _wcsicmp(sp.substr(0, sl).c_str(), into.c_str()) != 0) allHere = false;
            } else {
                allHere = false;
            }
            CoTaskMemFree(fp);
        }
        if (c >= 0 && into == userDir) {
            int k = 0;
            for (DWORD i = 0; i < n; ++i) {
                ComPtr<IShellItem> it;
                PWSTR nm = nullptr;
                if (SUCCEEDED(arr->GetItemAt(i, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &nm))) {
                    std::wstring s = nm;
                    size_t dot = s.rfind(L'.');
                    std::wstring ext = dot == std::wstring::npos ? L"" : ToLower(s.substr(dot + 1));
                    if (In(ext, {L"lnk", L"url", L"appref-ms"})) s = s.substr(0, dot);
                    int rr = r + k, cc = c;
                    while (rr >= rows) { rr -= rows; ++cc; }
                    pendingDrop[s] = {cc, rr};
                    ++k;
                }
                CoTaskMemFree(nm);
            }
        }
        if (allHere) { layout(); return; }
        fileOp([&](IFileOperation* op) {
            if (effect & DROPEFFECT_MOVE) op->MoveItems(arr.Get(), dest.Get());
            else op->CopyItems(arr.Get(), dest.Get());
        });
        scan();
    }
    void getInfo() {
        for (auto& p : selectedFiles()) SHObjectProperties(hwnd, SHOP_FILEPATH, p.c_str(), nullptr);
    }
    // The Windows context menu of the selection ("More options").
    void windowsMenu(POINT sp) {
        auto v = selectedFiles();
        if (v.empty()) return;
        PIDLIST_ABSOLUTE abs = nullptr;
        if (FAILED(SHParseDisplayName(v[0].c_str(), nullptr, &abs, 0, nullptr))) return;
        ComPtr<IShellFolder> parent;
        PCUITEMID_CHILD child = nullptr;
        ComPtr<IContextMenu> cm;
        if (SUCCEEDED(SHBindToParent(abs, IID_PPV_ARGS(&parent), &child)) &&
            SUCCEEDED(parent->GetUIObjectOf(hwnd, 1, &child, IID_IContextMenu, nullptr, (void**)cm.GetAddressOf()))) {
            HMENU m = CreatePopupMenu();
            if (SUCCEEDED(cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL))) {
                SetForegroundWindow(hwnd);
                int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, hwnd, nullptr);
                if (cmd > 0) {
                    CMINVOKECOMMANDINFOEX ci{sizeof(ci)};
                    ci.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
                    ci.hwnd = hwnd;
                    ci.lpVerb = MAKEINTRESOURCEA(cmd - 1);
                    ci.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
                    ci.nShow = SW_SHOWNORMAL;
                    ci.ptInvoke = sp;
                    cm->InvokeCommand((LPCMINVOKECOMMANDINFO)&ci);
                }
            }
            DestroyMenu(m);
        }
        CoTaskMemFree(abs);
    }

    PopupMenu menu;
    void contextMenu(float mx, float my) {
        POINT sp{x + (LONG)mx, y + (LONG)my};
        const Item* t = tileAt(mx, my);
        std::vector<MenuItem> m;
        auto act = [](const std::wstring& s, std::function<void()> f, bool off = false) { MenuItem i; i.text = s; i.action = std::move(f); i.disabled = off; return i; };
        if (t) {
            if (!sel.count(t->path)) { sel.clear(); sel.insert(t->path); }
            invalidate();
            bool one = sel.size() == 1;
            m.push_back(act(T(L"Öffnen", L"Open"), [this] { openSelected(); }));
            if (one && !t->dir && !t->isStack)
                m.push_back(act(T(L"Öffnen mit …", L"Open With…"), [p = t->path] {
                    OPENASINFO oi{p.c_str(), nullptr, OAIF_EXEC | OAIF_ALLOW_REGISTRATION};
                    SHOpenWithDialog(nullptr, &oi);
                }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"In den Papierkorb legen", L"Move to Trash"), [this] { trashSelected(); }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Informationen", L"Get Info"), [this] { getInfo(); }));
            m.push_back(act(T(L"Umbenennen", L"Rename"), [this] { startRename(); }, !one || t->isStack));
            m.push_back(act(T(L"Kopieren", L"Copy"), [this] { copySelected(false); }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Weitere Optionen …", L"More Options…"), [this, sp] { windowsMenu(sp); }, t->isStack));
        } else if (appMode) {
            sel.clear();
            invalidate();
            m.push_back(act(T(L"Neuer Ordner", L"New Folder"), [this] { newFolder(-1, -1); }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Einsetzen", L"Paste"), [this] { paste(); }, !IsClipboardFormatAvailable(CF_HDROP)));
            m.push_back(MenuItem::Sep());
            MenuItem so;
            so.text = T(L"Sortieren nach", L"Sort By");
            const wchar_t* sn[3][2] = {{L"Name", L"Name"}, {L"Art", L"Kind"}, {L"Änderungsdatum", L"Date Modified"}};
            for (int i = 0; i < 3; ++i) {
                MenuItem it = act(T(sn[i][0], sn[i][1]), [this, i] { sortBy = i; SetSettingI(L"appySort", i); layout(); });
                it.checked = sortBy == i;
                so.sub.push_back(it);
            }
            m.push_back(so);
            MenuItem keep = act(T(L"Schreibtisch nur hier zeigen", L"Show the Desktop Only Here"), [] { SetSettingI(L"deskAppy", SettingI(L"deskAppy", 0) ? 0 : 1); ApplySettings(); });
            keep.checked = SettingI(L"deskAppy", 0) != 0;
            m.push_back(keep);
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Schreibtisch im Explorer öffnen", L"Show Desktop in Explorer"), [this] { apps::Open(userDir); }));
        } else {
            sel.clear();
            invalidate();
            int c, r;
            cellFromPoint(mx, my, c, r);
            m.push_back(act(T(L"Neuer Ordner", L"New Folder"), [this, c, r] { newFolder(c, r); }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Einsetzen", L"Paste"), [this] { paste(); }, !IsClipboardFormatAvailable(CF_HDROP)));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Hintergrundbild ändern …", L"Change Wallpaper…"), [] { OpenSettings(L"wallpaper"); }));
            m.push_back(act(T(L"Widgets bearbeiten …", L"Edit Widgets…"), [] { ShowDesktopWidgetsGallery(); }));
            m.push_back(act(T(L"Anpassen …", L"Customize…"), [] { style::ShowCustomize(); }));
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"DesktopAppy öffnen", L"Open DesktopAppy"), [] { ShowAppy(); }));
            bool clean = SettingI(L"deskAppy", 0) != 0;
            MenuItem only = act(T(L"Schreibtisch nur in DesktopAppy", L"Desktop Only in DesktopAppy"), [clean] { SetSettingI(L"deskAppy", clean ? 0 : 1); ApplySettings(); });
            only.checked = clean;
            m.push_back(only);
            m.push_back(MenuItem::Sep());
            MenuItem st = act(T(L"Stapel verwenden", L"Use Stacks"), [this] { setStacks(!stacks); });
            st.checked = stacks;
            st.disabled = clean;
            m.push_back(st);
            MenuItem cu;
            cu.text = T(L"Aufräumen nach", L"Clean Up By");
            cu.disabled = stacks || clean;
            cu.sub.push_back(act(T(L"Name", L"Name"), [this] { cleanUp(0); }));
            cu.sub.push_back(act(T(L"Art", L"Kind"), [this] { cleanUp(1); }));
            cu.sub.push_back(act(T(L"Änderungsdatum", L"Date Modified"), [this] { cleanUp(2); }));
            m.push_back(cu);
            m.push_back(MenuItem::Sep());
            m.push_back(act(T(L"Schreibtisch im Explorer öffnen", L"Show Desktop in Explorer"), [this] { apps::Open(userDir); }));
        }
        menu.open(std::move(m), sp.x, sp.y);
    }
    void setStacks(bool on) {
        stacks = on;
        SetSettingI(L"deskStacks", on ? 1 : 0);
        openStacks.clear();
        layout();
    }

    // ---- input ----
    void onMouseDown(float mx, float my, int button) override {
        if (appMode) {
            if (button == 0) {
                int l = lightAt(mx, my);
                if (l >= 0) { pressLight = l; invalidate(); return; }
                if (InRect(searchRect, mx, my)) {
                    if (!renaming.empty()) commitRename(true);
                    searchFocus = true;
                    search.caretOn = true;
                    SetTimer(hwnd, 1, 530, nullptr);
                    invalidate();
                    return;
                }
                for (int i = 0; i < 3; ++i)
                    if (InRect(sortRect[i], mx, my)) { sortBy = i; SetSettingI(L"appySort", i); layout(); return; }
            }
            if (my < content().top) return;   // the toolbar moves the window (WM_NCHITTEST)
            if (searchFocus) { searchFocus = false; invalidate(); }
        } else if (DesktopWidgetsMouse(0, x + mx, y + my, button)) { SetForegroundWindow(hwnd); if (button == 0) SetCapture(hwnd); invalidate(); return; }
        if (!renaming.empty()) commitRename(true);
        CloseAllPopups();
        if (button == 1) { contextMenu(mx, my); return; }
        if (button != 0) return;
        SetForegroundWindow(hwnd);
        const Item* t = tileAt(mx, my);
        bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        GetCursorPos(&pressPt);
        pressing = true;
        dragStarted = false;
        if (t) {
            pressPath = t->path;
            if (ctrl) { if (sel.count(t->path)) sel.erase(t->path); else sel.insert(t->path); }
            else if (shift) sel.insert(t->path);
            else if (!sel.count(t->path)) { sel.clear(); sel.insert(t->path); }
        } else {
            pressPath.clear();
            if (!ctrl && !shift) sel.clear();
            marquee = true;
            mq0 = mq1 = D2D1::Point2F(mx, my);
            marqueeBase = sel;
            SetCapture(hwnd);
        }
        invalidate();
    }
    void onMouseMove(float mx, float my) override {
        if (appMode) {
            auto c0 = lightCenter(0);
            bool hl = mx >= c0.x - S(10) && mx <= c0.x + S(50) && std::abs(my - c0.y) <= S(10);
            if (hl != hoverLights) { hoverLights = hl; invalidate(); }
        } else if (DesktopWidgetsMouse(1, x + mx, y + my, 0)) { invalidate(); return; }
        if (!pressing) return;
        if (marquee) {
            mq1 = D2D1::Point2F(mx, my);
            D2D1_RECT_F r = D2D1::RectF(std::min(mq0.x, mq1.x), std::min(mq0.y, mq1.y), std::max(mq0.x, mq1.x), std::max(mq0.y, mq1.y));
            sel = marqueeBase;
            for (auto& t : shown) {
                D2D1_RECT_F ir = iconRect(cellRect(t.col, t.row));
                if (ir.right > r.left && ir.left < r.right && ir.bottom > r.top && ir.top < r.bottom) sel.insert(t.path);
            }
            invalidate();
            return;
        }
        POINT p;
        GetCursorPos(&p);
        if (!dragStarted && !pressPath.empty() && (std::abs(p.x - pressPt.x) > Si(4) || std::abs(p.y - pressPt.y) > Si(4))) {
            dragStarted = true;
            pressing = false;
            startDrag();
        }
    }
    void onMouseUp(float mx, float my, int button) override {
        if (appMode && pressLight >= 0) {
            int l = lightAt(mx, my), was = pressLight;
            pressLight = -1;
            invalidate();
            if (l == was && l == 0) hideApp();
            if (l == was && l == 1) ShowWindow(hwnd, SW_MINIMIZE);
            return;
        }
        if (!appMode && DesktopWidgetsMouse(2, x + mx, y + my, button)) { invalidate(); return; }
        if (marquee) { marquee = false; ReleaseCapture(); }
        if (pressing && !dragStarted && !pressPath.empty() && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
            sel.clear();
            sel.insert(pressPath);
        }
        pressing = false;
        invalidate();
    }
    void onDoubleClick(float mx, float my) override {
        if (const Item* t = tileAt(mx, my)) openItem(*t);
    }
    void onWheel(float delta) override {
        if (!appMode) {
            POINT p;
            GetCursorPos(&p);
            if (DesktopWidgetsWheel((float)p.x, (float)p.y, delta)) invalidate();
            return;
        }
        scrollY -= delta * S(60);
        clampScroll();
        invalidate();
    }
    void onMouseLeave() override {
        if (appMode && hoverLights) { hoverLights = false; invalidate(); }
    }
    void onCloseRequest() override { if (appMode) hideApp(); }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (appMode) {
            if (searchFocus && renaming.empty()) {
                if (vk == VK_ESCAPE) { if (search.text.empty()) searchFocus = false; else search.text.clear(); layout(); return true; }
                if (vk == VK_RETURN || vk == VK_DOWN) {
                    searchFocus = false;
                    if (!shown.empty()) { sel.clear(); sel.insert(shown[0].path); }
                    invalidate();
                    return true;
                }
                if (!ctrl) { if (search.onKey(vk)) layout(); return true; }
            }
            if (ctrl && vk == 'F') { searchFocus = true; search.caretOn = true; SetTimer(hwnd, 1, 530, nullptr); invalidate(); return true; }
            if (ctrl && vk == 'W') { hideApp(); return true; }
        } else if (DesktopWidgetsKey(vk)) { invalidate(); return true; }
        if (!renaming.empty()) {
            if (vk == VK_RETURN) commitRename(true);
            else if (vk == VK_ESCAPE) commitRename(false);
            else if (edit.onKey(vk)) invalidate();
            return true;
        }
        if (vk == VK_SPACE && !ctrl) {                                     // Quick Look, like the Finder
            std::vector<std::wstring> paths;
            int idx = -1;
            for (auto& t : shown) {
                if (t.isStack) continue;
                if (idx < 0 && sel.count(t.path)) idx = (int)paths.size();
                paths.push_back(t.path);
            }
            if (idx >= 0) quicklook::Show(paths, idx);
            return true;
        }
        if (vk == VK_RETURN || vk == VK_F2) startRename();               // like the Finder: Return renames
        else if (ctrl && vk == 'O') openSelected();
        else if (vk == VK_DELETE || (ctrl && vk == VK_BACK)) trashSelected();
        else if (ctrl && vk == 'A') { sel.clear(); for (auto& t : shown) sel.insert(t.path); invalidate(); }
        else if (ctrl && vk == 'C') copySelected(false);
        else if (ctrl && vk == 'X') copySelected(true);
        else if (ctrl && vk == 'V') paste();
        else if (ctrl && GetKeyState(VK_SHIFT) < 0 && vk == 'N') newFolder(-1, -1);
        else if (vk == VK_ESCAPE) { sel.clear(); invalidate(); }
        return true;
    }
    void onChar(wchar_t c) override {
        if (!appMode && DesktopWidgetsChar(c)) { invalidate(); return; }
        if (!renaming.empty()) { if (edit.onChar(c)) invalidate(); return; }
        if (!appMode || GetKeyState(VK_CONTROL) < 0) return;
        // typing in the window searches (like the Finder's type-ahead, but as a filter)
        if (!searchFocus && (c < 32 || c == 127)) return;
        if (!searchFocus) { searchFocus = true; SetTimer(hwnd, 1, 530, nullptr); }
        if (search.onChar(c)) layout();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        if (appMode) {
            if (msg == WM_NCHITTEST) {
                float mx = (float)(GET_X_LPARAM(lp) - x), my = (float)(GET_Y_LPARAM(lp) - y);
                D2D1_RECT_F wr = win();
                handled = true;
                if (!InRect(wr, mx, my)) return HTTRANSPARENT;
                bool controls = lightAt(mx, my) >= 0 || InRect(searchRect, mx, my) || InRect(D2D1::RectF(sortRect[0].left, sortRect[0].top, sortRect[2].right, sortRect[2].bottom), mx, my);
                if (my < content().top && !controls) return HTCAPTION;
                return HTCLIENT;
            }
            if (msg == WM_NCLBUTTONDBLCLK || msg == WM_NCRBUTTONUP) { handled = true; return 0; }
            if (msg == WM_TIMER && wp == 1) { edit.caretOn = !edit.caretOn; search.caretOn = edit.caretOn; invalidate(); handled = true; }
            if (msg == WM_Q_DESKSCAN) { scan(); handled = true; }
            return 0;
        }
        if (msg == WM_WINDOWPOSCHANGING) {
            // Stay directly above Explorer's desktop, below every app window.
            auto* p = (WINDOWPOS*)lp;
            if (!(p->flags & SWP_NOZORDER)) {
                HWND anchor = bottomAnchor();
                if (anchor == hwnd) p->flags |= SWP_NOZORDER;   // already right above the desktop
                else p->hwndInsertAfter = anchor ? anchor : HWND_BOTTOM;   // never above app windows
            }
            return 0;
        }
        if (msg == WM_TIMER && wp == 1) { edit.caretOn = !edit.caretOn; invalidate(); handled = true; }
        if (msg == WM_TIMER && wp == 2) { keepAtBottom(); handled = true; }
        if (msg == WM_Q_DESKSCAN) { scan(); handled = true; }
        if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE) { place(); layout(); }
        return 0;
    }
    void onActivate(bool active) override {
        if (!active && !renaming.empty()) commitRename(true);
        invalidate();
    }

    // The window that should be directly above us: the one right above Explorer's desktop
    // (Progman and the WorkerW windows next to it).
    HWND bottomAnchor() {
        HWND pm = FindWindowW(L"Progman", nullptr);
        if (!pm) return nullptr;
        HWND a = pm;
        for (HWND p = GetWindow(pm, GW_HWNDPREV); p; p = GetWindow(p, GW_HWNDPREV)) {
            wchar_t cls[32] = L"";
            GetClassNameW(p, cls, 32);
            if (wcscmp(cls, L"WorkerW") != 0) break;
            a = p;
        }
        HWND above = GetWindow(a, GW_HWNDPREV);
        return above ? above : HWND_TOP;
    }
    void keepAtBottom() {
        if (!visible()) return;
        HWND above = bottomAnchor();
        if (above == hwnd) return;
        if (!above) above = HWND_BOTTOM;   // no Explorer desktop: rather hidden than above the apps
        SetWindowPos(hwnd, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    // ---- drag and drop ----
    void startDrag();
    void watch() {
        stopWatch = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE stop = stopWatch;
        HWND target = hwnd;
        std::wstring a = userDir, b = publicDir;
        std::thread([stop, target, a, b] {
            HANDLE hs[3] = {stop, INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
            DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE;
            hs[1] = FindFirstChangeNotificationW(a.c_str(), FALSE, flags);
            if (!b.empty()) hs[2] = FindFirstChangeNotificationW(b.c_str(), FALSE, flags);
            DWORD n = hs[2] != INVALID_HANDLE_VALUE ? 3 : 2;
            for (;;) {
                DWORD r = WaitForMultipleObjects(n, hs, FALSE, INFINITE);
                if (r == WAIT_OBJECT_0 || r == WAIT_FAILED) break;
                FindNextChangeNotification(hs[r - WAIT_OBJECT_0]);
                Sleep(150);   // a copy changes the folder many times: one rescan
                PostMessageW(target, WM_Q_DESKSCAN, 0, 0);
            }
            for (DWORD i = 1; i < n; ++i) FindCloseChangeNotification(hs[i]);
            CloseHandle(stop);
        }).detach();
    }
};

Desk* g_desk = nullptr;

// Drop target of the desktop: files from other apps (copy or move into the desktop or a folder
// on it), and our own icons being moved to another place.
class DropTarget : public IDropTarget {
    LONG ref_ = 1;
    Desk* d_;
    ComPtr<IDropTargetHelper> helper_;
    DWORD allowed_ = 0;
    bool sameVolume_ = false;
public:
    explicit DropTarget(Desk* d) : d_(d) { CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_)); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IDropTarget) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref_); if (!r) delete this; return r; }
    DWORD effectFor(DWORD keys, DWORD allowed, const std::wstring& target) {
        if (d_->selfDrag && target.empty()) return DROPEFFECT_MOVE;   // moving icons on the desktop
        if (keys & MK_CONTROL) return allowed & DROPEFFECT_COPY;
        if (keys & MK_SHIFT) return allowed & DROPEFFECT_MOVE;
        if (keys & MK_ALT) return allowed & DROPEFFECT_LINK;
        if (d_->selfDrag) return allowed & DROPEFFECT_MOVE;
        // Like Explorer: on the same drive move, from another drive copy.
        if (sameVolume_ && (allowed & DROPEFFECT_MOVE)) return DROPEFFECT_MOVE;
        if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
        return allowed & DROPEFFECT_MOVE;
    }
    static bool SameVolume(IDataObject* d, const std::wstring& dir) {
        ComPtr<IShellItemArray> arr;
        ComPtr<IShellItem> it;
        PWSTR p = nullptr;
        bool same = false;
        if (SUCCEEDED(SHCreateShellItemArrayFromDataObject(d, IID_PPV_ARGS(&arr))) && SUCCEEDED(arr->GetItemAt(0, &it)) &&
            SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
            same = PathGetDriveNumberW(p) >= 0 && PathGetDriveNumberW(p) == PathGetDriveNumberW(dir.c_str());
        }
        CoTaskMemFree(p);
        return same;
    }
    std::wstring folderAt(POINTL pt) {
        const Item* t = d_->tileAt((float)(pt.x - d_->x), (float)(pt.y - d_->y));
        if (t && t->dir && !t->isStack && !d_->sel.count(t->path)) return t->path;
        return L"";
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* d, DWORD keys, POINTL pt, DWORD* eff) override {
        allowed_ = *eff;
        sameVolume_ = SameVolume(d, d_->userDir);
        POINT p{pt.x, pt.y};
        if (helper_) helper_->DragEnter(d_->hwnd, d, &p, *eff);
        return DragOver(keys, pt, eff);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* eff) override {
        std::wstring f = folderAt(pt);
        if (f != d_->dropHover) { d_->dropHover = f; d_->invalidate(); }
        *eff = effectFor(keys, allowed_, f);
        POINT p{pt.x, pt.y};
        if (helper_) helper_->DragOver(&p, *eff);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        d_->dropHover.clear();
        d_->invalidate();
        if (helper_) helper_->DragLeave();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD keys, POINTL pt, DWORD* eff) override {
        POINT p{pt.x, pt.y};
        if (helper_) helper_->Drop(d, &p, *eff);
        std::wstring folder = folderAt(pt);
        d_->dropHover.clear();
        DWORD e = effectFor(keys, allowed_, folder);
        int c, r;
        d_->cellFromPoint((float)(pt.x - d_->x), (float)(pt.y - d_->y), c, r);
        if (d_->selfDrag && folder.empty()) {
            // Our own icons: move them to the new place, keeping their arrangement (the window
            // keeps its order: nothing to do there).
            const Item* lead = nullptr;
            for (auto& t : d_->shown) if (t.path == d_->pressPath) lead = &t;
            if (lead && !d_->stacks && !d_->appMode) {
                int dc = c - lead->col, dr = r - lead->row;
                std::set<std::pair<int, int>> taken;
                for (auto& t : d_->shown) if (!d_->sel.count(t.path)) taken.insert({t.col, t.row});
                for (auto& t : d_->shown) {
                    if (!d_->sel.count(t.path)) continue;
                    int nc = std::max(0, t.col + dc), nr = std::clamp(t.row + dr, 0, d_->rows - 1);
                    while (taken.count({nc, nr})) { if (++nr >= d_->rows) { nr = 0; ++nc; } }
                    taken.insert({nc, nr});
                    d_->pos.set(Desk::PosKey(t.name), std::to_wstring(nc) + L"," + std::to_wstring(nr));
                }
                d_->pos.save(d_->posPath());
                d_->layout();
            }
            *eff = DROPEFFECT_NONE;   // nothing moves on disk
            return S_OK;
        }
        d_->dropData(d, folder.empty() ? d_->userDir : folder, e, folder.empty() ? c : -1, r);
        *eff = e;
        return S_OK;
    }
};

class DropSource : public IDropSource {
    LONG ref_ = 1;
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IDropSource) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref_); if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override {
        if (esc) return DRAGDROP_S_CANCEL;
        if (!(keys & (MK_LBUTTON | MK_RBUTTON))) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

void Desk::startDrag() {
    auto v = selectedFiles();
    if (v.empty()) return;
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (auto& p : v) { PIDLIST_ABSOLUTE id = nullptr; if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr))) ids.push_back(id); }
    ComPtr<IShellItemArray> arr;
    ComPtr<IDataObject> d;
    if (!ids.empty() && SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (PCIDLIST_ABSOLUTE_ARRAY)ids.data(), &arr)) &&
        SUCCEEDED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&d)))) {
        selfDrag = true;
        auto* src = new DropSource();
        DWORD eff = 0;
        SHDoDragDrop(hwnd, d.Get(), src, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &eff);
        src->Release();
        selfDrag = false;
        scan();
    }
    for (auto id : ids) CoTaskMemFree(id);
}

bool g_explorerHidden = false;
Desk* g_appy = nullptr;   // DesktopAppy

} // namespace

bool Active() { return g_desk && g_desk->visible(); }

void Start() {
    if (g.testMode && !g.headless) return;
    if (!SettingI(L"macDesktop", 1)) return;
    if (!g_desk) {
        OleInitialize(nullptr);
        g_desk = new Desk();
        g_desk->init();
        if (!g.headless) {
            g_desk->dropTarget = new DropTarget(g_desk);
            RegisterDragDrop(g_desk->hwnd, g_desk->dropTarget);
        }
    }
    g_desk->stacks = SettingI(L"deskStacks", 0) != 0;
    g_desk->place();
    g_desk->scan();
    if (!g.headless) {
        desk::SetIconsVisible(false);   // Explorer's own icons; they come back in Stop()
        sys::NoteDesktopIconsHidden(true);
        g_explorerHidden = true;
        g_desk->watch();
        SetTimer(g_desk->hwnd, 2, 1000, nullptr);
    }
    g_desk->show(true, false);
    g_desk->keepAtBottom();
    Log(L"mac desktop: %d items", (int)g_desk->files.size());
}

void Stop() {
    if (g_appy && g_appy->visible()) g_appy->hideApp();
    if (!g_desk) return;
    if (g_desk->stopWatch) { SetEvent(g_desk->stopWatch); g_desk->stopWatch = nullptr; }
    KillTimer(g_desk->hwnd, 2);
    g_desk->show(false);
    CloseWidgetsGallery();
    if (g_explorerHidden) {
        sys::ShowExplorerDesktopIcons();   // at once: QuasarOS may be about to exit
        sys::NoteDesktopIconsHidden(false);
        g_explorerHidden = false;
    }
}

void ApplySettings() {
    bool on = SettingI(L"macDesktop", 1) != 0;
    if (on && !Active()) Start();
    else if (!on && Active()) Stop();
    else if (on && g_desk) { g_desk->stacks = SettingI(L"deskStacks", 0) != 0; g_desk->layout(); }
}

void Refresh() {
    if (Active()) g_desk->invalidate();
    if (g_appy && g_appy->visible()) g_appy->invalidate();
}

// ---- DesktopAppy ----
bool AppyOpen() { return g_appy && g_appy->visible(); }

void ShowAppy() {
    if (g.testMode && !g.headless) return;
    if (!g_appy) {
        OleInitialize(nullptr);
        g_appy = new Desk();
        g_appy->appMode = true;
        g_appy->init();
        g_appy->sortBy = std::clamp(SettingI(L"appySort", 0), 0, 2);
        g_appy->place();
        if (!g.headless) {
            g_appy->dropTarget = new DropTarget(g_appy);
            RegisterDragDrop(g_appy->hwnd, g_appy->dropTarget);
        }
    }
    if (!g_appy->visible()) {
        g_appy->scrollY = 0;
        g_appy->scan();
        if (!g.headless && !g_appy->stopWatch) g_appy->watch();
        g_appy->show(true, true);
        Log(L"DesktopAppy: %d items", (int)g_appy->files.size());
    }
    if (IsIconic(g_appy->hwnd)) ShowWindow(g_appy->hwnd, SW_RESTORE);
    if (!g.headless) apps::ForceForeground(g_appy->hwnd);
    RefreshDock();
}

void HideAppy() { if (AppyOpen()) g_appy->hideApp(); }

void ToggleAppy() {
    if (AppyOpen() && GetForegroundWindow() == g_appy->hwnd) HideAppy();
    else ShowAppy();
}

// Tests (headless): search text and sort order of the window.
void AppyTest(const std::wstring& searchText, int sort) {
    ShowAppy();
    if (sort >= 0) g_appy->sortBy = sort;
    g_appy->search.text = searchText;
    g_appy->searchFocus = !searchText.empty();
    g_appy->layout();
}

void Relayout() { if (Active()) { g_desk->place(); g_desk->layout(); } }

} // namespace macdesk
} // namespace q
