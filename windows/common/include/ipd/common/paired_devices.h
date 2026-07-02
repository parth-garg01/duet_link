// Persistent record of devices the user has approved.
//
// Each entry holds the secret issued at pairing time. The file is encrypted
// with the Windows Data Protection API under the current user account, so it is
// not readable by another user on the same machine and does not travel usefully
// if copied elsewhere.
//
// If DPAPI is unavailable the store refuses to write rather than falling back
// to plaintext. Losing the pairing costs one re-pair; leaking it costs the
// security property the pairing exists to provide.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ipd::common {

struct PairedDevice {
  std::string device_id;
  std::string device_name;
  std::vector<std::uint8_t> secret;
  std::uint64_t paired_at_unix = 0;
  std::uint64_t last_seen_unix = 0;
};

class PairedDeviceStore {
 public:
  bool Load(const std::string& path);
  bool Save(const std::string& path) const;

  const PairedDevice* Find(const std::string& device_id) const;
  bool IsPaired(const std::string& device_id) const;

  // Adds or replaces an entry and returns the stored record.
  const PairedDevice& Add(const std::string& device_id, const std::string& device_name,
                          std::vector<std::uint8_t> secret);

  bool Remove(const std::string& device_id);
  void Clear();
  void TouchLastSeen(const std::string& device_id);

  // Drops entries not seen within the retention window. Returns how many went.
  std::size_t PruneOlderThan(std::uint64_t max_age_seconds);

  std::vector<PairedDevice> All() const;
  std::size_t size() const { return devices_.size(); }

 private:
  std::map<std::string, PairedDevice> devices_;
};

// Thin wrappers over CryptProtectData and CryptUnprotectData, resolved at run
// time. Both return false when the platform does not provide them.
bool ProtectData(const std::vector<std::uint8_t>& plain, std::vector<std::uint8_t>& out);
bool UnprotectData(const std::vector<std::uint8_t>& sealed, std::vector<std::uint8_t>& out);

}  // namespace ipd::common
