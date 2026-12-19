// QuasarOS - screenshots that include QuasarOS layers.
#include "snapshot.h"
#include "capture.h"

namespace q {

bool RenderLayerPixels(Layer* l, std::vector<uint8_t>& px) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = l->w; td.Height = l->h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(gfx.dev->CreateTexture2D(&td, nullptr, &tex))) return false;
    ComPtr<ID3D11RenderTargetView> rtv;
    gfx.dev->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
    ComPtr<IDXGISurface> surf;
    tex.As(&surf);
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(gfx.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmp))) return false;
    l->renderInto(rtv.Get(), bmp.Get());
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(gfx.dev->CreateTexture2D(&td, nullptr, &st))) return false;
    GpuLock lock;
    gfx.ctx->CopyResource(st.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(gfx.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    px.resize((size_t)l->w * l->h * 4);
    for (int y = 0; y < l->h; ++y) memcpy(px.data() + (size_t)y * l->w * 4, (uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)l->w * 4);
    gfx.ctx->Unmap(st.Get(), 0);
    return true;
}

bool TakeSnapshot(const std::wstring& pngPath, const RECT* area) {
    std::vector<uint8_t> img;
    int W = 0, H = 0;
    if (!capture.readback(img, W, H)) { Log(L"snapshot: no capture"); return false; }
    RECT desk = capture.desktopRect();
    // Composite our layers bottom-to-top in real z-order.
    std::vector<HWND> order;
    EnumWindows([](HWND h, LPARAM p) -> BOOL { ((std::vector<HWND>*)p)->push_back(h); return TRUE; }, (LPARAM)&order);
    std::vector<Layer*> sorted;
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        for (Layer* l : shell.layers)
            if (l->hwnd == *it && l->visible() && IsWindowVisible(l->hwnd) && l->excludedFromCapture()) sorted.push_back(l);
    for (Layer* l : sorted) {
        std::vector<uint8_t> px;
        if (!RenderLayerPixels(l, px)) continue;
        int ox = l->x - desk.left, oy = l->y - desk.top;
        for (int y = 0; y < l->h; ++y) {
            int dy = oy + y;
            if (dy < 0 || dy >= H) continue;
            for (int x = 0; x < l->w; ++x) {
                int dx = ox + x;
                if (dx < 0 || dx >= W) continue;
                const uint8_t* s = px.data() + ((size_t)y * l->w + x) * 4;
                uint8_t* d = img.data() + ((size_t)dy * W + dx) * 4;
                float a = s[3] / 255.0f;
                for (int c = 0; c < 3; ++c) d[c] = (uint8_t)std::clamp(s[c] + d[c] * (1.0f - a), 0.0f, 255.0f);
                d[3] = 255;
            }
        }
    }
    for (size_t i = 3; i < img.size(); i += 4) img[i] = 255;
    if (area) {
        int x0 = std::clamp((int)(area->left - desk.left), 0, W), x1 = std::clamp((int)(area->right - desk.left), 0, W);
        int y0 = std::clamp((int)(area->top - desk.top), 0, H), y1 = std::clamp((int)(area->bottom - desk.top), 0, H);
        if (x1 - x0 < 2 || y1 - y0 < 2) return false;
        return SavePng(pngPath, img.data() + ((size_t)y0 * W + x0) * 4, x1 - x0, y1 - y0, W * 4);
    }
    return SavePng(pngPath, img.data(), W, H, W * 4);
}

std::wstring DefaultScreenshotPath() {
    PWSTR desk = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk))) { dir = desk; CoTaskMemFree(desk); }
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t name[160];
    // macOS naming: "Bildschirmfoto 2026-12-19 um 14.32.05.png"
    swprintf_s(name, L"\\%s %04d-%02d-%02d %s %02d.%02d.%02d.png", T(L"Bildschirmfoto", L"Screenshot"), st.wYear, st.wMonth,
               st.wDay, T(L"um", L"at"), st.wHour, st.wMinute, st.wSecond);
    return dir + name;
}

} // namespace q
