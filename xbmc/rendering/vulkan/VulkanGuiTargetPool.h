#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanGuiFrameExecutor.h"
#include "VulkanGuiPixelProbe.h"
#include "VulkanGuiResourceRetirement.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct pl_tex_t;
struct pl_gpu_t;

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiTargetPoolStatus
{
  ACQUIRED,
  NO_SLOT_AVAILABLE,
  INVALID_POOL,
  INVALID_LEASE,
  CONTENT_INCOMPLETE,
  PIXEL_PROBE_PENDING,
  CONTAINED,
};

enum class VulkanGuiTargetSlotState
{
  FREE,
  GUI_OWNED,
  GUI_PENDING,
  GUI_COMPLETE,
  CONSUMER_OWNED,
  CONSUMER_PENDING,
  CONTAINED,
  RETIRING,
};

struct VulkanGuiTargetSlotIdentity
{
  uint64_t poolGeneration{};
  std::size_t slot{};
  uint64_t slotGeneration{};
  GraphicsExecutionContextIdentity executionContext;
  uint64_t targetGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return poolGeneration != 0 && slotGeneration != 0 && targetGeneration != 0 &&
           executionContext.IsValid();
  }
  friend bool operator==(const VulkanGuiTargetSlotIdentity& a,
                         const VulkanGuiTargetSlotIdentity& b) noexcept
  {
    return a.poolGeneration == b.poolGeneration && a.slot == b.slot &&
           a.slotGeneration == b.slotGeneration && a.executionContext == b.executionContext &&
           a.targetGeneration == b.targetGeneration;
  }
};

struct VulkanGuiCurrentContentIdentity
{
  VulkanGuiTargetSlotIdentity target;
  uint64_t contentGeneration{};
  uint64_t imageGeneration{};
  // Semantic provenance attached to this completed GUI snapshot. Zero means the snapshot
  // was not materialized from a recorded navigation mutation; it is not a content generation.
  uint64_t navigationMutationIdentity{};
  uint64_t inputIdentity{};
  uint64_t applicationIteration{};
  uint64_t navigationEventWatermark{};
  uint64_t watermarkInputIdentity{};
  uint64_t watermarkApplicationIteration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return target.IsValid() && contentGeneration != 0 && imageGeneration != 0;
  }
  friend bool operator==(const VulkanGuiCurrentContentIdentity&,
                         const VulkanGuiCurrentContentIdentity&) = default;
};

//! Subtitle provenance paired with the existing exact current GUI identity.
//! Does not grant a lease or replace any retained-content qualification.
struct VulkanGuiSubtitlePublication
{
  VulkanGuiCurrentContentIdentity content;
  VulkanGuiSubtitleContentStamp subtitle;
};

//! Exact completed GUI content held only as an unconsumed owner lease. This is
//! distinct from an in-flight GPU reader: it may be retained across physical
//! output replacement, but cannot be retired until the successor is PRESENTED.
struct VulkanGuiRetainedContentLeaseIdentity
{
  VulkanGuiCurrentContentIdentity content;
  uint64_t consumerLeaseIdentity{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return content.IsValid() && consumerLeaseIdentity != 0;
  }
  friend bool operator==(const VulkanGuiRetainedContentLeaseIdentity&,
                         const VulkanGuiRetainedContentLeaseIdentity&) = default;
};

// Facts from the authoritative retained-content qualification. Masks distinguish failed from
// unevaluated predicates; these are observations only and grant no lifetime authority.
struct VulkanGuiRetainedContentQualification
{
  uint64_t evaluatedMask{};
  uint64_t passedMask{};
  uint64_t poolGeneration{};
  uint64_t slot{};
  uint64_t slotGeneration{};
  uint64_t targetGeneration{};
  uint64_t contentGeneration{};
  uint64_t imageGeneration{};
  uint64_t consumerLeaseIdentity{};
  uint64_t consumerCount{};
  uint64_t outstandingSlotCount{};
};

class VulkanGuiTargetPool;
class VulkanGuiCompletedTargetView;
class VulkanLibplaceboBackend;
class VulkanLibplaceboGuiImage;

