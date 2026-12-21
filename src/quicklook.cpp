// QuasarOS - Quick Look: the space bar shows a file without opening it (on the desktop, in
// DesktopAppy and in Explorer windows). Pictures, videos and music with playback, text and code,
// PDFs and Office files (their preview picture), folders; arrow keys go to the next file.
#include "appwin.h"
#include "quicklook.h"
#include "apps.h"
#include "qapps.h"
#include "textfield.h"
#include "shell.h"
#include "markup.h"
#include "livetext.h"
#include "island.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <shobjidl.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <fstream>
#include <sstream>
#include <thread>
#include <atomic>
#include <mutex>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")

namespace q::quicklook {

enum Kind { kNone, kImage, kVideo, kAudio, kText, kCode, kFolder, kThumb, kOther };

static std::wstring Ext(const std::wstring& p) {
    size_t d = p.find_last_of(L'.'), s = p.find_last_of(L"\\/");
    if (d == std::wstring::npos || (s != std::wstring::npos && d < s)) return L"";
    return ToLower(p.substr(d + 1));
}

static Kind KindOf(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return kFolder;
    std::wstring e = Ext(path);
    static const wchar_t* img[] = {L"jpg", L"jpeg", L"png", L"gif", L"bmp", L"tif", L"tiff", L"webp", L"ico", L"heic", L"heif", L"jfif", L"avif"};
    static const wchar_t* vid[] = {L"mp4", L"mov", L"m4v", L"mkv", L"avi", L"wmv", L"webm", L"mpg", L"mpeg", L"3gp"};
    static const wchar_t* aud[] = {L"mp3", L"wav", L"m4a", L"aac", L"flac", L"wma", L"ogg", L"opus"};
    static const wchar_t* txt[] = {L"txt", L"md", L"log", L"csv", L"tsv", L"rtf"};
    static const wchar_t* code[] = {L"c", L"h", L"cpp", L"hpp", L"cc", L"cs", L"java", L"kt", L"js", L"ts", L"tsx", L"jsx", L"json", L"xml", L"html", L"htm",
                                    L"css", L"scss", L"py", L"rs", L"go", L"rb", L"php", L"sh", L"bat", L"cmd", L"ps1", L"ini", L"cfg", L"conf", L"yaml",
                                    L"yml", L"toml", L"sql", L"lua", L"swift", L"gradle", L"properties", L"inc", L"rc", L"mmp"};
    for (auto* x : img) if (e == x) return kImage;
    for (auto* x : vid) if (e == x) return kVideo;
    for (auto* x : aud) if (e == x) return kAudio;
    for (auto* x : txt) if (e == x) return kText;
    for (auto* x : code) if (e == x) return kCode;
    if (e == L"pdf" || e == L"docx" || e == L"doc" || e == L"xlsx" || e == L"pptx" || e == L"psd" || e == L"svg" || e == L"lnk" || e == L"url") return kThumb;
    return kOther;
}

// ---- media playback (Media Foundation's media engine, frames copied through a WIC bitmap) ----

class Player;
struct Notify : public IMFMediaEngineNotify {
    std::atomic<ULONG> ref{1};
    Player* owner = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) { *p = this; AddRef(); return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = --ref; if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD ev, DWORD_PTR, DWORD) override;
};

class Player {
public:
    ComPtr<IMFMediaEngine> engine;
    Notify* notify = nullptr;
    std::atomic<bool> ready{false}, ended{false}, failed{false};
    HWND wnd = nullptr;
    ComPtr<IWICBitmap> frame;
    ComPtr<ID2D1Bitmap> bmp;
    DWORD vw = 0, vh = 0;

