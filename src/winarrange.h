// QuasarOS - full screen and window tiling like macOS (green button, its hover menu, menu bar).
//
// Full screen: the window covers the whole screen and the menu bar, the Dock and the island hide
// (they come back at the screen edges, see shell.cpp). Tiling: halves and quarters of the free
// screen area with small margins, fill (maximise), centre, and back to the size from before.
#pragma once
#include "common.h"

namespace q::arrange {

enum class Place { Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight, Fill, Center };

// True while the window is in QuasarOS full screen.
bool IsFullScreen(HWND h);
void ToggleFullScreen(HWND h);
void Arrange(HWND h, Place p);
// Back to the size and place from before full screen or tiling. False if there is none.
bool Restore(HWND h);
bool CanRestore(HWND h);
// The menu of the green button, opened below the screen point by resting the pointer on the button
// (anchor: the button on screen). Like macOS it goes away once the pointer has left the button and the menu for a moment.
void ShowMenu(HWND h, POINT at, RECT anchor = RECT{});
void TickMenu();      // from the title bar tick
void CloseMenu();
// A window closed: forget it.
void Forget(HWND h);

} // namespace q::arrange
