// QuasarOS - shared parts of the desktop widgets (widgets.cpp: frame, gallery, weather data;
// widgets2.cpp: the 50 widgets added in 2.3).
#pragma once
#include "shell.h"

namespace q::wk {

struct Pal { D2D1_COLOR_F bg, fg, sub, accent, line; bool dim; };

enum Cat { cTime, cCalendar, cWeather, cSystem, cFiles, cApps, cProductivity, cMedia, cCats };
struct Info { int type; const wchar_t* de; const wchar_t* en; int cat; bool wide; };
const std::vector<Info>& Catalog();          // every widget, in gallery order
std::wstring CatName(int cat);

// first type number of widgets2.cpp (0..6 are the widgets of 2.2)
const int kFirstExtra = 7;
// widgets2.cpp: 50 of 2.3, the hardware widget of 2.5 and the three app widgets of 3.0
// (a static_assert there keeps this in step with the list)
const int kExtraCount = 55;

void Ring(ID2D1DeviceContext* dc, float cx, float cy, float rad, float frac, D2D1_COLOR_F c, D2D1_COLOR_F track, float wdt);
void Refresh();                              // redraw the desktop

// weather (Open-Meteo, the place typed in a weather widget)
struct Weather {
    bool ok = false, busy = false;
    double temp = 0, hi = 0, lo = 0, wind = 0, windDir = 0, uv = 0, aqi = -1;
    int code = 0;
    std::wstring city, error, sunrise, sunset;
    double at = 0;
    std::vector<double> hourTemp; std::vector<int> hourCode; std::vector<std::wstring> hourLabel;   // next hours
    std::vector<double> dayMax, dayMin; std::vector<int> dayCode; std::vector<std::wstring> dayLabel;  // next days
};
const Weather& WeatherNow();                 // also starts a fetch when it is older than 30 minutes
const Weather& WeatherPeek();                // the same without starting a fetch
bool CityEditing();
void StartCityEdit();
void DrawCityEdit(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const Pal& p);
void DrawWeatherGlyph(ID2D1DeviceContext* dc, float cx, float cy, float s, int code, const Pal& p);
std::wstring WeatherText(int code);

// the widgets of widgets2.cpp
void DrawExtra(ID2D1DeviceContext* dc, int type, const D2D1_RECT_F& r, const Pal& p, const std::wstring& opt = L"");
// world clock: the cities to choose from and the ones in a widget's setting ("3,1,7")
int WorldClockCityCount();
std::wstring WorldClockCityName(int i);
std::vector<int> WorldClockCities(const std::wstring& opt);
bool WorldClockTime(int i, SYSTEMTIME& out);   // the city's local time now
int WorldClockFind(const std::wstring& lowerName); // a city by its German or English name (lower case), or -1
bool ClickExtra(int type, float lx, float ly, const D2D1_RECT_F& r);   // lx/ly: inside r (0,0 = top left)
bool KeyExtra(UINT vk);
bool CharExtra(wchar_t c);
bool LiveExtra(int type);                    // redrawn every second
void TickExtra(const std::vector<int>& typesShown);

} // namespace q::wk
