set(SOURCES TestVulkanLifetime.cpp
            TestVulkanPresentationState.cpp)

if(CORE_SYSTEM_NAME STREQUAL linux)
  list(APPEND SOURCES TestVulkanDeviceSelection.cpp TestVulkanInstance.cpp
                      TestVulkanQueueSelection.cpp)
  list(APPEND SOURCES TestVulkanDevice.cpp)
  list(APPEND SOURCES TestVulkanQueueAuthority.cpp)
  list(APPEND SOURCES TestVulkanCompletionAuthority.cpp)
  list(APPEND SOURCES TestVulkanCommandPool.cpp)
  list(APPEND SOURCES TestVulkanOwnedImage.cpp)
  list(APPEND SOURCES TestVulkanOffscreenTarget.cpp)
  list(APPEND SOURCES TestVulkanOffscreenDraw.cpp)
  list(APPEND SOURCES TestVulkanGuiTextureUpload.cpp)
  list(APPEND SOURCES TestVulkanGraphicsPipeline.cpp)
  list(APPEND SOURCES TestVulkanGuiGeometryBuffer.cpp TestVulkanGuiPipelineSet.cpp
       TestVulkanGuiOffscreenDraw.cpp TestVulkanGuiTextureSourceSnapshot.cpp
       TestVulkanGuiTextureResolver.cpp TestVulkanGuiWorkingTarget.cpp)
  list(APPEND SOURCES TestVulkanGuiTargetPool.cpp)
  list(APPEND SOURCES TestVulkanGuiLiveTextureAssociation.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboBackend.cpp)
list(APPEND SOURCES TestVulkanLibplaceboRenderTargetProvider.cpp)
list(APPEND SOURCES TestVulkanLibplaceboRenderExecution.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboProducerBundle.cpp)
  list(APPEND SOURCES TestVulkanCompletedVideoTarget.cpp)
  list(APPEND SOURCES TestVulkanCompletedVideoTargetPublication.cpp)
endif()

core_add_test_library(rendering_vulkan_test)
target_include_directories(rendering_vulkan_test PRIVATE ${FFMPEG_INCLUDE_DIRS})

if(CORE_SYSTEM_NAME STREQUAL linux AND ENABLE_STATIC_LIBS)
  find_library(WAYLAND_CLIENT_LIBRARY NAMES wayland-client REQUIRED)
  add_executable(vulkan-libplacebo-host-qualification
                 VulkanLibplaceboHostQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-libplacebo-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-libplacebo-host-qualification PRIVATE
                        ${APP_NAME_LC}::LibPlacebo
                        ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY}
                        ${VULKAN_LIBRARY})
  set_target_properties(vulkan-libplacebo-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  find_package(VAAPI REQUIRED)
  find_package(LibDRM REQUIRED)
  add_executable(vulkan-vaapi-dmabuf-host-qualification
                 VulkanVaapiDmaBufHostQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorState.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-vaapi-dmabuf-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-vaapi-dmabuf-host-qualification PRIVATE
                        ${APP_NAME_LC}::FFMPEG
                        ${APP_NAME_LC}::VAAPI
                        ${APP_NAME_LC}::LibDRM
                        ${APP_NAME_LC}::Fmt
                        ${APP_NAME_LC}::Spdlog
                        ${APP_NAME_LC}::LibPlacebo
                        ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY}
                        ${VULKAN_LIBRARY})
  set_target_properties(vulkan-vaapi-dmabuf-host-qualification PROPERTIES FOLDER "Build Utilities/tests")
endif()
