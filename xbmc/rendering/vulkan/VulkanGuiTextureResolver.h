#pragma once

#include "VulkanGuiTextureSourceSnapshot.h"
#include "VulkanGuiTextureBindingLease.h"
#include "VulkanGuiTextureUpload.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <unordered_map>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiTextureResolverEntryState
{
  ABSENT,
  UPLOAD_PENDING,
  PUBLICATION_PENDING,
  READY,
  CONTAINED,
};

enum class VulkanGuiTextureResolveStatus
{
  READY,
  PENDING,
  INVALID_SOURCE,
  UNSUPPORTED,
  FAILED_PRE_ISSUE,
  CONTAINED,
};

struct VulkanGuiTextureResolveResult
{
  VulkanGuiTextureResolveStatus status{VulkanGuiTextureResolveStatus::INVALID_SOURCE};
  VulkanGuiTextureBindingLease lease;
};

enum class VulkanGuiTextureResolverPollStatus
{
  IDLE,
  PENDING,
  READY,
  CONTAINED,
  FAILED,
};

class VulkanGuiTextureResolver
{
public:
  VulkanGuiTextureResolver(GraphicsExecutionContextIdentity identity,
                           VkPhysicalDevice physicalDevice,
                           VkDevice device,
                           VulkanCommandPool& commandPool,
                           VulkanCompletionAuthority& completion,
                           VulkanGuiSamplerBank& samplers,
                           VulkanGuiDescriptorPool& descriptors,
                           VulkanGuiTextureUploadNativeApi uploadApi = {});
  ~VulkanGuiTextureResolver();

  VulkanGuiTextureResolver(const VulkanGuiTextureResolver&) = delete;
  VulkanGuiTextureResolver& operator=(const VulkanGuiTextureResolver&) = delete;

  [[nodiscard]] VulkanGuiTextureResolveResult Resolve(
      const VulkanGuiTextureSourceSnapshot& source) noexcept;
  [[nodiscard]] VulkanGuiTextureResolverPollStatus Poll() noexcept;
  [[nodiscard]] bool RetireSource(uint64_t sourceIdentity) noexcept;
  [[nodiscard]] GraphicsExecutionContextIdentity ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] std::size_t EntryCount() const noexcept { return m_entries.size(); }
  [[nodiscard]] bool HasOutstandingWork() const noexcept;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanGuiTextureResolverEntryState State(uint64_t sourceIdentity) const noexcept;

private:
  struct Entry
  {
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source;
    std::unique_ptr<VulkanGuiTextureUpload> upload;
    std::unique_ptr<VulkanGuiTextureResource> completedResource;
    std::shared_ptr<const VulkanGuiTextureBinding> binding;
    VulkanGuiTextureResolverEntryState state{VulkanGuiTextureResolverEntryState::UPLOAD_PENDING};
    uint64_t accessOrdinal{};
    bool retired{false};
  };

  enum class PublicationAttempt
  {
    READY,
    DEFERRED,
    FAILED,
  };

  [[nodiscard]] PublicationAttempt TryPublishBinding(uint64_t sourceIdentity, Entry& entry) noexcept;
  [[nodiscard]] uint64_t NextAccessOrdinal() noexcept;
  [[nodiscard]] uint64_t SelectEvictionCandidate(uint64_t protectedSourceIdentity) const noexcept;

  GraphicsExecutionContextIdentity m_identity;
  VkPhysicalDevice m_physicalDevice{};
  VkDevice m_device{};
  VulkanCommandPool* m_commandPool{};
  VulkanCompletionAuthority* m_completion{};
  VulkanGuiSamplerBank* m_samplers{};
  VulkanGuiDescriptorPool* m_descriptors{};
  VulkanGuiTextureUploadNativeApi m_uploadApi;
  VulkanCommandOrigin m_commandOrigin;
  std::unordered_map<uint64_t, Entry> m_entries;
  std::unordered_map<uint64_t, bool> m_retiredSources;
  uint64_t m_accessOrdinal{};
};
} // namespace KODI::RENDERING::VULKAN
