#pragma once

#include "VulkanGuiTextureSourceSnapshot.h"
#include "VulkanGuiTextureBindingLease.h"
#include "VulkanGuiTexturePendingDependencyLease.h"
#include "VulkanGuiTextureUpload.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <vector>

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
  PENDING_DEPENDENCY,
  INVALID_SOURCE,
  UNSUPPORTED,
  FAILED_PRE_ISSUE,
  CONTAINED,
};

struct VulkanGuiTextureResolveResult
{
  VulkanGuiTextureResolveStatus status{VulkanGuiTextureResolveStatus::INVALID_SOURCE};
  VulkanGuiTextureBindingLease lease;
  VulkanGuiTexturePendingDependencyLease dependencyLease;
};

enum class VulkanGuiTextureResolverPollStatus
{
  IDLE,
  PENDING,
  READY,
  CONTAINED,
  FAILED,
};

enum class VulkanGuiTexturePendingBindingAdmission
{
  CREATED_VALID = 1,
  ALREADY_VALID,
  EXISTING_BINDING_INVALID,
  UPLOAD_ABSENT,
  UPLOAD_NOT_SUBMITTED,
  SOURCE_IDENTITY_MISMATCH,
  REQUIRED_OWNER_MISSING,
  PENDING_IMAGE_ABSENT,
  SUBMISSION_DEPENDENCY_INVALID,
  CREATE_FAILURE_BASE = 100,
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
  [[nodiscard]] VulkanGuiTextureResolveResult Resolve(
      std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source) noexcept;
  //! Production draw admission may consume an accepted, exact upload dependency.
  //! Resolve() remains the host-READY-only compatibility/query contract.
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveForDraw(
      const VulkanGuiTextureSourceSnapshot& source) noexcept;
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveForDraw(
      std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source) noexcept;
  [[nodiscard]] VulkanGuiTextureResolverPollStatus Poll() noexcept;
  //! Semantic revocation (for example, a superseded source generation).
  [[nodiscard]] bool RetireSource(uint64_t sourceIdentity) noexcept;
  //! End CPU-source admission without revoking immutable dependencies already issued.
  [[nodiscard]] bool RetireDestroyedSource(uint64_t sourceIdentity) noexcept;
  [[nodiscard]] GraphicsExecutionContextIdentity ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] std::size_t EntryCount() const noexcept { return m_entries.size(); }
  [[nodiscard]] bool HasOutstandingWork() const noexcept;
  //! Terminal device-loss containment; revokes native handles without issuing Vulkan frees.
  void AbandonForDeviceTeardown() noexcept;
  //! Emit a bounded read-only snapshot of existing pending resolver entries.
  void RecordOutstandingFlightEvents(uint64_t runtimeOwner,
                                     uint64_t runtimeGeneration,
                                     uint64_t presentationTargetGeneration) const noexcept;
  void AppendOutstandingDiagnosticKey(std::vector<uint64_t>& key) const;
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept { m_commandOrigin = origin; }
  [[nodiscard]] VulkanGuiTextureResolverEntryState State(uint64_t sourceIdentity) const noexcept;

private:
  friend class VulkanGuiTextureResolverTestAccess;

  struct Entry
  {
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source;
    std::shared_ptr<VulkanGuiTextureUpload> upload;
    std::unique_ptr<VulkanGuiTextureResource> completedResource;
    std::shared_ptr<const VulkanGuiTextureBinding> binding;
    std::shared_ptr<const VulkanGuiTexturePendingBinding> pendingBinding;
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

  enum class ReadyEvictionAttempt
  {
    NO_CANDIDATE,
    EVICTED,
    FAILED,
  };

  [[nodiscard]] bool RetireSourceInternal(uint64_t sourceIdentity, bool revoke) noexcept;
  [[nodiscard]] PublicationAttempt TryPublishBinding(uint64_t sourceIdentity, Entry& entry) noexcept;
  [[nodiscard]] bool TryCreatePendingBinding(uint64_t sourceIdentity, Entry& entry) noexcept;
  void RecordPendingBindingAdmission(uint64_t sourceIdentity,
                                    const Entry& entry,
                                    VulkanGuiTexturePendingBindingAdmission reason,
                                    VkResult nativeResult = VK_SUCCESS) const noexcept;
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveInternal(
      const VulkanGuiTextureSourceSnapshot& source,
      bool allowPendingDependency,
      std::shared_ptr<const VulkanGuiTextureSourceSnapshot> sourceOwner = {}) noexcept;
  void RecordEntryLifecycle(uint64_t sourceIdentity,
                            VulkanGuiTextureResolverEntryState before,
                            VulkanGuiTextureResolverEntryState after,
                            uint16_t operation,
                            uint16_t result,
                            const Entry* entry) const noexcept;
  [[nodiscard]] uint64_t NextAccessOrdinal() noexcept;
  [[nodiscard]] uint64_t SelectEvictionCandidate(uint64_t protectedSourceIdentity) const noexcept;
  [[nodiscard]] ReadyEvictionAttempt EvictLeaseFreeReadyEntry(
      uint64_t protectedSourceIdentity, uint64_t& evictedIdentity) noexcept;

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
