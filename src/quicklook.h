// QuasarOS - Quick Look (quicklook.cpp).
#pragma once
#include "common.h"

namespace q::quicklook {

void Show(const std::vector<std::wstring>& paths, int index);   // again on the same file: closes
void ShowExplorerSelection();                                    // the Explorer window in front
bool IsOpen();
void Close();
HWND Window();
void TestCmd(const std::wstring& cmd);

} // namespace q::quicklook
