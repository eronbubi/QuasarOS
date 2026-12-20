// QuasarOS - hardware values for the Hardware widget: processor and graphics load, graphics
// temperature and memory, RAM. Read without drivers or administrator rights: processor load and RAM
// from Windows, graphics load and memory from the performance counters (like the Task Manager), the
// graphics temperature from the display driver (D3DKMT). Windows gives no processor temperature
// without a kernel driver: it is taken from HWiNFO (shared memory) or LibreHardwareMonitor /
// OpenHardwareMonitor (WMI) when one of them runs, otherwise it stays unknown (-1).
#pragma once
#include "common.h"

namespace q::hw {

struct Stats {
    float cpu = -1, cpuTemp = -1;           // percent, °C
    float gpu = -1, gpuTemp = -1;           // percent, °C
    double vramUsed = -1, vramTotal = -1;   // bytes
    double ramUsed = 0, ramTotal = 0;       // bytes
    std::wstring gpuName, cpuTempSource;    // cpuTempSource: "HWiNFO", "LibreHardwareMonitor", ...
};

Stats Get();     // the latest values
void Poll();     // call while something shows them (keeps the background sampling alive)

} // namespace q::hw
