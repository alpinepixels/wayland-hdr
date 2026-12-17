#pragma once

#include "VulkanPqOutputExecutor.h"
#include "VulkanFusedOutputExecutor.h"
#include "VulkanCompositionFrameExecutor.h"

#include <array>
#include <cstddef>

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeBundle;
class VulkanRuntimeCompositionGraph;

enum class VulkanRuntimePqOutputGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  PIPELINE_FAILED,
  TARGET_FAILED,
};

enum class VulkanPqExecutionCapacityBlocker : uint8_t
{
  NONE,
  GRAPH_UNAVAILABLE,
  EXECUTOR_NOT_COMPLETE,
  OUTPUT_LEASE_HELD,
  COMPLETED_RESULT_HELD,
  PUBLICATION_OCCUPIED,
  NO_FREE_TARGET,
};

struct VulkanRuntimePqOutputGraphInput
{
  VulkanDevice& device;
  VulkanCommandPool& commands;
  VulkanCompletionAuthority& completion;
  VulkanRuntimeCompositionGraph& composition;
  KODI::VIDEO::OutputOwnerInstanceIdentity candidate;
  uint64_t runtimeGeneration{};
  VkExtent2D extent{};
  VkFormat format{VK_FORMAT_UNDEFINED};
  uint64_t poolGeneration{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanPqOutputNativeApi outputApi{};
  VulkanDescriptorNativeApi descriptorApi{};
  //! Runtime realization defaults to three encoded targets; VIDEO_ONLY uses a bounded
  //! two-target probe. Tests may request a smaller explicit pool for backpressure cases.
  std::size_t targetCount{1};
  VulkanGuiTargetPool* guiPool{};
  VulkanFusedOutputNativeApi fusedOutputApi{};
};

class VulkanRuntimePqOutputGraph final
{
public:
  static constexpr std::size_t MAX_NORMAL_FUSED_EXECUTIONS = 2;
  VulkanRuntimePqOutputGraph(const VulkanRuntimePqOutputGraph&) = delete;
  VulkanRuntimePqOutputGraph& operator=(const VulkanRuntimePqOutputGraph&) = delete;
  ~VulkanRuntimePqOutputGraph();

  [[nodiscard]] static std::pair<VulkanRuntimePqOutputGraphStatus,
                                 std::unique_ptr<VulkanRuntimePqOutputGraph>>
  Create(const VulkanRuntimePqOutputGraphInput& input);

