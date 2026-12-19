// QuasarOS - screenshots that include QuasarOS layers.
// QuasarOS windows are excluded from capture (so the glass never sees itself). Normal screenshot
// tools therefore miss them; this module composites them back on top of the captured desktop.
#pragma once
#include "layer.h"

namespace q {

// Renders one layer offscreen (premultiplied BGRA, w*h*4 bytes).
bool RenderLayerPixels(Layer* l, std::vector<uint8_t>& px);

bool TakeSnapshot(const std::wstring& pngPath, const RECT* screenArea = nullptr);
std::wstring DefaultScreenshotPath();

} // namespace q
