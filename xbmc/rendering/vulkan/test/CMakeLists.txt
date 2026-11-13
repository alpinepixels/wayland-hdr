set(SOURCES TestVulkanLifetime.cpp
            TestVulkanNativeOutputPolicy.cpp
            TestVulkanPresentationState.cpp
            TestVulkanDecodeCapability.cpp
            TestVulkanBackendLease.cpp)

if(CORE_SYSTEM_NAME STREQUAL linux)
  list(APPEND SOURCES TestVulkanDeviceSelection.cpp TestVulkanInstance.cpp
                      TestVulkanQueueSelection.cpp)
  list(APPEND SOURCES TestVulkanDevice.cpp)
  list(APPEND SOURCES TestVulkanRuntimeFoundation.cpp)
  list(APPEND SOURCES TestVulkanRuntimeWaylandTarget.cpp)
  list(APPEND SOURCES TestVulkanRuntimeGuiGraph.cpp)
  list(APPEND SOURCES TestVulkanRuntimeVideoGraph.cpp)
  list(APPEND SOURCES TestVulkanRuntimeCompositionGraph.cpp)
  list(APPEND SOURCES TestVulkanRuntimeSdrOutputGraph.cpp)
  list(APPEND SOURCES TestVulkanRuntimePresentationGraph.cpp)
  list(APPEND SOURCES TestVulkanRuntimeBundle.cpp)
  list(APPEND SOURCES TestVulkanRuntimeFrameInput.cpp)
  list(APPEND SOURCES TestVulkanWaylandRuntimeGeneration.cpp)
  list(APPEND SOURCES TestVulkanRuntimeGenerationController.cpp)
  list(APPEND SOURCES TestVulkanNativeRuntimeBuilder.cpp)
  list(APPEND SOURCES TestVulkanNativeRuntimeApis.cpp)
  list(APPEND SOURCES TestVulkanVideoRenderer.cpp)
  list(APPEND SOURCES TestVulkanQueueAuthority.cpp)
  list(APPEND SOURCES TestVulkanCompletionAuthority.cpp)
  list(APPEND SOURCES TestVulkanDescriptorSetRecycler.cpp)
  list(APPEND SOURCES TestVulkanCommandPool.cpp)
  list(APPEND SOURCES TestVulkanOwnedImage.cpp)
  list(APPEND SOURCES TestVulkanOffscreenTarget.cpp)
  list(APPEND SOURCES TestVulkanOutputTargetPool.cpp)
  list(APPEND SOURCES TestVulkanCompletedSdrOutput.cpp)
  list(APPEND SOURCES TestVulkanOffscreenDraw.cpp)
  list(APPEND SOURCES TestVulkanGuiTextureUpload.cpp)
  list(APPEND SOURCES TestVulkanGraphicsPipeline.cpp)
  list(APPEND SOURCES TestVulkanGuiGeometryBuffer.cpp TestVulkanGuiGeometryArena.cpp TestVulkanGuiPipelineSet.cpp
       TestVulkanGuiOffscreenDraw.cpp TestVulkanGuiTextureSourceSnapshot.cpp
       TestVulkanGuiTextureResolver.cpp TestVulkanGuiWorkingTarget.cpp)
  list(APPEND SOURCES TestVulkanGuiPixelProbe.cpp)
  list(APPEND SOURCES TestVulkanGuiTargetPool.cpp)
  list(APPEND SOURCES TestVulkanCompositionTargetPool.cpp)
  list(APPEND SOURCES TestVulkanGuiLiveTextureAssociation.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboBackend.cpp)
  list(APPEND SOURCES TestVulkanCompositionPrimitive.cpp)
  list(APPEND SOURCES TestVulkanCompositionFrameExecutor.cpp)
  list(APPEND SOURCES TestVulkanVideoDiagnosticMode.cpp)
  list(APPEND SOURCES TestVulkanOutputTransformContract.cpp)
  list(APPEND SOURCES TestVulkanOutputNumericalPolicy.cpp)
  list(APPEND SOURCES TestVulkanWaylandSurfaceOwner.cpp TestVulkanWaylandSwapchain.cpp
                      TestVulkanPqWaylandPresentationExecutor.cpp)
  list(APPEND SOURCES TestVulkanWaylandPresentationExecutor.cpp)
  list(APPEND SOURCES TestVulkanWaylandFrameLifecycle.cpp)
  list(APPEND SOURCES TestVulkanWaylandPresentationShutdown.cpp)
  list(APPEND SOURCES TestVulkanSdrWaylandPresentationCoordinator.cpp)
  list(APPEND SOURCES TestVulkanSignalEnvelope.cpp TestVulkanSignalEnvelopePolicy.cpp)
  list(APPEND SOURCES TestVulkanDiagnosticControl.cpp)
  list(APPEND SOURCES TestVulkanWaylandOutputRealization.cpp)
  list(APPEND SOURCES TestVulkanWaylandSurfaceFacts.cpp)
  list(APPEND SOURCES TestVulkanRenderSystem.cpp)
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
  add_executable(vulkan-libplacebo-submit-trace-qualification
                 TestVulkanLibplaceboSubmitTrace.cpp
                 VulkanLibplaceboSubmitTraceMain.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboSubmitTrace.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/utils/FlightRecorder.cpp)
  target_include_directories(vulkan-libplacebo-submit-trace-qualification PRIVATE
                             ${CMAKE_SOURCE_DIR}/xbmc ${GTEST_INCLUDE_DIR})
  target_link_libraries(vulkan-libplacebo-submit-trace-qualification PRIVATE
                        ${VULKAN_LIBRARY} ${GTEST_LIBRARY_RELEASE})
  add_test(NAME vulkan-libplacebo-submit-trace-qualification
           COMMAND vulkan-libplacebo-submit-trace-qualification)
  set_target_properties(vulkan-libplacebo-submit-trace-qualification PROPERTIES
                        FOLDER "Build Utilities/tests")
  add_executable(vulkan-libplacebo-host-qualification
                 VulkanLibplaceboHostQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboSubmitTrace.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/utils/FlightRecorder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-libplacebo-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-libplacebo-host-qualification PRIVATE
                        ${APP_NAME_LC}::LibPlacebo
                        ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY}
                        ${VULKAN_LIBRARY})
  set_target_properties(vulkan-libplacebo-host-qualification PROPERTIES FOLDER "Build Utilities/tests")


  add_executable(vulkan-wayland-surface-host-qualification
                 VulkanWaylandSurfaceHostQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSurfaceFacts.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-wayland-surface-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-wayland-surface-host-qualification PRIVATE
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-wayland-surface-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-offscreen-host-qualification
                 VulkanOffscreenHostQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenDraw.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-offscreen-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-offscreen-host-qualification PRIVATE
                        ${APP_NAME_LC}::Waylandpp ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-offscreen-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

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

  add_executable(vulkan-libplacebo-transfer-readback-qualification
                 VulkanLibplaceboTransferReadbackQualification.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-libplacebo-transfer-readback-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_link_libraries(vulkan-libplacebo-transfer-readback-qualification PRIVATE
                        ${APP_NAME_LC}::LibPlacebo ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-libplacebo-transfer-readback-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-sdr-output-host-qualification
                 VulkanSdrOutputHostQualification.cpp
                 VulkanSdrOutputHostFixture.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletedSdrOutput.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputNumericalPolicy.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTransformContract.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputPipeline.cpp)
  target_include_directories(vulkan-sdr-output-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-sdr-output-host-qualification PRIVATE ${FFMPEG_INCLUDE_DIRS})
  target_include_directories(vulkan-sdr-output-host-qualification PRIVATE
                             ${CMAKE_BINARY_DIR}/build/rendering_vulkan/generated-vulkan-sdr-output-shaders)
  target_link_libraries(vulkan-sdr-output-host-qualification PRIVATE
                        ${APP_NAME_LC}::FFMPEG ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-sdr-output-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-pq-output-host-qualification
                 VulkanPqOutputHostQualification.cpp
                 VulkanPqOutputHostQualificationLogStubs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputNumericalPolicy.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTransformContract.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanPqOutputExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanPqOutputPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDescriptorSetRecycler.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanRuntimePqOutputDescriptor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanRuntimePqOutputGraph.cpp)
  target_include_directories(vulkan-pq-output-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-pq-output-host-qualification PRIVATE ${FFMPEG_INCLUDE_DIRS})
  target_include_directories(vulkan-pq-output-host-qualification PRIVATE
                             ${CMAKE_BINARY_DIR}/build/rendering_vulkan/generated-vulkan-pq-output-shaders)
  target_link_libraries(vulkan-pq-output-host-qualification PRIVATE
                        ${APP_NAME_LC}::Fmt ${APP_NAME_LC}::Spdlog
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-pq-output-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-wayland-presentation-host-qualification
                 VulkanWaylandPresentationHostQualification.cpp
                 VulkanSdrOutputHostFixture.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletedSdrOutput.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputNumericalPolicy.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTransformContract.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandFrameLifecycle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandPresentationExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandPresentationTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandOutputRealization.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSurfaceFacts.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSurfaceOwner.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSwapchain.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.cpp)
  list(APPEND VULKAN_WAYLAND_PRESENTATION_HOST_EXTRA_SOURCES
       ${WAYLAND_EXTRA_PROTOCOL_GENERATED_DIR}/wayland-extra-protocols.cpp
       ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/PresentationTargetOutputProjection.cpp
       ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/PresentationTargetFormatAlphaRequirements.cpp
       ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/PresentationTargetIdentity.cpp)
  target_sources(vulkan-wayland-presentation-host-qualification PRIVATE
                 ${VULKAN_WAYLAND_PRESENTATION_HOST_EXTRA_SOURCES})
  target_include_directories(vulkan-wayland-presentation-host-qualification PRIVATE
                             ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-wayland-presentation-host-qualification PRIVATE
                             ${FFMPEG_INCLUDE_DIRS})
  target_include_directories(vulkan-wayland-presentation-host-qualification PRIVATE
                             ${CMAKE_BINARY_DIR}/build/rendering_vulkan/generated-vulkan-sdr-output-shaders)
  target_link_libraries(vulkan-wayland-presentation-host-qualification PRIVATE
                        ${APP_NAME_LC}::Waylandpp ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-wayland-presentation-host-qualification PROPERTIES
                        FOLDER "Build Utilities/tests")

  add_executable(vulkan-wayland-swapchain-rollover-host-qualification
                 VulkanWaylandSwapchainRolloverHostQualification.cpp
                 VulkanSdrOutputHostFixture.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletedSdrOutput.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputNumericalPolicy.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOutputTransformContract.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrOutputPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandFrameLifecycle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandPresentationExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandPresentationTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandOutputRealization.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSurfaceFacts.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSurfaceOwner.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanWaylandSwapchain.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.cpp)
  target_sources(vulkan-wayland-swapchain-rollover-host-qualification PRIVATE
                 ${VULKAN_WAYLAND_PRESENTATION_HOST_EXTRA_SOURCES})
  target_include_directories(vulkan-wayland-swapchain-rollover-host-qualification PRIVATE
                             ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-wayland-swapchain-rollover-host-qualification PRIVATE
                             ${FFMPEG_INCLUDE_DIRS})
  target_include_directories(vulkan-wayland-swapchain-rollover-host-qualification PRIVATE
                             ${CMAKE_BINARY_DIR}/build/rendering_vulkan/generated-vulkan-sdr-output-shaders)
  target_link_libraries(vulkan-wayland-swapchain-rollover-host-qualification PRIVATE
                        ${APP_NAME_LC}::Waylandpp ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-wayland-swapchain-rollover-host-qualification PROPERTIES
                        FOLDER "Build Utilities/tests")

  add_executable(vulkan-libplacebo-v2c0b-host-qualification
                 VulkanLibplaceboV2C0BHostQualification.cpp
                 VulkanLibplaceboV2C0BHostQualificationLogStubs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/Buffers/VideoBuffer.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorState.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/QualifiedLayeredSourceInputs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/SecondaryVideoContributor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboRenderTargetProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/platform/posix/threads/RecursiveMutex.cpp)
  target_include_directories(vulkan-libplacebo-v2c0b-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-libplacebo-v2c0b-host-qualification PRIVATE ${FFMPEG_INCLUDE_DIRS})
  target_link_libraries(vulkan-libplacebo-v2c0b-host-qualification PRIVATE
                        ${APP_NAME_LC}::FFMPEG ${APP_NAME_LC}::LibPlacebo ${APP_NAME_LC}::Waylandpp
                        ${APP_NAME_LC}::Fmt ${APP_NAME_LC}::Spdlog
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY})
  set_target_properties(vulkan-libplacebo-v2c0b-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-libplacebo-producer-host-qualification
                 VulkanLibplaceboProducerHostQualification.cpp
                 VulkanLibplaceboV2C0BHostQualificationLogStubs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/Buffers/VideoBuffer.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorState.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/QualifiedLayeredSourceInputs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/SecondaryVideoContributor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/RenderFrameHandle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlaceboLibav.c
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibPlaceboUtils.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboCompletion.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboGpuStageFences.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletedVideoTargetPublication.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboProducerBundle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboRenderTargetProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/platform/posix/threads/RecursiveMutex.cpp)
  target_include_directories(vulkan-libplacebo-producer-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-libplacebo-producer-host-qualification PRIVATE ${FFMPEG_INCLUDE_DIRS})
  target_link_libraries(vulkan-libplacebo-producer-host-qualification PRIVATE
                        ${APP_NAME_LC}::FFMPEG ${APP_NAME_LC}::LibPlacebo ${APP_NAME_LC}::Waylandpp
                        ${APP_NAME_LC}::OpenGl ${APP_NAME_LC}::Fmt ${APP_NAME_LC}::Spdlog
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY} EGL)
  set_target_properties(vulkan-libplacebo-producer-host-qualification PROPERTIES FOLDER "Build Utilities/tests")

  add_executable(vulkan-composition-frame-executor-host-qualification
                 VulkanCompositionFrameExecutorHostQualification.cpp
                 VulkanLibplaceboV2C0BHostQualificationLogStubs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/Buffers/VideoBuffer.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoColorState.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/QualifiedLayeredSourceInputs.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/SecondaryVideoContributor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/RenderFrameHandle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlaceboLibav.c
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibPlaceboUtils.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboCompletion.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboGpuStageFences.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderWork.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDescriptorSetRecycler.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCommandPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletedVideoTargetPublication.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompletionAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionFrameExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionPrimitive.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanCompositionTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDevice.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanDeviceSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGraphicsPipeline.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiFrameExecutor.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiDrawRecorder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiGeometryBuffer.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiOffscreenDraw.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiPipelineSet.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanGuiTargetPool.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanImageLayout.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanInstance.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboBackend.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboProducerBundle.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboRenderTargetProvider.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOffscreenTarget.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/platform/posix/threads/RecursiveMutex.cpp)
  target_include_directories(vulkan-composition-frame-executor-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc)
  target_include_directories(vulkan-composition-frame-executor-host-qualification PRIVATE
                             ${CMAKE_BINARY_DIR}/build/rendering_vulkan/generated-vulkan-composition-shaders)
  add_dependencies(vulkan-composition-frame-executor-host-qualification
                   vulkan_composition_shader_assets)
  target_include_directories(vulkan-composition-frame-executor-host-qualification PRIVATE ${FFMPEG_INCLUDE_DIRS})
  set_source_files_properties(
    VulkanCompositionFrameExecutorHostQualification.cpp
    PROPERTIES COMPILE_OPTIONS "-Wno-error=missing-field-initializers")
  target_link_libraries(vulkan-composition-frame-executor-host-qualification PRIVATE
                        ${APP_NAME_LC}::FFMPEG ${APP_NAME_LC}::LibPlacebo ${APP_NAME_LC}::Waylandpp
                        ${APP_NAME_LC}::OpenGl ${APP_NAME_LC}::Fmt ${APP_NAME_LC}::Spdlog
                        ${WAYLAND_CLIENT_LIBRARY} ${VULKAN_LIBRARY} EGL)
  set_target_properties(vulkan-composition-frame-executor-host-qualification PROPERTIES FOLDER "Build Utilities/tests")
endif()
