// Application configuration.
//
// Stored as a flat key=value text file under %LOCALAPPDATA%\iPadDisplay. The
// format is deliberately boring: it is easy to inspect by hand when a user is
// reporting a problem, and it needs no third party parser.
//
// Unknown keys are preserved on save so a file written by a newer build is not
// silently stripped by an older one.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "ipd/common/log.h"

namespace ipd::common {

// Returns %LOCALAPPDATA%\iPadDisplay, creating it when needed. Empty on failure.
std::string AppDataDirectory();
std::string DefaultConfigPath();
std::string DefaultLogPath();
std::string DefaultPairedDevicesPath();

class Config {
 public:
  bool Load(const std::string& path);
  bool Save(const std::string& path) const;

  std::string GetString(const std::string& key, const std::string& fallback) const;
  int GetInt(const std::string& key, int fallback) const;
  bool GetBool(const std::string& key, bool fallback) const;
  double GetDouble(const std::string& key, double fallback) const;

  void SetString(const std::string& key, const std::string& value);
  void SetInt(const std::string& key, int value);
  void SetBool(const std::string& key, bool value);

  bool Has(const std::string& key) const;

 private:
  std::map<std::string, std::string> values_;
};

// The typed view the rest of the application uses. Loading applies bounds to
// every field, because a hand edited config is untrusted input just like a
// network packet.
struct AppSettings {
  std::uint16_t control_port = 47800;
  std::uint16_t media_port = 47801;
  std::string host_name;  // defaults to the machine name

  std::uint32_t default_width = 1920;
  std::uint32_t default_height = 1080;
  std::uint32_t default_refresh_hz = 60;

  std::uint32_t target_bitrate_kbps = 30000;
  std::uint32_t min_bitrate_kbps = 6000;
  std::uint32_t max_bitrate_kbps = 80000;
  std::uint32_t keyframe_interval_frames = 120;

  bool prefer_hardware_encoder = true;
  bool adaptive_quality = true;
  bool auto_accept_known_devices = true;
  std::uint32_t session_ttl_seconds = 86400;
  std::uint32_t control_timeout_ms = 8000;
  std::uint32_t ping_interval_ms = 1000;

  bool enable_mdns = true;
  bool start_minimized = false;

  LogLevel log_level = LogLevel::kInfo;
  std::string log_file;

  // Selects the frame acquisition backend. See docs/architecture.md for the
  // trade off between the two.
  //   iddcx    frames handed over by the indirect display driver
  //   duplication  DXGI Desktop Duplication of the virtual display output
  //   synthetic    generated test pattern, for pipeline work without a driver
  std::string capture_backend = "iddcx";

  static AppSettings FromConfig(const Config& config);
  void ApplyTo(Config& config) const;

  // Clamps every field into its supported range and returns the list of fields
  // that had to be corrected, so startup can log exactly what was ignored.
  std::vector<std::string> Validate();
};

}  // namespace ipd::common
