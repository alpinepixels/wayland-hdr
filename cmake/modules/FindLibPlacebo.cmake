# FindPlacebo
# -----------
# Finds the libplacebo library
#
# This will define the following target:
#
#   ${APP_NAME_LC}::LibPlacebo  - The libplacebo library

if(NOT TARGET ${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME})

include(cmake/scripts/common/ModuleHelpers.cmake)

set(${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC libplacebo)
set(${CMAKE_FIND_PACKAGE_NAME}_SEARCH_NAME libplacebo)
set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE_LC}_DISABLE_VERSION ON)

SETUP_BUILD_VARS()

SETUP_FIND_SPECS()

# Require libplacebo 7.403.0 or newer.
# An explicit root is authoritative and must never fall back
# to another installed libplacebo.
find_package(PkgConfig REQUIRED)

set(LIBPLACEBO_ROOT "" CACHE PATH
    "Explicit libplacebo installation prefix")

if(LIBPLACEBO_ROOT)
  get_filename_component(_lp_root "${LIBPLACEBO_ROOT}" ABSOLUTE)

  set(_lp_pc_dirs "")
  foreach(_suffix lib64/pkgconfig lib/pkgconfig share/pkgconfig)
    if(EXISTS "${_lp_root}/${_suffix}/libplacebo.pc")
      list(APPEND _lp_pc_dirs "${_lp_root}/${_suffix}")
    endif()
  endforeach()

  if(NOT _lp_pc_dirs)
    message(FATAL_ERROR
      "LIBPLACEBO_ROOT=${_lp_root} contains no libplacebo.pc")
  endif()

  # Distinct discovery cache and imported target per installation.
  # Switching roots cannot reuse another root's pkg-config result.
  string(SHA256 _lp_hash "${_lp_root}")
  string(SUBSTRING "${_lp_hash}" 0 16 _lp_hash)
  set(_lp_module "_kodi_libplacebo_${_lp_hash}")

  set(_saved_pc_path "$ENV{PKG_CONFIG_PATH}")
  set(_saved_pc_libdir "$ENV{PKG_CONFIG_LIBDIR}")

  execute_process(
    COMMAND "${PKG_CONFIG_EXECUTABLE}" --variable pc_path pkg-config
    OUTPUT_VARIABLE _lp_system_pc
    OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)

  string(JOIN ":" _lp_selected_pc ${_lp_pc_dirs})

  set(ENV{PKG_CONFIG_PATH} "")
  set(ENV{PKG_CONFIG_LIBDIR}
      "${_lp_selected_pc}:${_lp_system_pc}")

  pkg_check_modules(${_lp_module} REQUIRED IMPORTED_TARGET
                    "libplacebo>=7.403.0")

  set(ENV{PKG_CONFIG_PATH} "${_saved_pc_path}")
  set(ENV{PKG_CONFIG_LIBDIR} "${_saved_pc_libdir}")

  # Retain the variables consumed by Kodi's existing build logic.
  foreach(_field VERSION PREFIX LIBDIR INCLUDEDIR
                 LIBRARY_DIRS INCLUDE_DIRS LIBRARIES
                 LINK_LIBRARIES)
    set(libplacebo_${_field} "${${_lp_module}_${_field}}")
  endforeach()

  if(NOT libplacebo_PREFIX STREQUAL _lp_root)
    message(FATAL_ERROR
      "Requested libplacebo ${_lp_root}, discovered "
      "${libplacebo_PREFIX}")
  endif()

  set(_lp_target "PkgConfig::${_lp_module}")
else()
  pkg_check_modules(libplacebo REQUIRED IMPORTED_TARGET
                    "libplacebo>=7.403.0")
  set(_lp_target "PkgConfig::libplacebo")
endif()

if(TARGET ${_lp_target})
  # Publish the selected runtime directories across directory scopes.
  set_property(GLOBAL PROPERTY KODI_LIBPLACEBO_RUNTIME_LIBRARY_DIRS
               "${libplacebo_LIBRARY_DIRS}")
  add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME}
              ALIAS ${_lp_target})

  set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_COMPILE_DEFINITIONS HAVE_LIBPLACEBO)
  ADD_TARGET_COMPILE_DEFINITION()
endif()

endif()
