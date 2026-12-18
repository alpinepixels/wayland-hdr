set(SOURCES VulkanLifetime.cpp
            VulkanNativeOutputPolicy.cpp
            VulkanCompletionAuthority.cpp
            VulkanDeferredRetirement.cpp
            VulkanCommandPool.cpp
            VulkanCompositionPrimitive.cpp
            VulkanOwnedImage.cpp
            VulkanImageLayout.cpp
            VulkanOffscreenTarget.cpp
            VulkanOutputTargetPool.cpp
            VulkanGuiTextureResource.cpp
            VulkanGuiTextureUpload.cpp
            VulkanGuiResourceRetirement.cpp
            VulkanGuiSamplerBank.cpp
            VulkanGuiDescriptorPool.cpp
            VulkanGuiTextureBinding.cpp
            VulkanGuiTexturePendingDependencyLease.cpp
            VulkanGuiTextureSourceSnapshot.cpp
            VulkanGuiLiveTextureAssociation.cpp
            VulkanGuiDrawRecorder.cpp
            VulkanGuiFrameExecutor.cpp
            VulkanGuiTargetPool.cpp
            VulkanGuiConsumer.cpp
            VulkanGuiTextureResolver.cpp
  VulkanGuiGeometryBuffer.cpp
  VulkanGuiGeometryArena.cpp
            VulkanGuiPipelineSet.cpp
            VulkanGuiOffscreenDraw.cpp
            VulkanOffscreenDraw.cpp
            VulkanGraphicsPipeline.cpp
            VulkanLibplaceboBackend.cpp
            VulkanLibplaceboSubmitTrace.cpp
            VulkanLibplaceboRenderTargetProvider.cpp
            VulkanQueueAuthority.cpp
            VulkanBackendLease.cpp
            VulkanPresentationState.cpp)
list(APPEND SOURCES decode/VulkanDecodeCapability.cpp decode/VulkanDecodeBridge.cpp
                    decode/VulkanDecodeQualification.cpp decode/VulkanDecodedPicture.cpp)
list(APPEND SOURCES CRenderSystemVulkan.cpp VulkanRuntimeBundle.cpp VulkanRuntimeGenerationState.cpp
                    VulkanRuntimeGenerationController.cpp
                    VulkanRuntimeExecutionAuthority.cpp
                    VulkanGuiFrameBridge.cpp
                    VulkanRuntimeFrameCoordinator.cpp
                    VulkanRuntimeFoundation.cpp wayland/VulkanRuntimeWaylandTarget.cpp
                    VulkanRuntimeGuiGraph.cpp VulkanRuntimeVideoGraph.cpp
                    VulkanRuntimeCompositionGraph.cpp)
list(APPEND SOURCES VulkanNativeRuntimeBuilder.cpp)
list(APPEND SOURCES ${CMAKE_SOURCE_DIR}/xbmc/windowing/wayland/WinSystemWaylandVulkan.cpp)
list(APPEND SOURCES ${CMAKE_SOURCE_DIR}/xbmc/windowing/wayland/WinSystemWaylandVulkanPresentDiagnostics.cpp)
list(APPEND SOURCES VulkanVideoRenderer.cpp)
list(APPEND SOURCES VulkanColorOperations.cpp)
list(APPEND SOURCES VulkanRuntimeSdrOutputGraph.cpp)
list(APPEND SOURCES VulkanRuntimePresentationGraph.cpp)
list(APPEND SOURCES VulkanDescriptorSetRecycler.cpp)
list(APPEND SOURCES VulkanCompletedSdrOutput.cpp)
list(APPEND SOURCES VulkanRuntimePqOutputGraph.cpp)
list(APPEND SOURCES VulkanRuntimePqPresentationGraph.cpp)
list(APPEND SOURCES VulkanFusedOutputPipeline.cpp VulkanFusedOutputPrimitive.cpp
                    VulkanFusedOutputExecutor.cpp)

