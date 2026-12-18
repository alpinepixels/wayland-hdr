#pragma once

#include "rendering/vulkan/VulkanRuntimeFoundation.h"
#include "rendering/vulkan/wayland/VulkanWaylandOutputRealization.h"
#include "rendering/vulkan/VulkanWaylandPresentationTarget.h"

#include <functional>
#include <memory>
#include <utility>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
struct VulkanGamescopePqSignalCertificate;
enum class VulkanRuntimeWaylandTargetStatus
{
  SUCCESS,
  INVALID_INPUT,
  SURFACE_FAILED,
  SURFACE_FACTS_FAILED,
  OUTPUT_REALIZATION_FAILED,
  SWAPCHAIN_FAILED,
  TARGET_FAILED,
  STALE_PRESENTATION_FORMAT,
  TERMINAL_TEARDOWN_STARTED,
  GAMESCOPE_AUTHORITY_REVOKED,
  HDR_METADATA_UNAVAILABLE,
  HDR_METADATA_INVALID,
};

[[nodiscard]] const char* VulkanRuntimeWaylandTargetStatusToString(
    VulkanRuntimeWaylandTargetStatus status) noexcept;

struct VulkanRuntimeWaylandTargetInput
{
  VulkanRuntimeFoundation& foundation;
  wl_display* display{};
  wl_surface* surface{};
  KODI::WINDOWING::PresentationSurfaceIdentity surfaceIdentity;
  KODI::WINDOWING::PresentationDrawableGeneration drawableGeneration;
  KODI::WINDOWING::PresentationGeometry geometry;
  VulkanOutputTransformContract outputContract;
  uint64_t presentationGeneration{};
  VulkanWaylandSurfaceNativeApi surfaceApi{};
  VulkanWaylandSurfaceFactsNativeApi surfaceFactsApi{};
  VulkanWaylandSwapchainNativeApi swapchainApi{};
};

class VulkanRuntimeWaylandTarget final
{
public:
  VulkanRuntimeWaylandTarget() = default;
  VulkanRuntimeWaylandTarget(const VulkanRuntimeWaylandTarget&) = delete;
  VulkanRuntimeWaylandTarget& operator=(const VulkanRuntimeWaylandTarget&) = delete;
  VulkanRuntimeWaylandTarget(VulkanRuntimeWaylandTarget&&) noexcept = default;
  VulkanRuntimeWaylandTarget& operator=(VulkanRuntimeWaylandTarget&&) noexcept = default;
  ~VulkanRuntimeWaylandTarget() = default;

  [[nodiscard]] static std::pair<VulkanRuntimeWaylandTargetStatus,
                                 std::unique_ptr<VulkanRuntimeWaylandTarget>>
  Create(const VulkanRuntimeWaylandTargetInput& input);

  [[nodiscard]] static std::pair<VulkanRuntimeWaylandTargetStatus,
                                 std::unique_ptr<VulkanRuntimeWaylandTarget>>
  CreateCore(const VulkanRuntimeWaylandTargetInput& input,
             std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain = {});

  [[nodiscard]] VulkanRuntimeWaylandTargetStatus PrepareOutput(
      const VulkanOutputTransformContract& contract,
      uint64_t presentationGeneration);
  //! Prepares the physical storage of the logical PQ output: packed ST 2084 or native linear
  //! FP16. Both use the same PQ representation owner, currentness and commit path.
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus PreparePqPresentation(
      KODI::VIDEO::OutputColorRange range,
      uint8_t channelDepth,
      uint64_t presentationGeneration,
      VulkanHdrPixelTransfer hdrPixelTransfer = VulkanHdrPixelTransfer::PQ);
  //! Stage 2D transport preparation: consumes only an exact, still-current
  //! Gamescope authority candidate, not a surface-advertised HDR format alone.
  //! Native activation and HDR metadata submission are separate, guarded steps.
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus PrepareGamescopePqPresentation(
      KODI::VIDEO::OutputColorRange range,
      uint8_t channelDepth,
      uint64_t presentationGeneration,
      const VulkanGamescopePqAuthorityCandidate& authority);
  [[nodiscard]] bool RevalidatePreparedPqPresentation() noexcept;

