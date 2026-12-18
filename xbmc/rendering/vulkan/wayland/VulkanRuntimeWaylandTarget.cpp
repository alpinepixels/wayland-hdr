#include "rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h"
#include "rendering/vulkan/wayland/VulkanGamescopePqActivation.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
const char* VulkanRuntimeWaylandTargetStatusToString(
    VulkanRuntimeWaylandTargetStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeWaylandTargetStatus::SUCCESS: return "success";
    case VulkanRuntimeWaylandTargetStatus::INVALID_INPUT: return "invalid_input";
    case VulkanRuntimeWaylandTargetStatus::SURFACE_FAILED: return "surface_failed";
    case VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED: return "surface_facts_failed";
    case VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED:
      return "output_realization_failed";
    case VulkanRuntimeWaylandTargetStatus::SWAPCHAIN_FAILED: return "swapchain_failed";
    case VulkanRuntimeWaylandTargetStatus::TARGET_FAILED: return "target_failed";
    case VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT:
      return "stale_presentation_format";
    case VulkanRuntimeWaylandTargetStatus::TERMINAL_TEARDOWN_STARTED:
      return "terminal_teardown_started";
    case VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED:
      return "gamescope_authority_revoked";
    case VulkanRuntimeWaylandTargetStatus::HDR_METADATA_UNAVAILABLE:
      return "hdr_metadata_unavailable";
    case VulkanRuntimeWaylandTargetStatus::HDR_METADATA_INVALID:
      return "hdr_metadata_invalid";
  }
  return "unknown";
}

namespace
{
bool QuerySurfaceFacts(VkPhysicalDevice physicalDevice,
                       VkSurfaceKHR surface,
                       uint64_t generation,
                       const VulkanInstance& instance,
                       VulkanWaylandSurfaceSnapshot& facts,
                       const VulkanWaylandSurfaceFactsNativeApi& api)
{
  if (physicalDevice == VK_NULL_HANDLE || surface == VK_NULL_HANDLE || generation == 0)
    return false;
  if (!api.getCapabilities || !api.getFormats ||
      api.getCapabilities(physicalDevice, surface, &facts.capabilities) != VK_SUCCESS)
    return false;
  uint32_t count{};
  if (api.getFormats(physicalDevice, surface, &count, nullptr) != VK_SUCCESS ||
      count == 0)
    return false;
  facts.formats.resize(count);
  if (api.getFormats(physicalDevice, surface, &count, facts.formats.data()) !=
      VK_SUCCESS)
    return false;
  facts.formats.resize(count);
  facts.generation = generation;
  facts.colorSpaceExtension = instance.SwapchainColorSpaceEnabled()
                                  ? VulkanSwapchainColorSpaceExtension::ENABLED
                                  : VulkanSwapchainColorSpaceExtension::ABSENT;
  return facts.IsValid();
}
} // namespace

