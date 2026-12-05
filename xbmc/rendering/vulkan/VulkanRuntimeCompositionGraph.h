#pragma once

#include "VulkanCompositionFrameExecutor.h"
#include "VulkanCompositionPipeline.h"
#include "VulkanDescriptorSetRecycler.h"
#include "VulkanRuntimeFoundation.h"
#include "VulkanRuntimeGuiGraph.h"
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <memory>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeCompositionGraphStatus { SUCCESS, INVALID_INPUT, PIPELINE_FAILED, TARGET_FAILED };

struct VulkanCompositionWorkingDomain
{
  VulkanCompositionWorkingMode mode{VulkanCompositionWorkingMode::SDR_LINEAR_BT709};
  KODI::VIDEO::OutputPolicyGenerationIdentity policy;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return policy.IsValid() &&
           (mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709 ||
            mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020);
  }
  friend bool operator==(const VulkanCompositionWorkingDomain&,
                         const VulkanCompositionWorkingDomain&) = default;
};

//! Immutable composition facts for fused execution. This records the logical working domain and
//! extent without claiming ownership of an intermediate image or target lease.
struct VulkanLogicalCompositionPreparation
{
  GraphicsExecutionContextIdentity executionContext;
  VkExtent2D extent{};
  VulkanCompositionWorkingDomain workingDomain;
  uint64_t generation{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContext.IsValid() && extent.width != 0 && extent.height != 0 &&
           workingDomain.IsValid() && generation != 0;
  }
  friend bool operator==(const VulkanLogicalCompositionPreparation& lhs,
                         const VulkanLogicalCompositionPreparation& rhs) noexcept
  {
    return lhs.executionContext == rhs.executionContext &&
           lhs.extent.width == rhs.extent.width && lhs.extent.height == rhs.extent.height &&
           lhs.workingDomain == rhs.workingDomain && lhs.generation == rhs.generation;
  }
};

enum class VulkanCompositionWorkingDomainStatus
{
  SELECTED,
  INVALID_INTENT,
  UNSUPPORTED_TRANSFER_PRIMARIES_PAIR,
};

struct VulkanCompositionWorkingDomainResult
{
  VulkanCompositionWorkingDomainStatus status{
      VulkanCompositionWorkingDomainStatus::INVALID_INTENT};
  VulkanCompositionWorkingDomain domain;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == VulkanCompositionWorkingDomainStatus::SELECTED && domain.IsValid();
  }
};

[[nodiscard]] VulkanCompositionWorkingDomainResult ResolveVulkanCompositionWorkingDomain(
    const KODI::VIDEO::OutputRealizationIntent& intent) noexcept;

struct VulkanRuntimeCompositionGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeGuiGraph* gui{};
  VkExtent2D extent{};
  uint64_t poolGeneration{};
  VulkanDescriptorNativeApi descriptorApi{};
  VulkanCompositionWorkingDomain workingDomain;
};

class VulkanRuntimeCompositionGraph final
{
public:
  VulkanRuntimeCompositionGraph(const VulkanRuntimeCompositionGraph&) = delete;
  VulkanRuntimeCompositionGraph& operator=(const VulkanRuntimeCompositionGraph&) = delete;
  ~VulkanRuntimeCompositionGraph();

