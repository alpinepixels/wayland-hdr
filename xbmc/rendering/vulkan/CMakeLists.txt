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
            VulkanGuiConsumer.cpp
            VulkanGuiTextureResolver.cpp
            VulkanGuiGeometryBuffer.cpp
            VulkanGuiPipelineSet.cpp
            VulkanGuiOffscreenDraw.cpp
            VulkanOffscreenDraw.cpp
            VulkanGraphicsPipeline.cpp
            VulkanLibplaceboBackend.cpp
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
            VulkanGuiConsumer.h
            VulkanGuiTextureResolver.h
            VulkanGuiGeometryBuffer.h
            VulkanGuiPipelineSet.h
            VulkanGuiOffscreenDraw.h
            VulkanOffscreenDraw.h
            VulkanGraphicsPipeline.h
            VulkanLibplaceboBackend.h
            VulkanQueueAuthority.h
            VulkanQueueSelection.h
            VulkanDeviceSelection.h
            VulkanInstance.h
            VulkanLifetime.h
            VulkanPresentationState.h)

core_add_library(rendering_vulkan)

if(CORE_SYSTEM_NAME STREQUAL linux)
  target_sources(${CORE_LIBRARY} PRIVATE VulkanDevice.cpp VulkanDeviceSelection.cpp
                                         VulkanInstance.cpp VulkanQueueSelection.cpp)
  find_library(VULKAN_LIBRARY vulkan REQUIRED)
  target_link_libraries(${CORE_LIBRARY} PRIVATE ${VULKAN_LIBRARY})
endif()
