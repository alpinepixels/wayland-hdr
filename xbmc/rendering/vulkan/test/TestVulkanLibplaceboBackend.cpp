#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanDeferredRetirement.h"
#include "rendering/vulkan/VulkanGuiResourceRetirement.h"

#include "VulkanTestFixtureHelpers.h"

#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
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
  struct ReleaseRecord
  {
    pl_tex texture{};
    VkImageLayout layout{};
    uint32_t queueFamily{};
    pl_vulkan_sem semaphore{};
  };
  struct HoldRecord
  {
    pl_tex texture{};
    VkImageLayout layout{};
    pl_vulkan_sem semaphore{};
  };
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
  bool holdSucceeds{true};
  bool guiTextureBusy{};
  bool gpuFailed{};
  bool failGpuOnTexturePoll{};
  std::vector<bool> guiTexturePollResults;
  int guiWrapCalls{};
  int guiDropCalls{};
  int guiSemaphoreCreates{};
  int guiSemaphoreDestroys{};
  std::vector<pl_tex> guiTexturePollHandles;
  std::vector<uint64_t> guiTexturePollTimeouts;
  std::vector<pl_tex> guiTextures;
  std::vector<ReleaseRecord> guiReleases;
  std::vector<HoldRecord> guiHolds;
  std::vector<bool> guiTexturePollSawNativeHeld;
  std::vector<int> semaphoreDestroyCountsAtTextureDrop;
  std::vector<int> nativeDestroyCountsAtTextureDrop;
  std::unordered_map<pl_tex, bool> nativeHeld;
  int nativeDestroyAtBackendDrain{-1};
  int wrapperDropsAtBackendDrain{};
  pl_vulkan_wrap_params guiWrap{};
  std::weak_ptr<VulkanLibplaceboGuiImage> watchedGuiImage;
  bool nativePinAtBackendDrain{};
  std::deque<pl_fmt_t> outputFormats;
  std::deque<pl_tex_t> outputTextures;
  bool outputFormatCompatible{true};
  uint32_t outputFlushes{};
  uint32_t markerWaitCount{};
  VkSemaphore markerWaitSemaphore{};
  uint64_t markerWaitValue{};
  uint64_t markerSignalValue{};
};

FakeState* g_state{};

pl_log FakeCreateLog(int, const pl_log_params*)
{
  return g_state ? &g_state->log : nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeDeviceLostOnWaitIdle(VkDevice)
{
  return VK_ERROR_DEVICE_LOST;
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
  if (!g_state->wrapSucceeds)
    return nullptr;
  pl_tex texture{};
  if (params->format == VK_FORMAT_R8G8B8A8_UNORM)
  {
    auto& fmt = g_state->outputFormats.emplace_back();
    fmt.type = PL_FMT_UNORM;
    fmt.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
    fmt.num_components = g_state->outputFormatCompatible ? 4 : 3;
    for (int i = 0; i < 4; ++i)
    {
      fmt.component_depth[i] = 8;
      fmt.sample_order[i] = i;
    }
    auto& tex = g_state->outputTextures.emplace_back();
    tex.params.format = &fmt;
    tex.params.sampleable = true;
    tex.params.renderable = true;
    texture = &tex;
  }
  else
    texture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(0x1234 + g_state->guiWrapCalls));
  g_state->guiTextures.push_back(texture);
  g_state->nativeHeld[texture] = true;
  return texture;
}

void FakeDropGui(pl_gpu, pl_tex* texture)
{
  ++g_state->guiDropCalls;
  g_state->semaphoreDestroyCountsAtTextureDrop.push_back(g_state->guiSemaphoreDestroys);
  if (TEST::g_state)
    g_state->nativeDestroyCountsAtTextureDrop.push_back(TEST::g_state->imageDestroy);
  g_state->nativeHeld.erase(*texture);
  *texture = nullptr;
}

bool FakePollGuiTexture(pl_gpu, pl_tex texture, uint64_t timeout)
{
  const auto index = g_state->guiTexturePollHandles.size();
  g_state->guiTexturePollHandles.push_back(texture);
  g_state->guiTexturePollTimeouts.push_back(timeout);
  g_state->guiTexturePollSawNativeHeld.push_back(g_state->nativeHeld[texture]);
  if (g_state->failGpuOnTexturePoll)
    g_state->gpuFailed = true;
  return index < g_state->guiTexturePollResults.size()
             ? g_state->guiTexturePollResults[index]
             : g_state->guiTextureBusy;
}

