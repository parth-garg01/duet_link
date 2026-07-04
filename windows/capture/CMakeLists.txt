# Frame acquisition. Three backends, selected at run time.

set(IPD_CAPTURE_SOURCES
  src/frame_source.cpp
  src/synthetic_frame_source.cpp
)

if(IPD_HAVE_D3D11)
  list(APPEND IPD_CAPTURE_SOURCES
    src/d3d11_context.cpp
    src/duplication_frame_source.cpp
    src/iddcx_frame_source.cpp
  )
endif()

add_library(ipd_capture STATIC ${IPD_CAPTURE_SOURCES})

target_include_directories(ipd_capture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ipd_capture PUBLIC ipd_common)

if(IPD_HAVE_D3D11)
  target_compile_definitions(ipd_capture PUBLIC IPD_HAVE_D3D11)
  target_link_libraries(ipd_capture PUBLIC d3d11 dxgi)
endif()

ipd_set_target_warnings(ipd_capture)

add_library(ipd::capture ALIAS ipd_capture)
