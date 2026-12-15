#include "VulkanLibplaceboBackend.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "VulkanCompletionAuthority.h"
#include "VulkanLibplaceboSubmitTrace.h"
#include "utils/FlightRecorder.h"
#if defined(KODI_VULKAN_HOST_QUALIFICATION)
#include <cstdio>
#else
#include "utils/log.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <utility>
#include <vector>

#include <libplacebo/gpu.h>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic<uint64_t> g_nextLibplaceboExecutionId{1};

using OutputStorage = KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetFormat;
OutputStorage OutputStorageFormat(VkFormat format) noexcept
{
  switch (format)
  {
    case VK_FORMAT_R16G16B16A16_SFLOAT: return OutputStorage::FLOAT_RGBA_16;
    case VK_FORMAT_R8G8B8A8_UNORM: return OutputStorage::UNORM_RGBA_8;
    case VK_FORMAT_B8G8R8A8_UNORM: return OutputStorage::UNORM_BGRA_8;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return OutputStorage::UNORM_A2B10G10R10;
    // A2R10 has a different channel order; do not reinterpret it as A2B10.
    default: return OutputStorage::NONE;
  }
}

bool OutputLayoutSupported(VkImageLayout layout) noexcept
{
  return layout == VK_IMAGE_LAYOUT_UNDEFINED ||
         layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
         layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
         layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
}
#if PL_API_VER >= 351
bool CompiledCacheEnabled() noexcept
{
  const char* value = std::getenv("KODI_VULKAN_LIBPLACEBO_CACHE");
  return value == nullptr || std::strcmp(value, "1") == 0;
}

VulkanLibplaceboCompiledCacheStore& CompiledCacheStore()
{
  static VulkanLibplaceboCompiledCacheStore store;
  return store;
}
#endif
// libplacebo explains a failed pl_render_image only through its log. Route warnings and errors;
// without this a render failure reaches Kodi as an unexplained BACKEND_ERROR.
void VulkanLibplaceboLog(void* /*priv*/, enum pl_log_level level, const char* msg)
{
#if defined(KODI_VULKAN_HOST_QUALIFICATION)
  // The standalone host qualification has no application logger.
  std::fprintf(stderr, "vulkan-libplacebo [%s]: %s\n",
               level <= PL_LOG_ERR ? "error" : "warning",
               msg ? msg : "");
#else
  CLog::Log(level <= PL_LOG_ERR ? LOGERROR : LOGWARNING, "vulkan-libplacebo: {}", msg);
#endif
}
bool ValidFeatures(const VkPhysicalDeviceFeatures2& features,
                   const VkPhysicalDeviceVulkan12Features& features12,
                   const VkPhysicalDeviceVulkan13Features& features13)
{
  return features.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
         features.pNext == &features12 &&
         features12.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES &&
         features12.hostQueryReset == VK_TRUE && features12.timelineSemaphore == VK_TRUE &&
         features12.pNext == &features13 &&
         features13.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES &&
         features13.dynamicRendering == VK_TRUE;
}
} // namespace

#if PL_API_VER >= 351
VulkanLibplaceboCompiledCache::VulkanLibplaceboCompiledCache()
{
  pl_cache_params params{};
  // No borrowed backend log: the cache outlives an individual GPU import.
  params.max_total_size = MaxBytes;
  m_cache = pl_cache_create(&params);
}

VulkanLibplaceboCompiledCache::~VulkanLibplaceboCompiledCache()
{
  if (m_cache != nullptr)
    pl_cache_destroy(&m_cache);
}

std::shared_ptr<VulkanLibplaceboCompiledCache> VulkanLibplaceboCompiledCacheStore::Acquire(
    const VulkanLibplaceboCompiledCacheKey& key)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_cache && m_key == key)
    return m_cache;

  auto cache = std::make_shared<VulkanLibplaceboCompiledCache>();
  if (cache->Get() == nullptr)
    return {};
  m_key = key;
  m_cache = cache;
  return cache;
}
#endif

std::shared_ptr<VulkanLibplaceboGuiImage> VulkanLibplaceboGuiImage::Create(
    std::unique_ptr<VulkanOwnedImage>& image) noexcept
{
  constexpr auto required = VulkanGuiWorkingTargetContract::USAGE;
  if (!image || !image->IsValid() || image->Format() != VulkanGuiWorkingTargetContract::FORMAT ||
      (image->Usage() & required) != required)
    return {};
  try
  {
    // Allocate both the owner and its control block before consuming the image.
    auto owner = std::shared_ptr<VulkanLibplaceboGuiImage>(new VulkanLibplaceboGuiImage);
    owner->m_image = std::move(image);
    return owner;
  }
  catch (...)
  {
    return {};
  }
}

std::shared_ptr<VulkanLibplaceboGuiImage> VulkanLibplaceboGuiImage::CreateOutput(
    std::unique_ptr<VulkanOwnedImage>& image) noexcept
{
  constexpr auto required = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if (!image || !image->IsValid() || OutputStorageFormat(image->Format()) == OutputStorage::NONE ||
      (image->Usage() & required) != required)
    return {};
  try
  {
    auto owner = std::shared_ptr<VulkanLibplaceboGuiImage>(new VulkanLibplaceboGuiImage);
    owner->m_outputImage = true;
    owner->m_image = std::move(image);
    return owner;
  }
  catch (...)
  {
    return {};
  }
}

std::unique_ptr<VulkanOwnedImage> VulkanLibplaceboGuiImage::TakeNativeImage(
    std::shared_ptr<VulkanLibplaceboGuiImage>& owner) noexcept
{
  if (!owner || owner.use_count() != 1 || owner->m_backend || owner->m_texture ||
      owner->m_ownershipSemaphore != VK_NULL_HANDLE || owner->m_accessActive ||
      owner->m_libplaceboOwned || owner->m_contained || owner->m_openReadAccesses != 0 ||
      !owner->m_pendingReadCompletions.empty() || owner->m_outputCompletion.IsValid())
    return {};
  auto image = std::move(owner->m_image);
  owner.reset();
  return image;
}