    bool open(const std::wstring& path, HWND notifyWnd) {
        static bool mf = SUCCEEDED(MFStartup(MF_VERSION));
        if (!mf) return false;
        wnd = notifyWnd;
        ComPtr<IMFMediaEngineClassFactory> f;
        if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
        ComPtr<IMFAttributes> attr;
        MFCreateAttributes(&attr, 2);
        notify = new Notify();
        notify->owner = this;
        attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify);
        attr->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
        if (FAILED(f->CreateInstance(0, attr.Get(), &engine))) return false;
        BSTR src = SysAllocString(path.c_str());
        HRESULT hr = engine->SetSource(src);
        SysFreeString(src);
        if (FAILED(hr)) return false;
        engine->Play();
        return true;
    }
    void close() {
        if (engine) { engine->Shutdown(); engine.Reset(); }
        if (notify) { notify->owner = nullptr; notify->Release(); notify = nullptr; }
        frame.Reset();
        bmp.Reset();
        ready = ended = failed = false;
    }
    ~Player() { close(); }
    bool playing() const { return engine && !engine->IsPaused() && !ended; }
    double pos() const { return engine ? engine->GetCurrentTime() : 0; }
    double dur() const { double d = engine ? engine->GetDuration() : 0; return std::isfinite(d) ? d : 0; }
    void toggle() { if (!engine) return; if (engine->IsPaused() || ended) { if (ended) engine->SetCurrentTime(0); ended = false; engine->Play(); } else engine->Pause(); }
    void seek(double t) { if (engine) engine->SetCurrentTime(std::clamp(t, 0.0, dur())); }

    // pulls the newest video frame into bmp (UI thread)
    void pull(ID2D1DeviceContext* dc) {
        if (!engine || !ready) return;
        if (!vw) { engine->GetNativeVideoSize(&vw, &vh); }
        if (!vw || !vh) return;
        LONGLONG pts = 0;
        if (engine->OnVideoStreamTick(&pts) != S_OK && bmp) return;
        // a frame of at most 1280 px width (copying full 4K frames would be slow)
        UINT fw = vw, fh = vh;
        if (fw > 1280) { fh = (UINT)((double)fh * 1280 / fw); fw = 1280; }
        if (!frame) gfx.wic->CreateBitmap(fw, fh, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &frame);
        if (!frame) return;
        RECT dst{0, 0, (LONG)fw, (LONG)fh};
        MFARGB bg{0, 0, 0, 255};
        if (FAILED(engine->TransferVideoFrame(frame.Get(), nullptr, &dst, &bg))) return;
        WICRect lr{0, 0, (INT)fw, (INT)fh};
        ComPtr<IWICBitmapLock> lock;
        if (FAILED(frame->Lock(&lr, WICBitmapLockRead, &lock))) return;
        UINT stride = 0, size = 0;
        BYTE* data = nullptr;
        lock->GetStride(&stride);
        lock->GetDataPointer(&size, &data);
        if (!bmp) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            dc->CreateBitmap(D2D1::SizeU(fw, fh), data, stride, bp, &bmp);
        } else bmp->CopyFromMemory(nullptr, data, stride);
    }
};

HRESULT Notify::EventNotify(DWORD ev, DWORD_PTR, DWORD) {
    Player* p = owner;
    if (!p) return S_OK;
    if (ev == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA || ev == MF_MEDIA_ENGINE_EVENT_CANPLAY) p->ready = true;
    else if (ev == MF_MEDIA_ENGINE_EVENT_ENDED) p->ended = true;
    else if (ev == MF_MEDIA_ENGINE_EVENT_ERROR) p->failed = true;
    if (p->wnd) PostMessageW(p->wnd, WM_APP + 91, 0, 0);
    return S_OK;
}

// ---- the window ------------------------------------------------------------------------------

class QuickLookWin : public AppWindow {
public:
    std::vector<std::wstring> items;
    int index = 0;
    // "can Markup open it" asked once per shown file, not on every paint (a dropped share would stall the UI)
    std::wstring markPath;
    bool markOk = false;
    bool markOkFor(const std::wstring& p) {
        if (p != markPath) { markPath = p; markOk = markup::CanOpen(p); }
        return markOk;
    }
    Kind kind = kNone;
    // picture
    std::atomic<int> loadGen{0};
    std::mutex mx;
    std::vector<uint8_t> px;
    UINT pw = 0, ph = 0;
    bool pxReady = false, pxFailed = false;
    ComPtr<ID2D1Bitmap> picture;
    // text
    std::wstring text;
    ComPtr<IDWriteTextLayout> textLay;
    float textScroll = 0;
    // folder
    int folderCount = -1;
    uint64_t folderBytes = 0;
    // file facts
    uint64_t bytes = 0;
    double modified = 0;
    std::wstring openWith;
    // media
    Player player;
    D2D1_RECT_F playBtn{}, scrub{}, openBtn{}, closeBtn{}, markBtn{}, textBtn{};
    bool ocrBusy = false;
    bool scrubbing = false;

    QuickLookWin() { key = L"quasaros.quicklook"; toolbarH = 44; contentW = 760; contentH = 520; }
    std::wstring windowTitle() const override {
        if (items.empty()) return L"Quick Look";
        std::wstring p = items[index];
        size_t s = p.find_last_of(L"\\/");
        return s == std::wstring::npos ? p : p.substr(s + 1);
    }

