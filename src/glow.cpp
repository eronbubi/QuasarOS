// QuasarOS - Quasar Intelligence edge glow: a soft rainbow light (blue, purple, pink, orange)
// that flows around the screen edges while the model thinks or writes. Click-through,
// topmost, fades in and out. The glow is computed by a small pixel shader at half resolution
// and scaled up by Direct2D (the light is soft, so the upscale is invisible).
#include "ai.h"
#include "layer.h"
#include <d3dcompiler.h>
#include <set>

namespace q {

static const char* kGlowHlsl = R"(
cbuffer C : register(b0) { float4 A; float4 B; };   // A: full w, h, time, alpha   B: scale, dark
struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VO vs(uint id : SV_VertexID) {
    VO o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 pal(float t) {
    float3 c0 = float3(0.05, 0.42, 1.00);   // blue
    float3 c1 = float3(0.55, 0.18, 1.00);   // purple
    float3 c2 = float3(1.00, 0.16, 0.58);   // pink
    float3 c3 = float3(1.00, 0.50, 0.08);   // orange
    t = frac(t) * 4.0;
    if (t < 1.0) return lerp(c0, c1, smoothstep(0, 1, t));
    if (t < 2.0) return lerp(c1, c2, smoothstep(0, 1, t - 1.0));
    if (t < 3.0) return lerp(c2, c3, smoothstep(0, 1, t - 2.0));
    return lerp(c3, c0, smoothstep(0, 1, t - 3.0));
}
float4 ps(VO i) : SV_Target {
    float W = A.x, H = A.y, T = A.z, sc = B.x;
    float2 p = i.uv * float2(W, H);
    float d = min(min(p.x, W - p.x), min(p.y, H - p.y));
    // position around the screen (0..1), from the angle seen from the centre
    float2 c = (p - float2(W, H) * 0.5) / float2(W, H);
    float ang = atan2(c.y, c.x) / 6.2831853 + 0.5;
    // the band breathes: wider and narrower in slow waves that run along the edge
    float wave = 0.70 + 0.30 * sin(ang * 6.2831853 * 3.0 + T * 1.6) * sin(ang * 6.2831853 * 2.0 - T * 1.05);
    float wide = exp(-d / (30.0 * sc * wave));
    float mid = exp(-d / (9.0 * sc));
    float core = exp(-d / (2.4 * sc));
    float3 col = pal(ang + T * 0.11);
    col = lerp(col, pal(ang * 2.0 - T * 0.07 + 0.37), 0.30);
    float a = saturate(wide * 0.50 + mid * 0.45 + core * 0.85) * A.w;
    return float4(col * a, a);
}
)";

// The glow window is layered (click-through). On a layered window ValidateRect, which the shared
// Layer window procedure uses for WM_PAINT, leaves the update region set and WM_PAINT never stops
// coming (the message loop spun at 100 %). BeginPaint/EndPaint clears it.
static WNDPROC g_glowBaseProc = nullptr;
static LRESULT CALLBACK GlowWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    return CallWindowProcW(g_glowBaseProc, h, m, w, l);
}

class GlowLayer : public Layer {
public:
    std::set<const void*> owners;
    Spring fade;
    double t0 = NowSeconds();
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> texRtv;
    ComPtr<ID2D1Bitmap1> bmp;
    ComPtr<ID3D11BlendState> blendOff;
    ComPtr<ID3D11RasterizerState> rast;
    int tw = 0, th = 0;
    bool ready = false;

