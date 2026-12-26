#include "obr/memory.hpp"

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>
#else
#include <fstream>
#include <string>
#endif

namespace obr {

double peak_memory_mb() {
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS c{};
  c.cb = sizeof c;
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c)) return 0;
  return static_cast<double>(c.PeakWorkingSetSize) / (1024.0 * 1024.0);
#else
  std::ifstream f("/proc/self/status");
  for (std::string line; std::getline(f, line);)
    if (line.rfind("VmHWM:", 0) == 0) return std::stod(line.substr(6)) / 1024.0;
  return 0;
#endif
}

}  // namespace obr
