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
