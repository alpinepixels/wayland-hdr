set(SOURCES TestVulkanLifetime.cpp
            TestVulkanNativeOutputPolicy.cpp
            TestVulkanPresentationState.cpp
            TestVulkanDecodeCapability.cpp
            TestVulkanBackendLease.cpp
            TestVulkanOperationOrderGate.cpp)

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
  list(APPEND SOURCES TestVulkanNativeRuntimeOutput.cpp)
  list(APPEND SOURCES TestVulkanNativeRuntimeTransitions.cpp)
  list(APPEND SOURCES TestVulkanNativeRuntimeLifecycle.cpp)
  list(APPEND SOURCES TestVulkanPqSurfaceActivation.cpp)
  list(APPEND SOURCES VulkanNativeRuntimeTestUtilities.cpp
                      VulkanPqSurfaceActivationTestSupport.cpp)
  list(APPEND SOURCES TestVulkanNativeRuntimeApis.cpp)
  list(APPEND SOURCES TestVulkanVideoRenderer.cpp)
  list(APPEND SOURCES TestVulkanColorOperations.cpp)
  list(APPEND SOURCES TestQualifiedColorOperationGuard.cpp)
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
  if(ENABLE_VULKAN_QUALIFICATION)
    list(APPEND SOURCES TestVulkanGuiPixelProbe.cpp)
  endif()
  list(APPEND SOURCES TestVulkanGuiTargetPool.cpp)
  list(APPEND SOURCES TestVulkanCompositionTargetPool.cpp)
  list(APPEND SOURCES TestVulkanGuiLiveTextureAssociation.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboBackend.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboCompositionHost.cpp)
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
  list(APPEND SOURCES TestVideoDiagnosticControl.cpp)
  list(APPEND SOURCES TestVulkanWaylandOutputRealization.cpp)
  list(APPEND SOURCES TestVulkanWaylandSurfaceFacts.cpp)
  list(APPEND SOURCES TestVulkanRenderSystem.cpp)
list(APPEND SOURCES TestVulkanLibplaceboRenderTargetProvider.cpp)
list(APPEND SOURCES TestVulkanLibplaceboRenderExecution.cpp)
  list(APPEND SOURCES TestVulkanLibplaceboProducerBundle.cpp)
  list(APPEND SOURCES TestVulkanCompletedVideoTarget.cpp)
  list(APPEND SOURCES TestVulkanCompletedVideoTargetPublication.cpp)
  # Keep the large joined runtime-transition test bounded on constrained builders. This is a
  # test-only source exception; production sources and the Kodi executable retain Release -O3.
  set_source_files_properties(TestVulkanNativeRuntimeTransitions.cpp PROPERTIES
                              COMPILE_OPTIONS "$<$<CONFIG:Release>:-O0>")
endif()

core_add_test_library(rendering_vulkan_test)
target_include_directories(rendering_vulkan_test PRIVATE ${FFMPEG_INCLUDE_DIRS})

if(CORE_SYSTEM_NAME STREQUAL linux AND ENABLE_STATIC_LIBS)
  find_library(WAYLAND_CLIENT_LIBRARY NAMES wayland-client REQUIRED)
  find_library(KODI_GTEST_LIBRARY NAMES gtest REQUIRED)
  add_executable(vulkan-libplacebo-submit-trace-qualification
                 TestVulkanLibplaceboSubmitTrace.cpp
                 VulkanLibplaceboSubmitTraceMain.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanLibplaceboSubmitTrace.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/utils/FlightRecorder.cpp)
  target_include_directories(vulkan-libplacebo-submit-trace-qualification PRIVATE
                             ${CMAKE_SOURCE_DIR}/xbmc ${GTEST_INCLUDE_DIR})
  target_link_libraries(vulkan-libplacebo-submit-trace-qualification PRIVATE
                        ${VULKAN_LIBRARY} ${KODI_GTEST_LIBRARY})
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
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanOwnedImage.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/utils/FlightRecorder.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueAuthority.cpp
                 ${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/VulkanQueueSelection.cpp)
  target_include_directories(vulkan-libplacebo-host-qualification PRIVATE ${CMAKE_SOURCE_DIR}/xbmc
                             ${FFMPEG_INCLUDE_DIRS})
  target_compile_definitions(vulkan-libplacebo-host-qualification PRIVATE
                             KODI_VULKAN_HOST_QUALIFICATION)
  target_link_libraries(vulkan-libplacebo-host-qualification PRIVATE
                        ${APP_NAME_LC}::LibPlacebo
                        ${APP_NAME_LC}::Waylandpp
                        ${WAYLAND_CLIENT_LIBRARY}
                        ${VULKAN_LIBRARY})
  set_target_properties(vulkan-libplacebo-host-qualification PROPERTIES FOLDER "Build Utilities/tests")
endif()
