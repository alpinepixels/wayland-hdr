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

# libplacebo uses the pkg-config imported target.
# Enforce the minimum version through pkg-config directly.
find_package(PkgConfig REQUIRED)
pkg_check_modules(libplacebo REQUIRED IMPORTED_TARGET
                  "libplacebo>=7.387.0")

if(TARGET PkgConfig::libplacebo)
  add_library(${APP_NAME_LC}::${CMAKE_FIND_PACKAGE_NAME} ALIAS PkgConfig::libplacebo)

  set(${${CMAKE_FIND_PACKAGE_NAME}_MODULE}_COMPILE_DEFINITIONS HAVE_LIBPLACEBO)
  ADD_TARGET_COMPILE_DEFINITION()
endif()

endif()