VulkanLibplaceboWsiImage::~VulkanLibplaceboWsiImage()
{
  Reset();
}

void VulkanLibplaceboWsiImage::Reset() noexcept
{
  // Never destroy a wrapper whose exact producer return is still unresolved.
  if (m_activeSerial)
    std::terminate();
  if (m_texture)
  {
    m_destroy(m_gpu, &m_texture);
    if (m_texture)
      std::terminate();
  }
  m_gpu = nullptr;
  m_destroy = nullptr;
  m_returned = false;
  m_used = false;
}

VulkanLibplaceboBackend::VulkanLibplaceboBackend(const VulkanDevice& device,
                                                 VulkanLibplaceboApi api)
  : m_device(&device),
    m_identity(device.ExecutionContext()),
    m_api(api)
{
}

VulkanLibplaceboBackend::~VulkanLibplaceboBackend()
{
  // Runtime retirement must call CanShutdown() while it can still retain this
  // backend. Destroying the C++ owner after an unresolved wrapper transaction
  // would leave both the native image and its backend association unowned.
  if (!TryShutdown())
    std::terminate();
}

VulkanLibplaceboBackend::VulkanLibplaceboBackend(VulkanLibplaceboBackend&& other) noexcept
#if PL_API_VER >= 351
  : m_compiledCache{}
#endif
{
  // A live or unresolved wrapper access keeps its backend address stable. A
  // rejected move leaves the source object intact and the destination empty.
  if (other.HasActiveGuiAccess())
    return;
  m_device = other.m_device;
  m_identity = other.m_identity;
  m_api = other.m_api;
  m_log = std::exchange(other.m_log, nullptr);
  m_vulkan = std::exchange(other.m_vulkan, nullptr);
  m_gpu = std::exchange(other.m_gpu, nullptr);
  m_guiImages = std::exchange(other.m_guiImages, {});
  m_wsiImages = std::exchange(other.m_wsiImages, {});
#if PL_API_VER >= 351
  m_compiledCache = std::move(other.m_compiledCache);
#endif
  m_executionDomain = other.m_executionDomain;
  m_submitTraceRegistration = std::exchange(other.m_submitTraceRegistration, 0);
  m_libplaceboExecutionId = other.m_libplaceboExecutionId;
  m_initializationStatus = other.m_initializationStatus;
  for (const auto& image : m_guiImages)
    image->m_backend = this;
  other.m_device = nullptr;
}

VulkanLibplaceboBackend& VulkanLibplaceboBackend::operator=(
    VulkanLibplaceboBackend&& other) noexcept
{
  if (this != &other)
  {
    if (HasActiveGuiAccess() || other.HasActiveGuiAccess())
      return *this;
    if (!TryShutdown())
      return *this;
    m_device = other.m_device;
    m_identity = other.m_identity;
    m_api = other.m_api;
    m_log = std::exchange(other.m_log, nullptr);
    m_vulkan = std::exchange(other.m_vulkan, nullptr);
    m_gpu = std::exchange(other.m_gpu, nullptr);
    m_guiImages = std::exchange(other.m_guiImages, {});
    m_wsiImages = std::exchange(other.m_wsiImages, {});
#if PL_API_VER >= 351
    m_compiledCache = std::move(other.m_compiledCache);
#endif
    m_executionDomain = other.m_executionDomain;
    m_submitTraceRegistration = std::exchange(other.m_submitTraceRegistration, 0);
    m_libplaceboExecutionId = other.m_libplaceboExecutionId;
    m_initializationStatus = other.m_initializationStatus;
    for (const auto& image : m_guiImages)
      image->m_backend = this;
    other.m_device = nullptr;
  }
  return *this;
}

KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot VulkanLibplaceboBackend::Snapshot() const
{
  KODI::VIDEO::LIBPLACEBO::LibplaceboBackendCapabilities capabilities;
  if (m_gpu != nullptr)
  {
    capabilities.externalImageImport = true;
    capabilities.explicitCompletionEvidence = true;
    capabilities.renderTargetProvider = true;
    capabilities.maxExternalImagePlanes = PL_MAX_PLANES;
    capabilities.dmaBufTextureImport = (m_gpu->import_caps.tex & PL_HANDLE_DMA_BUF) != 0;
    capabilities.dmaBufModifierQuery = true;
  }
  return {m_log,
          m_gpu,
          m_identity,
          capabilities,
          m_gpu != nullptr && m_executionDomain.IsValid(),
          m_executionDomain};
}

bool VulkanLibplaceboBackend::UsesNativeLibplaceboVulkanApi() const noexcept
{
  // pl_vulkan_unwrap is only safe for a context created by libplacebo's own
  // Vulkan importer. Injected API contexts used by tests/embedders may expose
  // opaque stand-ins that are valid for their adapter but not for unwrap.
  return m_gpu != nullptr && m_api.importVulkan == pl_vulkan_import;
}

bool VulkanLibplaceboBackend::BindExecutionDomain(
    KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomain domain) noexcept
{
  if (!domain.IsValid() ||
      domain.kind !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE ||
      domain.generation != m_identity.contextGeneration)
    return false;
  if (m_executionDomain.IsValid())
    return m_executionDomain == domain;
  m_executionDomain = domain;
  return true;
}