class VulkanGuiCompletedTargetLease final
{
public:
  VulkanGuiCompletedTargetLease() = default;
  ~VulkanGuiCompletedTargetLease();
  VulkanGuiCompletedTargetLease(const VulkanGuiCompletedTargetLease&) = delete;
  VulkanGuiCompletedTargetLease& operator=(const VulkanGuiCompletedTargetLease&) = delete;
  VulkanGuiCompletedTargetLease(VulkanGuiCompletedTargetLease&&) noexcept;
  VulkanGuiCompletedTargetLease& operator=(VulkanGuiCompletedTargetLease&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] const VulkanGuiTargetSlotIdentity& Identity() const noexcept { return m_identity; }
  [[nodiscard]] uint64_t ConsumerLeaseIdentity() const noexcept
  {
    return m_consumerLeaseIdentity;
  }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VkFormat Format() const noexcept { return m_format; }
  [[nodiscard]] VkImageLayout Layout() const noexcept { return m_layout; }
  [[nodiscard]] VulkanGuiCompletedTargetView View() const noexcept;

private:
  friend class VulkanGuiCompletedTargetView;
  friend class VulkanGuiTargetPool;
  VulkanGuiCompletedTargetLease(VulkanGuiTargetPool*,
                                VulkanGuiTargetSlotIdentity,
                                VkExtent2D,
                                VkFormat,
                                VkImageLayout,
                                uint64_t contentGeneration,
                                uint64_t consumerLeaseIdentity,
                                uint64_t navigationMutationIdentity,
                                uint64_t inputIdentity,
                                uint64_t applicationIteration,
                                uint64_t navigationEventWatermark,
                                uint64_t watermarkInputIdentity,
                                uint64_t watermarkApplicationIteration) noexcept;
  VulkanGuiTargetPool* m_pool{};
  VulkanGuiTargetSlotIdentity m_identity;
  VkExtent2D m_extent{};
  VkFormat m_format{VK_FORMAT_UNDEFINED};
  VkImageLayout m_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint64_t m_contentGeneration{};
  uint64_t m_consumerLeaseIdentity{};
  uint64_t m_navigationMutationIdentity{};
  uint64_t m_inputIdentity{};
  uint64_t m_applicationIteration{};
  uint64_t m_navigationEventWatermark{};
  uint64_t m_watermarkInputIdentity{};
  uint64_t m_watermarkApplicationIteration{};
  bool m_active{};
};

//! Exact lease-scoped access to a registered GUI wrapper. The texture is
//! exposed only after release to libplacebo and the lease remains owned until
//! an accepted completion marker is transferred or the slot is contained.
class VulkanGuiLibplaceboReadAccess final
{
public:
  VulkanGuiLibplaceboReadAccess() = default;
  ~VulkanGuiLibplaceboReadAccess();
  VulkanGuiLibplaceboReadAccess(const VulkanGuiLibplaceboReadAccess&) = delete;
  VulkanGuiLibplaceboReadAccess& operator=(const VulkanGuiLibplaceboReadAccess&) = delete;
  VulkanGuiLibplaceboReadAccess(VulkanGuiLibplaceboReadAccess&&) noexcept;
  VulkanGuiLibplaceboReadAccess& operator=(VulkanGuiLibplaceboReadAccess&&) noexcept;

  [[nodiscard]] bool IsValid() const noexcept;
  //! Non-null only while the exact image is released to libplacebo.
  [[nodiscard]] const ::pl_tex_t* Texture() const noexcept;
  [[nodiscard]] bool MatchesExecution(const ::pl_gpu_t* gpu,
                                      const VulkanCompletionAuthority& completion) const noexcept;
  [[nodiscard]] bool ReturnToNative() noexcept;
  [[nodiscard]] std::optional<VulkanCompletionWait> ReturnedOwnershipWait(
      const VulkanCompletionAuthority& completion) const noexcept;
  //! Transfers this exact read to the accepted transaction completion. A
  //! failure after hold contains the slot using only the supplied exact proof.
  [[nodiscard]] VulkanGuiTargetPoolStatus BindAcceptedCompletion(
      const VulkanCompletionToken& token,
      const VulkanGpuCompletionDependency& dependency) noexcept;
  //! Preserve a known post-issue completion dependency if lease transfer fails.
  void ContainWithCompletion(const VulkanGpuCompletionDependency& dependency) noexcept;
  //! Terminal-only containment when GPU issue occurred but no completion
  //! witness could be established.
  void ContainWithoutCompletion() noexcept;

private:
  friend class VulkanGuiTargetPool;
  enum class State : uint8_t { INVALID, RELEASED, RETURNED, COMPLETE, CONTAINED };
  VulkanGuiLibplaceboReadAccess(VulkanGuiTargetPool& pool,
                                VulkanGuiCompletedTargetLease lease,
                                VulkanLibplaceboBackend& backend,
                                std::shared_ptr<VulkanLibplaceboGuiImage> image) noexcept;
  void Contain(const VulkanGpuCompletionDependency* dependency) noexcept;

