// QuasarOS - Liquid Glass renderer (D3D11 pixel shader over the captured desktop).
#include "glass.h"
#include "capture.h"
#include <d3dcompiler.h>

namespace q {

GlassParams glassParams;
GlassRenderer glass;

static const int kMaxShapes = 24;
static const int kHeadVecs = 8;    // float4s before the arrays in the constant buffer
static const int kArrays = 4;
static const int kMaxCells = 256;  // screen cells with the shapes that matter in them
static const int kBufferBytes = (kHeadVecs + kMaxShapes * kArrays + kMaxCells + kMaxCells / 4) * 16;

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
    // Before 3.2 "Menu blur" had no effect on menus, Control Center, Spotlight and banners (they used
    // a fixed 6). Whoever left it at the old default keeps that look; a chosen value now counts.
    if (k.geti(L"version", 1) < 2 && std::fabs(frost - 2.5f) < 0.01f) frost = 6.0f;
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
    k.seti(L"version", 2);
    k.save(g.dataDir + L"\\glass.ini");
}

static const char* kShader = R"HLSL(
cbuffer CB : register(b0) {
    float2 origin; float2 texSize;
    float2 layerSize; float count; float scale;
    float refraction; float bezel; float blurPx; float dispersion;
    float specular; float tint; float saturation; float shadow;
    float shadowRadius; float lightAngle; float edgeSign; float smoothK;
    float tone; float maxMip; float time; float frostPx;
    float4 sampleClamp;  // screen pixels the glass may take its picture from (x0, y0, x1, y1); x1 <= x0: anywhere
    float4 fx;           // pointer: x, y (layer pixels), light 0..1, press 0..1
    float4 rects[24];
    float4 params[24];   // radius, opacity, press, tintBoost
    float4 extra[24];    // group (+ 64: no sample clamp), frost factor (0: clear glass), blur override (px), darken
    float4 melt[24];     // melting within the group, melting with everything, unused, unused
    float4 cells[256];   // x0, y0, x1, y1 (layer pixels)
    uint4 masks[64];     // per cell: which shapes can reach it (bits)
};
Texture2D desk : register(t0);
SamplerState samp : register(s0);

struct VSOut { float4 pos : SV_Position; nointerpolation uint mask : MASK; };
VSOut VS(uint id : SV_VertexID, uint cell : SV_InstanceID) {
    VSOut o;
    float4 c = cells[cell];
    float2 p = float2((id & 1) ? c.z : c.x, (id & 2) ? c.w : c.y);
    o.pos = float4(p / layerSize * float2(2, -2) + float2(-1, 1), 0, 1);
    o.mask = masks[cell >> 2][cell & 3];
    return o;
}

// Rounded box: outward direction (xy) and signed distance (z) in one go. Capsules and circles
// (radius >= half the short side) are exact round shapes; other boxes get slightly continuous
// corners like Apple's.
float3 box(float2 p, float4 r, float rad) {
    float2 hs = r.zw * 0.5;
    float2 v = p - (r.xy + hs);
    float hmin = min(hs.x, hs.y);
    bool capsule = rad >= hmin - 0.5;
    rad = min(rad, hmin);
    float2 sg = float2(v.x < 0.0 ? -1.0 : 1.0, v.y < 0.0 ? -1.0 : 1.0);
    float2 q = abs(v) - hs + rad;
    if (min(q.x, q.y) <= 0.0)
        return q.x > q.y ? float3(sg.x, 0.0, q.x - rad) : float3(0.0, sg.y, q.y - rad);
    if (capsule) {
        float l = length(q);
        return float3(sg * q / l, l - rad);
    }
    float2 g = pow(q, 1.35);                                   // exponent 2.35
    return float3(sg * normalize(g), pow(dot(g, q), 1.0 / 2.35) - rad);
}

// Smooth union (polynomial); the directions blend like the distances do.
float3 join(float3 a, float3 b, float k) {
    if (b.z < a.z) { float3 t = a; a = b; b = t; }
    float h = k > 0.0 ? max(k - (b.z - a.z), 0.0) / k : 0.0;
    return float3(lerp(a.xy, b.xy, h * 0.5), a.z - h * h * k * 0.25);
}

