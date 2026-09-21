#pragma once

#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimeVideoGraph.h"

#include <memory>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeFrameCoordinatorStatus
{
  COMPLETE,
  COMPOSITION_COMPLETE,
  PENDING,
  INVALID_INPUT,
  GUI_UNAVAILABLE,
  VIDEO_UNAVAILABLE,
  COMPOSITION_FAILED,
  OUTPUT_FAILED,
};

struct VulkanRuntimeFrameInput
{
  VideoPictureIdentity source;
  VulkanCompositionVideoPlacement videoPlacement;
  KODI::VIDEO::GuiCompositionColorDomain guiColor;
  bool guiReferenceWhiteIsSdr{true};
  bool guiPremultipliedAlpha{true};
  VulkanOutputTransformContract outputTransform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};
  VulkanCompositionMode compositionMode{VulkanCompositionMode::VIDEO_GUI};
};

//! Advances the existing graph owners without duplicating device, queue,
//! command-pool or completion authority.
class VulkanRuntimeFrameCoordinator final
{
public:
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeCompositionGraph& composition,
                                VulkanRuntimeSdrOutputGraph& output) noexcept
    : m_gui(&gui), m_composition(&composition), m_output(&output)
  {
  }
  VulkanRuntimeFrameCoordinator(VulkanRuntimeGuiGraph& gui,
                                VulkanRuntimeVideoGraph& video,
                                VulkanRuntimeCompositionGraph& composition) noexcept
    : m_gui(&gui), m_video(&video), m_composition(&composition)
  {
  }
  VulkanRuntimeFrameCoordinator(const VulkanRuntimeFrameCoordinator&) = delete;
  VulkanRuntimeFrameCoordinator& operator=(const VulkanRuntimeFrameCoordinator&) = delete;

  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Advance(
      const VulkanRuntimeFrameInput& input) noexcept;
  //! Progresses work already accepted by the GUI/video producer owners. This
  //! may consume a completed GUI lease and create downstream composition or
  //! output work, but it never begins a producer frame or admits source work.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ProgressAccepted(
      const VulkanRuntimeFrameInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Reconcile() noexcept;
  [[nodiscard]] std::optional<VulkanCompletedCompositionTarget> TakeCompletedComposition() noexcept;
  [[nodiscard]] bool HasRetainedComposition() const noexcept
  {
    return m_compositionTarget.has_value();
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus State() const noexcept { return m_state; }

private:
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus Start(
      const VulkanRuntimeFrameInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileComposition() noexcept;
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus ReconcileOutput() noexcept;
  void ResetTransient() noexcept;

  VulkanRuntimeGuiGraph* m_gui{};
  VulkanRuntimeVideoGraph* m_video{};
  VulkanRuntimeCompositionGraph* m_composition{};
  VulkanRuntimeSdrOutputGraph* m_output{};
  VulkanRuntimeFrameCoordinatorStatus m_state{
      VulkanRuntimeFrameCoordinatorStatus::COMPLETE};
  VulkanRuntimeFrameInput m_input;
  std::unique_ptr<VulkanCompositionDescriptorSet> m_compositionDescriptor;
  std::unique_ptr<VulkanRuntimeSdrOutputDescriptor> m_outputDescriptor;
  std::optional<VulkanCompletedCompositionTarget> m_compositionTarget;
};
} // namespace KODI::RENDERING::VULKAN