  VulkanGuiTargetPool* m_pool{};
  VulkanGuiCompletedTargetLease m_lease;
  VulkanLibplaceboBackend* m_backend{};
  std::shared_ptr<VulkanLibplaceboGuiImage> m_image;
  State m_state{State::INVALID};
};

class VulkanGuiCompletedTargetView final
{
public:
  VulkanGuiCompletedTargetView() = default;

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] VkImage Image() const noexcept;
  [[nodiscard]] VkImageView ImageView() const noexcept;
  [[nodiscard]] VkExtent2D Extent() const noexcept;
  [[nodiscard]] VkFormat Format() const noexcept;
  [[nodiscard]] VkImageLayout Layout() const noexcept;
  [[nodiscard]] VkImageUsageFlags Usage() const noexcept;
  [[nodiscard]] uint64_t ImageGeneration() const noexcept;
  //! Monotonic identity of the completed GUI-content publication, independent of target storage.
  [[nodiscard]] uint64_t ContentGeneration() const noexcept;
  [[nodiscard]] uint64_t NavigationMutationIdentity() const noexcept;
  [[nodiscard]] uint64_t InputIdentity() const noexcept;
  [[nodiscard]] uint64_t ApplicationIteration() const noexcept;
  [[nodiscard]] uint64_t NavigationEventWatermark() const noexcept;
  [[nodiscard]] uint64_t WatermarkInputIdentity() const noexcept;
  [[nodiscard]] uint64_t WatermarkApplicationIteration() const noexcept;
  [[nodiscard]] KODI::VIDEO::LinearSignalEnvelope SignalEnvelope() const noexcept;
  [[nodiscard]] bool PremultipliedAlpha() const noexcept;
  [[nodiscard]] const VulkanGuiTargetSlotIdentity& Identity() const noexcept { return m_identity; }

private:
  friend class VulkanGuiCompletedTargetLease;
  explicit VulkanGuiCompletedTargetView(const VulkanGuiCompletedTargetLease* lease) noexcept
    : m_lease(lease),
      m_identity(lease ? lease->m_identity : VulkanGuiTargetSlotIdentity{})
  {
  }
  const VulkanGuiCompletedTargetLease* m_lease{};
  VulkanGuiTargetSlotIdentity m_identity;
};

class VulkanGuiTargetPool final
{
public:
  static constexpr std::size_t MAX_CONCURRENT_CONTENT_READERS = 4;
  friend class VulkanGuiCompletedTargetLease;
  friend class VulkanGuiCompletedTargetView;
  friend class VulkanGuiLibplaceboReadAccess;
  VulkanGuiTargetPool(std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets,
                      VulkanCompletionAuthority& completion,
                      GraphicsExecutionContextIdentity executionContext,
                      VkExtent2D extent,
                      uint64_t poolGeneration,
                      VulkanDeferredRetirement* retirement = nullptr,
                      VulkanGuiPixelProbeNativeApi pixelProbeApi = {});
  ~VulkanGuiTargetPool();

  VulkanGuiTargetPool(const VulkanGuiTargetPool&) = delete;
  VulkanGuiTargetPool& operator=(const VulkanGuiTargetPool&) = delete;

