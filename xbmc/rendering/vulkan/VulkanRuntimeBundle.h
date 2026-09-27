#pragma once

#include <cstdint>
#include <cmath>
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
#include "VulkanDescriptorNativeApi.h"
#include "VulkanNativeOutputPolicy.h"
#include <string>
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"

class CRenderManager;

namespace KODI::RENDERING::VULKAN
{

enum class VulkanRuntimeState
{
  UNINITIALIZED,
  PREPARING,
  READY,
  ACTIVE,
  QUIESCING,
  QUIESCENT,
  RETIRING,
  TERMINAL,
};

struct VulkanRuntimeRealizationKey
{
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationGeneration presentation;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  GraphicsPhysicalDeviceIdentity physicalDevice{GraphicsPhysicalDeviceIdentity::UNKNOWN};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return surface.IsValid() && presentation.IsValid() && drawable.IsValid();
  }
  friend bool operator==(const VulkanRuntimeRealizationKey&,
                         const VulkanRuntimeRealizationKey&) = default;
};

struct VulkanRuntimeOutstandingOwnership
{
  bool gui{};
  bool composition{};
  bool output{};
  bool presentation{};
  bool video{};

  [[nodiscard]] bool Empty() const noexcept
  {
    return !gui && !composition && !output && !presentation && !video;
  }
  friend bool operator==(const VulkanRuntimeOutstandingOwnership&,
                         const VulkanRuntimeOutstandingOwnership&) = default;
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
  bool irreversiblePresentationAttemptStarted{};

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
  enum class VulkanNativePresentationDisposition
  {
    NONE,
    SUBMITTED,
    FAILED,
  };

  struct VulkanNativeFrameProgressResult
  {
    VulkanNativePresentationDisposition presentation{
        VulkanNativePresentationDisposition::NONE};
  };

  enum class NativeCreateStatus
  {
    SUCCESS,
    INVALID_GRAPH,
    IDENTITY_MISMATCH,
    OWNER_IDENTITY_EXHAUSTED,
  };
  struct NativeGraphSet
  {
    // The execution domain is stable across runtime generations. Runtime bundles
    // share this owner; every graph below remains generation-local and unique.
    std::shared_ptr<VulkanRuntimeFoundation> foundation;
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
    VulkanSdrOutputNativeApi outputApi{};
    VulkanDescriptorNativeApi descriptorApi{};
    VulkanWaylandPresentationNativeApi presentationApi{};
    VkSwapchainKHR oldSwapchain{VK_NULL_HANDLE};
    uint64_t swapchainGeneration{};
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

  [[nodiscard]] VulkanRuntimeFoundation* Foundation() noexcept
  {
    return m_native.foundation.get();
  }
  [[nodiscard]] const VulkanRuntimeFoundation* Foundation() const noexcept
  {
    return m_native.foundation.get();
  }
  [[nodiscard]] const std::shared_ptr<VulkanRuntimeFoundation>& FoundationDomain() const noexcept
  {
    return m_native.foundation;
  }

