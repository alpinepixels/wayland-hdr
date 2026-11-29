set(SOURCES BaseRenderer.cpp
            ColorManager.cpp
            OverlayRenderer.cpp
            OverlayRendererUtil.cpp
            OverlayRendererVulkan.cpp
            PresentationScheduler.cpp
            PresentationTimingSnapshot.cpp
            RenderCapture.cpp
            RenderFactory.cpp
            RenderFlags.cpp
            RenderFrameHandle.cpp
            RenderManager.cpp
            WindowsColorExecution.cpp
            DebugRenderer.cpp)

set(HEADERS BaseRenderer.h
            ColorManager.h
            DebugInfo.h
            OverlayRenderer.h
            OverlayContentState.h
            OverlayRendererFactory.h
            OverlayRendererUtil.h
            OverlayRendererVulkan.h
            PresentationScheduler.h
            PresentationCadenceTrace.h
            PresentationTimingSnapshot.h
            RenderCapture.h
            RenderFactory.h
            RenderFlags.h
            RenderInfo.h
            RenderManager.h
            WindowsColorExecution.h
            DebugRenderer.h)

if(TARGET ${APP_NAME_LC}::LibPlacebo)
  list(APPEND SOURCES LibPlacebo/LibplaceboRenderCore.cpp
                      LibPlacebo/LibplaceboCompletion.cpp
                      LibPlacebo/LibplaceboFelQ1Diagnostic.cpp
                      LibPlacebo/LibplaceboRenderExecutor.cpp
                      LibPlacebo/LibplaceboRenderParamsBuilder.cpp
                      LibPlacebo/LibplaceboRenderTarget.cpp
                      LibPlacebo/LibplaceboIsolatedTargetPool.cpp
                      LibPlacebo/LibplaceboStablePresentation.cpp
                      LibPlacebo/LibplaceboRenderWork.cpp
                      LibPlacebo/QualifiedLayeredPresentationResources.cpp
                      LibPlacebo/PresentationTransaction.cpp
                      LibPlacebo/LibplaceboPresenter.cpp
                      LibPlacebo/LibplaceboPresentationLayout.cpp
                      LibPlacebo/LibPlaceboUtils.cpp
                      LibPlacebo/LibplaceboSourceFrameBuilder.cpp
                      LibPlacebo/LibplaceboSourceFrameDescription.cpp
                      LibPlacebo/LibplaceboTargetFrameBuilder.cpp
                      LibPlacebo/LibplaceboQualifiedColorOperation.cpp
                      LibPlacebo/LibplaceboRendererCapability.cpp
                      LibPlacebo/LibplaceboResourceQualification.cpp
                      LibPlacebo/LibplaceboResourcePreparationOwner.cpp
                      LibPlacebo/LibplaceboResourcePreparationTransaction.cpp
                      LibPlacebo/RendererLibplacebo.cpp
                      LibPlacebo/RendererSlots.cpp
                      LibPlacebo/SoftwareFrameImporter.cpp
                      LibPlaceboLibav.c
                      LinuxRendererGLColorTranslation.cpp)
  if(CORE_SYSTEM_NAME STREQUAL linux)
    list(APPEND SOURCES LibPlacebo/VulkanLibplaceboRenderExecution.cpp)
    list(APPEND HEADERS LibPlacebo/VulkanLibplaceboRenderExecution.h)
  endif()
  list(APPEND HEADERS LibPlacebo/ExternalImageDescriptor.h
                      LibPlacebo/ExternalImageDeviceDomain.h
                      LibPlacebo/ExternalImageRealization.h
                      LibPlacebo/GraphicsExecutionContext.h
                      LibPlacebo/LibplaceboBackend.h
                      LibPlacebo/LibplaceboBackendBundle.h
                      LibPlacebo/LibplaceboCompletion.h
                      LibPlacebo/LibplaceboDiagnostics.h
                      LibPlacebo/LibplaceboExecutionDomain.h
                      LibPlacebo/LibplaceboFELCapability.h
                      LibPlacebo/LibplaceboFelQ1Diagnostic.h
                      LibPlacebo/LibplaceboHdr10PlusCapability.h
                      LibPlacebo/LibplaceboFrameImporter.h
                      LibPlacebo/LibplaceboImportedResource.h
                      LibPlacebo/LibplaceboOperation.h
                      LibPlacebo/LibplaceboPresenter.h
                      LibPlacebo/LibplaceboPresentationLayout.h
                      LibPlacebo/LibplaceboRenderCore.h
                      LibPlacebo/LibplaceboRenderExecutor.h
                      LibPlacebo/LibplaceboRenderParamsBuilder.h
                      LibPlacebo/LibplaceboScalerPresets.h
                      LibPlacebo/LibplaceboRenderOperation.h
                      LibPlacebo/LibplaceboRenderTarget.h
                      LibPlacebo/LibplaceboIsolatedTargetPool.h
                      LibPlacebo/LibplaceboStablePresentation.h
                      LibPlacebo/LibplaceboRenderWork.h
                      LibPlacebo/LibplaceboSourceFrameBuilder.h
                      LibPlacebo/LibplaceboSourceFrameDescription.h
                      LibPlacebo/LibplaceboTargetFrameBuilder.h
                      LibPlacebo/LibplaceboQualifiedColorOperation.h
                      LibPlacebo/LibplaceboRendererCapability.h
                      LibPlacebo/LibplaceboResourceQualification.h
                      LibPlacebo/LibplaceboResourceIdentity.h
                      LibPlacebo/LibplaceboResourcePreparationOwner.h
                      LibPlacebo/LibplaceboResourcePreparationTransaction.h
                      LibPlacebo/LibPlaceboUtils.h
                      LibPlacebo/PresentationResources.h
                      LibPlacebo/QualifiedLayeredPresentationResources.h
                      LibPlacebo/PresentationTransaction.h
                      LibPlacebo/RendererLibplacebo.h
                      LibPlacebo/RendererCompletion.h
                      LibPlacebo/RendererSlotHandle.h
                      LibPlacebo/RendererSlots.h
                      LibPlacebo/RendererWork.h
                      LibPlacebo/SoftwareFrameImporter.h
                      LinuxRendererGLColorTranslation.h)
