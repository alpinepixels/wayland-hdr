#include "rendering/vulkan/VulkanLibplaceboBackend.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkInstance Instance = reinterpret_cast<VkInstance>(0x11);
const VkPhysicalDevice PhysicalDevice = reinterpret_cast<VkPhysicalDevice>(0x22);
const VkDevice DeviceHandle = reinterpret_cast<VkDevice>(0x33);
const VkQueue QueueHandle = reinterpret_cast<VkQueue>(0x44);

struct FakeState
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  VkPhysicalDeviceFeatures2 features{};
  VkPhysicalDeviceVulkan12Features features12{};
  VkPhysicalDeviceVulkan13Features features13{};
  pl_vulkan_queue graphics{};
  pl_vulkan_queue compute{};
  pl_vulkan_queue transfer{};
  VkInstance instance{};
  VkPhysicalDevice physicalDevice{};
  VkDevice device{};
  std::vector<std::string> extensions;
  void (*lockQueue)(void*, uint32_t, uint32_t){};
  void (*unlockQueue)(void*, uint32_t, uint32_t){};
  void* queueContext{};
  int importCalls{};
  int destroyCalls{};
  int logDestroyCalls{};
  bool importSucceeds{true};
  bool gpuPresent{true};
};

FakeState* g_state{};

pl_log FakeCreateLog(int, const pl_log_params*)
{
  return g_state ? &g_state->log : nullptr;
}

void FakeDestroyLog(pl_log* log)
{
  if (g_state && log)
    ++g_state->logDestroyCalls;
  if (log)
    *log = nullptr;
}

pl_vulkan FakeImport(pl_log, const pl_vulkan_import_params* params)
{
  ++g_state->importCalls;
  g_state->instance = params->instance;
  g_state->physicalDevice = params->phys_device;
  g_state->device = params->device;
  g_state->extensions.clear();
  for (int i = 0; i < params->num_extensions; ++i)
    g_state->extensions.emplace_back(params->extensions[i]);
  g_state->features = *params->features;
  g_state->features12 = *static_cast<const VkPhysicalDeviceVulkan12Features*>(params->features->pNext);
  g_state->graphics = params->queue_graphics;
  g_state->compute = params->queue_compute;
  g_state->transfer = params->queue_transfer;
  g_state->lockQueue = params->lock_queue;
  g_state->unlockQueue = params->unlock_queue;
  g_state->queueContext = params->queue_ctx;
  if (!g_state->importSucceeds)
    return nullptr;
  g_state->vulkan = {};
  g_state->vulkan.gpu = g_state->gpuPresent ? &g_state->gpu : nullptr;
  return &g_state->vulkan;
}

void FakeDestroyVulkan(pl_vulkan* vulkan)
{
  ++g_state->destroyCalls;
  if (vulkan)
    *vulkan = nullptr;
}

VulkanLibplaceboApi Api()
{
  return {FakeCreateLog, FakeDestroyLog, FakeImport, FakeDestroyVulkan};
}

GraphicsExecutionContextIdentity Identity(uint64_t generation = 17)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

std::unique_ptr<VulkanDevice> MakeDevice(GraphicsExecutionContextIdentity identity = Identity(),
                                         VkQueue graphicsQueue = QueueHandle,
                                         std::vector<std::string> extensions = {})
{
  return std::make_unique<VulkanDevice>(
      Instance, PhysicalDevice, DeviceHandle, nullptr, 3, graphicsQueue == VK_NULL_HANDLE ? 4 : 3,
      graphicsQueue, QueueHandle, identity, std::move(extensions));
}

struct Fixture : testing::Test
{
  FakeState state;

  void SetUp() override { g_state = &state; }
  void TearDown() override { g_state = nullptr; }
};
} // namespace

TEST_F(Fixture, ValidImportPublishesGpu)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_NE(result.backend->Gpu(), nullptr);
  EXPECT_EQ(result.status, VulkanLibplaceboBackendStatus::SUCCESS);
}