    bool init() {
        if (!create(L"QuasarOS Glow", false, true, true)) return false;
        // Click-through: mouse input goes to whatever is below.
        LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
        SetWindowLongW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED | WS_EX_TRANSPARENT);
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        g_glowBaseProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)GlowWndProc);
        RECT m = g.monitor;
        setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
        fade.stiffness = 60;
        fade.damping = 16;
        ComPtr<ID3DBlob> vb, pb, err;
        if (FAILED(D3DCompile(kGlowHlsl, strlen(kGlowHlsl), "glow", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
            FAILED(D3DCompile(kGlowHlsl, strlen(kGlowHlsl), "glow", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &pb, &err))) {
            Log(L"glow: shader failed %S", err ? (const char*)err->GetBufferPointer() : "");
            return false;
        }
        gfx.dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &vs);
        gfx.dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ps);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 32;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        gfx.dev->CreateBuffer(&bd, nullptr, &cb);
        D3D11_BLEND_DESC bl{};
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        gfx.dev->CreateBlendState(&bl, &blendOff);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        gfx.dev->CreateRasterizerState(&rd, &rast);
        ready = vs && ps && cb && blendOff && rast;
        shell.add(this);
        return ready;
    }

    bool ensureTexture() {
        int W = std::max(2, w / 2), H = std::max(2, h / 2);
        if (tex && tw == W && th == H) return true;
        tex.Reset(); texRtv.Reset(); bmp.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(gfx.dev->CreateTexture2D(&td, nullptr, &tex))) return false;
        gfx.dev->CreateRenderTargetView(tex.Get(), nullptr, &texRtv);
        ComPtr<IDXGISurface> surf;
        tex.As(&surf);
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(gfx.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmp))) return false;
        tw = W; th = H;
        return true;
    }

    void renderGlow(float alpha) {
        if (!ready || !ensureTexture()) return;
        GpuLock lock;
        auto* ctx = gfx.ctx.Get();
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
        float* f = (float*)m.pData;
        f[0] = (float)w; f[1] = (float)h; f[2] = (float)(NowSeconds() - t0); f[3] = alpha;
        f[4] = g.scale; f[5] = g.dark ? 1.0f : 0.0f; f[6] = 0; f[7] = 0;
        ctx->Unmap(cb.Get(), 0);
        float clear[4] = {0, 0, 0, 0};
        ctx->ClearRenderTargetView(texRtv.Get(), clear);
        D3D11_VIEWPORT vp{0, 0, (float)tw, (float)th, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rast.Get());
        ctx->OMSetRenderTargets(1, texRtv.GetAddressOf(), nullptr);
        float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(blendOff.Get(), bf, 0xFFFFFFFF);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
        ctx->Draw(3, 0);
        ID3D11RenderTargetView* none = nullptr;
        ctx->OMSetRenderTargets(1, &none, nullptr);
    }

    void set(const void* owner, bool on) {
        size_t before = owners.size();
        if (on) owners.insert(owner);
        else owners.erase(owner);
        if (owners.size() == before) return;
        fade.target = owners.empty() ? 0.0f : 1.0f;
        if (!owners.empty() && !visible()) {
            RECT m = g.monitor;
            setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
            fade.snap(0);
            fade.target = 1;
            show(true, false);
        }
        invalidate();
    }

    bool usesGlass() const override { return false; }
    bool animating() const override { return visible(); }
    void update(float dt) override {
        if (!visible()) return;
        fade.step(dt);
        if (owners.empty() && fade.x < 0.01f) { show(false); return; }
        renderGlow(std::clamp(fade.x, 0.0f, 1.0f));
    }
    void draw(ID2D1DeviceContext* dc) override {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        if (bmp) dc->DrawBitmap(bmp.Get(), D2D1::RectF(0, 0, (float)w, (float)h), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
};

static GlowLayer* g_glow = nullptr;
static bool g_glowFailed = false;

void GlowSet(const void* owner, bool on) {
    if (g_glowFailed) return;
    if (!g_glow) {
        if (!on) return;
        g_glow = new GlowLayer();
        if (!g_glow->init()) { Log(L"glow: init failed"); g_glowFailed = true; return; }
    }
    g_glow->set(owner, on);
}

// Developer check: is the glow window really click-through and on screen?
HWND GlowWindow() { return g_glow ? g_glow->hwnd : nullptr; }

} // namespace q