  //! Probe the live Vulkan surface for a Gamescope WSI PQ candidate. This only qualifies
  //! candidate authority: it does not select a swapchain or authorize frames. The caller must
  //! provide live gamescope_control evidence and identities from the same Wayland connection.
  [[nodiscard]] VulkanGamescopePqAuthorityDecision ProbeGamescopePqAuthority(
      const VulkanGamescopePqTargetIdentity& target,
      const VulkanGamescopeHdrControlSnapshot& control) const noexcept;
  [[nodiscard]] bool RevalidateGamescopePqAuthority(
      const VulkanGamescopePqAuthorityCandidate& candidate,
      const VulkanGamescopePqTargetIdentity& target,
      const VulkanGamescopeHdrControlSnapshot& control) const noexcept;
  [[nodiscard]] VulkanWaylandOutputRealizationStatus LastPqPresentationFormatStatus() const noexcept
  {
    return m_lastPqPresentationFormatStatus;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentationRepresentation>&
  PreparedPqPresentationRepresentation() const noexcept
  {
    return m_pqPresentationRepresentation;
  }
  [[nodiscard]] const std::optional<VulkanGamescopePqAuthorityCandidate>&
  PreparedGamescopePqAuthority() const noexcept
  {
    return m_preparedGamescopePqAuthority;
  }
  //! Must read the *currently selected output* and compositor control from the
  //! live Wayland owner on the committing thread. A cached candidate is not a
  //! substitute, and a changed output/connection generation always revokes.
  using GamescopePqAuthorityRefresh =
      std::function<std::optional<VulkanGamescopePqAuthorityCandidate>()>;

  //! Separate WSI-owned HDR activation path. Never called by ordinary KWin SDR
  //! or Kodi-owned PQ; metadata is sourced by the caller's qualified output
  //! signal policy. Explicit omission creates the HDR10 swapchain without
  //! vkSetHdrMetadataEXT; valid preservation submits the qualified payload.
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus CommitGamescopePqPresentation(
      uint64_t swapchainGeneration,
      const GamescopePqAuthorityRefresh& refreshLiveAuthority,
      const VulkanGamescopePqSignalCertificate& certificate,
      VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);

  //! Callers cannot commit a prepared Gamescope representation with the
  //! ordinary Kodi-owned presentation entry point; the future WSI activation
  //! entry point must supply fresh compositor report and sealed signal policy.
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus CommitPresentation(
      uint64_t swapchainGeneration,
      VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
  [[nodiscard]] VulkanWaylandPresentationShutdownStatus InspectFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority* authority,
      const VulkanWaylandPresentationTargetIdentity& expectedIdentity) const noexcept;
  [[nodiscard]] VulkanWaylandPresentationShutdownStatus DestroyForFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority& authority,
      const VulkanWaylandPresentationTargetIdentity& expectedIdentity) noexcept;
  [[nodiscard]] VulkanWaylandPresentationShutdownStatus DestroyForFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus ProgressPresentedReleasesForQuiesce() noexcept;
  [[nodiscard]] VulkanWaylandFrameStatus ProgressExactPresentReleaseForSupersession(
      const VulkanWaylandPresentOperationIdentity& operation) noexcept;
  [[nodiscard]] VulkanWaylandPresentReleaseStatus WaitForPresentedReleasesForFinalShutdown() noexcept;
  [[nodiscard]] bool HasOutstandingPresentationOwnership() const noexcept;
  [[nodiscard]] bool RequiresTerminalDirectWriteTeardown() const noexcept;

