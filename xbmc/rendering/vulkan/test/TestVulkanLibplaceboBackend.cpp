#include "rendering/vulkan/VulkanLibplaceboBackend.h"

#include "VulkanTestFixtureHelpers.h"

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
  bool wrapSucceeds{true};
  bool guiTextureBusy{};
  std::vector<bool> guiTexturePollResults;
  int guiWrapCalls{};
  int guiDropCalls{};
  int guiSemaphoreCreates{};
  int guiSemaphoreDestroys{};
  std::vector<pl_tex> guiTexturePollHandles;
  std::vector<uint64_t> guiTexturePollTimeouts;
  int nativeDestroyAtBackendDrain{-1};
  int wrapperDropsAtBackendDrain{};
  pl_vulkan_wrap_params guiWrap{};
  std::weak_ptr<VulkanLibplaceboGuiImage> watchedGuiImage;
  bool nativePinAtBackendDrain{};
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
  g_state->vulkan.device = params->device;
  g_state->vulkan.phys_device = params->phys_device;
  return &g_state->vulkan;
}

void FakeDestroyVulkan(pl_vulkan* vulkan)
{
  ++g_state->destroyCalls;
  g_state->wrapperDropsAtBackendDrain = g_state->guiDropCalls;
  if (TEST::g_state)
    g_state->nativeDestroyAtBackendDrain = TEST::g_state->imageDestroy;
  if (auto watched = g_state->watchedGuiImage.lock())
    g_state->nativePinAtBackendDrain = watched->Image() != nullptr;
  if (vulkan)
    *vulkan = nullptr;
}

pl_tex FakeWrapGui(pl_gpu, const pl_vulkan_wrap_params* params)
{
  ++g_state->guiWrapCalls;
  g_state->guiWrap = *params;
  return g_state->wrapSucceeds
             ? reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1234 + g_state->guiWrapCalls))
             : nullptr;
}

void FakeDropGui(pl_gpu, pl_tex* texture)
{
  ++g_state->guiDropCalls;
  *texture = nullptr;
}

bool FakePollGuiTexture(pl_gpu, pl_tex texture, uint64_t timeout)
{
  const auto index = g_state->guiTexturePollHandles.size();
  g_state->guiTexturePollHandles.push_back(texture);
  g_state->guiTexturePollTimeouts.push_back(timeout);
  return index < g_state->guiTexturePollResults.size()
             ? g_state->guiTexturePollResults[index]
             : g_state->guiTextureBusy;
}

VkResult FakeCreateGuiOwnershipSemaphore(VkDevice,
                                         const VkSemaphoreCreateInfo* createInfo,
                                         const VkAllocationCallbacks*,
                                         VkSemaphore* semaphore)
{
  const auto* type = static_cast<const VkSemaphoreTypeCreateInfo*>(createInfo->pNext);
  if (!type || type->semaphoreType != VK_SEMAPHORE_TYPE_TIMELINE || type->initialValue != 0)
    return VK_ERROR_INITIALIZATION_FAILED;
  *semaphore = reinterpret_cast<VkSemaphore>(0x7710 + ++g_state->guiSemaphoreCreates);
  return VK_SUCCESS;
}

void FakeDestroyGuiOwnershipSemaphore(VkDevice,
                                      VkSemaphore,
                                      const VkAllocationCallbacks*)
{
  ++g_state->guiSemaphoreDestroys;
}

