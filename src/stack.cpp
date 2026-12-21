// QuasarOS - the Downloads stack of the Dock (macOS "grid" view): the newest files of the
// Downloads folder in a glass panel above the Dock icon. A click opens a file; the button at
// the bottom opens the folder in "Dateien".
#include "shell.h"
#include "glass.h"

namespace q {

void ShowDownloadsStack(int anchorX, int anchorTop);
void StackOnGlobalClick(POINT p);

namespace {

struct File { std::wstring path, name; FILETIME when{}; };

class Stack : public Layer {
public:
    bool open = false;
    Spring appear;
    std::wstring folder;
    std::vector<File> files;
    int hover = -1;
    bool hoverOpen = false;
    double closedAt = 0;
    float cellW = 0, cellH = 0, pad = 0, footH = 0;
    float iconX = 0;                // the Dock icon, layer-local
    int cols = 5, rows = 0;

    float margin() const { return S(glassParams.shadowRadius) + S(10); }

    void init() {
        create(L"QuasarOS Stack", false);
        appear.stiffness = 520;
        appear.damping = 34;
        shell.add(this);
    }

    void load() {
        files.clear();
        PWSTR p = nullptr;
        folder.clear();
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) { folder = p; CoTaskMemFree(p); }
        if (folder.empty()) return;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
            std::wstring n = fd.cFileName;
            if (n == L"desktop.ini") continue;
            files.push_back({folder + L"\\" + n, n, fd.ftLastWriteTime});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return CompareFileTime(&a.when, &b.when) > 0; });
        if (files.size() > 15) files.resize(15);
    }

    void layout(int anchorX, int anchorTop) {
        pad = S(14);
        cellW = S(96);
        cellH = S(100);
        footH = S(40);
        cols = files.size() >= 5 ? 5 : std::max<int>(3, (int)files.size());
        rows = files.empty() ? 1 : ((int)files.size() + cols - 1) / cols;
        float pw = pad * 2 + cellW * cols, ph = pad + S(30) + cellH * rows + footH;
        float mg = margin();
        int W = (int)std::ceil(pw + 2 * mg), H = (int)std::ceil(ph + 2 * mg);
        RECT mon = g.monitor;
        int lx = std::clamp(anchorX - W / 2, (int)mon.left + Si(8) - (int)mg, (int)mon.right - W - Si(8) + (int)mg);
        setBounds(lx, anchorTop - H + (int)mg - Si(10), W, H);
        iconX = (float)(anchorX - x);
    }

    D2D1_RECT_F panel() const { float m = margin(); return D2D1::RectF(m, m, (float)w - m, (float)h - m); }
    D2D1_RECT_F cell(int i) const {
        D2D1_RECT_F p = panel();
        int r = i / cols, c = i % cols;
        float l = p.left + pad + cellW * c, t = p.top + S(30) + cellH * r;
        return D2D1::RectF(l, t, l + cellW, t + cellH);
    }
    D2D1_RECT_F openButton() const {
        D2D1_RECT_F p = panel();
        return D2D1::RectF(p.left + pad, p.bottom - footH + S(6), p.right - pad, p.bottom - S(10));
    }

    void toggle(int anchorX, int anchorTop) {
        if (open) { close(); return; }
        if (NowSeconds() - closedAt < 0.3) return;
        load();
        layout(anchorX, anchorTop);
        open = true;
        hover = -1;
        appear.snap(0);
        appear.target = 1;
        show(true);
        invalidate();
    }
    void close() {
        if (!open) return;
        open = false;
        closedAt = NowSeconds();
        appear.target = 0;
        invalidate();
    }

    void update(float dt) override {
        appear.step(dt);
        if (!open && appear.x < 0.02f && visible()) show(false);
    }
    bool animating() const override { return !appear.settled(); }
    D2D1_RECT_F inkRect() const override { return panel(); }
    // The glass grows out of the Dock icon and flows back into it.
    D2D1_RECT_F glassRect() const { return MixRect(RectF(iconX - S(22), panel().bottom - S(8), S(44), S(22)), panel(), appear.x); }

    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = glassRect();
        s.radius = S(11) + S(13) * std::clamp(appear.x, 0.0f, 1.0f);
        s.opacity = std::clamp(appear.x * 5, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.24f;
        out.push_back(s);
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp((appear.x - 0.45f) / 0.5f, 0.0f, 1.0f);
        if (a <= 0) return;
        dc->PushAxisAlignedClip(glassRect(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        bool dark = g.dark;
        D2D1_COLOR_F fg = dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.85f * a);
        D2D1_COLOR_F dim = dark ? Rgba(1, 1, 1, 0.5f * a) : Rgba(0, 0, 0, 0.45f * a);
        D2D1_RECT_F p = panel();
        DrawText(dc, T(L"Downloads", L"Downloads"), Font(S(13), Weight::Bold), D2D1::RectF(p.left + pad + S(4), p.top + S(8), p.right - pad, p.top + S(28)), fg);
        if (files.empty())
            DrawText(dc, T(L"Keine Dateien", L"No Files"), Font(S(13), Weight::Regular, true), cell(cols / 2), dim);
        for (int i = 0; i < (int)files.size(); ++i) {
            D2D1_RECT_F c = cell(i);
            if (i == hover) {
                D2D1_ROUNDED_RECT rr{D2D1::RectF(c.left + S(3), c.top + S(2), c.right - S(3), c.bottom - S(2)), S(12), S(12)};
                dc->FillRoundedRectangle(rr, Brush(dc, dark ? Rgba(1, 1, 1, 0.12f * a) : Rgba(0, 0, 0, 0.07f * a)));
            }
            float icon = S(52), cx = (c.left + c.right) / 2;
            if (ID2D1Bitmap* b = IconFor(dc, files[i].path, (int)icon))
                dc->DrawBitmap(b, D2D1::RectF(cx - icon / 2, c.top + S(8), cx + icon / 2, c.top + S(8) + icon), a);
            DrawText(dc, files[i].name, Font(S(11), Weight::Regular, true), D2D1::RectF(c.left + S(6), c.top + S(64), c.right - S(6), c.bottom - S(4)), fg, true);
        }
        D2D1_RECT_F b = openButton();
        D2D1_ROUNDED_RECT br{b, S(10), S(10)};
        dc->FillRoundedRectangle(br, Brush(dc, dark ? Rgba(1, 1, 1, (hoverOpen ? 0.16f : 0.09f) * a) : Rgba(0, 0, 0, (hoverOpen ? 0.10f : 0.05f) * a)));
        DrawText(dc, apps::FilesEnabled() ? T(L"In „Dateien“ öffnen", L"Open in “Dateien”") : T(L"Im Explorer öffnen", L"Open in Explorer"),
                 Font(S(12), Weight::Medium, true), b, fg);
        dc->PopAxisAlignedClip();
    }

    int cellAt(float mx, float my) const {
        for (int i = 0; i < (int)files.size(); ++i) {
            D2D1_RECT_F c = cell(i);
            if (mx >= c.left && mx < c.right && my >= c.top && my < c.bottom) return i;
        }
        return -1;
    }
    bool inOpen(float mx, float my) const {
        D2D1_RECT_F b = openButton();
        return mx >= b.left && mx < b.right && my >= b.top && my < b.bottom;
    }
    void onMouseMove(float mx, float my) override {
        int i = cellAt(mx, my);
        bool o = inOpen(mx, my);
        if (i != hover || o != hoverOpen) { hover = i; hoverOpen = o; invalidate(); }
    }
    void onMouseLeave() override { if (hover >= 0 || hoverOpen) { hover = -1; hoverOpen = false; invalidate(); } }
    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (inOpen(mx, my)) {
            close();
            if (apps::FilesEnabled()) apps::OpenInFiles(folder);
            else apps::Open(folder);
            return;
        }
        int i = cellAt(mx, my);
        if (i >= 0) {
            std::wstring path = files[i].path;
            close();
            apps::Open(path);
        }
    }
};

Stack* g_stack = nullptr;

} // namespace

void ShowDownloadsStack(int anchorX, int anchorTop) {
    if (!g_stack) { g_stack = new Stack(); g_stack->init(); }
    g_stack->toggle(anchorX, anchorTop);
}

void StackOnGlobalClick(POINT p) {
    if (!g_stack || !g_stack->open) return;
    RECT r{g_stack->x, g_stack->y, g_stack->x + g_stack->w, g_stack->y + g_stack->h};
    if (!PtInRect(&r, p)) g_stack->close();
}

} // namespace q
