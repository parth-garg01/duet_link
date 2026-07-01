cmake_minimum_required(VERSION 3.20)

project(iPadDisplay
        VERSION 0.1.0
        DESCRIPTION "Windows virtual display streamed to an iPad Pro over the local network"
        LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Global settings
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

option(IPD_BUILD_TESTS "Build the unit test suite" ON)
option(IPD_BUILD_TOOLS "Build the developer diagnostic tools" ON)
option(IPD_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompilerWarnings.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/PlatformChecks.cmake)

# ---------------------------------------------------------------------------
# Components
# ---------------------------------------------------------------------------

add_subdirectory(protocol)

if(WIN32)
  add_subdirectory(windows/common)
  add_subdirectory(windows/transport)
  add_subdirectory(windows/capture)
  add_subdirectory(windows/encoder)
  add_subdirectory(windows/controller)
else()
  message(STATUS "Not building on Windows: only the portable protocol library and its tests are configured.")
endif()

if(IPD_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(IPD_BUILD_TOOLS AND WIN32)
  add_subdirectory(tools)
endif()

# The indirect display driver is not part of this build. It requires the
# Windows Driver Kit and an MSBuild driver project, and it is signed and
# installed separately. See windows/driver/README.md.

message(STATUS "")
message(STATUS "iPadDisplay ${PROJECT_VERSION}")
message(STATUS "  build type      : ${CMAKE_BUILD_TYPE}")
message(STATUS "  compiler        : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  tests           : ${IPD_BUILD_TESTS}")
message(STATUS "  Direct3D 11     : ${IPD_HAVE_D3D11}")
message(STATUS "  Media Foundation: ${IPD_HAVE_MEDIA_FOUNDATION}")
message(STATUS "  IddCx (WDK)     : ${IPD_HAVE_IDDCX}")
message(STATUS "")
