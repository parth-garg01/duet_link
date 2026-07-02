# Sockets, control message framing, media datagram transport, mDNS discovery.

add_library(ipd_transport STATIC
  src/socket.cpp
  src/control_channel.cpp
  src/media_sender.cpp
  src/mdns_responder.cpp
)

target_include_directories(ipd_transport PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(ipd_transport PUBLIC ipd_common ipd_protocol)

if(WIN32)
  target_link_libraries(ipd_transport PUBLIC ws2_32)
endif()

ipd_set_target_warnings(ipd_transport)

add_library(ipd::transport ALIAS ipd_transport)
