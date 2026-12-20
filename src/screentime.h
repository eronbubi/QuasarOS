// QuasarOS - Screen Time: public helpers for the shell and the widgets (screentime.cpp).
#pragma once
#include "common.h"

namespace q::screentime {

struct Usage { std::wstring key, name; double secs = 0; };
void Sample();                         // every 5 seconds (shell)
void Flush();                          // save now (shutdown)
double Today(const std::wstring& key = L"");   // seconds today: one app or all
std::vector<Usage> TopToday(int max = 3);
void Open(const std::wstring& arg);

} // namespace q::screentime
