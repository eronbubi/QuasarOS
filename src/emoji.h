// QuasarOS - emoji picker (emoji.cpp): Ctrl+Win+Space or Edit menu, types the emoji into the app
// that was in front.
#pragma once
#include "common.h"

namespace q::emoji {

void Toggle();
bool IsOpen();
void TestCmd(const std::wstring& cmd);
void SendPending();   // shell timer: types the chosen emoji into the app in front

} // namespace q::emoji
