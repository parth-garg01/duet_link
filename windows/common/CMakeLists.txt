# Logging, configuration, timing, metrics, and the paired device store.

add_library(ipd_common STATIC
  src/log.cpp
  src/time.cpp
  src/config.cpp
  src/paired_devices.cpp
)

target_include_directories(ipd_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ipd_common PUBLIC ipd_protocol)

ipd_set_target_warnings(ipd_common)

add_library(ipd::common ALIAS ipd_common)
