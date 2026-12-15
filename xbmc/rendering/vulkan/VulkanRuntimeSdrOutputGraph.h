#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanSdrOutputExecutor.h"
#include "VulkanFusedOutputExecutor.h"
#include "VulkanRuntimeSdrOutputDescriptor.h"
#include "VulkanDescriptorNativeApi.h"
#include "VulkanWaylandOutputRealization.h"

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
  VulkanRuntimeSdrOutputGraph(const VulkanRuntimeSdrOutputGraph&) = delete;
  VulkanRuntimeSdrOutputGraph& operator=(const VulkanRuntimeSdrOutputGraph&) = delete;
  ~VulkanRuntimeSdrOutputGraph();
  [[nodiscard]] static std::pair<VulkanRuntimeSdrOutputGraphStatus,
                                 std::unique_ptr<VulkanRuntimeSdrOutputGraph>>
  Create(const VulkanRuntimeSdrOutputGraphInput& input);
  [[nodiscard]] VulkanFusedOutputExecutor& FusedExecutor() noexcept { return *m_fusedExecutor; }
  [[nodiscard]] const VulkanFusedOutputExecutor& FusedExecutor() const noexcept
  {
    return *m_fusedExecutor;
  }
  [[nodiscard]] const VulkanFusedOutputPipelineResult& GuiOnlyFusedPipeline() const noexcept
  {
    return m_fusedPipelines[static_cast<std::size_t>(VulkanCompositionMode::GUI_ONLY)];
  }
  //! Normal admission is independent of the preparation lane and published image ownership.
  [[nodiscard]] bool NormalExecutionIdle() const noexcept
  {
    return m_fusedExecutor && m_fusedExecutor->State() == VulkanFusedOutputExecutorStatus::IDLE &&
           !m_fusedExecutor->HasPendingCompletionToken() && !m_fusedExecutor->HasOutputLease() &&
           !m_fusedExecutor->HasCompletedResult() && !m_fusedExecutor->HasGuiLease() &&
           !m_fusedExecutor->HasVideoLease();
  }
  [[nodiscard]] VulkanFusedOutputExecutor& FusedPreparationExecutor() noexcept
  {
    return *m_fusedPreparationExecutor;
  }
  [[nodiscard]] bool BindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept
  {
    if (!m_fusedExecutor || !m_fusedPreparationExecutor ||
        !m_fusedExecutor->BindVideoProvider(provider))
      return false;
    if (m_fusedPreparationExecutor->BindVideoProvider(provider))
      return true;
    static_cast<void>(m_fusedExecutor->UnbindVideoProvider(provider));
    return false;
  }
  [[nodiscard]] bool UnbindVideoProvider(VulkanRuntimeVideoGraphProvider& provider) noexcept
  {
    if (!m_fusedExecutor || !m_fusedPreparationExecutor ||
        !m_fusedPreparationExecutor->UnbindVideoProvider(provider))
      return false;
    if (m_fusedExecutor->UnbindVideoProvider(provider))
      return true;
    static_cast<void>(m_fusedPreparationExecutor->BindVideoProvider(provider));
    return false;
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_fusedExecutor)
      m_fusedExecutor->SetCommandOrigin(origin);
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
    return m_fusedExecutor ? m_fusedExecutor->Execute(std::move(request))
                           : VulkanFusedOutputExecutorStatus::INVALID_INPUT;
  }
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
           (m_fusedExecutor && (m_fusedExecutor->HasOutputLease() ||
                                m_fusedExecutor->HasCompletedResult())) ||
           (m_fusedPreparationExecutor && (m_fusedPreparationExecutor->HasOutputLease() ||
                                           m_fusedPreparationExecutor->HasCompletedResult()));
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
    m_fusedExecutor = std::make_unique<VulkanFusedOutputExecutor>(
        nullptr, composition.GuiPool(), *m_targets, foundation.Commands(), foundation.Completion(),
        m_fusedPipelines, encoding, identity, fusedOutputApi);
    m_fusedPreparationExecutor = std::make_unique<VulkanFusedOutputExecutor>(
        nullptr, composition.GuiPool(), *m_targets, foundation.Commands(), foundation.Completion(),
        m_fusedPipelines, encoding, identity, fusedOutputApi);
  }
  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanOutputTargetPool> m_targets;
  VulkanFusedOutputPipelineSet m_fusedPipelines;
  std::unique_ptr<VulkanFusedOutputExecutor> m_fusedExecutor;
  std::unique_ptr<VulkanFusedOutputExecutor> m_fusedPreparationExecutor;
  VulkanDescriptorNativeApi m_descriptorApi;
  VulkanWaylandOutputRealization m_realization;
  VulkanCompletedSdrOutputPublication m_publication;
  GraphicsExecutionContextIdentity m_identity;
  const char* m_lastFusedReconcileFailureForDiagnostics{"NOT_EVALUATED"};
};
} // namespace KODI::RENDERING::VULKAN