  //! The zero-argument accessors preserve the original single-lane API for existing observers.
  //! Transaction owners must use the exact lane returned by ExecuteFused.
  [[nodiscard]] VulkanFusedOutputExecutor* FusedExecutor() noexcept
  {
    return FusedExecutor(0);
  }
  [[nodiscard]] const VulkanFusedOutputExecutor* FusedExecutor() const noexcept
  {
    return FusedExecutor(0);
  }
  [[nodiscard]] VulkanFusedOutputExecutor* FusedExecutor(std::size_t lane) noexcept
  {
    return lane < m_fusedExecutors.size() ? m_fusedExecutors[lane].get() : nullptr;
  }
  [[nodiscard]] const VulkanFusedOutputExecutor* FusedExecutor(std::size_t lane) const noexcept
  {
    return lane < m_fusedExecutors.size() ? m_fusedExecutors[lane].get() : nullptr;
  }
  [[nodiscard]] const VulkanFusedOutputExecutor* ActiveNormalExecutorForDiagnostics() const noexcept
  {
    for (const auto& executor : m_fusedExecutors)
      if (executor && (executor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
                       executor->HasPendingCompletionToken() || executor->HasOutputLease() ||
                       executor->HasCompletedResult() || executor->HasGuiLease() ||
                       executor->HasVideoLease() || executor->HasRecording()))
        return executor.get();
    return FusedExecutor(0);
  }
  [[nodiscard]] std::optional<std::size_t> AvailableNormalLane() const noexcept;
  [[nodiscard]] bool HasNormalOutputLease() const noexcept;
  [[nodiscard]] bool HasNormalCompletedResult() const noexcept;
  [[nodiscard]] VulkanFusedOutputExecutorStatus NormalExecutorState() const noexcept;
  [[nodiscard]] bool OwnsPendingFrameCompletion(
      const VulkanCompletionToken& token) const noexcept;
  [[nodiscard]] std::size_t NormalLaneCount() const noexcept
  {
    return m_fusedExecutors.size();
  }
  [[nodiscard]] VulkanFusedOutputExecutor* FusedPreparationExecutor() noexcept
  {
    return m_fusedPreparationExecutor.get();
  }
  [[nodiscard]] const VulkanFusedOutputExecutor* FusedPreparationExecutor() const noexcept
  {
    return m_fusedPreparationExecutor.get();
  }
  [[nodiscard]] bool BindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept
  {
    if (!m_fusedPreparationExecutor ||
        !m_fusedExecutors[0]->BindVideoProvider(provider))
      return false;
    if (!m_fusedExecutors[1]->BindVideoProvider(provider))
    {
      static_cast<void>(m_fusedExecutors[0]->UnbindVideoProvider(provider));
      return false;
    }
    if (m_fusedPreparationExecutor->BindVideoProvider(provider))
      return true;
    static_cast<void>(m_fusedExecutors[1]->UnbindVideoProvider(provider));
    static_cast<void>(m_fusedExecutors[0]->UnbindVideoProvider(provider));
    return false;
  }
  [[nodiscard]] bool UnbindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept
  {
    if (!m_fusedPreparationExecutor ||
        !m_fusedPreparationExecutor->UnbindVideoProvider(provider))
      return false;
    if (m_fusedExecutors[1]->UnbindVideoProvider(provider) &&
        m_fusedExecutors[0]->UnbindVideoProvider(provider))
      return true;
    if (!m_fusedExecutors[1]->VideoProviderMatches(&provider))
      static_cast<void>(m_fusedExecutors[1]->BindVideoProvider(provider));
    if (!m_fusedExecutors[0]->VideoProviderMatches(&provider))
      static_cast<void>(m_fusedExecutors[0]->BindVideoProvider(provider));
    static_cast<void>(m_fusedPreparationExecutor->BindVideoProvider(provider));
    return false;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    for (const auto& executor : m_fusedExecutors)
      if (executor)
        executor->SetCommandOrigin(origin);
    if (m_fusedPreparationExecutor)
      m_fusedPreparationExecutor->SetCommandOrigin(origin);
    if (m_targets)
      m_targets->SetCommandOrigin(origin);
  }
  [[nodiscard]] VulkanOutputTargetPool& Targets() noexcept { return *m_targets; }
  [[nodiscard]] const VulkanOutputTargetPool& Targets() const noexcept { return *m_targets; }
  [[nodiscard]] const VulkanCompletedPqOutputPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] std::optional<VulkanCompletedPqOutput> WrapFusedOutput(
      VulkanCompletedFusedOutput&& output) const noexcept;
  //! Shared representation conversion. Does not publish or select a frame.
  [[nodiscard]] static std::optional<VulkanCompletedPqOutput> WrapFusedOutput(
      VulkanCompletedFusedOutput&& output, const GraphicsExecutionContextIdentity& identity,
      KODI::VIDEO::OutputOwnerInstanceIdentity candidate, uint64_t runtimeGeneration) noexcept;
  [[nodiscard]] VulkanFusedOutputExecutorStatus ExecuteFused(
      VulkanFusedOutputRequest request) noexcept
  {
    std::size_t lane{};
    return ExecuteFused(std::move(request), lane);
  }
  [[nodiscard]] VulkanFusedOutputExecutorStatus ExecuteFused(
      VulkanFusedOutputRequest request, std::size_t& lane) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus ReconcileFusedExecution(
      std::size_t lane) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus PublishCompletedFused(
      std::size_t lane,
      const std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>& reservation = {}) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus ReconcileFused(std::size_t lane) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus ReconcileFused() noexcept;
  [[nodiscard]] VulkanCompletedPqOutputPublication& Publication() noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] KODI::VIDEO::OutputOwnerInstanceIdentity CandidateIdentity() const noexcept
  {
    return m_candidate;
  }
  [[nodiscard]] uint64_t RuntimeGeneration() const noexcept { return m_runtimeGeneration; }
  [[nodiscard]] const VulkanFusedOutputPipelineResult& GuiOnlyFusedPipeline() const noexcept
  {
    return m_fusedPipelines[static_cast<std::size_t>(VulkanCompositionMode::GUI_ONLY)];
  }
  [[nodiscard]] bool MatchesNativeGuiSource(
      const VulkanGuiTargetPool& pool, KODI::VIDEO::OutputPolicyGenerationIdentity policy) const noexcept
  {
    return m_guiPool == &pool && m_policy == policy;
  }
  [[nodiscard]] VkFormat Format() const noexcept { return m_targets ? m_targets->Format()
                                                                    : VK_FORMAT_UNDEFINED; }
  [[nodiscard]] VkExtent2D Extent() const noexcept
  {
    return m_targets ? m_targets->Extent() : VkExtent2D{};
  }
  [[nodiscard]] bool CanAcceptComposition() const noexcept;
  //! Execution capacity and mailbox publication are independent gates. The
  //! normal lane may execute source-bearing video while an earlier exact output
  //! remains published, provided a distinct encoded target is available.
  [[nodiscard]] bool HasExecutionCapacity(bool sourceBearingVideo) const noexcept;
  //! Read-only explanation of HasExecutionCapacity(); diagnostic only.
  [[nodiscard]] VulkanPqExecutionCapacityBlocker
  AdmissionBlockerForDiagnostics(bool sourceBearingVideo) const noexcept;
  [[nodiscard]] bool HasPublicationCapacity() const noexcept
  {
    return !m_publication.HasCurrent();
  }
  //! Retire only an exact, completed GUI-only PQ output that is blocking a retained VIDEO_GUI
  //! composition. The caller proves the retained frame identity before invoking this method.
  [[nodiscard]] bool RetireCompletedGuiOnlyOutputForVideoComposition() noexcept;
  //! Supersede an exact, published VIDEO_GUI result only when a later completed composition in
  //! the same decoded timeline proves that the published result can no longer be current.
  //! The output lease still enforces producer and consumer completion before slot reuse.
  [[nodiscard]] bool RetireSupersededCompletedVideoOutputForCurrentFrame(
      const VideoPictureIdentity& currentVideoSource) noexcept;
  [[nodiscard]] bool RetireCompletedVideoOutputForDisposition(
      const KODI::VIDEO::VideoPresentationOutputDisposition& disposition) noexcept;
  //! Normal admission must not depend on a dormant split executor or the preparation lane.
  [[nodiscard]] bool NormalExecutionIdle() const noexcept;
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept;