  [[nodiscard]] VulkanRuntimeWaylandTargetStatus RealizeOutput(
      const VulkanOutputTransformContract& contract,
      uint64_t presentationGeneration,
      uint64_t swapchainGeneration,
      VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus RealizeOutput(
      const VulkanOutputTransformContract& contract, uint64_t presentationGeneration);

  [[nodiscard]] VulkanWaylandPresentationTarget& Target() noexcept { return m_target; }
  [[nodiscard]] const VulkanWaylandPresentationTarget& Target() const noexcept
  {
    return m_target;
  }
  [[nodiscard]] const VulkanWaylandOutputRealization& Realization() const noexcept
  {
    return m_realization;
  }
  [[nodiscard]] const VulkanWaylandSurfaceSnapshot& SurfaceFacts() const noexcept
  {
    return m_surfaceFacts;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentationFormatContract>&
  PresentationFormatContract() const noexcept
  {
    return m_presentationFormatContract;
  }
  [[nodiscard]] VulkanWaylandSurfaceOwner* SurfaceOwner() noexcept
  {
    return m_target.IsReady() ? m_target.Surface() : m_surface.get();
  }
  [[nodiscard]] const VulkanWaylandSurfaceOwner* SurfaceOwner() const noexcept
  {
    return m_target.IsReady() ? m_target.Surface() : m_surface.get();
  }
  [[nodiscard]] std::shared_ptr<VulkanWaylandSurfaceOwner> SurfaceDomain() const noexcept
  {
    return m_surface;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentationTargetIdentity>&
  DestructivelyRetiredTargetIdentity() const noexcept
  {
    return m_destructivelyRetiredTargetIdentity;
  }
  [[nodiscard]] bool IsCoreReady() const noexcept { return m_surface && m_surface->IsValid(); }
  [[nodiscard]] bool DestroyForDestructiveActivation() noexcept
  {
    if (!m_target.IsReady())
      return false;
    const auto identity = m_target.Identity();
    if (!identity.IsValid() || !m_target.DestroyForDestructiveActivation())
      return false;
    m_destructivelyRetiredTargetIdentity = identity;
    m_surface.reset();
    return true;
  }
  [[nodiscard]] const KODI::WINDOWING::PresentationGeometry& Geometry() const noexcept
  {
    return m_geometry;
  }

private:
  friend class VulkanRuntimeBundle;
  // Only the runtime owner that validates the exact unattached description may realize
  // linear SDR. This authorizes storage, not attachment or a native presentation.
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus RealizeLinearSdrOutput(
      const VulkanOutputTransformContract& contract,
      uint64_t presentationGeneration,
      uint64_t swapchainGeneration,
      VkSwapchainKHR oldSwapchain);
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus CommitPresentationImpl(
      uint64_t swapchainGeneration,
      VkSwapchainKHR oldSwapchain,
      const VulkanGamescopePqSignalCertificate* gamescopeCertificate,
      const GamescopePqAuthorityRefresh* refreshLiveAuthority,
      bool linearSdrCommitAuthorized = false);
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus PreparePqRepresentation(
      const VulkanWaylandOutputRealization& realization,
      uint64_t presentationGeneration);
  VulkanRuntimeFoundation* m_foundation{};
  VulkanWaylandPresentationTarget m_target;
  std::shared_ptr<VulkanWaylandSurfaceOwner> m_surface;
  KODI::WINDOWING::PresentationGeometry m_geometry;
  VulkanWaylandSurfaceSnapshot m_surfaceFacts;
  VulkanWaylandOutputRealization m_realization;
  std::optional<VulkanWaylandPresentationFormatContract> m_presentationFormatContract;
  std::optional<VulkanWaylandPresentationRepresentation> m_pqPresentationRepresentation;
  std::optional<VulkanWaylandPresentationTargetIdentity> m_destructivelyRetiredTargetIdentity;
  bool m_pqPresentationPrepared{};
  std::optional<VulkanGamescopePqAuthorityCandidate> m_preparedGamescopePqAuthority;
  VulkanWaylandOutputRealizationStatus m_lastPqPresentationFormatStatus{
      VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT};
  uint64_t m_nextSwapchainGeneration{1};
  uint64_t m_presentationGeneration{};
  VulkanWaylandSurfaceNativeApi m_surfaceApi{};
  VulkanWaylandSurfaceFactsNativeApi m_surfaceFactsApi{};
  VulkanWaylandSwapchainNativeApi m_swapchainApi{};
};
} // namespace KODI::RENDERING::VULKAN
