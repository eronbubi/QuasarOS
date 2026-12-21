// QuasarOS - Live Text: OCR of pictures with Windows.Media.Ocr. See livetext.h.
#include "livetext.h"
#include "textfield.h"
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>
#include <thread>
#pragma comment(lib, "windowsapp.lib")

namespace q::livetext {

using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Ocr;

// Runs on a worker thread (multi-threaded apartment). premul: the pixels are premultiplied.
static int RunOcr(std::vector<uint8_t>& px, UINT w, UINT h, bool premul, std::wstring& out, int& lines) {
    OcrEngine engine{nullptr};
    try {
        engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) engine = OcrEngine::TryCreateFromLanguage(winrt::Windows::Globalization::Language(L"en-US"));
    } catch (...) {}
    if (!engine) return kNoEngine;
    if (!w || !h || px.size() < (size_t)w * h * 4) return kFailed;
    // transparent parts become white (black text on a transparent PNG stays readable)
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        uint8_t a = px[i + 3];
        if (a == 255) continue;
        for (int k = 0; k < 3; ++k) {
            int c = premul ? px[i + k] : px[i + k] * a / 255;
            px[i + k] = (uint8_t)std::min(255, c + 255 - a);
        }
        px[i + 3] = 255;
    }
    // small UI text reads better twice as large; very large pictures are made to fit
    UINT maxd = OcrEngine::MaxImageDimension();
    int up = (std::max(w, h) * 2 <= maxd && (uint64_t)w * h <= 2'500'000) ? 2 : 1;
    float down = std::max(w, h) > maxd ? (float)maxd / std::max(w, h) : 1.0f;
    UINT ow = up > 1 ? w * 2 : std::max(1u, (UINT)(w * down)), oh = up > 1 ? h * 2 : std::max(1u, (UINT)(h * down));
    std::vector<uint8_t> scaled;
    std::vector<uint8_t>* src = &px;
    if (ow != w || oh != h) {
        scaled.resize((size_t)ow * oh * 4);
        for (UINT y = 0; y < oh; ++y) {
            UINT sy = std::min(h - 1, (UINT)((uint64_t)y * h / oh));
            for (UINT x = 0; x < ow; ++x) {
                UINT sx = std::min(w - 1, (UINT)((uint64_t)x * w / ow));
                memcpy(&scaled[((size_t)y * ow + x) * 4], &px[((size_t)sy * w + sx) * 4], 4);
            }
        }
        src = &scaled;
    }
    try {
        SoftwareBitmap bmp(BitmapPixelFormat::Bgra8, (int)ow, (int)oh, BitmapAlphaMode::Premultiplied);
        winrt::Windows::Storage::Streams::Buffer buf((uint32_t)src->size());
        memcpy(buf.data(), src->data(), src->size());
        buf.Length((uint32_t)src->size());
        bmp.CopyFromBuffer(buf);
        OcrResult res = engine.RecognizeAsync(bmp).get();
        lines = 0;
        for (auto const& line : res.Lines()) {
            out += line.Text().c_str();
            out += L"\r\n";
            ++lines;
        }
        while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r')) out.pop_back();
        return kOk;
    } catch (...) {
        return kFailed;
    }
}

void Recognize(std::vector<uint8_t> bgra, UINT w, UINT h, Done done) {
    std::thread([px = std::move(bgra), w, h, done]() mutable {
        std::wstring text;
        int lines = 0, st = kFailed;
        try {   // nothing may escape a thread (std::terminate), not even bad_alloc
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
            st = RunOcr(px, w, h, false, text, lines);
        } catch (...) { st = kFailed; text.clear(); }
        Log(L"livetext: status %d, %d lines", st, lines);
        PostToMain([text, lines, st, done] { if (done) done(text, lines, st); });
    }).detach();
}

// WIC on the worker thread: the picture as premultiplied 32bpp BGRA, camera pictures turned
// upright (EXIF orientation, as Markup does), at most 40 megapixels.
static bool Decode(const std::wstring& path, std::vector<uint8_t>& px, UINT& w, UINT& h) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return false;
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h || (uint64_t)w * h > 40'000'000) return false;
    ComPtr<IWICBitmapSource> src = frame;
    USHORT orient = 1;
    ComPtr<IWICMetadataQueryReader> md;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&md))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(md->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) orient = v.uiVal;
        PropVariantClear(&v);
    }
    WICBitmapTransformOptions opt = orient == 3 ? WICBitmapTransformRotate180 : orient == 6 ? WICBitmapTransformRotate90 : orient == 8 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0;
    ComPtr<IWICBitmapFlipRotator> rot;
    if (opt != WICBitmapTransformRotate0 && SUCCEEDED(wic->CreateBitmapFlipRotator(&rot)) && SUCCEEDED(rot->Initialize(src.Get(), opt))) {
        src = rot;
        if (opt != WICBitmapTransformRotate180) std::swap(w, h);
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    px.resize((size_t)w * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()));
}

void RecognizeFile(const std::wstring& path, Done done) {
    std::thread([path, done] {
        std::wstring text;
        int lines = 0, st = kFailed;
        try {   // nothing may escape a thread (std::terminate), not even bad_alloc
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
            std::vector<uint8_t> px;
            UINT w = 0, h = 0;
            st = Decode(path, px, w, h) ? RunOcr(px, w, h, true, text, lines) : kFailed;
        } catch (...) { st = kFailed; text.clear(); }
        Log(L"livetext: status %d, %d lines", st, lines);
        PostToMain([text, lines, st, done] { if (done) done(text, lines, st); });
    }).detach();
}

std::wstring CopyResult(const std::wstring& text, int lines, int status) {
    if (status == kNoEngine) return T(L"Texterkennung ist auf diesem PC nicht verfügbar.", L"Text recognition is not available on this PC.");
    if (status != kOk) return T(L"Das Bild ließ sich nicht lesen.", L"The picture could not be read.");
    if (text.empty()) return T(L"Kein Text gefunden.", L"No text found.");
    if (!g.headless) CopyToClipboard(text);   // tests never touch the user's clipboard
    return lines == 1 ? std::wstring(T(L"Text kopiert (1 Zeile).", L"Text copied (1 line).")) : TF(L"Text kopiert (%s Zeilen).", L"Text copied (%s lines).", std::to_wstring(lines));
}

void TestCmd(const std::wstring& cmd) {
    std::wstring p = cmd;
    while (!p.empty() && p[0] == L' ') p.erase(0, 1);
    RecognizeFile(p, [](const std::wstring& text, int lines, int st) {
        std::wstring one = text;
        std::replace(one.begin(), one.end(), L'\r', L' ');
        std::replace(one.begin(), one.end(), L'\n', L'|');
        Log(L"livetext: result status=%d lines=%d text=%s", st, lines, one.substr(0, 400).c_str());
    });
}

} // namespace q::livetext