private:
  friend class VulkanRuntimeBundle;

  //! Retire an exact completed publication that has not been handed to the presentation graph.
  //! VulkanRuntimeBundle invokes this only while QUIESCING with no presentation executor owner;
  //! the target lease enforces exact GPU/consumer completion.
  [[nodiscard]] bool RetireUnpresentedCompletedOutputForQuiesce() noexcept;
  VulkanRuntimePqOutputGraph(VulkanDevice& device,
                             VulkanCommandPool& commands,
                             VulkanCompletionAuthority& completion,
                             std::unique_ptr<VulkanOutputTargetPool> targets,
                             VulkanGuiTargetPool& guiPool,
                             VulkanFusedOutputPipelineSet fusedPipelines,
                             VulkanDescriptorNativeApi descriptorApi,
                             VulkanFusedOutputNativeApi fusedOutputApi,
                             GraphicsExecutionContextIdentity identity,
                             KODI::VIDEO::OutputOwnerInstanceIdentity candidate,
                             uint64_t runtimeGeneration,
                             KODI::VIDEO::OutputPolicyGenerationIdentity policy) noexcept;

  VulkanDevice* m_device{};
  VulkanGuiTargetPool* m_guiPool{};
  KODI::VIDEO::OutputPolicyGenerationIdentity m_policy;
  std::unique_ptr<VulkanOutputTargetPool> m_targets;
  VulkanFusedOutputPipelineSet m_fusedPipelines;
  std::array<std::unique_ptr<VulkanFusedOutputExecutor>, MAX_NORMAL_FUSED_EXECUTIONS>
      m_fusedExecutors;
  std::unique_ptr<VulkanFusedOutputExecutor> m_fusedPreparationExecutor;
  VulkanDescriptorNativeApi m_descriptorApi;
  VulkanCompletedPqOutputPublication m_publication;
  struct AdmissionDiagnosticState
  {
    uint16_t reason{};
    uint64_t epoch{};
    uint64_t sequence{};
    uint64_t timeline{};
    uint64_t poolGeneration{};
    uint64_t slot{};
    uint64_t slotGeneration{};
    uint64_t targetGeneration{};
    uint64_t completionTimeline{};
    bool operator==(const AdmissionDiagnosticState&) const = default;
  };
  struct SupersessionDiagnosticState
  {
    uint64_t oldEpoch{};
    uint64_t oldSequence{};
    uint64_t oldTimeline{};
    uint64_t newEpoch{};
    uint64_t newSequence{};
    uint64_t newTimeline{};
    uint64_t poolGeneration{};
    uint64_t slot{};
    uint64_t slotGeneration{};
    uint64_t targetGeneration{};
    uint64_t owner{};
    uint64_t runtimeGeneration{};
    uint64_t completionTimeline{};
    uint64_t result{};
    bool operator==(const SupersessionDiagnosticState&) const = default;
  };
  mutable AdmissionDiagnosticState m_lastAdmissionDiagnostic;
  mutable SupersessionDiagnosticState m_lastSupersessionDiagnostic;
  GraphicsExecutionContextIdentity m_identity;
  KODI::VIDEO::OutputOwnerInstanceIdentity m_candidate;
  uint64_t m_runtimeGeneration{};
};
} // namespace KODI::RENDERING::VULKAN
