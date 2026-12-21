// QuasarOS - Desktop Duplication capture of the primary monitor.
// The glass needs the content "behind" QuasarOS. Two ways to get it:
//  - excluded: QuasarOS windows are excluded from capture (WDA_EXCLUDEFROMCAPTURE). Simple, but
//    then screenshots, OBS and screen sharing do not show QuasarOS either.
//  - masked (default): QuasarOS windows are captured like any window. Each frame the shell tells
//    the capture where its own windows are; there the picture keeps what was behind them before
//    they appeared ("freeze"), or the desktop wallpaper for the menu bar and the Dock ("fixed").
//    The glass never sees itself, and recordings see QuasarOS.
//    Since 2.1 the desktop and the windows behind the glass are captured one by one (wincap.h)
//    and painted there live; freeze and wallpaper are only the fallback until their pictures
//    arrive, or where window capture is not available.
#pragma once
#include "gfx.h"
#include <atomic>
#include <thread>
#include <mutex>

namespace q {

class Capture {
public:
    bool start(HWND notify);
    // Offscreen tests: a fixed picture stands in for the screen (no Desktop Duplication).
    bool loadStatic(const std::wstring& png);
    void stop();
    // UI thread: screen rects that changed since the last call. Returns false if nothing changed.
    bool takeDirty(std::vector<RECT>& rects, bool& all);
    // UI thread, under GpuLock: rebuilds the blur mip chain (only when glass is about to be drawn).
    void generateMips();
    void prepare() {}
    ID3D11ShaderResourceView* srv() const { return srv_.Get(); }
    bool ready() const { return ready_; }
    int width() const { return w_; }
    int height() const { return h_; }
    int mipLevels() const { return mips_; }
    RECT desktopRect() const { return desk_; }
    // Average luminance (0..1) of a screen rect, from a small mip level. -1 if unknown.
    float luma(const RECT& screenRect) const;
    // The map behind luma() is older than the picture; refreshLuma (under GpuLock) updates it, at
    // most ten times a second (false: too early).
    bool lumaBehind() const { return lumaBehind_; }
    bool refreshLuma();
    // Full-resolution readback (UI thread). Returns BGRA rows.
    bool readback(std::vector<uint8_t>& out, int& w, int& h);
    // Colour (0xRRGGBB) of one screen pixel from the latest frame (UI thread).
    bool pixel(POINT screenPt, uint32_t& rgb);
    uint64_t frameCount() const { return frames_; }
    // Tests: the next frame of the screen counts as the first one.
    void forgetFrame() { ready_ = false; }

    // ---- masked mode (see above) ----
    void setMasked(bool on);
    bool masked() const { return masked_; }
    // UI thread, every frame: screen rects of QuasarOS content. fixed: the wallpaper is there;
    // freeze: keeps the picture from before; glass: like freeze, but glass is drawn there, so the
    // live picture of what is behind is painted in (fixed too); windows: changes fully inside
    // these are QuasarOS itself drawing and do not count as "changed behind the glass".
    void setMasks(std::vector<RECT> fixed, std::vector<RECT> freeze, std::vector<RECT> glass, std::vector<RECT> windows);
    // Live pictures of the windows behind the glass (wincap.h) are running.
    bool live() const { return underlay_; }
    // Settings: live glass on or off (restarts the capture thread).
    void setLive(bool on);
    // UI thread: the wallpaper as the desktop shows it (fill), for the fixed rects. Reloads only
    // when the file or the screen size changed.
    void loadWallpaper();

private:
    void threadMain();
    void copyMasked(ID3D11Texture2D* src);
    bool paintLive(const RECT& r);              // GpuLock held
    void trackLive();
    void pollLive();
    bool createDupl();
    bool ensureTexture(UINT w, UINT h, DXGI_FORMAT f);

    HWND notify_ = nullptr;
    std::thread th_;
    std::atomic<bool> run_{false};
    std::atomic<bool> dirty_{false};
    std::atomic<bool> posted_{false};
    std::atomic<uint64_t> frames_{0};
    ComPtr<IDXGIOutputDuplication> dupl_;
    ComPtr<IDXGIOutput1> output_;
    ComPtr<ID3D11Texture2D> tex_;
    ComPtr<ID3D11ShaderResourceView> srv_;
    ComPtr<ID3D11Texture2D> lumaStage_;
    ComPtr<ID3D11Texture2D> pixStage_;
    std::vector<float> lumaMap_;
    int lumaW_ = 0, lumaH_ = 0, lumaMip_ = 4;
    double lastLuma_ = 0;
    bool lumaBehind_ = false;
    int w_ = 0, h_ = 0, mips_ = 1;
    DXGI_FORMAT fmt_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    RECT desk_{};
    bool ready_ = false;
    int idleSpins_ = 0;
    std::mutex rectMx_;
    std::vector<RECT> pending_;
    bool pendingAll_ = true;
    std::vector<uint8_t> meta_;
    // masked mode
    std::atomic<bool> masked_{false};
    std::mutex maskMx_;
    std::vector<RECT> fixed_, freeze_, glass_, windows_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    bool underlay_ = false;
    std::atomic<bool> wallNew_{false};      // a new wallpaper: the capture thread puts it in
    bool wantLive_ = true;
    double lastTrack_ = 0;
    ComPtr<ID3D11Texture2D> keep_, wall_;
    std::wstring wallKey_;
};
extern Capture capture;

} // namespace q