bool VulkanLibplaceboBackend::Initialize()
{
  if (m_vulkan != nullptr)
    return m_gpu != nullptr;
  if (m_device == nullptr || m_device->Instance() == VK_NULL_HANDLE ||
      m_device->PhysicalDevice() == VK_NULL_HANDLE || m_device->Get() == VK_NULL_HANDLE ||
      !m_device->ExecutionContext().IsValid() ||
      m_device->ExecutionContext().backendType != GraphicsBackendType::VULKAN ||
      !m_device->QueueAuthority().Contains({m_device->GraphicsFamily(), 0}) ||
      m_api.createLog == nullptr || m_api.destroyLog == nullptr || m_api.importVulkan == nullptr ||
      m_api.destroyVulkan == nullptr)
  {
    m_initializationStatus = VulkanLibplaceboBackendStatus::IMPORT_PARAMETER_CONTRACT_INVALID;
    return false;
  }

  VkPhysicalDeviceVulkan12Features features12{};
  features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  features12.hostQueryReset = VK_TRUE;
  features12.timelineSemaphore = VK_TRUE;
  VkPhysicalDeviceVulkan13Features features13{};
  features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  features13.dynamicRendering = VK_TRUE;
  features12.pNext = &features13;
  VkPhysicalDeviceFeatures2 features{};
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.pNext = &features12;

  const auto& enabledExtensions = m_device->EnabledDeviceExtensions();
  std::vector<const char*> extensionNames;
  extensionNames.reserve(enabledExtensions.size());
  for (const auto& extension : enabledExtensions)
    extensionNames.push_back(extension.c_str());
  const auto callbacks = MakeLibplaceboQueueCallbacks(m_device->QueueAuthority());
  if (m_api.importVulkan == pl_vulkan_import && KODI::UTILS::FlightRecorderIsEnabled())
    m_libplaceboExecutionId = g_nextLibplaceboExecutionId.fetch_add(1, std::memory_order_relaxed);
  const auto queue = m_device->QueueAuthority().Queue({m_device->GraphicsFamily(), 0});
  if (!queue)
  {
    m_initializationStatus = VulkanLibplaceboBackendStatus::GRAPHICS_QUEUE_NOT_REGISTERED;
    return false;
  }
  if (m_libplaceboExecutionId != 0)
  {
    m_submitTraceRegistration = RegisterLibplaceboSubmitTrace(
        m_device->Instance(), m_device->Get(), vkGetInstanceProcAddr, *queue,
        {m_device->GraphicsFamily(), 0}, m_libplaceboExecutionId,
        m_device->ExecutionContext().physicalDevice.value,
        m_device->ExecutionContext().contextGeneration);
    if (!m_submitTraceRegistration)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::LIBPLACEBO_SUBMISSION, KODI::UTILS::FlightEvent::DEFER, 0,
          static_cast<uint16_t>(KODI::UTILS::FlightLibplaceboSubmitReason::INTERCEPT_UNAVAILABLE),
          {m_libplaceboExecutionId, m_device->ExecutionContext().physicalDevice.value,
           m_device->ExecutionContext().contextGeneration,
           static_cast<uint64_t>(reinterpret_cast<uintptr_t>(m_device->Get()))});
  }
  pl_vulkan_import_params params{};
  params.instance = m_device->Instance();
  params.get_proc_addr =
      m_submitTraceRegistration ? LibplaceboTraceGetInstanceProcAddr() : vkGetInstanceProcAddr;
  params.phys_device = m_device->PhysicalDevice();
  params.device = m_device->Get();
  params.extensions = extensionNames.data();
  params.num_extensions = static_cast<int>(extensionNames.size());
  params.queue_graphics.index = m_device->GraphicsFamily();
  params.queue_graphics.count = 1;
  params.queue_compute = {};
  params.queue_transfer = {};
  params.features = &features;
  params.lock_queue = callbacks.lock_queue;
  params.unlock_queue = callbacks.unlock_queue;
  params.queue_ctx = callbacks.queue_context;
  params.max_api_version = m_device->ApiVersion();

  if (params.instance == VK_NULL_HANDLE || params.phys_device == VK_NULL_HANDLE ||
      params.device == VK_NULL_HANDLE || params.extensions == nullptr ||
      params.num_extensions <= 0 || params.queue_graphics.count != 1 ||
      !ValidFeatures(features, features12, features13) || params.lock_queue == nullptr ||
      params.unlock_queue == nullptr || params.queue_ctx == nullptr)
  {
    UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
    m_initializationStatus = VulkanLibplaceboBackendStatus::IMPORT_PARAMETER_CONTRACT_INVALID;
    return false;
  }

  pl_log_params logParams{};
  logParams.log_cb = VulkanLibplaceboLog;
  logParams.log_level = PL_LOG_WARN;
  m_log = m_api.createLog(PL_API_VER, &logParams);
  if (m_log == nullptr)
  {
    UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
    m_initializationStatus = VulkanLibplaceboBackendStatus::LIBPLACEBO_IMPORT_FAILED;
    return false;
  }

  m_vulkan = m_api.importVulkan(m_log, &params);
  if (m_vulkan == nullptr)
  {
    UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
    pl_log log = std::exchange(m_log, nullptr);
    m_api.destroyLog(&log);
    m_initializationStatus = VulkanLibplaceboBackendStatus::LIBPLACEBO_IMPORT_FAILED;
    return false;
  }
  m_gpu = m_vulkan->gpu;
  if (m_gpu == nullptr)
  {
    m_api.destroyVulkan(&m_vulkan);
    UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
    pl_log log = std::exchange(m_log, nullptr);
    m_api.destroyLog(&log);
    m_initializationStatus = VulkanLibplaceboBackendStatus::LIBPLACEBO_GPU_MISSING;
    return false;
  }
#if PL_API_VER >= 351
  // Injected qualification contexts are opaque stand-ins, not native pl_gpu objects.
  if (UsesNativeLibplaceboVulkanApi() && CompiledCacheEnabled())
  {
    try
    {
      VkPhysicalDeviceProperties properties{};
      vkGetPhysicalDeviceProperties(m_device->PhysicalDevice(), &properties);
      VulkanLibplaceboCompiledCacheKey key{};
      std::copy_n(properties.pipelineCacheUUID, key.pipelineUuid.size(), key.pipelineUuid.begin());
      key.vendor = properties.vendorID;
      key.device = properties.deviceID;
      key.driver = properties.driverVersion;
      key.apiVersion = m_device->ApiVersion();
      m_compiledCache = CompiledCacheStore().Acquire(key);
      if (m_compiledCache)
        pl_gpu_set_cache(m_gpu, m_compiledCache->Get());
    }
    catch (const std::bad_alloc&)
    {
      // A cache allocation failure must not prevent ordinary rendering.
    }
  }
