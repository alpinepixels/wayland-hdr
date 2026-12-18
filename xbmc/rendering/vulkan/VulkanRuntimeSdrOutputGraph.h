#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanSdrOutputExecutor.h"
#include "VulkanFusedOutputExecutor.h"
#include "VulkanRuntimeSdrOutputDescriptor.h"
#include "VulkanDescriptorNativeApi.h"
#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"

#include <array>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeSdrOutputGraphStatus { SUCCESS, INVALID_INPUT, PIPELINE_FAILED, TARGET_FAILED };
struct VulkanRuntimeSdrOutputGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeCompositionGraph& composition;
  VulkanWaylandOutputRealization realization;
  VkExtent2D extent{};
  uint64_t poolGeneration{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanSdrOutputNativeApi outputApi{};
  VulkanDescriptorNativeApi descriptorApi{};
  std::size_t targetCount{1};
  VulkanFusedOutputNativeApi fusedOutputApi{};
};
class VulkanRuntimeSdrOutputGraph final
{
public:
  static constexpr std::size_t MAX_NORMAL_FUSED_EXECUTIONS = 2;
  VulkanRuntimeSdrOutputGraph(const VulkanRuntimeSdrOutputGraph&) = delete;
  VulkanRuntimeSdrOutputGraph& operator=(const VulkanRuntimeSdrOutputGraph&) = delete;
  ~VulkanRuntimeSdrOutputGraph();
  [[nodiscard]] static std::pair<VulkanRuntimeSdrOutputGraphStatus,
                                 std::unique_ptr<VulkanRuntimeSdrOutputGraph>>
  Create(const VulkanRuntimeSdrOutputGraphInput& input);
  //! The zero-argument accessors preserve the original single-lane API for existing observers.
  //! Transaction owners must use the exact lane returned by ExecuteFused.
  [[nodiscard]] VulkanFusedOutputExecutor& FusedExecutor() noexcept { return *m_fusedExecutors[0]; }
  [[nodiscard]] const VulkanFusedOutputExecutor& FusedExecutor() const noexcept
  {
    return *m_fusedExecutors[0];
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
  [[nodiscard]] const VulkanFusedOutputPipelineResult& GuiOnlyFusedPipeline() const noexcept
  {
    return m_fusedPipelines[static_cast<std::size_t>(VulkanCompositionMode::GUI_ONLY)];
  }
  //! Normal admission is independent of the preparation lane and published image ownership.
  [[nodiscard]] bool NormalExecutionIdle() const noexcept
  {
    for (const auto& executor : m_fusedExecutors)
      if (!executor || executor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
          executor->HasPendingCompletionToken() || executor->HasOutputLease() ||
          executor->HasCompletedResult() || executor->HasGuiLease() ||
          executor->HasVideoLease() || executor->HasRecording())
        return false;
    return true;
  }
  [[nodiscard]] VulkanFusedOutputExecutor& FusedPreparationExecutor() noexcept
  {
    return *m_fusedPreparationExecutor;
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
  [[nodiscard]] VulkanCompletedSdrOutputPublication& Publication() noexcept { return m_publication; }
  [[nodiscard]] const VulkanCompletedSdrOutputPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] std::optional<VulkanCompletedSdrOutput> WrapFusedOutput(
      VulkanCompletedFusedOutput&& output) const noexcept;
  //! Shared representation conversion. Does not publish or select a frame.
  [[nodiscard]] static std::optional<VulkanCompletedSdrOutput> WrapFusedOutput(
      VulkanCompletedFusedOutput&& output, const GraphicsExecutionContextIdentity& identity,
      const VulkanWaylandOutputRealization* realization = nullptr) noexcept;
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
      std::size_t lane) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus ReconcileFused(std::size_t lane) noexcept;
  [[nodiscard]] VulkanFusedOutputProgressStatus ReconcileFused() noexcept;
  [[nodiscard]] const char* LastFusedReconcileFailureForDiagnostics() const noexcept
  {
    return m_lastFusedReconcileFailureForDiagnostics;
  }
  [[nodiscard]] const VulkanWaylandOutputRealization& Realization() const noexcept { return m_realization; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_identity; }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_targets->HasOutstandingOwnership() || m_publication.Current().has_value() ||
           !NormalExecutionIdle() ||
           (m_fusedPreparationExecutor &&
            (m_fusedPreparationExecutor->State() != VulkanFusedOutputExecutorStatus::IDLE ||
             m_fusedPreparationExecutor->HasPendingCompletionToken() ||
             m_fusedPreparationExecutor->HasOutputLease() ||
             m_fusedPreparationExecutor->HasCompletedResult() ||
             m_fusedPreparationExecutor->HasGuiLease() ||
             m_fusedPreparationExecutor->HasVideoLease()));
  }
private:
  VulkanRuntimeSdrOutputGraph(VulkanRuntimeFoundation& foundation,
                              VulkanRuntimeCompositionGraph& composition,
                              std::unique_ptr<VulkanOutputTargetPool> targets,
                              VulkanWaylandOutputRealization realization,
                              VulkanDescriptorNativeApi descriptorApi,
                              VulkanFusedOutputPipelineSet fusedPipelines,
                              VulkanFusedOutputNativeApi fusedOutputApi,
                              GraphicsExecutionContextIdentity identity) noexcept
    : m_foundation(&foundation), m_targets(std::move(targets)),
      m_fusedPipelines(std::move(fusedPipelines)),
      m_descriptorApi(descriptorApi),
      m_realization(std::move(realization)),
      m_identity(identity)
  {
    const auto encoding = m_realization.IsLinearSdrStorage()
                              ? VulkanFusedOutputEncoding::SDR_LINEAR
                              : VulkanFusedOutputEncoding::SDR_BT1886;
    for (auto& executor : m_fusedExecutors)
      executor = std::make_unique<VulkanFusedOutputExecutor>(
          nullptr, composition.GuiPool(), *m_targets, foundation.Commands(),
          foundation.Completion(), m_fusedPipelines, encoding, identity, fusedOutputApi);
    m_fusedPreparationExecutor = std::make_unique<VulkanFusedOutputExecutor>(
        nullptr, composition.GuiPool(), *m_targets, foundation.Commands(), foundation.Completion(),
        m_fusedPipelines, encoding, identity, fusedOutputApi);
  }
  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanOutputTargetPool> m_targets;
  VulkanFusedOutputPipelineSet m_fusedPipelines;
  std::array<std::unique_ptr<VulkanFusedOutputExecutor>, MAX_NORMAL_FUSED_EXECUTIONS>
      m_fusedExecutors;
  std::unique_ptr<VulkanFusedOutputExecutor> m_fusedPreparationExecutor;
  VulkanDescriptorNativeApi m_descriptorApi;
  VulkanWaylandOutputRealization m_realization;
  VulkanCompletedSdrOutputPublication m_publication;
  GraphicsExecutionContextIdentity m_identity;
  const char* m_lastFusedReconcileFailureForDiagnostics{"NOT_EVALUATED"};
};
} // namespace KODI::RENDERING::VULKAN