  [[nodiscard]] VulkanGuiTargetPoolStatus AcquireForGui(VulkanGuiFrameExecutor& executor) noexcept;
  // Acquire a fresh read lease for the latest fully materialized GUI contents
  // after the prior consumer use has completed. This does not expose or mutate
  // content while its slot is owned by GUI recording or an in-flight reader.
  [[nodiscard]] std::optional<VulkanGuiCompletedTargetLease> AcquireCurrentContentLease() noexcept;
  //! Dormant native-held wrapper registration. Requires an exact, unconsumed
  //! completed GUI lease. New associations require no recorded or pending
  //! reader uses; an exact existing association can be reused with other
  //! readers outstanding. Does not grant GPU access. Caller
  //! must serialize with GUI and backend ownership operations.
  [[nodiscard]] bool RegisterLibplaceboGuiImage(
      const VulkanGuiCompletedTargetLease& lease, VulkanLibplaceboBackend& backend) noexcept;
  [[nodiscard]] std::optional<VulkanGuiLibplaceboReadAccess> BeginLibplaceboRead(
      VulkanGuiCompletedTargetLease&& lease, VulkanLibplaceboBackend& backend) noexcept;
  [[nodiscard]] bool HasCurrentContent() const noexcept;
  [[nodiscard]] bool HasQualifiedGuiOnlyContent() const noexcept;
  [[nodiscard]] std::optional<VulkanGuiCurrentContentIdentity> CurrentContentIdentity() const noexcept;
  [[nodiscard]] bool HasCurrentSubtitleContent(VulkanGuiSubtitleContentStamp required) const noexcept;
  [[nodiscard]] std::optional<VulkanGuiSubtitlePublication> CurrentSubtitlePublication()
      const noexcept;
  //! True while a valid completed image exists, including while leased to a consumer.
  [[nodiscard]] bool HasDefinedContent() const noexcept;
  [[nodiscard]] bool ConsumeFullReconstructionRequest() noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus MarkGuiPending(const VulkanGuiFrameTransaction&) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus CancelGuiFrame(VulkanGuiFrameExecutor& executor,
                                                         bool invalidateContent = false) noexcept;
  //! Reconcile a submitted producer whose executor has taken the exact terminal
  //! containment path. Native resources remain under the executor's retirement authority.
  [[nodiscard]] VulkanGuiTargetPoolStatus ContainGuiFrame(
      const VulkanGuiFrameExecutor& executor, const VulkanGuiFrameTransaction& transaction) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus CompleteGuiFrame(
      VulkanGuiFrameExecutor& executor,
      const VulkanGuiFrameTransaction& transaction,
      bool materializationComplete,
      std::optional<VulkanGuiCompletedTargetLease>& lease,
      const VulkanGuiPixelProbeSelection* pixelProbeSelection = nullptr) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseUnconsumed(
      VulkanGuiCompletedTargetLease& lease) noexcept;
  [[nodiscard]] std::optional<VulkanGuiRetainedContentLeaseIdentity>
  ObserveRetainableCurrentContent(
      const VulkanGuiCompletedTargetLease& lease,
      VulkanGuiRetainedContentQualification* qualification = nullptr) const noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseRetainedCurrentContent(
      VulkanGuiCompletedTargetLease& lease,
      const VulkanGuiRetainedContentLeaseIdentity& identity) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus RecordConsumerUse(
      VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus FinishConsumerUse(
      VulkanGuiCompletedTargetLease& lease) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus MarkConsumerPending(
      VulkanGuiCompletedTargetLease& lease, const VulkanCompletionToken& token) noexcept;
  //! Observe the exact transferred reader without reopening its readable lease.
  [[nodiscard]] bool HasPendingConsumerUse(
      const VulkanGuiCompletedTargetLease& lease,
      const VulkanCompletionToken& token) const noexcept;
  //! The command may already reference this exact reader even if its normal marker failed.
  [[nodiscard]] VulkanGuiTargetPoolStatus ContainConsumerAfterIssue(
      VulkanGuiCompletedTargetLease& lease,
      const VulkanGpuCompletionDependency& completion) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus ContainConsumerAfterIssue(
      VulkanGuiCompletedTargetLease& lease) noexcept;
  [[nodiscard]] VulkanGuiTargetPoolStatus Poll() noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;
  //! True only while this exact GUI target reader is owned by the supplied submitted command.
  [[nodiscard]] bool HasPendingConsumerUse(
      const VulkanGuiTargetSlotIdentity& target,
      uint64_t consumerLeaseIdentity,
      const VulkanCompletionToken& completion) const noexcept;
  //! Emit a bounded read-only snapshot of the existing nonterminal slot and reader owners.
  void RecordOwnershipFlightEvents(uint64_t runtimeOwner,
                                  uint64_t runtimeGeneration,
                                  uint64_t presentationTargetGeneration) const noexcept;
  void AppendOwnershipDiagnosticKey(std::vector<uint64_t>& key) const;

  [[nodiscard]] std::size_t SlotCount() const noexcept { return m_slots.size(); }
  [[nodiscard]] std::optional<VulkanGuiTargetSlotIdentity> SlotIdentity(
      std::size_t slot) const noexcept;
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_extent; }
  [[nodiscard]] VulkanGuiTargetSlotState State(std::size_t slot) const noexcept;
  [[nodiscard]] uint64_t PoolGeneration() const noexcept { return m_poolGeneration; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] VulkanCompletionAuthority* CompletionAuthority() const noexcept
  {
    return m_completion;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    m_commandOrigin = origin;
    for (auto& slot : m_slots)
    {
      if (slot.target)
        slot.target->SetCommandOrigin(origin);
    }
  }

private:
  friend class VulkanRuntimeGuiGraph;
  // Terminal teardown already has a separate held-wrapper backend drain.
  void PreserveFreeWrappersForTerminalDrain() noexcept { m_terminalDrain = true; }
  struct ConsumerUse
  {
    uint64_t identity{};
    VulkanCompletionToken completion;
    bool completionRecorded{};
    bool pending{};
  };
  struct Slot
  {
    std::unique_ptr<VulkanOffscreenTarget> target;
    VulkanGuiTargetSlotState state{VulkanGuiTargetSlotState::FREE};
    uint64_t generation{};
    uint64_t contentGeneration{};
    uint64_t navigationMutationIdentity{};
    uint64_t inputIdentity{};
    uint64_t applicationIteration{};
    uint64_t navigationCoalescedFromMutationIdentity{};
    uint64_t navigationCoalescedMutationCount{};
    uint64_t navigationEventWatermark{};
    uint64_t watermarkInputIdentity{};
    uint64_t watermarkApplicationIteration{};
    VulkanGuiTargetSlotIdentity identity;
    VulkanCompletionToken guiToken;
    uint64_t guiSequence{};
    std::vector<ConsumerUse> consumers;
    bool contentValid{};
    bool guiOnlyClearPolicy{};
    std::optional<VulkanGuiSubtitleContentStamp> subtitleContent;
    bool navigationSnapshotSelected{};
    std::unique_ptr<VulkanGuiPixelProbe> pixelProbe;
    std::optional<VulkanGuiPixelProbeSelection> pixelProbeSelection;
    VulkanCompletionToken pixelProbeToken;
  };

