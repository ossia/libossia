cmake_minimum_required(VERSION 3.25...3.31)
project(ossia_install_consumer CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 QUIET COMPONENTS Core Gui Qml NetworkAuth Bluetooth Nfc SerialPort WebSockets)
find_package(ossia CONFIG REQUIRED)
find_package(Threads REQUIRED)

get_target_property(_defs ossia::ossia INTERFACE_COMPILE_DEFINITIONS)
if(_defs MATCHES "BOOST_ALL_NO_LIB")
  message(FATAL_ERROR "ossia::ossia imposes BOOST_ALL_NO_LIB on its consumers")
endif()

set(_inc "${ossia_DIR}/../../../include")
file(GLOB _headers RELATIVE "${_inc}"
  "${_inc}/ossia/network/sockets/*.hpp"
  "${_inc}/ossia/network/oscquery/*.hpp"
  "${_inc}/ossia/network/http/*.hpp"
  "${_inc}/ossia/protocols/oscquery/*.hpp"
  "${_inc}/ossia/protocols/osc/*.hpp"
  "${_inc}/ossia/network/common/websocket_log_sink.hpp"
  "${_inc}/ossia/detail/base64.hpp"
)
list(FILTER _headers EXCLUDE REGEX "websocket_client_emscripten|/socketio/")
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(FILTER _headers EXCLUDE REGEX "can_socket")
endif()

set(_tus)
foreach(_h ${_headers})
  string(MAKE_C_IDENTIFIER "${_h}" _id)
  set(_tu "${CMAKE_CURRENT_BINARY_DIR}/hdr/${_id}.cpp")
  file(CONFIGURE OUTPUT "${_tu}" CONTENT "#include <${_h}>\n")
  list(APPEND _tus "${_tu}")
endforeach()

add_executable(consumer consumer.cpp ${_tus})
target_link_libraries(consumer PRIVATE ossia::ossia Threads::Threads)