#endif
  m_initializationStatus = VulkanLibplaceboBackendStatus::SUCCESS;
  return true;
}

bool VulkanLibplaceboBackend::RegisterGuiImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image, bool allowNewRegistration) noexcept
{
  return image && !image->m_outputImage && RegisterNativeImage(image, allowNewRegistration);
}

bool VulkanLibplaceboBackend::RegisterOutputImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image, OutputFormatValidator validate) noexcept
{
  return image && image->m_outputImage && validate && RegisterNativeImage(image, true, validate);
}

bool VulkanLibplaceboBackend::RegisterNativeImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image, bool allowNewRegistration,
    OutputFormatValidator validate) noexcept
{
  if (!image || !image->m_image || !image->m_image->IsValid() || !m_gpu || !m_vulkan ||
      !m_executionDomain.IsValid() || !m_api.wrapGuiImage || !m_api.destroyGuiTexture ||
      !m_api.createGuiOwnershipSemaphore || !m_api.destroyGuiOwnershipSemaphore ||
      !m_api.pollGuiTexture ||
      image->m_contained || image->m_retirementState !=
                                 VulkanLibplaceboGuiImage::RetirementState::NONE ||
      (!UsesNativeLibplaceboVulkanApi() &&
       (m_api.wrapGuiImage == pl_vulkan_wrap || m_api.destroyGuiTexture == pl_tex_destroy)))
    return false;
  const auto& native = *image->m_image;
  if (native.ExecutionContext() != m_identity || native.Device() != m_vulkan->device ||
      native.PhysicalDevice() != m_vulkan->phys_device)
    return false;
  for (const auto& registered : m_guiImages)
  {
    if (registered == image)
      return !image->m_contained && image->m_backend == this && image->m_texture != nullptr &&
             image->m_ownershipSemaphore != VK_NULL_HANDLE;
    // Never wrap the same physical handle twice, even with a different owner.
    if (registered->m_image->Image() == native.Image())
      return false;
  }
  // An association in another backend remains exclusive until that backend has
  // destroyed its wrapper and drained its internal references.
  if (image->m_accessActive || image->m_libplaceboOwned || image->m_openReadAccesses != 0 ||
      !image->m_pendingReadCompletions.empty() || image->m_texture || !allowNewRegistration)
    return false;
  const auto extent = native.Extent();
  if (extent.width == 0 || extent.height == 0 ||
      extent.width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      extent.height > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    return false;

  VkSemaphoreTypeCreateInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
  timelineInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo semaphoreInfo{};
  semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  semaphoreInfo.pNext = &timelineInfo;
  VkSemaphore ownershipSemaphore{};
  if (m_api.createGuiOwnershipSemaphore(m_device->Get(), &semaphoreInfo, nullptr,
                                        &ownershipSemaphore) != VK_SUCCESS ||
      ownershipSemaphore == VK_NULL_HANDLE)
    return false;
  try
  {
    m_guiImages.push_back(image);
  }
  catch (...)
  {
    m_api.destroyGuiOwnershipSemaphore(m_device->Get(), ownershipSemaphore, nullptr);
    return false;
  }
  pl_vulkan_wrap_params params{};
  params.image = native.Image();
  params.width = static_cast<int>(extent.width);
  params.height = static_cast<int>(extent.height);
  params.format = native.Format();
  params.usage = native.Usage();
  image->m_texture = m_api.wrapGuiImage(m_gpu, &params);
  if (!image->m_texture)
  {
    m_guiImages.pop_back();
    m_api.destroyGuiOwnershipSemaphore(m_device->Get(), ownershipSemaphore, nullptr);
    return false;
  }
  image->m_backend = this;
  image->m_ownershipSemaphore = ownershipSemaphore;
  image->m_ownershipSignalValue = 0;
  // This is a newly wrapped, never released texture. Reading its immutable
  // format metadata is not a texture operation; no GPU work can reference it.
  if (image->m_outputImage &&
      (!validate || !validate(OutputStorageFormat(native.Format()), image->m_texture)))
  {
    m_api.destroyGuiTexture(m_gpu, &image->m_texture);
    if (image->m_texture)
    {
      image->m_contained = true;
      return false;
    }
    m_api.destroyGuiOwnershipSemaphore(m_device->Get(), ownershipSemaphore, nullptr);
    image->m_ownershipSemaphore = VK_NULL_HANDLE;
    image->m_backend = nullptr;
    m_guiImages.pop_back();
    return false;
  }
  return true;
}

bool VulkanLibplaceboBackend::CanReleaseOutputImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionAuthority& completion) const noexcept
{
  return image && image->m_outputImage && image->m_image && image->m_image->IsValid() &&
         image->m_backend == this && image->m_texture && m_gpu && m_device && m_vulkan &&
         m_api.releaseGuiImage && m_api.holdGuiImage && m_api.flushOutput &&
         image->m_ownershipSemaphore != VK_NULL_HANDLE &&
         image->m_ownershipSignalValue != UINT64_MAX &&
         image->m_retirementState == VulkanLibplaceboGuiImage::RetirementState::NONE &&
         !image->m_contained && !image->m_accessActive && !image->m_libplaceboOwned &&
         !image->m_outputCompletion.IsValid() && image->m_openReadAccesses == 0 &&
         image->m_pendingReadCompletions.empty() && OutputLayoutSupported(image->m_image->Layout()) &&
         completion.ExecutionContext() == m_identity && completion.Device() == m_device->Get() &&
         completion.QueueAuthority() == &m_device->QueueAuthority() &&
         completion.QueueCoordinate() == VulkanQueueCoordinate{m_device->GraphicsFamily(), 0} &&
         m_device->QueueAuthority().Contains(completion.QueueCoordinate()) &&
         std::find(m_guiImages.begin(), m_guiImages.end(), image) != m_guiImages.end();
}

