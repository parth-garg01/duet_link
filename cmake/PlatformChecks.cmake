# Detects which Windows graphics and media components the current toolchain can
# actually compile against.
#
# This project deliberately does not assume the presence of the full Windows SDK
# or the Windows Driver Kit. Components that need them are compiled out with a
# clear message rather than failing the whole configure step, so a contributor
# without the WDK can still build, run, and test everything else.

include(CheckIncludeFileCXX)

set(IPD_HAVE_D3D11 OFF)
set(IPD_HAVE_MEDIA_FOUNDATION OFF)
set(IPD_HAVE_IDDCX OFF)
set(IPD_HAVE_SWDEVICE OFF)

if(WIN32)
  check_include_file_cxx("d3d11.h" IPD_CHECK_D3D11)
  check_include_file_cxx("mfapi.h" IPD_CHECK_MFAPI)
  check_include_file_cxx("mftransform.h" IPD_CHECK_MFTRANSFORM)
  check_include_file_cxx("iddcx.h" IPD_CHECK_IDDCX)
  check_include_file_cxx("swdevice.h" IPD_CHECK_SWDEVICE)

  if(IPD_CHECK_D3D11)
    set(IPD_HAVE_D3D11 ON)
  endif()

  if(IPD_CHECK_MFAPI AND IPD_CHECK_MFTRANSFORM)
    set(IPD_HAVE_MEDIA_FOUNDATION ON)
  endif()

  if(IPD_CHECK_IDDCX)
    set(IPD_HAVE_IDDCX ON)
  endif()

  if(IPD_CHECK_SWDEVICE)
    set(IPD_HAVE_SWDEVICE ON)
  endif()

  if(NOT IPD_HAVE_D3D11)
    message(WARNING
      "Direct3D 11 headers were not found. GPU frame acquisition and the hardware "
      "encoder will be compiled out, leaving only the synthetic capture backend. "
      "Install the Windows SDK to build the full pipeline.")
  endif()

  if(NOT IPD_HAVE_MEDIA_FOUNDATION)
    message(WARNING
      "Media Foundation headers were not found. The hardware H.264 encoder will be "
      "compiled out. Install the Windows SDK to build it.")
  endif()

  if(NOT IPD_HAVE_IDDCX)
    message(STATUS
      "IddCx headers were not found. This is expected: the indirect display driver "
      "is built separately with the Windows Driver Kit. See windows/driver/README.md.")
  endif()
endif()

# The software device API is what actually creates and removes the virtual
# monitor. When swdevice.h is missing the controller resolves the same entry
# points from cfgmgr32.dll at run time instead, so no functionality is lost.
if(WIN32 AND NOT IPD_HAVE_SWDEVICE)
  message(STATUS
    "swdevice.h was not found; the software device API will be resolved dynamically "
    "from cfgmgr32.dll at run time.")
endif()