void FakeReleaseGui(pl_gpu, const pl_vulkan_release_params* params)
{
  g_state->guiReleases.push_back(
      {params->tex, params->layout, params->qf, params->semaphore});
  g_state->nativeHeld[params->tex] = false;
}

bool FakeHoldGui(pl_gpu, const pl_vulkan_hold_params* params)
{
  g_state->guiHolds.push_back({params->tex, params->layout, params->semaphore});
  if (g_state->holdSucceeds)
    g_state->nativeHeld[params->tex] = true;
  return g_state->holdSucceeds;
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

void FakeFlushOutput(pl_gpu)
{
  ++g_state->outputFlushes;
}

VKAPI_ATTR VkResult VKAPI_CALL CaptureOutputMarker(VkQueue, uint32_t count,
                                                  const VkSubmitInfo* submit, VkFence)
{
  if (count != 1 || !submit || !submit->pNext)
    return VK_ERROR_INITIALIZATION_FAILED;
  const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(submit->pNext);
  if (timeline->signalSemaphoreValueCount != 1 || !timeline->pSignalSemaphoreValues)
    return VK_ERROR_INITIALIZATION_FAILED;
  g_state->markerWaitCount = submit->waitSemaphoreCount;
  g_state->markerWaitSemaphore = submit->waitSemaphoreCount ? submit->pWaitSemaphores[0]
                                                            : VK_NULL_HANDLE;
  g_state->markerWaitValue = timeline->waitSemaphoreValueCount ? timeline->pWaitSemaphoreValues[0] : 0;
  g_state->markerSignalValue = timeline->pSignalSemaphoreValues[0];
  return TEST::g_state->markerResult;
}

VulkanLibplaceboApi Api()
{
  return {FakeCreateLog,
          FakeDestroyLog,
          FakeImport,
          FakeDestroyVulkan,
          FakeWrapGui,
          FakeDropGui,
          FakeReleaseGui,
          FakeHoldGui,
          FakeCreateGuiOwnershipSemaphore,
          FakeDestroyGuiOwnershipSemaphore,
          FakePollGuiTexture,
          FakeFlushOutput,
          [](pl_gpu) { return g_state->gpuFailed; }};
}

GraphicsExecutionContextIdentity Identity(uint64_t generation = 17)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

std::unique_ptr<VulkanDevice> MakeDevice(GraphicsExecutionContextIdentity identity = Identity(),
                                         VkQueue graphicsQueue = QueueHandle,
                                         std::vector<std::string> extensions = {},
                                         PFN_vkDeviceWaitIdle waitIdle = vkDeviceWaitIdle)
{
  return std::make_unique<VulkanDevice>(
      Instance, PhysicalDevice, DeviceHandle, nullptr, 3, graphicsQueue == VK_NULL_HANDLE ? 4 : 3,
      graphicsQueue, QueueHandle, identity, std::move(extensions), UINT64_MAX,
      VulkanDynamicRenderingCommands{}, VK_API_VERSION_1_3, waitIdle);
}

struct Fixture : testing::Test
{
  FakeState state;

  void SetUp() override { g_state = &state; }
  void TearDown() override { g_state = nullptr; }
};
} // namespace

namespace KODI::RENDERING::VULKAN
{
class VulkanLibplaceboBackendTestAccess
{
public:
  static bool AssociateCompletedTarget(VulkanOffscreenTarget& target,
                                       VulkanLibplaceboBackend& backend)
  {
    if (!target.m_image || !target.m_image->IsValid())
      return false;
    target.m_image->CommitCompletedLayout(target.m_image->Layout(),
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return target.RegisterLibplaceboGuiImage(backend, true);
  }

  static std::shared_ptr<VulkanLibplaceboGuiImage> Image(
      const VulkanOffscreenTarget& target)
  {
    return target.m_guiImage;
  }

  static bool ReleaseAndHold(VulkanLibplaceboBackend& backend,
                             const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
                             const VulkanCompletionAuthority& completion)
  {
    return backend.ReleaseGuiImage(image, completion) && backend.HoldGuiImage(image);
  }

  static bool RecordCompletion(VulkanLibplaceboBackend& backend,
                               const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
                               const VulkanGpuCompletionDependency& dependency,
                               const VulkanCompletionAuthority& completion)
  {
    return backend.RecordGuiImageCompletion(image, dependency, completion);
  }

  static bool CompleteAccess(VulkanLibplaceboBackend& backend,
                             const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
                             const VulkanCompletionToken& token)
  {
    return backend.CompleteGuiImageAccess(image, token);
  }

  static bool AbandonForDeviceLoss(
      VulkanLibplaceboBackend& backend,
      const VulkanTerminalDeviceTeardownAuthority& authority)
  {
    return backend.AbandonGuiImagesForDeviceLoss(authority);
  }

  static bool PrepareTerminalRetirement(
      VulkanDeferredRetirement& retirement,
      const VulkanTerminalDeviceTeardownAuthority& authority)
  {
    return retirement.PrepareForTerminalTeardown(authority);
  }
};
} // namespace KODI::RENDERING::VULKAN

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
  state.watchedGuiImage = owner;
  owner.reset();
  EXPECT_FALSE(state.watchedGuiImage.expired());
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_TRUE(state.guiTexturePollTimeouts.empty());
  EXPECT_EQ(state.wrapperDropsAtBackendDrain, 1);
  EXPECT_TRUE(state.nativePinAtBackendDrain);
  EXPECT_EQ(state.nativeDestroyAtBackendDrain, 0);
  EXPECT_TRUE(state.watchedGuiImage.expired());
  EXPECT_EQ(imageState.imageDestroy, 1);
  EXPECT_EQ(imageState.viewDestroy, 1);
  EXPECT_EQ(imageState.memoryFree, 1);
}

