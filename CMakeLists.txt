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
