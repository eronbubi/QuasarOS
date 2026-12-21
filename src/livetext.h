// QuasarOS - Live Text (3.1): the text in a picture, recognised on the PC with the Windows OCR
// engine (Windows.Media.Ocr, the languages installed for the user). Nothing leaves the PC.
#pragma once
#include "common.h"
#include <functional>
#include <vector>

namespace q::livetext {

// ok = false: no OCR engine for the user's languages (or the picture could not be read).
using Done = std::function<void(const std::wstring& text, int lines, bool ok)>;

// Pixels as BGRA (straight or premultiplied, opaque pictures); runs in the background,
// done() runs on the main thread.
void Recognize(std::vector<uint8_t> bgra, UINT w, UINT h, Done done);
// The same for a picture file (decoded in the background).
void RecognizeFile(const std::wstring& path, Done done);

// The usual reaction: copies the text and says how it went (status text for the window).
std::wstring CopyResult(const std::wstring& text, int lines, bool ok);

void TestCmd(const std::wstring& cmd);   // headless: livetext <png>

} // namespace q::livetext
