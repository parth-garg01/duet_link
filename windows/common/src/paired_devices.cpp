#include "ipd/common/paired_devices.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "ipd/common/log.h"
#include "ipd/common/time.h"
#include "ipd/protocol/buffer.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace ipd::common {
namespace {

constexpr const char* kSubsystem = "pairing";
constexpr std::uint32_t kStoreMagic = 0x50445049u;  // IPDP
constexpr std::uint16_t kStoreVersion = 1;
constexpr std::size_t kMaxDevices = 64;
constexpr std::size_t kMaxSecretBytes = 64;

#if defined(_WIN32)
struct LocalDataBlob {
  DWORD cbData;
  BYTE* pbData;
};

using CryptProtectDataFn = BOOL(WINAPI*)(LocalDataBlob*, LPCWSTR, LocalDataBlob*, PVOID, PVOID,
                                         DWORD, LocalDataBlob*);
using CryptUnprotectDataFn = BOOL(WINAPI*)(LocalDataBlob*, LPWSTR*, LocalDataBlob*, PVOID, PVOID,
                                           DWORD, LocalDataBlob*);

HMODULE Crypt32() {
  static HMODULE module = LoadLibraryW(L"crypt32.dll");
  return module;
}

CryptProtectDataFn ProtectFn() {
  static CryptProtectDataFn fn = [] {
    HMODULE m = Crypt32();
    return m ? reinterpret_cast<CryptProtectDataFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "CryptProtectData")))
             : nullptr;
  }();
  return fn;
}

CryptUnprotectDataFn UnprotectFn() {
  static CryptUnprotectDataFn fn = [] {
    HMODULE m = Crypt32();
    return m ? reinterpret_cast<CryptUnprotectDataFn>(
                   reinterpret_cast<void*>(GetProcAddress(m, "CryptUnprotectData")))
             : nullptr;
  }();
  return fn;
}
#endif

}  // namespace

bool ProtectData(const std::vector<std::uint8_t>& plain, std::vector<std::uint8_t>& out) {
#if defined(_WIN32)
  auto fn = ProtectFn();
  if (fn == nullptr) return false;
  LocalDataBlob in{static_cast<DWORD>(plain.size()),
                   const_cast<BYTE*>(reinterpret_cast<const BYTE*>(plain.data()))};
  LocalDataBlob sealed{0, nullptr};
  constexpr DWORD kUiForbidden = 0x1;
  if (!fn(&in, L"iPadDisplay paired devices", nullptr, nullptr, nullptr, kUiForbidden, &sealed)) {
    return false;
  }
  out.assign(sealed.pbData, sealed.pbData + sealed.cbData);
  LocalFree(sealed.pbData);
  return true;
#else
  (void)plain;
  (void)out;
  return false;
#endif
}

bool UnprotectData(const std::vector<std::uint8_t>& sealed, std::vector<std::uint8_t>& out) {
#if defined(_WIN32)
  auto fn = UnprotectFn();
  if (fn == nullptr) return false;
  LocalDataBlob in{static_cast<DWORD>(sealed.size()),
                   const_cast<BYTE*>(reinterpret_cast<const BYTE*>(sealed.data()))};
  LocalDataBlob plain{0, nullptr};
  constexpr DWORD kUiForbidden = 0x1;
  if (!fn(&in, nullptr, nullptr, nullptr, nullptr, kUiForbidden, &plain)) return false;
  out.assign(plain.pbData, plain.pbData + plain.cbData);
  SecureZeroMemory(plain.pbData, plain.cbData);
  LocalFree(plain.pbData);
  return true;
#else
  (void)sealed;
  (void)out;
  return false;
#endif
}

