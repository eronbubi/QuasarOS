// QuasarOS - live pictures of the desktop and of single windows behind QuasarOS (see wincap.h).
#include "wincap.h"
#include <d3dcompiler.h>
#include <unordered_map>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#pragma comment(lib, "windowsapp.lib")

namespace q::underlay {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;
using Microsoft::WRL::ComPtr;

namespace {

const int kMaxWindows = 6;            // windows captured at the same time (the top ones)
const double kKeepSeconds = 3.0;      // a capture no longer needed ends after this time
const double kRetrySeconds = 10.0;    // a window that could not be captured is tried again after this
const double kFirstFrameWait = 0.3;   // a window without a first frame after this is left out

struct Cap {
    HWND hwnd = nullptr;
    bool desktop = false;
    bool perPixel = false;            // per-pixel transparency (UpdateLayeredWindow): blend with its alpha
    float alpha = 1.0f;               // constant transparency of the whole window (1 = opaque)
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::SizeInt32 poolSize{};
    ComPtr<ID3D11Texture2D> tex;              // own copy (only if the frame cannot be sampled)
    ComPtr<ID3D11ShaderResourceView> srv;
    wgc::Direct3D11CaptureFrame held{nullptr};  // the newest frame, sampled directly (no copy)
    int texW = 0, texH = 0, cw = 0, ch = 0;
    RECT rect{};                      // where the window is on the screen now
    bool hasFrame = false;
    bool broken = false;
    double started = 0;
    double lastUsed = 0;

