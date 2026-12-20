// QuasarOS - clipboard history (see clipboard.h).
#include "clipboard.h"
#include <deque>

namespace q::clip {

namespace {
std::deque<Entry> g_items;
HWND g_listener = nullptr;
int g_nextId = 1;
bool g_selfSet = false;          // our own Restore(): no new entry
const size_t kMax = 50, kMaxImages = 10, kMaxImageBytes = 40u << 20;

bool Private() {
    static UINT ex = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static UINT can = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    static UINT ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    if (IsClipboardFormatAvailable(ex) || IsClipboardFormatAvailable(ignore)) return true;
    if (IsClipboardFormatAvailable(can)) {
        if (HANDLE h = GetClipboardData(can)) {
            if (auto* p = (const DWORD*)GlobalLock(h)) {
                bool no = GlobalSize(h) >= sizeof(DWORD) && *p == 0;
                GlobalUnlock(h);
                if (no) return true;
            }
        }
    }
    return false;
}

bool OpenCb() {
    for (int i = 0; i < 5; ++i) {
        if (OpenClipboard(g_listener)) return true;
        Sleep(15);
    }
    return false;
}

// A small preview of a CF_DIB (uncompressed 24 or 32 bit), longest side 64 pixels.
void MakeThumb(Entry& e) {
    if (e.dib.size() < sizeof(BITMAPINFOHEADER)) return;
    auto* bi = (const BITMAPINFOHEADER*)e.dib.data();
    int w = bi->biWidth, h = std::abs(bi->biHeight), bpp = bi->biBitCount;
    if (w <= 0 || h <= 0 || (bpp != 24 && bpp != 32) || (bi->biCompression != BI_RGB && bi->biCompression != BI_BITFIELDS)) return;
    size_t off = bi->biSize + (bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0);
    size_t stride = ((size_t)w * bpp / 8 + 3) & ~(size_t)3;
    if (off + stride * h > e.dib.size()) return;
    e.w = w; e.h = h;
    float k = 64.0f / std::max(w, h);
    e.tw = std::max(1, (int)(w * k)); e.th = std::max(1, (int)(h * k));
    e.thumb.resize((size_t)e.tw * e.th);
    bool bottomUp = bi->biHeight > 0;
    // 32-bit clipboard pictures often carry no alpha: treat an all-zero alpha as opaque
    bool anyAlpha = false;
    if (bpp == 32)
        for (int y = 0; y < h && !anyAlpha; y += std::max(1, h / 16))
            for (int x = 0; x < w; x += std::max(1, w / 16))
                if (e.dib[off + (size_t)y * stride + (size_t)x * 4 + 3]) { anyAlpha = true; break; }
    for (int ty = 0; ty < e.th; ++ty) {
        int sy = std::min(h - 1, (int)(ty / k));
        int row = bottomUp ? h - 1 - sy : sy;
        for (int tx = 0; tx < e.tw; ++tx) {
            int sx = std::min(w - 1, (int)(tx / k));
            const BYTE* p = e.dib.data() + off + (size_t)row * stride + (size_t)sx * (bpp / 8);
            BYTE a = bpp == 32 && anyAlpha ? p[3] : 255;
            uint32_t b = p[0] * a / 255, g2 = p[1] * a / 255, r = p[2] * a / 255;
            e.thumb[(size_t)ty * e.tw + tx] = (uint32_t)a << 24 | r << 16 | g2 << 8 | b;
        }
    }
}

void Push(Entry e) {
    GetLocalTime(&e.at);
    e.id = g_nextId++;
    g_items.push_front(std::move(e));
    while (g_items.size() > kMax) g_items.pop_back();
    size_t imgs = 0;
    for (auto it = g_items.begin(); it != g_items.end();) {
        if (it->image && ++imgs > kMaxImages) it = g_items.erase(it);
        else ++it;
    }
}
} // namespace

void Start(HWND listener) {
    g_listener = listener;
    if (listener) AddClipboardFormatListener(listener);
}

void Stop() {
    if (g_listener) RemoveClipboardFormatListener(g_listener);
    g_listener = nullptr;
    g_items.clear();
}

void OnUpdate() {
    if (g_selfSet) { g_selfSet = false; return; }
    if (!SettingI(L"clipHistory", 1) || !g_listener) return;
    if (!OpenCb()) return;
    if (Private()) { CloseClipboard(); return; }
    Entry e;
    bool have = false;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (auto* p = (const wchar_t*)GlobalLock(h)) {
                size_t n = wcsnlen(p, GlobalSize(h) / sizeof(wchar_t));
                if (n > 0 && n <= 100000) { e.text.assign(p, n); have = e.text.find_first_not_of(L" \t\r\n") != std::wstring::npos; }
                GlobalUnlock(h);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        if (HANDLE h = GetClipboardData(CF_DIB)) {
            size_t n = GlobalSize(h);
            if (n > sizeof(BITMAPINFOHEADER) && n <= kMaxImageBytes) {
                if (auto* p = (const BYTE*)GlobalLock(h)) {
                    e.dib.assign(p, p + n);
                    GlobalUnlock(h);
                    e.image = true;
                    MakeThumb(e);
                    have = e.w > 0;
                }
            }
        }
    }
    CloseClipboard();
    if (!have) return;
    if (!e.image) {
        // the same text again: it moves to the top
        for (auto it = g_items.begin(); it != g_items.end(); ++it)
            if (!it->image && it->text == e.text) { g_items.erase(it); break; }
    }
    Push(std::move(e));
}

std::vector<Entry> Items() { return std::vector<Entry>(g_items.begin(), g_items.end()); }

bool Restore(int id) {
    auto it = std::find_if(g_items.begin(), g_items.end(), [id](const Entry& e) { return e.id == id; });
    if (it == g_items.end() || !OpenCb()) return false;
    EmptyClipboard();
    bool ok = false;
    if (it->image) {
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, it->dib.size())) {
            memcpy(GlobalLock(h), it->dib.data(), it->dib.size());
            GlobalUnlock(h);
            ok = SetClipboardData(CF_DIB, h) != nullptr;
            if (!ok) GlobalFree(h);
        }
    } else {
        size_t bytes = (it->text.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            memcpy(GlobalLock(h), it->text.c_str(), bytes);
            GlobalUnlock(h);
            ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
            if (!ok) GlobalFree(h);
        }
    }
    CloseClipboard();
    if (ok) {
        g_selfSet = true;
        Entry e = *it;
        g_items.erase(it);
        g_items.push_front(std::move(e));
        GetLocalTime(&g_items.front().at);
    }
    return ok;
}

void Clear() { g_items.clear(); }

// Tests (headless): an entry without touching the real clipboard; a test picture is a gradient.
void TestAdd(const std::wstring& text, bool picture) {
    Entry e;
    if (picture) {
        int w = 120, h = 80;
        e.dib.resize(sizeof(BITMAPINFOHEADER) + (size_t)w * h * 4);
        auto* bi = (BITMAPINFOHEADER*)e.dib.data();
        bi->biSize = sizeof(BITMAPINFOHEADER); bi->biWidth = w; bi->biHeight = h; bi->biPlanes = 1; bi->biBitCount = 32; bi->biCompression = BI_RGB;
        BYTE* px = e.dib.data() + sizeof(BITMAPINFOHEADER);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { BYTE* p = px + ((size_t)y * w + x) * 4; p[0] = (BYTE)(x * 2); p[1] = (BYTE)(y * 3); p[2] = 200; p[3] = 0; }
        e.image = true;
        MakeThumb(e);
    } else {
        e.text = text;
    }
    Push(std::move(e));
}

} // namespace q::clip
