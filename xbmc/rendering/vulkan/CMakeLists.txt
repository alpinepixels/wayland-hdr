set(SOURCES VulkanLifetime.cpp
            VulkanCompletionAuthority.cpp
            VulkanCommandPool.cpp
            VulkanOwnedImage.cpp
            VulkanOffscreenTarget.cpp
            VulkanOffscreenDraw.cpp
            VulkanGraphicsPipeline.cpp
            VulkanLibplaceboBackend.cpp
            VulkanQueueAuthority.cpp
            VulkanPresentationState.cpp)

set(HEADERS VulkanDevice.h
            VulkanCompletionAuthority.h
            VulkanCommandPool.h
            VulkanOwnedImage.h
            VulkanOffscreenTarget.h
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
