set(tftp_tests protocol_tests)
if(NOT WIN32)
  list(APPEND tftp_tests filesystem_tests)
endif()

foreach(name IN LISTS tftp_tests)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE tftp_core)
  add_test(NAME ${name} COMMAND ${name})
endforeach()

if(NOT WIN32)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME session_teardown
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/session-teardown.py)
    add_test(NAME partial_ack_135
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/partial-ack.py)
  endif()
endif()

if(NOT WIN32 AND Python3_Interpreter_FOUND)
  set_tests_properties(partial_ack_135 session_teardown PROPERTIES
    ENVIRONMENT "TFTP_TEST_SERVER=$<TARGET_FILE:tftp-server>")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND Python3_Interpreter_FOUND)
  add_library(send_congestion SHARED send-congestion.c)
  target_link_libraries(send_congestion PRIVATE dl)
  add_test(NAME deferred_send_and_partial_ack
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/partial-ack.py
            $<TARGET_FILE:send_congestion>)
  set_tests_properties(deferred_send_and_partial_ack PROPERTIES
    ENVIRONMENT "TFTP_TEST_SERVER=$<TARGET_FILE:tftp-server>")
endif()

if(NOT WIN32 AND Python3_Interpreter_FOUND)
  add_test(NAME upload_first_block
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/upload.py)
  set_tests_properties(upload_first_block PROPERTIES
    ENVIRONMENT "TFTP_TEST_SERVER=$<TARGET_FILE:tftp-server>")
endif()
