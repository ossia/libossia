# Reconfigure the same tree so a cached feature result cannot hide a header change.
cmake_minimum_required(VERSION 3.25)
project(DrLibsSelection LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)

get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(OSSIA_3RDPARTY_FOLDER "${root}/3rdparty")
set(pinned "${OSSIA_3RDPARTY_FOLDER}/dr_libs")
set(CMAKE_INCLUDE_PATH "${CMAKE_CURRENT_BINARY_DIR}/system")
# Model the pre-0.14 header without requiring vendor history or a download.
file(WRITE "${CMAKE_INCLUDE_PATH}/dr_wav.h" "#include \"${pinned}/dr_wav.h\"\n")
if(PARTIAL)
  # Both entry points exist, but the label ABI lacks the required length field.
  file(WRITE "${CMAKE_INCLUDE_PATH}/dr_wav.h"
    "#define stringLength legacyLength\n#include \"${pinned}/dr_wav.h\"\n#undef stringLength\n")
elseif(NOT COMPATIBLE)
  file(APPEND "${CMAKE_INCLUDE_PATH}/dr_wav.h" "#undef DRWAV_WITH_METADATA\n")
endif()

option(OSSIA_USE_SYSTEM_dr_libs "Try the fixture system header" ON)
include("${root}/cmake/OssiaOptions.cmake")
include("${root}/cmake/deps/dr_libs.cmake")
set(expected "${pinned}")
if(COMPATIBLE AND NOT PARTIAL AND OSSIA_USE_SYSTEM_dr_libs)
  set(expected "${CMAKE_INCLUDE_PATH}")
endif()
get_target_property(actual dr_libs::dr_libs INTERFACE_INCLUDE_DIRECTORIES)
if(NOT DR_LIBS_INCLUDE_DIR STREQUAL expected OR NOT actual STREQUAL "$<BUILD_INTERFACE:${expected}>")
  message(FATAL_ERROR "Expected ${expected}, got ${DR_LIBS_INCLUDE_DIR} and ${actual}")
endif()

find_package(Catch2 3 QUIET)
if(TARGET Catch2::Catch2WithMain)
  enable_testing()
  add_executable(Consumer Consumer.cpp)
  target_link_libraries(Consumer PRIVATE dr_libs::dr_libs Catch2::Catch2WithMain)
  add_test(NAME DrLibsConsumer COMMAND Consumer)
endif()
