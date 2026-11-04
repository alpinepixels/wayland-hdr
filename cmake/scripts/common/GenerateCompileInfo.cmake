include(${CORE_SOURCE_DIR}/cmake/scripts/common/Macros.cmake)

core_find_versions()

# The Linux Wayland Vulkan window system is a renderer-specific factory alias. Keep
# it in the early command-line selector list only when this build includes Linux
# Wayland; it is not a CORE_PLATFORM_NAME port of its own.
set(HAS_WAYLAND_VULKAN_WINDOW_SYSTEM 0)
if(CORE_SYSTEM_NAME STREQUAL "linux")
  string(REPLACE " " ";" _core_platforms "${CORE_PLATFORM_NAME_LC}")
  if("wayland" IN_LIST _core_platforms)
    set(HAS_WAYLAND_VULKAN_WINDOW_SYSTEM 1)
  endif()
endif()

# configure_file without dependency tracking
# configure_file would register additional file dependencies that interfere
# with the ones from add_custom_command (and the generation would happen twice)
function(generate_versioned_file _SRC _DEST)
  file(READ ${CORE_SOURCE_DIR}/${_SRC} file_content)
  string(CONFIGURE "${file_content}" file_content @ONLY)
  file(WRITE ${CMAKE_BINARY_DIR}/${_DEST} "${file_content}")
endfunction()

generate_versioned_file(xbmc/CompileInfo.cpp.in ${CORE_BUILD_DIR}/xbmc/CompileInfo.cpp)