bool PairedDeviceStore::Load(const std::string& path) {
  devices_.clear();

  std::ifstream file(path, std::ios::binary);
  if (!file) return false;  // no store yet is a normal first run, not an error

  std::vector<std::uint8_t> sealed((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
  if (sealed.empty()) return false;

  std::vector<std::uint8_t> plain;
  if (!UnprotectData(sealed, plain)) {
    IPD_WARN(kSubsystem, "paired device store could not be decrypted, ignoring it path=%s",
             path.c_str());
    return false;
  }

  protocol::ByteReader r(plain);
  const std::uint32_t magic = r.U32();
  const std::uint16_t version = r.U16();
  if (!r.ok() || magic != kStoreMagic || version != kStoreVersion) {
    IPD_WARN(kSubsystem, "paired device store has an unexpected format, ignoring it");
    return false;
  }

  const std::uint32_t count = r.Count(kMaxDevices);
  if (!r.ok()) return false;

  for (std::uint32_t i = 0; i < count; ++i) {
    PairedDevice d;
    d.device_id = r.String(256);
    d.device_name = r.String(256);
    d.secret = r.Blob(kMaxSecretBytes);
    d.paired_at_unix = r.U64();
    d.last_seen_unix = r.U64();
    if (!r.ok()) {
      IPD_WARN(kSubsystem, "paired device store truncated after %u entries", i);
      break;
    }
    if (d.device_id.empty() || d.secret.empty()) continue;
    devices_[d.device_id] = std::move(d);
  }

  IPD_INFO(kSubsystem, "loaded %zu paired device(s)", devices_.size());
  return true;
}

bool PairedDeviceStore::Save(const std::string& path) const {
  std::vector<std::uint8_t> plain;
  protocol::ByteWriter w(plain);
  w.U32(kStoreMagic);
  w.U16(kStoreVersion);
  w.U32(static_cast<std::uint32_t>(devices_.size()));
  for (const auto& [id, d] : devices_) {
    w.String(d.device_id);
    w.String(d.device_name);
    w.Blob(d.secret);
    w.U64(d.paired_at_unix);
    w.U64(d.last_seen_unix);
  }

  std::vector<std::uint8_t> sealed;
  if (!ProtectData(plain, sealed)) {
    // Refusing is deliberate. See the note in the header.
    IPD_ERROR(kSubsystem,
              "cannot encrypt the paired device store, refusing to write it in plain text");
    std::fill(plain.begin(), plain.end(), 0);
    return false;
  }
  std::fill(plain.begin(), plain.end(), 0);

  const std::string temp = path + ".tmp";
  {
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) {
      IPD_ERROR(kSubsystem, "cannot open %s for writing", temp.c_str());
      return false;
    }
    file.write(reinterpret_cast<const char*>(sealed.data()),
               static_cast<std::streamsize>(sealed.size()));
    if (!file.good()) return false;
  }
  std::remove(path.c_str());
  if (std::rename(temp.c_str(), path.c_str()) != 0) {
    IPD_ERROR(kSubsystem, "cannot move the paired device store into place");
    return false;
  }
  return true;
}

const PairedDevice* PairedDeviceStore::Find(const std::string& device_id) const {
  const auto it = devices_.find(device_id);
  return it == devices_.end() ? nullptr : &it->second;
}

bool PairedDeviceStore::IsPaired(const std::string& device_id) const {
  return Find(device_id) != nullptr;
}

const PairedDevice& PairedDeviceStore::Add(const std::string& device_id,
                                           const std::string& device_name,
                                           std::vector<std::uint8_t> secret) {
  PairedDevice d;
  d.device_id = device_id;
  d.device_name = device_name;
  d.secret = std::move(secret);
  d.paired_at_unix = UnixSeconds();
  d.last_seen_unix = d.paired_at_unix;
  devices_[device_id] = std::move(d);
  return devices_[device_id];
}

bool PairedDeviceStore::Remove(const std::string& device_id) {
  return devices_.erase(device_id) > 0;
}

void PairedDeviceStore::Clear() { devices_.clear(); }

void PairedDeviceStore::TouchLastSeen(const std::string& device_id) {
  const auto it = devices_.find(device_id);
  if (it != devices_.end()) it->second.last_seen_unix = UnixSeconds();
}

std::size_t PairedDeviceStore::PruneOlderThan(std::uint64_t max_age_seconds) {
  const std::uint64_t now = UnixSeconds();
  std::size_t removed = 0;
  for (auto it = devices_.begin(); it != devices_.end();) {
    const std::uint64_t last = it->second.last_seen_unix;
    if (last != 0 && now > last && now - last > max_age_seconds) {
      it = devices_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

std::vector<PairedDevice> PairedDeviceStore::All() const {
  std::vector<PairedDevice> out;
  out.reserve(devices_.size());
  for (const auto& [id, d] : devices_) out.push_back(d);
  return out;
}

}  // namespace ipd::common
