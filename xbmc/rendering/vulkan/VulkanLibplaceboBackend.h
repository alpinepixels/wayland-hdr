#pragma once

#include "VulkanDevice.h"
#include "VulkanCompletionAuthority.h"
#include "VulkanOwnedImage.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageDeviceDomain.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboBackend.h"

#include <array>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <libplacebo/vulkan.h>
#if PL_API_VER >= 351
#include <libplacebo/cache.h>
#endif

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboRenderTargetFormat;
class CVulkanLibplaceboOutputRenderExecution;
}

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
class VulkanGuiTargetPool;
class VulkanOutputTargetPool;
class VulkanGuiLibplaceboReadAccess;
class VulkanOffscreenTarget;
class VulkanLibplaceboBackendTestAccess;
class VulkanWaylandSwapchain;
class VulkanWaylandFrameLifecycle;
struct VulkanWaylandDirectWriteTarget;

//! A wrapper of a WSI-owned image, never an owned Vulkan allocation. The swapchain
//! holds the strong reference; the importing backend can detach an idle wrapper
//! before destroying its GPU. Owner-serialized, no access outside the direct claim.
class VulkanLibplaceboWsiImage final
{
public:
  ~VulkanLibplaceboWsiImage();
  VulkanLibplaceboWsiImage() = default;
  VulkanLibplaceboWsiImage(const VulkanLibplaceboWsiImage&) = delete;
  VulkanLibplaceboWsiImage& operator=(const VulkanLibplaceboWsiImage&) = delete;

private:
  friend class VulkanLibplaceboBackend;
  friend class VulkanWaylandSwapchain;
  void Reset() noexcept;
  pl_gpu m_gpu{};
  pl_tex m_texture{};
  void (*m_destroy)(pl_gpu, pl_tex*){};
  // Pins the wrapper/backend until the WSI owner observes its exact GPU marker.
  uint64_t m_activeSerial{};
  bool m_returned{};
  bool m_used{};
};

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

//! Stable native allocation pin for the dormant GUI interop route. The existing
//! native image owner is transferred, never copied. No texture access is exposed
//! until the GUI lease and submission authority are integrated. All operations
//! are owner-serialized; the caller must have retired prior native uses.
class VulkanLibplaceboGuiImage final
{
public:
  [[nodiscard]] static std::shared_ptr<VulkanLibplaceboGuiImage> Create(
      std::unique_ptr<VulkanOwnedImage>& image) noexcept;
  VulkanLibplaceboGuiImage(const VulkanLibplaceboGuiImage&) = delete;
  VulkanLibplaceboGuiImage& operator=(const VulkanLibplaceboGuiImage&) = delete;
  [[nodiscard]] const VulkanOwnedImage* Image() const noexcept { return m_image.get(); }
  //! Only the native owner may take back the allocation, after all its own uses
  //! are retired. A live wrapper association prevents transfer.
  [[nodiscard]] static std::unique_ptr<VulkanOwnedImage> TakeNativeImage(
      std::shared_ptr<VulkanLibplaceboGuiImage>& owner) noexcept;

private:
  friend class VulkanLibplaceboBackend;
  friend class VulkanGuiLibplaceboReadAccess;
  friend class VulkanGuiTargetPool;
  friend class VulkanOutputTargetPool;
  friend class VulkanOffscreenTarget;
  friend class VulkanLibplaceboBackendTestAccess;
  // Output uses the same exact allocation pin and backend registry, but not the GUI
  // multi-reader access protocol.
  [[nodiscard]] static std::shared_ptr<VulkanLibplaceboGuiImage> CreateOutput(
      std::unique_ptr<VulkanOwnedImage>& image) noexcept;
  VulkanLibplaceboGuiImage() = default;
  bool m_outputImage{};
  VulkanCompletionToken m_outputCompletion;
  std::unique_ptr<VulkanOwnedImage> m_image;
  VulkanLibplaceboBackend* m_backend{};
  pl_tex m_texture{};
  // One stable interop timeline belongs to this exact wrapped allocation. It
  // orders successive libplacebo holds/releases while independent GUI readers
  // remain pending, and stays alive until the wrapper/backend is drained.
  VkSemaphore m_ownershipSemaphore{};
  uint64_t m_ownershipSignalValue{};
  uint32_t m_openReadAccesses{};
  std::vector<VulkanCompletionToken> m_pendingReadCompletions;
  bool m_accessActive{};
  bool m_libplaceboOwned{};
  bool m_contained{};
  // Permanent target retirement is a separate owner transition from backend
  // replacement. RELEASE_ISSUED means the exact held wrapper has been handed
  // back to libplacebo and may be polled, but its native allocation stays pinned.
  enum class RetirementState
  {
    NONE,
    RELEASE_ISSUED,
    RETIRED,
    DEVICE_LOST_ABANDONED,
  };
  RetirementState m_retirementState{RetirementState::NONE};
};

