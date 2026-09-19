#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include "VulkanRuntimeFoundation.h"
#include "VulkanRuntimeWaylandTarget.h"
#include "VulkanRuntimeGuiGraph.h"
#include "VulkanRuntimeVideoGraph.h"
#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimePresentationGraph.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "VulkanRuntimeFrameCoordinator.h"
#include <string>

class CRenderManager;

namespace KODI::RENDERING::VULKAN
{

enum class VulkanRuntimeState
{
  UNINITIALIZED,
  PREPARING,
  READY,
  ACTIVE,
  RETIRING,
  TERMINAL,
};

enum class VulkanRuntimeOutputRealizationStatus
{
  SUCCESS,
  INVALID_STATE,
  INVALID_CONTRACT,
  INVALID_PRESENTATION_GENERATION,
  TARGET_PREPARATION_UNAVAILABLE,
  WAYLAND_TARGET_FAILED,
  OUTPUT_GRAPH_FAILED,
  PRESENTATION_GRAPH_FAILED,
};

struct VulkanRuntimeOutputRealizationResult
{
  VulkanRuntimeOutputRealizationStatus status{
      VulkanRuntimeOutputRealizationStatus::INVALID_STATE};
  VulkanRuntimeWaylandTargetStatus waylandTargetStatus{
      VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  VulkanRuntimeSdrOutputGraphStatus outputGraphStatus{
      VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT};
  VulkanRuntimePresentationGraphStatus presentationGraphStatus{
      VulkanRuntimePresentationGraphStatus::INVALID_INPUT};

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanRuntimeOutputRealizationStatus::SUCCESS;
  }
};

[[nodiscard]] const char* VulkanRuntimeOutputRealizationStatusToString(
    VulkanRuntimeOutputRealizationStatus status) noexcept;

struct VulkanRuntimeCapabilities
{
  std::string vendor;
  std::string renderer;
  std::string version;
  unsigned int versionMajor{};
  unsigned int versionMinor{};
  unsigned int maxTextureSize{2048};
};

//! Backend-neutral owner boundary for the single Vulkan execution bundle.
//! Native device, queue, completion, GUI, video, C1, O1B2 and WSI owners are
//! added by the admission/runtime slices without changing the render-system API.
class VulkanRuntimeBundle final
{
public:
  enum class NativeCreateStatus { SUCCESS, INVALID_GRAPH, IDENTITY_MISMATCH };
  struct NativeGraphSet
  {
    std::unique_ptr<VulkanRuntimeFoundation> foundation;
    std::unique_ptr<VulkanRuntimeWaylandTarget> wayland;
    std::unique_ptr<VulkanRuntimeGuiGraph> gui;
    std::unique_ptr<VulkanRuntimeVideoGraph> video;
    std::unique_ptr<VulkanRuntimeCompositionGraph> composition;
    std::unique_ptr<VulkanRuntimeSdrOutputGraph> output;
    std::unique_ptr<VulkanRuntimePresentationGraph> presentation;
  };
  using BeginCallback = bool (*)(void*) noexcept;
  using EndCallback = bool (*)(void*) noexcept;
  using PresentCallback = void (*)(void*, bool, bool) noexcept;
  using ResetCallback = bool (*)(void*, int, int) noexcept;

  struct OutputRealizationInput
  {
    VulkanOutputTransformContract contract;
    uint64_t presentationGeneration{};
    KODI::VIDEO::PresentationTargetIdentity presentationTargetIdentity;
    VulkanGraphicsPipelineNativeApi outputPipelineApi{};
    VulkanOwnedImageNativeApi outputImageApi{};
    VulkanOffscreenNativeApi outputOffscreenApi{};
  };

  struct Callbacks
  {
    BeginCallback begin{};
    EndCallback end{};
    PresentCallback present{};
    ResetCallback reset{};
    void* context{};
  };

  VulkanRuntimeBundle() = default;
  explicit VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept;
  VulkanRuntimeBundle(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle& operator=(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle(VulkanRuntimeBundle&&) noexcept = default;
  VulkanRuntimeBundle& operator=(VulkanRuntimeBundle&&) noexcept = default;
  ~VulkanRuntimeBundle();

  [[nodiscard]] static std::pair<NativeCreateStatus, std::unique_ptr<VulkanRuntimeBundle>>
  CreateNative(NativeGraphSet graphSet);

  [[nodiscard]] VulkanRuntimeState State() const noexcept { return m_state; }
  [[nodiscard]] bool IsReady() const noexcept
  {
    return m_state == VulkanRuntimeState::READY || m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool IsActive() const noexcept { return m_state == VulkanRuntimeState::ACTIVE; }
  [[nodiscard]] const VulkanRuntimeCapabilities& Capabilities() const noexcept
  {
    return m_capabilities;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] bool HasNativeGraph() const noexcept
  {
    return m_nativeReady;
  }
  [[nodiscard]] VulkanRuntimeGuiGraph* GuiGraph() noexcept { return m_native.gui.get(); }
  [[nodiscard]] VulkanRuntimeCompositionGraph* CompositionGraph() noexcept
  {
    return m_native.composition.get();
  }
  [[nodiscard]] const VulkanRuntimeCompositionGraph* CompositionGraph() const noexcept
  {
    return m_native.composition.get();
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinator* FrameCoordinator() noexcept
  {
    return m_frameCoordinator.get();
  }
  [[nodiscard]] VIDEOPLAYER::RendererCreationContext RendererContext() const noexcept;
  void PublishRendererContext(CRenderManager& renderManager) const noexcept;

  void SetCallbacks(Callbacks callbacks) noexcept { m_callbacks = callbacks; }
  [[nodiscard]] bool MarkReady(VulkanRuntimeCapabilities capabilities) noexcept;
  [[nodiscard]] bool Activate() noexcept;
  [[nodiscard]] VulkanRuntimeOutputRealizationResult RealizeOutput(
      const OutputRealizationInput& input) noexcept;
  [[nodiscard]] bool AttachVideoGraph(
      const VulkanLibplaceboProducerBundleRequest& request) noexcept;
  [[nodiscard]] bool BeginFrame() noexcept;
  [[nodiscard]] bool EndFrame() noexcept;
  void ProgressNativeFrame() noexcept;
  void Present(bool rendered, bool videoLayer) noexcept;
  [[nodiscard]] bool Reset(int width, int height) noexcept;
  [[nodiscard]] bool BeginRetire() noexcept;
  [[nodiscard]] bool FinishRetire() noexcept;

private:
  VulkanRuntimeState m_state{VulkanRuntimeState::UNINITIALIZED};
  VulkanRuntimeCapabilities m_capabilities;
  Callbacks m_callbacks;
  uint64_t m_generation{1};
  bool m_nativeReady{};
  NativeGraphSet m_native;
  std::unique_ptr<VulkanRuntimeFrameCoordinator> m_frameCoordinator;
  VulkanOutputTransformContract m_outputTransform;
  KODI::VIDEO::PresentationTargetIdentity m_presentationTargetIdentity;
  uint64_t m_outputTransformGeneration{};
  uint64_t m_realizationGeneration{};
  std::optional<VulkanOutputTargetHandle> m_lastPresentedOutput;
  uint64_t m_nextOutputPoolGeneration{1};
};

} // namespace KODI::RENDERING::VULKAN