std::pair<VulkanRuntimeWaylandTargetStatus, std::unique_ptr<VulkanRuntimeWaylandTarget>>
VulkanRuntimeWaylandTarget::Create(const VulkanRuntimeWaylandTargetInput& input)
{
  auto result = CreateCore(input);
  if (result.first != VulkanRuntimeWaylandTargetStatus::SUCCESS || !result.second)
    return result;
  const auto status = result.second->RealizeOutput(input.outputContract,
                                                   input.presentationGeneration);
  if (status != VulkanRuntimeWaylandTargetStatus::SUCCESS)
    return {status, nullptr};
  return result;
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::RealizeOutput(
    const VulkanOutputTransformContract& contract, uint64_t presentationGeneration)
{
  if (m_nextSwapchainGeneration == 0)
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  const auto generation = m_nextSwapchainGeneration;
  const auto status = RealizeOutput(contract, presentationGeneration, generation);
  if (status == VulkanRuntimeWaylandTargetStatus::SUCCESS)
    ++m_nextSwapchainGeneration;
  return status;
}

std::pair<VulkanRuntimeWaylandTargetStatus, std::unique_ptr<VulkanRuntimeWaylandTarget>>
VulkanRuntimeWaylandTarget::CreateCore(const VulkanRuntimeWaylandTargetInput& input,
                                       std::shared_ptr<VulkanWaylandSurfaceOwner> surfaceDomain)
{
  if (input.display == nullptr || input.surface == nullptr ||
      !input.surfaceIdentity.IsValid() || !input.drawableGeneration.IsValid() ||
      !input.geometry.IsValid() || !input.geometry.generation.has_value() ||
      !input.geometry.drawableGeneration.has_value() || input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeWaylandTargetStatus::INVALID_INPUT, nullptr};

  auto result = std::unique_ptr<VulkanRuntimeWaylandTarget>(new VulkanRuntimeWaylandTarget);
  result->m_foundation = &input.foundation;
  result->m_geometry = input.geometry;
  result->m_surfaceApi = input.surfaceApi;
  result->m_surfaceFactsApi = input.surfaceFactsApi;
  result->m_swapchainApi = input.swapchainApi;
  if (surfaceDomain)
  {
    if (!surfaceDomain->IsValid() ||
        surfaceDomain->Instance() != input.foundation.Instance().Get() ||
        surfaceDomain->Display() != input.display ||
        surfaceDomain->WaylandSurface() != input.surface ||
        surfaceDomain->SurfaceIdentity() != input.surfaceIdentity ||
        surfaceDomain->ExecutionContext() != input.foundation.Device().ExecutionContext())
      return {VulkanRuntimeWaylandTargetStatus::INVALID_INPUT, nullptr};
  }
  else
  {
    VulkanWaylandSurfaceRequest surfaceRequest{
        input.foundation.Instance().Get(), input.display, input.surface,
        input.foundation.Device().ExecutionContext(), input.surfaceIdentity};
    surfaceDomain = std::make_shared<VulkanWaylandSurfaceOwner>();
    if (surfaceDomain->Create(surfaceRequest, input.surfaceApi) !=
        VulkanWaylandSurfaceStatus::SUCCESS)
      return {VulkanRuntimeWaylandTargetStatus::SURFACE_FAILED, nullptr};
  }
  if (!QuerySurfaceFacts(input.foundation.Device().PhysicalDevice(), surfaceDomain->Surface(),
                         input.geometry.generation->value, input.foundation.Instance(),
                         result->m_surfaceFacts, input.surfaceFactsApi))
    return {VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED, nullptr};
  result->m_surface = std::move(surfaceDomain);
  if (result->m_foundation->Device().Capabilities().SwapchainImageReleaseEnabled() &&
      !result->m_swapchainApi.releaseSwapchainImages)
  {
    result->m_swapchainApi.releaseSwapchainImages =
        reinterpret_cast<PFN_vkReleaseSwapchainImagesKHR>(vkGetDeviceProcAddr(
            result->m_foundation->Device().Get(), "vkReleaseSwapchainImagesKHR"));
  }
  return {VulkanRuntimeWaylandTargetStatus::SUCCESS, std::move(result)};
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::RealizeOutput(
    const VulkanOutputTransformContract& contract,
    uint64_t presentationGeneration,
    uint64_t swapchainGeneration,
    VkSwapchainKHR oldSwapchain)
{
  const auto prepared = PrepareOutput(contract, presentationGeneration);
  if (prepared != VulkanRuntimeWaylandTargetStatus::SUCCESS)
    return prepared;
  return CommitPresentation(swapchainGeneration, oldSwapchain);
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::RealizeLinearSdrOutput(
    const VulkanOutputTransformContract& contract,
    uint64_t presentationGeneration,
    uint64_t swapchainGeneration,
    VkSwapchainKHR oldSwapchain)
{
  if (contract.sdrPixelTransfer != VulkanSdrPixelTransfer::LINEAR || !m_foundation ||
      !m_surface || !m_surface->IsValid() || m_target.IsReady())
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  // Refresh transport facts at native realization; a revoked FP16 format is not
  // permission to create a nonlinear swapchain under the linear output graph.
  VulkanWaylandSurfaceSnapshot current;
  if (!QuerySurfaceFacts(m_foundation->Device().PhysicalDevice(), m_surface->Surface(),
                         m_surfaceFacts.generation, m_foundation->Instance(), current,
                         m_surfaceFactsApi))
    return VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED;
  m_surfaceFacts = std::move(current);
  const auto prepared = PrepareOutput(contract, presentationGeneration);
  if (prepared != VulkanRuntimeWaylandTargetStatus::SUCCESS)
    return prepared;
  if (!m_realization.IsLinearSdrStorage())
    return VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT;
  return CommitPresentationImpl(swapchainGeneration, oldSwapchain, nullptr, nullptr, true);
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::PrepareOutput(
    const VulkanOutputTransformContract& contract, uint64_t presentationGeneration)
{
  if (!m_foundation || !m_surface || !m_surface->IsValid() || m_target.IsReady() ||
      presentationGeneration == 0 || m_pqPresentationPrepared)
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  const auto realization = ResolveVulkanWaylandOutputRealization(contract, m_surfaceFacts);
  if (!realization.IsValid())
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  m_realization = *realization.realization;
  m_presentationFormatContract = MakeVulkanWaylandPresentationFormatContract(m_realization);
  if (!m_presentationFormatContract->IsValidFor(m_realization.format,
                                                m_realization.colorSpace))
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  m_pqPresentationPrepared = false;
  m_pqPresentationRepresentation.reset();
  m_presentationGeneration = presentationGeneration;
  return VulkanRuntimeWaylandTargetStatus::SUCCESS;
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::PreparePqPresentation(
    KODI::VIDEO::OutputColorRange range,
    uint8_t channelDepth,
    uint64_t presentationGeneration,
    VulkanHdrPixelTransfer hdrPixelTransfer)
{
  if (!m_foundation || !m_surface || !m_surface->IsValid() || m_target.IsReady() ||
      presentationGeneration == 0 || m_pqPresentationPrepared ||
      channelDepth != VulkanHdrOutputChannelDepth(hdrPixelTransfer))
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  const auto realization =
      hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR
          ? ResolveVulkanWaylandLinearHdrOutputRealization(
                range, m_foundation->Device().ExecutionContext(), m_surfaceFacts)
          : ResolveVulkanWaylandPqOutputRealization(
                range, channelDepth, m_foundation->Device().ExecutionContext(), m_surfaceFacts);
  m_lastPqPresentationFormatStatus = realization.status;
  if (!realization.IsValid())
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  return PreparePqRepresentation(*realization.realization, presentationGeneration);
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::PrepareGamescopePqPresentation(
    KODI::VIDEO::OutputColorRange range,
    uint8_t channelDepth,
    uint64_t presentationGeneration,
    const VulkanGamescopePqAuthorityCandidate& authority)
{
  if (!m_foundation || !m_surface || !m_surface->IsValid() || m_target.IsReady() ||
      presentationGeneration == 0 || m_pqPresentationPrepared || !authority.IsValid() ||
      authority.target.surfaceIdentity != m_surface->SurfaceIdentity().generation ||
      (!m_geometry.drawableGeneration ||
       authority.target.drawableGeneration != m_geometry.drawableGeneration->value) ||
      authority.target.executionContext != m_foundation->Device().ExecutionContext() ||
      !RevalidateGamescopePqAuthority(authority, authority.target, authority.control))
  {
    m_lastPqPresentationFormatStatus =
        VulkanWaylandOutputRealizationStatus::GAMESCOPE_AUTHORITY_UNQUALIFIED;
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  }

  VulkanWaylandSurfaceSnapshot current;
  if (!QuerySurfaceFacts(m_foundation->Device().PhysicalDevice(), m_surface->Surface(),
                         m_surfaceFacts.generation, m_foundation->Instance(), current,
                         m_surfaceFactsApi))
    return VulkanRuntimeWaylandTargetStatus::SURFACE_FACTS_FAILED;
  const auto resolution = ResolveVulkanWaylandGamescopePqOutputRealization(
      range, channelDepth, m_foundation->Device().ExecutionContext(), current, authority);
  m_lastPqPresentationFormatStatus = resolution.status;
  if (!resolution.IsValid())
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;

  const auto status = PreparePqRepresentation(*resolution.realization, presentationGeneration);
  if (status == VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    m_surfaceFacts = std::move(current);
    m_preparedGamescopePqAuthority = authority;
  }
  return status;
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::PreparePqRepresentation(
    const VulkanWaylandOutputRealization& selectedRealization,
    uint64_t presentationGeneration)
{
  const auto presentationContract =
      MakeVulkanWaylandPresentationFormatContract(selectedRealization);
  if (!presentationContract.IsValidFor(selectedRealization.format,
                                       selectedRealization.colorSpace))
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  const VkExtent2D drawableExtent{
      static_cast<uint32_t>(m_geometry.drawableExtent.Width()),
      static_cast<uint32_t>(m_geometry.drawableExtent.Height())};
  if (drawableExtent.width == 0 || drawableExtent.height == 0 ||
      (IsFixedVulkanSurfaceExtent(m_surfaceFacts.capabilities) &&
       (m_surfaceFacts.capabilities.currentExtent.width != drawableExtent.width ||
        m_surfaceFacts.capabilities.currentExtent.height != drawableExtent.height)))
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;

  VulkanWaylandPresentationRepresentation representation;
  representation.signal = presentationContract;
  representation.format = selectedRealization.format;
  representation.colorSpace = selectedRealization.colorSpace;
  representation.extent = drawableExtent;
  representation.imageUsage = presentationContract.requiredImageUsage;
  representation.imageCount =
      ResolveVulkanWaylandSwapchainImageCount(m_surfaceFacts.capabilities);
  representation.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!representation.IsValid())
    return VulkanRuntimeWaylandTargetStatus::OUTPUT_REALIZATION_FAILED;
  m_realization = selectedRealization;
  m_presentationFormatContract = presentationContract;
  m_pqPresentationRepresentation = representation;
  m_pqPresentationPrepared = true;
  m_lastPqPresentationFormatStatus = VulkanWaylandOutputRealizationStatus::VALID;
  m_presentationGeneration = presentationGeneration;
  return VulkanRuntimeWaylandTargetStatus::SUCCESS;
}

VulkanGamescopePqAuthorityDecision VulkanRuntimeWaylandTarget::ProbeGamescopePqAuthority(
    const VulkanGamescopePqTargetIdentity& target,
    const VulkanGamescopeHdrControlSnapshot& control) const noexcept
{
  VulkanGamescopePqAuthorityDecision rejected;
  if (!m_foundation || !m_surface || !m_surface->IsValid() || !target.IsValid() ||
      !m_geometry.IsValid() || !m_geometry.generation ||
      !m_geometry.drawableGeneration ||
      target.surfaceIdentity != m_surface->SurfaceIdentity().generation ||
      target.drawableGeneration != m_geometry.drawableGeneration->value ||
      !(target.executionContext == m_foundation->Device().ExecutionContext()))
    return rejected;

  VulkanWaylandSurfaceSnapshot current;
  if (!QuerySurfaceFacts(m_foundation->Device().PhysicalDevice(), m_surface->Surface(),
                         m_geometry.generation->value, m_foundation->Instance(), current,
                         m_surfaceFactsApi))
  {
    rejected.status = VulkanGamescopePqAuthorityStatus::NAMED_PQ_TRANSPORT_UNAVAILABLE;
    return rejected;
  }
  return ResolveVulkanGamescopePqAuthorityCandidate(current, target, control);
}

bool VulkanRuntimeWaylandTarget::RevalidateGamescopePqAuthority(
    const VulkanGamescopePqAuthorityCandidate& candidate,
    const VulkanGamescopePqTargetIdentity& target,
    const VulkanGamescopeHdrControlSnapshot& control) const noexcept
{
  const auto refreshed = ProbeGamescopePqAuthority(target, control);
  return refreshed.Qualified() && *refreshed.candidate == candidate;
}

bool VulkanRuntimeWaylandTarget::RevalidatePreparedPqPresentation() noexcept
{
  if (!m_pqPresentationPrepared || !m_foundation || !m_surface || !m_surface->IsValid() ||
      !m_presentationFormatContract || !m_pqPresentationRepresentation ||
      !m_presentationFormatContract->IsValidFor(m_realization.format, m_realization.colorSpace) ||
      !m_pqPresentationRepresentation->IsValid() ||
      m_pqPresentationRepresentation->signal != *m_presentationFormatContract ||
      m_pqPresentationRepresentation->format != m_realization.format ||
      m_pqPresentationRepresentation->colorSpace != m_realization.colorSpace ||
      m_pqPresentationRepresentation->extent.width !=
          static_cast<uint32_t>(m_geometry.drawableExtent.Width()) ||
      m_pqPresentationRepresentation->extent.height !=
          static_cast<uint32_t>(m_geometry.drawableExtent.Height()))
    return false;
  VulkanWaylandSurfaceSnapshot current;
  if (!QuerySurfaceFacts(m_foundation->Device().PhysicalDevice(), m_surface->Surface(),
                         m_surfaceFacts.generation, m_foundation->Instance(), current,
                         m_surfaceFactsApi))
  {
    m_lastPqPresentationFormatStatus = VulkanWaylandOutputRealizationStatus::SURFACE_FACTS_INVALID;
    return false;
  }
  if (ValidateVulkanWaylandPqRepresentationCurrentness(*m_pqPresentationRepresentation,
                                                        current) !=
      VulkanWaylandPqRepresentationCurrentness::CURRENT)
  {
    m_lastPqPresentationFormatStatus = VulkanWaylandOutputRealizationStatus::STALE_SURFACE;
    return false;
  }
  m_surfaceFacts = std::move(current);
  return true;
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::CommitPresentation(
    uint64_t swapchainGeneration, VkSwapchainKHR oldSwapchain)
{
  // The ordinary Kodi-owned route cannot consume a Gamescope PQ candidate.
  if (m_preparedGamescopePqAuthority)
    return VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT;
  return CommitPresentationImpl(swapchainGeneration, oldSwapchain, nullptr, nullptr);
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::CommitGamescopePqPresentation(
    uint64_t swapchainGeneration,
    const GamescopePqAuthorityRefresh& refreshLiveAuthority,
    const VulkanGamescopePqSignalCertificate& certificate,
    VkSwapchainKHR oldSwapchain)
{
  if (!m_preparedGamescopePqAuthority || !refreshLiveAuthority || !m_foundation ||
      !m_surface || !m_surface->IsValid() || !m_pqPresentationRepresentation ||
      !m_pqPresentationPrepared || m_target.IsReady() || swapchainGeneration == 0)
    return VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED;

  if (m_foundation->Device().QueueAuthority().IsClosedForTerminalTeardown())
    return VulkanRuntimeWaylandTargetStatus::TERMINAL_TEARDOWN_STARTED;
  if (!certificate.IsValid())
    return VulkanRuntimeWaylandTargetStatus::HDR_METADATA_INVALID;
  if (certificate.authority != *m_preparedGamescopePqAuthority)
    return VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED;

  // HDR10's WSI colour space and optional HDR mastering metadata are separate.
  // Only a fully validated PRESERVE policy needs VK_EXT_hdr_metadata.
  if (certificate.signal.decision ==
      KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE)
  {
    if (!m_foundation->Device().Capabilities().HdrMetadataEnabled())
      return VulkanRuntimeWaylandTargetStatus::HDR_METADATA_UNAVAILABLE;
    // Resolve this function on the actual device; tests may inject a fake.
    if (!m_swapchainApi.setHdrMetadata)
      m_swapchainApi.setHdrMetadata = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
          vkGetDeviceProcAddr(m_foundation->Device().Get(), "vkSetHdrMetadataEXT"));
    if (!m_swapchainApi.setHdrMetadata)
      return VulkanRuntimeWaylandTargetStatus::HDR_METADATA_UNAVAILABLE;
  }

  return CommitPresentationImpl(swapchainGeneration, oldSwapchain, &certificate,
                                &refreshLiveAuthority);
}

VulkanRuntimeWaylandTargetStatus VulkanRuntimeWaylandTarget::CommitPresentationImpl(
    uint64_t swapchainGeneration,
    VkSwapchainKHR oldSwapchain,
    const VulkanGamescopePqSignalCertificate* gamescopeCertificate,
    const GamescopePqAuthorityRefresh* refreshLiveAuthority,
    bool linearSdrCommitAuthorized)
{
  if (m_foundation &&
      m_foundation->Device().QueueAuthority().IsClosedForTerminalTeardown())
    return VulkanRuntimeWaylandTargetStatus::TERMINAL_TEARDOWN_STARTED;
  if (!m_foundation || !m_surface || !m_surface->IsValid() || m_target.IsReady() ||
      m_presentationGeneration == 0 || swapchainGeneration == 0 ||
      swapchainGeneration == std::numeric_limits<uint64_t>::max())
    return VulkanRuntimeWaylandTargetStatus::INVALID_INPUT;
  // Generic transport callers remain unable to realize linear SDR. The runtime's
  // private realization path has already qualified its exact description owner.
  // First native issue independently requires the marshalled attachment.
  if ((m_realization.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR) !=
          linearSdrCommitAuthorized ||
      (linearSdrCommitAuthorized && !m_realization.IsLinearSdrStorage()))
    return VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT;
  // The Gamescope route requires its *explicit* policy and live owner reader.
  // A null HDR metadata payload is never permission to omit it.
  const bool gamescope = m_preparedGamescopePqAuthority.has_value();
  if (gamescope != (gamescopeCertificate != nullptr) ||
      gamescope != (refreshLiveAuthority != nullptr))
    return VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT;
  if (m_pqPresentationPrepared && !RevalidatePreparedPqPresentation())
    return VulkanRuntimeWaylandTargetStatus::STALE_PRESENTATION_FORMAT;
  std::optional<VkHdrMetadataEXT> nativeMetadata;
  if (gamescope)
  {
    if (!gamescopeCertificate->IsValid())
      return VulkanRuntimeWaylandTargetStatus::HDR_METADATA_INVALID;
    if (gamescopeCertificate->signal.decision ==
        KODI::VIDEO::OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE)
    {
      nativeMetadata = ConvertGamescopePqOutputMetadata(
          gamescopeCertificate->signal.staticMetadata);
      if (!nativeMetadata)
        return VulkanRuntimeWaylandTargetStatus::HDR_METADATA_INVALID;
    }
    const auto live = (*refreshLiveAuthority)();
    if (!live || !m_pqPresentationRepresentation ||
        CheckGamescopePqCertifiedActivation(
            *m_preparedGamescopePqAuthority, *live, *m_pqPresentationRepresentation,
            m_surfaceFacts, m_foundation->Device().Capabilities().HdrMetadataEnabled(),
            m_swapchainApi.setHdrMetadata != nullptr, *gamescopeCertificate) !=
            VulkanGamescopePqActivationCheck::READY ||
        !RevalidateGamescopePqAuthority(*live, live->target, live->control))
      return VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED;
  }
  VulkanWaylandSwapchain swapchain;
  VulkanWaylandSwapchainRequest request{
      m_foundation->Device().Get(), m_surface->Surface(), oldSwapchain,
      m_foundation->Device().ExecutionContext(), swapchainGeneration,
      m_surface->SurfaceGeneration(), m_realization.format,
      m_realization.colorSpace,
      VkExtent2D{static_cast<uint32_t>(m_geometry.drawableExtent.Width()),
                 static_cast<uint32_t>(m_geometry.drawableExtent.Height())},
      m_surfaceFacts.capabilities, m_foundation->Device().GraphicsFamily(),
      m_foundation->Device().PresentFamily(), VK_PRESENT_MODE_FIFO_KHR,
      m_presentationFormatContract.value_or(
          MakeVulkanWaylandPresentationFormatContract(m_realization)),
      m_pqPresentationRepresentation,
      m_foundation->Device().Capabilities().SwapchainPresentFenceEnabled() &&
          m_swapchainApi.createFence != nullptr && m_swapchainApi.destroyFence != nullptr &&
          m_swapchainApi.resetFences != nullptr && m_swapchainApi.getFenceStatus != nullptr,
      m_foundation->Device().Capabilities().SwapchainImageReleaseEnabled() &&
          m_swapchainApi.releaseSwapchainImages != nullptr,
      m_foundation->Device().Capabilities().SwapchainImageReleaseEnabled() &&
          m_swapchainApi.releaseSwapchainImages != nullptr};
  // F15 transport admission only. The existing linear SDR authority already
  // qualified this candidate's colour description. The swapchain owner resolves
  // the optional usage against the exact device and refreshed surface facts.
  const char* renderableRequested = std::getenv("KODI_VULKAN_F15_RENDERABLE");
  request.preferRenderableLinearSdr = linearSdrCommitAuthorized && !gamescope &&
      request.acquiredImageReleaseEnabled && renderableRequested && std::string_view{renderableRequested} == "1";
  request.preferRenderableLinearHdr = !gamescope && m_pqPresentationPrepared &&
      m_realization.IsLinearHdrStorage() && request.acquiredImageReleaseEnabled &&
      renderableRequested && std::string_view{renderableRequested} == "1";
  request.preferRenderablePackedPq = !gamescope && m_pqPresentationPrepared &&
      request.presentationContract.signal == VulkanWaylandPresentationSignal::PQ &&
      request.presentationContract.IsDirectHdrStorage(request.format, request.colorSpace) &&
      request.acquiredImageReleaseEnabled && renderableRequested &&
      std::string_view{renderableRequested} == "1";
  request.physicalDevice = m_foundation->Device().PhysicalDevice();
  if (swapchain.Create(request, m_swapchainApi) != VulkanWaylandSwapchainStatus::SUCCESS)
    return VulkanRuntimeWaylandTargetStatus::SWAPCHAIN_FAILED;
  if (gamescope)
  {
    // Gamescope is the sole HDR metadata signal owner. Re-read live control
    // after native creation: if the output disappeared, destroy this candidate
    // locally without publishing or presenting a single swapchain image.
    const auto live = (*refreshLiveAuthority)();
    if (!live || *live != *m_preparedGamescopePqAuthority ||
        !m_pqPresentationRepresentation ||
        CheckGamescopePqCertifiedActivation(
            *m_preparedGamescopePqAuthority, *live, *m_pqPresentationRepresentation,
            m_surfaceFacts, m_foundation->Device().Capabilities().HdrMetadataEnabled(),
            m_swapchainApi.setHdrMetadata != nullptr, *gamescopeCertificate) !=
            VulkanGamescopePqActivationCheck::READY ||
        !RevalidateGamescopePqAuthority(*live, live->target, live->control))
      return VulkanRuntimeWaylandTargetStatus::GAMESCOPE_AUTHORITY_REVOKED;

    if (nativeMetadata)
    {
      const VkSwapchainKHR handle = swapchain.Swapchain();
      m_swapchainApi.setHdrMetadata(m_foundation->Device().Get(), 1, &handle,
                                    &*nativeMetadata);
    }
  }
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  VulkanWaylandPresentationTargetIdentity identity{
      m_surface->SurfaceIdentity(),
      m_geometry.drawableGeneration.value_or(KODI::WINDOWING::PresentationDrawableGeneration{}),
      m_presentationGeneration,
      swapchainGeneration, m_foundation->Device().ExecutionContext()};
  const auto realizedContract = swapchain.PresentationContract();
  const auto realizedRepresentation = swapchain.PresentationRepresentation();
  if (m_target.Bind(m_surface, std::move(swapchain), std::move(lifecycle),
                    m_geometry, identity) != VulkanWaylandPresentationTargetStatus::READY)
    return VulkanRuntimeWaylandTargetStatus::TARGET_FAILED;
  // Publish only the usage actually committed to this exact generation, not a preference.
  m_presentationFormatContract = realizedContract;
  m_pqPresentationRepresentation = realizedRepresentation;
  return VulkanRuntimeWaylandTargetStatus::SUCCESS;
}

VulkanWaylandPresentationShutdownStatus VulkanRuntimeWaylandTarget::InspectFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority* authority,
    const VulkanWaylandPresentationTargetIdentity& expectedIdentity) const noexcept
{
  return m_target.InspectFinalShutdown(authority, expectedIdentity);
}

VulkanWaylandPresentationShutdownStatus VulkanRuntimeWaylandTarget::DestroyForFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority& authority,
    const VulkanWaylandPresentationTargetIdentity& expectedIdentity) noexcept
{
  const auto status = m_target.DestroyForFinalShutdown(authority, expectedIdentity);
  if (status != VulkanWaylandPresentationShutdownStatus::DESTROYED)
    return status;

  // The target drops its reference only after destroying VkSwapchainKHR. Drop the runtime owner's
  // corresponding reference afterward so VkSurfaceKHR destruction cannot precede swapchain
  // destruction. Shared successor/predecessor domains remain alive until their final owner exits.
  m_surface.reset();
  m_foundation = nullptr;
  m_presentationGeneration = 0;
  m_pqPresentationRepresentation.reset();
  m_presentationFormatContract.reset();
  m_preparedGamescopePqAuthority.reset();
  m_pqPresentationPrepared = false;
  return status;
}

VulkanWaylandFrameStatus VulkanRuntimeWaylandTarget::ProgressPresentedReleasesForQuiesce() noexcept
{
  if (!m_target.IsReady())
    return VulkanWaylandFrameStatus::SUCCESS;
  return m_target.Lifecycle()->ProgressPresentedReleases(*m_target.Swapchain());
}

VulkanWaylandFrameStatus VulkanRuntimeWaylandTarget::ProgressExactPresentReleaseForSupersession(
    const VulkanWaylandPresentOperationIdentity& operation) noexcept
{
  if (!m_target.IsReady() || !m_target.Swapchain() || !m_target.Lifecycle() ||
      !operation.IsValid() || operation.executionContext != m_target.Swapchain()->ExecutionContext() ||
      operation.swapchainGeneration != m_target.Swapchain()->Generation() ||
      operation.surfaceGeneration != m_target.Swapchain()->SurfaceGeneration())
    return VulkanWaylandFrameStatus::STALE_GENERATION;
  return m_target.Lifecycle()->ProgressExactPresentRelease(*m_target.Swapchain(), operation);
}

VulkanWaylandPresentReleaseStatus
VulkanRuntimeWaylandTarget::WaitForPresentedReleasesForFinalShutdown() noexcept
{
  if (!m_target.IsReady())
    return VulkanWaylandPresentReleaseStatus::RELEASED;
  return m_target.Lifecycle()->WaitForPresentedReleases(*m_target.Swapchain());
}

bool VulkanRuntimeWaylandTarget::HasOutstandingPresentationOwnership() const noexcept
{
  return m_target.IsReady() && m_target.Lifecycle()->HasOutstandingPresentationOwnership();
}

bool VulkanRuntimeWaylandTarget::RequiresTerminalDirectWriteTeardown() const noexcept
{
  return m_target.IsReady() && m_target.Lifecycle()->RequiresTerminalDirectWriteTeardown();
}

VulkanWaylandPresentationShutdownStatus VulkanRuntimeWaylandTarget::DestroyForFinalShutdown(
    const VulkanTerminalDeviceTeardownAuthority& authority) noexcept
{
  if (!m_foundation || !authority.IsValid() ||
      authority.Device() != m_foundation->Device().Get() ||
      authority.ExecutionContext() != m_foundation->Device().ExecutionContext())
    return VulkanWaylandPresentationShutdownStatus::INVALID_AUTHORITY;

  if (m_target.IsReady())
    return DestroyForFinalShutdown(authority, m_target.Identity());

  // A core-ready candidate can own VkSurfaceKHR before a swapchain exists. There is no
  // presentation lifecycle to retire in this case; dropping the sole owner here preserves the
  // same surface-before-wl_surface order without manufacturing a target generation.
  if (m_surface &&
      (!m_surface->IsValid() || m_surface->Instance() != m_foundation->Instance().Get() ||
       m_surface->ExecutionContext() != authority.ExecutionContext() ||
       !m_surface->SurfaceIdentity().IsValid()))
    return VulkanWaylandPresentationShutdownStatus::INVALID_TARGET_STATE;
  m_surface.reset();
  m_foundation = nullptr;
  m_presentationGeneration = 0;
  m_pqPresentationRepresentation.reset();
  m_presentationFormatContract.reset();
  m_preparedGamescopePqAuthority.reset();
  m_pqPresentationPrepared = false;
  return VulkanWaylandPresentationShutdownStatus::DESTROYED;
}
} // namespace KODI::RENDERING::VULKAN
