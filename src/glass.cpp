// QuasarOS - Liquid Glass renderer (D3D11 pixel shader over the captured desktop).
#include "glass.h"
#include "capture.h"
#include <d3dcompiler.h>

namespace q {

GlassParams glassParams;
GlassRenderer glass;

static const int kMaxShapes = 24;

void GlassParams::load() {
    KeyFile k;
    if (!k.load(g.dataDir + L"\\glass.ini")) return;
    refraction = k.getf(L"refraction", refraction);
    bezel = k.getf(L"bezel", bezel);
    blur = k.getf(L"blur", blur);
    frost = k.getf(L"frost", frost);
    dispersion = k.getf(L"dispersion", dispersion);
    specular = k.getf(L"specular", specular);
    tint = k.getf(L"tint", tint);
    saturation = k.getf(L"saturation", saturation);
    shadow = k.getf(L"shadow", shadow);
    shadowRadius = k.getf(L"shadowRadius", shadowRadius);
    lightAngle = k.getf(L"lightAngle", lightAngle);
    edgeSign = k.getf(L"edgeSign", edgeSign);
    smooth = k.getf(L"smooth", smooth);
}

bool GlassParams::set(const std::wstring& n, float v) {
    std::pair<const wchar_t*, float*> m[] = {
        {L"refraction", &refraction}, {L"bezel", &bezel}, {L"blur", &blur}, {L"frost", &frost}, {L"dispersion", &dispersion},
        {L"specular", &specular}, {L"tint", &tint}, {L"saturation", &saturation}, {L"shadow", &shadow},
        {L"shadowRadius", &shadowRadius}, {L"lightAngle", &lightAngle}, {L"edgeSign", &edgeSign}, {L"smooth", &smooth}};
    for (auto& [k, p] : m)
        if (n == k) { *p = v; return true; }
    return false;
}

void GlassParams::save() const {
    KeyFile k;
    k.setf(L"refraction", refraction);
    k.setf(L"bezel", bezel);
    k.setf(L"blur", blur);
    k.setf(L"frost", frost);
    k.setf(L"dispersion", dispersion);
    k.setf(L"specular", specular);
    k.setf(L"tint", tint);
    k.setf(L"saturation", saturation);
    k.setf(L"shadow", shadow);
    k.setf(L"shadowRadius", shadowRadius);
    k.setf(L"lightAngle", lightAngle);
    k.setf(L"edgeSign", edgeSign);
    k.setf(L"smooth", smooth);
    k.save(g.dataDir + L"\\glass.ini");
}

static const char* kShader = R"HLSL(
cbuffer CB : register(b0) {
    float2 origin; float2 texSize;
    float2 layerSize; float count; float scale;
    float refraction; float bezel; float blurPx; float dispersion;
    float specular; float tint; float saturation; float shadow;
    float shadowRadius; float lightAngle; float edgeSign; float smoothK;
    float dark; float maxMip; float time; float frostPx;
    float4 sampleClamp;  // screen pixels the glass may take its picture from (x0, y0, x1, y1); x1 <= x0: anywhere
    float4 rects[24];
    float4 params[24];   // radius, opacity, press, tintBoost
    float4 extra[24];    // group, regular, blur override (px), darken
};
Texture2D desk : register(t0);
SamplerState samp : register(s0);

struct VSOut { float4 pos : SV_Position; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

// Rounded box. Capsules and circles (radius >= half the short side) are exact round shapes;
// other boxes get slightly continuous corners like Apple's.
float sdBox(float2 p, float4 r, float rad) {
    float2 hs = r.zw * 0.5;
    float2 c = r.xy + hs;
    float hmin = min(hs.x, hs.y);
    bool capsule = rad >= hmin - 0.5;
    rad = min(rad, hmin);
    float2 q = abs(p - c) - hs + rad;
    float2 m = max(q, 0.0);
    float n = capsule ? 2.0 : 2.35;
    float corner = pow(pow(m.x, n) + pow(m.y, n), 1.0 / n);
    return corner + min(max(q.x, q.y), 0.0) - rad;
}

float smin(float a, float b, float k) {
    if (k <= 0.0) return min(a, b);
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

// Distance to the union of all shapes. Shapes in the same group melt together.
float scene(float2 p, out int nearest) {
    float g0 = 1e6, g1 = 1e6, g2 = 1e6, g3 = 1e6;
    float best = 1e6; nearest = 0;
    int n = (int)count;
    [loop] for (int i = 0; i < n; ++i) {
        float4 pr = params[i];
        // fade: shapes shrink towards their centre while disappearing
        float4 r = rects[i];
        float shrink = (1.0 - pr.y) * min(r.z, r.w) * 0.25;
        r += float4(shrink, shrink, -2.0 * shrink, -2.0 * shrink);
        float d = sdBox(p, r, pr.x);
        if (d < best) { best = d; nearest = i; }
        int gid = ((int)extra[i].x) & 7;
        float k = smoothK * scale;
        if (gid == 0) g0 = smin(g0, d, k);
        else if (gid == 1) g1 = smin(g1, d, k);
        else if (gid == 2) g2 = smin(g2, d, k);
        else g3 = smin(g3, d, k);
    }
    return min(min(g0, g1), min(g2, g3));
}

float sceneD(float2 p) { int n; return scene(p, n); }

static bool g_clampOn = true;
float2 clampPix(float2 q) {
    return (g_clampOn && sampleClamp.z > sampleClamp.x) ? clamp(q, sampleClamp.xy, sampleClamp.zw) : q;
}

float3 blurSample(float2 pix, float rad) {
    pix = clampPix(pix);
    float2 inv = 1.0 / texSize;
    if (rad < 0.75) return desk.SampleLevel(samp, pix * inv, 0).rgb;
    float lod = clamp(log2(rad) - 0.6, 0.0, maxMip);
    float3 acc = desk.SampleLevel(samp, pix * inv, lod).rgb * 0.2;
    [unroll] for (int i = 0; i < 8; ++i) {
        float a = i * 0.7853982 + 0.3926991;
        float2 o = float2(cos(a), sin(a)) * rad * 0.7;
        acc += desk.SampleLevel(samp, (pix + o) * inv, lod).rgb * 0.1;
    }
    return acc;
}

float4 PS(VSOut i) : SV_Target {
    float2 p = i.pos.xy;
    int ni;
    float d = scene(p, ni);
    float4 pr = params[ni];
    float opacity = pr.y;
    g_clampOn = (((int)extra[ni].x) & 8) == 0;

    // Drop shadow (below the glass).
    float sr = max(shadowRadius * scale, 1.0);
    float ds = sceneD(p - float2(0, sr * 0.22));
    float sa = shadow * opacity * pow(saturate(1.0 - ds / sr), 2.4);
    if (d > 0.75) return float4(0, 0, 0, sa);

    // Outward normal from the distance field.
    float2 n = float2(sceneD(p + float2(1, 0)) - sceneD(p - float2(1, 0)),
                      sceneD(p + float2(0, 1)) - sceneD(p - float2(0, 1)));
    float nl = length(n);
    n = nl > 1e-4 ? n / nl : float2(0, -1);

    float e = max(-d, 0.0);                 // distance inside the glass
    float bez = max(bezel * scale, 1.0);
    float t = saturate(e / bez);
    float k = 1.0 - t;

    // Lens: a rounded rim (circular profile) bends light; the flat middle does not.
    float disp = refraction * bez * 1.15 * pow(k, 1.5);
    float2 screenPix = origin + p;
    float2 dir = -n * edgeSign;
    float2 basePix = screenPix + dir * disp;
    // The Dock only shows what is really under it: windows right above it are not pulled in.
    basePix = clampPix(basePix);

    // Pressed glass magnifies its centre a little.
    if (pr.z > 0.001) {
        float4 r = rects[ni];
        float2 c = origin + r.xy + r.zw * 0.5;
        basePix = c + (basePix - c) * (1.0 - pr.z * 0.08);
    }

    float rad = (extra[ni].z > 0.0 ? extra[ni].z : (extra[ni].y > 0.5 ? frostPx : blurPx)) * scale;
    float3 col;
    float dk = dispersion * k * k;
    if (dk > 0.01) {
        float2 off = dir * disp * dk * 0.45 + dir * dk * 1.5 * scale;
        col.r = blurSample(basePix + off, rad).r;
        col.g = blurSample(basePix, rad).g;
        col.b = blurSample(basePix - off, rad).b;
    } else {
        col = blurSample(basePix, rad);
    }

    // Vibrancy and tint.
    float lum = dot(col, float3(0.2126, 0.7152, 0.0722));
    col = lerp(lum.xxx, col, saturation);
    float3 tintCol = dark > 0.5 ? float3(0.13, 0.13, 0.14) : float3(0.985, 0.985, 0.99);
    col = lerp(col, tintCol, saturate(tint + pr.w));

    // Fresnel: the steep rim reflects more of the surroundings.
    float3 envCol = dark > 0.5 ? float3(0.42, 0.42, 0.45) : float3(1.0, 1.0, 1.0);
    col = lerp(col, envCol, pow(k, 3.0) * 0.20 * saturate(specular));

    // Directional specular: thin bright rim plus a broader soft band, lit from lightAngle
    // with a weaker counter-light on the opposite side.
    float2 L = float2(cos(lightAngle), sin(lightAngle));
    float facing = dot(n, L);
    float rim = exp(-e / (1.15 * scale));
    float band = exp(-e / (5.0 * scale));
    float hl = pow(saturate(facing), 2.0) + 0.6 * pow(saturate(-facing), 2.0);
    float spec = specular * (rim * (0.22 + 1.25 * hl) + band * 0.16 * hl);
    col = 1.0 - (1.0 - col) * (1.0 - saturate(spec));
    // Depth: slight inner shade away from the light, and a hairline that defines the
    // edge on bright backgrounds.
    col *= 1.0 - 0.07 * specular * exp(-e / (bez * 0.35)) * saturate(-facing);
    float hair = exp(-e / (0.7 * scale)) * (dark > 0.5 ? 0.0 : 0.09) * (1.0 - saturate(hl));
    col *= 1.0 - hair;

    col *= 1.0 - extra[ni].w;
    float a = saturate(0.5 - d) * opacity;
    float outA = a + sa * (1.0 - a);
    return float4(col * a, outA);
}
)HLSL";

bool GlassRenderer::init() {
    ComPtr<ID3DBlob> vsb, psb, err;
    UINT fl = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if (FAILED(D3DCompile(kShader, strlen(kShader), "glass", nullptr, nullptr, "VS", "vs_5_0", fl, 0, &vsb, &err))) {
        Log(L"glass VS compile: %S", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    if (FAILED(D3DCompile(kShader, strlen(kShader), "glass", nullptr, nullptr, "PS", "ps_5_0", fl, 0, &psb, &err))) {
        Log(L"glass PS compile: %S", err ? (const char*)err->GetBufferPointer() : "?");
        return false;
    }
    gfx.dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
    gfx.dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_);

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = (7 + kMaxShapes * 3) * 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    gfx.dev->CreateBuffer(&bd, nullptr, &cb_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    gfx.dev->CreateSamplerState(&sd, &samp_);

    D3D11_BLEND_DESC bl{};
    bl.RenderTarget[0].BlendEnable = FALSE;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    gfx.dev->CreateBlendState(&bl, &blend_);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    gfx.dev->CreateRasterizerState(&rd, &rast_);
    return true;
}

void GlassRenderer::render(ID3D11RenderTargetView* rtv, int w, int h, POINT layerOrigin,
                           const std::vector<GlassShape>& shapes, bool darkContent, const RECT* sampleClamp) {
    auto* ctx = gfx.ctx.Get();
    float clear[4] = {0, 0, 0, 0};
    ctx->ClearRenderTargetView(rtv, clear);
    if (shapes.empty() || !capture.ready() || !capture.srv()) return;

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    float* f = (float*)m.pData;
    memset(f, 0, (7 + kMaxShapes * 3) * 16);
    RECT dr = capture.desktopRect();
    const GlassParams& gp = glassParams;
    int n = std::min((int)shapes.size(), kMaxShapes);
    f[0] = (float)(layerOrigin.x - dr.left);
    f[1] = (float)(layerOrigin.y - dr.top);
    f[2] = (float)capture.width();
    f[3] = (float)capture.height();
    f[4] = (float)w; f[5] = (float)h; f[6] = (float)n; f[7] = g.scale;
    f[8] = gp.refraction; f[9] = gp.bezel; f[10] = gp.blur; f[11] = gp.dispersion;
    f[12] = gp.specular; f[13] = gp.tint; f[14] = gp.saturation; f[15] = gp.shadow;
    f[16] = gp.shadowRadius; f[17] = gp.lightAngle * 3.14159265f / 180.0f; f[18] = gp.edgeSign; f[19] = gp.smooth;
    f[20] = (darkContent || g.dark) ? 1.0f : 0.0f;
    f[21] = (float)(capture.mipLevels() - 1);
    f[22] = (float)fmod(NowSeconds(), 1000.0);
    f[23] = gp.frost;
    if (sampleClamp) {
        f[24] = (float)(sampleClamp->left - dr.left);
        f[25] = (float)(sampleClamp->top - dr.top);
        f[26] = (float)(sampleClamp->right - dr.left - 1);
        f[27] = (float)(sampleClamp->bottom - dr.top - 1);
    }
    float* rects = f + 28;
    float* params = rects + kMaxShapes * 4;
    float* extra = params + kMaxShapes * 4;
    for (int i = 0; i < n; ++i) {
        const GlassShape& s = shapes[i];
        rects[i * 4 + 0] = s.rect.left;
        rects[i * 4 + 1] = s.rect.top;
        rects[i * 4 + 2] = s.rect.right - s.rect.left;
        rects[i * 4 + 3] = s.rect.bottom - s.rect.top;
        params[i * 4 + 0] = s.radius;
        params[i * 4 + 1] = std::clamp(s.opacity, 0.0f, 1.0f);
        params[i * 4 + 2] = s.press;
        params[i * 4 + 3] = s.tintBoost;
        extra[i * 4 + 0] = (float)(std::clamp(s.group, 0, 3) + (s.noClamp ? 8 : 0));
        extra[i * 4 + 1] = s.regular ? 1.0f : 0.0f;
        extra[i * 4 + 2] = s.blurPx;
        extra[i * 4 + 3] = s.darken;
    }
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(rast_.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(blend_.Get(), nullptr, 0xffffffff);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11Buffer* cbs[] = {cb_.Get()};
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[] = {capture.srv()};
    ctx->PSSetShaderResources(0, 1, srvs);
    ID3D11SamplerState* ss[] = {samp_.Get()};
    ctx->PSSetSamplers(0, 1, ss);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[] = {nullptr};
    ctx->PSSetShaderResources(0, 1, none);
    ID3D11RenderTargetView* noRt[] = {nullptr};
    ctx->OMSetRenderTargets(1, noRt, nullptr);
}

} // namespace q
