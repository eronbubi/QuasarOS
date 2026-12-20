// QuasarOS - live pictures of the desktop and of single windows behind QuasarOS.
//
// In masked capture mode (capture.h) QuasarOS is part of the screen picture, so the glass could
// not see what is behind the menu bar, the Dock or an open panel: it showed the wallpaper or a
// frozen picture there. This module captures the desktop (wallpaper and icons) and the windows
// behind those places one by one with Windows.Graphics.Capture (without the yellow border) and
// paints them, bottom to top, into the picture the glass samples. QuasarOS itself is never part
// of it, and screenshots and recordings still show QuasarOS.
//
// All functions run on the capture thread. Poll and Draw need the GpuLock.
#pragma once
#include "common.h"
#include <vector>

namespace q::underlay {

// Prepares the shaders and checks that borderless window capture is allowed. False: not
// available (older Windows), the capture keeps its old behaviour.
bool Start(ID3D11Device* dev);
void Stop();
// The screen rects the glass needs a picture for. Finds the windows behind them (the desktop at
// the bottom), starts the captures that are missing and ends the ones no longer needed.
void Track(const std::vector<RECT>& covered);
// True while at least one capture runs.
bool Active();
// Takes the newest frames (GpuLock held). changed: screen rects of windows with a new picture.
void Poll(std::vector<RECT>& changed);
// True if everything behind r has a picture, so Draw can paint r completely.
bool Ready(const RECT& r);
// Paints desktop and windows into the render target (the screen picture, desk = its position on
// the screen), clipped to the screen rect clip (GpuLock held).
void Draw(ID3D11RenderTargetView* rtv, int w, int h, const RECT& desk, const RECT& clip);

} // namespace q::underlay
