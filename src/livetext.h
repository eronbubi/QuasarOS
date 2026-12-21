// QuasarOS - Live Text (3.1): the text in a picture, recognised on the PC with the Windows OCR
// engine (Windows.Media.Ocr, the languages installed for the user). Nothing leaves the PC.
#pragma once
#include "common.h"
#include <functional>
#include <vector>

namespace q::livetext {

// status: kOk, kNoEngine (no OCR for the user's languages) or kFailed (the picture could not be
// read or recognised).
enum Status { kOk = 0, kNoEngine = 1, kFailed = 2 };
using Done = std::function<void(const std::wstring& text, int lines, int status)>;

// Pixels as straight BGRA; transparent parts count as white. Runs in the background, done()
// runs on the main thread.
void Recognize(std::vector<uint8_t> bgra, UINT w, UINT h, Done done);
// The same for a picture file (decoded in the background, camera pictures turned upright).
void RecognizeFile(const std::wstring& path, Done done);

// The usual reaction: copies the text and says how it went (status text for the window).
std::wstring CopyResult(const std::wstring& text, int lines, int status);

void TestCmd(const std::wstring& cmd);   // headless: livetext <png>

} // namespace q::livetext
