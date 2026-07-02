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

bool Config::Load(const std::string& path) {
  std::ifstream file(path);
  if (!file) return false;

  std::string line;
  while (std::getline(file, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') continue;
    const auto eq = trimmed.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = Trim(trimmed.substr(0, eq));
    const std::string value = Trim(trimmed.substr(eq + 1));
    if (key.empty()) continue;
    values_[key] = value;
  }
  return true;
}

bool Config::Save(const std::string& path) const {
  // Write to a temporary file and rename over the target, so an interrupted
  // save cannot leave a half written config behind.
  const std::string temp = path + ".tmp";
  {
    std::ofstream file(temp, std::ios::trunc);
    if (!file) return false;
    file << "# iPadDisplay configuration\n";
    file << "# Generated automatically. Edit while the application is stopped.\n\n";
    for (const auto& [key, value] : values_) {
      file << key << " = " << value << "\n";
    }
    if (!file.good()) return false;
  }
  std::remove(path.c_str());
  return std::rename(temp.c_str(), path.c_str()) == 0;
}

std::string Config::GetString(const std::string& key, const std::string& fallback) const {
  const auto it = values_.find(key);
  return it == values_.end() || it->second.empty() ? fallback : it->second;
}

int Config::GetInt(const std::string& key, int fallback) const {
  const auto it = values_.find(key);
  if (it == values_.end()) return fallback;
  try {
    return std::stoi(it->second);
  } catch (...) {
    return fallback;
  }
}

double Config::GetDouble(const std::string& key, double fallback) const {
  const auto it = values_.find(key);
  if (it == values_.end()) return fallback;
  try {
    return std::stod(it->second);
  } catch (...) {
    return fallback;
  }
}
