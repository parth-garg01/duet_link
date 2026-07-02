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

bool Config::GetBool(const std::string& key, bool fallback) const {
  const auto it = values_.find(key);
  if (it == values_.end()) return fallback;
  std::string v;
  for (char c : it->second) v.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
  if (v == "0" || v == "false" || v == "no" || v == "off") return false;
  return fallback;
}

void Config::SetString(const std::string& key, const std::string& value) { values_[key] = value; }
void Config::SetInt(const std::string& key, int value) { values_[key] = std::to_string(value); }
void Config::SetBool(const std::string& key, bool value) { values_[key] = value ? "true" : "false"; }
bool Config::Has(const std::string& key) const { return values_.find(key) != values_.end(); }

AppSettings AppSettings::FromConfig(const Config& config) {
  AppSettings s;
  s.control_port = static_cast<std::uint16_t>(config.GetInt("control_port", s.control_port));
  s.media_port = static_cast<std::uint16_t>(config.GetInt("media_port", s.media_port));
  s.host_name = config.GetString("host_name", s.host_name);

  s.default_width = static_cast<std::uint32_t>(config.GetInt("default_width", static_cast<int>(s.default_width)));
  s.default_height = static_cast<std::uint32_t>(config.GetInt("default_height", static_cast<int>(s.default_height)));
  s.default_refresh_hz = static_cast<std::uint32_t>(config.GetInt("default_refresh_hz", static_cast<int>(s.default_refresh_hz)));

  s.target_bitrate_kbps = static_cast<std::uint32_t>(config.GetInt("target_bitrate_kbps", static_cast<int>(s.target_bitrate_kbps)));
  s.min_bitrate_kbps = static_cast<std::uint32_t>(config.GetInt("min_bitrate_kbps", static_cast<int>(s.min_bitrate_kbps)));
  s.max_bitrate_kbps = static_cast<std::uint32_t>(config.GetInt("max_bitrate_kbps", static_cast<int>(s.max_bitrate_kbps)));
  s.keyframe_interval_frames = static_cast<std::uint32_t>(config.GetInt("keyframe_interval_frames", static_cast<int>(s.keyframe_interval_frames)));

  s.prefer_hardware_encoder = config.GetBool("prefer_hardware_encoder", s.prefer_hardware_encoder);
  s.adaptive_quality = config.GetBool("adaptive_quality", s.adaptive_quality);
  s.auto_accept_known_devices = config.GetBool("auto_accept_known_devices", s.auto_accept_known_devices);
  s.session_ttl_seconds = static_cast<std::uint32_t>(config.GetInt("session_ttl_seconds", static_cast<int>(s.session_ttl_seconds)));
  s.control_timeout_ms = static_cast<std::uint32_t>(config.GetInt("control_timeout_ms", static_cast<int>(s.control_timeout_ms)));
  s.ping_interval_ms = static_cast<std::uint32_t>(config.GetInt("ping_interval_ms", static_cast<int>(s.ping_interval_ms)));

  s.enable_mdns = config.GetBool("enable_mdns", s.enable_mdns);
  s.start_minimized = config.GetBool("start_minimized", s.start_minimized);

  LogLevel level = LogLevel::kInfo;
  if (ParseLogLevel(config.GetString("log_level", "info"), level)) s.log_level = level;
  s.log_file = config.GetString("log_file", DefaultLogPath());
  s.capture_backend = config.GetString("capture_backend", s.capture_backend);
  return s;
}

void AppSettings::ApplyTo(Config& config) const {
  config.SetInt("control_port", control_port);
  config.SetInt("media_port", media_port);
  config.SetString("host_name", host_name);
  config.SetInt("default_width", static_cast<int>(default_width));
  config.SetInt("default_height", static_cast<int>(default_height));
  config.SetInt("default_refresh_hz", static_cast<int>(default_refresh_hz));
  config.SetInt("target_bitrate_kbps", static_cast<int>(target_bitrate_kbps));
  config.SetInt("min_bitrate_kbps", static_cast<int>(min_bitrate_kbps));
  config.SetInt("max_bitrate_kbps", static_cast<int>(max_bitrate_kbps));
  config.SetInt("keyframe_interval_frames", static_cast<int>(keyframe_interval_frames));
  config.SetBool("prefer_hardware_encoder", prefer_hardware_encoder);
  config.SetBool("adaptive_quality", adaptive_quality);
  config.SetBool("auto_accept_known_devices", auto_accept_known_devices);
  config.SetInt("session_ttl_seconds", static_cast<int>(session_ttl_seconds));
  config.SetInt("control_timeout_ms", static_cast<int>(control_timeout_ms));
  config.SetInt("ping_interval_ms", static_cast<int>(ping_interval_ms));
  config.SetBool("enable_mdns", enable_mdns);
  config.SetBool("start_minimized", start_minimized);
  config.SetString("log_level", LogLevelName(log_level));
  config.SetString("log_file", log_file);
  config.SetString("capture_backend", capture_backend);
}

std::vector<std::string> AppSettings::Validate() {
  std::vector<std::string> corrected;

  auto fix = [&corrected](const char* name, auto& field, auto low, auto high) {
    using T = std::decay_t<decltype(field)>;
    const T clamped = Clamp<T>(field, static_cast<T>(low), static_cast<T>(high));
    if (clamped != field) {
      field = clamped;
      corrected.emplace_back(name);
    }
  };

  fix("control_port", control_port, 1024, 65535);
  fix("media_port", media_port, 1024, 65535);
  fix("default_width", default_width, 640u, 7680u);
  fix("default_height", default_height, 480u, 4320u);
  fix("default_refresh_hz", default_refresh_hz, 24u, 240u);
  fix("min_bitrate_kbps", min_bitrate_kbps, 1000u, 200000u);
  fix("max_bitrate_kbps", max_bitrate_kbps, 1000u, 200000u);
  fix("target_bitrate_kbps", target_bitrate_kbps, 1000u, 200000u);
  fix("keyframe_interval_frames", keyframe_interval_frames, 1u, 600u);
  fix("session_ttl_seconds", session_ttl_seconds, 60u, 2592000u);
  fix("control_timeout_ms", control_timeout_ms, 1000u, 60000u);
  fix("ping_interval_ms", ping_interval_ms, 100u, 10000u);

  if (min_bitrate_kbps > max_bitrate_kbps) {
    std::swap(min_bitrate_kbps, max_bitrate_kbps);
    corrected.emplace_back("min_bitrate_kbps/max_bitrate_kbps order");
  }
  if (target_bitrate_kbps < min_bitrate_kbps || target_bitrate_kbps > max_bitrate_kbps) {
    target_bitrate_kbps = Clamp(target_bitrate_kbps, min_bitrate_kbps, max_bitrate_kbps);
    corrected.emplace_back("target_bitrate_kbps outside min/max");
  }
  if (control_port == media_port) {
    // They are different protocols so the collision is legal, but sharing a
    // number makes firewall rules and log reading needlessly confusing.
    media_port = static_cast<std::uint16_t>(control_port == 65535 ? control_port - 1 : control_port + 1);
    corrected.emplace_back("media_port equal to control_port");
  }
  if (capture_backend != "iddcx" && capture_backend != "duplication" &&
      capture_backend != "synthetic") {
    capture_backend = "iddcx";
    corrected.emplace_back("capture_backend");
  }
  return corrected;
}

}  // namespace ipd::common