TEST_F(VulkanLibplaceboGuiImageTest, BackendReplacementDrainsNativeHeldWrappersWithoutPolling)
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
  state.watchedGuiImage = first;
  state.guiTextureBusy = true; // Must be irrelevant for native-held wrappers.

  EXPECT_TRUE(backend.backend->CanShutdown());
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_TRUE(state.guiTexturePollTimeouts.empty());
  EXPECT_EQ(state.guiDropCalls, 2);
  EXPECT_EQ(state.guiSemaphoreDestroys, 2);
  EXPECT_EQ(state.destroyCalls, 1);
  EXPECT_EQ(state.wrapperDropsAtBackendDrain, 2);
  EXPECT_TRUE(state.nativePinAtBackendDrain);
  EXPECT_EQ(state.nativeDestroyAtBackendDrain, 0);
  EXPECT_EQ(TEST::g_state->imageDestroy, 0);
  EXPECT_EQ(TEST::g_state->viewDestroy, 0);
  EXPECT_EQ(first->Image()->Image(), firstHandle);
  EXPECT_EQ(second->Image()->Image(), secondHandle);
  EXPECT_TRUE(VulkanLibplaceboGuiImage::TakeNativeImage(first));
  EXPECT_TRUE(VulkanLibplaceboGuiImage::TakeNativeImage(second));
  EXPECT_EQ(TEST::g_state->imageDestroy, 2);
  EXPECT_EQ(TEST::g_state->viewDestroy, 2);
}