TEST_F(Fixture, ImportUsesExactDeviceExtensionSnapshot)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  ASSERT_EQ(state.extensions.size(), 1U);
  EXPECT_EQ(state.extensions[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(Fixture, ExactExecutionIdentity)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(result.backend->ExecutionContext(), device->ExecutionContext());
}

TEST_F(Fixture, NoNewGeneration)
{
  auto device = MakeDevice();
  const auto identity = device->ExecutionContext();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(device->ExecutionContext(), identity);
}

TEST_F(Fixture, GraphicsQueueRegistered)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.graphics.index, 3U);
  EXPECT_EQ(state.graphics.count, 1U);
}

TEST_F(Fixture, UnknownGraphicsQueueRejectedBeforeImport)
{
  auto device = MakeDevice(Identity(), VK_NULL_HANDLE);
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  EXPECT_EQ(result.status, VulkanLibplaceboBackendStatus::GRAPHICS_QUEUE_NOT_REGISTERED);
  EXPECT_EQ(state.importCalls, 0);
}

TEST_F(Fixture, CallbackContextIsB3Authority)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.queueContext, device->QueueAuthority().CallbackContext());
}

TEST_F(Fixture, CallbackFunctionsAreB3Adapters)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.lockQueue, VulkanQueueAuthority::LockCallback);
  EXPECT_EQ(state.unlockQueue, VulkanQueueAuthority::UnlockCallback);
}

TEST_F(Fixture, ExtensionSnapshotExact)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  ASSERT_EQ(state.extensions.size(), 1U);
  EXPECT_EQ(state.extensions[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(Fixture, BaselineImportAdvertisesOnlySwapchain)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  ASSERT_EQ(state.extensions.size(), 1U);
  EXPECT_EQ(state.extensions[0], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
}

TEST_F(Fixture, FullDmaBufImportAdvertisesExactSnapshot)
{
  const std::vector<std::string> extensions{
      VK_KHR_SWAPCHAIN_EXTENSION_NAME,
      VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
      VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
      VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME};
  auto device = MakeDevice(Identity(), QueueHandle, extensions);
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.extensions, extensions);
}

TEST_F(Fixture, FeatureSnapshotExact)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.features.sType, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
  EXPECT_EQ(state.features12.sType, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
  EXPECT_EQ(state.features12.hostQueryReset, VK_TRUE);
  EXPECT_EQ(state.features12.timelineSemaphore, VK_TRUE);
}

TEST_F(Fixture, OptionalComputeTransferNotInvented)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.compute.index, 0U);
  EXPECT_EQ(state.compute.count, 0U);
  EXPECT_EQ(state.transfer.index, 0U);
  EXPECT_EQ(state.transfer.count, 0U);
}

TEST_F(Fixture, ImportFailureAtomic)
{
  state.importSucceeds = false;
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  EXPECT_EQ(result.status, VulkanLibplaceboBackendStatus::LIBPLACEBO_IMPORT_FAILED);
  EXPECT_FALSE(result.backend);
  EXPECT_EQ(state.destroyCalls, 0);
  EXPECT_EQ(device->Get(), DeviceHandle);
}