    void load(int i) {
        player.close();
        markPath.clear();   // asked again for every shown picture
        index = std::clamp(i, 0, (int)items.size() - 1);
        const std::wstring& path = items[index];
        kind = KindOf(path);
        picture.Reset();
        textLay.Reset();
        text.clear();
        textScroll = 0;
        folderCount = -1;
        folderBytes = 0;
        {
            std::lock_guard<std::mutex> l(mx);
            px.clear(); pw = ph = 0; pxReady = pxFailed = false;
        }
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        bytes = 0; modified = 0;
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) {
            bytes = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            ULARGE_INTEGER u{fa.ftLastWriteTime.dwLowDateTime, fa.ftLastWriteTime.dwHighDateTime};
            modified = (double)(u.QuadPart - 116444736000000000ULL) / 1e7;
        }
        openWith.clear();
        std::wstring e = Ext(path);
        if (!e.empty() && kind != kFolder) {
            wchar_t name[260] = L"";
            DWORD n = 260;
            wchar_t exe[MAX_PATH] = L"";
            DWORD en = MAX_PATH;
            bool assoc = SUCCEEDED(AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, (L"." + e).c_str(), nullptr, exe, &en)) &&
                         ToLower(exe).find(L"openwith.exe") == std::wstring::npos;   // no app chosen yet: just "Open"
            if (assoc && SUCCEEDED(AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_FRIENDLYAPPNAME, (L"." + e).c_str(), nullptr, name, &n))) openWith = name;
        }
        int gen = ++loadGen;
        if (kind == kImage) {
            std::thread([this, path, gen] { decode(path, gen); }).detach();
            contentW = 760; contentH = 560;
        } else if (kind == kText || kind == kCode) {
            readText(path);
            contentW = 780; contentH = 600;
        } else if (kind == kVideo || kind == kAudio) {
            bool ok = player.open(path, g.headless ? nullptr : hwnd);
            if (!ok) kind = kThumb;
            contentW = kind == kVideo ? 860 : 520; contentH = kind == kVideo ? 560 : 420;
        } else if (kind == kFolder) {
            std::thread([this, path, gen] {
                int n = 0; uint64_t b = 0;
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                        ++n;
                        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) b += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                    } while (FindNextFileW(h, &fd) && n < 100000);
                    FindClose(h);
                }
                PostToMain([this, n, b, gen] { if (gen == loadGen) { folderCount = n; folderBytes = b; invalidate(); } });
            }).detach();
            contentW = 520; contentH = 380;
        } else {
            contentW = kind == kThumb ? 640 : 520; contentH = kind == kThumb ? 600 : 380;
        }
        if (hwnd) { SetWindowTextW(hwnd, windowTitle().c_str()); resize(); }
        invalidate();
    }

    void resize() {
        int Wi = (int)(S(contentW) + 2 * M()), Hi = (int)(S(contentH) + 2 * M());
        RECT m = g.monitor;
        int nx = visible() ? x + (w - Wi) / 2 : m.left + (m.right - m.left - Wi) / 2;
        int ny = visible() ? y + (h - Hi) / 2 : (int)m.top + std::max(0, (int)(m.bottom - m.top - Hi) / 2 - Si(10));
        nx = std::clamp(nx, (int)m.left, std::max((int)m.left, (int)m.right - Wi));
        ny = std::clamp(ny, (int)m.top, std::max((int)m.top, (int)m.bottom - Hi));
        setBounds(nx, ny, Wi, Hi);
        setHitRegion({{win(), S(14)}});
    }

    void decode(const std::wstring& path, int gen) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool ok = false;
        std::vector<uint8_t> buf;
        UINT W = 0, H = 0;
        {
            ComPtr<IWICImagingFactory> f;
            ComPtr<IWICBitmapDecoder> dec;
            ComPtr<IWICBitmapFrameDecode> fr;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
                SUCCEEDED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &fr))) {
                UINT sw = 0, sh = 0;
                fr->GetSize(&sw, &sh);
                // fits the largest window size
                double sc = std::min(1.0, std::min(2400.0 / std::max(1u, sw), 1600.0 / std::max(1u, sh)));
                W = std::max(1u, (UINT)(sw * sc)); H = std::max(1u, (UINT)(sh * sc));
                ComPtr<IWICBitmapSource> src = fr;
                // camera pictures: turn them upright
                ComPtr<IWICBitmapFlipRotator> rot;
                ComPtr<IWICMetadataQueryReader> md;
                USHORT orient = 1;
                if (SUCCEEDED(fr->GetMetadataQueryReader(&md))) {
                    PROPVARIANT v;
                    PropVariantInit(&v);
                    if (SUCCEEDED(md->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) orient = v.uiVal;
                    PropVariantClear(&v);
                }
                ComPtr<IWICBitmapScaler> scl;
                ComPtr<IWICFormatConverter> conv;
                if (SUCCEEDED(f->CreateBitmapScaler(&scl)) && SUCCEEDED(scl->Initialize(src.Get(), W, H, WICBitmapInterpolationModeHighQualityCubic))) src = scl;
                WICBitmapTransformOptions opt = orient == 3 ? WICBitmapTransformRotate180 : orient == 6 ? WICBitmapTransformRotate90 : orient == 8 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0;
                if (opt != WICBitmapTransformRotate0 && SUCCEEDED(f->CreateBitmapFlipRotator(&rot)) && SUCCEEDED(rot->Initialize(src.Get(), opt))) {
                    src = rot;
                    if (opt != WICBitmapTransformRotate180) std::swap(W, H);
                }
                if (SUCCEEDED(f->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                    buf.resize((size_t)W * H * 4);
                    ok = SUCCEEDED(conv->CopyPixels(nullptr, W * 4, (UINT)buf.size(), buf.data()));
                }
            }
        }
        CoUninitialize();
        PostToMain([this, gen, ok, W, H, b = std::move(buf)]() mutable {
            if (gen != loadGen) return;
            {
                std::lock_guard<std::mutex> l(mx);
                px = std::move(b); pw = W; ph = H; pxReady = ok; pxFailed = !ok;
            }
            if (!ok) kind = kThumb;
            else {
                // the window takes the picture's shape
                double maxW = 1100, maxH = 720, a = (double)W / std::max(1u, H);
                double cw = std::min(maxW, maxH * a), ch = cw / a;
                if (ch > maxH) { ch = maxH; cw = ch * a; }
                contentW = (float)std::max(360.0, cw);
                contentH = (float)std::max(260.0, ch) + toolbarH;
                resize();
            }
            invalidate();
        });
    }

    void readText(const std::wstring& path) {
        std::ifstream f(path, std::ios::binary);
        std::string raw(300 * 1024, '\0');
        f.read(raw.data(), (std::streamsize)raw.size());
        raw.resize((size_t)f.gcount());
        if (raw.size() >= 2 && (uint8_t)raw[0] == 0xFF && (uint8_t)raw[1] == 0xFE) text.assign((const wchar_t*)(raw.data() + 2), (raw.size() - 2) / 2);
        else {
            if (raw.size() >= 3 && (uint8_t)raw[0] == 0xEF && (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF) raw.erase(0, 3);
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), nullptr, 0);
            if (n > 0) { text.resize(n); MultiByteToWideChar(CP_UTF8, 0, raw.data(), (int)raw.size(), text.data(), n); }
            else { n = MultiByteToWideChar(CP_ACP, 0, raw.data(), (int)raw.size(), nullptr, 0); text.resize(n); MultiByteToWideChar(CP_ACP, 0, raw.data(), (int)raw.size(), text.data(), n); }
        }
        std::wstring clean;
        clean.reserve(text.size());
        for (wchar_t c : text) { if (c == L'\r') continue; if (c == L'\t') { clean += L"    "; continue; } if (c < 32 && c != L'\n') continue; clean += c; }
        text = clean;
        if (bytes > raw.size()) text += T(L"\n\n\u2026 (gekürzt)", L"\n\n\u2026 (truncated)");
    }

    static std::wstring Size(uint64_t b) {
        const wchar_t* u[] = {L"Byte", L"KB", L"MB", L"GB", L"TB"};
        double v = (double)b;
        int i = 0;
        while (v >= 1000 && i < 4) { v /= 1000; ++i; }
        wchar_t buf[48];
        swprintf_s(buf, i == 0 ? L"%.0f %s" : L"%.1f %s", v, u[i]);
        std::wstring s = buf;
        if (g.lang == Lang::de) for (auto& c : s) if (c == L'.') c = L',';
        return s;
    }
    static std::wstring Clock(double s) {
        int t = (int)s;
        wchar_t b[24];
        if (t >= 3600) swprintf_s(b, L"%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
        else swprintf_s(b, L"%d:%02d", t / 60, t % 60);
        return b;
    }

    bool animating() const override { return player.engine && player.playing(); }
    void update(float) override {}
    bool toolbarControl(float px2, float py2) const override { return PtIn(openBtn, px2, py2) || PtIn(closeBtn, px2, py2) || PtIn(markBtn, px2, py2) || PtIn(textBtn, px2, py2); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2;
        std::wstring label = openWith.empty() ? T(L"Öffnen", L"Open") : TF(L"Mit %s öffnen", L"Open with %s", openWith);
        float bw = std::min(S(260), MeasureText(label, Font(S(12.5f), Weight::Medium, true)).width + S(26));
        openBtn = D2D1::RectF(r.right - S(14) - bw, cy - S(13), r.right - S(14), cy + S(13));
        DrawPushButton(dc, openBtn, label, false, hot(openBtn));
        // pictures: Markup draws on a copy (QuasarOS 3.1)
        markBtn = textBtn = {};
        if (kind == kImage && markOkFor(items[index])) {
            std::wstring ml = T(L"Markieren", L"Markup");
            float mw = MeasureText(ml, Font(S(12.5f), Weight::Medium, true)).width + S(26);
            markBtn = D2D1::RectF(openBtn.left - S(8) - mw, cy - S(13), openBtn.left - S(8), cy + S(13));
            DrawPushButton(dc, markBtn, ml, false, hot(markBtn));
            // Live Text: the text in the picture to the clipboard
            std::wstring tl = ocrBusy ? T(L"Erkenne …", L"Reading …") : T(L"Text kopieren", L"Copy Text");
            float tw = MeasureText(tl, Font(S(12.5f), Weight::Medium, true)).width + S(26);
            if (markBtn.left - S(8) - tw > r.left + S(200)) {
                textBtn = D2D1::RectF(markBtn.left - S(8) - tw, cy - S(13), markBtn.left - S(8), cy + S(13));
                DrawPushButton(dc, textBtn, tl, false, hot(textBtn) && !ocrBusy);
            }
        }
        std::wstring t = windowTitle();
        if (items.size() > 1) t += L"  (" + std::to_wstring(index + 1) + L"/" + std::to_wstring(items.size()) + L")";
        DrawText(dc, t, Font(S(13), Weight::Semibold), D2D1::RectF(r.left + S(84), r.top, (textBtn.right > textBtn.left ? textBtn.left : markBtn.right > markBtn.left ? markBtn.left : openBtn.left) - S(12), r.bottom), p.text, true);
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        playBtn = scrub = {};
        if (kind == kImage) {
            {
                std::lock_guard<std::mutex> l(mx);
                if (pxReady && !picture && pw && ph) {
                    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    dc->CreateBitmap(D2D1::SizeU(pw, ph), px.data(), pw * 4, bp, &picture);
                    px.clear();
                    px.shrink_to_fit();
                }
            }
            dc->FillRectangle(b, Brush(dc, g.dark ? Hex(0x161618) : Hex(0xF2F2F4)));
            if (picture) drawFit(dc, picture.Get(), b, 1.0f);
            else DrawText(dc, T(L"Wird geladen …", L"Loading …"), Font(S(13), Weight::Regular, true), b, p.sub);
            return;
        }
        if (kind == kVideo || kind == kAudio) { drawMedia(dc, b); return; }
        if (kind == kText || kind == kCode) {
            dc->FillRectangle(b, Brush(dc, g.dark ? Hex(0x1A1A1C) : Hex(0xFFFFFF)));
            D2D1_RECT_F tr = D2D1::RectF(b.left + S(22), b.top + S(14), b.right - S(18), b.bottom - S(10));
            if (!textLay) gfx.dw->CreateTextLayout(text.c_str(), (UINT32)text.size(), EditFont(S(kind == kCode ? 12.5f : 13.5f), true, 400, kind == kCode), tr.right - tr.left, 1e7f, &textLay);
            if (textLay) {
                DWRITE_TEXT_METRICS m{};
                textLay->GetMetrics(&m);
                textScroll = std::clamp(textScroll, 0.0f, std::max(0.0f, m.height - (tr.bottom - tr.top) + S(20)));
                dc->PushAxisAlignedClip(tr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top - textScroll), textLay.Get(), Brush(dc, p.text));
                dc->PopAxisAlignedClip();
            }
            return;
        }
        // folders, previews and everything else: a big picture and the facts
        const std::wstring& path = items[index];
        float bigS = kind == kThumb ? std::min(b.right - b.left - S(60), b.bottom - b.top - S(110)) : S(180);
        D2D1_RECT_F ir = RectF((b.left + b.right - bigS) / 2, b.top + S(24), bigS, bigS);
        ID2D1Bitmap* bmp = kind == kThumb ? ThumbFor(dc, path, (int)bigS) : nullptr;
        if (bmp) drawFit(dc, bmp, ir, 1.0f, true);
        else if (ID2D1Bitmap* ic = IconFor(dc, path, (int)std::min(bigS, S(256)))) {
            float s = std::min(bigS, S(180));
            dc->DrawBitmap(ic, RectF((ir.left + ir.right - s) / 2, (ir.top + ir.bottom - s) / 2, s, s));
        }
        float y = ir.bottom + S(14);
        DrawText(dc, windowTitle(), Font(S(15), Weight::Bold, true), D2D1::RectF(b.left + S(20), y, b.right - S(20), y + S(22)), p.text, true);
        y += S(24);
        std::wstring facts;
        if (kind == kFolder) facts = folderCount < 0 ? T(L"Wird gezählt …", L"Counting …") : TF2(L"%s Objekte, %s", L"%s items, %s", std::to_wstring(folderCount), Size(folderBytes));
        else facts = Size(bytes);
        if (modified > 0) facts += L"  \u00B7  " + TF(L"Geändert: %s", L"Modified: %s", store::LongDate(modified, true));
        DrawText(dc, facts, Font(S(12.5f), Weight::Regular, true), D2D1::RectF(b.left + S(20), y, b.right - S(20), y + S(18)), p.sub, true);
    }

    void drawFit(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& r, float op, bool shadow = false) {
        D2D1_SIZE_F s = bmp->GetSize();
        float sc = std::min((r.right - r.left) / std::max(1.0f, s.width), (r.bottom - r.top) / std::max(1.0f, s.height));
        float w2 = s.width * sc, h2 = s.height * sc;
        D2D1_RECT_F d = RectF((r.left + r.right - w2) / 2, (r.top + r.bottom - h2) / 2, w2, h2);
        if (shadow) dc->FillRectangle(D2D1::RectF(d.left + S(1), d.top + S(2), d.right + S(1), d.bottom + S(2)), Brush(dc, Rgba(0, 0, 0, 0.12f)));
        dc->DrawBitmap(bmp, d, op, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    void drawMedia(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, kind == kVideo ? Hex(0x000000) : (g.dark ? Hex(0x1C1C1E) : Hex(0xF5F5F7))));
        D2D1_RECT_F area = D2D1::RectF(b.left, b.top, b.right, b.bottom - S(54));
        if (kind == kVideo) {
            player.pull(dc);
            if (player.bmp) drawFit(dc, player.bmp.Get(), area, 1.0f);
            else if (ID2D1Bitmap* t = ThumbFor(dc, items[index], 640)) drawFit(dc, t, area, 1.0f);
            if (player.failed) DrawText(dc, T(L"Dieses Video kann hier nicht abgespielt werden.", L"This video cannot be played here."), Font(S(13), Weight::Regular, true), area, Hex(0xFFFFFF, 0.8f));
        } else {
            float s = std::min(area.bottom - area.top - S(80), S(220));
            D2D1_RECT_F art = RectF((area.left + area.right - s) / 2, area.top + S(30), s, s);
            if (ID2D1Bitmap* t = ThumbFor(dc, items[index], (int)s)) drawFit(dc, t, art, 1.0f, true);
            else {
                FillSquircle(dc, art, S(14), g.dark ? Hex(0x3A3A3C) : Hex(0xE5E5EA));
                // a note
                float cx = (art.left + art.right) / 2, cy = (art.top + art.bottom) / 2;
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - s * 0.08f, cy + s * 0.12f), s * 0.08f, s * 0.065f), Brush(dc, p.sub));
                dc->DrawLine(D2D1::Point2F(cx, cy + s * 0.12f), D2D1::Point2F(cx, cy - s * 0.18f), Brush(dc, p.sub), S(3));
                dc->DrawLine(D2D1::Point2F(cx, cy - s * 0.18f), D2D1::Point2F(cx + s * 0.12f, cy - s * 0.12f), Brush(dc, p.sub), S(3));
            }
            DrawText(dc, windowTitle(), Font(S(14), Weight::Semibold, true), D2D1::RectF(area.left + S(20), art.bottom + S(14), area.right - S(20), art.bottom + S(34)), p.text, true);
            if (player.failed) DrawText(dc, T(L"Kann nicht abgespielt werden.", L"Cannot be played."), Font(S(12), Weight::Regular, true), D2D1::RectF(area.left, art.bottom + S(36), area.right, art.bottom + S(54)), p.sub, true);
        }
        // controls
        D2D1_RECT_F bar = D2D1::RectF(b.left, b.bottom - S(54), b.right, b.bottom);
        bool dark = kind == kVideo || g.dark;
        D2D1_COLOR_F fg = dark ? Hex(0xFFFFFF) : Hex(0x1D1D1F), dim = dark ? Rgba(1, 1, 1, 0.5f) : Rgba(0, 0, 0, 0.45f);
        if (kind == kVideo) dc->FillRectangle(bar, Brush(dc, Hex(0x1C1C1E)));
        float cy = (bar.top + bar.bottom) / 2;
        playBtn = RectF(bar.left + S(16), cy - S(16), S(32), S(32));
        if (player.playing()) glyph::Pause(dc, (playBtn.left + playBtn.right) / 2, cy, S(16), fg);
        else glyph::Play(dc, (playBtn.left + playBtn.right) / 2, cy, S(16), fg);
        double d = player.dur(), t = player.pos();
        std::wstring left = Clock(t), right = d > 0 ? Clock(d) : L"--:--";
        auto* tf = Font(S(11.5f));
        float lw = S(52);
        DrawText(dc, left, tf, D2D1::RectF(playBtn.right + S(10), bar.top, playBtn.right + S(10) + lw, bar.bottom), dim, true);
        DrawTextRight(dc, right, tf, D2D1::RectF(bar.right - S(16) - lw, bar.top, bar.right - S(16), bar.bottom), dim, true);
        scrub = D2D1::RectF(playBtn.right + S(16) + lw, cy - S(8), bar.right - S(22) - lw, cy + S(8));
        float frac = d > 0 ? (float)std::clamp(t / d, 0.0, 1.0) : 0;
        D2D1_RECT_F track = D2D1::RectF(scrub.left, cy - S(2), scrub.right, cy + S(2));
        dc->FillRoundedRectangle(D2D1::RoundedRect(track, S(2), S(2)), Brush(dc, dark ? Rgba(1, 1, 1, 0.22f) : Rgba(0, 0, 0, 0.15f)));
        dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, track.left + (track.right - track.left) * frac, track.bottom), S(2), S(2)), Brush(dc, fg));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(track.left + (track.right - track.left) * frac, cy), S(6), S(6)), Brush(dc, fg));
    }

    void opened() override {}
    void closed() override { player.close(); items.clear(); picture.Reset(); textLay.Reset(); }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override {
        if (msg == WM_APP + 91) { handled = true; invalidate(); return 0; }
        return AppWindow::onOtherMessage(msg, wp, lp, handled);
    }
    void tick() override { invalidate(); }

    // Live Text for the picture shown; the answer comes as a notification.
    void copyText() {
        if (ocrBusy || index >= items.size()) return;
        ocrBusy = true;
        invalidate();
        std::wstring pth = items[index];
        livetext::RecognizeFile(pth, [this](const std::wstring& text, int lines, int st) {
            ocrBusy = false;
            std::wstring msg = livetext::CopyResult(text, lines, st);
            IslandNotify(T(L"Live Text", L"Live Text"), msg, st == livetext::kOk && !text.empty() ? text.substr(0, 160) : L"", L"");
            invalidate();
        });
    }

    void down(float px2, float py2, int button) override {
        if (PtIn(openBtn, px2, py2)) { std::wstring pth = items[index]; closeApp(); apps::Open(pth); return; }
        if (PtIn(markBtn, px2, py2)) { std::wstring pth = items[index]; closeApp(); markup::Open(pth, false); return; }
        if (PtIn(textBtn, px2, py2)) { copyText(); return; }
        if (PtIn(playBtn, px2, py2)) { player.toggle(); return; }
        if (PtIn(scrub, px2, py2)) { scrubbing = true; seekTo(px2); return; }
        if (button == 1) {
            std::wstring pth = items[index];
            std::vector<MenuItem> m;
            MenuItem o; o.text = T(L"Öffnen", L"Open"); o.action = [this, pth] { closeApp(); apps::Open(pth); }; m.push_back(o);
            MenuItem s; s.text = T(L"Im Ordner zeigen", L"Show in Folder");
            s.action = [this, pth] { closeApp(); ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + pth + L"\"").c_str(), nullptr, SW_SHOWNORMAL); };
            m.push_back(s);
            MenuItem c; c.text = T(L"Pfad kopieren", L"Copy Path"); c.action = [pth] { CopyToClipboard(pth); }; m.push_back(c);
            popup(m, px2, py2);
        }
    }
    void seekTo(float px2) {
        float f = std::clamp((px2 - scrub.left) / std::max(1.0f, scrub.right - scrub.left), 0.0f, 1.0f);
        player.seek(f * player.dur());
    }
    void move(float px2, float) override { if (scrubbing) seekTo(px2); }
    void up(float, float, int) override { scrubbing = false; }
    void wheel(float delta) override { if (kind == kText || kind == kCode) textScroll -= delta * S(80); }
    bool keyDown(UINT vk) override {
        if (vk == VK_SPACE || vk == VK_ESCAPE) { closeApp(); return true; }
        if ((vk == VK_RIGHT || vk == VK_DOWN) && index + 1 < (int)items.size()) { load(index + 1); return true; }
        if ((vk == VK_LEFT || vk == VK_UP) && index > 0) { load(index - 1); return true; }
        if (vk == VK_RETURN) { std::wstring pth = items[index]; closeApp(); apps::Open(pth); return true; }
        if (vk == 'P' && (kind == kVideo || kind == kAudio)) { player.toggle(); return true; }
        if (vk == VK_NEXT) { textScroll += S(400); return true; }
        if (vk == VK_PRIOR) { textScroll -= S(400); return true; }
        return false;
    }
};