TEST_F(VulkanLibplaceboGuiImageTest,
       PermanentRetirementRetriesEachExactWrapperAndPinsBusyAllocation)
{
  TEST::RegisterDrawFixtureStateForDevice(DeviceHandle, imageState);
  struct DeviceStateRegistration
  {
    ~DeviceStateRegistration() { TEST::UnregisterDrawFixtureStateForDevice(DeviceHandle); }
  } deviceStateRegistration;

  auto device = MakeDevice(Identity(), QueueHandle, {}, FakeDeviceLostOnWaitIdle);
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  VulkanCommandPool commandPool(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0}, 1,
                               TEST::CommandApi());
  VulkanCompletionAuthority completion(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0},
                                       UINT64_MAX, TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanDeferredRetirement retirement(completion);

  auto makeRetiringTarget = [&]() -> std::unique_ptr<VulkanOffscreenTarget> {
    auto target = std::make_unique<VulkanOffscreenTarget>(MakeImage(), commandPool, completion,
                                                          Identity(), TEST::OffscreenApi());
    if (!target->Image() || target->State() != VulkanOffscreenTargetState::READY ||
        !VulkanLibplaceboBackendTestAccess::AssociateCompletedTarget(*target,
                                                                     *backend.backend))
      return {};
    return target;
  };

  auto first = makeRetiringTarget();
  auto second = makeRetiringTarget();
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_EQ(state.guiWrapCalls, 2);
  const auto firstTexture = state.guiTextures[0];
  const auto secondTexture = state.guiTextures[1];

  const auto completeNativeUse = [&](VulkanOffscreenTarget& target,
                                     VulkanCompletionToken& token) {
    const auto image = VulkanLibplaceboBackendTestAccess::Image(target);
    if (!VulkanLibplaceboBackendTestAccess::ReleaseAndHold(*backend.backend, image, completion))
      return false;
    VulkanGpuCompletionDependency dependency;
    const auto issue = completion.IssueMarkerWithDependency(dependency);
    if (issue != VulkanCompletionIssueStatus::SUCCESS)
      return false;
    if (!VulkanLibplaceboBackendTestAccess::RecordCompletion(*backend.backend, image, dependency,
                                                             completion))
      return false;
    token = dependency.Token();
    // Transfer the allocation with its reader still pending, as when the GUI
    // graph is destroyed. Only the deferred owner may reconcile this marker.
    return true;
  };

  VulkanCompletionToken firstToken;
  VulkanCompletionToken secondToken;
  imageState.counter = 0;
  ASSERT_TRUE(completeNativeUse(*first, firstToken));
  ASSERT_TRUE(completeNativeUse(*second, secondToken));
  ASSERT_EQ(state.guiHolds.size(), 2U);
  EXPECT_EQ(state.guiHolds[0].semaphore.value, 1U);
  EXPECT_EQ(state.guiHolds[1].semaphore.value, 1U);

  auto firstItem = MakeVulkanOffscreenTargetRetirement(std::move(first));
  auto secondItem = MakeVulkanOffscreenTargetRetirement(std::move(second));
  ASSERT_TRUE(firstItem);
  ASSERT_TRUE(secondItem);
  ASSERT_TRUE(retirement.Retire(firstToken, std::move(firstItem)));
  ASSERT_TRUE(retirement.Retire(secondToken, std::move(secondItem)));
  ASSERT_EQ(retirement.PendingCount(), 2U);

  // The accepted render completion tokens gate the first retirement attempt.
  retirement.Poll();
  EXPECT_EQ(state.guiReleases.size(), 2U);
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_EQ(retirement.PendingCount(), 2U);
  EXPECT_FALSE(backend.backend->CanShutdown());
  imageState.counter = secondToken.timelineValue;
  retirement.Poll();
  ASSERT_EQ(state.guiReleases.size(), 4U); // two native reads, then two retire releases
  EXPECT_EQ(state.guiReleases[2].texture, firstTexture);
  EXPECT_EQ(state.guiReleases[3].texture, secondTexture);
  EXPECT_EQ(state.guiReleases[2].semaphore.sem, state.guiHolds[0].semaphore.sem);
  EXPECT_EQ(state.guiReleases[2].semaphore.value, 1U);
  EXPECT_EQ(state.guiReleases[3].semaphore.sem, state.guiHolds[1].semaphore.sem);
  EXPECT_EQ(state.guiReleases[3].semaphore.value, 1U);
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_EQ(imageState.imageDestroy, 0);

  // One wrapper remains busy; the other exact wrapper completes independently.
  state.guiTexturePollResults = {true, false};
  retirement.Poll();
  ASSERT_EQ(state.guiTexturePollHandles,
            (std::vector<pl_tex>{firstTexture, secondTexture}));
  EXPECT_EQ(state.guiTexturePollTimeouts, (std::vector<uint64_t>{0, 0}));
  EXPECT_EQ(state.guiTexturePollSawNativeHeld, (std::vector<bool>{false, false}));
  EXPECT_EQ(state.guiDropCalls, 1);
  EXPECT_EQ(state.guiSemaphoreDestroys, 1);
  EXPECT_EQ(retirement.PendingCount(), 1U);
  EXPECT_EQ(imageState.imageDestroy, 1);
  EXPECT_EQ(state.semaphoreDestroyCountsAtTextureDrop, (std::vector<int>{0}));
  EXPECT_EQ(state.nativeDestroyCountsAtTextureDrop, (std::vector<int>{0}));
  EXPECT_FALSE(backend.backend->CanShutdown());

  state.guiTexturePollResults.clear();
  state.guiTextureBusy = false;
  retirement.Poll();
  EXPECT_EQ(state.guiTexturePollHandles,
            (std::vector<pl_tex>{firstTexture, secondTexture, firstTexture}));
  EXPECT_EQ(state.guiTexturePollSawNativeHeld, (std::vector<bool>{false, false, false}));
  EXPECT_EQ(state.guiDropCalls, 2);
  EXPECT_EQ(state.guiSemaphoreDestroys, 2);
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(imageState.imageDestroy, 2);
  EXPECT_EQ(imageState.viewDestroy, 2);
  EXPECT_EQ(imageState.memoryFree, 2);
  EXPECT_EQ(state.semaphoreDestroyCountsAtTextureDrop, (std::vector<int>{0, 1}));
  EXPECT_EQ(state.nativeDestroyCountsAtTextureDrop, (std::vector<int>{0, 1}));

  // A terminal device loss after a retirement release was accepted but the
  // wrapper still reports busy must abandon the exact native allocation. It
  // must not retry release, poll a lost-device texture, or destroy the native
  // image as though GPU completion had been observed.
  auto lostTarget = makeRetiringTarget();
  auto secondLostTarget = makeRetiringTarget();
  ASSERT_TRUE(lostTarget);
  ASSERT_TRUE(secondLostTarget);
  const auto firstLostTexture = state.guiTextures[2];
  const auto secondLostTexture = state.guiTextures[3];
  VulkanCompletionToken lostToken;
  VulkanCompletionToken secondLostToken;
  ASSERT_TRUE(completeNativeUse(*lostTarget, lostToken));
  ASSERT_TRUE(completeNativeUse(*secondLostTarget, secondLostToken));
  auto lostItem = MakeVulkanOffscreenTargetRetirement(std::move(lostTarget));
  auto secondLostItem = MakeVulkanOffscreenTargetRetirement(std::move(secondLostTarget));
  ASSERT_TRUE(lostItem);
  ASSERT_TRUE(secondLostItem);
  ASSERT_TRUE(retirement.Retire(lostToken, std::move(lostItem)));
  ASSERT_TRUE(retirement.Retire(secondLostToken, std::move(secondLostItem)));
  imageState.counter = secondLostToken.timelineValue;
  retirement.Poll(); // both exact completions are observed; each release is issued once
  ASSERT_EQ(state.guiReleases.size(), 8U);
  state.guiTextureBusy = true;
  retirement.Poll(); // both native returns remain unresolved
  ASSERT_EQ(state.guiTexturePollHandles.size(), 5U);
  EXPECT_EQ(state.guiTexturePollHandles[3], firstLostTexture);
  EXPECT_EQ(state.guiTexturePollHandles[4], secondLostTexture);
  EXPECT_EQ(state.guiTexturePollTimeouts[3], 0U);
  EXPECT_EQ(state.guiTexturePollTimeouts[4], 0U);
  EXPECT_EQ(state.guiTexturePollSawNativeHeld[3], false);
  EXPECT_EQ(state.guiTexturePollSawNativeHeld[4], false);
  const auto releaseCountBeforeLoss = state.guiReleases.size();
  const auto pollCountBeforeLoss = state.guiTexturePollHandles.size();
  const auto imageDestroyBeforeLoss = imageState.imageDestroy;
  const auto memoryFreeBeforeLoss = imageState.memoryFree;

  auto attempt = device->EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::AbandonForDeviceLoss(*backend.backend,
                                                                      *attempt.authority));
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::PrepareTerminalRetirement(
      retirement, *attempt.authority));
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(state.guiReleases.size(), releaseCountBeforeLoss);
  EXPECT_EQ(state.guiTexturePollHandles.size(), pollCountBeforeLoss);
  EXPECT_EQ(imageState.imageDestroy, imageDestroyBeforeLoss);
  EXPECT_EQ(imageState.memoryFree, memoryFreeBeforeLoss);
  EXPECT_TRUE(backend.backend->CanShutdown());
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_EQ(state.guiTexturePollHandles.size(), pollCountBeforeLoss);
  EXPECT_EQ(state.guiDropCalls, 4);
  EXPECT_EQ(state.guiSemaphoreDestroys, 4);
  EXPECT_EQ(imageState.imageDestroy, imageDestroyBeforeLoss);
  EXPECT_EQ(imageState.memoryFree, memoryFreeBeforeLoss);
}