pl_tex VulkanLibplaceboBackend::RegisterWsiWrapper(
    std::shared_ptr<VulkanLibplaceboWsiImage>& owner, VkImage image, VkExtent2D extent,
    VkFormat format, VkImageUsageFlags usage, OutputFormatValidator validate) noexcept
{
  if (!validate || !UsesNativeLibplaceboVulkanApi() || !m_api.wrapGuiImage || !m_api.destroyGuiTexture ||
      !m_api.releaseGuiImage || !m_api.holdGuiImage || !m_api.flushOutput ||
      !image || !extent.width || !extent.height ||
      extent.width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      extent.height > static_cast<uint32_t>(std::numeric_limits<int>::max()))
    return nullptr;
  if (owner && owner->m_texture)
    return owner->m_gpu == m_gpu && !owner->m_activeSerial ? owner->m_texture : nullptr;
  // The old backend, if any, must have detached its wrapper before replacement.
  try
  {
    auto wrapper = std::make_shared<VulkanLibplaceboWsiImage>();
    m_wsiImages.erase(std::remove_if(m_wsiImages.begin(), m_wsiImages.end(),
                                    [](const auto& weak) { return weak.expired(); }),
                      m_wsiImages.end());
    pl_vulkan_wrap_params params{};
    params.image = image;
    params.width = static_cast<int>(extent.width);
    params.height = static_cast<int>(extent.height);
    params.format = format;
    params.usage = usage;
    wrapper->m_gpu = m_gpu;
    wrapper->m_destroy = m_api.destroyGuiTexture;
    wrapper->m_texture = m_api.wrapGuiImage(m_gpu, &params);
    if (!validate(OutputStorageFormat(format), wrapper->m_texture))
      return nullptr;
    m_wsiImages.emplace_back(wrapper);
    owner = std::move(wrapper);
    return owner->m_texture;
  }
  catch (...)
  {
    return nullptr;
  }
}

void VulkanLibplaceboBackend::ReleaseNativeTexture(pl_tex texture, VkImageLayout layout,
                                                    VulkanCompletionWait wait) noexcept
{
  pl_vulkan_release_params params{};
  params.tex = texture;
  params.layout = layout;
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  params.semaphore = {wait.semaphore, wait.value};
  m_api.releaseGuiImage(m_gpu, &params);
}

bool VulkanLibplaceboBackend::HoldNativeTexture(pl_tex texture, VkImageLayout layout,
                                                VulkanCompletionWait signal) noexcept
{
  m_api.flushOutput(m_gpu);
  pl_vulkan_hold_params params{};
  params.tex = texture;
  params.layout = layout;
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  params.semaphore = {signal.semaphore, signal.value};
  return m_api.holdGuiImage(m_gpu, &params);
}

bool VulkanLibplaceboBackend::ReleaseOutputImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionAuthority& completion) noexcept
{
  if (!CanReleaseOutputImage(image, completion))
    return false;
  const VulkanCompletionWait wait = image->m_ownershipSignalValue
      ? VulkanCompletionWait{image->m_ownershipSemaphore, image->m_ownershipSignalValue}
      : VulkanCompletionWait{};
  image->m_accessActive = true;
  image->m_libplaceboOwned = true;
  ReleaseNativeTexture(image->m_texture, image->m_image->Layout(), wait);
  return true;
}

bool VulkanLibplaceboBackend::HoldOutputImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept
{
  if (!image || !image->m_outputImage || image->m_backend != this || !image->m_texture ||
      !image->m_accessActive || !image->m_libplaceboOwned || image->m_contained ||
      !m_gpu || !m_api.flushOutput || !m_api.holdGuiImage ||
      image->m_ownershipSemaphore == VK_NULL_HANDLE || image->m_ownershipSignalValue == UINT64_MAX)
    return false;
  const uint64_t value = image->m_ownershipSignalValue + 1;
  if (!HoldNativeTexture(image->m_texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         {image->m_ownershipSemaphore, value}))
  {
    ContainGuiImage(image);
    return false;
  }
  image->m_ownershipSignalValue = value;
  image->m_libplaceboOwned = false;
  // The pool retains accessActive until its exact accepted marker is observed.
  return true;
}

bool VulkanLibplaceboBackend::ReleaseGuiImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionAuthority& completion) noexcept
{
  if (!image || image->m_outputImage || !image->m_image || !image->m_image->IsValid() ||
      !m_gpu || !m_vulkan || !m_device || !m_executionDomain.IsValid() || !m_api.releaseGuiImage ||
      image->m_contained || image->m_backend != this ||
      image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE ||
      !image->m_texture || image->m_ownershipSemaphore == VK_NULL_HANDLE ||
      image->m_image->ExecutionContext() != m_identity ||
      image->m_image->Device() != m_device->Get() ||
      image->m_image->PhysicalDevice() != m_device->PhysicalDevice() ||
      image->m_image->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      completion.ExecutionContext() != m_identity || completion.Device() != m_device->Get() ||
      completion.QueueAuthority() != &m_device->QueueAuthority() ||
      completion.QueueCoordinate() != VulkanQueueCoordinate{m_device->GraphicsFamily(), 0} ||
      !m_device->QueueAuthority().Contains(completion.QueueCoordinate()) ||
      std::find(m_guiImages.begin(), m_guiImages.end(), image) == m_guiImages.end())
    return false;

  if (image->m_openReadAccesses != 0)
  {
    if (!image->m_libplaceboOwned || !image->m_accessActive ||
        image->m_openReadAccesses == std::numeric_limits<uint32_t>::max())
      return false;
    ++image->m_openReadAccesses;
    return true;
  }
  if (image->m_libplaceboOwned)
    return false;

  pl_vulkan_release_params params{};
  params.tex = image->m_texture;
  params.layout = image->m_image->Layout();
  // Kodi and the imported libplacebo GPU use the same serialized graphics queue
  // authority. No queue-family transfer or extra semaphore is needed here.
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  // A previous hold may still be pending. Its stable per-image timeline value
  // is the exact dependency for this release; the first access follows the
  // GUI pool's already-observed native completion and needs no wait semaphore.
  if (image->m_ownershipSignalValue != 0)
    params.semaphore = {image->m_ownershipSemaphore, image->m_ownershipSignalValue};
  m_api.releaseGuiImage(m_gpu, &params);
  image->m_openReadAccesses = 1;
  image->m_accessActive = true;
  image->m_libplaceboOwned = true;
  return true;
}

