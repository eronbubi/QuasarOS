// QuasarOS - Markup (markup.cpp): draw on a screenshot or a picture.
#pragma once
#include "common.h"

namespace q::markup {

// fromScreenshot: "Done" saves into the file itself (a fresh QuasarOS screenshot); any other
// picture is kept and the result is saved next to it as "<name> (markiert).png".
bool Open(const std::wstring& path, bool fromScreenshot);   // false: not a picture it can read
bool HandleCopyData(WPARAM wp, LPARAM lp);   // WM_COPYDATA "QFMK" from Dateien: open a picture
bool CanOpen(const std::wstring& path);      // a picture WIC can read
bool IsOpen();
void Close();
HWND Window();
void TestCmd(const std::wstring& cmd);       // headless.cpp: "markup <command>"

} // namespace q::markup