    void close() {
        srv.Reset();
        try { if (held) held.Close(); } catch (...) {}
        held = nullptr;
        try { if (session) session.Close(); } catch (...) {}
        try { if (pool) pool.Close(); } catch (...) {}
        session = nullptr; pool = nullptr; item = nullptr;
    }
};

bool g_ok = false;
ID3D11Device* g_dev = nullptr;
wgd::Direct3D11::IDirect3DDevice g_wdev{nullptr};
std::unordered_map<HWND, std::unique_ptr<Cap>> g_caps;
std::unordered_map<HWND, double> g_failed;
std::unordered_map<HWND, bool> g_failLogged;   // each window that cannot be captured is logged once
std::vector<Cap*> g_order;            // bottom first: the desktop, then the windows
bool g_baseOk = false;                // the bottom of the picture is known (desktop or a covering window)
ComPtr<ID3D11VertexShader> g_vs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11Buffer> g_cb;
ComPtr<ID3D11SamplerState> g_smp;
ComPtr<ID3D11BlendState> g_blend;
ComPtr<ID3D11RasterizerState> g_rast;

const char* kShader = R"(
cbuffer C : register(b0) { float4 dst; float4 src; float4 opt; };
Texture2D t : register(t0);
SamplerState s : register(s0);
struct V { float4 p : SV_Position; float2 uv : TEXCOORD0; };
V VS(uint id : SV_VertexID) {
    float2 k = float2(id & 1, id >> 1);
    V o;
    o.p = float4(lerp(dst.x, dst.z, k.x), lerp(dst.y, dst.w, k.y), 0, 1);
    o.uv = float2(lerp(src.x, src.z, k.x), lerp(src.y, src.w, k.y));
    return o;
}
float4 PS(V i) : SV_Target {
    float4 c = t.Sample(s, i.uv);
    // Normal windows are opaque; their pictures may carry any alpha (GDI content, empty first
    // frames). opt.y: constant transparency of the whole window (premultiplied output).
    if (opt.x > 0.5) c.a = 1.0;
    return c * opt.y;
}
)";

struct CB { float dst[4]; float src[4]; float opt[4]; };

bool Intersects(const RECT& a, const RECT& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

bool Contains(const RECT& outer, const RECT& inner) {
    return outer.left <= inner.left && outer.top <= inner.top && outer.right >= inner.right && outer.bottom >= inner.bottom;
}

RECT FrameRect(HWND h) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
    return r;
}

HWND DesktopWindow() { return FindWindowW(L"Progman", nullptr); }

std::unique_ptr<Cap> Open(HWND h, bool desktop) {
    auto c = std::make_unique<Cap>();
    c->hwnd = h;
    c->desktop = desktop;
    try {
        if (!h) return nullptr;
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        HRESULT hr = interop->CreateForWindow(h, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(c->item));
        if (FAILED(hr) || !c->item) return nullptr;
        c->poolSize = c->item.Size();
        if (c->poolSize.Width <= 0 || c->poolSize.Height <= 0) return nullptr;
        c->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(g_wdev, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, c->poolSize);
        c->session = c->pool.CreateCaptureSession(c->item);
        c->session.IsBorderRequired(false);
        c->session.IsCursorCaptureEnabled(false);
        c->session.StartCapture();
    } catch (winrt::hresult_error const& e) {
        Log(L"underlay: capture start 0x%08X", (unsigned)e.code());
        c->close();
        return nullptr;
    } catch (...) {
        c->close();
        return nullptr;
    }
    return c;
}

struct EnumCtx {
    const std::vector<RECT>* covered;
    RECT bounds;
    DWORD pid;
    struct Win { HWND h; bool perPixel; float alpha; };
    std::vector<Win> out;                      // top first
    bool covering = false;                     // the lowest window covers everything: no desktop needed
};

BOOL CALLBACK EnumProc(HWND h, LPARAM lp) {
    auto& c = *(EnumCtx*)lp;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == c.pid) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
        !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
        return TRUE;
    // QuasarOS windows of another process (a second copy, an update in progress) are QuasarOS too.
    if (!wcsncmp(cls, L"QuasarOS", 8)) return TRUE;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) return TRUE;   // click-through overlays
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    RECT r = FrameRect(h);
    if (r.right - r.left < 4 || r.bottom - r.top < 4) return TRUE;
    bool hit = false;
    for (auto& cr : *c.covered)
        if (Intersects(r, cr)) { hit = true; break; }
    if (!hit) return TRUE;
    // Layered windows: a constant alpha (SetLayeredWindowAttributes, often 255 = opaque, e.g.
    // Electron apps) or per-pixel alpha (UpdateLayeredWindow, GetLayeredWindowAttributes fails).
    bool perPixel = false;
    float alpha = 1.0f;
    if (ex & WS_EX_LAYERED) {
        COLORREF key = 0;
        BYTE a = 255;
        DWORD flags = 0;
        if (!GetLayeredWindowAttributes(h, &key, &a, &flags)) perPixel = true;
        else if (flags & LWA_ALPHA) alpha = a / 255.0f;
    }
    if (alpha <= 0.0f) return TRUE;
    c.out.push_back({h, perPixel, alpha});
    if (!perPixel && alpha >= 1.0f && Contains(r, c.bounds)) { c.covering = true; return FALSE; }
    return (int)c.out.size() < kMaxWindows;
}

} // namespace