VulkanLibplaceboApi Api()
{
  return {FakeCreateLog,
          FakeDestroyLog,
          FakeImport,
          FakeDestroyVulkan,
          FakeWrapGui,
          FakeDropGui,
          pl_vulkan_release_ex,
          pl_vulkan_hold_ex,
          FakeCreateGuiOwnershipSemaphore,
          FakeDestroyGuiOwnershipSemaphore,
          FakePollGuiTexture};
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
  EXPECT_TRUE(result.backend->TryShutdown());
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


namespace
{
class VulkanLibplaceboGuiImageTest : public Fixture
{
protected:
  TEST::DrawFixtureState imageState;
  void SetUp() override
  {
    Fixture::SetUp();
    TEST::g_state = &imageState;
  }
  void TearDown() override
  {
    TEST::g_state = nullptr;
    Fixture::TearDown();
  }

  std::unique_ptr<VulkanOwnedImage> MakeImage(
      GraphicsExecutionContextIdentity identity = Identity(),
      VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT,
      VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      VkDevice device = DeviceHandle)
  {
    auto result = CreateVulkanOwnedImage(TEST::ImageApi(), PhysicalDevice, device,
                                        {identity, format, {64, 48}, usage});
    return std::move(result.image);
  }

  bool Bind(VulkanLibplaceboBackend& backend)
  {
    return backend.BindExecutionDomain(
        {KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
         Identity().contextGeneration});
  }
};
} // namespace

TEST_F(VulkanLibplaceboGuiImageTest, RegistersExactNativeAllocationOnce)
{
  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto native = MakeImage();
  ASSERT_TRUE(native);
  const auto generation = native->Generation();
  const auto handle = native->Image();
  auto owner = VulkanLibplaceboGuiImage::Create(native);
  ASSERT_TRUE(owner);
  EXPECT_FALSE(native);
  ASSERT_TRUE(backend.backend->RegisterGuiImage(owner));
  EXPECT_TRUE(backend.backend->RegisterGuiImage(owner));
  EXPECT_EQ(state.guiWrapCalls, 1);
  EXPECT_EQ(state.guiWrap.image, handle);
  EXPECT_EQ(state.guiWrap.format, VK_FORMAT_R16G16B16A16_SFLOAT);
  EXPECT_EQ(state.guiWrap.width, 64);
  EXPECT_EQ(state.guiWrap.height, 48);
  EXPECT_EQ(state.guiWrap.usage, owner->Image()->Usage());
  EXPECT_FALSE(VulkanLibplaceboGuiImage::TakeNativeImage(owner));
  EXPECT_EQ(state.guiSemaphoreCreates, 1);
  // Exercise a backend object move, not merely a unique_ptr move.
  VulkanLibplaceboBackend moved(std::move(*backend.backend));
  EXPECT_TRUE(moved.RegisterGuiImage(owner));
  EXPECT_EQ(state.guiWrapCalls, 1);
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_EQ(state.guiDropCalls, 0);
  EXPECT_TRUE(moved.TryShutdown());
  EXPECT_EQ(state.guiDropCalls, 1);
  EXPECT_EQ(state.guiSemaphoreDestroys, 1);
  auto returned = VulkanLibplaceboGuiImage::TakeNativeImage(owner);
  ASSERT_TRUE(returned);
  EXPECT_FALSE(owner);
  EXPECT_EQ(returned->Generation(), generation);
  EXPECT_EQ(returned->Image(), handle);
}

TEST_F(VulkanLibplaceboGuiImageTest, BackendPinSurvivesThroughDrain)
{
  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto native = MakeImage();
  ASSERT_TRUE(native);
  auto owner = VulkanLibplaceboGuiImage::Create(native);
  ASSERT_TRUE(owner);
  ASSERT_TRUE(backend.backend->RegisterGuiImage(owner));
  const auto exactTexture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1235));
  state.watchedGuiImage = owner;
  owner.reset();
  EXPECT_FALSE(state.watchedGuiImage.expired());
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_TRUE(backend.backend->TryShutdown());
  ASSERT_EQ(state.guiTexturePollHandles.size(), 1U);
  EXPECT_EQ(state.guiTexturePollHandles.front(), exactTexture);
  EXPECT_EQ(state.guiTexturePollTimeouts.front(), 0U);
  EXPECT_EQ(state.wrapperDropsAtBackendDrain, 1);
  EXPECT_TRUE(state.nativePinAtBackendDrain);
  EXPECT_EQ(state.nativeDestroyAtBackendDrain, 0);
  EXPECT_TRUE(state.watchedGuiImage.expired());
  EXPECT_EQ(imageState.imageDestroy, 1);
  EXPECT_EQ(imageState.viewDestroy, 1);
  EXPECT_EQ(imageState.memoryFree, 1);
}

TEST_F(VulkanLibplaceboGuiImageTest, BusyExactWrapperDefersAllBackendAndNativeRetirement)
{
  TEST::RegisterDrawFixtureStateForDevice(DeviceHandle, imageState);
  struct DeviceStateRegistration
  {
    ~DeviceStateRegistration() { TEST::UnregisterDrawFixtureStateForDevice(DeviceHandle); }
  } deviceStateRegistration;

  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));

  auto firstNative = MakeImage();
  auto secondNative = MakeImage();
  ASSERT_TRUE(firstNative);
  ASSERT_TRUE(secondNative);
  const auto firstHandle = firstNative->Image();
  const auto secondHandle = secondNative->Image();
  auto first = VulkanLibplaceboGuiImage::Create(firstNative);
  auto second = VulkanLibplaceboGuiImage::Create(secondNative);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_TRUE(backend.backend->RegisterGuiImage(first));
  ASSERT_TRUE(backend.backend->RegisterGuiImage(second));
  const auto firstTexture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1235));
  const auto secondTexture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1236));
  state.guiTexturePollResults = {false, true};

  EXPECT_FALSE(backend.backend->TryShutdown());
  EXPECT_EQ(state.guiTexturePollHandles,
            (std::vector<pl_tex>{firstTexture, secondTexture}));
  EXPECT_EQ(state.guiTexturePollTimeouts, (std::vector<uint64_t>{0, 0}));
  EXPECT_EQ(state.guiDropCalls, 0);
  EXPECT_EQ(state.guiSemaphoreDestroys, 0);
  EXPECT_EQ(state.destroyCalls, 0);
  EXPECT_NE(backend.backend->Gpu(), nullptr);
  EXPECT_EQ(first->Image()->Image(), firstHandle);
  EXPECT_EQ(second->Image()->Image(), secondHandle);
  EXPECT_EQ(TEST::g_state->imageDestroy, 0);
  EXPECT_EQ(TEST::g_state->viewDestroy, 0);

  state.guiTexturePollResults.clear();
  state.guiTextureBusy = false;
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_EQ(state.guiDropCalls, 2);
  EXPECT_EQ(state.guiSemaphoreDestroys, 2);
  EXPECT_EQ(state.destroyCalls, 1);
  EXPECT_EQ(TEST::g_state->imageDestroy, 0);
  EXPECT_EQ(TEST::g_state->viewDestroy, 0);
  EXPECT_TRUE(VulkanLibplaceboGuiImage::TakeNativeImage(first));
  EXPECT_TRUE(VulkanLibplaceboGuiImage::TakeNativeImage(second));
  EXPECT_EQ(TEST::g_state->imageDestroy, 2);
  EXPECT_EQ(TEST::g_state->viewDestroy, 2);
}