TEST_F(Fixture, MissingGpuRejected)
{
  state.gpuPresent = false;
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  EXPECT_EQ(result.status, VulkanLibplaceboBackendStatus::LIBPLACEBO_GPU_MISSING);
  EXPECT_FALSE(result.backend);
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(Fixture, BackendDestructionDestroysWrapperOnce)
{
  auto device = MakeDevice();
  {
    auto result = CreateVulkanLibplaceboBackend(*device, Api());
    ASSERT_TRUE(result.Succeeded());
  }
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(Fixture, MovePreservesWrapperAndIdentity)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  auto moved = std::move(result.backend);
  ASSERT_TRUE(moved);
  EXPECT_NE(moved->Gpu(), nullptr);
  EXPECT_EQ(moved->ExecutionContext(), device->ExecutionContext());
  EXPECT_EQ(state.destroyCalls, 0);
  moved.reset();
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(Fixture, DeviceMoveAfterImportPreservesIdentityAndCallbackContext)
{
  auto original = MakeDevice();
  const auto identity = original->ExecutionContext();
  void* callbackContext = original->QueueAuthority().CallbackContext();
  auto result = CreateVulkanLibplaceboBackend(*original, Api());
  ASSERT_TRUE(result.Succeeded());

  auto replacement = std::make_unique<VulkanDevice>(std::move(*original));
  original.reset();

  ASSERT_TRUE(replacement);
  EXPECT_EQ(result.backend->ExecutionContext(), identity);
  EXPECT_EQ(result.backend->ExecutionContext().contextGeneration, identity.contextGeneration);
  EXPECT_EQ(replacement->QueueAuthority().CallbackContext(), callbackContext);
  EXPECT_EQ(replacement->ExecutionContext(), identity);
  EXPECT_EQ(state.destroyCalls, 0);

  result.backend.reset();
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(Fixture, CallerVulkanOwnershipPreserved)
{
  auto device = MakeDevice();
  {
    auto result = CreateVulkanLibplaceboBackend(*device, Api());
    ASSERT_TRUE(result.Succeeded());
  }
  EXPECT_EQ(device->Instance(), Instance);
  EXPECT_EQ(device->PhysicalDevice(), PhysicalDevice);
  EXPECT_EQ(device->Get(), DeviceHandle);
}

TEST_F(Fixture, NoGpuCompletionCall)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  result.backend->Shutdown();
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(Fixture, NoSurfaceSwapchainCreationPath)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.importCalls, 1);
}

TEST_F(Fixture, NoRuntimeRegistration)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.importCalls, 1);
}

TEST_F(Fixture, InvalidExecutionIdentityRejected)
{
  auto device = MakeDevice({GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, 17});
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  EXPECT_EQ(result.status, VulkanLibplaceboBackendStatus::INVALID_EXECUTION_IDENTITY);
  EXPECT_EQ(state.importCalls, 0);
}

TEST_F(Fixture, ImportReceivesCallerHandles)
{
  auto device = MakeDevice();
  auto result = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(result.Succeeded());
  EXPECT_EQ(state.instance, Instance);
  EXPECT_EQ(state.physicalDevice, PhysicalDevice);
  EXPECT_EQ(state.device, DeviceHandle);
}

#if PL_API_VER >= 351
TEST(VulkanLibplaceboCompiledCacheTest, ReusesCompatibleCacheWithoutBackendOwner)
{
  VulkanLibplaceboCompiledCacheStore store;
  VulkanLibplaceboCompiledCacheKey key{};
  key.vendor = 0x1002;
  auto first = store.Acquire(key);
  ASSERT_TRUE(first);
  ASSERT_NE(first->Get(), nullptr);
  std::weak_ptr<VulkanLibplaceboCompiledCache> witness = first;
  first.reset();
  ASSERT_FALSE(witness.expired());
  EXPECT_EQ(store.Acquire(key), witness.lock());
}

TEST(VulkanLibplaceboCompiledCacheTest, IncompatibleCacheDoesNotRevokeLiveLease)
{
  VulkanLibplaceboCompiledCacheStore store;
  VulkanLibplaceboCompiledCacheKey key{};
  auto old = store.Acquire(key);
  ASSERT_TRUE(old);
  std::weak_ptr<VulkanLibplaceboCompiledCache> witness = old;
  ++key.driver;
  auto next = store.Acquire(key);
  ASSERT_TRUE(next);
  EXPECT_NE(old, next);
  EXPECT_NE(old->Get(), nullptr);
  EXPECT_EQ(store.Acquire(key), next);
  old.reset();
  EXPECT_TRUE(witness.expired());
}
#endif