  [[nodiscard]] VulkanRuntimeState State() const noexcept { return m_state; }
  [[nodiscard]] bool IsReady() const noexcept
  {
    return m_state == VulkanRuntimeState::READY || m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool IsActive() const noexcept { return m_state == VulkanRuntimeState::ACTIVE; }
  [[nodiscard]] bool IsPreparedForActivation() const noexcept
  {
    return IsReady() || (m_nativeReady && m_state == VulkanRuntimeState::PREPARING &&
                         m_outputPrepared && m_native.output && m_native.wayland &&
                         m_native.wayland->IsCoreReady());
  }
  [[nodiscard]] bool PrepareActivation() noexcept;
  void CommitPreparedActivation() noexcept;
  void CancelPreparedActivation() noexcept;
  [[nodiscard]] bool CanAcceptNewWork() const noexcept
  {
    return m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool BeginQuiesce() noexcept;
  [[nodiscard]] bool ProgressQuiesce() noexcept;
  [[nodiscard]] bool IsQuiescent() const noexcept
  {
    return m_state == VulkanRuntimeState::QUIESCENT &&
           (!Foundation() || Foundation()->IsQuiescent());
  }
  [[nodiscard]] VulkanRuntimeOutstandingOwnership ObserveOutstandingOwnership() const noexcept;
  [[nodiscard]] const VulkanRuntimeCapabilities& Capabilities() const noexcept
  {
    return m_capabilities;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] const std::optional<VulkanRuntimeRealizationKey>& RealizationKey() const noexcept
  {
    return m_realizationKey;
  }
  [[nodiscard]] bool SetRealizationKey(VulkanRuntimeRealizationKey key) noexcept
  {
    if (!key.IsValid() || m_realizationKey ||
        (m_state != VulkanRuntimeState::UNINITIALIZED &&
         m_state != VulkanRuntimeState::PREPARING))
      return false;
    m_realizationKey = key;
    return true;
  }
  // Unique to this native bundle lifetime; paired with OutputResourceKind when reporting its
  // persistent target/surface owners. It is intentionally distinct from Runtime Generation().
  [[nodiscard]] KODI::VIDEO::OutputOwnerInstanceIdentity OwnerInstanceIdentity() const noexcept
  {
    return m_ownerInstanceIdentity;
  }
  [[nodiscard]] const std::optional<KODI::VIDEO::OutputTransitionCorrelation>&
  OutputTransitionProvenance() const noexcept
  {
    return m_outputTransitionCorrelation;
  }
  [[nodiscard]] const std::optional<VulkanNativeOutputPolicySnapshot>& OutputPolicy() const noexcept
  {
    return m_outputPolicy;
  }
  [[nodiscard]] const std::optional<KODI::VIDEO::OutputEnvironmentSnapshot>&
  OutputEnvironment() const noexcept
  {
    return m_outputEnvironment;
  }
  [[nodiscard]] bool SetOutputEnvironment(
      KODI::VIDEO::OutputEnvironmentSnapshot environment) noexcept
  {
    if (m_outputEnvironment ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY) ||
        !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
        !std::isfinite(*environment.guiReferenceWhiteNits))
      return false;
    m_outputEnvironment = std::move(environment);
    return true;
  }
  [[nodiscard]] bool SetOutputPolicy(VulkanNativeOutputPolicySnapshot policy) noexcept
  {
    if (!policy.IsValid() || m_outputPolicy ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY))
      return false;
    const auto intent = policy.MakeRealizationIntent();
    const auto domain = intent ? ResolveVulkanCompositionWorkingDomain(*intent)
                               : VulkanCompositionWorkingDomainResult{};
    if (!m_native.composition || !domain.IsValid() ||
        m_native.composition->WorkingDomain() != domain.domain)
      return false;
    m_outputPolicy = policy;
    return true;
  }
  [[nodiscard]] bool SetOutputTransitionProvenance(
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
  {
    if (!correlation.IsValid() || m_outputTransitionCorrelation ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY))
      return false;
    m_outputTransitionCorrelation = correlation;
    return true;
  }
  [[nodiscard]] bool HasNativeGraph() const noexcept
  {
    return m_nativeReady;
  }
  [[nodiscard]] uint64_t SwapchainGeneration() const noexcept
  {
    return m_native.wayland ? m_native.wayland->Target().Identity().swapchainGeneration : 0;
  }
  [[nodiscard]] VulkanRuntimeGuiGraph* GuiGraph() noexcept { return m_native.gui.get(); }
  [[nodiscard]] VulkanRuntimeVideoGraph* VideoGraph() noexcept { return m_native.video.get(); }
  [[nodiscard]] VulkanRuntimeWaylandTarget* WaylandTarget() noexcept { return m_native.wayland.get(); }
  [[nodiscard]] VulkanRuntimeSdrOutputGraph* OutputGraph() noexcept { return m_native.output.get(); }
  [[nodiscard]] VulkanRuntimePresentationGraph* PresentationGraph() noexcept
  {
    return m_native.presentation.get();
  }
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
  [[nodiscard]] VulkanRuntimeOutputRealizationResult PrepareOutput(
      const OutputRealizationInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeOutputRealizationResult CommitPresentation(
      VulkanRuntimeBundle* predecessor) noexcept;
  [[nodiscard]] VulkanRuntimeVideoGraphAttachResult AttachVideoGraph(
      const VulkanLibplaceboProducerBundleRequest& request) noexcept;
  //! Roll back a newly attached, not-yet-used video graph during admission.
  [[nodiscard]] bool DetachVideoGraph() noexcept;
  [[nodiscard]] bool SetPresentedVideoFrame(
      bool videoExpected,
      std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame) noexcept;
  [[nodiscard]] bool BeginFrame() noexcept;
  [[nodiscard]] bool EndFrame() noexcept;
  void ProgressNativeFrameWork() noexcept;
  [[nodiscard]] VulkanNativeFrameProgressResult PresentCompletedNativeFrame(
      uint64_t presentationFeedbackId = 0) noexcept;
  void Present(bool rendered, bool videoLayer) noexcept;
  [[nodiscard]] bool Reset(int width, int height) noexcept;
  [[nodiscard]] bool ReleaseRetiredOutputTarget() noexcept;
  [[nodiscard]] bool ReleaseRetiredWaylandTarget() noexcept;
  [[nodiscard]] bool BeginRetire() noexcept;
  [[nodiscard]] bool FinishRetire() noexcept;

private:
  enum class NativeFrameProgressMode
  {
    NORMAL,
    DRAIN,
  };
  void ProgressNativeFrameWork(NativeFrameProgressMode mode) noexcept;
  VulkanNativeFrameProgressResult PresentCompletedNativeFrame(
      NativeFrameProgressMode mode, uint64_t presentationFeedbackId = 0) noexcept;
  VulkanNativeFrameProgressResult ProgressNativeFrame(NativeFrameProgressMode mode) noexcept;
  VulkanRuntimeState m_state{VulkanRuntimeState::UNINITIALIZED};
  VulkanRuntimeCapabilities m_capabilities;
  Callbacks m_callbacks;
  uint64_t m_generation{1};
  KODI::VIDEO::OutputOwnerInstanceIdentity m_ownerInstanceIdentity;
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> m_outputTransitionCorrelation;
  std::optional<VulkanNativeOutputPolicySnapshot> m_outputPolicy;
  std::optional<KODI::VIDEO::OutputEnvironmentSnapshot> m_outputEnvironment;
  std::optional<VulkanRuntimeRealizationKey> m_realizationKey;
  bool m_nativeReady{};
  bool m_activationPrepared{};
  bool m_outputPrepared{};
  uint64_t m_pendingPresentationGeneration{};
  VulkanWaylandPresentationNativeApi m_pendingPresentationApi{};
  VkSwapchainKHR m_pendingOldSwapchain{VK_NULL_HANDLE};
  uint64_t m_pendingSwapchainGeneration{};
  NativeGraphSet m_native;
  std::unique_ptr<VulkanRuntimeFrameCoordinator> m_frameCoordinator;
  bool m_videoFrameExpected{};
  std::optional<VulkanRuntimeFrameInput::VideoFrame> m_presentedVideoFrame;
  VulkanOutputTransformContract m_outputTransform;
  KODI::VIDEO::PresentationTargetIdentity m_presentationTargetIdentity;
  uint64_t m_outputTransformGeneration{};
  uint64_t m_realizationGeneration{};
  std::optional<VulkanOutputTargetHandle> m_lastPresentedOutput;
  uint64_t m_nextOutputPoolGeneration{1};
};

} // namespace KODI::RENDERING::VULKAN
