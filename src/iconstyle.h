// QuasarOS - icon and widget styles like iOS 26 "Customize": Default, Dark, Clear (glass) and
// Tinted (coloured glass) with a hue and a strength, plus Light / Dark / Auto appearance.
// Settings: iconStyle 0..3, iconHue 0..360, iconTint 0..100, appearanceAuto 0/1.
#pragma once
#include "common.h"

namespace q::style {

enum Kind { kDefault = 0, kDark = 1, kClear = 2, kTinted = 3 };

int Kind_();                     // current style
float Hue();                     // 0..360
float Strength();                // 0..1
void Reload();                   // after a settings change
D2D1_COLOR_F HueColor(float sat, float val, float alpha = 1.0f);   // the chosen hue
D2D1_COLOR_F HsvColor(float hue, float sat, float val, float alpha = 1.0f);

// Draws an app's picture in the current style (plate + glyph); with kDefault it is drawn as is.
// kind < 0: the current style.
void DrawIcon(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& r, float opacity, int kind = -1);

void ShowCustomize();            // the "Customize" panel
// The same panel for one widget: kind -1 = like all widgets; apply gets every change.
void ShowWidgetStyle(int kind, float hue, float strength, float opacity, std::function<void(int, float, float, float)> apply);
void CustomizeOnGlobalClick(POINT p);
void AutoTick();                 // Auto appearance: dark from 19:00 to 7:00

} // namespace q::style
