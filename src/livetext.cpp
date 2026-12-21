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

// Runs on a worker thread (multi-threaded apartment).
static bool RunOcr(std::vector<uint8_t>& px, UINT w, UINT h, std::wstring& out, int& lines) {
    OcrEngine engine{nullptr};
    try {
        engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) engine = OcrEngine::TryCreateFromLanguage(winrt::Windows::Globalization::Language(L"en-US"));
    } catch (...) {}
    if (!engine || !w || !h || px.size() < (size_t)w * h * 4) return false;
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
    // opaque: OCR does not need the alpha channel and must not see transparent areas as black text
    for (size_t i = 3; i < src->size(); i += 4) (*src)[i] = 255;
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
        return true;
    } catch (...) {
        return false;
    }
}

void Recognize(std::vector<uint8_t> bgra, UINT w, UINT h, Done done) {
    std::thread([px = std::move(bgra), w, h, done]() mutable {
        try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
        std::wstring text;
        int lines = 0;
        bool ok = RunOcr(px, w, h, text, lines);
        Log(L"livetext: %s, %d lines", ok ? L"done" : L"not available", lines);
        PostToMain([text, lines, ok, done] { if (done) done(text, lines, ok); });
    }).detach();
}

// WIC on the worker thread: the picture as 32bpp BGRA.
static bool Decode(const std::wstring& path, std::vector<uint8_t>& px, UINT& w, UINT& h) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return false;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv))) return false;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    if (FAILED(conv->GetSize(&w, &h)) || !w || !h || (uint64_t)w * h > 80'000'000) return false;
    px.resize((size_t)w * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()));
}

void RecognizeFile(const std::wstring& path, Done done) {
    std::thread([path, done] {
        try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        std::wstring text;
        int lines = 0;
        bool ok = Decode(path, px, w, h) && RunOcr(px, w, h, text, lines);
        Log(L"livetext: %s, %d lines", ok ? L"done" : L"failed", lines);
        PostToMain([text, lines, ok, done] { if (done) done(text, lines, ok); });
    }).detach();
}

std::wstring CopyResult(const std::wstring& text, int lines, bool ok) {
    if (!ok) return T(L"Texterkennung ist auf diesem PC nicht verfügbar.", L"Text recognition is not available on this PC.");
    if (text.empty()) return T(L"Kein Text gefunden.", L"No text found.");
    if (!g.headless) CopyToClipboard(text);   // tests never touch the user's clipboard
    return lines == 1 ? std::wstring(T(L"Text kopiert (1 Zeile).", L"Text copied (1 line).")) : TF(L"Text kopiert (%s Zeilen).", L"Text copied (%s lines).", std::to_wstring(lines));
}

void TestCmd(const std::wstring& cmd) {
    std::wstring p = cmd;
    while (!p.empty() && p[0] == L' ') p.erase(0, 1);
    RecognizeFile(p, [](const std::wstring& text, int lines, bool ok) {
        std::wstring one = text;
        std::replace(one.begin(), one.end(), L'\r', L' ');
        std::replace(one.begin(), one.end(), L'\n', L'|');
        Log(L"livetext: result ok=%d lines=%d text=%s", ok ? 1 : 0, lines, one.substr(0, 400).c_str());
    });
}

} // namespace q::livetext
