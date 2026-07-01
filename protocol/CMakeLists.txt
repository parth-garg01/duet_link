# Wire protocol shared by the Windows host and, mirrored in Swift, by the iPad
# client. Portable C++ only: no Windows headers, so the protocol and its tests
# build and run anywhere.

add_library(ipd_protocol STATIC
  src/messages.cpp
  src/media_packet.cpp
  src/crypto.cpp
)

target_include_directories(ipd_protocol PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

ipd_set_target_warnings(ipd_protocol)

add_library(ipd::protocol ALIAS ipd_protocol)