bool VulkanLibplaceboBackend::HoldGuiImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept
{
  if (!image || image->m_outputImage || !image->m_image || !image->m_image->IsValid() ||
      !m_gpu || !m_vulkan || !m_api.holdGuiImage || image->m_openReadAccesses == 0 || !image->m_libplaceboOwned ||
      image->m_contained ||
      image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE ||
      !image->m_texture ||
      image->m_ownershipSemaphore == VK_NULL_HANDLE ||
      image->m_ownershipSignalValue == std::numeric_limits<uint64_t>::max() ||
      image->m_image->ExecutionContext() != m_identity ||
      image->m_image->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
      std::find(m_guiImages.begin(), m_guiImages.end(), image) == m_guiImages.end())
    return false;

  --image->m_openReadAccesses;
  if (image->m_openReadAccesses != 0)
    return true;

  const uint64_t signalValue = image->m_ownershipSignalValue + 1;

  pl_vulkan_hold_params params{};
  params.tex = image->m_texture;
  params.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  params.out_layout = nullptr;
  params.qf = VK_QUEUE_FAMILY_IGNORED;
  params.semaphore = {image->m_ownershipSemaphore, signalValue};
  if (!m_api.holdGuiImage(m_gpu, &params))
  {
    // A false return does not provide a usable native-ownership proof.
    ContainGuiImage(image);
    return false;
  }

  image->m_ownershipSignalValue = signalValue;
  image->m_libplaceboOwned = false;
  return true;
}

bool VulkanLibplaceboBackend::RecordGuiImageCompletion(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanGpuCompletionDependency& dependency,
    const VulkanCompletionAuthority& completion) noexcept
{
  if (!image || image->m_outputImage || !image->m_image || !image->m_texture || image->m_backend != this ||
      !image->m_accessActive || image->m_contained || !dependency.IsValid() || !m_device ||
      image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE ||
      completion.ExecutionContext() != m_identity || completion.Device() != m_device->Get() ||
      completion.QueueAuthority() != &m_device->QueueAuthority() ||
      completion.QueueCoordinate() != VulkanQueueCoordinate{m_device->GraphicsFamily(), 0} ||
      !m_device->QueueAuthority().Contains(completion.QueueCoordinate()) ||
      std::find(m_guiImages.begin(), m_guiImages.end(), image) == m_guiImages.end())
    return false;
  const auto& token = dependency.Token();
  if (!token.IsValid() || token.executionContext != m_identity ||
      token.queue != completion.QueueCoordinate() || token.semaphore != completion.Semaphore() ||
      std::find(image->m_pendingReadCompletions.begin(),
                image->m_pendingReadCompletions.end(), token) !=
          image->m_pendingReadCompletions.end())
    return false;
  try
  {
    image->m_pendingReadCompletions.push_back(token);
  }
  catch (...)
  {
    return false;
  }
  return true;
}

bool VulkanLibplaceboBackend::CompleteGuiImageAccess(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionToken& token) noexcept
{
  if (!image || image->m_outputImage || !image->m_image || !image->m_texture || image->m_backend != this ||
      image->m_contained || !image->m_accessActive || !token.IsValid() ||
      image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE ||
      std::find(m_guiImages.begin(), m_guiImages.end(), image) == m_guiImages.end())
    return false;
  const auto pending = std::find(image->m_pendingReadCompletions.begin(),
                                 image->m_pendingReadCompletions.end(), token);
  if (pending == image->m_pendingReadCompletions.end())
    return false;
  image->m_pendingReadCompletions.erase(pending);
  image->m_accessActive = image->m_openReadAccesses != 0 ||
                          !image->m_pendingReadCompletions.empty() || image->m_contained;
  return true;
}

bool VulkanLibplaceboBackend::HasGuiImageCompletion(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionToken& token) const noexcept
{
  return image && image->m_backend == this && token.IsValid() &&
         std::find(image->m_pendingReadCompletions.begin(),
                   image->m_pendingReadCompletions.end(), token) !=
             image->m_pendingReadCompletions.end();
}

bool VulkanLibplaceboBackend::HasActiveGuiAccess() const noexcept
{
  if (std::any_of(m_wsiImages.begin(), m_wsiImages.end(), [](const auto& weak) {
        const auto image = weak.lock();
        return image && image->m_activeSerial != 0;
      }))
    return true;
  return std::any_of(m_guiImages.begin(), m_guiImages.end(), [](const auto& image) {
    return image && (image->m_accessActive || image->m_libplaceboOwned || image->m_contained ||
                     image->m_outputCompletion.IsValid() || image->m_openReadAccesses != 0 ||
                     !image->m_pendingReadCompletions.empty());
  });
}

