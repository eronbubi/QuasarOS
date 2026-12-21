// QuasarOS - Desktop Duplication capture of the primary monitor.
#include "capture.h"
#include "wincap.h"

namespace q {

Capture capture;

bool Capture::start(HWND notify) {
    notify_ = notify;
    HMONITOR prim = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIOutput> o;
    for (UINT j = 0; gfx.adapter->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j) {
        DXGI_OUTPUT_DESC d{};
        o->GetDesc(&d);
        if (d.Monitor == prim) { o.As(&output_); desk_ = d.DesktopCoordinates; break; }
        o.Reset();
    }
    if (!output_) { Log(L"capture: primary output not found"); return false; }
    wantLive_ = SettingI(L"glassLive", 1) != 0;
    run_ = true;
    th_ = std::thread([this] { threadMain(); });
    return true;
}

bool Capture::loadStatic(const std::wstring& png) {
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICFormatConverter> cv;
    ComPtr<IWICBitmapScaler> sc;
    int W = g.monitor.right - g.monitor.left, H = g.monitor.bottom - g.monitor.top;
    if (FAILED(gfx.wic->CreateDecoderFromFilename(png.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &fr)) || FAILED(gfx.wic->CreateBitmapScaler(&sc)) ||
        FAILED(sc->Initialize(fr.Get(), W, H, WICBitmapInterpolationModeFant)) || FAILED(gfx.wic->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<uint8_t> px((size_t)W * H * 4);
    if (FAILED(cv->CopyPixels(nullptr, W * 4, (UINT)px.size(), px.data()))) return false;
    GpuLock lock;
    if (!ensureTexture(W, H, DXGI_FORMAT_B8G8R8A8_UNORM)) return false;
    gfx.ctx->UpdateSubresource(tex_.Get(), 0, nullptr, px.data(), W * 4, 0);
    desk_ = g.monitor;
    lastLuma_ = 0;
    generateMips();
    ready_ = true;
    return true;
}

void Capture::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    dupl_.Reset();
}

void Capture::setLive(bool on) {
    if (!th_.joinable() || on == wantLive_) return;
    HWND n = notify_;
    stop();
    start(n);   // reads glassLive again
    Log(L"capture: live glass %s", on ? L"on" : L"off");
}

// The live pictures behind the glass (wincap.h): which windows, and their new frames.
void Capture::trackLive() {
    double now = NowSeconds();
    if (now - lastTrack_ < 0.1) return;
    lastTrack_ = now;
    std::vector<RECT> cov;
    if (masked_) {
        std::lock_guard<std::mutex> ml(maskMx_);
        cov = fixed_;
        cov.insert(cov.end(), glass_.begin(), glass_.end());
    }
    underlay::Track(cov);
}

void Capture::pollLive() {
    if (!underlay::Active() || !masked_ || !tex_) return;
    std::vector<RECT> changed;
    std::vector<RECT> painted;
    {
        GpuLock l;
        underlay::Poll(changed);
        if (changed.empty()) return;
        std::vector<RECT> cov;
        {
            std::lock_guard<std::mutex> ml(maskMx_);
            cov = fixed_;
            cov.insert(cov.end(), glass_.begin(), glass_.end());
        }
        for (auto& r : cov) {
            RECT hit{};
            bool touched = false;
            for (auto& c : changed)
                if (IntersectRect(&hit, &r, &c)) { touched = true; break; }
            if (touched && paintLive(r)) painted.push_back(r);
        }
        if (painted.empty()) return;
        dirty_ = true;
        ready_ = true;
    }
    {
        std::lock_guard<std::mutex> rl(rectMx_);
        if (pending_.size() + painted.size() > 128) pendingAll_ = true;
        else pending_.insert(pending_.end(), painted.begin(), painted.end());
    }
    if (!posted_.exchange(true)) PostMessageW(notify_, WM_Q_FRAME, 0, 0);
}

// Paints the live picture of everything behind r into the screen picture (GpuLock held).
// False if some picture is still missing: the caller keeps its fallback.
bool Capture::paintLive(const RECT& r) {
    if (!underlay_ || !rtv_ || !underlay::Ready(r)) return false;
    underlay::Draw(rtv_.Get(), w_, h_, desk_, r);
    return true;
}

bool Capture::createDupl() {
    dupl_.Reset();
    HRESULT hr = output_->DuplicateOutput(gfx.dev.Get(), &dupl_);
    if (FAILED(hr)) {
        static HRESULT lastHr = S_OK;
        if (hr != lastHr) Log(L"capture: DuplicateOutput failed 0x%08X", hr);
        lastHr = hr;
        static bool reported = false;
        if (!reported && gfx.dev->GetDeviceRemovedReason() != S_OK) {
            reported = true;
            PostToMain([] { RequestRestart(L"graphics device lost (capture)"); });
        }
        return false;
    }
    DXGI_OUTPUT_DESC d{};
    output_->GetDesc(&d);
    desk_ = d.DesktopCoordinates;
    Log(L"capture: duplication ready %dx%d", desk_.right - desk_.left, desk_.bottom - desk_.top);
    return true;
}

bool Capture::ensureTexture(UINT w, UINT h, DXGI_FORMAT f) {
    if (tex_ && (int)w == w_ && (int)h == h_ && f == fmt_) return true;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = f; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(gfx.dev->CreateTexture2D(&td, nullptr, &t))) { Log(L"capture: texture create failed"); return false; }
    ComPtr<ID3D11ShaderResourceView> v;
    gfx.dev->CreateShaderResourceView(t.Get(), nullptr, &v);
    t->GetDesc(&td);
    tex_ = t; srv_ = v; w_ = (int)w; h_ = (int)h; fmt_ = f; mips_ = (int)td.MipLevels;
    rtv_.Reset();
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = f;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Texture2D.MipSlice = 0;
    gfx.dev->CreateRenderTargetView(t.Get(), &rd, &rtv_);
    // Helper for masked mode: same size and format, one level.
    D3D11_TEXTURE2D_DESC kd{};
    kd.Width = w; kd.Height = h; kd.MipLevels = 1; kd.ArraySize = 1; kd.Format = f;
    kd.SampleDesc.Count = 1; kd.Usage = D3D11_USAGE_DEFAULT;
    keep_.Reset();
    gfx.dev->CreateTexture2D(&kd, nullptr, &keep_);
    if (wall_) {
        D3D11_TEXTURE2D_DESC wd{};
        wall_->GetDesc(&wd);
        if ((int)wd.Width != w_ || (int)wd.Height != h_ || wd.Format != f) { wall_.Reset(); wallKey_.clear(); }
    }
    // Luma staging texture at a small mip.
    lumaMip_ = std::min(4, mips_ - 1);
    lumaW_ = std::max(1, w_ >> lumaMip_); lumaH_ = std::max(1, h_ >> lumaMip_);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = lumaW_; sd.Height = lumaH_; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = f;
    sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    lumaStage_.Reset();
    gfx.dev->CreateTexture2D(&sd, nullptr, &lumaStage_);
    return true;
}

void Capture::threadMain() {
    SetThreadDescription(GetCurrentThread(), L"QuasarOS capture");
    if (wantLive_) underlay_ = underlay::Start(gfx.dev.Get());
    while (run_) {
        if (underlay_) {
            trackLive();
            pollLive();
            if (wallNew_.exchange(false) && masked_ && tex_) {
                std::vector<RECT> fixed;
                {
                    std::lock_guard<std::mutex> ml(maskMx_);
                    fixed = fixed_;
                }
                {
                    GpuLock l;
                    for (auto& r : fixed) {
                        LONG l0 = std::clamp<LONG>(r.left - desk_.left, 0, w_), t0 = std::clamp<LONG>(r.top - desk_.top, 0, h_);
                        LONG r0 = std::clamp<LONG>(r.right - desk_.left, 0, w_), b0 = std::clamp<LONG>(r.bottom - desk_.top, 0, h_);
                        if (r0 <= l0 || b0 <= t0 || !wall_) continue;
                        D3D11_BOX b{(UINT)l0, (UINT)t0, 0, (UINT)r0, (UINT)b0, 1};
                        gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, b.left, b.top, 0, wall_.Get(), 0, &b);
                        paintLive(r);
                    }
                    dirty_ = true;
                }
                {
                    std::lock_guard<std::mutex> rl(rectMx_);
                    pendingAll_ = true;
                }
                if (!posted_.exchange(true)) PostMessageW(notify_, WM_Q_FRAME, 0, 0);
            }
        }
        if (!dupl_) {
            if (!createDupl()) { Sleep(250); continue; }
        }
        // Poll without waiting: a blocking AcquireNextFrame holds the device lock while it waits
        // and starves the render thread.
        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        HRESULT hr = dupl_->AcquireNextFrame(0, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            Sleep(g.powerSave ? 16 : idleSpins_ > 60 ? 8 : 2);
            ++idleSpins_;
            continue;
        }
        idleSpins_ = 0;
        if (FAILED(hr)) {
            Log(L"capture: AcquireNextFrame 0x%08X, recreating", hr);
            dupl_.Reset();
            Sleep(50);
            continue;
        }
        if (fi.LastPresentTime.QuadPart != 0 || !ready_) {
            ComPtr<ID3D11Texture2D> src;
            res.As(&src);
            if (src) {
                D3D11_TEXTURE2D_DESC sdesc{};
                src->GetDesc(&sdesc);
                // Which parts of the screen changed (so only glass behind them is redrawn).
                std::vector<RECT> rects;
                bool all = !ready_;
                if (fi.TotalMetadataBufferSize > 0) {
                    meta_.resize(fi.TotalMetadataBufferSize);
                    UINT used = 0;
                    if (SUCCEEDED(dupl_->GetFrameMoveRects((UINT)meta_.size(), (DXGI_OUTDUPL_MOVE_RECT*)meta_.data(), &used))) {
                        auto* mr = (DXGI_OUTDUPL_MOVE_RECT*)meta_.data();
                        for (UINT i = 0; i < used / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i) rects.push_back(mr[i].DestinationRect);
                    } else all = true;
                    used = 0;
                    if (SUCCEEDED(dupl_->GetFrameDirtyRects((UINT)meta_.size(), (RECT*)meta_.data(), &used))) {
                        auto* dr = (RECT*)meta_.data();
                        for (UINT i = 0; i < used / sizeof(RECT); ++i) rects.push_back(dr[i]);
                    } else all = true;
                } else all = true;
                // Masked mode: QuasarOS windows are in the picture now. A change fully inside one of
                // them is QuasarOS drawing itself, not something new behind the glass (counting it
                // would make the glass redraw itself forever).
                bool ownOnly = false;
                if (masked_ && !all && !rects.empty()) {
                    std::lock_guard<std::mutex> ml(maskMx_);
                    rects.erase(std::remove_if(rects.begin(), rects.end(), [&](const RECT& r0) {
                        RECT r = r0;
                        OffsetRect(&r, desk_.left, desk_.top);
                        for (auto& w : windows_)
                            if (r.left >= w.left && r.top >= w.top && r.right <= w.right && r.bottom <= w.bottom) return true;
                        return false;
                    }), rects.end());
                    ownOnly = rects.empty();
                }
                {
                    GpuLock l;
                    if (ensureTexture(sdesc.Width, sdesc.Height, sdesc.Format)) {
                        if (masked_) copyMasked(src.Get());
                        else gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, 0, 0, 0, src.Get(), 0, nullptr);
                        if (!ownOnly) dirty_ = true;
                        ready_ = true;
                        frames_++;
                    }
                }
                std::lock_guard<std::mutex> rl(rectMx_);
                if (ownOnly) {}
                else if (all || pending_.size() + rects.size() > 128) pendingAll_ = true;
                else
                    for (auto r : rects) {
                        OffsetRect(&r, desk_.left, desk_.top);
                        pending_.push_back(r);
                    }
            }
        }
        dupl_->ReleaseFrame();
        if (dirty_ && !posted_.exchange(true)) PostMessageW(notify_, WM_Q_FRAME, 0, 0);
        if (g.powerSave) Sleep(25);   // power saving: the glass follows at about 30 pictures a second
    }
    if (underlay_) underlay::Stop();
    underlay_ = false;
}