bool Start(ID3D11Device* dev) {
    if (g_ok) return true;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {}
    try {
        if (!wgc::GraphicsCaptureSession::IsSupported()) { Log(L"underlay: window capture not supported"); return false; }
        using winrt::Windows::Foundation::Metadata::ApiInformation;
        if (!ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired")) {
            Log(L"underlay: borderless capture not available on this Windows");
            return false;
        }
        auto st = wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
        if (st != winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed) {
            Log(L"underlay: borderless capture not allowed (%d)", (int)st);
            return false;
        }
        ComPtr<IDXGIDevice> dxgi;
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dxgi)))) return false;
        winrt::com_ptr<::IInspectable> insp;
        if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()))) return false;
        g_wdev = insp.as<wgd::Direct3D11::IDirect3DDevice>();
    } catch (...) {
        Log(L"underlay: start failed");
        return false;
    }
    g_dev = dev;
    ComPtr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kShader, strlen(kShader), "underlay", nullptr, nullptr, "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsb, &err)) ||
        FAILED(D3DCompile(kShader, strlen(kShader), "underlay", nullptr, nullptr, "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psb, &err))) {
        Log(L"underlay: shader compile failed");
        return false;
    }
    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(CB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, nullptr, &g_cb);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &g_smp);
    D3D11_BLEND_DESC bl{};
    bl.RenderTarget[0].BlendEnable = TRUE;   // premultiplied alpha; opaque pictures have alpha 1
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bl, &g_blend);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE;
    rd.DepthClipEnable = TRUE;
    dev->CreateRasterizerState(&rd, &g_rast);
    if (!g_vs || !g_ps || !g_cb || !g_smp || !g_blend || !g_rast) return false;
    g_ok = true;
    Log(L"underlay: live window pictures behind the glass ready");
    return true;
}

void Stop() {
    for (auto& [h, c] : g_caps) c->close();
    g_caps.clear();
    g_order.clear();
    g_failed.clear();
    g_failLogged.clear();
    g_ok = false;
}

bool Active() { return g_ok && !g_caps.empty(); }

void Track(const std::vector<RECT>& covered) {
    if (!g_ok) return;
    double now = NowSeconds();
    g_order.clear();
    g_baseOk = false;
    RECT bounds{};
    for (auto& r : covered) UnionRect(&bounds, &bounds, &r);
    if (!IsRectEmpty(&bounds)) {
        EnumCtx ec{&covered, bounds, GetCurrentProcessId()};
        EnumWindows(EnumProc, (LPARAM)&ec);
        std::vector<EnumCtx::Win> wanted;
        bool needDesk = !ec.covering;
        HWND desk = needDesk ? DesktopWindow() : nullptr;
        if (desk) wanted.push_back({desk, false, 1.0f});
        for (auto it = ec.out.rbegin(); it != ec.out.rend(); ++it) wanted.push_back(*it);
        bool deskOk = !needDesk;
        for (auto& [h, perPixel, alpha] : wanted) {
            auto it = g_caps.find(h);
            if (it != g_caps.end() && it->second->broken) {   // closed or failed: start again later
                it->second->close();
                g_caps.erase(it);
                it = g_caps.end();
            }
            if (it == g_caps.end()) {
                auto f = g_failed.find(h);
                if (f != g_failed.end() && now - f->second < kRetrySeconds) continue;
                auto c = Open(h, h == desk);
                wchar_t cls[64] = {};
                GetClassNameW(h, cls, 64);
                if (!c) {
                    g_failed[h] = now;
                    if (!g_failLogged[h]) { g_failLogged[h] = true; Log(L"underlay: cannot capture %s", cls); }
                    continue;
                }
                c->started = now;
                g_failed.erase(h);
                it = g_caps.emplace(h, std::move(c)).first;
            }
            Cap* c = it->second.get();
            c->perPixel = perPixel;
            c->alpha = alpha;
            c->rect = c->desktop ? [&] { RECT r{}; GetWindowRect(h, &r); return r; }() : FrameRect(h);
            c->lastUsed = now;
            g_order.push_back(c);
            if (h == desk) deskOk = true;
        }
        g_baseOk = deskOk;
    }
    for (auto it = g_caps.begin(); it != g_caps.end();) {
        if (now - it->second->lastUsed > kKeepSeconds || !IsWindow(it->first)) {
            it->second->close();
            it = g_caps.erase(it);
        } else ++it;
    }
    // g_order may point at captures that were just ended: rebuild it from what is left.
    std::vector<Cap*> kept;
    for (Cap* c : g_order) {
        auto it = g_caps.find(c->hwnd);
        if (it != g_caps.end() && it->second.get() == c) kept.push_back(c);
    }
    g_order.swap(kept);
}