static QuickLookWin* g_win = nullptr;

void Show(const std::vector<std::wstring>& paths, int index) {
    if (paths.empty()) return;
    if (!g_win) g_win = new QuickLookWin();
    if (g_win->isOpen() && !g_win->items.empty() && g_win->items[g_win->index] == paths[std::clamp(index, 0, (int)paths.size() - 1)]) { g_win->closeApp(); return; }
    g_win->items = paths;
    if (!g_win->hwnd) {
        g_win->openApp();   // creates the window
        g_win->load(index);
    } else {
        g_win->load(index);
        g_win->openApp();
    }
    Log(L"quicklook: %s", paths[std::clamp(index, 0, (int)paths.size() - 1)].c_str());
}

bool IsOpen() { return g_win && g_win->isOpen(); }
void Close() { if (g_win) g_win->closeApp(); }
HWND Window() { return g_win ? g_win->hwnd : nullptr; }

// The selected files of the Explorer window in front (shell automation, like Explorer itself).
void ShowExplorerSelection() {
    HWND fg = GetForegroundWindow();
    ComPtr<IShellWindows> sw;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&sw)))) return;
    long n = 0;
    sw->get_Count(&n);
    for (long i = 0; i < n; ++i) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_I4;
        v.lVal = i;
        ComPtr<IDispatch> disp;
        if (FAILED(sw->Item(v, &disp)) || !disp) continue;
        ComPtr<IWebBrowserApp> wba;
        if (FAILED(disp.As(&wba))) continue;
        SHANDLE_PTR hw = 0;
        wba->get_HWND(&hw);
        if ((HWND)hw != fg && GetAncestor(fg, GA_ROOT) != (HWND)hw) continue;
        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> sb;
        ComPtr<IShellView> view;
        ComPtr<IFolderView2> fv;
        if (FAILED(wba.As(&sp)) || FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&sb))) || FAILED(sb->QueryActiveShellView(&view)) || FAILED(view.As(&fv))) return;
        // all items (for the arrow keys) and the first selected one
        auto names = [&](UINT what) {
            std::vector<std::wstring> out;
            ComPtr<IShellItemArray> arr;
            if (FAILED(fv->Items(what, IID_PPV_ARGS(&arr))) || !arr) return out;
            DWORD c = 0;
            arr->GetCount(&c);
            for (DWORD k = 0; k < c && k < 5000; ++k) {
                ComPtr<IShellItem> it;
                PWSTR p = nullptr;
                if (SUCCEEDED(arr->GetItemAt(k, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { out.push_back(p); CoTaskMemFree(p); }
            }
            return out;
        };
        auto sel = names(SVGIO_SELECTION);
        if (sel.empty()) return;
        auto all = names(SVGIO_ALLVIEW | SVGIO_FLAG_VIEWORDER);
        int idx = 0;
        for (int k = 0; k < (int)all.size(); ++k) if (all[k] == sel[0]) { idx = k; break; }
        if (all.empty()) { all = sel; idx = 0; }
        Show(all, idx);
        return;
    }
}

void TestCmd(const std::wstring& cmd) {
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    if (op == L"show") {
        std::vector<std::wstring> v;
        for (auto& part : store::Split(rest, L'|')) if (!part.empty()) v.push_back(part);
        Show(v, 0);
    } else if (op == L"next" && g_win) g_win->keyDown(VK_RIGHT);
    else if (op == L"copytext" && g_win) g_win->copyText();
    else if (op == L"close") Close();
    if (g_win) g_win->invalidate();
}

} // namespace q::quicklook