  [[nodiscard]] static std::pair<VulkanRuntimeCompositionGraphStatus,
                                 std::unique_ptr<VulkanRuntimeCompositionGraph>>
  Create(const VulkanRuntimeCompositionGraphInput& input);
  //! Transitional absence observations for existing tests/recorder schema. No split executor is owned.
  [[nodiscard]] VulkanCompositionFrameExecutor* LegacyExecutor() noexcept { return nullptr; }
  [[nodiscard]] const VulkanCompositionFrameExecutor* LegacyExecutor() const noexcept
  {
    return nullptr;
  }
  //! Historical recorder fields retain their legacy meaning. Absence is -1 (encoded as zero
  //! in the existing state+1 fields), never a fabricated SUCCESS state.
  [[nodiscard]] int LegacyStateForDiagnostics() const noexcept
  {
    return -1;
  }
  [[nodiscard]] uint64_t LegacyPendingCompletionValue() const noexcept
  {
    return 0;
  }
  [[nodiscard]] std::optional<VulkanCompletionToken> LegacyPendingCompletionToken() const noexcept
  {
    return std::nullopt;
  }
  [[nodiscard]] bool LegacyHasPendingCompletionToken() const noexcept
  {
    return LegacyPendingCompletionToken().has_value();
  }
  [[nodiscard]] uint32_t LegacySubmissionCount() const noexcept
  {
    return 0;
  }
  [[nodiscard]] bool LegacyHasOutputLease() const noexcept
  {
    return false;
  }
  [[nodiscard]] bool LegacyHasCompletedResult() const noexcept
  {
    return false;
  }
  [[nodiscard]] bool LegacyHasGuiLease() const noexcept
  {
    return false;
  }
  [[nodiscard]] bool LegacyHasVideoLease() const noexcept
  {
    return false;
  }
  [[nodiscard]] VulkanGuiTargetPool& GuiPool() noexcept { return *m_guiPool; }
  [[nodiscard]] const VulkanGuiTargetPool& GuiPool() const noexcept { return *m_guiPool; }
  [[nodiscard]] std::optional<VulkanLogicalCompositionPreparation>
  ObserveLogicalPreparation() const noexcept
  {
    return m_preparation.IsValid() ? std::optional{m_preparation} : std::nullopt;
  }
  [[nodiscard]] VulkanCompletedVideoTargetPublication& Publication() noexcept { return m_publication; }
  [[nodiscard]] std::unique_ptr<VulkanCompositionDescriptorSet> CreateDescriptorSet(
      const VulkanCompositionDescriptorImages& images) const noexcept;
  //! Transfer the descriptor owner of uncertain issued work to the existing retirement authority.
  void ContainDescriptorAfterIssue(
      std::unique_ptr<VulkanCompositionDescriptorSet> descriptor,
      const VulkanGpuCompletionDependency& completion) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_preparation.executionContext; }
  [[nodiscard]] VulkanCompletionAuthority& CompletionAuthority() const noexcept
  {
    return m_foundation->Completion();
  }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_preparation.extent; }
  [[nodiscard]] const VulkanCompositionWorkingDomain& WorkingDomain() const noexcept
  {
    return m_preparation.workingDomain;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_publication.Current().has_value();
  }

private:
  VulkanRuntimeCompositionGraph(VulkanRuntimeFoundation& foundation,
                                VulkanGuiTargetPool& guiPool,
                                VkDescriptorSetLayout descriptorLayout,
                                VkDescriptorSetLayout guiOnlyDescriptorLayout,
                                VkDescriptorSetLayout videoOnlyDescriptorLayout,
                                VulkanDescriptorNativeApi descriptorApi,
                                VulkanLogicalCompositionPreparation preparation) noexcept
    : m_foundation(&foundation),
      m_guiPool(&guiPool),
      m_descriptorLayout(descriptorLayout),
      m_guiOnlyDescriptorLayout(guiOnlyDescriptorLayout),
      m_videoOnlyDescriptorLayout(videoOnlyDescriptorLayout),
      m_descriptorApi(descriptorApi),
      m_preparation(preparation)
  {
    // Graph-lifetime descriptor recycling. Reuse is gated only by this graph's completion
    // authority; a replaced graph (device, runtime or renderer generation change) closes its
    // recyclers and outstanding sets drain with their holders.
    const auto makeRecycler = [&](VkDescriptorSetLayout layout, VulkanCompositionMode mode)
    {
      return std::make_unique<VulkanDescriptorSetRecycler>(
          foundation.Device().Get(), layout, &foundation.Completion(),
          VulkanDescriptorSetRecyclerConfig{VulkanCompositionDescriptorSamplersPerSet(mode),
                                            DESCRIPTOR_SETS_PER_CHUNK, DESCRIPTOR_MAX_CHUNKS},
          descriptorApi);
    };
    m_descriptorRecycler = makeRecycler(m_descriptorLayout, VulkanCompositionMode::VIDEO_GUI);
    m_guiOnlyDescriptorRecycler =
        makeRecycler(m_guiOnlyDescriptorLayout, VulkanCompositionMode::GUI_ONLY);
    m_videoOnlyDescriptorRecycler =
        makeRecycler(m_videoOnlyDescriptorLayout, VulkanCompositionMode::VIDEO_ONLY);
  }
  static constexpr uint32_t DESCRIPTOR_SETS_PER_CHUNK = 8;
  static constexpr uint32_t DESCRIPTOR_MAX_CHUNKS = 8;
  VulkanRuntimeFoundation* m_foundation{};
  VulkanGuiTargetPool* m_guiPool{};
  VkDescriptorSetLayout m_descriptorLayout{};
  VkDescriptorSetLayout m_guiOnlyDescriptorLayout{};
  VkDescriptorSetLayout m_videoOnlyDescriptorLayout{};
  VulkanDescriptorNativeApi m_descriptorApi;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_descriptorRecycler;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_guiOnlyDescriptorRecycler;
  std::unique_ptr<VulkanDescriptorSetRecycler> m_videoOnlyDescriptorRecycler;
  VulkanCompletedVideoTargetPublication m_publication;
  //! Authoritative graph incarnation, independent of any physical composition image pool.
  const VulkanLogicalCompositionPreparation m_preparation;
};
} // namespace KODI::RENDERING::VULKAN
