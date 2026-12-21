// QuasarOS - Dynamic Island / MacBook notch at the top centre of the primary monitor.
// A black shape that morphs (spring animation) between idle, compact activities, short
// HUDs (volume, brightness, Caps Lock ...) and a large card with controls on click.
// Other modules feed it through the functions below; all of them are UI-thread only
// unless noted otherwise.
#pragma once
#include "common.h"

namespace q {

// ---- Life cycle (shell.cpp) ---------------------------------------------------------
void IslandStart();                 // creates the layers and starts the system monitors
void IslandStop();                  // stops monitors, hides everything, restores key handling
void IslandApplySettings();         // re-reads the island* keys from settings.ini
void IslandSetHidden(bool hidden);  // a full-screen app is in front
void IslandOnGlobalClick(POINT p);  // mouse down anywhere (low-level hook)
// Screen x range (physical px) the menu bar keeps free under the island. false: nothing.
bool IslandMenuGap(float& left, float& right);

// ---- Keyboard hook (called on the hook thread, must be fast) --------------------------
// Returns true when the key is swallowed (volume keys while the island shows the volume).
bool IslandKeyHook(DWORD vk, bool down, bool up);

// ---- Main window messages (main.cpp) ----------------------------------------------------
// WM_COPYDATA from Dateien: dwData 0x51464F50, UTF-16 "op=<id>;state=run|done|fail|cancel;pct=<0-100>;name=<text>".
bool IslandHandleCopyData(WPARAM wp, LPARAM lp);

// ---- Feeds from other modules --------------------------------------------------------------
void IslandBrightness(float level01);                 // Control Center brightness slider
void IslandFocusMode(bool on);                        // Focus toggled (shows a short info)
void IslandScreenshot(const std::wstring& pngPath);   // a screenshot was saved
// Leaves the island, banners and the floating thumbnail out of a screenshot (like the notch on a
// MacBook). Only the "visible" flag changes for the moment of the picture; the windows stay.
void IslandShotBegin();
void IslandShotEnd();
struct IslandShotScope { IslandShotScope() { IslandShotBegin(); } ~IslandShotScope() { IslandShotEnd(); } };
// Shows a notification in the island and as a banner at the top right.
// icon: exe/lnk path, "shell:AppsFolder\<AUMID>" or a picture file; may be empty.
void IslandNotify(const std::wstring& app, const std::wstring& title, const std::wstring& text,
                  const std::wstring& icon = L"", std::function<void()> onClick = nullptr);
// Notification Center (notifcenter.cpp): the notifications of this session, newest first.
struct NotifyEntry {
    std::wstring app, title, text, icon;
    double at = 0;                       // NowSeconds()
    std::function<void()> onClick;
};
std::vector<NotifyEntry> IslandNotifyHistory();
void IslandNotifyClear();

// ---- Quasar assistant (assistant.cpp) ------------------------------------------------------
// The assistant grows out of the island: IslandShape gives the island's black shape now (screen
// px; notch: true for the MacBook notch style). false: the island is off or not shown.
bool IslandShape(D2D1_RECT_F& screenRect, float& radius, bool& notch);
// While the assistant covers it, the island itself is not drawn.
void IslandSetCovered(bool covered);

// ---- Timer and stopwatch (AI assistant, Spotlight) --------------------------------------
// quiet: the island shows the countdown but does not ring at the end (the Clock app rings it)
void IslandStartTimer(int seconds, const std::wstring& label, bool quiet = false);
void IslandPauseTimer(bool pause);
void IslandStopTimer();
bool IslandTimerActive();
bool IslandRunning();               // the island was started and is switched on (it can show and ring a timer)
// The island's timer now: false when none runs. end: when it rings (running), left: seconds (paused).
// quiet: started by the Clock app (which rings it), not by the assistant
bool IslandTimerNow(bool& paused, double& end, double& left, int& total, bool& quiet);
void IslandStartStopwatch(const std::wstring& label = L"", double already = 0);   // already: seconds counted before
void IslandPauseStopwatch(bool pause);
void IslandStopStopwatch();
bool IslandStopwatchActive();
bool IslandStopwatchPaused();
double IslandStopwatchSeconds();

// ---- Developer -----------------------------------------------------------------------------
// --island-demo <scenario>: only the island layers, synthetic data, no system changes.
bool IslandDemo(const std::wstring& scenario);
// --headless script commands starting with "island" (see island.cpp). false: unknown command.
bool IslandHeadlessCommand(const std::wstring& op, const std::wstring& rest);

} // namespace q
