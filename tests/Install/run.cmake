file(REMOVE_RECURSE "${WORK_DIR}")
set(_prefix "${WORK_DIR}/prefix")

execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${OSSIA_BINARY_DIR}" --prefix "${_prefix}" --config "${CONFIG}"
  RESULT_VARIABLE _res OUTPUT_QUIET)
if(_res)
  message(FATAL_ERROR "install failed: ${_res}")
endif()

file(GLOB_RECURSE _installed RELATIVE "${_prefix}/include" "${_prefix}/include/ossia/*")
set(_missing)
foreach(_h ${_installed})
  file(STRINGS "${_prefix}/include/${_h}" _lines REGEX "^[ \t]*#[ \t]*include[ \t]*<ossia/[^>]+>")
  foreach(_l ${_lines})
    string(REGEX REPLACE "^[ \t]*#[ \t]*include[ \t]*<(ossia/[^>]+)>.*$" "\\1" _inc "${_l}")
    if(NOT EXISTS "${_prefix}/include/${_inc}")
      list(APPEND _missing "${_h} -> ${_inc}")
    endif()
  endforeach()
endforeach()
if(_missing)
  list(JOIN _missing "\n  " _txt)
  message(FATAL_ERROR "installed headers include headers that are not installed:\n  ${_txt}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -S "${CONSUMER_SOURCE_DIR}" -B "${WORK_DIR}/build"
          -G "${GENERATOR}"
          "-DCMAKE_PREFIX_PATH=${_prefix}"
          "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}"
          "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}"
          "-DCMAKE_EXE_LINKER_FLAGS=${EXE_LINKER_FLAGS}"
          "-DCMAKE_BUILD_TYPE=${CONFIG}"
  RESULT_VARIABLE _res)
if(_res)
  message(FATAL_ERROR "consumer configure failed: ${_res}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" --build "${WORK_DIR}/build" --config "${CONFIG}"
  RESULT_VARIABLE _res)
if(_res)
  message(FATAL_ERROR "consumer build failed: ${_res}")
endif()
