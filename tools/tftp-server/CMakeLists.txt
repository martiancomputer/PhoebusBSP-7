# CMakeLists.txt -- tftp-server v1.0
#
# Targets:
#   tftp_core    static library: protocol, session, filesystem, logging, platform
#   tftp-server  the server executable; ALWAYS emitted at
#                tools/tftp-server/tftp-server (POSIX) / tftp-server.exe (Windows),
#                not in a nested build or script wrapper.
#   test targets under tests/ (see tests/CMakeLists.txt)

cmake_minimum_required(VERSION 3.16)
project(tftp-server LANGUAGES C VERSION 1.0.0)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF) # no GNU extensions in core code

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# --- warnings ---------------------------------------------------------------
if(MSVC)
  add_compile_options(/W4 /permissive-)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
  add_compile_options(-Wall -Wextra -Wconversion -Wshadow)
endif()

# --- platform definitions ---------------------------------------------------
if(WIN32)
  add_compile_definitions(_WIN32_WINNT=0x0601)
else()
  add_compile_definitions(_FILE_OFFSET_BITS=64 _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
endif()

# --- core library -----------------------------------------------------------
add_library(tftp_core STATIC
  src/protocol.c
  src/session.c
  src/filesystem.c
  src/logging.c
  src/platform.c
)
target_include_directories(tftp_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(WIN32)
  target_link_libraries(tftp_core PUBLIC ws2_32 iphlpapi)
endif()

# --- server executable ------------------------------------------------------
add_executable(tftp-server src/main.c)
target_link_libraries(tftp-server PRIVATE tftp_core)

# Emit the binary directly into the source tree as the spec requires:
#   tools/tftp-server/tftp-server        (POSIX)
#   tools/tftp-server/tftp-server.exe    (Windows)
# Set both the generic directory and every per-config variant so multi-config
# generators (Visual Studio, Ninja multi-config) do not push it into
# Debug/ Release/ subdirectories.
set(TFTP_RUNTIME_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE PATH "Server binary output directory")
set_target_properties(tftp-server PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${TFTP_RUNTIME_DIR}
  RUNTIME_OUTPUT_DIRECTORY_DEBUG ${TFTP_RUNTIME_DIR}
  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${TFTP_RUNTIME_DIR}
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${TFTP_RUNTIME_DIR}
  RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL ${TFTP_RUNTIME_DIR}
)

# --- tests ------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
