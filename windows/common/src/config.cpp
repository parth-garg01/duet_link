#include "ipd/common/config.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#include <windows.h>

#endif

namespace ipd::common {
namespace {

std::string Trim(const std::string& s) {
  const auto begin = s.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) return std::string();
  const auto end = s.find_last_not_of(" \t\r\n");
  return s.substr(begin, end - begin + 1);
}

template <typename T>
T Clamp(T value, T low, T high) {
  return value < low ? low : (value > high ? high : value);
}

}  // namespace

std::string AppDataDirectory() {
#if defined(_WIN32)
  // GetEnvironmentVariable rather than a Microsoft specific CRT extension, so
  // this builds identically under both toolchains.
  char base[MAX_PATH] = {};
  const DWORD len = GetEnvironmentVariableA("LOCALAPPDATA", base, sizeof(base));
  if (len == 0 || len >= sizeof(base)) return std::string();

  const std::string dir = std::string(base) + "\\iPadDisplay";
  if (!CreateDirectoryA(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
    return std::string();
  }
  return dir;
#else
  const char* home = std::getenv("HOME");
  if (home == nullptr) return std::string();
  return std::string(home) + "/.ipaddisplay";
#endif
}

std::string DefaultConfigPath() {
  const std::string dir = AppDataDirectory();
  if (dir.empty()) return "ipaddisplay.conf";
#if defined(_WIN32)
  return dir + "\\ipaddisplay.conf";
#else
  return dir + "/ipaddisplay.conf";
#endif
}

std::string DefaultLogPath() {
  const std::string dir = AppDataDirectory();
  if (dir.empty()) return "ipaddisplay.log";
#if defined(_WIN32)
  return dir + "\\ipaddisplay.log";
#else
  return dir + "/ipaddisplay.log";
#endif
}

std::string DefaultPairedDevicesPath() {
  const std::string dir = AppDataDirectory();
  if (dir.empty()) return "paired_devices.dat";
#if defined(_WIN32)
  return dir + "\\paired_devices.dat";
#else
  return dir + "/paired_devices.dat";
#endif
}