// Copies a new frame, but keeps the old picture in the freeze rects and puts the wallpaper into
// the fixed rects (GpuLock held).
void Capture::copyMasked(ID3D11Texture2D* src) {
    std::vector<RECT> fixed, freeze, glass;
    {
        std::lock_guard<std::mutex> ml(maskMx_);
        fixed = fixed_;
        freeze = freeze_;
        glass = glass_;
    }
    freeze.insert(freeze.end(), glass.begin(), glass.end());
    auto box = [&](const RECT& r, D3D11_BOX& b) {
        LONG l = std::clamp<LONG>(r.left - desk_.left, 0, w_), t = std::clamp<LONG>(r.top - desk_.top, 0, h_);
        LONG rr = std::clamp<LONG>(r.right - desk_.left, 0, w_), bb = std::clamp<LONG>(r.bottom - desk_.top, 0, h_);
        b = D3D11_BOX{(UINT)l, (UINT)t, 0, (UINT)rr, (UINT)bb, 1};
        return rr > l && bb > t;
    };
    D3D11_BOX b;
    if (keep_)
        for (auto& r : freeze)
            if (box(r, b)) gfx.ctx->CopySubresourceRegion(keep_.Get(), 0, b.left, b.top, 0, tex_.Get(), 0, &b);
    gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, 0, 0, 0, src, 0, nullptr);
    if (keep_)
        for (auto& r : freeze)
            if (box(r, b)) gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, b.left, b.top, 0, keep_.Get(), 0, &b);
    // Behind the menu bar and the Dock there is only the wallpaper. Without a wallpaper picture
    // these rects keep the old picture like the others.
    ID3D11Texture2D* from = wall_ ? wall_.Get() : keep_.Get();
    if (from)
        for (auto& r : fixed) {
            if (!box(r, b)) continue;
            if (!wall_) gfx.ctx->CopySubresourceRegion(keep_.Get(), 0, b.left, b.top, 0, tex_.Get(), 0, &b);
            gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, b.left, b.top, 0, from, 0, &b);
        }
    // Where the live pictures are there (wincap.h), they replace both fallbacks: the glass shows
    // what is really behind it, also windows behind the Dock and videos behind Spotlight.
    if (underlay_) {
        for (auto& r : fixed) paintLive(r);
        for (auto& r : glass) paintLive(r);
    }
}

