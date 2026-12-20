// QuasarOS - Layer windows (transparent DirectComposition surfaces) and the frame loop.
#pragma once
#include "glass.h"

namespace q {

// Critically damped-ish spring used for all motion.
struct Spring {
    float x = 0, v = 0, target = 0;
    float stiffness = 420.0f, damping = 38.0f;
    void snap(float t) { x = target = t; v = 0; }
    void step(float dt) {
        // semi-implicit Euler in small sub-steps for stability
        int n = std::max(1, (int)std::ceil(dt / 0.004f));
        float h = dt / n;
        for (int i = 0; i < n; ++i) {
            float a = -stiffness * (x - target) - damping * v;
            v += a * h;
            x += v * h;
        }
        if (settled()) { x = target; v = 0; }
    }
    bool settled() const { return std::fabs(x - target) < 0.0015f && std::fabs(v) < 0.01f; }
};

struct RegionRect { D2D1_RECT_F r; float radius; };

class Layer {
public:
    virtual ~Layer();
    bool create(const wchar_t* name, bool activatable, bool topmost = true, bool excludeFromCapture = true);
    bool excludedFromCapture() const { return excluded_; }
    // Shows or hides the layer in screenshots and recordings (layers created with
    // excludeFromCapture = false always stay visible).
    void setExcludedFromCapture(bool on);
    const std::vector<RegionRect>& hitRegion() const { return region_; }
    // false for layers that were always meant to be captured (settings window, title bars): the
    // glass sees them as content, like any app window.
    bool canExcludeFromCapture() const { return canExclude_; }
    void setBounds(int x, int y, int w, int h);
    void show(bool on, bool activate = false);
    bool visible() const { return visible_; }
    void invalidate() { dirty_ = true; }
    bool isDirty() const { return dirty_; }
    void render(bool captureChanged);
    // Renders the current frame into an offscreen target (screenshots, self-tests).
    void renderInto(ID3D11RenderTargetView* rtv, ID2D1Bitmap1* bmp);
    // Restricts mouse hit-testing to these rects (layer-local). Empty = whole window.
    void setHitRegion(const std::vector<RegionRect>& rr);
    // Turns the layer into a normal app window (Alt+Tab, activation) instead of a tool window.
    void makeAppWindow();

    // Overridables
    virtual void update(float dt) {}                       // advance animations
    virtual bool animating() const { return false; }       // keep rendering each frame
    virtual void glassShapes(std::vector<GlassShape>& out) {}
    virtual void draw(ID2D1DeviceContext* dc) {}
    virtual void onMouseMove(float x, float y) {}
    virtual void onMouseDown(float x, float y, int button) {}
    virtual void onMouseUp(float x, float y, int button) {}
    virtual void onDoubleClick(float x, float y) {}
    virtual void onMouseLeave() {}
    virtual void onCaptureLost() {}   // another window took the mouse capture
    // Springy open/close like macOS: the whole layer (glass and content) is drawn scaled around
    // appearPivot() by appearScale().
    virtual float appearScale() const { return 1.0f; }
    virtual D2D1_POINT_2F appearPivot() const { return D2D1::Point2F((float)w / 2, 0); }
    virtual void onWheel(float delta) {}
    virtual bool onKey(UINT vk, bool down) { return false; }
    virtual void onChar(wchar_t c) {}
    virtual void onActivate(bool active) {}
    virtual void onCloseRequest() {}                        // WM_CLOSE (layers are never destroyed by it)
    virtual LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) { return 0; }
    virtual bool usesGlass() const { return true; }
    virtual HCURSOR cursor() const { return LoadCursorW(nullptr, IDC_ARROW); }
    virtual bool darkContent() const { return false; }
    // Screen area the glass may take its picture from (false: anywhere).
    virtual bool sampleClamp(RECT& screen) const { return false; }

    HWND hwnd = nullptr;
    int x = 0, y = 0, w = 0, h = 0;

    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

protected:
    bool createSurface();
    void releaseViews();
    bool createViews();

    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID2D1Bitmap1> d2dTarget_;
    bool visible_ = false;
    bool excluded_ = true;
    bool canExclude_ = true;
    bool dirty_ = true;
    bool inMouseUp_ = false;
    bool tracking_ = false;
    std::vector<RegionRect> region_;
};

// Frame loop: renders dirty/animating layers, paced to the compositor.
class Shell {
public:
    void add(Layer* l) { layers.push_back(l); }
    void remove(Layer* l) { layers.erase(std::remove(layers.begin(), layers.end(), l), layers.end()); }
    void captureChanged() { capChanged_ = true; }
    bool frame();               // returns true if more frames are needed right away
    std::vector<Layer*> layers;
    double lastFrame = 0;
    float dt = 1.0f / 60.0f;
private:
    bool capChanged_ = true;
    bool mipsStale_ = true;
};
extern Shell shell;

} // namespace q