  void RecordSlotLifecycle(const Slot& slot,
                          VulkanGuiTargetSlotState previous,
                          VulkanGuiTargetSlotState requested,
                          std::size_t consumersBefore,
                          std::size_t currentBefore,
                          bool readyBefore,
                          uint64_t leaseIdentity,
                          uint16_t operation,
                          VulkanGuiTargetPoolStatus result) const noexcept;
  void RecordConsumerLifecycle(const Slot& slot,
                               uint64_t leaseIdentity,
                               uint64_t completionToken,
                               uint8_t operation,
                               bool presentBefore,
                               bool presentAfter,
                               bool pendingBefore,
                               bool pendingAfter,
                               bool recordedBefore,
                               bool recordedAfter) const noexcept;

  [[nodiscard]] Slot* Find(const VulkanGuiTargetSlotIdentity&) noexcept;
  [[nodiscard]] const Slot* Find(const VulkanGuiTargetSlotIdentity&) const noexcept;
  [[nodiscard]] const ConsumerUse* FindConsumer(const VulkanGuiCompletedTargetLease&) const noexcept;
  [[nodiscard]] ConsumerUse* FindConsumer(const VulkanGuiCompletedTargetLease&) noexcept;
  void UpdateConsumerState(Slot&) noexcept;
  void Contain(Slot&,
               const VulkanGpuCompletionDependency* issued = nullptr,
               bool issueMayHaveOccurred = false) noexcept;
  void AbandonLease(VulkanGuiCompletedTargetLease&) noexcept;

  VulkanCompletionAuthority* m_completion{};
  VulkanDeferredRetirement* m_retirement{};
  VulkanGuiPixelProbeNativeApi m_pixelProbeApi;
  GraphicsExecutionContextIdentity m_executionContext;
  VkExtent2D m_extent{};
  uint64_t m_poolGeneration{};
  uint64_t m_nextContentGeneration{1};
  uint64_t m_nextConsumerLeaseIdentity{1};
  VulkanCommandOrigin m_commandOrigin;
  std::vector<Slot> m_slots;
  std::optional<std::size_t> m_currentContentSlot;
  bool m_fullReconstructionRequest{};
  bool m_pixelProbeAttempted{};
  bool m_terminalDrain{};
};
} // namespace KODI::RENDERING::VULKAN
