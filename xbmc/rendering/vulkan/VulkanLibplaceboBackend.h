#pragma once

#include "VulkanDevice.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDeviceDomain.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboBackend.h"

#include <array>
#include <memory>
#include <mutex>
#include <string>

#include <libplacebo/vulkan.h>
#if PL_API_VER >= 351
#include <libplacebo/cache.h>
#endif

namespace KODI::RENDERING::VULKAN
{
enum class VulkanLibplaceboBackendStatus
{
  SUCCESS,
  INVALID_INSTANCE_OR_DEVICE,
  INVALID_EXECUTION_IDENTITY,
  GRAPHICS_QUEUE_NOT_REGISTERED,
  IMPORT_PARAMETER_CONTRACT_INVALID,
  LIBPLACEBO_IMPORT_FAILED,
  LIBPLACEBO_GPU_MISSING,
};

class VulkanLibplaceboBackend;

#if PL_API_VER >= 351
// Only serialized/compiled libplacebo objects, never renderer or device ownership.
struct VulkanLibplaceboCompiledCacheKey
{
  std::array<uint8_t, VK_UUID_SIZE> pipelineUuid{};
  uint32_t vendor{};
  uint32_t device{};
  uint32_t driver{};
  uint32_t apiVersion{};

  bool operator==(const VulkanLibplaceboCompiledCacheKey& other) const noexcept
  {
    return pipelineUuid == other.pipelineUuid && vendor == other.vendor &&
           device == other.device && driver == other.driver && apiVersion == other.apiVersion;
  }
};

class VulkanLibplaceboCompiledCache final
{
public:
  static constexpr size_t MaxBytes = 8 * 1024 * 1024;
  VulkanLibplaceboCompiledCache();
  ~VulkanLibplaceboCompiledCache();
  VulkanLibplaceboCompiledCache(const VulkanLibplaceboCompiledCache&) = delete;
  VulkanLibplaceboCompiledCache& operator=(const VulkanLibplaceboCompiledCache&) = delete;
  [[nodiscard]] pl_cache Get() const noexcept { return m_cache; }

private:
  pl_cache m_cache{};
};

// Retain one compatible cache between backend generations. A displaced cache
// remains alive only while its importing backend still owns a lease.
class VulkanLibplaceboCompiledCacheStore final
{
public:
  std::shared_ptr<VulkanLibplaceboCompiledCache> Acquire(
      const VulkanLibplaceboCompiledCacheKey& key);

private:
  std::mutex m_mutex;
  VulkanLibplaceboCompiledCacheKey m_key{};
  std::shared_ptr<VulkanLibplaceboCompiledCache> m_cache;
};
#endif

struct VulkanLibplaceboBackendResult
{
  VulkanLibplaceboBackendStatus status{
      VulkanLibplaceboBackendStatus::IMPORT_PARAMETER_CONTRACT_INVALID};
  std::unique_ptr<VulkanLibplaceboBackend> backend;
  std::string diagnostic;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanLibplaceboBackendStatus::SUCCESS && backend != nullptr;
  }
};

struct VulkanLibplaceboApi
{
  pl_log (*createLog)(int apiVersion, const pl_log_params* params){pl_log_create};
  void (*destroyLog)(pl_log* log){pl_log_destroy};
  pl_vulkan (*importVulkan)(pl_log log, const pl_vulkan_import_params* params){pl_vulkan_import};
  void (*destroyVulkan)(pl_vulkan* vulkan){pl_vulkan_destroy};
};

class VulkanLibplaceboBackend final
  : public KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend,
    public KODI::VIDEO::LIBPLACEBO::IExternalImageDeviceDomainProvider
{
public:
  VulkanLibplaceboBackend(const VulkanDevice& device, VulkanLibplaceboApi api = {});
  ~VulkanLibplaceboBackend();

  VulkanLibplaceboBackend(const VulkanLibplaceboBackend&) = delete;
  VulkanLibplaceboBackend& operator=(const VulkanLibplaceboBackend&) = delete;
  VulkanLibplaceboBackend(VulkanLibplaceboBackend&& other) noexcept;
  VulkanLibplaceboBackend& operator=(VulkanLibplaceboBackend&& other) noexcept;

  [[nodiscard]] bool Initialize();
  void Shutdown() noexcept;
  [[nodiscard]] pl_gpu Gpu() const noexcept { return m_gpu; }
  [[nodiscard]] bool UsesNativeLibplaceboVulkanApi() const noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot Snapshot() const override;
  [[nodiscard]] bool BindExecutionDomain(
      KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomain domain) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::ExternalImageDeviceDomainIdentity DeviceDomain()
      const override
  {
    return m_identity.physicalDevice;
  }
  [[nodiscard]] VulkanLibplaceboBackendStatus InitializationStatus() const noexcept
  {
    return m_initializationStatus;
  }

private:
  const VulkanDevice* m_device{};
  GraphicsExecutionContextIdentity m_identity{};
  VulkanLibplaceboApi m_api;
  pl_log m_log{};
  pl_vulkan m_vulkan{};
  pl_gpu m_gpu{};
#if PL_API_VER >= 351
  std::shared_ptr<VulkanLibplaceboCompiledCache> m_compiledCache;
#endif
  KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomain m_executionDomain;
  uint64_t m_submitTraceRegistration{};
  uint64_t m_libplaceboExecutionId{};
  VulkanLibplaceboBackendStatus m_initializationStatus{
      VulkanLibplaceboBackendStatus::IMPORT_PARAMETER_CONTRACT_INVALID};
};

[[nodiscard]] VulkanLibplaceboBackendResult CreateVulkanLibplaceboBackend(
    const VulkanDevice& device, VulkanLibplaceboApi api = {});
} // namespace KODI::RENDERING::VULKAN
