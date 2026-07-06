# Session orchestration, virtual display lifecycle, and the host application.
#
# The logic lives in a static library so the unit tests can link it without
# pulling in main().

add_library(ipd_controller_lib STATIC
  src/session_state.cpp
  src/virtual_display.cpp
  src/stream_pipeline.cpp
  src/adaptive_quality.cpp
  src/diagnostics.cpp
  src/session_controller.cpp
)

target_include_directories(ipd_controller_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ipd_controller_lib PUBLIC
  ipd_common
  ipd_protocol
  ipd_transport
  ipd_capture
  ipd_encoder
)

if(WIN32)
  target_link_libraries(ipd_controller_lib PUBLIC cfgmgr32)
endif()

ipd_set_target_warnings(ipd_controller_lib)

add_executable(ipaddisplay-host src/main.cpp)
target_link_libraries(ipaddisplay-host PRIVATE ipd_controller_lib)
ipd_set_target_warnings(ipaddisplay-host)

add_library(ipd::controller ALIAS ipd_controller_lib)