endif()

if(TARGET ${APP_NAME_LC}::LibPlacebo AND CORE_SYSTEM_NAME STREQUAL linux)
  list(APPEND SOURCES LibPlacebo/VulkanLibplaceboCompletionProvider.cpp
                      LibPlacebo/VulkanLibplaceboDmaBufImporter.cpp)
  list(APPEND HEADERS LibPlacebo/VulkanLibplaceboCompletionProvider.h
                      LibPlacebo/VulkanLibplaceboDmaBufImporter.h)

  # Native AV_PIX_FMT_VULKAN import depends on Kodi's Vulkan decoded-picture
  # implementation and must not be compiled into a non-Vulkan renderer build.
  if(EXISTS "${CMAKE_SOURCE_DIR}/xbmc/rendering/vulkan/decode/VulkanDecodedPicture.cpp")
    list(APPEND SOURCES LibPlacebo/VulkanLibplaceboFrameImporter.cpp)
    list(APPEND HEADERS LibPlacebo/VulkanLibplaceboFrameImporter.h)
  endif()
endif()

if(TARGET ${APP_NAME_LC}::LibPlacebo AND TARGET ${APP_NAME_LC}::VAAPI AND
   CORE_SYSTEM_NAME STREQUAL linux)
  # VAAPI DMA-BUF transport is shared by the Vulkan/libplacebo video graph and
  # the optional OpenGL/libplacebo backend. It must not depend on OpenGL being
  # enabled in a standalone Vulkan build.
  list(APPEND SOURCES LibPlacebo/VaapiDmaBufFrameImporter.cpp)
  list(APPEND HEADERS LibPlacebo/VaapiDmaBufExportAdapter.h
                      LibPlacebo/VaapiDmaBufFrameImporter.h)
endif()

if(TARGET ${APP_NAME_LC}::LibPlacebo AND TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES LibPlacebo/OpenGLLibplaceboBackend.cpp
                      LibPlacebo/OpenGLLibplaceboBackendFactory.cpp
                      LibPlacebo/OpenGLLibplaceboRenderExecution.cpp
                      LibPlacebo/OpenGLLibplaceboCompletionProvider.cpp
                      LibPlacebo/OpenGLLibplaceboDmaBufImporter.cpp
                      LibPlacebo/LibplaceboGpuStageFences.cpp
                      LibPlacebo/OpenGLLibplaceboRenderTargetProvider.cpp
                      LibPlacebo/OpenGLLibplaceboPresenter.cpp
                      LibPlacebo/WaylandOpenGLLibplaceboContextAdapter.cpp)
  list(APPEND HEADERS LibPlacebo/OpenGLLibplaceboBackend.h
                      LibPlacebo/OpenGLLibplaceboBackendFactory.h
                      LibPlacebo/OpenGLLibplaceboRenderExecution.h
                      LibPlacebo/OpenGLLibplaceboCompletionProvider.h
                      LibPlacebo/OpenGLLibplaceboDmaBufImporter.h
                      LibPlacebo/LibplaceboGpuStageFences.h
                      LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h
                      LibPlacebo/OpenGLLibplaceboPresenter.h
                      LibPlacebo/WaylandOpenGLLibplaceboContextAdapter.h)
endif()

if(CORE_SYSTEM_NAME STREQUAL windows OR CORE_SYSTEM_NAME STREQUAL windowsstore)
  list(APPEND SOURCES WinRenderer.cpp
                      OverlayRendererDX.cpp
                      RenderCaptureDX.cpp)
  list(APPEND HEADERS WinRenderer.h
                      OverlayRendererDX.h
                      RenderCaptureDX.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGl OR TARGET ${APP_NAME_LC}::OpenGLES)
  list(APPEND SOURCES FrameBufferObject.cpp)
  list(APPEND HEADERS FrameBufferObject.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGl)
  list(APPEND SOURCES LinuxRendererGL.cpp
                      OverlayRendererGL.cpp
                      RenderCaptureGL.cpp)
  list(APPEND HEADERS LinuxRendererGL.h
                      OverlayRendererGL.h
                      RenderCaptureGL.h
                      VideoColorRenderDiagnostics.h)
endif()

if(TARGET ${APP_NAME_LC}::OpenGLES AND ("android" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "ios" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "tvos" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "gbm" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "x11" IN_LIST CORE_PLATFORM_NAME_LC OR
                            "wayland" IN_LIST CORE_PLATFORM_NAME_LC))
  list(APPEND SOURCES LinuxRendererGLES.cpp
                      OverlayRendererGLES.cpp
                      RenderCaptureGLES.cpp)
  list(APPEND HEADERS LinuxRendererGLES.h
                      OverlayRendererGLES.h
                      RenderCaptureGLES.h)
endif()

core_add_library(videorenderers)