set(HEADERS VulkanDevice.h
            VulkanNativeOutputPolicy.h
            VulkanCompletionAuthority.h
            VulkanDeferredRetirement.h
            VulkanGuiResourceRetirement.h
            VulkanCommandPool.h
            VulkanOwnedImage.h
            VulkanImageLayout.h
            VulkanOffscreenTarget.h
            VulkanOutputTargetPool.h
            VulkanGuiTextureResource.h
            VulkanGuiTextureUpload.h
            VulkanGuiSamplerBank.h
            VulkanGuiDescriptorPool.h
            VulkanGuiTextureBinding.h
            VulkanGuiTextureBindingLease.h
            VulkanGuiTexturePendingDependencyLease.h
            VulkanGuiTextureSourceSnapshot.h
            VulkanGuiLiveTextureAssociation.h
            VulkanGuiDrawRecorder.h
            VulkanGuiFrameExecutor.h
            VulkanGuiTargetPool.h
            VulkanGuiConsumer.h
            VulkanGuiPixelProbe.h
            VulkanGuiTextureResolver.h
  VulkanGuiGeometryBuffer.h
  VulkanGuiGeometryArena.h
            VulkanGuiPipelineSet.h
            VulkanGuiOffscreenDraw.h
            VulkanOffscreenDraw.h
            VulkanGraphicsPipeline.h
            VulkanLibplaceboBackend.h
            VulkanLibplaceboSubmitTrace.h
            VulkanLibplaceboRenderTargetProvider.h
            VulkanQueueAuthority.h
            VulkanBackendLease.h
            VulkanQueueSelection.h
            VulkanDeviceSelection.h
            VulkanInstance.h
            VulkanLifetime.h
            VulkanPresentationState.h
            CRenderSystemVulkan.h VulkanRuntimeBundle.h VulkanRuntimeGenerationState.h
            VulkanRuntimeGenerationController.h
            VulkanRuntimeFoundation.h
            VulkanRuntimeFrameCoordinator.h
            wayland/VulkanRuntimeWaylandTarget.h VulkanRuntimeGuiGraph.h VulkanRuntimeVideoGraph.h
            VulkanRuntimeCompositionGraph.h VulkanGuiFrameBridge.h
            VulkanNativeRuntimeBuilder.h
            VulkanVideoRenderer.h
            VulkanRuntimeSdrOutputGraph.h
            VulkanRuntimePresentationGraph.h
            wayland/VulkanWaylandSurfaceOwner.h
            VulkanWaylandSwapchain.h
            VulkanGuiWorkingTargetContract.h
            VulkanCompositionColor.h
            VulkanCompositionPrimitive.h
            VulkanVideoDiagnosticMode.h
            VulkanDescriptorNativeApi.h
            VulkanCompositionPipeline.h
            VulkanDescriptorSetRecycler.h
            VulkanCompositionFrameExecutor.h
            VulkanOutputTransformContract.h
            VulkanOutputNumericalPolicy.h
            wayland/VulkanWaylandOutputRealization.h
            VulkanWaylandSurfaceFacts.h
            VulkanWaylandFrameLifecycle.h
            VulkanWaylandPresentationExecutor.h
            VulkanPqWaylandPresentationExecutor.h
            wayland/VulkanWaylandPresentationFormat.h
            VulkanWaylandPresentationTarget.h
            VulkanSdrWaylandPresentationCoordinator.h
            VulkanGuiShaderSet.h)
list(APPEND HEADERS VulkanSdrOutputPipeline.h)
list(APPEND HEADERS VulkanPqOutputPipeline.h)
list(APPEND HEADERS VulkanColorOperations.h)
list(APPEND HEADERS VulkanPqOutputExecutor.h VulkanCompletedPqOutput.h VulkanPqOutputSourceBinding.h)
list(APPEND HEADERS VulkanRuntimePqOutputGraph.h
                    VulkanRuntimePqOutputContract.h VulkanRuntimePqPresentationGraph.h)
list(APPEND HEADERS VulkanRuntimeSdrOutputDescriptor.h)
list(APPEND HEADERS decode/VulkanDecodeBackend.h decode/VulkanDecodeCapability.h
                    decode/VulkanDecodeBridge.h decode/VulkanDecodeQualification.h
                    decode/VulkanDecodedPicture.h)