// The union of all shapes: outward direction, distance, index of the nearest shape. Shapes come
// sorted by group; a group melts together, a "melter" (at the end) melts with everything.
float4 scene(float2 p, uint mask) {
    float3 res = float3(0, -1, 1e6), cur = res;
    float best = 1e6;
    int near = 0, gid = -1;
    float k = smoothK * scale;
    [loop] while (mask != 0) {
        int i = (int)firstbitlow(mask);
        mask &= mask - 1;
        float3 b = box(p, rects[i], params[i].x);
        if (b.z < best) { best = b.z; near = i; }
        int gi = ((int)extra[i].x) & 63;
        if (melt[i].y > 0.0) {
            if (cur.z < res.z) res = cur;
            cur = float3(0, -1, 1e6);
            gid = -1;
            res = join(res, b, k * melt[i].y);
        } else if (gi == gid) {
            cur = join(cur, b, k * melt[i].x);
        } else {
            if (cur.z < res.z) res = cur;
            cur = b;
            gid = gi;
        }
    }
    return float4(cur.z < res.z ? cur : res, near);
}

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

static const float3 kLum = float3(0.2126, 0.7152, 0.0722);

// Brightness of the wider surroundings of a point (about 64 px), for the tint.
float around(float2 pix) {
    float2 inv = 1.0 / texSize;
    float lod = min(5.0, maxMip);
    float3 c = 0;
    [unroll] for (int i = 0; i < 4; ++i)
        c += desk.SampleLevel(samp, clampPix(pix + float2((i & 1) ? 18 : -18, (i & 2) ? 18 : -18)) * inv, lod).rgb;
    return dot(c * 0.25, kLum);
}

