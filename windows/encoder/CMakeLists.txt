# Video encoding. Hardware H.264 through Media Foundation where available.

set(IPD_ENCODER_SOURCES src/encoder.cpp)

if(IPD_HAVE_MEDIA_FOUNDATION AND IPD_HAVE_D3D11)
  list(APPEND IPD_ENCODER_SOURCES src/mf_h264_encoder.cpp)
endif()

add_library(ipd_encoder STATIC ${IPD_ENCODER_SOURCES})

target_include_directories(ipd_encoder PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ipd_encoder PUBLIC ipd_capture ipd_common ipd_protocol)

if(IPD_HAVE_MEDIA_FOUNDATION AND IPD_HAVE_D3D11)
  target_compile_definitions(ipd_encoder PUBLIC IPD_HAVE_MEDIA_FOUNDATION)
  target_link_libraries(ipd_encoder PUBLIC mfplat mfuuid mfreadwrite ole32 oleaut32 strmiids)
endif()

ipd_set_target_warnings(ipd_encoder)

add_library(ipd::encoder ALIAS ipd_encoder)
