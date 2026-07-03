#include "driver.h"

#include <avrt.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>

#include <vector>

namespace ipd::driver {
namespace {

// A minimal EDID describing the virtual monitor. Windows needs one to treat the
// display as real: it supplies the name shown in Display Settings and the
// physical size used for scaling decisions.
//
// This is a 128 byte block 1.4 EDID with the checksum in the final byte. It is
// deliberately simple; the mode list Windows actually uses comes from
// IpdMonitorQueryTargetModes rather than from the detailed timings here.
constexpr unsigned char kEdid[] = {
    0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,  // fixed header
    0x3A, 0xC4,                                      // manufacturer id
    0x01, 0x00,                                      // product code
    0x01, 0x00, 0x00, 0x00,                          // serial number
    0x01, 0x21,                                      // week 1, year 2023
    0x01, 0x04,                                      // EDID 1.4
    0xA5, 0x1A, 0x10, 0x78,                          // digital, 26cm x 16cm
    0x00,                                            // features
    0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54,  // chromaticity
    0x00, 0x00, 0x00,                                // no established timings
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,  // no standard timings
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    // Detailed timing: 1920x1080 at 60 Hz
    0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C,
    0x45, 0x00, 0x0F, 0x28, 0x21, 0x00, 0x00, 0x1E,
    // Monitor name descriptor
    0x00, 0x00, 0x00, 0xFC, 0x00, 'i', 'P', 'a', 'd', 'D', 'i', 's', 'p', 'l',
    'a', 'y', 0x0A, 0x20,
    // Monitor range limits
    0x00, 0x00, 0x00, 0xFD, 0x00, 0x30, 0x78, 0x1E, 0xF0, 0x3C, 0x00, 0x0A,
    0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
    // Unused descriptor
    0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,  // no extensions
    0x3D,  // checksum, recomputed at load time
};

// Recomputes the EDID checksum so a hand edit of the block above cannot ship a
// descriptor Windows will reject.
void FixEdidChecksum(unsigned char* edid, size_t length) {
  if (length < 128) return;
  unsigned char sum = 0;
  for (size_t i = 0; i < 127; ++i) sum = static_cast<unsigned char>(sum + edid[i]);
  edid[127] = static_cast<unsigned char>(256 - sum);
}

// Builds an IDDCX_TARGET_MODE for one of the advertised modes.
void FillTargetMode(IDDCX_TARGET_MODE& mode, const DisplayMode& source) {
  mode.Size = sizeof(mode);
  mode.TargetVideoSignalInfo.totalSize.cx = source.width;
  mode.TargetVideoSignalInfo.totalSize.cy = source.height;
  mode.TargetVideoSignalInfo.activeSize = mode.TargetVideoSignalInfo.totalSize;
  mode.TargetVideoSignalInfo.vSyncFreq.Numerator = source.refresh_hz;
  mode.TargetVideoSignalInfo.vSyncFreq.Denominator = 1;
  mode.TargetVideoSignalInfo.hSyncFreq.Numerator = source.refresh_hz * source.height;
  mode.TargetVideoSignalInfo.hSyncFreq.Denominator = 1;
  mode.TargetVideoSignalInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
  mode.TargetVideoSignalInfo.pixelRate =
      static_cast<UINT64>(source.width) * source.height * source.refresh_hz;
}

void FillMonitorMode(IDDCX_MONITOR_MODE& mode, const DisplayMode& source) {
  mode.Size = sizeof(mode);
  mode.Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
  mode.MonitorVideoSignalInfo.totalSize.cx = source.width;
  mode.MonitorVideoSignalInfo.totalSize.cy = source.height;
  mode.MonitorVideoSignalInfo.activeSize = mode.MonitorVideoSignalInfo.totalSize;
  mode.MonitorVideoSignalInfo.vSyncFreq.Numerator = source.refresh_hz;
  mode.MonitorVideoSignalInfo.vSyncFreq.Denominator = 1;
  mode.MonitorVideoSignalInfo.hSyncFreq.Numerator = source.refresh_hz * source.height;
  mode.MonitorVideoSignalInfo.hSyncFreq.Denominator = 1;
  mode.MonitorVideoSignalInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
  mode.MonitorVideoSignalInfo.pixelRate =
      static_cast<UINT64>(source.width) * source.height * source.refresh_hz;
}