float4 PS(VSOut i) : SV_Target {
    float2 p = i.pos.xy;
    float4 sc = scene(p, i.mask);
    float d = sc.z;
    int ni = (int)sc.w;
    float4 pr = params[ni];
    float opacity = pr.y;

    // Drop shadow (below the glass); only where the glass does not cover it.
    float sa = 0.0;
    [branch] if (d > -1.0) {
        float sr = max(shadowRadius * scale, 1.0);
        if (d > sr * 1.22 + 1.0) return 0;
        float ds = scene(p - float2(0, sr * 0.22), i.mask).z;
        sa = shadow * opacity * pow(saturate(1.0 - ds / sr), 2.4);
        if (d > 0.75) return float4(0, 0, 0, sa);
    }

    g_clampOn = (((int)extra[ni].x) & 64) == 0;
    float nl = length(sc.xy);
    float2 n = nl > 1e-4 ? sc.xy / nl : float2(0, -1);         // outward

    float e = max(-d, 0.0);                 // distance inside the glass
    float bez = max(bezel * scale, 1.0);
    float k = 1.0 - saturate(e / bez);

    // Lens: a rounded rim (circular profile) bends light; the flat middle does not.
    float disp = refraction * bez * 1.15 * pow(k, 1.5);
    float2 screenPix = origin + p;
    float2 dir = -n * edgeSign;
    // The Dock only shows what is really under it: windows right above it are not pulled in.
    float2 basePix = clampPix(screenPix + dir * disp);

    // Pressed glass bulges under the pointer and magnifies what is behind it.
    [branch] if (pr.z > 0.001) {
        float2 v = basePix - (origin + fx.xy);
        float R = 84.0 * scale;
        basePix -= v * pr.z * 0.30 * exp(-dot(v, v) / (R * R));
    }

    float rad = (extra[ni].z > 0.0 ? extra[ni].z : (extra[ni].y > 0.0 ? frostPx * extra[ni].y : blurPx)) * scale;
    float3 col;
    float dk = dispersion * k * k;
    [branch] if (dk > 0.01) {
        float2 off = dir * disp * dk * 0.45 + dir * dk * 1.5 * scale;
        col.r = blurSample(basePix + off, rad).r;
        col.g = blurSample(basePix, rad).g;
        col.b = blurSample(basePix - off, rad).b;
    } else {
        col = blurSample(basePix, rad);
    }

    // Vibrancy and tint. Regular glass carries text: where something behind it is too dark for light
    // glass (or too bright for dark glass) it takes just enough tint to stay readable, and more of it
    // the less the blur hides.
    col = lerp(dot(col, kLum).xxx, col, saturation);
    float3 tintCol = lerp(float3(0.985, 0.985, 0.99), float3(0.17, 0.17, 0.18), tone);
    float amount = tint + pr.w;
    [branch] if (extra[ni].y > 0.0) {
        float a = around(basePix), here = dot(col, kLum);
        float lo = min(a, here), hi = max(a, here);
        float sharp = 1.0 - saturate(rad / (5.0 * scale));
        float light = saturate((0.68 + 0.14 * sharp - lo) / max(0.985 - lo, 0.05));
        float dark = saturate((hi - 0.36 + 0.08 * sharp) / max(hi - 0.17, 0.05));
        amount = max(amount + 0.10 * (1.0 - tone), lerp(light, dark, tone));
    }
    col = lerp(col, tintCol, saturate(amount));

    [branch] if (k > 0.0 || fx.z > 0.001) {
        // Fresnel: the steep rim mirrors what lies around the glass.
        float3 env = desk.SampleLevel(samp, clampPix(screenPix + n * (bez * 0.9 + 26.0 * scale)) / texSize, min(4.5, maxMip)).rgb;
        col = lerp(col, env, k * k * k * 0.42 * saturate(specular));

        // Directional specular: thin bright rim plus a broader soft band, lit from lightAngle
        // with a weaker counter-light on the opposite side. The light takes on some of the
        // colour of the surroundings.
        float2 L = float2(cos(lightAngle), sin(lightAngle));
        float facing = dot(n, L);
        float rim = exp(-e / (1.15 * scale));
        float band = exp(-e / (5.0 * scale));
        float hl = pow(saturate(facing), 2.0) + 0.6 * pow(saturate(-facing), 2.0);
        float spec = specular * (rim * (0.22 + 1.25 * hl) + band * 0.16 * hl);
        // The pointer carries a small light: the rim near it lights up, the glass glows softly.
        float2 v = p - fx.xy;
        float r2 = dot(v, v) / (scale * scale);
        spec += fx.z * specular * (exp(-r2 / 14400.0) * (rim * 0.75 + band * 0.20)
                                 + exp(-r2 / 4900.0) * (0.055 + 0.10 * saturate(fx.w)));
        float peak = max(max(env.r, env.g), max(env.b, 0.12));
        float3 glint = lerp(float3(1, 1, 1), env / peak, 0.30);
        col = 1.0 - (1.0 - col) * (1.0 - saturate(spec) * glint);
        // Depth: slight inner shade away from the light, and a hairline that defines the
        // edge on bright backgrounds.
        col *= 1.0 - 0.07 * specular * exp(-e / (bez * 0.35)) * saturate(-facing);
        col *= 1.0 - rim * 0.09 * (1.0 - tone) * (1.0 - saturate(hl));
    }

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
    bd.ByteWidth = kBufferBytes;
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
                           const std::vector<GlassShape>& shapesIn, float tone, const RECT* sampleClamp, const GlassFx& fx) {
    auto* ctx = gfx.ctx.Get();
    float clear[4] = {0, 0, 0, 0};
    ctx->ClearRenderTargetView(rtv, clear);
    if (shapesIn.empty() || !capture.ready() || !capture.srv()) return;
    // The shader walks the shapes group by group, the ones that melt with everything last.
    std::vector<GlassShape> shapes = shapesIn;
    shapes.erase(std::remove_if(shapes.begin(), shapes.end(), [](const GlassShape& a) { return a.opacity <= 0.001f; }), shapes.end());
    if (shapes.empty()) return;
    if (shapes.size() > (size_t)kMaxShapes) shapes.resize(kMaxShapes);
    std::stable_sort(shapes.begin(), shapes.end(), [](const GlassShape& a, const GlassShape& b) {
        bool am = a.melter > 0, bm = b.melter > 0;
        return am != bm ? bm : a.group < b.group;
    });

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    float* f = (float*)m.pData;
    memset(f, 0, kBufferBytes);
    RECT dr = capture.desktopRect();
    const GlassParams& gp = glassParams;
    int n = (int)shapes.size();
    f[0] = (float)(layerOrigin.x - dr.left);
    f[1] = (float)(layerOrigin.y - dr.top);
    f[2] = (float)capture.width();
    f[3] = (float)capture.height();
    f[4] = (float)w; f[5] = (float)h; f[6] = (float)n; f[7] = g.scale;
    f[8] = gp.refraction; f[9] = gp.bezel; f[10] = gp.blur; f[11] = gp.dispersion;
    f[12] = gp.specular; f[13] = gp.tint; f[14] = gp.saturation; f[15] = gp.shadow;
    f[16] = gp.shadowRadius; f[17] = gp.lightAngle * 3.14159265f / 180.0f; f[18] = gp.edgeSign; f[19] = gp.smooth;
    f[20] = std::clamp(tone, 0.0f, 1.0f);
    f[21] = (float)(capture.mipLevels() - 1);
    f[22] = (float)fmod(NowSeconds(), 1000.0);
    f[23] = gp.frost;
    if (sampleClamp) {
        f[24] = (float)(sampleClamp->left - dr.left);
        f[25] = (float)(sampleClamp->top - dr.top);
        f[26] = (float)(sampleClamp->right - dr.left - 1);
        f[27] = (float)(sampleClamp->bottom - dr.top - 1);
    }
    f[28] = fx.x; f[29] = fx.y; f[30] = std::clamp(fx.light, 0.0f, 1.0f); f[31] = fx.press;
    float* rects = f + kHeadVecs * 4;
    float* params = rects + kMaxShapes * 4;
    float* extra = params + kMaxShapes * 4;
    float* melt = extra + kMaxShapes * 4;
    float mostMelt = 0;
    D2D1_RECT_F all = D2D1::RectF(1e6f, 1e6f, -1e6f, -1e6f);
    for (int i = 0; i < n; ++i) {
        const GlassShape& s = shapes[i];
        float o = std::clamp(s.opacity, 0.0f, 1.0f);
        float rw = s.rect.right - s.rect.left, rh = s.rect.bottom - s.rect.top;
        // Fade: shapes shrink towards their centre while disappearing. Small pressed ones swell a little.
        float in = (1.0f - o) * std::min(rw, rh) * 0.25f;
        if (s.press > 0 && std::max(rw, rh) < S(380)) in -= S(2.5f) * s.press;
        rects[i * 4 + 0] = s.rect.left + in;
        rects[i * 4 + 1] = s.rect.top + in;
        rects[i * 4 + 2] = rw - 2 * in;
        rects[i * 4 + 3] = rh - 2 * in;
        params[i * 4 + 0] = s.radius;
        params[i * 4 + 1] = o;
        params[i * 4 + 2] = s.press;
        params[i * 4 + 3] = s.tintBoost;
        extra[i * 4 + 0] = (float)(std::clamp(s.group, 0, 63) + (s.noClamp ? 64 : 0));
        extra[i * 4 + 1] = s.regular ? std::max(s.frostScale, 0.01f) : 0.0f;
        extra[i * 4 + 2] = s.blurPx;
        extra[i * 4 + 3] = s.darken;
        melt[i * 4 + 0] = std::max(s.melt, 0.0f);
        melt[i * 4 + 1] = std::max(s.melter, 0.0f);
        mostMelt = std::max({mostMelt, n > 1 ? s.melt : 0.0f, s.melter});
        all.left = std::min(all.left, rects[i * 4]);
        all.top = std::min(all.top, rects[i * 4 + 1]);
        all.right = std::max(all.right, rects[i * 4] + rects[i * 4 + 2]);
        all.bottom = std::max(all.bottom, rects[i * 4 + 1] + rects[i * 4 + 3]);
    }
    // The area is cut into cells, and each cell knows which shapes (with their shadow and melting)
    // can reach it: empty cells are not drawn, and a pixel only looks at the shapes near it.
    float reach = std::max(gp.shadowRadius * g.scale, 1.0f) * 1.22f + 3.0f + gp.smooth * g.scale * mostMelt;
    float ax0 = std::max(std::floor(all.left - reach), 0.0f), ay0 = std::max(std::floor(all.top - reach), 0.0f);
    float ax1 = std::min(std::ceil(all.right + reach), (float)w), ay1 = std::min(std::ceil(all.bottom + reach), (float)h);
    float* cells = melt + kMaxShapes * 4;
    uint32_t* masks = (uint32_t*)(cells + kMaxCells * 4);
    int count = 0;
    for (float size = std::ceil(S(40));; size *= 2) {
        count = 0;
        bool full = false;
        for (float y = ay0; y < ay1 && !full; y += size) {
            float y1 = std::min(y + size, ay1);
            uint32_t last = 0;
            for (float x = ax0; x < ax1; x += size) {
                float x1 = std::min(x + size, ax1);
                uint32_t mask = 0;
                for (int i = 0; i < n; ++i) {
                    const float* r = rects + i * 4;
                    float dx = std::max({r[0] - x1, x - (r[0] + r[2]), 0.0f}), dy = std::max({r[1] - y1, y - (r[1] + r[3]), 0.0f});
                    if (dx * dx + dy * dy <= reach * reach) mask |= 1u << i;
                }
                if (mask && mask == last) { cells[(count - 1) * 4 + 2] = x1; continue; }   // same shapes: one wider cell
                last = mask;
                if (!mask) continue;
                if (count == kMaxCells) { full = true; break; }
                float* c = cells + count * 4;
                c[0] = x; c[1] = y; c[2] = x1; c[3] = y1;
                masks[count++] = mask;
            }
        }
        if (!full) break;
    }
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(rast_.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(blend_.Get(), nullptr, 0xffffffff);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11Buffer* cbs[] = {cb_.Get()};
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[] = {capture.srv()};
    ctx->PSSetShaderResources(0, 1, srvs);
    ID3D11SamplerState* ss[] = {samp_.Get()};
    ctx->PSSetSamplers(0, 1, ss);
    if (count) ctx->DrawInstanced(4, (UINT)count, 0, 0);
    ID3D11ShaderResourceView* none[] = {nullptr};
    ctx->PSSetShaderResources(0, 1, none);
    ID3D11RenderTargetView* noRt[] = {nullptr};
    ctx->OMSetRenderTargets(1, noRt, nullptr);
}

} // namespace q
