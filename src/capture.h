// QuasarOS - Desktop Duplication capture of the primary monitor.
// The captured image never contains QuasarOS windows (they are excluded from capture),
// so it is exactly the content "behind the glass".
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
    // Full-resolution readback (UI thread). Returns BGRA rows.
    bool readback(std::vector<uint8_t>& out, int& w, int& h);
    // Colour (0xRRGGBB) of one screen pixel from the latest frame (UI thread).
    bool pixel(POINT screenPt, uint32_t& rgb);
    uint64_t frameCount() const { return frames_; }

private:
    void threadMain();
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
    int w_ = 0, h_ = 0, mips_ = 1;
    DXGI_FORMAT fmt_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    RECT desk_{};
    bool ready_ = false;
    int idleSpins_ = 0;
    std::mutex rectMx_;
    std::vector<RECT> pending_;
    bool pendingAll_ = true;
    std::vector<uint8_t> meta_;
};
extern Capture capture;

} // namespace q
