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
// "10", "10 min", "90 s", "1,5 h", "1:30" (minutes:seconds), "1:00:00"; a bare number is minutes.
// False for anything else, for zero and for more than 24 hours.
bool ParseDuration(const std::wstring& text, double& seconds);
std::wstring DurationText(double seconds);   // 10:00, 1:30:00
void StartTimer(double seconds);             // replaces a running timer
// One timer and one stopwatch, shared by the app, the Dynamic Island, Spotlight and the widgets.
bool TimerActive();                          // running or paused
bool TimerRunning();
double TimerLeft();                          // seconds left
void PauseTimer(bool pause);
void CancelTimer();
bool StopwatchRunning();
double StopwatchElapsed();
void StopwatchToggle();                      // start or stop
void StopwatchReset();                       // also clears the laps
void StopwatchLap();
// The next alarm that rings (the Alarms widget): false when none is on. inSeconds: from now.
bool NextAlarm(int& h, int& m, std::wstring& label, double& inSeconds);
int AlarmsOn();                              // how many alarms are switched on
// "7:30", "07.30", "7" -> a one-time alarm; false if the time does not parse
bool AddAlarm(const std::wstring& time, const std::wstring& label, int& h, int& m);

} // namespace q::clock