void Capture::setMasked(bool on) {
    masked_ = on;
    if (!on) {
        std::lock_guard<std::mutex> ml(maskMx_);
        fixed_.clear(); freeze_.clear(); glass_.clear(); windows_.clear();
    }
}

void Capture::setMasks(std::vector<RECT> fixed, std::vector<RECT> freeze, std::vector<RECT> glass, std::vector<RECT> windows) {
    std::lock_guard<std::mutex> ml(maskMx_);
    fixed_.swap(fixed);
    freeze_.swap(freeze);
    glass_.swap(glass);
    windows_.swap(windows);
}

void Capture::loadWallpaper() {
    if (!masked_ || w_ <= 0 || h_ <= 0) return;
    wchar_t path[MAX_PATH * 2] = {};
    SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH * 2, path, 0);
    std::wstring key = path;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (path[0] && GetFileAttributesExW(path, GetFileExInfoStandard, &fa))
        key += L"|" + std::to_wstring(((ULONGLONG)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime);
    key += L"|" + std::to_wstring(w_) + L"x" + std::to_wstring(h_) + L"|" + std::to_wstring(GetSysColor(COLOR_BACKGROUND));
    if (key == wallKey_) return;
    if (fmt_ != DXGI_FORMAT_B8G8R8A8_UNORM) return;   // HDR desktop: the fixed rects keep the old picture
    int W = w_, H = h_;
    std::vector<uint8_t> px((size_t)W * H * 4);
    bool ok = false;
    if (path[0]) {
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> fr;
        ComPtr<IWICBitmapScaler> sc;
        ComPtr<IWICFormatConverter> cv;
        UINT iw = 0, ih = 0;
        if (SUCCEEDED(gfx.wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw && ih) {
            // Like the desktop shows it: WallpaperStyle 2 stretch, 6 fit, otherwise fill (cover the
            // screen, centre crop; also what QuasarOS sets).
            wchar_t style[16] = L"10";
            DWORD ssz = sizeof(style);
            RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle", RRF_RT_REG_SZ, nullptr, style, &ssz);
            int ws = _wtoi(style);
            double kx = (double)W / iw, ky = (double)H / ih;
            double k = ws == 6 ? std::min(kx, ky) : std::max(kx, ky);
            UINT sw = ws == 2 ? (UINT)W : std::max<UINT>(1, (UINT)std::ceil(iw * k));
            UINT sh = ws == 2 ? (UINT)H : std::max<UINT>(1, (UINT)std::ceil(ih * k));
            ok = SUCCEEDED(gfx.wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr.Get(), sw, sh, WICBitmapInterpolationModeFant)) &&
                 SUCCEEDED(gfx.wic->CreateFormatConverter(&cv)) &&
                 SUCCEEDED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
            if (ok && sw >= (UINT)W && sh >= (UINT)H) {
                WICRect crop{(INT)(sw - W) / 2, (INT)(sh - H) / 2, W, H};
                ok = SUCCEEDED(cv->CopyPixels(&crop, W * 4, (UINT)px.size(), px.data()));
            } else if (ok) {   // fit: the picture in the middle on the desktop colour
                COLORREF c = GetSysColor(COLOR_BACKGROUND);
                for (size_t i = 0; i < px.size(); i += 4) { px[i] = GetBValue(c); px[i + 1] = GetGValue(c); px[i + 2] = GetRValue(c); px[i + 3] = 255; }
                UINT cw = std::min<UINT>(sw, W), ch = std::min<UINT>(sh, H);
                std::vector<uint8_t> part((size_t)cw * ch * 4);
                WICRect src{(INT)(sw - cw) / 2, (INT)(sh - ch) / 2, (INT)cw, (INT)ch};
                ok = SUCCEEDED(cv->CopyPixels(&src, cw * 4, (UINT)part.size(), part.data()));
                UINT ox = (W - cw) / 2, oy = (H - ch) / 2;
                for (UINT y = 0; ok && y < ch; ++y) memcpy(px.data() + ((size_t)(oy + y) * W + ox) * 4, part.data() + (size_t)y * cw * 4, (size_t)cw * 4);
            }
        }
    }
    if (!ok) {   // solid colour desktop
        COLORREF c = GetSysColor(COLOR_BACKGROUND);
        for (size_t i = 0; i < px.size(); i += 4) { px[i] = GetBValue(c); px[i + 1] = GetGValue(c); px[i + 2] = GetRValue(c); px[i + 3] = 255; }
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA init{px.data(), (UINT)W * 4, 0};
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(gfx.dev->CreateTexture2D(&td, &init, &t))) return;
    GpuLock l;
    wall_ = t;
    wallKey_ = key;
    // Into the picture right away (a still screen sends no new frame). With live pictures the
    // capture thread does it, so it can paint them over the wallpaper at once.
    if (underlay_) {
        wallNew_ = true;
    } else if (tex_) {
        std::vector<RECT> fixed;
        { std::lock_guard<std::mutex> ml(maskMx_); fixed = fixed_; }
        for (auto& r : fixed) {
            LONG l0 = std::clamp<LONG>(r.left - desk_.left, 0, w_), t0 = std::clamp<LONG>(r.top - desk_.top, 0, h_);
            LONG r0 = std::clamp<LONG>(r.right - desk_.left, 0, w_), b0 = std::clamp<LONG>(r.bottom - desk_.top, 0, h_);
            if (r0 <= l0 || b0 <= t0) continue;
            D3D11_BOX b{(UINT)l0, (UINT)t0, 0, (UINT)r0, (UINT)b0, 1};
            gfx.ctx->CopySubresourceRegion(tex_.Get(), 0, b.left, b.top, 0, wall_.Get(), 0, &b);
        }
        dirty_ = true;
        std::lock_guard<std::mutex> rl(rectMx_);
        pendingAll_ = true;
    }
    Log(L"capture: wallpaper for the menu bar and Dock loaded (%s)", path[0] ? path : L"solid colour");
}