list(APPEND HEADERS VulkanCompletedSdrOutput.h)
list(APPEND HEADERS VulkanSdrOutputExecutor.h)
list(APPEND HEADERS VulkanFusedOutputPipeline.h VulkanFusedOutputPrimitive.h
                    VulkanFusedOutputExecutor.h)

list(APPEND SOURCES VulkanCompositionPipeline.cpp)
list(APPEND SOURCES VulkanOutputTransformContract.cpp)
list(APPEND SOURCES VulkanOutputNumericalPolicy.cpp)
list(APPEND SOURCES wayland/VulkanWaylandOutputRealization.cpp)
list(APPEND SOURCES VulkanWaylandSurfaceFacts.cpp)
list(APPEND SOURCES wayland/VulkanWaylandSurfaceOwner.cpp VulkanWaylandSwapchain.cpp)
list(APPEND SOURCES VulkanWaylandFrameLifecycle.cpp VulkanWaylandPresentationExecutor.cpp
                    VulkanPqWaylandPresentationExecutor.cpp)
list(APPEND SOURCES VulkanWaylandPresentationTarget.cpp)
list(APPEND SOURCES VulkanSdrWaylandPresentationCoordinator.cpp)
list(APPEND SOURCES VulkanCompletedVideoTargetPublication.cpp)
list(APPEND SOURCES VulkanLibplaceboProducerBundle.cpp)
list(APPEND HEADERS VulkanCompletedVideoTarget.h VulkanCompletedVideoTargetPublication.h
                    VulkanLibplaceboProducerBundle.h VulkanRuntimeVideoGraphProvider.h
                    VulkanOperationOrderGate.h)

if(ENABLE_VULKAN_QUALIFICATION)
  list(APPEND SOURCES VulkanGuiPixelProbe.cpp)
endif()

core_add_library(rendering_vulkan)

