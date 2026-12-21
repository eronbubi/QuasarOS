// QuasarOS - units (3.1): length, weight, volume, speed, area, data, time, temperature, energy and
// pressure, offline with fixed factors. Used by Spotlight and by the Calculator's Convert mode.
#pragma once
#include "common.h"
#include <string>
#include <vector>

namespace q::units {

// names: aliases separated by '|' (lower case); cat: 0 length (m), 1 mass (kg), 2 volume (l),
// 3 speed (m/s), 4 area (m²), 5 data (byte), 6 time (s), 7 temperature (factor 0 °C, 1 °F, 2 K),
// 8 energy (J), 9 pressure (Pa).
struct Unit { const wchar_t* names; int cat; double factor; const wchar_t* symbol; };
constexpr int kCategories = 10;

int Count();
const Unit& Get(int i);
std::vector<int> UnitsOf(int cat);           // indexes into the table
int IndexOf(const std::wstring& symbol);     // by the shown symbol ("km"), -1 if unknown
std::wstring CategoryName(int cat);          // in the UI language
bool Convert(double v, int from, int to, double& out);
// "10 km in mi", "72 °F to °C": the result ("6.2137 mi") and the input as understood ("10 km").
bool TryQuery(const std::wstring& query, std::wstring& out, std::wstring& from);

} // namespace q::units
