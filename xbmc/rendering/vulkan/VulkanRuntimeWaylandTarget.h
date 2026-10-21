#pragma once

#include "VulkanRuntimeFoundation.h"
#include "VulkanWaylandOutputRealization.h"
#include "VulkanWaylandPresentationTarget.h"

#include <memory>
#include <utility>

struct wl_display;
struct wl_surface;

namespace KODI::RENDERING::VULKAN
{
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
  [[nodiscard]] VulkanRuntimeWaylandTargetStatus PreparePqPresentation(
      KODI::VIDEO::OutputColorRange range,
      uint8_t channelDepth,
      uint64_t presentationGeneration);
  [[nodiscard]] bool RevalidatePreparedPqPresentation() noexcept;
  [[nodiscard]] VulkanWaylandOutputRealizationStatus LastPqPresentationFormatStatus() const noexcept
  {
    return m_lastPqPresentationFormatStatus;
  }
  [[nodiscard]] const std::optional<VulkanWaylandPresentationRepresentation>&
  PreparedPqPresentationRepresentation() const noexcept
  {
    return m_pqPresentationRepresentation;
  }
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
  [[nodiscard]] VulkanWaylandPresentReleaseStatus WaitForPresentedReleasesForFinalShutdown() noexcept;
  [[nodiscard]] bool HasOutstandingPresentationOwnership() const noexcept;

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
  VulkanWaylandOutputRealizationStatus m_lastPqPresentationFormatStatus{
      VulkanWaylandOutputRealizationStatus::INVALID_CONTRACT};
  uint64_t m_nextSwapchainGeneration{1};
  uint64_t m_presentationGeneration{};
  VulkanWaylandSurfaceNativeApi m_surfaceApi{};
  VulkanWaylandSurfaceFactsNativeApi m_surfaceFactsApi{};
  VulkanWaylandSwapchainNativeApi m_swapchainApi{};
};
} // namespace KODI::RENDERING::VULKAN