void Poll(std::vector<RECT>& changed) {
    if (!g_ok) return;
    ID3D11DeviceContext* ctx = nullptr;
    g_dev->GetImmediateContext(&ctx);
    if (!ctx) return;
    // Windows move between two Track calls (dragging): follow them every time.
    for (Cap* c : g_order) {
        if (c->desktop || !IsWindow(c->hwnd)) continue;
        RECT r = FrameRect(c->hwnd);
        if (!EqualRect(&r, &c->rect)) {
            RECT both{};
            UnionRect(&both, &r, &c->rect);
            c->rect = r;
            if (c->hasFrame) changed.push_back(both);
        }
    }
    for (auto& [h, cp] : g_caps) {
        Cap* c = cp.get();
        if (c->broken || !c->pool) continue;
        try {
            wgc::Direct3D11CaptureFrame latest{nullptr};
            while (auto f = c->pool.TryGetNextFrame()) {
                if (latest) latest.Close();
                latest = f;
            }
            if (!latest) continue;
            auto cs = latest.ContentSize();
            auto access = latest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> src;
            access->GetInterface(IID_PPV_ARGS(&src));
            bool keepFrame = false;
            if (src) {
                D3D11_TEXTURE2D_DESC sd{};
                src->GetDesc(&sd);
                // The pool has two buffers: holding the newest frame and sampling it directly
                // saves a copy of the whole window per frame (videos behind the glass).
                ComPtr<ID3D11ShaderResourceView> direct;
                if ((sd.BindFlags & D3D11_BIND_SHADER_RESOURCE) && SUCCEEDED(g_dev->CreateShaderResourceView(src.Get(), nullptr, &direct))) {
                    c->srv = direct;
                    c->tex.Reset();
                    if (c->held) c->held.Close();
                    c->held = latest;
                    keepFrame = true;
                    c->texW = (int)sd.Width; c->texH = (int)sd.Height;
                    c->cw = std::min<int>(cs.Width, c->texW);
                    c->ch = std::min<int>(cs.Height, c->texH);
                    c->hasFrame = c->cw > 0 && c->ch > 0;
                    changed.push_back(c->rect);
                } else if (!c->tex || c->texW != (int)sd.Width || c->texH != (int)sd.Height) {
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = sd.Width; td.Height = sd.Height; td.MipLevels = 1; td.ArraySize = 1;
                    td.Format = sd.Format; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    c->tex.Reset(); c->srv.Reset();
                    if (c->held) { c->held.Close(); c->held = nullptr; }
                    if (SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &c->tex))) g_dev->CreateShaderResourceView(c->tex.Get(), nullptr, &c->srv);
                    c->texW = (int)sd.Width; c->texH = (int)sd.Height;
                }
                if (!keepFrame && c->tex && c->srv) {
                    if (c->held) { c->held.Close(); c->held = nullptr; }
                    ctx->CopyResource(c->tex.Get(), src.Get());
                    c->cw = std::min<int>(cs.Width, c->texW);
                    c->ch = std::min<int>(cs.Height, c->texH);
                    c->hasFrame = c->cw > 0 && c->ch > 0;
                    changed.push_back(c->rect);
                }
            }
            if (!keepFrame) latest.Close();
            if (cs.Width > 0 && cs.Height > 0 && (cs.Width != c->poolSize.Width || cs.Height != c->poolSize.Height)) {
                // New size (the window is being resized): keep a copy of the held frame, so the
                // glass still has a picture until the first frame of the new size arrives.
                if (c->held && src) {
                    D3D11_TEXTURE2D_DESC sd{};
                    src->GetDesc(&sd);
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = sd.Width; td.Height = sd.Height; td.MipLevels = 1; td.ArraySize = 1;
                    td.Format = sd.Format; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    ComPtr<ID3D11Texture2D> own;
                    ComPtr<ID3D11ShaderResourceView> ownSrv;
                    if (SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &own)) && SUCCEEDED(g_dev->CreateShaderResourceView(own.Get(), nullptr, &ownSrv))) {
                        ctx->CopyResource(own.Get(), src.Get());
                        c->tex = own;
                        c->srv = ownSrv;
                    } else {
                        c->srv.Reset();
                        c->hasFrame = false;
                    }
                    c->held.Close();
                    c->held = nullptr;
                }
                c->poolSize = cs;
                c->pool.Recreate(g_wdev, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cs);
            }
        } catch (...) {
            c->broken = true;   // the window closed; Track ends the capture
        }
    }
    ctx->Release();
}