if(CORE_SYSTEM_NAME STREQUAL linux)
  find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)
  set(VULKAN_GUI_SHADER_CHECK_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-gui-shaders)
  set(VULKAN_COMPOSITION_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-composition-shaders)
  set(VULKAN_COMPOSITION_SHADER_HEADER ${VULKAN_COMPOSITION_SHADER_DIR}/VulkanCompositionShaderSet.h)
  # The diffuse (mask) GUI shader pair is generated with the composition set so
  # every target that already depends on vulkan_composition_shader_assets and
  # includes this directory (including the host qualifications that compile
  # VulkanGuiPipelineSet.cpp directly) receives it without a new edge.
  set(VULKAN_GUI_DIFFUSE_SHADER_HEADER ${VULKAN_COMPOSITION_SHADER_DIR}/VulkanGuiDiffuseShaderSet.h)
  add_custom_command(
    OUTPUT ${VULKAN_COMPOSITION_SHADER_HEADER} ${VULKAN_GUI_DIFFUSE_SHADER_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${VULKAN_COMPOSITION_SHADER_DIR}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_composition.vert
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_composition.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.frag.spv
            -DOUTPUT=${VULKAN_COMPOSITION_SHADER_HEADER}
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_textured_diffuse.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured_diffuse.vert
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_textured_diffuse.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured_diffuse.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_textured_diffuse.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_textured_diffuse.frag.spv
            -DOUTPUT=${VULKAN_GUI_DIFFUSE_SHADER_HEADER}
            -DNAME=VulkanGuiDiffuseShaderSet
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_composition.vert
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_composition.frag
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured_diffuse.vert
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_textured_diffuse.frag
            ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    VERBATIM)
  add_custom_target(vulkan_composition_shader_assets DEPENDS ${VULKAN_COMPOSITION_SHADER_HEADER})
  add_dependencies(rendering_vulkan vulkan_composition_shader_assets)
  target_include_directories(${CORE_LIBRARY} PRIVATE ${VULKAN_COMPOSITION_SHADER_DIR})
  set(VULKAN_GUI_ONLY_COMPOSITION_SHADER_HEADER ${VULKAN_COMPOSITION_SHADER_DIR}/GuiOnlyCompositionShaderSet.h)
  add_custom_command(
    OUTPUT ${VULKAN_GUI_ONLY_COMPOSITION_SHADER_HEADER}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_only_composition.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_only_composition.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_gui_only_composition.frag.spv
            -DOUTPUT=${VULKAN_GUI_ONLY_COMPOSITION_SHADER_HEADER}
            -DNAME=GuiOnlyCompositionShaderSet
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_gui_only_composition.frag
            ${VULKAN_COMPOSITION_SHADER_HEADER}
            ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    VERBATIM)
  add_custom_target(vulkan_gui_only_composition_shader_assets DEPENDS ${VULKAN_GUI_ONLY_COMPOSITION_SHADER_HEADER})
  add_dependencies(rendering_vulkan vulkan_gui_only_composition_shader_assets)
  set(VULKAN_VIDEO_ONLY_COMPOSITION_SHADER_HEADER ${VULKAN_COMPOSITION_SHADER_DIR}/VideoOnlyCompositionShaderSet.h)
  add_custom_command(
    OUTPUT ${VULKAN_VIDEO_ONLY_COMPOSITION_SHADER_HEADER}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_video_only_composition.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_video_only_composition.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_composition.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_COMPOSITION_SHADER_DIR}/vulkan_video_only_composition.frag.spv
            -DOUTPUT=${VULKAN_VIDEO_ONLY_COMPOSITION_SHADER_HEADER}
            -DNAME=VideoOnlyCompositionShaderSet
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_video_only_composition.frag
            ${VULKAN_COMPOSITION_SHADER_HEADER}
            ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    VERBATIM)
  add_custom_target(vulkan_video_only_composition_shader_assets DEPENDS ${VULKAN_VIDEO_ONLY_COMPOSITION_SHADER_HEADER})
  add_dependencies(rendering_vulkan vulkan_video_only_composition_shader_assets)
  target_include_directories(${CORE_LIBRARY} PRIVATE ${VULKAN_COMPOSITION_SHADER_DIR})
  set(VULKAN_SDR_OUTPUT_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-sdr-output-shaders)
  set(VULKAN_SDR_OUTPUT_SHADER_HEADER ${VULKAN_SDR_OUTPUT_SHADER_DIR}/VulkanSdrOutputShaderSet.h)
  add_custom_command(
    OUTPUT ${VULKAN_SDR_OUTPUT_SHADER_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${VULKAN_SDR_OUTPUT_SHADER_DIR}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_SDR_OUTPUT_SHADER_DIR}/vulkan_sdr_output.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.vert
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_SDR_OUTPUT_SHADER_DIR}/vulkan_sdr_output.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_SDR_OUTPUT_SHADER_DIR}/vulkan_sdr_output.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_SDR_OUTPUT_SHADER_DIR}/vulkan_sdr_output.frag.spv
            -DOUTPUT=${VULKAN_SDR_OUTPUT_SHADER_HEADER}
            -DNAME=VulkanSdrOutputShaderSet
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.vert
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.frag
            ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    VERBATIM)
  add_custom_target(vulkan_sdr_output_shader_assets DEPENDS ${VULKAN_SDR_OUTPUT_SHADER_HEADER})
  add_dependencies(rendering_vulkan vulkan_sdr_output_shader_assets)
  target_include_directories(${CORE_LIBRARY} PRIVATE ${VULKAN_SDR_OUTPUT_SHADER_DIR})
  set(VULKAN_PQ_OUTPUT_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-pq-output-shaders)
  set(VULKAN_PQ_OUTPUT_SHADER_HEADER ${VULKAN_PQ_OUTPUT_SHADER_DIR}/VulkanPqOutputShaderSet.h)
  add_custom_command(
    OUTPUT ${VULKAN_PQ_OUTPUT_SHADER_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${VULKAN_PQ_OUTPUT_SHADER_DIR}
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_PQ_OUTPUT_SHADER_DIR}/vulkan_pq_output.vert.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.vert
    COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
            -o ${VULKAN_PQ_OUTPUT_SHADER_DIR}/vulkan_pq_output.frag.spv
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_pq_output.frag
    COMMAND ${CMAKE_COMMAND}
            -DINPUT_VERTEX=${VULKAN_PQ_OUTPUT_SHADER_DIR}/vulkan_pq_output.vert.spv
            -DINPUT_FRAGMENT=${VULKAN_PQ_OUTPUT_SHADER_DIR}/vulkan_pq_output.frag.spv
            -DOUTPUT=${VULKAN_PQ_OUTPUT_SHADER_HEADER}
            -DNAME=VulkanPqOutputShaderSet
            -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_sdr_output.vert
            ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_pq_output.frag
            ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
    VERBATIM)
  add_custom_target(vulkan_pq_output_shader_assets DEPENDS ${VULKAN_PQ_OUTPUT_SHADER_HEADER})
  target_include_directories(${CORE_LIBRARY} PRIVATE ${VULKAN_PQ_OUTPUT_SHADER_DIR})
  set(VULKAN_FUSED_OUTPUT_SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-vulkan-fused-output-shaders)
  set(VULKAN_FUSED_OUTPUT_SHADER_SOURCE
      ${CMAKE_SOURCE_DIR}/system/shaders/Vulkan/vulkan_fused_composition_output.frag)
  set(VULKAN_FUSED_OUTPUT_SHADER_HEADERS)
  function(add_fused_output_shader_set name mode output)
    set(fragment_spv ${VULKAN_FUSED_OUTPUT_SHADER_DIR}/${name}.frag.spv)
    set(header ${VULKAN_FUSED_OUTPUT_SHADER_DIR}/${name}.h)
    add_custom_command(
      OUTPUT ${header}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${VULKAN_FUSED_OUTPUT_SHADER_DIR}
      COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.3
              -DFUSED_MODE=${mode} -DFUSED_OUTPUT=${output}
              -o ${fragment_spv} ${VULKAN_FUSED_OUTPUT_SHADER_SOURCE}
      COMMAND ${CMAKE_COMMAND}
              -DINPUT_VERTEX=${VULKAN_SDR_OUTPUT_SHADER_DIR}/vulkan_sdr_output.vert.spv
              -DINPUT_FRAGMENT=${fragment_spv}
              -DOUTPUT=${header}
              -DNAME=${name}
              -P ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
      DEPENDS ${VULKAN_FUSED_OUTPUT_SHADER_SOURCE}
              ${VULKAN_SDR_OUTPUT_SHADER_HEADER}
              ${CMAKE_SOURCE_DIR}/cmake/scripts/GenerateVulkanShaderHeader.cmake
      VERBATIM)
    set(VULKAN_FUSED_OUTPUT_SHADER_HEADERS
        ${VULKAN_FUSED_OUTPUT_SHADER_HEADERS} ${header} PARENT_SCOPE)
  endfunction()
  add_fused_output_shader_set(VulkanFusedGuiOnlySdrShaderSet 0 0)
  add_fused_output_shader_set(VulkanFusedVideoOnlySdrShaderSet 1 0)
  add_fused_output_shader_set(VulkanFusedVideoGuiSdrShaderSet 2 0)
  add_fused_output_shader_set(VulkanFusedGuiOnlyPqShaderSet 0 1)
  add_fused_output_shader_set(VulkanFusedVideoOnlyPqShaderSet 1 1)
  add_fused_output_shader_set(VulkanFusedVideoGuiPqShaderSet 2 1)
  add_fused_output_shader_set(VulkanFusedGuiOnlyLinearSdrShaderSet 0 2)
  add_fused_output_shader_set(VulkanFusedVideoOnlyLinearSdrShaderSet 1 2)
  add_fused_output_shader_set(VulkanFusedVideoGuiLinearSdrShaderSet 2 2)
  add_fused_output_shader_set(VulkanFusedGuiOnlyLinearHdrShaderSet 0 3)
  add_fused_output_shader_set(VulkanFusedVideoOnlyLinearHdrShaderSet 1 3)
  add_fused_output_shader_set(VulkanFusedVideoGuiLinearHdrShaderSet 2 3)
  add_custom_target(vulkan_fused_output_shader_assets DEPENDS ${VULKAN_FUSED_OUTPUT_SHADER_HEADERS})
  add_dependencies(rendering_vulkan vulkan_fused_output_shader_assets)
  target_include_directories(${CORE_LIBRARY} PRIVATE ${VULKAN_FUSED_OUTPUT_SHADER_DIR})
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
