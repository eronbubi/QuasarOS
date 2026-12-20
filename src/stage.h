// QuasarOS - Stage Manager (stage.cpp).
#pragma once
#include "common.h"

namespace q::stage {

void Apply();                 // setting stageManager changed (and at start)
void OnForeground(HWND h);    // another window came to the front
void OnDestroyed(HWND h);
void Tick();                  // every 200 ms while on (strip hiding and peeking)
bool Active();
void Shutdown();              // QuasarOS stops: the waiting windows come back
void TestCmd(const std::wstring& cmd);

} // namespace q::stage
