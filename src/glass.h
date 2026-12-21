// QuasarOS - Liquid Glass renderer.
// Draws glass shapes into a layer's back buffer by sampling the captured desktop behind it.
#pragma once
#include "gfx.h"

namespace q {

// Global look parameters (tuned in the Glass-Lab, stored in glass.ini).
struct GlassParams {
    float refraction = 1.0f;     // strength of edge bending (0..3)
    float bezel = 18.0f;         // width of the bent rim in design px
    float blur = 0.0f;           // "clear" glass (dock, buttons): no frosting
    float frost = 6.0f;          // "regular" glass (menus, popovers): light frosting for legibility
    float dispersion = 0.22f;    // colour fringing at the rim (0..1)
    float specular = 0.8f;       // rim highlight strength (0..1.5)
    float tint = 0.10f;          // tint mix (macOS 27 opacity slider: clear .. tinted)
    float saturation = 1.35f;    // vibrancy boost of what is behind
    float shadow = 0.22f;        // drop shadow opacity
    float shadowRadius = 22.0f;  // drop shadow softness in design px
    float lightAngle = -125.0f;  // highlight direction in degrees (screen space, y down)
    float edgeSign = -1.0f;      // -1 bends outside content into the rim (Liquid Glass), +1 the opposite
    float smooth = 14.0f;        // morph radius for merging shapes (design px)

    void load();
    void save() const;
    bool set(const std::wstring& name, float v);   // used by --set name=value
};
extern GlassParams glassParams;

struct GlassShape {
    D2D1_RECT_F rect{};     // layer-local physical px
    float radius = 0;       // corner radius physical px
    float opacity = 1;      // 0..1 appear/disappear
    float press = 0;        // 0..1 pressed: the glass bulges at the pointer (set by Layer)
    float tintBoost = 0;    // extra tint for this shape (menus are more opaque)
    bool regular = false;   // "regular" variant (menus): uses frost instead of blur
    float blurPx = -1;      // > 0 overrides the blur (design px), e.g. heavy blur behind Apps
    float darken = 0;       // 0..1 extra darkening (Mission Control backdrop)
    int group = 0;          // shapes in the same group melt together (0..63)
    float melt = 1;         // how strongly it melts within its group (0: not at all)
    float melter = 0;       // > 0: melts with every other shape, whatever its group (a tile being dragged)
    float frostScale = 1;   // regular glass: factor on the "Menu blur" setting (big panels a little more)
    bool noClamp = false;   // ignore the layer's sample clamp (e.g. the Dock tooltip above the Dock band)
};

// Pointer over the glass: a soft light that follows it, and the bulge under a press.
struct GlassFx {
    float x = 0, y = 0;     // layer-local physical px
    float light = 0;        // 0..1
    float press = 0;        // 0..1 (can overshoot a little)
};

class GlassRenderer {
public:
    bool init();
    // Renders the glass shapes into rtv. layerOrigin is the layer's top-left in screen coords.
    // tone: 0 light glass (dark text on it), 1 dark glass (light text on it).
    void render(ID3D11RenderTargetView* rtv, int w, int h, POINT layerOrigin, const std::vector<GlassShape>& shapes,
                float tone, const RECT* sampleClamp = nullptr, const GlassFx& fx = {});
private:
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11SamplerState> samp_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11RasterizerState> rast_;
};
extern GlassRenderer glass;

} // namespace q
