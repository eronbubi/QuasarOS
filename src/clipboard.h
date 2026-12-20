// QuasarOS - clipboard history for Spotlight (like macOS 26): the last 50 copied texts and pictures,
// kept only in memory (never written to disk, never sent anywhere). Copies that apps mark as
// private (password managers: "ExcludeClipboardContentFromMonitorProcessing",
// "CanIncludeInClipboardHistory" = 0, "Clipboard Viewer Ignore") are skipped. Setting clipHistory.
#pragma once
#include "common.h"

namespace q::clip {

struct Entry {
    int id = 0;
    bool image = false;
    std::wstring text;                 // text, or empty for a picture
    std::vector<BYTE> dib;             // the picture (CF_DIB) to put back
    int w = 0, h = 0;                  // picture size
    std::vector<uint32_t> thumb;       // small preview, premultiplied BGRA
    int tw = 0, th = 0;
    SYSTEMTIME at{};                   // when it was copied (local time)
};

void Start(HWND listener);             // listens for WM_CLIPBOARDUPDATE on this window
void Stop();
void OnUpdate();                       // WM_CLIPBOARDUPDATE
std::vector<Entry> Items();            // newest first
bool Restore(int id);                  // puts an entry back on the clipboard
void Clear();
void TestAdd(const std::wstring& text, bool picture);   // tests

} // namespace q::clip