void VulkanLibplaceboBackend::ContainGuiImage(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept
{
  if (image)
  {
    image->m_accessActive = false;
    image->m_contained = true;
  }
}

bool VulkanLibplaceboBackend::PrepareGuiImageForPermanentRetirement(
    const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
    const VulkanCompletionToken* completed,
    bool waitForFinalShutdown) noexcept
{
  if (!image || image->m_backend != this || !m_gpu || !m_vulkan || !m_device ||
      !image->m_image || !image->m_image->IsValid() || !image->m_texture ||
      image->m_ownershipSemaphore == VK_NULL_HANDLE || !m_api.releaseGuiImage ||
      !m_api.pollGuiTexture || !m_api.destroyGuiTexture ||
      !m_api.destroyGuiOwnershipSemaphore ||
      (waitForFinalShutdown && (!m_api.gpuFailed || m_api.gpuFailed(m_gpu))))
    return false;

  const auto registered = std::find(m_guiImages.begin(), m_guiImages.end(), image);
  if (registered == m_guiImages.end())
    return false;

  if (image->m_retirementState == VulkanLibplaceboGuiImage::RetirementState::NONE)
  {
    // A destroyed GUI pool cannot observe its former pending consumers.
    // Reconcile their accepted markers using the deferred owner's admitted
    // and observed bound, without another counter query or a host wait.
    // Never infer completion of an open, contained, or unmarked access.
    if (image->m_contained || image->m_libplaceboOwned || image->m_openReadAccesses != 0 ||
        image->m_outputCompletion.IsValid() ||
        (image->m_outputImage ? !OutputLayoutSupported(image->m_image->Layout())
                             : image->m_image->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
      return false;
    if (!image->m_pendingReadCompletions.empty())
    {
      if (!image->m_accessActive || !completed || !completed->IsValid() ||
          completed->executionContext != m_identity ||
          completed->queue != VulkanQueueCoordinate{m_device->GraphicsFamily(), 0} ||
          std::any_of(image->m_pendingReadCompletions.begin(),
                      image->m_pendingReadCompletions.end(), [&](const auto& pending) {
                        return !pending.IsValid() ||
                               pending.executionContext != completed->executionContext ||
                               pending.queue != completed->queue ||
                               pending.semaphore != completed->semaphore ||
                               pending.timelineValue > completed->timelineValue;
                      }))
        return false;
      // Validate the complete set before mutating it. These are the same
      // exact reader records normally reconciled by VulkanGuiTargetPool::Poll.
      while (!image->m_pendingReadCompletions.empty())
      {
        const auto pending = image->m_pendingReadCompletions.back();
        if (!CompleteGuiImageAccess(image, pending))
          return false;
      }
    }
    if (image->m_accessActive)
      return false;

    pl_vulkan_release_params params{};
    params.tex = image->m_texture;
    params.layout = image->m_image->Layout();
    params.qf = VK_QUEUE_FAMILY_IGNORED;
    if (image->m_ownershipSignalValue != 0)
      params.semaphore = {image->m_ownershipSemaphore, image->m_ownershipSignalValue};

    // Mark the image unavailable before handing the exact wrapper back. The
    // persistent semaphore remains alive until after wrapper destruction.
    image->m_retirementState = VulkanLibplaceboGuiImage::RetirementState::RELEASE_ISSUED;
    image->m_libplaceboOwned = true;
    m_api.releaseGuiImage(m_gpu, &params);
    if (!waitForFinalShutdown)
      return false;
  }

  if (image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::RELEASE_ISSUED ||
      !image->m_libplaceboOwned || image->m_accessActive || image->m_contained ||
      image->m_openReadAccesses != 0 || !image->m_pendingReadCompletions.empty())
    return false;

  // During ordinary replacement, never block the owner. At final shutdown,
  // there is no next render opportunity: wait on this exact released wrapper
  // before destroying it. pl_tex_poll may return busy even with an unbounded
  // wait, so repeat only that blocking wait, not a zero-timeout owner poll.
  // Device failure is not a completion certificate.
  if (waitForFinalShutdown)
  {
    for (;;)
    {
      if (m_api.gpuFailed(m_gpu))
        return false;
      const bool busy = m_api.pollGuiTexture(m_gpu, image->m_texture, UINT64_MAX);
      if (m_api.gpuFailed(m_gpu))
        return false;
      if (!busy)
        break;
    }
  }
  else if (m_api.pollGuiTexture(m_gpu, image->m_texture, 0))
    return false;

  m_api.destroyGuiTexture(m_gpu, &image->m_texture);
  if (image->m_texture != nullptr)
  {
    // The handle did not transfer back through the API contract. Keep the
    // native owner and backend association contained; never poll this handle
    // again as though wrapper destruction had succeeded.
    image->m_contained = true;
    return false;
  }

  m_api.destroyGuiOwnershipSemaphore(m_device->Get(), image->m_ownershipSemaphore, nullptr);
  image->m_ownershipSemaphore = VK_NULL_HANDLE;
  image->m_ownershipSignalValue = 0;
  image->m_backend = nullptr;
  image->m_libplaceboOwned = false;
  image->m_retirementState = VulkanLibplaceboGuiImage::RetirementState::RETIRED;
  m_guiImages.erase(registered);
  return true;
}

bool VulkanLibplaceboBackend::CanShutdown() const noexcept
{
  if (HasActiveGuiAccess())
    return false;
  if (!m_guiImages.empty() && !m_gpu)
    return false;
  for (const auto& image : m_guiImages)
  {
    const bool deviceLost = image && image->m_retirementState ==
                                          VulkanLibplaceboGuiImage::RetirementState::
                                              DEVICE_LOST_ABANDONED;
    if (!image || image->m_backend != this || !image->m_texture ||
        image->m_ownershipSemaphore == VK_NULL_HANDLE || !image->m_image ||
        !m_api.destroyGuiTexture ||
        (deviceLost
             ? (image->m_image->IsValid() || image->m_contained || image->m_libplaceboOwned ||
                image->m_accessActive || image->m_openReadAccesses != 0 ||
                !image->m_pendingReadCompletions.empty())
             : (image->m_contained || image->m_libplaceboOwned || image->m_accessActive ||
                image->m_openReadAccesses != 0 || !image->m_pendingReadCompletions.empty() ||
                image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE)))
      return false;
  }
  // These wrappers are native-held after all exact GUI reader completions have
  // retired. libplacebo forbids pl_tex_* queries on a held wrapper (except
  // destruction). Backend replacement therefore drops the held wrappers and
  // drains the imported backend below before releasing the native image pins.
  // pl_tex_poll belongs only to the separate permanent-image retirement route,
  // after that exact image has been released to libplacebo.
  return true;
}

bool VulkanLibplaceboBackend::AbandonGuiImagesForDeviceLoss(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!authority.IsValid() ||
      authority.Disposition() != VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN ||
      !m_device || authority.Device() != m_device->Get() ||
      authority.ExecutionContext() != m_identity)
    return false;

  // Validate the complete owner set before changing any image. This terminal
  // path issues no libplacebo operation and does not claim GPU completion.
  for (const auto& image : m_guiImages)
  {
    if (!image || image->m_backend != this || !image->m_image || !image->m_texture ||
        image->m_ownershipSemaphore == VK_NULL_HANDLE ||
        (image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::NONE &&
         image->m_retirementState != VulkanLibplaceboGuiImage::RetirementState::RELEASE_ISSUED &&
         image->m_retirementState !=
             VulkanLibplaceboGuiImage::RetirementState::DEVICE_LOST_ABANDONED))
      return false;
  }

  for (const auto& image : m_guiImages)
  {
    image->m_image->AbandonForDeviceTeardown();
    image->m_openReadAccesses = 0;
    image->m_pendingReadCompletions.clear();
    image->m_outputCompletion = {};
    image->m_accessActive = false;
    image->m_libplaceboOwned = false;
    image->m_contained = false;
    image->m_retirementState =
        VulkanLibplaceboGuiImage::RetirementState::DEVICE_LOST_ABANDONED;
  }
  return true;
}

void VulkanLibplaceboBackend::Shutdown() noexcept
{
  if (!TryShutdown())
    std::terminate();
}

bool VulkanLibplaceboBackend::TryShutdown() noexcept
{
  // Preflight every exact wrapper before changing any ownership. A busy image
  // leaves the backend, semaphore, wrapper and native allocation intact for
  // the existing owner to revisit on a later retirement opportunity.
  if (!CanShutdown())
    return false;
  // Backend replacement is distinct from permanent image retirement. Every wrapper
  // is native-held here, so destroy wrappers, drain the imported backend, and only
  // then release the backend's allocation pins. Do not poll a native-held texture.
  for (const auto& image : m_guiImages)
  {
    // The exact wrapper passed preflight above. pl_tex_destroy synchronously
    // releases its host resources and clears the caller's handle; the native
    // image remains pinned by m_guiImages until after the backend is drained.
    m_api.destroyGuiTexture(m_gpu, &image->m_texture);
  }
  for (const auto& weak : m_wsiImages)
    if (const auto image = weak.lock())
      image->Reset();
  m_wsiImages.clear();
  m_gpu = nullptr;
  pl_vulkan vulkan = std::exchange(m_vulkan, nullptr);
  pl_log log = std::exchange(m_log, nullptr);
  if (vulkan != nullptr)
    m_api.destroyVulkan(&vulkan);
  for (const auto& image : m_guiImages)
  {
    image->m_texture = nullptr;
    if (image->m_ownershipSemaphore != VK_NULL_HANDLE && m_device &&
        m_api.destroyGuiOwnershipSemaphore)
      m_api.destroyGuiOwnershipSemaphore(m_device->Get(), image->m_ownershipSemaphore, nullptr);
    image->m_ownershipSemaphore = VK_NULL_HANDLE;
    image->m_ownershipSignalValue = 0;
    image->m_backend = nullptr;
    image->m_openReadAccesses = 0;
    image->m_pendingReadCompletions.clear();
    image->m_outputCompletion = {};
    image->m_accessActive = false;
    image->m_libplaceboOwned = false;
    // Backend replacement retires only this backend's wrapper. The native
    // allocation remains owned by its caller and may be registered with the
    // successor backend. Permanent-image retirement removes the image above;
    // device-loss containment remains terminal and is not made reusable.
    if (image->m_retirementState !=
        VulkanLibplaceboGuiImage::RetirementState::DEVICE_LOST_ABANDONED)
      image->m_retirementState = VulkanLibplaceboGuiImage::RetirementState::NONE;
  }
  m_guiImages.clear();
#if PL_API_VER >= 351
  // All GPU objects using the cache are destroyed before releasing this lease.
  m_compiledCache.reset();
#endif
  UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
  if (log != nullptr)
    m_api.destroyLog(&log);
  return true;
}

VulkanLibplaceboBackendResult CreateVulkanLibplaceboBackend(const VulkanDevice& device,
                                                            VulkanLibplaceboApi api)
{
  VulkanLibplaceboBackendResult result;
  if (device.Instance() == VK_NULL_HANDLE || device.PhysicalDevice() == VK_NULL_HANDLE ||
      device.Get() == VK_NULL_HANDLE)
  {
    result.status = VulkanLibplaceboBackendStatus::INVALID_INSTANCE_OR_DEVICE;
    result.diagnostic = "caller-owned Vulkan instance/device handles are invalid";
    return result;
  }
  if (!device.ExecutionContext().IsValid() ||
      device.ExecutionContext().backendType != GraphicsBackendType::VULKAN ||
      device.ExecutionContext() != device.QueueAuthority().ExecutionContext())
  {
    result.status = VulkanLibplaceboBackendStatus::INVALID_EXECUTION_IDENTITY;
    result.diagnostic = "Vulkan execution identity is invalid or not owned by the queue authority";
    return result;
  }
  if (!device.QueueAuthority().Contains({device.GraphicsFamily(), 0}))
  {
    result.status = VulkanLibplaceboBackendStatus::GRAPHICS_QUEUE_NOT_REGISTERED;
    result.diagnostic = "graphics queue coordinate is not registered in the B3 authority";
    return result;
  }
  auto backend = std::make_unique<VulkanLibplaceboBackend>(device, api);
  if (!backend->Initialize())
  {
    result.status = backend->InitializationStatus();
    result.diagnostic = "libplacebo Vulkan import did not produce a usable GPU";
    return result;
  }
  result.status = VulkanLibplaceboBackendStatus::SUCCESS;
  result.backend = std::move(backend);
  return result;
}
} // namespace KODI::RENDERING::VULKAN