TEST_F(VulkanLibplaceboGuiImageTest, DeferredRetirementCannotReconcileBeyondAdmittedMarker)
{
  TEST::RegisterDrawFixtureStateForDevice(DeviceHandle, imageState);
  struct DeviceStateRegistration
  {
    ~DeviceStateRegistration() { TEST::UnregisterDrawFixtureStateForDevice(DeviceHandle); }
  } deviceStateRegistration;

  auto device = MakeDevice(Identity(), QueueHandle, {}, FakeDeviceLostOnWaitIdle);
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  VulkanCommandPool commandPool(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0}, 1,
                               TEST::CommandApi());
  VulkanCompletionAuthority completion(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0},
                                       UINT64_MAX, TEST::CompletionApi());
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanDeferredRetirement retirement(completion);
  auto target = std::make_unique<VulkanOffscreenTarget>(MakeImage(), commandPool, completion,
                                                        Identity(), TEST::OffscreenApi());
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::AssociateCompletedTarget(*target,
                                                                          *backend.backend));
  auto image = VulkanLibplaceboBackendTestAccess::Image(*target);
  VulkanGpuCompletionDependency first, second;
  imageState.counter = 0;
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::ReleaseAndHold(*backend.backend, image,
                                                               completion));
  ASSERT_EQ(completion.IssueMarkerWithDependency(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::RecordCompletion(*backend.backend, image, first,
                                                                  completion));
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::ReleaseAndHold(*backend.backend, image,
                                                               completion));
  ASSERT_EQ(completion.IssueMarkerWithDependency(second), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::RecordCompletion(*backend.backend, image, second,
                                                                  completion));
  image.reset();
  ASSERT_LT(first.Token().timelineValue, second.Token().timelineValue);
  auto item = MakeVulkanOffscreenTargetRetirement(std::move(target));
  ASSERT_TRUE(retirement.Retire(first.Token(), std::move(item)));
  // Even a later observed counter does not upgrade this item's admitted bound.
  imageState.counter = second.Token().timelineValue;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 1U);
  EXPECT_EQ(state.guiReleases.size(), 2U);
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_FALSE(backend.backend->CanShutdown());

  auto attempt = device->EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::AbandonForDeviceLoss(*backend.backend,
                                                                      *attempt.authority));
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::PrepareTerminalRetirement(retirement,
                                                                          *attempt.authority));
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  EXPECT_EQ(imageState.imageDestroy, 0);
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


