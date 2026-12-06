if(TARGET ossia_hidapi)
  return()
endif()

ossia_use_system(use_sys hidapi)
if(use_sys)
  find_package(hidapi CONFIG)
  if(TARGET hidapi::hidraw)
    add_library(ossia_hidapi INTERFACE)
    target_link_libraries(ossia_hidapi INTERFACE hidapi::hidraw)
  elseif(TARGET hidapi::hidapi)
    add_library(ossia_hidapi INTERFACE)
    target_link_libraries(ossia_hidapi INTERFACE hidapi::hidapi)
  endif()
endif()

if(TARGET ossia_hidapi)
  return()
endif()

set(_hidapi_dir "${OSSIA_3RDPARTY_FOLDER}/hidapi")
if(NOT EXISTS "${_hidapi_dir}/hidapi/hidapi.h")
  return()
endif()

if(APPLE AND NOT IOS)
  set(_hidapi_sources "${_hidapi_dir}/mac/hid.c")
  set(_hidapi_platform_dir "${_hidapi_dir}/mac")
elseif(WIN32)
  set(_hidapi_sources
    "${_hidapi_dir}/windows/hid.c"
    "${_hidapi_dir}/windows/hidapi_descriptor_reconstruct.c")
  set(_hidapi_platform_dir "${_hidapi_dir}/windows")
elseif(CMAKE_SYSTEM_NAME MATCHES "Linux" AND NOT ANDROID)
  set(_hidapi_sources "${_hidapi_dir}/linux/hid.c")
  set(_hidapi_platform_dir "${_hidapi_dir}/linux")
else()
  return()
endif()

add_library(ossia_hidapi STATIC ${_hidapi_sources})
set_target_properties(ossia_hidapi PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  C_VISIBILITY_PRESET hidden
  UNITY_BUILD OFF)
target_include_directories(ossia_hidapi
  PUBLIC
    "$<BUILD_INTERFACE:${_hidapi_dir}/hidapi>"
    "$<BUILD_INTERFACE:${_hidapi_platform_dir}>")

if(APPLE)
  target_link_libraries(ossia_hidapi PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(CMAKE_SYSTEM_NAME MATCHES "Linux")
  find_package(Threads REQUIRED)
  target_link_libraries(ossia_hidapi PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
endif()