bool Capture::takeDirty(std::vector<RECT>& rects, bool& all) {
    posted_ = false;
    if (!dirty_.exchange(false)) return false;
    std::lock_guard<std::mutex> rl(rectMx_);
    rects.swap(pending_);
    pending_.clear();
    all = pendingAll_;
    pendingAll_ = false;
    return true;
}

void Capture::generateMips() {
    if (!srv_) return;
    gfx.ctx->GenerateMips(srv_.Get());
    lumaBehind_ = lumaStage_ != nullptr;
    refreshLuma();
}

bool Capture::refreshLuma() {
    double now = NowSeconds();
    if (!lumaStage_ || now - lastLuma_ <= 0.1) return false;
    lastLuma_ = now;
    lumaBehind_ = false;
    gfx.ctx->CopySubresourceRegion(lumaStage_.Get(), 0, 0, 0, 0, tex_.Get(), (UINT)lumaMip_, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gfx.ctx->Map(lumaStage_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    lumaMap_.resize((size_t)lumaW_ * lumaH_);
    for (int y = 0; y < lumaH_; ++y) {
        const uint8_t* row = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
        for (int x = 0; x < lumaW_; ++x) {
            const uint8_t* p = row + x * 4;
            // BGRA
            lumaMap_[(size_t)y * lumaW_ + x] = (0.0722f * p[0] + 0.7152f * p[1] + 0.2126f * p[2]) / 255.0f;
        }
    }
    gfx.ctx->Unmap(lumaStage_.Get(), 0);
    return true;
}

float Capture::luma(const RECT& r) const {
    if (lumaMap_.empty() || w_ == 0) return -1.0f;
    float sx = (float)lumaW_ / w_, sy = (float)lumaH_ / h_;
    int x0 = std::clamp((int)((r.left - desk_.left) * sx), 0, lumaW_ - 1);
    int x1 = std::clamp((int)((r.right - desk_.left) * sx), x0 + 1, lumaW_);
    int y0 = std::clamp((int)((r.top - desk_.top) * sy), 0, lumaH_ - 1);
    int y1 = std::clamp((int)((r.bottom - desk_.top) * sy), y0 + 1, lumaH_);
    double sum = 0; int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) { sum += lumaMap_[(size_t)y * lumaW_ + x]; ++n; }
    return n ? (float)(sum / n) : -1.0f;
}

bool Capture::readback(std::vector<uint8_t>& out, int& w, int& h) {
    if (!tex_) return false;
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = w_; sd.Height = h_; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = fmt_;
    sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(gfx.dev->CreateTexture2D(&sd, nullptr, &st))) return false;
    GpuLock l;
    gfx.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex_.Get(), 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gfx.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    w = w_; h = h_;
    out.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(out.data() + (size_t)y * w * 4, (uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    gfx.ctx->Unmap(st.Get(), 0);
    return true;
}

bool Capture::pixel(POINT p, uint32_t& rgb) {
    if (!tex_ || fmt_ != DXGI_FORMAT_B8G8R8A8_UNORM) return false;
    int px = p.x - desk_.left, py = p.y - desk_.top;
    if (px < 0 || py < 0 || px >= w_ || py >= h_) return false;
    if (!pixStage_) {
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = 1; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = fmt_;
        sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(gfx.dev->CreateTexture2D(&sd, nullptr, &pixStage_))) return false;
    }
    GpuLock l;
    D3D11_BOX b{(UINT)px, (UINT)py, 0, (UINT)px + 1, (UINT)py + 1, 1};
    gfx.ctx->CopySubresourceRegion(pixStage_.Get(), 0, 0, 0, 0, tex_.Get(), 0, &b);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gfx.ctx->Map(pixStage_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    const uint8_t* c = (const uint8_t*)m.pData;
    rgb = ((uint32_t)c[2] << 16) | ((uint32_t)c[1] << 8) | c[0];
    gfx.ctx->Unmap(pixStage_.Get(), 0);
    return true;
}

} // namespace q
