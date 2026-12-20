// QuasarOS - GPU device, Direct2D/DirectWrite helpers, icon cache.
#pragma once
#include "common.h"

namespace q {

struct Gfx {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID2D1Factory1> d2d;
    ComPtr<ID2D1Device> d2dDev;
    ComPtr<ID2D1DeviceContext> dc;       // one shared D2D context (UI thread only)
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDCompositionDevice> dcomp;
    CRITICAL_SECTION gpuLock;            // serialises immediate-context use across threads

    bool init();
    void lock() { EnterCriticalSection(&gpuLock); }
    void unlock() { LeaveCriticalSection(&gpuLock); }
};
extern Gfx gfx;

struct GpuLock {
    GpuLock() { gfx.lock(); }
    ~GpuLock() { gfx.unlock(); }
};

// ---- Text ---------------------------------------------------------------
enum class Weight { Regular, Medium, Semibold, Bold };
IDWriteTextFormat* Font(float sizePx, Weight w = Weight::Regular, bool center = false);
std::wstring UiFontFamily();
D2D1_SIZE_F MeasureText(const std::wstring& s, IDWriteTextFormat* f, float maxW = 10000.0f);
void DrawText(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
              const D2D1_COLOR_F& c, bool clip = false);
// Same, but aligned to the right edge of r (mirrored layouts for Arabic).
void DrawTextRight(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
                   const D2D1_COLOR_F& c, bool clip = false);
// Arabic UI: the first strong character of s is right-to-left (false in all other languages).
bool StartsRtl(const std::wstring& s);
// Mirrored layouts (Arabic): draw with MirrorTransform(layer width) as world transform and call
// SetTextMirror(true, width) meanwhile; DrawText and DrawBitmapUnmirrored then put text and
// pictures at the mirrored place without mirroring them.
D2D1_MATRIX_3X2_F MirrorTransform(float width);
void SetTextMirror(bool on, float width);
bool TextMirrored();
void DrawBitmapUnmirrored(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& r, float opacity = 1.0f);

// ---- Brushes ------------------------------------------------------------
ID2D1SolidColorBrush* Brush(ID2D1DeviceContext* dc, const D2D1_COLOR_F& c);
// Rounded rectangle with Apple's continuous corners ("squircle"): the bend starts about 1.53 x radius
// before the corner and runs smoothly into the straight edges. The radius shrinks to fit small shapes.
Microsoft::WRL::ComPtr<ID2D1PathGeometry> SquircleGeometry(const D2D1_RECT_F& r, float radius);

// ---- Shapes -------------------------------------------------------------
// Continuous-curvature ("squircle") rounded rectangle path.
ComPtr<ID2D1PathGeometry> Squircle(const D2D1_RECT_F& r, float radius);
void FillSquircle(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c);
void StrokeSquircle(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float w);

// ---- Icons --------------------------------------------------------------
// Returns a D2D bitmap for a file/shortcut/folder icon (cached by path+size).
ID2D1Bitmap* IconFor(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx);
// A picture of the file's content (photos, videos, PDFs); nullptr while loading or if there is none.
ID2D1Bitmap* ThumbFor(ID2D1DeviceContext* dc, const std::wstring& path, int sizePx);
// Draws an app icon in macOS 27 style: icons that are not full squircles are placed on a plate.
void DrawAppIcon(ID2D1DeviceContext* dc, const std::wstring& path, const D2D1_RECT_F& r, float opacity = 1.0f);
void ClearIconCache();

// Loads a 32bpp HBITMAP (with alpha) into a D2D bitmap.
ComPtr<ID2D1Bitmap> BitmapFromHBITMAP(ID2D1DeviceContext* dc, HBITMAP hb);
// Saves a BGRA8 texture to PNG (used by screenshots and self-tests).
bool SavePng(const std::wstring& path, const uint8_t* bgra, int w, int h, int pitch);

} // namespace q
