set(SOURCES VulkanLifetime.cpp
            VulkanCompletionAuthority.cpp
            VulkanCommandPool.cpp
            VulkanOwnedImage.cpp
            VulkanImageLayout.cpp
            VulkanOffscreenTarget.cpp
            VulkanGuiTextureResource.cpp
            VulkanGuiTextureUpload.cpp
            VulkanGuiSamplerBank.cpp
            VulkanGuiDescriptorPool.cpp
            VulkanGuiTextureBinding.cpp
            VulkanGuiTextureSourceSnapshot.cpp
            VulkanGuiLiveTextureAssociation.cpp
            VulkanGuiDrawRecorder.cpp
            VulkanGuiFrameExecutor.cpp
            VulkanGuiTargetPool.cpp
            VulkanGuiConsumer.cpp
            VulkanGuiTextureResolver.cpp
            VulkanGuiGeometryBuffer.cpp
            VulkanGuiPipelineSet.cpp
            VulkanGuiOffscreenDraw.cpp
            VulkanOffscreenDraw.cpp
            VulkanGraphicsPipeline.cpp
            VulkanLibplaceboBackend.cpp
            VulkanLibplaceboRenderTargetProvider.cpp
            VulkanQueueAuthority.cpp
            VulkanPresentationState.cpp)

set(HEADERS VulkanDevice.h
            VulkanCompletionAuthority.h
            VulkanCommandPool.h
            VulkanOwnedImage.h
            VulkanImageLayout.h
            VulkanOffscreenTarget.h
            VulkanGuiTextureResource.h
            VulkanGuiTextureUpload.h
            VulkanGuiSamplerBank.h
            VulkanGuiDescriptorPool.h
            VulkanGuiTextureBinding.h
            VulkanGuiTextureBindingLease.h
            VulkanGuiTextureSourceSnapshot.h
            VulkanGuiLiveTextureAssociation.h
            VulkanGuiDrawRecorder.h
            VulkanGuiFrameExecutor.h
            VulkanGuiTargetPool.h
            VulkanGuiConsumer.h
            VulkanGuiTextureResolver.h
            VulkanGuiGeometryBuffer.h
            VulkanGuiPipelineSet.h
            VulkanGuiOffscreenDraw.h
            VulkanOffscreenDraw.h
            VulkanGraphicsPipeline.h
            VulkanLibplaceboBackend.h
            VulkanLibplaceboRenderTargetProvider.h
            VulkanQueueAuthority.h
            VulkanQueueSelection.h
            VulkanDeviceSelection.h
            VulkanInstance.h
            VulkanLifetime.h
            VulkanPresentationState.h
            VulkanGuiWorkingTargetContract.h
            VulkanGuiShaderSet.h)

list(APPEND SOURCES VulkanCompletedVideoTargetPublication.cpp)
list(APPEND SOURCES VulkanLibplaceboProducerBundle.cpp)
list(APPEND HEADERS VulkanCompletedVideoTarget.h VulkanCompletedVideoTargetPublication.h
                    VulkanLibplaceboProducerBundle.h)

core_add_library(rendering_vulkan)

if(CORE_SYSTEM_NAME STREQUAL linux)
  find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
  set(VULKAN_GUI_SHADER_CHECK_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-gui-shaders)
  set(VULKAN_GUI_SHADER_CHECK_OUTPUTS
      ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.vert.spv
      ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.frag.spv)
  add_custom_command(
    OUTPUT ${VULKAN_GUI_SHADER_CHECK_OUTPUTS}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${VULKAN_GUI_SHADER_CHECK_DIR}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.vert
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.frag
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.vert
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.frag
    VERBATIM)
  add_custom_target(vulkan_gui_shader_assets DEPENDS ${VULKAN_GUI_SHADER_CHECK_OUTPUTS})
  add_custom_command(
    TARGET vulkan_gui_shader_assets POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E compare_files
            ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.vert.spv
    COMMAND ${CMAKE_COMMAND} -E compare_files
            ${VULKAN_GUI_SHADER_CHECK_DIR}/vulkan_gui_textured.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured.frag.spv)
  add_dependencies(rendering_vulkan vulkan_gui_shader_assets)
endif()

if(CORE_SYSTEM_NAME STREQUAL linux)
  target_sources(${CORE_LIBRARY} PRIVATE VulkanDevice.cpp VulkanDeviceSelection.cpp
                                         VulkanInstance.cpp VulkanQueueSelection.cpp)
  find_library(VULKAN_LIBRARY vulkan REQUIRED)
  target_link_libraries(${CORE_LIBRARY} PRIVATE ${VULKAN_LIBRARY})
endif()
