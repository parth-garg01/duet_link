# Unit test suites.
#
# Each suite is an independent executable registered with CTest, so a failure
# names the area that broke instead of a single monolithic test binary.

function(ipd_add_test_suite name)
  cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
  add_executable(${name} ${ARG_SOURCES})
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE ${ARG_LIBS})
  ipd_set_target_warnings(${name})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES TIMEOUT 180)
endfunction()

ipd_add_test_suite(test_protocol
  SOURCES test_protocol.cpp
  LIBS ipd_protocol
)

if(WIN32)
  ipd_add_test_suite(test_common
    SOURCES test_common.cpp
    LIBS ipd_common
  )

  ipd_add_test_suite(test_session
    SOURCES test_session.cpp
    LIBS ipd_controller_lib
  )

  ipd_add_test_suite(test_transport
    SOURCES test_transport.cpp
    LIBS ipd_transport
  )

  ipd_add_test_suite(test_pipeline
    SOURCES test_pipeline.cpp
    LIBS ipd_capture ipd_encoder
  )
endif()
