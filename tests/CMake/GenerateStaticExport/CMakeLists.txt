# Configured on its own by the ossia_generate_static_export test: the macros
# GenerateStaticExport gives to the users of a library on Windows. WIN32 is set
# by hand, so that this is checked on every host.
cmake_minimum_required(VERSION 3.13)
project(ossia_generate_static_export_test NONE)

set(WIN32 1)
list(APPEND CMAKE_MODULE_PATH "${OSSIA_CMAKE_DIR}")
include(GenerateStaticExport)

set(_wrong)

# <target> <type> <expected export> <expected import> [generate_export_header options]
function(check_macros target type export import)
  add_library(${target} ${type} IMPORTED)
  set(_header "${CMAKE_CURRENT_BINARY_DIR}/${target}_export.h")
  generate_export_header(${target} ${ARGN} EXPORT_FILE_NAME "${_header}")
  file(READ "${_header}" _content)

  string(REGEX MATCH "We are building this library \\*/[ \r\n]*#[ ]*define [A-Z_]+_EXPORT([^\r\n]*)" _ "${_content}")
  string(STRIP "${CMAKE_MATCH_1}" _export)
  string(REGEX MATCH "We are using this library \\*/[ \r\n]*#[ ]*define [A-Z_]+_EXPORT([^\r\n]*)" _ "${_content}")
  string(STRIP "${CMAKE_MATCH_1}" _import)

  if(NOT _export STREQUAL export OR NOT _import STREQUAL import)
    string(JOIN " " _kind ${type} ${ARGN})
    set(_wrong ${_wrong}
      "${target} (${_kind}): '${_export}' / '${_import}', expected '${export}' / '${import}'"
      PARENT_SCOPE)
  endif()
endfunction()

set(_exp "__declspec(dllexport)")
set(_imp "__declspec(dllimport)")

# A DLL: its users import it, or its data (static members, staticMetaObject)
# does not resolve with the MSVC ABI.
check_macros(dll SHARED "${_exp}" "${_imp}")
check_macros(module MODULE "${_exp}" "${_imp}")
check_macros(dll_always SHARED "${_exp}" "${_imp}" ALWAYS_EXPORT)

# A static library: nothing, unless it is exported from the executable it is
# linked into; its users there must not import it, unless asked to.
check_macros(lib STATIC "" "")
check_macros(lib_exported STATIC "${_exp}" "" ALWAYS_EXPORT)
check_macros(lib_exported_imported STATIC "${_exp}" "${_imp}" ALWAYS_EXPORT DLLIMPORT)

if(_wrong)
  list(JOIN _wrong "\n  " _msg)
  message(FATAL_ERROR "GenerateStaticExport, export / import macros:\n  ${_msg}")
endif()
message(STATUS "GenerateStaticExport: export / import macros as expected")
