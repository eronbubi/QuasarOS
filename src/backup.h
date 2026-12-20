// QuasarOS - settings backup and transfer (backup.cpp).
#pragma once
#include "common.h"

namespace q::backup {

std::vector<std::wstring> Files();            // file names in the data folder that move with the user
std::string Pack();                           // all of them in one blob
bool Unpack(const std::string& blob, std::wstring& err);   // writes them back (restart afterwards)
void ExportDialog(HWND owner);
void ImportDialog(HWND owner);

} // namespace q::backup
