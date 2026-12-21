// QuasarOS - Shortcuts (shortcuts.cpp): small automations without code.
#pragma once
#include "common.h"

namespace q::shortcuts {

void Open(const std::wstring& arg);   // arg: a shortcut id or empty
bool IsOpen();
void Close();
HWND Window();
void TestCmd(const std::wstring& cmd);
void Tick();                          // every second: daily times, the start trigger, running shortcuts

struct Hit { std::wstring id, name; };
struct Tile { std::wstring id, name; uint32_t color = 0; };
std::vector<Tile> Tiles(int max);     // the Shortcuts widget: the first shortcuts with actions
std::vector<Hit> Search(const std::wstring& query, int max = 4);   // Spotlight
void Run(const std::wstring& id);

} // namespace q::shortcuts
