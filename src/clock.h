// QuasarOS - Clock (3.1): world clock, alarms, stopwatch and timer, like the Clock app on the Mac.
#pragma once
#include "common.h"

namespace q::clock {

void Open(const std::wstring& arg);   // arg: "world", "alarm", "stopwatch", "timer" or empty
bool IsOpen();
void Close();
HWND Window();
void TestCmd(const std::wstring& cmd);
void Tick();                          // every second: alarms and the timer ring even when closed

} // namespace q::clock