TEST_F(VulkanLibplaceboGuiImageTest, RefusesConcurrentBackendAssociationAndRetainsImage)
{
  auto device = MakeDevice();
  auto first = CreateVulkanLibplaceboBackend(*device, Api());
  auto second = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(first.Succeeded());
  ASSERT_TRUE(second.Succeeded());
  ASSERT_TRUE(Bind(*first.backend));
  ASSERT_TRUE(Bind(*second.backend));
  auto native = MakeImage();
  ASSERT_TRUE(native);
  auto owner = VulkanLibplaceboGuiImage::Create(native);
  ASSERT_TRUE(owner);
  const auto generation = owner->Image()->Generation();
  ASSERT_TRUE(first.backend->RegisterGuiImage(owner));
  EXPECT_FALSE(second.backend->RegisterGuiImage(owner));
  EXPECT_EQ(state.guiWrapCalls, 1);
  EXPECT_TRUE(first.backend->TryShutdown());
  EXPECT_EQ(imageState.imageDestroy, 0);
  ASSERT_TRUE(second.backend->RegisterGuiImage(owner));
  EXPECT_EQ(state.guiWrapCalls, 2);
  EXPECT_TRUE(second.backend->TryShutdown());
  EXPECT_EQ(state.guiDropCalls, 2);
  EXPECT_EQ(state.guiSemaphoreCreates, 2);
  EXPECT_EQ(state.guiSemaphoreDestroys, 2);
  auto returned = VulkanLibplaceboGuiImage::TakeNativeImage(owner);
  ASSERT_TRUE(returned);
  EXPECT_EQ(returned->Generation(), generation);
}

TEST_F(VulkanLibplaceboGuiImageTest, InvalidAndFailedAdmissionPreserveOwner)
{
  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto wrongFormat = MakeImage(Identity(), VK_FORMAT_R8G8B8A8_UNORM);
  ASSERT_TRUE(wrongFormat);
  EXPECT_FALSE(VulkanLibplaceboGuiImage::Create(wrongFormat));
  EXPECT_TRUE(wrongFormat);
  auto wrongUsage = MakeImage(Identity(), VK_FORMAT_R16G16B16A16_SFLOAT,
                              VK_IMAGE_USAGE_SAMPLED_BIT);
  ASSERT_TRUE(wrongUsage);
  EXPECT_FALSE(VulkanLibplaceboGuiImage::Create(wrongUsage));
  EXPECT_TRUE(wrongUsage);
  auto wrongContext = MakeImage(Identity(18));
  ASSERT_TRUE(wrongContext);
  auto foreign = VulkanLibplaceboGuiImage::Create(wrongContext);
  ASSERT_TRUE(foreign);
  EXPECT_FALSE(backend.backend->RegisterGuiImage(foreign));
  auto wrongDevice = MakeImage(Identity(), VK_FORMAT_R16G16B16A16_SFLOAT,
                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               reinterpret_cast<VkDevice>(0x4321));
  ASSERT_TRUE(wrongDevice);
  auto foreignDevice = VulkanLibplaceboGuiImage::Create(wrongDevice);
  ASSERT_TRUE(foreignDevice);
  EXPECT_FALSE(backend.backend->RegisterGuiImage(foreignDevice));
  EXPECT_EQ(state.guiWrapCalls, 0);
  auto native = MakeImage();
  ASSERT_TRUE(native);
  auto owner = VulkanLibplaceboGuiImage::Create(native);
  ASSERT_TRUE(owner);
  state.wrapSucceeds = false;
  EXPECT_FALSE(backend.backend->RegisterGuiImage(owner));
  EXPECT_TRUE(owner->Image());
  EXPECT_EQ(state.guiWrapCalls, 1);
  state.wrapSucceeds = true;
  EXPECT_TRUE(backend.backend->RegisterGuiImage(owner));
  EXPECT_EQ(state.guiWrapCalls, 2);
  // The fake image API reuses a VkImage handle, even for another allocation
  // generation. Reject that ambiguity rather than wrapping the handle twice.
  auto aliasNative = MakeImage();
  ASSERT_TRUE(aliasNative);
  auto alias = VulkanLibplaceboGuiImage::Create(aliasNative);
  ASSERT_TRUE(alias);
  EXPECT_FALSE(backend.backend->RegisterGuiImage(alias));
  EXPECT_EQ(state.guiWrapCalls, 2);
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_EQ(state.guiDropCalls, 1);
}