struct VulkanLibplaceboApi
{
  pl_log (*createLog)(int apiVersion, const pl_log_params* params){pl_log_create};
  void (*destroyLog)(pl_log* log){pl_log_destroy};
  pl_vulkan (*importVulkan)(pl_log log, const pl_vulkan_import_params* params){pl_vulkan_import};
  void (*destroyVulkan)(pl_vulkan* vulkan){pl_vulkan_destroy};
  pl_tex (*wrapGuiImage)(pl_gpu, const pl_vulkan_wrap_params*){pl_vulkan_wrap};
  void (*destroyGuiTexture)(pl_gpu, pl_tex*){pl_tex_destroy};
  void (*releaseGuiImage)(pl_gpu, const pl_vulkan_release_params*){pl_vulkan_release_ex};
  bool (*holdGuiImage)(pl_gpu, const pl_vulkan_hold_params*){pl_vulkan_hold_ex};
  PFN_vkCreateSemaphore createGuiOwnershipSemaphore{vkCreateSemaphore};
  PFN_vkDestroySemaphore destroyGuiOwnershipSemaphore{vkDestroySemaphore};
  // pl_tex_poll returns true while the exact wrapper is still busy. A zero
  // timeout is a retirement observation only; it never waits for GPU work.
  bool (*pollGuiTexture)(pl_gpu, pl_tex, uint64_t){pl_tex_poll};
  void (*flushOutput)(pl_gpu){pl_gpu_flush};
  bool (*gpuFailed)(pl_gpu){pl_gpu_is_failed};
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
  //! Backend replacement is ready only when every registered wrapper is native-held and has no
  //! outstanding reader/access owner. Held wrappers are destroyed before backend drain; they must
  //! not be polled. Permanent image retirement has its own release -> exact zero-time poll path.
  //! The caller must retain this backend and its image owners when false.
  [[nodiscard]] bool CanShutdown() const noexcept;
  //! Replace this backend without consuming the caller's native image allocations.
  [[nodiscard]] bool TryShutdown() noexcept;
  //! Terminal-only containment after exact device-loss authority. Native allocations
  //! are abandoned, never destroyed or polled; wrapper/backend teardown remains ordered.
  [[nodiscard]] bool AbandonGuiImagesForDeviceLoss(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  //! ILibplaceboBackend contract. Runtime owners must preflight with CanShutdown().
  void Shutdown() noexcept override;
  [[nodiscard]] pl_gpu Gpu() const noexcept { return m_gpu; }
  //! Owner-serialized, dormant registration of a native-held image. This grants
  //! no GPU access or GUI-content lease. The backend pins the native allocation
  //! until wrapper destruction and backend drain have both completed.
  //! With allowNewRegistration=false, only an exact existing association may
  //! succeed. This is a metadata operation, not an image-access grant.
  [[nodiscard]] bool RegisterGuiImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      bool allowNewRegistration = true) noexcept;
  //! Register/borrow the native-held wrapper of the exact reserved WSI image.
  //! No GPU ownership transfer; the caller must hold the lifecycle's direct claim.
  [[nodiscard]] pl_tex RegisterDirectImage(VulkanWaylandSwapchain& swapchain,
                                           const VulkanWaylandFrameLifecycle& lifecycle,
                                           const VulkanWaylandDirectWriteTarget& target,
                                           const VulkanCompletionAuthority& completion) noexcept;
  [[nodiscard]] pl_tex DirectImageTexture(const VulkanWaylandSwapchain& swapchain,
                                          const VulkanWaylandDirectWriteTarget& target) const noexcept;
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
  friend class VulkanGuiTargetPool;
  friend class VulkanOutputTargetPool;
  friend class VulkanGuiLibplaceboReadAccess;
  friend class VulkanOffscreenTarget;
  friend class VulkanLibplaceboBackendTestAccess;
  using OutputFormatValidator = bool (*)(
      KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetFormat, pl_tex) noexcept;
  [[nodiscard]] bool RegisterOutputImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      OutputFormatValidator validate) noexcept;
  [[nodiscard]] bool RegisterNativeImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image, bool allowNewRegistration,
      OutputFormatValidator validate = nullptr) noexcept;
  [[nodiscard]] bool CanReleaseOutputImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionAuthority& completion) const noexcept;
  [[nodiscard]] bool ReleaseOutputImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionAuthority& completion) noexcept;
  [[nodiscard]] bool HoldOutputImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept;
  [[nodiscard]] bool PrepareGuiImageForPermanentRetirement(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionToken* completed,
      bool waitForFinalShutdown = false) noexcept;
  [[nodiscard]] bool ReleaseGuiImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionAuthority& completion) noexcept;
  [[nodiscard]] bool HoldGuiImage(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept;
  [[nodiscard]] bool RecordGuiImageCompletion(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanGpuCompletionDependency& dependency,
      const VulkanCompletionAuthority& completion) noexcept;
  [[nodiscard]] bool CompleteGuiImageAccess(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] bool HasGuiImageCompletion(
      const std::shared_ptr<VulkanLibplaceboGuiImage>& image,
      const VulkanCompletionToken& token) const noexcept;
  void ContainGuiImage(const std::shared_ptr<VulkanLibplaceboGuiImage>& image) noexcept;
  [[nodiscard]] bool HasActiveGuiAccess() const noexcept;
  friend class KODI::VIDEO::LIBPLACEBO::CVulkanLibplaceboOutputRenderExecution;
  [[nodiscard]] bool ReleaseDirectImage(VulkanWaylandSwapchain& swapchain,
                                        const VulkanWaylandDirectWriteTarget& target) noexcept;
  [[nodiscard]] bool HoldDirectImage(VulkanWaylandSwapchain& swapchain,
                                     const VulkanWaylandDirectWriteTarget& target) noexcept;
  void ReleaseNativeTexture(pl_tex texture, VkImageLayout layout,
                            VulkanCompletionWait wait) noexcept;
  [[nodiscard]] bool HoldNativeTexture(pl_tex texture, VkImageLayout layout,
                                       VulkanCompletionWait signal) noexcept;
  [[nodiscard]] pl_tex RegisterWsiWrapper(std::shared_ptr<VulkanLibplaceboWsiImage>& owner,
                                           VkImage image, VkExtent2D extent, VkFormat format,
                                           VkImageUsageFlags usage,
                                           OutputFormatValidator validate) noexcept;

  const VulkanDevice* m_device{};
  GraphicsExecutionContextIdentity m_identity{};
  VulkanLibplaceboApi m_api;
  pl_log m_log{};
  pl_vulkan m_vulkan{};
  pl_gpu m_gpu{};
  std::vector<std::shared_ptr<VulkanLibplaceboGuiImage>> m_guiImages;
  std::vector<std::weak_ptr<VulkanLibplaceboWsiImage>> m_wsiImages;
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
