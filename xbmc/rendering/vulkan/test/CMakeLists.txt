set(SOURCES TestVulkanLifetime.cpp
            TestVulkanPresentationState.cpp)

if(CORE_SYSTEM_NAME STREQUAL linux)
  list(APPEND SOURCES TestVulkanDeviceSelection.cpp TestVulkanInstance.cpp
                      TestVulkanQueueSelection.cpp)
  list(APPEND SOURCES TestVulkanDevice.cpp)
  list(APPEND SOURCES TestVulkanQueueAuthority.cpp)
endif()

core_add_test_library(rendering_vulkan_test)
