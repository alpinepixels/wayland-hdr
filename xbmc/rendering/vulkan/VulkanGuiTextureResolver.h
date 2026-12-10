#pragma once

#include "VulkanGuiTextureSourceSnapshot.h"
#include "VulkanGuiTextureBindingLease.h"
#include "VulkanGuiTexturePendingDependencyLease.h"
#include "VulkanGuiTextureUpload.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <list>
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
  PIXELS_REQUIRED, // Valid metadata; no reusable GPU resource or upload payload.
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
                           VulkanGuiTextureUploadNativeApi uploadApi = {},
                           VkDeviceSize residentImageBudget = 0);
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
  // Qualification: stage the exact recovered bytes, preserving source identity.
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveRecovered(
      std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source,
      std::shared_ptr<const uint8_t> pixels, size_t bytes) noexcept;
  [[nodiscard]] VulkanGuiTextureResolverPollStatus Poll() noexcept;
  // True only for a live binding published after host-observed native completion.
  [[nodiscard]] bool HasReadyUploadWitness(uint64_t sourceIdentity) const noexcept;
  // Non-mutating admission observation: avoid reconstruction while all native
  // entry capacity is occupied by resources that cannot be evicted.
  [[nodiscard]] bool CanAdmitRecovery(uint64_t sourceIdentity) const noexcept;
  // Qualification only: remove exactly one unleased GPU resource without
  // semantically retiring its source or disturbing other cached images.
  [[nodiscard]] bool EvictForRecoveryQualification(uint64_t sourceIdentity) noexcept;
  //! Semantic revocation (for example, a superseded source generation).
  [[nodiscard]] bool RetireSource(uint64_t sourceIdentity) noexcept;
  //! End CPU-source admission without revoking immutable dependencies already issued.
  [[nodiscard]] bool RetireDestroyedSource(uint64_t sourceIdentity) noexcept;
  [[nodiscard]] GraphicsExecutionContextIdentity ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] std::size_t EntryCount() const noexcept { return m_entries.size(); }
  [[nodiscard]] VkDeviceSize ResidentImageBytes() const noexcept { return m_residentImageBytes; }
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
    // GPU publication needs identity and sampling policy, not CPU pixels.
    uint64_t sourceIdentity{};
    VulkanGuiSamplingPolicy samplingPolicy{VulkanGuiSamplingPolicy::LINEAR_CLAMP};
    std::shared_ptr<VulkanGuiTextureUpload> upload;
    std::unique_ptr<VulkanGuiTextureResource> completedResource;
    std::shared_ptr<const VulkanGuiTextureBinding> binding;
    std::shared_ptr<const VulkanGuiTexturePendingBinding> pendingBinding;
    VulkanGuiTextureResolverEntryState state{VulkanGuiTextureResolverEntryState::UPLOAD_PENDING};
    uint64_t accessOrdinal{};
    bool retired{false};
    bool uploadCompleted{false};
    bool recoveredUpload{false};
    uint64_t uploadRecordingIdentity{};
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
      std::shared_ptr<const uint8_t> recoveredPixels = {}) noexcept;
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
  [[nodiscard]] ReadyEvictionAttempt EvictExactReadyEntry(
      uint64_t candidateIdentity, uint64_t& evictedIdentity, bool retainImage) noexcept;

  struct ResidentImage
  {
    uint64_t identity;
    std::unique_ptr<VulkanGuiTextureResource> resource;
  };
  void CacheImage(uint64_t identity, std::unique_ptr<VulkanGuiTextureResource> resource) noexcept;
  [[nodiscard]] std::unique_ptr<VulkanGuiTextureResource> TakeCachedImage(uint64_t identity, bool retiring = false) noexcept;
  void RecordResidency(uint64_t identity, uint16_t operation,
                       const VulkanGuiTextureResource& resource) const noexcept;
  std::list<ResidentImage> m_residentImages;
  VkDeviceSize m_residentImageBudget{};
  VkDeviceSize m_residentImageBytes{};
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
