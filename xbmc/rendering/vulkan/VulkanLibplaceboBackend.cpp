#include "VulkanLibplaceboBackend.h"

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
#include <new>
#include <utility>
#include <vector>

#include <libplacebo/gpu.h>

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::atomic<uint64_t> g_nextLibplaceboExecutionId{1};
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

VulkanLibplaceboBackend::VulkanLibplaceboBackend(const VulkanDevice& device,
                                                 VulkanLibplaceboApi api)
  : m_device(&device),
    m_identity(device.ExecutionContext()),
    m_api(api)
{
}

VulkanLibplaceboBackend::~VulkanLibplaceboBackend()
{
  Shutdown();
}

VulkanLibplaceboBackend::VulkanLibplaceboBackend(VulkanLibplaceboBackend&& other) noexcept
  : m_device(other.m_device),
    m_identity(other.m_identity),
    m_api(other.m_api),
    m_log(std::exchange(other.m_log, nullptr)),
    m_vulkan(std::exchange(other.m_vulkan, nullptr)),
    m_gpu(std::exchange(other.m_gpu, nullptr)),
#if PL_API_VER >= 351
    m_compiledCache(std::move(other.m_compiledCache)),
#endif
    m_executionDomain(other.m_executionDomain),
    m_submitTraceRegistration(std::exchange(other.m_submitTraceRegistration, 0)),
    m_libplaceboExecutionId(other.m_libplaceboExecutionId),
    m_initializationStatus(other.m_initializationStatus)
{
  other.m_device = nullptr;
}

VulkanLibplaceboBackend& VulkanLibplaceboBackend::operator=(
    VulkanLibplaceboBackend&& other) noexcept
{
  if (this != &other)
  {
    Shutdown();
    m_device = other.m_device;
    m_identity = other.m_identity;
    m_api = other.m_api;
    m_log = std::exchange(other.m_log, nullptr);
    m_vulkan = std::exchange(other.m_vulkan, nullptr);
    m_gpu = std::exchange(other.m_gpu, nullptr);
#if PL_API_VER >= 351
    m_compiledCache = std::move(other.m_compiledCache);
#endif
    m_executionDomain = other.m_executionDomain;
    m_submitTraceRegistration = std::exchange(other.m_submitTraceRegistration, 0);
    m_libplaceboExecutionId = other.m_libplaceboExecutionId;
    m_initializationStatus = other.m_initializationStatus;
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

void VulkanLibplaceboBackend::Shutdown() noexcept
{
  m_gpu = nullptr;
  pl_vulkan vulkan = std::exchange(m_vulkan, nullptr);
  pl_log log = std::exchange(m_log, nullptr);
  if (vulkan != nullptr)
    m_api.destroyVulkan(&vulkan);
#if PL_API_VER >= 351
  // All GPU objects using the cache are destroyed before releasing this lease.
  m_compiledCache.reset();
#endif
  UnregisterLibplaceboSubmitTrace(std::exchange(m_submitTraceRegistration, 0));
  if (log != nullptr)
    m_api.destroyLog(&log);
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