TEST_F(VulkanLibplaceboGuiImageTest, OutputWriteReusesExactAllocationAndWaitsForOwnership)
{
  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto completionApi = TEST::CompletionApi();
  completionApi.queueSubmit = CaptureOutputMarker;
  VulkanCompletionAuthority completion(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0},
                                       UINT64_MAX, completionApi);
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandPool commands(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0}, 1,
                             TEST::CommandApi());
  constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  auto native = MakeImage(Identity(), VK_FORMAT_R8G8B8A8_UNORM, usage);
  ASSERT_TRUE(native);
  const auto image = native->Image();
  const auto view = native->View();
  const auto generation = native->Generation();
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(std::move(native), commands,
                                                               completion, Identity(), TEST::OffscreenApi()));
  auto pool = std::make_unique<VulkanOutputTargetPool>(std::move(targets), completion, Identity(),
                                                      VkExtent2D{64, 48}, VK_FORMAT_R8G8B8A8_UNORM, 1);
  ASSERT_TRUE(pool->IsValid());
  imageState.counter = 0;
  pl_tex firstTexture{};
  VulkanOutputTargetHandle firstHandle;
  for (uint64_t cycle = 1; cycle <= 2; ++cycle)
  {
    VulkanOutputTargetLease lease;
    ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
    EXPECT_EQ(lease.View().image, image);
    EXPECT_EQ(lease.View().imageView, view);
    EXPECT_EQ(lease.Handle().imageGeneration, generation);
    if (cycle == 1)
      firstHandle = lease.Handle();
    else
      EXPECT_NE(firstHandle, lease.Handle());
    const auto texture = lease.BeginLibplaceboWrite(*backend.backend);
    ASSERT_NE(texture, nullptr);
    if (cycle == 1)
      firstTexture = texture;
    EXPECT_EQ(firstTexture, texture);
    EXPECT_EQ(state.guiWrapCalls, 1);
    EXPECT_EQ(state.guiWrap.image, image);
    EXPECT_EQ(state.guiWrap.usage, usage);
    EXPECT_EQ(lease.BeginLibplaceboWrite(*backend.backend), nullptr);
    EXPECT_EQ(lease.ReleaseAcquired(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
    EXPECT_FALSE(backend.backend->CanShutdown());
    EXPECT_FALSE(pool->PrepareForLibplaceboRetirement());
    ASSERT_EQ(lease.FinishLibplaceboWrite(), VulkanOutputTargetPoolStatus::PENDING);
    ASSERT_EQ(state.guiHolds.size(), cycle);
    EXPECT_EQ(state.guiHolds.back().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    EXPECT_EQ(state.guiHolds.back().semaphore.value, cycle);
    EXPECT_EQ(state.markerWaitCount, 1U);
    EXPECT_EQ(state.markerWaitSemaphore, state.guiHolds.back().semaphore.sem);
    EXPECT_EQ(state.markerWaitValue, cycle);
    EXPECT_EQ(state.outputFlushes, cycle);
    EXPECT_EQ(lease.FinishLibplaceboWrite(), VulkanOutputTargetPoolStatus::INVALID_HANDLE);
    EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::PENDING);
    EXPECT_FALSE(backend.backend->CanShutdown());
    EXPECT_FALSE(pool->HasFreeTarget());
    imageState.counter = state.markerSignalValue;
    ASSERT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
    EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    EXPECT_TRUE(backend.backend->CanShutdown());
    ASSERT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  }
  ASSERT_EQ(state.guiReleases.size(), 2U);
  EXPECT_EQ(state.guiReleases[0].layout, VK_IMAGE_LAYOUT_UNDEFINED);
  EXPECT_EQ(state.guiReleases[1].layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  EXPECT_EQ(state.guiReleases[1].semaphore.value, 1U);
  EXPECT_EQ(imageState.imageCreate, 1);
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_FALSE(pool->PrepareForLibplaceboRetirement());
  EXPECT_FALSE(pool->HasFreeTarget());
  VulkanOutputTargetLease revoked;
  EXPECT_EQ(pool->Acquire(revoked), VulkanOutputTargetPoolStatus::INVALID_POOL);
  state.guiTextureBusy = true;
  EXPECT_FALSE(pool->PrepareForLibplaceboRetirement());
  EXPECT_EQ(state.guiDropCalls, 0);
  EXPECT_FALSE(backend.backend->CanShutdown());
  state.guiTextureBusy = false;
  ASSERT_TRUE(pool->PrepareForLibplaceboRetirement());
  EXPECT_EQ(state.guiReleases.size(), 3U);
  EXPECT_EQ(state.guiTexturePollHandles, (std::vector<pl_tex>{firstTexture, firstTexture}));
  EXPECT_EQ(state.guiTexturePollSawNativeHeld, (std::vector<bool>{false, false}));
  EXPECT_EQ(state.guiDropCalls, 1);
  EXPECT_EQ(state.guiSemaphoreDestroys, 1);
  EXPECT_TRUE(backend.backend->CanShutdown());
  pool.reset();
  EXPECT_EQ(imageState.imageDestroy, 1);
  EXPECT_EQ(imageState.viewDestroy, 1);
  EXPECT_TRUE(backend.backend->TryShutdown());
}

TEST_F(VulkanLibplaceboGuiImageTest, FinalOutputRetirementWaitsForExactReleasedWrapper)
{
  auto device = MakeDevice();
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto completionApi = TEST::CompletionApi();
  completionApi.queueSubmit = CaptureOutputMarker;
  VulkanCompletionAuthority completion(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0},
                                       UINT64_MAX, completionApi);
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandPool commands(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0}, 1,
                             TEST::CommandApi());
  constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  auto native = MakeImage(Identity(), VK_FORMAT_R8G8B8A8_UNORM, usage);
  ASSERT_TRUE(native);
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(std::move(native), commands,
                                                               completion, Identity(), TEST::OffscreenApi()));
  auto pool = std::make_unique<VulkanOutputTargetPool>(std::move(targets), completion, Identity(),
                                                      VkExtent2D{64, 48}, VK_FORMAT_R8G8B8A8_UNORM, 1);
  ASSERT_TRUE(pool->IsValid());
  // This fixture defaults to counter 2; a fresh completion semaphore starts at zero.
  imageState.counter = 0;
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool->Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  const auto texture = lease.BeginLibplaceboWrite(*backend.backend);
  ASSERT_NE(texture, nullptr);
  EXPECT_FALSE(pool->PrepareForLibplaceboRetirement(true));
  EXPECT_TRUE(state.guiTexturePollHandles.empty());
  ASSERT_EQ(lease.FinishLibplaceboWrite(), VulkanOutputTargetPoolStatus::PENDING);
  EXPECT_EQ(state.markerSignalValue, 1U);
  EXPECT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::PENDING);
  imageState.counter = state.markerSignalValue;
  ASSERT_EQ(lease.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
  ASSERT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
  ASSERT_FALSE(pool->HasOutstandingOwnership());
  const auto releasesBeforeRetirement = state.guiReleases.size();
  state.guiTexturePollResults = {true, true, false};
  state.failGpuOnTexturePoll = true;
  // Failure during the first exact wait must retain the wrapper, semaphore,
  // native allocation and the already-issued release (no duplicate release).
  EXPECT_FALSE(pool->PrepareForLibplaceboRetirement(true));
  EXPECT_EQ(state.guiReleases.size(), releasesBeforeRetirement + 1);
  EXPECT_EQ(state.guiTexturePollTimeouts, (std::vector<uint64_t>{UINT64_MAX}));
  EXPECT_EQ(state.guiDropCalls, 0);
  EXPECT_EQ(state.guiSemaphoreDestroys, 0);
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_FALSE(pool->HasFreeTarget());
  // Synthetic recovery tests re-entry to the same released wrapper; a real
  // failed GPU remains on its existing separate terminal-device route.
  state.failGpuOnTexturePoll = false;
  state.gpuFailed = false;
  ASSERT_TRUE(pool->PrepareForLibplaceboRetirement(true));
  EXPECT_EQ(state.guiReleases.size(), releasesBeforeRetirement + 1);
  EXPECT_EQ(state.guiTexturePollHandles, (std::vector<pl_tex>{texture, texture, texture}));
  EXPECT_EQ(state.guiTexturePollTimeouts,
            (std::vector<uint64_t>{UINT64_MAX, UINT64_MAX, UINT64_MAX}));
  EXPECT_EQ(state.guiTexturePollSawNativeHeld, (std::vector<bool>{false, false, false}));
  EXPECT_EQ(state.guiDropCalls, 1);
  EXPECT_EQ(state.guiSemaphoreDestroys, 1);
  EXPECT_EQ(state.semaphoreDestroyCountsAtTextureDrop.back(), 0);
  EXPECT_EQ(state.nativeDestroyCountsAtTextureDrop.back(), 0);
  EXPECT_EQ(imageState.imageDestroy, 0);
  pool.reset();
  EXPECT_EQ(imageState.imageDestroy, 1);
  EXPECT_TRUE(backend.backend->TryShutdown());
}