bool Ready(const RECT& r) {
    if (!g_ok || !g_baseOk || g_order.empty()) return false;
    double now = NowSeconds();
    bool base = false;
    for (Cap* c : g_order) {
        if (!Intersects(c->rect, r)) continue;
        if (c->hasFrame) { base = true; continue; }
        // Some windows never send a picture (nothing drawn yet, or hidden in another way): wait
        // briefly for the first one, then paint without them.
        if (now - c->started < kFirstFrameWait) return false;
    }
    return base;
}

void Draw(ID3D11RenderTargetView* rtv, int w, int h, const RECT& desk, const RECT& clip) {
    if (!g_ok || !rtv || w <= 0 || h <= 0) return;
    D3D11_RECT sc{std::clamp<LONG>(clip.left - desk.left, 0, w), std::clamp<LONG>(clip.top - desk.top, 0, h),
                  std::clamp<LONG>(clip.right - desk.left, 0, w), std::clamp<LONG>(clip.bottom - desk.top, 0, h)};
    if (sc.right <= sc.left || sc.bottom <= sc.top) return;
    ID3D11DeviceContext* ctx = nullptr;
    g_dev->GetImmediateContext(&ctx);
    if (!ctx) return;
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &sc);
    ctx->RSSetState(g_rast.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(g_blend.Get(), nullptr, 0xffffffff);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(g_vs.Get(), nullptr, 0);
    ctx->PSSetShader(g_ps.Get(), nullptr, 0);
    ID3D11Buffer* cbs[] = {g_cb.Get()};
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* ss[] = {g_smp.Get()};
    ctx->PSSetSamplers(0, 1, ss);
    for (Cap* c : g_order) {
        if (!c->hasFrame || !c->srv || !Intersects(c->rect, clip)) continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
        CB cb{};
        float l = (float)(c->rect.left - desk.left), t = (float)(c->rect.top - desk.top);
        float r = (float)(c->rect.right - desk.left), b = (float)(c->rect.bottom - desk.top);
        cb.dst[0] = l / w * 2 - 1; cb.dst[1] = 1 - t / h * 2;
        cb.dst[2] = r / w * 2 - 1; cb.dst[3] = 1 - b / h * 2;
        cb.src[0] = 0; cb.src[1] = 0;
        cb.src[2] = (float)c->cw / c->texW; cb.src[3] = (float)c->ch / c->texH;
        cb.opt[0] = c->perPixel ? 0.0f : 1.0f;
        cb.opt[1] = c->alpha;
        memcpy(m.pData, &cb, sizeof(cb));
        ctx->Unmap(g_cb.Get(), 0);
        ID3D11ShaderResourceView* srvs[] = {c->srv.Get()};
        ctx->PSSetShaderResources(0, 1, srvs);
        ctx->Draw(4, 0);
    }
    ID3D11ShaderResourceView* none[] = {nullptr};
    ctx->PSSetShaderResources(0, 1, none);
    ID3D11RenderTargetView* noRt[] = {nullptr};
    ctx->OMSetRenderTargets(1, noRt, nullptr);
    D3D11_RECT full{0, 0, w, h};
    ctx->RSSetScissorRects(1, &full);
    ctx->Release();
}

} // namespace q::underlay