TEST_F(VulkanLibplaceboGuiImageTest, OutputWriteRejectsIncompatibleFormatAndContainsMarkerFailure)
{
  auto device = MakeDevice(Identity(), QueueHandle, {}, FakeDeviceLostOnWaitIdle);
  auto backend = CreateVulkanLibplaceboBackend(*device, Api());
  ASSERT_TRUE(backend.Succeeded());
  ASSERT_TRUE(Bind(*backend.backend));
  auto completionApi = TEST::CompletionApi();
  completionApi.queueSubmit = CaptureOutputMarker;
  VulkanCompletionAuthority completion(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0},
                                       UINT64_MAX, completionApi);
  ASSERT_EQ(completion.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandPool commands(DeviceHandle, device->QueueAuthority(), Identity(), {3, 0}, 1,
                             TEST::CommandApi());
  constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  auto native = MakeImage(Identity(), VK_FORMAT_R8G8B8A8_UNORM, usage);
  ASSERT_TRUE(native);
  const auto image = native->Image();
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(std::move(native), commands,
                                                               completion, Identity(), TEST::OffscreenApi()));
  VulkanOutputTargetPool pool(std::move(targets), completion, Identity(), {64, 48},
                              VK_FORMAT_R8G8B8A8_UNORM, 1);
  VulkanOutputTargetLease lease;
  ASSERT_EQ(pool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
  state.outputFormatCompatible = false;
  EXPECT_EQ(lease.BeginLibplaceboWrite(*backend.backend), nullptr);
  EXPECT_EQ(state.guiReleases.size(), 0U);
  EXPECT_EQ(state.guiDropCalls, 1);
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_EQ(lease.View().image, image);
  EXPECT_TRUE(backend.backend->CanShutdown());
  state.outputFormatCompatible = true;
  ASSERT_NE(lease.BeginLibplaceboWrite(*backend.backend), nullptr);
  imageState.counter = 0;
  imageState.markerResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(lease.FinishLibplaceboWrite(), VulkanOutputTargetPoolStatus::CONTAINED);
  EXPECT_FALSE(lease.IsValid());
  EXPECT_FALSE(pool.HasFreeTarget());
  EXPECT_FALSE(backend.backend->CanShutdown());
  EXPECT_FALSE(pool.PrepareForLibplaceboRetirement());
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_EQ(state.guiDropCalls, 1);
  auto terminal = device->EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(terminal.authority.has_value());
  ASSERT_EQ(terminal.authority->Disposition(), VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  ASSERT_TRUE(VulkanLibplaceboBackendTestAccess::AbandonForDeviceLoss(*backend.backend,
                                                                    *terminal.authority));
  EXPECT_TRUE(backend.backend->TryShutdown());
  EXPECT_EQ(imageState.imageDestroy, 0);
  EXPECT_EQ(state.guiDropCalls, 2);
  EXPECT_EQ(state.guiTexturePollHandles.size(), 0U);
}
