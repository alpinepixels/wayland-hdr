#include "VulkanVideoRenderer.h"

#include "VulkanVideoRenderTargetPreparation.h"
#include "VulkanGamescopePqActivation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboScalerPresets.h"
#include "utils/VulkanDiagnosticControl.h"
#include "utils/VulkanBackgroundVideoTrace.h"

#include "ServiceBroker.h"
#include "guilib/GUIWindowManager.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoOutputShadow.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "VulkanRuntimeBundle.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#include "utils/log.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string_view>
#include <utility>

extern "C"
{
#include <libavutil/pixdesc.h>
}

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr std::string_view RENDERER_ID{"vulkan-native"};

const char* Vd5LayoutName(KODI::VIDEO::VideoSourceLayoutKind kind)
{
  using enum KODI::VIDEO::VideoSourceLayoutKind;
  switch (kind)
  {
    case UNKNOWN: return "UNKNOWN";
    case SOFTWARE_PLANES: return "SOFTWARE_PLANES";
    case HARDWARE_PLANES: return "HARDWARE_PLANES";
    case PLATFORM_OPAQUE: return "PLATFORM_OPAQUE";
  }
  return "UNKNOWN";
}

const char* OperationStatusName(
    KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus status) noexcept
{
  using enum KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;
  switch (status)
  {
    case SUCCESS: return "SUCCESS";
    case CPU_BUSY: return "CPU_BUSY";
    case RETRY_LATER: return "RETRY_LATER";
    case UNSUPPORTED: return "UNSUPPORTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case STALE_TARGET: return "STALE_TARGET";
    case STALE_LAYOUT: return "STALE_LAYOUT";
    case STALE_SURFACE: return "STALE_SURFACE";
    case PRESENTATION_REVOKED: return "PRESENTATION_REVOKED";
    case BACKEND_OR_DEVICE_LOST: return "BACKEND_OR_DEVICE_LOST";
    case BACKEND_ERROR: return "BACKEND_ERROR";
    case UNSUPPORTED_SOURCE_RESOURCE: return "UNSUPPORTED_SOURCE_RESOURCE";
    case MALFORMED_EXTERNAL_DESCRIPTOR: return "MALFORMED_EXTERNAL_DESCRIPTOR";
    case UNSUPPORTED_EXTERNAL_FOURCC: return "UNSUPPORTED_EXTERNAL_FOURCC";
    case UNSUPPORTED_EXTERNAL_MODIFIER: return "UNSUPPORTED_EXTERNAL_MODIFIER";
    case UNSUPPORTED_EXTERNAL_TOPOLOGY: return "UNSUPPORTED_EXTERNAL_TOPOLOGY";
    case INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN: return "INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN";
    case EXTERNAL_IMPORT_UNAVAILABLE: return "EXTERNAL_IMPORT_UNAVAILABLE";
    case EXTERNAL_EXPORT_FAILED: return "EXTERNAL_EXPORT_FAILED";
    case EXTERNAL_SYNC_FAILED: return "EXTERNAL_SYNC_FAILED";
    case EXTERNAL_TEXTURE_IMPORT_FAILED: return "EXTERNAL_TEXTURE_IMPORT_FAILED";
  }
  return "UNKNOWN";
}

bool SameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool SameOutputState(const KODI::VIDEO::VideoOutputColorState& left,
                     const KODI::VIDEO::VideoOutputColorState& right)
{
  return KODI::VIDEO::HasSameQualifiedPhysicalOutput(left, right) &&
         left.renderTarget.mode == right.renderTarget.mode;
}

const char* OutputSignalSupportFailure(
    const KODI::VIDEO::VideoOutputColorState& output,
    const KODI::VIDEO::OutputImageDescriptionContract* imageDescription,
    const VulkanRuntimeBundle* runtime,
    VulkanRuntimeVideoGraph* graph,
    const std::shared_ptr<std::atomic_bool>& runtimeValidity,
    uint64_t rendererExecutionGeneration) noexcept
{
  using namespace KODI::VIDEO;
  if (!IsVideoColorOutputStateValid(output))
    return "INVALID_OUTPUT_STATE";
  if (!graph || !runtimeValidity || !runtimeValidity->load(std::memory_order_acquire) ||
      graph->RuntimeValidityToken() != runtimeValidity)
    return "RUNTIME_UNAVAILABLE";
  if (graph->RuntimeGeneration() == 0)
    return "RUNTIME_GENERATION_UNAVAILABLE";
  if (graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
      !graph->IsAcceptingNewWork())
    return "VIDEO_GRAPH_NOT_ACTIVE";
  if (rendererExecutionGeneration == 0)
    return "RENDERER_EXECUTION_GENERATION_UNAVAILABLE";
  const auto& policy = graph->OutputPolicy();
  if (!policy || !policy->IsValid())
    return "OUTPUT_POLICY_UNAVAILABLE";
  if (output.renderTarget.mode !=
          VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT ||
      output.renderTarget.mode != graph->RenderTargetMode())
    return "RENDER_TARGET_MODE_UNSUPPORTED";

  switch (output.encoding)
  {
    case OutputEncoding::SDR_BT709:
      if (output.mode != VideoOutputMode::SDR ||
          policy->encoding != OutputSurfaceEncoding::SDR ||
          policy->outputPrimaries != OutputColorPrimaries::BT709)
        return "SDR_POLICY_MISMATCH";
      return nullptr;
    case OutputEncoding::PQ_BT2020:
      if (output.mode != VideoOutputMode::HDR_PQ ||
          policy->encoding != OutputSurfaceEncoding::PQ ||
          policy->outputPrimaries != OutputColorPrimaries::BT2020)
        return "PQ_POLICY_MISMATCH";
      if (!imageDescription)
        return "OUTPUT_IMAGE_DESCRIPTION_CONTRACT_UNAVAILABLE";
      if (imageDescription->encoding != OutputSurfaceEncoding::PQ ||
          imageDescription->primaries != OutputColorPrimaries::BT2020 ||
          imageDescription->transfer != OutputColorTransfer::PQ ||
          (imageDescription->range != OutputColorRange::FULL &&
           imageDescription->range != OutputColorRange::LIMITED) ||
          !imageDescription->staticMetadata.IsStructurallyValid())
        return "OUTPUT_IMAGE_DESCRIPTION_CONTRACT_INVALID";
      if (output.outputSignal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
          output.outputSignal.equivalence == OutputMetadataEquivalence::PROVEN_SOURCE)
      {
        if (!HasSameStaticHdrMetadata(imageDescription->staticMetadata,
                                      output.outputSignal.staticMetadata))
          return "OUTPUT_IMAGE_DESCRIPTION_SOURCE_METADATA_MISMATCH";
      }
      else if (output.outputSignal.decision == OutputStaticMetadataDecision::OMIT &&
               output.outputSignal.equivalence == OutputMetadataEquivalence::NOT_PROVEN)
      {
        if (imageDescription->staticMetadata.masteringDisplay ||
            imageDescription->staticMetadata.contentLight)
          return "OUTPUT_IMAGE_DESCRIPTION_UNQUALIFIED_METADATA";
      }
      else
        return "OUTPUT_IMAGE_DESCRIPTION_METADATA_POLICY_UNSUPPORTED";

      // Gamescope's native WSI owns PQ colour signalling and does not publish a
      // wp_image_description_v1. Validate its separate, exact prepared transport
      // instead of demanding an impossible Wayland object. This is a *preflight*
      // for renderer admission, not a PRESENTED receipt or a substitute for the
      // committing owner's live Gamescope authority re-read.
      if (runtime && runtime->PreparedGamescopePqVideoSignal())
      {
        const auto& signal = *runtime->PreparedGamescopePqVideoSignal();
        const auto& target = runtime->OutputPresentationTargetIdentity();
        const auto* foundation = runtime->Foundation();
        const VulkanGamescopePqTargetIdentity runtimeTarget{
            signal.authority.target.connectionGeneration,
            signal.authority.target.outputGeneration, target.surface.generation,
            target.drawable.value, runtime->OwnerInstanceIdentity().value,
            runtime->Generation(),
            foundation ? foundation->Device().ExecutionContext()
                       : GraphicsExecutionContextIdentity{}};
        const auto check = CheckGamescopePqVideoSignalPreparation(
            signal.authority, signal.surface, runtimeTarget, signal.representation);
        if (check != VulkanGamescopePqVideoSignalCheck::READY ||
            runtime->CandidateImageDescription())
          return "GAMESCOPE_PQ_PREPARATION_NOT_CURRENT";
        return nullptr;
      }
      if (!runtime || !runtime->CandidateImageDescription())
        return "CANDIDATE_IMAGE_DESCRIPTION_UNAVAILABLE";
      {
        const auto candidate = runtime->CandidateImageDescription()->GetSnapshot();
        const auto policyIdentity =
            OutputPolicyGenerationIdentity{policy->authorityIdentity, policy->generation};
        if (candidate.identity.runtimeCandidate != runtime->OwnerInstanceIdentity() ||
            candidate.identity.runtimeGeneration != runtime->Generation() ||
            candidate.identity.outputPolicy != policyIdentity ||
            candidate.identity.surface != runtime->OutputPresentationTargetIdentity().surface ||
            candidate.identity.drawable.value !=
                runtime->OutputPresentationTargetIdentity().drawable.value)
          return "CANDIDATE_IMAGE_DESCRIPTION_IDENTITY_MISMATCH";
        if (candidate.createStatus !=
                KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationCreateStatus::CREATED ||
            (candidate.state !=
                 KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState::PENDING &&
             candidate.state !=
                 KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState::READY))
          return "CANDIDATE_IMAGE_DESCRIPTION_NOT_PREPARED";
        if (!candidate.parameters ||
            !HasSameOutputImageDescriptionContract(*candidate.parameters, *imageDescription))
          return "CANDIDATE_IMAGE_DESCRIPTION_CONTRACT_MISMATCH";
      }
      return nullptr;
    case OutputEncoding::HLG_BT2020:
    case OutputEncoding::NATIVE_DOLBY_VISION:
    case OutputEncoding::INVALID:
      return "OUTPUT_ENCODING_UNSUPPORTED";
  }
  return "OUTPUT_ENCODING_UNSUPPORTED";
}

}

VulkanVideoRenderer::ConfigurationKey VulkanVideoRenderer::ConfigurationKey::FromPicture(
    const VideoPicture& picture) noexcept
{
  const auto& layout = picture.sourceColorState.layout;
  return {picture.iWidth, picture.iHeight, layout.kind,
          layout.codedWidth, layout.codedHeight, layout.pixelFormat, layout.planeCount,
          layout.storageDepth, picture.executionScanState.scan,
          picture.executionScanState.scanOrigin};
}

bool VulkanVideoRenderer::ConfigurationKey::IsValid() const noexcept
{
  return width > 0 && height > 0 && layoutKind != KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN &&
         codedWidth != 0 && codedHeight != 0 && pixelFormat != AV_PIX_FMT_NONE && planeCount != 0 &&
         storageDepth != 0 && executionScan != KODI::VIDEO::VideoSourceScanType::UNKNOWN &&
         executionScanOrigin != KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED;
}

CBaseRenderer* VulkanVideoRenderer::Create(
    CVideoBuffer*, const VIDEOPLAYER::RendererCreationContext& context)
{
  if (!context.vulkanVideoGraph || !context.vulkanVideoRuntimeValid ||
      !context.vulkanVideoRuntimeValid->load(std::memory_order_acquire))
    return nullptr;
  return new VulkanVideoRenderer(*context.vulkanVideoGraph, context.vulkanVideoRuntimeValid,
                                 context.vulkanRuntimeExecutionAuthority);
}

void VulkanVideoRenderer::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRendererWithContext(
      std::string{RENDERER_ID}, &VulkanVideoRenderer::Create);
}

bool VulkanVideoRenderer::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  auto configurationLease = AcquireConfigurationLease();
  auto* graph = configurationLease && configurationLease.Runtime()
                    ? configurationLease.Runtime()->VideoGraphForExecution()
                    : m_executionAuthority ? nullptr : m_graph;
  const auto runtimeValid = m_executionAuthority
                                ? graph ? graph->RuntimeValidityToken() : nullptr
                                : m_runtimeValid;
  m_configured = graph != nullptr && runtimeValid &&
                 runtimeValid->load(std::memory_order_acquire) &&
                 picture.sourceColorState.layout.IsStructurallyValid();
  if (m_configured)
  {
    const auto key = ConfigurationKey::FromPicture(picture);
    m_configured = key.IsValid();
    if (m_configured)
      m_configurationKey = key;
  }
  if (m_configured)
  {
    // Native Vulkan uses the same RenderManager/CBaseRenderer geometry
    // authority as the established video renderers.  Without initializing
    // these inherited fields, GetVideoRect() remains empty and the native
    // VIDEO_GUI bridge cannot form a destination placement.
    m_fps = fps;
    if (CServiceBroker::GetWinSystem())
    {
      m_sourceWidth = picture.iWidth;
      m_sourceHeight = picture.iHeight;
      m_renderOrientation = orientation;
      m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
                 GetFlagsStereoMode(picture.stereoMode);
      CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
      SetViewMode(m_videoSettings.m_ViewMode);
      ManageRenderArea();
    }
  }
  if (!m_configured)
    m_configurationKey.reset();
  return m_configured;
}

void VulkanVideoRenderer::SetCurrentSourceLifetimeAuthority(
    const ::VideoSourceLifetimeIdentity& lifetime) noexcept
{
  m_sourceLifetime = lifetime.IsValid()
                         ? std::optional<::VideoSourceLifetimeIdentity>{lifetime}
                         : std::nullopt;
  if (m_executionAuthority)
    m_executionAuthority->SetCanonicalSourceLifetimeAuthority(lifetime);
  else if (m_graph)
    m_graph->SetCanonicalSourceLifetimeAuthority(lifetime);
}

unsigned int VulkanVideoRenderer::RenderManagerBufferCountForProducerCapacity(
    uint32_t producerCapacity) noexcept
{
  // RenderManager reserves index zero for its presentation sentinel. Do not
  // invent capacity here: expose exactly the producer's bounded capacity plus
  // that reserved index, and fail closed on an unrepresentable value.
  if (producerCapacity == 0 ||
      producerCapacity >= std::numeric_limits<unsigned int>::max())
    return 0;
  return static_cast<unsigned int>(producerCapacity + 1);
}

CRenderInfo VulkanVideoRenderer::GetRenderInfo()
{
  CRenderInfo info;
  // ProcessInfo may query renderer capabilities before Configure() attaches a graph.
  info.m_deintMethods.push_back(EINTERLACEMETHOD::VS_INTERLACEMETHOD_RENDER_BOB);
  auto configurationLease = AcquireConfigurationLease();
  auto* graph = configurationLease && configurationLease.Runtime()
                    ? configurationLease.Runtime()->VideoGraphForExecution()
                    : m_executionAuthority ? nullptr : m_graph;
  if (!graph)
    return info;

  info.max_buffer_size = RenderManagerBufferCountForProducerCapacity(
      graph->PresentationBufferCapacity());
  info.max_past_frames = 0;
  info.max_future_frames = 0;
  return info;
}

VulkanRuntimeExecutionAuthority::Lease
VulkanVideoRenderer::AcquireConfigurationLease() const noexcept
{
  if (!m_executionAuthority)
    return {};
  auto candidate = m_executionAuthority->AcquireCandidate();
  if (candidate && candidate.Runtime() && candidate.Runtime()->VideoGraphForExecution())
    return candidate;
  auto active = m_executionAuthority->AcquireActive();
  if (active && active.Runtime() && active.Runtime()->VideoGraphForExecution())
    return active;
  return {};
}

bool VulkanVideoRenderer::IsConfigured()
{
  if (!m_configured)
    return false;
  if (!m_executionAuthority)
    return m_graph != nullptr;
  auto lease = AcquireConfigurationLease();
  return lease && lease.Runtime() && lease.Runtime()->VideoGraphForExecution();
}

KODI::VIDEO::RendererQualifiedExecutionClass
VulkanVideoRenderer::GetQualifiedExecutionClass() const
{
  return KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR;
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus VulkanVideoRenderer::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  return SubmitColorOutputSignal(output, nullptr);
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus VulkanVideoRenderer::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output,
    const KODI::VIDEO::OutputImageDescriptionContract* imageDescription)
{
  return SubmitColorOutputSignalForRuntimeRequest(output, imageDescription, nullptr);
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus
VulkanVideoRenderer::SubmitColorOutputSignalForRuntimeRequest(
    const KODI::VIDEO::VideoOutputColorState& output,
    const KODI::VIDEO::OutputImageDescriptionContract* imageDescription,
    const KODI::WINDOWING::RuntimeOutputRequest* runtimeOutputRequest)
{
  using KODI::VIDEO::ColorOutputSignalSubmissionStatus;
  m_outputSignalAcknowledgement.reset();
  const uint64_t rendererExecutionGeneration = GetRendererExecutionGeneration();
  VulkanRuntimeExecutionAuthority::Lease executionLease;
  VulkanRuntimeExecutionAuthority::GraphLifetimePin graphLifetimePin;
  VulkanRuntimeBundle* runtimeBundle{};
  VulkanRuntimeVideoGraph* graph{};
  std::shared_ptr<std::atomic_bool> runtimeValid = m_runtimeValid;
  if (m_executionAuthority)
  {
    executionLease = m_executionAuthority->AcquireExecutableForOutput(output);
    if (!executionLease)
    {
      const auto routes = m_executionAuthority->ObserveExecutionForOutput(output);
      const auto candidateLease = m_executionAuthority->AcquireCandidate();
      const auto* candidateRuntime = candidateLease ? candidateLease.Runtime() : nullptr;
      const auto candidateRequest = candidateRuntime
                                        ? candidateRuntime->RuntimeOutputRequestProvenance()
                                        : std::nullopt;
      const auto expectedDomain =
          output.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020
              ? KODI::WINDOWING::RuntimeOutputDomain::HDR
              : output.encoding == KODI::VIDEO::OutputEncoding::SDR_BT709
                    ? KODI::WINDOWING::RuntimeOutputDomain::SDR
                    : KODI::WINDOWING::RuntimeOutputDomain::SDR;
      const bool matchingVideoGuiCandidate =
          candidateLease && candidateRuntime && candidateRequest && candidateRequest->IsValid() &&
          runtimeOutputRequest && runtimeOutputRequest->IsValid() &&
          *candidateRequest == *runtimeOutputRequest &&
          candidateRequest->domain == expectedDomain &&
          candidateRequest->participants == KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
          KODI::VIDEO::ExpectedVideoGuiDomainContract(output.encoding, output.mode).has_value() &&
          KODI::VIDEO::IsVideoColorOutputStateValid(output) &&
          m_executionAuthority->IsCurrent(candidateLease, output) &&
          routes.candidate.published && routes.candidate.matchesRequestedOutput &&
          routes.candidate.owner.IsValid() && routes.candidate.runtimeGeneration != 0 &&
          (routes.candidate.blockReason ==
                   VulkanRuntimeExecutionAuthority::ExecutionBlockReason::VIDEO_GRAPH_UNAVAILABLE ||
           routes.candidate.runtimeValid) &&
          (routes.candidate.blockReason ==
               VulkanRuntimeExecutionAuthority::ExecutionBlockReason::VIDEO_GRAPH_UNAVAILABLE ||
           routes.candidate.blockReason ==
               VulkanRuntimeExecutionAuthority::ExecutionBlockReason::ATTACHMENT_INACTIVE ||
           routes.candidate.blockReason ==
               VulkanRuntimeExecutionAuthority::ExecutionBlockReason::ADMISSION_CLOSED);
      if (matchingVideoGuiCandidate)
      {
        KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
            "VULKAN-VIDEO OUTPUT_SIGNAL_ACK result=RETRY_LATER reason=MATCHING_RUNTIME_PENDING "
            "candidateOwner={} candidateRuntimeGeneration={} candidateAuthorityGeneration={} "
            "candidateBlock={} outputEncoding={} outputMode={} requestGeneration={}",
            routes.candidate.owner.value, routes.candidate.runtimeGeneration,
            routes.candidate.authorityGeneration,
            static_cast<int>(routes.candidate.blockReason), static_cast<int>(output.encoding),
            static_cast<int>(output.mode), runtimeOutputRequest->generation);
        return ColorOutputSignalSubmissionStatus::MATCHING_RUNTIME_PENDING;
      }
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-VIDEO EXECUTION_ROUTE result=UNAVAILABLE outputEncoding={} outputMode={} "
          "activePublished={} activeMatches={} activeExecutable={} activeBlock={} activeOwner={} "
          "activeRuntime={} candidatePublished={} candidateMatches={} candidateExecutable={} "
          "candidateBlock={} candidateOwner={} candidateRuntime={}",
          static_cast<int>(output.encoding), static_cast<int>(output.mode),
          routes.active.published, routes.active.matchesRequestedOutput,
          routes.active.executable, static_cast<int>(routes.active.blockReason),
          routes.active.owner.value, routes.active.runtimeGeneration,
          routes.candidate.published, routes.candidate.matchesRequestedOutput,
          routes.candidate.executable, static_cast<int>(routes.candidate.blockReason),
          routes.candidate.owner.value, routes.candidate.runtimeGeneration);
    }
    runtimeBundle = executionLease ? executionLease.Runtime() : nullptr;
    if (executionLease)
    {
      graphLifetimePin = m_executionAuthority->AcquireGraphLifetimePin(executionLease);
      graph = graphLifetimePin.Graph();
    }
    else
      graph = nullptr;
    runtimeValid = graph ? graph->RuntimeValidityToken() : nullptr;
  }
  else
    graph = m_graph;
  const char* failure = OutputSignalSupportFailure(
      output, imageDescription, runtimeBundle, graph, runtimeValid,
      rendererExecutionGeneration);
  if (!failure && m_executionAuthority &&
      !m_executionAuthority->IsCurrent(executionLease, output))
    failure = "EXECUTION_AUTHORITY_STALE";
  if (failure)
  {
    const auto logLevel = std::string_view{failure} == "RUNTIME_UNAVAILABLE" ? LOGDEBUG : LOGWARNING;
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO, logLevel,
        "VULKAN-VIDEO OUTPUT_SIGNAL_ACK result=REJECTED reason={} encoding={} mode={} "
        "runtimeGeneration={} rendererExecutionGeneration={} physicalActivation=UNCHANGED",
        failure, static_cast<int>(output.encoding), static_cast<int>(output.mode),
        graph ? graph->RuntimeGeneration() : 0, rendererExecutionGeneration);
    return ColorOutputSignalSubmissionStatus::REJECTED;
  }

  m_outputSignalAcknowledgement = OutputSignalAcknowledgement{
      output,
      imageDescription ? std::optional{*imageDescription} : std::nullopt,
      m_executionAuthority ? nullptr : graph, runtimeValid, graph->OutputPolicy(),
      graph->RuntimeGeneration(), rendererExecutionGeneration, std::move(executionLease),
      std::move(graphLifetimePin)};
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO OUTPUT_SIGNAL_ACK result=ACCEPTED encoding={} mode={} "
      "policyGeneration={} runtimeGeneration={} rendererExecutionGeneration={} "
      "physicalActivation=UNCHANGED",
      static_cast<int>(output.encoding), static_cast<int>(output.mode),
      graph->OutputPolicy()->generation, graph->RuntimeGeneration(),
      rendererExecutionGeneration);
  return ColorOutputSignalSubmissionStatus::ACCEPTED;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission
VulkanVideoRenderer::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& request) const
{
  using namespace KODI::VIDEO;
  const auto reject = [&](RendererQualifiedExecutionRejection reason, const char* reasonName) {
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGWARNING,
        "VULKAN-VIDEO QUALIFIED_EXECUTION_ADMISSION result=REJECTED reason={} "
        "identity={}:{}:{} handle={} rendererGeneration={} rendererExecutionGeneration={}",
        reasonName, request.identity.epoch, request.identity.sequence,
        request.identity.timelineGeneration, request.handle.ToString(),
        request.rendererGeneration, request.rendererExecutionGeneration);
    return RejectRendererQualifiedExecution(request, reason);
  };

  if (!request.IsGenerationQualified() ||
      !ValidateVideoColorRenderRequestTransport(request, request.handle, request.identity))
    return reject(RendererQualifiedExecutionRejection::INVALID_REQUEST, "INVALID_REQUEST");
  if (!m_outputSignalAcknowledgement)
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "OUTPUT_SIGNAL_NOT_ACKNOWLEDGED");

  const auto& acknowledgement = *m_outputSignalAcknowledgement;
  auto* graph = acknowledgement.Graph();
  if (!graph || (m_executionAuthority &&
                 (!acknowledgement.executionLease ||
                  !m_executionAuthority->IsCurrent(acknowledgement.executionLease,
                                                   request.desiredOutput))) ||
      !acknowledgement.runtimeValidity ||
      !acknowledgement.runtimeValidity->load(std::memory_order_acquire) ||
      graph->RuntimeValidityToken() != acknowledgement.runtimeValidity ||
      graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
      !graph->IsAcceptingNewWork() || graph->RuntimeGeneration() == 0)
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "EXECUTION_AUTHORITY_OR_GRAPH_UNAVAILABLE");
  if (request.rendererExecutionGeneration == 0 ||
      request.rendererExecutionGeneration != GetRendererExecutionGeneration())
    return reject(RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION,
                  "STALE_RENDERER_EXECUTION_GENERATION");
  if (acknowledgement.runtimeGeneration != graph->RuntimeGeneration() ||
      acknowledgement.outputPolicy != graph->OutputPolicy() ||
      acknowledgement.rendererExecutionGeneration != GetRendererExecutionGeneration())
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "STALE_OUTPUT_SIGNAL_ACKNOWLEDGEMENT");
  if (!SameOutputState(request.desiredOutput, acknowledgement.output))
    return reject(RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE,
                  "OUTPUT_SIGNAL_MISMATCH");
  // The same two qualified colour-processor shapes the shared libplacebo
  // contract and the GL executors admit: exact qualified execution, or a
  // policy-authorised safe fallback that is itself qualified processing.
  // Which operations are admissible stays with the operation arms below.
  const bool exactQualified = request.disposition == PolicyDisposition::SUPPORTED &&
                              request.execution == ColorExecutionDisposition::QUALIFIED &&
                              request.safeFallbackExecution == SafeFallbackExecution::NONE;
  const bool qualifiedFallback =
      request.disposition == PolicyDisposition::SAFE_FALLBACK &&
      request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      request.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING;
  if ((!exactQualified && !qualifiedFallback) ||
      request.processing.path != ProcessingPath::COLOR_PROCESSOR)
    return reject(request.execution == ColorExecutionDisposition::SAFE_FALLBACK
                      ? RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED
                      : RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING,
                  "QUALIFIED_PROCESSING_UNSUPPORTED");
  const bool hdr10ToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.source.classification == VideoSourceClassification::HDR10 &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      request.processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      graph->SupportsHdr10SignalContainment();
  const bool hdr10PlusToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.source.classification == VideoSourceClassification::HDR10_PLUS &&
      request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
      request.processing.toneMap == ToneMapMode::NONE &&
      request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS &&
      request.processing.colorMap.peakDetection == VideoPeakDetectionMode::DISABLED &&
      KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability() == Hdr10PlusCapability::PROCESS &&
      KODI::VIDEO::LIBPLACEBO::IsS082Hdr10PlusOrHlgProcessingAdmitted(request);
  // HLG-to-PQ is owned by the shared libplacebo S082 contract, which the GL
  // executors and this graph's producer already execute. It covers both a
  // plain HLG source (exact) and an HLG-compatible Dolby Vision base layer
  // (qualified safe fallback); do not restate its source or processing shape
  // here. Only the PQ target is admitted: this executor does not yet own an
  // HLG-to-SDR operation, and GetColorCapabilities() advertises exactly this.
  const bool hlgToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.processing.toneMap == ToneMapMode::HLG_TO_PQ &&
      KODI::VIDEO::LIBPLACEBO::IsS082Hdr10PlusOrHlgProcessingAdmitted(request);
  const bool sdrToPqReferenceWhite =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      IsSdrToPqReferenceWhiteProcessingQualified(request);
  // The central policy request carries the authorised reshape operation. Do
  // not restrict the Vulkan executor to one Dolby Vision profile label: the
  // shared S083 contract validates the single-layer operation and metadata,
  // while the graph capability proves this executor can perform it. Requiring
  // a Dolby Vision description prevents S083's cumulative S082 acceptance
  // from turning this arm into a generic dynamic-metadata route. S084/FEL is
  // deliberately not admitted here.
  const bool dolbyVisionReshapeToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      request.processing.dynamicMetadata == DynamicMetadataMode::PROCESS &&
      (request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED ||
       request.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_APPLY) &&
      request.source.IsStructurallyValid() && request.source.dolbyVision.has_value() &&
      graph->DolbyVisionCapability() != DolbyVisionProcessingCapability::NONE &&
      KODI::VIDEO::LIBPLACEBO::IsS083DolbyVisionProcessingAdmitted(request);
  // S084 is a distinct mandatory layered operation. Admit it only when the
  // shared contract validates the complete residual operation and this graph
  // advertises the libplacebo FEL executor capability. Contributor identity
  // and physical import are checked again on the QualifiedVideoExecution and
  // producer paths before any work is issued.
  const bool dolbyVisionFelToPq =
      request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      request.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      graph->DolbyVisionCapability() == DolbyVisionProcessingCapability::RESIDUAL_FEL &&
      KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(request);
  // A qualified safe fallback is admitted only by an arm that proves its
  // fallback operation through the shared contract.
  if (qualifiedFallback && !hlgToPq)
    return reject(RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED,
                  "QUALIFIED_FALLBACK_ROUTE_UNSUPPORTED");
  if (!hdr10ToPq && !hdr10PlusToPq && !hlgToPq && !sdrToPqReferenceWhite &&
      !dolbyVisionReshapeToPq && !dolbyVisionFelToPq)
    return reject(RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING,
                  request.source.classification == VideoSourceClassification::SDR
                      ? "SDR_TO_PQ_REFERENCE_WHITE_ROUTE_UNSUPPORTED"
                  : request.source.classification == VideoSourceClassification::HLG
                      ? "HLG_PQ_ROUTE_UNSUPPORTED"
                      : "HDR10_PQ_ROUTE_UNSUPPORTED");

  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO QUALIFIED_EXECUTION_ADMISSION result=ACCEPTED reason=EXACT_OUTPUT_ACK "
      "identity={}:{}:{} handle={} rendererGeneration={} rendererExecutionGeneration={} "
      "runtimeGeneration={} policyGeneration={}",
      request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
      request.handle.ToString(), request.rendererGeneration, request.rendererExecutionGeneration,
      acknowledgement.runtimeGeneration,
      acknowledgement.outputPolicy ? acknowledgement.outputPolicy->generation : 0);
  return {qualifiedFallback ? RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK
                            : RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
          request.rendererGeneration, request.rendererExecutionGeneration, std::nullopt,
          std::nullopt};
}

KODI::VIDEO::RendererQualifiedExecutionAdmission
VulkanVideoRenderer::AdmitQualifiedExecution(
    const KODI::VIDEO::QualifiedVideoExecution& execution) const
{
  using namespace KODI::VIDEO;
  auto admission = CBaseRenderer::AdmitQualifiedExecution(execution);
  const auto* const request = execution.ProcessRequest();
  const auto* const direct = execution.DirectAuthorization();
  if (!admission.IsAccepted() || (!request && !direct))
    return admission;

  // A mandatory contributor is admissible only for the exact shared S084
  // operation and the graph's residual-FEL capability. The producer will
  // still require the exact decoded contributor and successful import before
  // issuing any work; this check does not authorize base-only fallback.
  if (execution.resources.auxiliary.requirement ==
      QualifiedVideoResourceRequirement::REQUIRED)
  {
    const auto* const color = execution.ProcessRequest();
    const bool exactFelOperation =
        color && m_outputSignalAcknowledgement && m_outputSignalAcknowledgement->Graph() &&
        m_outputSignalAcknowledgement->Graph()->DolbyVisionCapability() ==
            DolbyVisionProcessingCapability::RESIDUAL_FEL &&
        KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(*color) &&
        execution.contributors.enhancement &&
        execution.contributors.enhancement->decoderEpoch != 0 &&
        execution.contributors.primary == execution.contributors.enhancement->identity &&
        (!execution.contributors.enhancement->colorState ||
         execution.resources.auxiliary.sourceLayoutKind ==
             execution.contributors.enhancement->colorState->layout.kind);
    if (!exactFelOperation)
      return RejectQualifiedVideoExecution(
          execution, RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }

  if (direct && direct->disposition == PolicyDisposition::SAFE_FALLBACK)
  {
    VideoColorPolicyResult policy;
    policy.disposition = direct->disposition;
    policy.execution = direct->execution;
    policy.safeFallbackExecution = direct->safeFallbackExecution;
    policy.reason = direct->reason;
    policy.processing = direct->processing;
    policy.desiredOutput = direct->desiredOutput;
    policy.rendererGeneration = direct->rendererGeneration;
    policy.displayGeneration = direct->displayGeneration;
    policy.settingsGeneration = direct->settingsGeneration;
    policy.outputEnvironment = direct->outputEnvironment;
    if (ValidateColorPolicyTransport(direct->source, policy) !=
        ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT)
      return RejectQualifiedVideoExecution(
          execution, RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
  }
  if (!m_outputSignalAcknowledgement)
    return admission;

  const auto& acknowledgement = *m_outputSignalAcknowledgement;
  auto* const acknowledgedGraph = acknowledgement.Graph();
  VulkanRuntimeVideoGraph::OperationClaim graphOperationClaim;
  if (!acknowledgedGraph ||
      acknowledgedGraph->TryAcquireOperationClaim(graphOperationClaim) !=
          VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED)
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::GRAPH_OPERATION_BUSY);
  if (direct)
  {
    // A direct frame on a staged successor needs a binding to qualify its first output. After
    // exact physical activation, direct PQ frames need the same binding so RenderManager can
    // issue the immutable work ticket required by the PQ composition chain. Ordinary active SDR
    // direct frames stay on the base contract, except centrally qualified Bob frames: the graph
    // needs the exact pair's work identity before it can submit FIELD0. The resulting ticket is
    // issued while the slot is SUBMITTING and grants no presentation or activation authority.
    const auto route = acknowledgement.executionLease
                           ? acknowledgement.executionLease.SelectedRoute()
                           : VulkanRuntimeExecutionAuthority::Route::ACTIVE;
    const bool stagedCandidate = acknowledgement.executionLease &&
                                  route ==
                                      VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE;
    const bool activePqRuntime = acknowledgement.executionLease &&
                                 route == VulkanRuntimeExecutionAuthority::Route::ACTIVE &&
                                 acknowledgement.output.encoding == OutputEncoding::PQ_BT2020;
    const bool activeSdrBobRuntime =
        acknowledgement.executionLease && route == VulkanRuntimeExecutionAuthority::Route::ACTIVE &&
        acknowledgement.output.encoding == OutputEncoding::SDR_BT709 &&
        acknowledgement.output.mode == VideoOutputMode::SDR &&
        direct->fieldRequirement.deinterlace == VideoScanDeinterlaceIntent::RENDER_BOB;
    if (!stagedCandidate && !activePqRuntime && !activeSdrBobRuntime)
      return AttachAdmissionContext(execution, std::move(admission), acknowledgement,
                                    std::move(graphOperationClaim));

    auto* const runtime = acknowledgement.executionLease.Runtime();
    auto* const graph = acknowledgement.Graph();
    const auto domain = ExpectedVideoGuiDomainContract(direct->desiredOutput.encoding,
                                                        direct->desiredOutput.mode);
    const auto* const runtimeEnvironment =
        runtime && runtime->OutputEnvironment() ? &*runtime->OutputEnvironment() : nullptr;
    const auto logSdrBobAdmissionFailure =
        [&](uint8_t predicateId, const char* predicate,
            const KODI::VIDEO::RendererOutputExecutionBinding* binding = nullptr) {
          if (!activeSdrBobRuntime)
            return;
          static const bool enabled = [] {
            const char* const value = std::getenv("KODI_VULKAN_BOB_ADMISSION_DIAGNOSTIC");
            return value && std::string_view{value} == "1";
          }();
          if (!enabled || predicateId >= 64)
            return;
          static std::atomic<uint64_t> loggedPredicates{0};
          const uint64_t bit = uint64_t{1} << predicateId;
          if ((loggedPredicates.fetch_or(bit, std::memory_order_relaxed) & bit) != 0)
            return;

          const auto directEnvironment = direct->outputEnvironment
                                             ? direct->outputEnvironment->Identity()
                                             : OutputEnvironmentIdentity{};
          const auto runtimeEnvironmentIdentity = runtimeEnvironment
                                                      ? runtimeEnvironment->Identity()
                                                      : OutputEnvironmentIdentity{};
          const auto graphPolicy = graph ? graph->OutputPolicy() : std::nullopt;
          const bool runtimeTokenValid = acknowledgement.runtimeValidity &&
              acknowledgement.runtimeValidity->load(std::memory_order_acquire);
          const bool graphTokenMatches = graph && acknowledgement.runtimeValidity &&
              graph->RuntimeValidityToken() == acknowledgement.runtimeValidity;
          const bool executionLeaseCurrent = m_executionAuthority &&
              m_executionAuthority->IsCurrent(acknowledgement.executionLease,
                                              direct->desiredOutput);
          const auto targetGeneration = binding
                                            ? binding->presentationGeneration.value
                                            : runtime ? runtime->OutputPresentationTargetGeneration()
                                                      : 0;
          const auto targetIdentity = binding ? binding->presentationIdentity
                                              : runtime ? runtime->OutputPresentationTargetIdentity()
                                                        : PresentationTargetIdentity{};
          CLog::Log(LOGERROR,
                    "VULKAN-BOB-ADMISSION result=REJECTED predicate={} "
                    "source={}:{}:{} handle={} deint={} sourceScan={}/{} "
                    "executionScan={}/{} fieldPair={} cadence={} "
                    "route={} domainValid={} directIdentityMatch={} directHandleMatch={} "
                    "rendererPolicy={}/{} rendererExecution={}/{} outputStateMatch={} "
                    "runtimePresent={} graphPresent={} runtimeGeneration={}/{} "
                    "runtimeEnvironment={}:{} requestEnvironment={}:{} "
                    "runtimeTokenPresent={} runtimeTokenValid={} graphTokenMatches={} "
                    "graphPolicyMatches={} policyPresent={} policyValid={} "
                    "policyEncoding={} expectedEncoding={} policyPrimaries={} expectedPrimaries={} "
                    "executionAuthorityPresent={} executionLeaseCurrent={} "
                    "bindingPresent={} bindingValid={} targetGeneration={} "
                    "targetSurface={} targetDrawable={}",
                    predicate, direct->identity.epoch, direct->identity.sequence,
                    direct->identity.timelineGeneration, direct->handle.ToString(),
                    static_cast<int>(direct->fieldRequirement.deinterlace),
                    static_cast<int>(direct->fieldRequirement.sourceScan.scan),
                    static_cast<int>(direct->fieldRequirement.sourceScan.fieldOrder),
                    static_cast<int>(direct->fieldRequirement.executionScan.scan),
                    static_cast<int>(direct->fieldRequirement.executionScan.fieldOrder),
                    direct->fieldRequirement.fieldPairRequired,
                    static_cast<int>(direct->fieldRequirement.outputCadence),
                    static_cast<int>(route), domain.has_value(), direct->identity == admission.identity,
                    direct->handle == admission.handle,
                    direct->rendererGeneration, admission.rendererGeneration,
                    direct->rendererExecutionGeneration, admission.rendererExecutionGeneration,
                    SameOutputState(direct->desiredOutput, acknowledgement.output), runtime != nullptr,
                    graph != nullptr, runtime ? runtime->Generation() : 0,
                    acknowledgement.runtimeGeneration, runtimeEnvironmentIdentity.displayGeneration,
                    runtimeEnvironmentIdentity.settingsGeneration, directEnvironment.displayGeneration,
                    directEnvironment.settingsGeneration, acknowledgement.runtimeValidity != nullptr,
                    runtimeTokenValid, graphTokenMatches,
                    graphPolicy == acknowledgement.outputPolicy,
                    acknowledgement.outputPolicy.has_value(),
                    acknowledgement.outputPolicy && acknowledgement.outputPolicy->IsValid(),
                    acknowledgement.outputPolicy
                        ? static_cast<int>(acknowledgement.outputPolicy->encoding)
                        : -1,
                    domain ? static_cast<int>(domain->surfaceEncoding) : -1,
                    acknowledgement.outputPolicy
                        ? static_cast<int>(acknowledgement.outputPolicy->outputPrimaries)
                        : -1,
                    domain ? static_cast<int>(domain->primaries) : -1,
                    m_executionAuthority != nullptr, executionLeaseCurrent, binding != nullptr,
                    binding && binding->IsValid(), targetGeneration,
                    targetIdentity.surface.generation, targetIdentity.drawable.value);
        };

    const auto rejectSdrBobAdmission = [&](uint8_t predicateId, const char* predicate) {
      logSdrBobAdmissionFailure(predicateId, predicate);
      return RejectQualifiedVideoExecution(
          execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
    };

    // Keep the production guard order explicit so a one-shot diagnostic reports the first
    // failed operand without changing the fail-closed admission contract.
    if (!domain)
      return rejectSdrBobAdmission(0, "VIDEO_GUI_DOMAIN_UNAVAILABLE");
    if (direct->identity != admission.identity)
      return rejectSdrBobAdmission(1, "EXECUTION_IDENTITY_MISMATCH");
    if (direct->handle != admission.handle)
      return rejectSdrBobAdmission(2, "EXECUTION_HANDLE_MISMATCH");
    if (direct->rendererGeneration != admission.rendererGeneration)
      return rejectSdrBobAdmission(3, "RENDERER_POLICY_GENERATION_MISMATCH");
    if (direct->rendererExecutionGeneration != admission.rendererExecutionGeneration)
      return rejectSdrBobAdmission(4, "ADMISSION_EXECUTION_GENERATION_MISMATCH");
    if (direct->rendererExecutionGeneration != GetRendererExecutionGeneration())
      return rejectSdrBobAdmission(5, "CURRENT_EXECUTION_GENERATION_MISMATCH");
    if (!SameOutputState(direct->desiredOutput, acknowledgement.output))
      return rejectSdrBobAdmission(6, "OUTPUT_SIGNAL_STATE_MISMATCH");
    if (!runtime)
      return rejectSdrBobAdmission(7, "RUNTIME_MISSING");
    if (!graph)
      return rejectSdrBobAdmission(8, "VIDEO_GRAPH_MISSING");
    if (!runtimeEnvironment)
      return rejectSdrBobAdmission(9, "RUNTIME_OUTPUT_ENVIRONMENT_MISSING");
    if (!direct->outputEnvironment)
      return rejectSdrBobAdmission(10, "REQUEST_OUTPUT_ENVIRONMENT_MISSING");
    if (!acknowledgement.runtimeValidity)
      return rejectSdrBobAdmission(12, "RUNTIME_VALIDITY_TOKEN_MISSING");
    if (!acknowledgement.runtimeValidity->load(std::memory_order_acquire))
      return rejectSdrBobAdmission(13, "RUNTIME_INVALID");
    if (graph->RuntimeValidityToken() != acknowledgement.runtimeValidity)
      return rejectSdrBobAdmission(14, "GRAPH_RUNTIME_TOKEN_MISMATCH");
    if (graph->RuntimeGeneration() != acknowledgement.runtimeGeneration)
      return rejectSdrBobAdmission(15, "GRAPH_RUNTIME_GENERATION_MISMATCH");
    if (runtime->Generation() != acknowledgement.runtimeGeneration)
      return rejectSdrBobAdmission(16, "RUNTIME_GENERATION_MISMATCH");
    if (graph->OutputPolicy() != acknowledgement.outputPolicy)
      return rejectSdrBobAdmission(17, "GRAPH_OUTPUT_POLICY_MISMATCH");
    if (!acknowledgement.outputPolicy)
      return rejectSdrBobAdmission(18, "OUTPUT_POLICY_MISSING");
    if (!acknowledgement.outputPolicy->IsValid())
      return rejectSdrBobAdmission(19, "OUTPUT_POLICY_INVALID");
    if (acknowledgement.outputPolicy->encoding != domain->surfaceEncoding)
      return rejectSdrBobAdmission(20, "OUTPUT_POLICY_ENCODING_MISMATCH");
    if (acknowledgement.outputPolicy->outputPrimaries != domain->primaries)
      return rejectSdrBobAdmission(21, "OUTPUT_POLICY_PRIMARIES_MISMATCH");
    if (!m_executionAuthority)
      return rejectSdrBobAdmission(22, "EXECUTION_AUTHORITY_MISSING");
    if (!m_executionAuthority->IsCurrent(acknowledgement.executionLease,
                                         direct->desiredOutput))
      return rejectSdrBobAdmission(23, "EXECUTION_LEASE_NOT_CURRENT");
    if (direct->outputEnvironment->Identity() != runtimeEnvironment->Identity())
    {
      logSdrBobAdmissionFailure(11, "OUTPUT_ENVIRONMENT_IDENTITY_MISMATCH");
      auto rejected = RejectQualifiedVideoExecution(
          execution, RendererQualifiedExecutionRejection::OUTPUT_ENVIRONMENT_IDENTITY_MISMATCH);
      rejected.outputEnvironmentMismatch = RendererOutputEnvironmentMismatchObservation{
          runtime->OwnerInstanceIdentity(),
          runtime->Generation(),
          {acknowledgement.outputPolicy->authorityIdentity,
           acknowledgement.outputPolicy->generation},
          runtimeEnvironment->Identity(),
          PresentationTargetGeneration{runtime->OutputPresentationTargetGeneration()},
          runtime->OutputPresentationTargetIdentity()};
      return rejected;
    }

    RendererOutputExecutionBinding binding;
    binding.owner = runtime->OwnerInstanceIdentity();
    binding.runtimeGeneration = runtime->Generation();
    binding.outputPolicy = {acknowledgement.outputPolicy->authorityIdentity,
                            acknowledgement.outputPolicy->generation};
    binding.outputEnvironment = runtimeEnvironment->Identity();
    binding.executionContextGeneration = graph->ExecutionContext().contextGeneration;
    binding.presentationGeneration =
        PresentationTargetGeneration{runtime->OutputPresentationTargetGeneration()};
    binding.presentationIdentity = runtime->OutputPresentationTargetIdentity();
    if (const auto& description = runtime->CandidateImageDescription(); description)
      binding.imageDescriptionResourceGeneration =
          description->GetSnapshot().preparedResourceGeneration;
    if (!binding.IsValid())
    {
      logSdrBobAdmissionFailure(24, "OUTPUT_EXECUTION_BINDING_INVALID", &binding);
      return RejectQualifiedVideoExecution(
          execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
    }
    admission.outputBinding = std::move(binding);
    return AttachAdmissionContext(execution, std::move(admission), acknowledgement,
                                  std::move(graphOperationClaim));
  }

  if (!acknowledgement.executionLease || !acknowledgedGraph ||
      request->identity != admission.identity || request->handle != admission.handle ||
      request->rendererExecutionGeneration != acknowledgement.rendererExecutionGeneration ||
      acknowledgement.rendererExecutionGeneration != admission.rendererExecutionGeneration ||
      acknowledgedGraph->RuntimeGeneration() != acknowledgement.runtimeGeneration ||
      acknowledgedGraph->OutputPolicy() != acknowledgement.outputPolicy ||
      (m_executionAuthority &&
       !m_executionAuthority->IsCurrent(acknowledgement.executionLease,
                                        acknowledgement.output)))
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);

  auto* const runtime = acknowledgement.executionLease.Runtime();
  if (!runtime || !acknowledgement.outputPolicy || !runtime->OutputEnvironment())
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);

  RendererOutputExecutionBinding binding;
  binding.owner = runtime->OwnerInstanceIdentity();
  binding.runtimeGeneration = runtime->Generation();
  binding.outputPolicy = {acknowledgement.outputPolicy->authorityIdentity,
                          acknowledgement.outputPolicy->generation};
  binding.outputEnvironment = runtime->OutputEnvironment()->Identity();
  binding.executionContextGeneration = acknowledgedGraph
                                           ? acknowledgedGraph->ExecutionContext()
                                                 .contextGeneration
                                           : 0;
  binding.presentationGeneration =
      PresentationTargetGeneration{runtime->OutputPresentationTargetGeneration()};
  binding.presentationIdentity = runtime->OutputPresentationTargetIdentity();
  if (const auto& description = runtime->CandidateImageDescription(); description)
    binding.imageDescriptionResourceGeneration =
        description->GetSnapshot().preparedResourceGeneration;
  if (binding.IsValid())
    admission.outputBinding = std::move(binding);
  return AttachAdmissionContext(execution, std::move(admission), acknowledgement,
                                std::move(graphOperationClaim));
}

KODI::VIDEO::RendererQualifiedExecutionAdmission
VulkanVideoRenderer::AttachAdmissionContext(
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::RendererQualifiedExecutionAdmission admission,
    const OutputSignalAcknowledgement& acknowledgement,
    VulkanRuntimeVideoGraph::OperationClaim operationClaim) const
{
  using namespace KODI::VIDEO;
  if (!admission.IsAccepted() || !m_executionAuthority)
    return admission;

  const auto* const identity = execution.Identity();
  const auto* const handle = execution.Handle();
  const auto* const process = execution.ProcessRequest();
  const auto* const direct = execution.DirectAuthorization();
  const auto* const desiredOutput = process ? &process->desiredOutput
                                  : direct ? &direct->desiredOutput
                                           : nullptr;
  if (!identity || !handle || !desiredOutput || !acknowledgement.executionLease ||
      !acknowledgement.Graph() || admission.identity != *identity ||
      admission.handle != *handle || !SameOutputState(*desiredOutput, acknowledgement.output))
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);

  auto selectedLease = m_executionAuthority->DuplicateLease(acknowledgement.executionLease);
  if (!selectedLease || selectedLease.Identity() != acknowledgement.executionLease.Identity() ||
      selectedLease.SelectedRoute() != acknowledgement.executionLease.SelectedRoute())
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  auto graphPin = m_executionAuthority->AcquireGraphLifetimePin(
      selectedLease, acknowledgement.Graph());
  auto* const graph = graphPin.Graph();
  auto* const runtime = selectedLease.Runtime();
  if (!graph || !runtime || graph != acknowledgement.Graph() ||
      !operationClaim.IsFor(*graph) ||
      !m_executionAuthority->IsCurrent(selectedLease, *desiredOutput) ||
      graph->RuntimeGeneration() != selectedLease.RuntimeGeneration() ||
      graph->ExecutionContext() != selectedLease.Identity()->ExecutionContext() ||
      !acknowledgement.runtimeValidity ||
      graph->RuntimeValidityToken() != acknowledgement.runtimeValidity ||
      !acknowledgement.runtimeValidity->load(std::memory_order_acquire) ||
      graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE ||
      !graph->IsAcceptingNewWork())
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);

  try
  {
    auto context = std::make_unique<AdmissionContext>();
    context->identity = *identity;
    context->handle = *handle;
    context->rendererGeneration = admission.rendererGeneration;
    context->rendererExecutionGeneration = admission.rendererExecutionGeneration;
    context->output = *desiredOutput;
    context->outputBinding = admission.outputBinding;
    context->route = selectedLease.SelectedRoute();
    context->owner = selectedLease.Identity()->OwnerIdentity();
    context->runtimeGeneration = selectedLease.RuntimeGeneration();
    context->authorityGeneration = selectedLease.AuthorityGeneration();
    context->executionContext = selectedLease.Identity()->ExecutionContext();
    context->executionLease = std::move(selectedLease);
    context->graphLifetimePin = std::move(graphPin);
    context->graphOperationClaim = std::move(operationClaim);
    admission.backendContext = std::move(context);
  }
  catch (...)
  {
    return RejectQualifiedVideoExecution(
        execution, RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  }
  return admission;
}

RendererSubmissionCapacity VulkanVideoRenderer::GetSubmissionCapacity() const
{
  if (m_executionAuthority)
  {
    // Capacity is a renderer-wide hint, not an output-specific execution grant. A closed or
    // not-yet-admissible staged candidate must not hide the still-usable presentation-active
    // predecessor (notably for ordinary SDR). Exact output routing and currentness remain the
    // responsibility of SubmitColorOutputSignal()/AdmitQualifiedExecution().
    auto executable = m_executionAuthority->AcquireExecutable();
    if (executable)
      return RendererSubmissionCapacity::UNKNOWN;

    const auto observation = m_executionAuthority->ObserveExecution();
    const auto& active = observation.active;
    const auto& candidate = observation.candidate;

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO CAPACITY result=BLOCKED "
        "activePublished={} activeExecutable={} activeReason={} "
        "activeOwner={} activeRuntimeGeneration={} activeAuthorityGeneration={} "
        "activeGraph={} activeRuntimeValid={} activeAttachmentActive={} activeAccepting={} "
        "candidatePublished={} candidateExecutable={} candidateReason={} "
        "candidateOwner={} candidateRuntimeGeneration={} candidateAuthorityGeneration={} "
        "candidateGraph={} candidateRuntimeValid={} candidateAttachmentActive={} "
        "candidateAccepting={}",
        active.published, active.executable, static_cast<int>(active.blockReason),
        active.owner.value, active.runtimeGeneration, active.authorityGeneration,
        active.graphIdentity, active.runtimeValid, active.attachmentActive, active.accepting,
        candidate.published, candidate.executable, static_cast<int>(candidate.blockReason),
        candidate.owner.value, candidate.runtimeGeneration, candidate.authorityGeneration,
        candidate.graphIdentity, candidate.runtimeValid, candidate.attachmentActive,
        candidate.accepting);

    return RendererSubmissionCapacity::BLOCKED;
  }

  auto* graph = m_graph;
  const auto runtimeValid = graph ? graph->RuntimeValidityToken() : m_runtimeValid;
  if (!graph || !runtimeValid || !runtimeValid->load(std::memory_order_acquire) ||
      !graph->IsAcceptingNewWork() ||
      graph->AttachmentState() != VulkanVideoGraphAttachmentState::ACTIVE)
    return RendererSubmissionCapacity::BLOCKED;
  return RendererSubmissionCapacity::UNKNOWN;
}

KODI::VIDEO::RendererColorCapabilities VulkanVideoRenderer::GetColorCapabilities() const
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  auto configurationLease = AcquireConfigurationLease();
  auto* graph = configurationLease && configurationLease.Runtime()
                    ? configurationLease.Runtime()->VideoGraphForExecution()
                    : m_executionAuthority ? nullptr : m_graph;
  const auto runtimeValid = graph ? graph->RuntimeValidityToken() : m_runtimeValid;
  if (!graph || !runtimeValid || !runtimeValid->load(std::memory_order_acquire))
    return capabilities;

  capabilities.sourceImport = VulkanRuntimeVideoGraph::ResolveSourceImportCapability(
      graph->SupportsSoftwareImport(), graph->SupportsHardwareImport(),
      graph->SupportsFieldAwareExecution());
  capabilities.renderTargetMode = graph->RenderTargetMode();
  // HLG-to-PQ needs the imported linear-composition execution that PQ output
  // processing uses. HLG-to-SDR is not an operation of this executor yet.
  capabilities.hlg =
      (capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
       capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE) &&
              capabilities.renderTargetMode ==
                  KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT
          ? KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ
          : KODI::VIDEO::HlgProcessingCapability::NONE;
  capabilities.pqToneMapping =
      (capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE ||
       capabilities.sourceImport == KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE) &&
      capabilities.renderTargetMode ==
          KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  capabilities.toneMapMethods = capabilities.pqToneMapping
                                    ? KODI::VIDEO::VideoToneMapMethodCapability::REINHARD |
                                          KODI::VIDEO::VideoToneMapMethodCapability::HABLE |
                                          KODI::VIDEO::VideoToneMapMethodCapability::SPLINE |
                                          KODI::VIDEO::VideoToneMapMethodCapability::BT2390
                                    : KODI::VIDEO::VideoToneMapMethodCapability::NONE;
  capabilities.hdr10SignalContainment = graph->SupportsHdr10SignalContainment();
  // Deliberately false, whatever the GPU can do: AdmitQualifiedExecution() admits HDR10-to-PQ only
  // with HDR10 signal containment and peak detection disabled, and has no HDR10-to-SDR tone-map
  // arm. Advertising it makes policy request work this executor rejects. Enable it only together
  // with an admitting arm. graph->SupportsPeakDetection() records the GPU fact for that day.
  capabilities.peakDetection = false;
  capabilities.dolbyVision = graph->DolbyVisionCapability();
  capabilities.hdr10Plus = KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability();
  // Every Vulkan video execution goes through the libplacebo params builder,
  // which maps and qualifies the scaler presets on DIRECT and processing routes.
  capabilities.scalerPresets = true;
  // The same builder executes brightness and contrast as libplacebo's colour adjustment where
  // policy grants them.
  capabilities.pictureAdjustments = true;
  // The builder also executes the debanding presets, grain-free.
  capabilities.debanding = true;
  return capabilities;
}

bool VulkanVideoRenderer::Supports(ERENDERFEATURE feature) const
{
  // Kodi's coarse menu capability, lease-free like Supports(ESCALINGMETHOD). Whether the current
  // route executes the adjustment is published through the colour policy, which the menu's
  // applicability requires.
  return feature == RENDERFEATURE_BRIGHTNESS || feature == RENDERFEATURE_CONTRAST;
}

bool VulkanVideoRenderer::Supports(ESCALINGMETHOD method) const
{
  // A pure, lease-free query: RenderManager calls this for every method while
  // it configures the renderer, so it must not take the runtime configuration
  // lease. Whether the presets execute for the current frame is published
  // separately through GetColorCapabilities().scalerPresets, which the menu's
  // applicability also requires.
  return KODI::VIDEO::LIBPLACEBO::IsLibplaceboScalerPresetMethod(method);
}


KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
VulkanVideoRenderer::GetOutputPreparationRenderTargetSnapshot() const
{
  std::scoped_lock lock(m_outputPreparationMutex);
  return m_outputPreparationTargetProducer.GetSnapshot();
}

VulkanRuntimeVideoGraph* VulkanVideoRenderer::FrameExecutionRecord::GraphForExecution() const noexcept
{
  if (executionLease.Runtime())
    return executionLease.Runtime()->VideoGraphForExecution();
  return fallbackGraph;
}

VulkanVideoRenderer::FrameExecutionRecordPtr VulkanVideoRenderer::FindFrameRecord(
    const RenderFrameHandle& handle, uint64_t rendererExecutionGeneration) const
{
  std::scoped_lock lock(m_frameRecordsMutex);
  const auto frame = m_frameRecords.find(FrameKey(handle));
  if (frame == m_frameRecords.end() || !frame->second || frame->second->handle != handle ||
      (rendererExecutionGeneration != 0 &&
       frame->second->rendererExecutionGeneration != rendererExecutionGeneration))
  {
    return {};
  }
  return frame->second;
}

bool VulkanVideoRenderer::InsertFrameRecord(const FrameExecutionRecordPtr& record) noexcept
{
  if (!record || !record->handle.HasGeneration() || !record->source.IsValid() ||
      record->rendererExecutionGeneration == 0 || record->runtimeGeneration == 0)
    return false;

  try
  {
    std::scoped_lock lock(m_frameRecordsMutex);
    return m_frameRecords.try_emplace(FrameKey(record->handle), record).second;
  }
  catch (...)
  {
    return false;
  }
}

VulkanVideoRenderer::FrameExecutionRecordPtr VulkanVideoRenderer::RemoveFrameRecordIfCurrent(
    const RenderFrameHandle& handle, const FrameExecutionRecordPtr& expected) noexcept
{
  if (!expected)
    return {};

  FrameExecutionRecordPtr removed;
  {
    std::scoped_lock lock(m_frameRecordsMutex);
    const auto frame = m_frameRecords.find(FrameKey(handle));
    if (frame == m_frameRecords.end() || frame->second != expected)
      return {};
    removed = std::move(frame->second);
    m_frameRecords.erase(frame);
  }
  return removed;
}

VulkanVideoRenderer::FrameExecutionRecordPtr
VulkanVideoRenderer::RemoveFrameRecordAfterRelease(
    const RenderFrameHandle& handle,
    const FrameExecutionRecordPtr& expected,
    RendererReleaseStatus releaseStatus) noexcept
{
  if (releaseStatus != RendererReleaseStatus::RELEASED)
    return {};
  return RemoveFrameRecordIfCurrent(handle, expected);
}

std::vector<VulkanVideoRenderer::FrameExecutionRecordPtr>
VulkanVideoRenderer::SnapshotFrameRecords() const
{
  std::vector<FrameExecutionRecordPtr> records;
  std::scoped_lock lock(m_frameRecordsMutex);
  records.reserve(m_frameRecords.size());
  for (const auto& [key, record] : m_frameRecords)
  {
    static_cast<void>(key);
    records.emplace_back(record);
  }
  return records;
}

void VulkanVideoRenderer::RetireOutputPreparationTargetIfCurrent(
    const OutputPreparationPublicationIdentity& expected,
    uint64_t owner,
    const char* reason,
    uint8_t reasonCode,
    std::string_view frameHandle) noexcept
{
  using KODI::VIDEO::OutputPreparationProducerPublicationStatus;

  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot beforeSnapshot;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot afterSnapshot;
  std::optional<OutputPreparationPublicationIdentity> currentIdentity;
  OutputPreparationProducerPublicationStatus status{OutputPreparationProducerPublicationStatus::INVALID};
  bool retired = false;
  {
    std::scoped_lock lock(m_outputPreparationMutex);
    currentIdentity = m_outputPreparationPublicationIdentity;
    beforeSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
    afterSnapshot = beforeSnapshot;
    if (currentIdentity && *currentIdentity == expected &&
        beforeSnapshot.publicationGeneration == expected.producerPublicationGeneration)
    {
      status = m_outputPreparationTargetProducer
                   .RetirePhysicalLifetimeIfCurrent(beforeSnapshot)
                   .status;
      retired = status == OutputPreparationProducerPublicationStatus::PUBLISHED ||
                status == OutputPreparationProducerPublicationStatus::UNCHANGED;
      if (retired)
      {
        afterSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
        m_outputPreparationPublicationIdentity.reset();
      }
    }
  }

  const uint8_t outcome = retired ? 1 : !currentIdentity || *currentIdentity != expected ? 2 : 3;
  if (ShouldLogOutputPreparationDiagnostic(owner, expected.runtimeGeneration, 3,
                                           static_cast<uint8_t>(reasonCode * 4 + outcome)))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO,
        LOGDEBUG,
        "VULKAN-TARGET-FACTS-RETIRE owner={} runtime={} reason={} outcome={} handle={} "
        "expectedSource={}:{}:{} expectedRenderer={} expectedExecution={} expectedTarget={} "
        "expectedImage={} "
        "expectedPublication={} expectedProducerGeneration={} currentIdentityPresent={} "
        "currentSource={}:{}:{} currentRenderer={} currentRuntime={} currentExecution={} "
        "currentTarget={} "
        "currentImage={} currentPublication={} currentProducerGeneration={} "
        "expectedColorModel={} expectedColorPrimaries={} expectedColorTransfer={} "
        "expectedColorQualification={} expectedCompletionValue={} expectedCompletionGeneration={} "
        "expectedExecutionOwner={} expectedAuthorityGeneration={} expectedRoute={} "
        "currentColorModel={} currentColorPrimaries={} currentColorTransfer={} "
        "currentColorQualification={} currentCompletionValue={} currentCompletionGeneration={} "
        "currentExecutionOwner={} currentAuthorityGeneration={} currentRoute={} "
        "beforeAvailability={} beforeEncoding={} beforeProducerGeneration={} "
        "afterAvailability={} afterEncoding={} afterProducerGeneration={} "
        "factsExecution={} factsExtent={}x{} result={}",
        owner, expected.runtimeGeneration, reason, outcome, frameHandle,
        expected.source.epoch, expected.source.sequence, expected.source.timelineGeneration,
        expected.rendererExecutionGeneration, expected.executionContext.contextGeneration,
        expected.targetGeneration, expected.imageGeneration,
        expected.publicationIdentity, expected.producerPublicationGeneration,
        currentIdentity.has_value(), currentIdentity ? currentIdentity->source.epoch : 0,
        currentIdentity ? currentIdentity->source.sequence : 0,
        currentIdentity ? currentIdentity->source.timelineGeneration : 0,
        currentIdentity ? currentIdentity->rendererExecutionGeneration : 0,
        currentIdentity ? currentIdentity->runtimeGeneration : 0,
        currentIdentity ? currentIdentity->executionContext.contextGeneration : 0,
        currentIdentity ? currentIdentity->targetGeneration : 0,
        currentIdentity ? currentIdentity->imageGeneration : 0,
        currentIdentity ? currentIdentity->publicationIdentity : 0,
        currentIdentity ? currentIdentity->producerPublicationGeneration : 0,
        static_cast<int>(expected.targetColor.model),
        static_cast<int>(expected.targetColor.primaries),
        static_cast<int>(expected.targetColor.transfer),
        static_cast<int>(expected.targetColor.qualification), expected.producerCompletionValue,
        expected.producerCompletionGeneration, expected.executionOwner,
        expected.authorityGeneration, static_cast<int>(expected.executionRoute),
        currentIdentity ? static_cast<int>(currentIdentity->targetColor.model) : -1,
        currentIdentity ? static_cast<int>(currentIdentity->targetColor.primaries) : -1,
        currentIdentity ? static_cast<int>(currentIdentity->targetColor.transfer) : -1,
        currentIdentity ? static_cast<int>(currentIdentity->targetColor.qualification) : -1,
        currentIdentity ? currentIdentity->producerCompletionValue : 0,
        currentIdentity ? currentIdentity->producerCompletionGeneration : 0,
        currentIdentity ? currentIdentity->executionOwner : 0,
        currentIdentity ? currentIdentity->authorityGeneration : 0,
        currentIdentity ? static_cast<int>(currentIdentity->executionRoute) : -1,
        static_cast<int>(beforeSnapshot.facts.availability),
        static_cast<int>(beforeSnapshot.facts.encoding), beforeSnapshot.publicationGeneration,
        static_cast<int>(afterSnapshot.facts.availability),
        static_cast<int>(afterSnapshot.facts.encoding), afterSnapshot.publicationGeneration,
        afterSnapshot.facts.executionContextGeneration, afterSnapshot.facts.allocationWidth,
        afterSnapshot.facts.allocationHeight, static_cast<int>(status));
  }
}

void VulkanVideoRenderer::RetireOutputPreparationTargetForFrame(
    const FrameExecutionRecordPtr& record,
    const char* reason,
    uint8_t reasonCode) noexcept
{
  if (!record)
    return;
  const auto expected = record->OutputPublicationIdentity();
  if (expected)
  {
    const auto leaseIdentity = record->executionLease.Identity();
    RetireOutputPreparationTargetIfCurrent(
        *expected, leaseIdentity ? leaseIdentity->OwnerIdentity().value : 0, reason, reasonCode,
        record->handle.ToString());
  }
}

void VulkanVideoRenderer::RetireOutputPreparationTarget() noexcept
{
  using KODI::VIDEO::OutputPreparationProducerPublicationStatus;

  std::optional<OutputPreparationPublicationIdentity> identity;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot beforeSnapshot;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot afterSnapshot;
  OutputPreparationProducerPublicationStatus status{OutputPreparationProducerPublicationStatus::INVALID};
  bool retirementRejected = false;
  {
    std::scoped_lock lock(m_outputPreparationMutex);
    identity = m_outputPreparationPublicationIdentity;
    beforeSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
    afterSnapshot = beforeSnapshot;
    if (beforeSnapshot.facts.availability ==
        KODI::VIDEO::OutputPreparationAvailability::AVAILABLE)
    {
      status = m_outputPreparationTargetProducer
                   .RetirePhysicalLifetimeIfCurrent(beforeSnapshot)
                   .status;
      retirementRejected = status != OutputPreparationProducerPublicationStatus::PUBLISHED &&
                           status != OutputPreparationProducerPublicationStatus::UNCHANGED;
      afterSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
    }
    if (!retirementRejected)
      m_outputPreparationPublicationIdentity.reset();
  }

  const uint64_t owner = identity ? identity->executionOwner : 0;
  const uint64_t runtime = identity ? identity->runtimeGeneration : 0;
  if (ShouldLogOutputPreparationDiagnostic(owner, runtime, 3, 25))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO,
        retirementRejected ? LOGERROR : LOGDEBUG,
        "VULKAN-TARGET-FACTS-RETIRE owner={} runtime={} reason=RENDERER_UNINIT "
        "outcome={} identityPresent={} expectedSource={}:{}:{} expectedRenderer={} "
        "expectedExecution={} expectedTarget={} expectedImage={} expectedPublication={} "
        "expectedProducerGeneration={} targetColorModel={} targetPrimaries={} targetTransfer={} "
        "targetQualification={} completionValue={} completionGeneration={} authorityGeneration={} "
        "route={} beforeAvailability={} beforeEncoding={} beforeProducerGeneration={} "
        "afterAvailability={} afterEncoding={} afterProducerGeneration={} result={}",
        owner, runtime,
        retirementRejected ? "RETIRE_REJECTED"
                           : beforeSnapshot.facts.availability ==
                                     KODI::VIDEO::OutputPreparationAvailability::AVAILABLE
                                 ? "RETIRED"
                                 : "IDENTITY_CLEARED_NO_AVAILABLE_FACTS",
        identity.has_value(), identity ? identity->source.epoch : 0,
        identity ? identity->source.sequence : 0,
        identity ? identity->source.timelineGeneration : 0,
        identity ? identity->rendererExecutionGeneration : 0,
        identity ? identity->executionContext.contextGeneration : 0,
        identity ? identity->targetGeneration : 0, identity ? identity->imageGeneration : 0,
        identity ? identity->publicationIdentity : 0,
        identity ? identity->producerPublicationGeneration : 0,
        identity ? static_cast<int>(identity->targetColor.model) : -1,
        identity ? static_cast<int>(identity->targetColor.primaries) : -1,
        identity ? static_cast<int>(identity->targetColor.transfer) : -1,
        identity ? static_cast<int>(identity->targetColor.qualification) : -1,
        identity ? identity->producerCompletionValue : 0,
        identity ? identity->producerCompletionGeneration : 0,
        identity ? identity->authorityGeneration : 0,
        identity ? static_cast<int>(identity->executionRoute) : -1,
        static_cast<int>(beforeSnapshot.facts.availability),
        static_cast<int>(beforeSnapshot.facts.encoding), beforeSnapshot.publicationGeneration,
        static_cast<int>(afterSnapshot.facts.availability),
        static_cast<int>(afterSnapshot.facts.encoding), afterSnapshot.publicationGeneration,
        static_cast<int>(status));
  }
}

bool VulkanVideoRenderer::ShouldLogOutputPreparationDiagnostic(uint64_t owner,
                                                               uint64_t runtimeGeneration,
                                                               uint8_t stage,
                                                               uint8_t reason) noexcept
{
  std::scoped_lock lock(m_outputPreparationDiagnosticMutex);
  for (size_t i = 0; i < m_outputPreparationDiagnosticKeyCount; ++i)
  {
    const auto& key = m_outputPreparationDiagnosticKeys[i];
    if (key.valid && key.owner == owner && key.runtimeGeneration == runtimeGeneration &&
        key.stage == stage && key.reason == reason)
      return false;
  }
  if (m_outputPreparationDiagnosticKeyCount == m_outputPreparationDiagnosticKeys.size())
    return false;
  m_outputPreparationDiagnosticKeys[m_outputPreparationDiagnosticKeyCount++] =
      {owner, runtimeGeneration, stage, reason, true};
  return true;
}

void VulkanVideoRenderer::PublishOutputPreparationTarget(
    VulkanRuntimeVideoGraph& graph,
    const FrameExecutionRecordPtr& record,
    uint32_t fieldFlags) noexcept
{
  using namespace KODI::VIDEO;
  if (!record)
    return;

  const auto handle = record->handle;
  const auto frame = record->OutputPreparation();
  const auto leaseIdentity = record->executionLease.Identity();
  const uint64_t diagnosticOwner = leaseIdentity ? leaseIdentity->OwnerIdentity().value : 0;
  const uint64_t diagnosticRuntime =
      leaseIdentity ? leaseIdentity->RuntimeGeneration() : record->runtimeGeneration;
  const auto diagnosticRoute = record->executionLease.SelectedRoute();
  const auto workTicket = record->workTicket;
  const auto recordPublicationIdentity = record->OutputPublicationIdentity();
  if (!frame || frame->graph != &graph || record->GraphForExecution() != &graph ||
      frame->source != record->source ||
      frame->rendererExecutionGeneration != record->rendererExecutionGeneration ||
      frame->runtimeGeneration != record->runtimeGeneration ||
      graph.RuntimeGeneration() != record->runtimeGeneration)
  {
    RetireOutputPreparationTargetForFrame(record, "FRAME_AUTHORITY_MISSING", 1);
    if (ShouldLogOutputPreparationDiagnostic(diagnosticOwner, diagnosticRuntime, 1, 1))
    {
      const auto producerSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-TARGET-FACTS-PREP result=WAIT reason=FRAME_AUTHORITY_MISSING "
          "owner={} runtime={} route={} authority={} source={}:{}:{} handle={} "
          "workTicketPresent={} workAuthority={} workTicket={} recordIdentityPresent={} "
          "factsAvailability={} factsEncoding={} factsPublication={}",
          diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
          leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, record->source.epoch,
          record->source.sequence, record->source.timelineGeneration, handle.ToString(),
          workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
          workTicket ? workTicket->identity.value : 0, recordPublicationIdentity.has_value(),
          static_cast<int>(producerSnapshot.facts.availability),
          static_cast<int>(producerSnapshot.facts.encoding), producerSnapshot.publicationGeneration);
    }
    return;
  }

  // The target facts qualified here are physical (execution context, encoding, range, extent,
  // format) and identical for both fields of a Bob source; the lookup below accepts either field
  // publication. The field a caller is about to present therefore does not select a different
  // target. Retiring the target for a field-qualified request instead revoked the candidate's T
  // whenever output activation sent a Bob frame through the pre-admission path.
  static_cast<void>(fieldFlags);

  // This producer qualifies the completed linear video render target for the
  // exact output route. SDR and PQ are currently qualified; HLG and other
  // routes remain fail-closed until their target contracts are implemented.
  const auto runtimeValid = graph.RuntimeValidityToken();

  if (!runtimeValid || !runtimeValid->load(std::memory_order_acquire))
  {
    RetireOutputPreparationTargetForFrame(record, "RUNTIME_INVALID", 2);
    if (ShouldLogOutputPreparationDiagnostic(diagnosticOwner, diagnosticRuntime, 1, 2))
    {
      const auto producerSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-TARGET-FACTS-PREP result=WAIT reason=RUNTIME_INVALID owner={} runtime={} "
          "route={} authority={} source={}:{}:{} handle={} workTicketPresent={} "
          "workAuthority={} workTicket={} recordIdentityPresent={} producerGeneration={} "
          "factsAvailability={} factsEncoding={}",
          diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
          leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
          frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
          workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
          workTicket ? workTicket->identity.value : 0, recordPublicationIdentity.has_value(),
          producerSnapshot.publicationGeneration,
          static_cast<int>(producerSnapshot.facts.availability),
          static_cast<int>(producerSnapshot.facts.encoding));
    }
    return;
  }

  // Use the retained exact-source publication, not merely Current(). A frame
  // can legitimately remain pinned to its predecessor runtime across an SDR
  // environment successor. A Bob source has only field-qualified publications;
  // any of them carries the same physical target facts this producer qualifies.
  const auto target = graph.ObserveForOutputPreparation(
      frame->source, frame->rendererExecutionGeneration);

  if (!target || !target->IsStructurallyValid())
  {
    RetireOutputPreparationTargetForFrame(record, "EXACT_COMPLETED_TARGET_MISSING", 3);
    if (ShouldLogOutputPreparationDiagnostic(diagnosticOwner, diagnosticRuntime, 1, 3))
    {
      const auto producerSnapshot = m_outputPreparationTargetProducer.GetSnapshot();
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
          "VULKAN-TARGET-FACTS-PREP result=WAIT reason=EXACT_COMPLETED_TARGET_MISSING "
          "owner={} runtime={} route={} authority={} frame={}:{}:{} handle={} "
          "workTicketPresent={} workAuthority={} workTicket={} requestedEncoding={} "
          "recordIdentityPresent={} recordTarget={} recordImage={} recordPublication={} "
          "recordProducerGeneration={} completedTargetPresent=false producerGeneration={} "
          "factsAvailability={} factsEncoding={} factsExecution={} factsExtent={}x{}",
          diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
          leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
          frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
          workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
          workTicket ? workTicket->identity.value : 0, static_cast<int>(frame->encoding),
          recordPublicationIdentity.has_value(),
          recordPublicationIdentity ? recordPublicationIdentity->targetGeneration : 0,
          recordPublicationIdentity ? recordPublicationIdentity->imageGeneration : 0,
          recordPublicationIdentity ? recordPublicationIdentity->publicationIdentity : 0,
          recordPublicationIdentity ? recordPublicationIdentity->producerPublicationGeneration : 0,
          producerSnapshot.publicationGeneration,
          static_cast<int>(producerSnapshot.facts.availability),
          static_cast<int>(producerSnapshot.facts.encoding),
          producerSnapshot.facts.executionContextGeneration,
          producerSnapshot.facts.allocationWidth, producerSnapshot.facts.allocationHeight);
    }
    return;
  }

  const auto facts = ResolveVulkanVideoRenderTargetPreparationFacts(
      *target, frame->source, graph.ExecutionContext(), frame->encoding, frame->outputRange);

  if (!facts)
  {
    RetireOutputPreparationTargetForFrame(record, "COMPLETED_TARGET_CONTRACT", 4);
    if (ShouldLogOutputPreparationDiagnostic(diagnosticOwner, diagnosticRuntime, 1, 4))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGERROR,
          "VULKAN-TARGET-FACTS-PREP result=REJECT reason=COMPLETED_TARGET_CONTRACT "
          "owner={} runtime={} route={} authority={} frame={}:{}:{} handle={} "
          "workTicketPresent={} workAuthority={} workTicket={} requestedEncoding={} "
          "completedSource={}:{}:{} completedPublication={} targetGeneration={} imageGeneration={} "
          "targetExecution={} graphExecution={} format={} model={} primaries={} transfer={} "
          "qualification={} referenceWhiteIsSdr={} alphaOpaque={} sourceMatch={}",
          diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
          leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
          frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
          workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
          workTicket ? workTicket->identity.value : 0, static_cast<int>(frame->encoding),
          target->key.source.epoch, target->key.source.sequence,
          target->key.source.timelineGeneration, target->key.publicationIdentity,
          target->key.targetGeneration, target->key.imageGeneration,
          target->key.executionContext.contextGeneration,
          graph.ExecutionContext().contextGeneration, static_cast<int>(target->format),
          static_cast<int>(target->color.model), static_cast<int>(target->color.primaries),
          static_cast<int>(target->color.transfer), static_cast<int>(target->color.qualification),
          target->referenceWhiteIsSdr, target->alphaOpaque, target->key.source == frame->source);
    }
    return;
  }

  const auto accepted = [](const auto& result)
  {
    return result.status ==
               OutputPreparationProducerPublicationStatus::PUBLISHED ||
           result.status ==
               OutputPreparationProducerPublicationStatus::UNCHANGED;
  };

  OutputPreparationProducerPublicationResult prepared;
  bool publicationSucceeded = false;
  OutputPreparationPublicationIdentity identity;
  {
    // Serialize only the small metadata/publication transaction. All graph and
    // completed-target observation above happens without this mutex held.
    std::scoped_lock lock(m_outputPreparationMutex);
    const OutputPreparationPublicationIdentity targetIdentity{
        &graph, target->key.executionContext, target->key.targetGeneration,
        target->key.imageGeneration, target->key.publicationIdentity, frame->source,
        frame->rendererExecutionGeneration, frame->runtimeGeneration, 0, target->color,
        target->key.producerCompletionValue, target->key.producerCompletionGeneration,
        diagnosticOwner, leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0,
        static_cast<uint8_t>(diagnosticRoute)};
    const bool samePhysicalTarget =
        m_outputPreparationPublicationIdentity &&
        m_outputPreparationPublicationIdentity->graph == targetIdentity.graph &&
        m_outputPreparationPublicationIdentity->executionContext ==
            targetIdentity.executionContext &&
        m_outputPreparationPublicationIdentity->targetGeneration ==
            targetIdentity.targetGeneration &&
        m_outputPreparationPublicationIdentity->imageGeneration ==
            targetIdentity.imageGeneration &&
        m_outputPreparationPublicationIdentity->publicationIdentity ==
            targetIdentity.publicationIdentity &&
        m_outputPreparationPublicationIdentity->runtimeGeneration == targetIdentity.runtimeGeneration;

    if (!samePhysicalTarget)
    {
      const auto begin = m_outputPreparationTargetProducer.BeginPhysicalLifetime(
          facts->executionContextGeneration, facts->encoding, facts->format,
          OutputPreparationSupport::UNSUPPORTED);

      if (!accepted(begin))
      {
        if (ShouldLogOutputPreparationDiagnostic(
                diagnosticOwner, diagnosticRuntime, 2,
                static_cast<uint8_t>(16 + static_cast<uint8_t>(begin.status))))
        {
          KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
              KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGERROR,
              "VULKAN-TARGET-FACTS-PUBLISH result=REJECT reason=BEGIN_PHYSICAL_LIFETIME "
              "owner={} runtime={} route={} authority={} frame={}:{}:{} handle={} "
              "workTicketPresent={} workAuthority={} workTicket={} targetSource={}:{}:{} "
              "targetPublication={} targetGeneration={} imageGeneration={} factsAvailability={} "
              "factsEncoding={} targetColorModel={} targetPrimaries={} targetTransfer={} "
              "targetQualification={} completionValue={} completionGeneration={} status={}",
              diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
              leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
              frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
              workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
              workTicket ? workTicket->identity.value : 0, target->key.source.epoch,
              target->key.source.sequence, target->key.source.timelineGeneration,
              target->key.publicationIdentity, target->key.targetGeneration,
              target->key.imageGeneration, static_cast<int>(facts->availability),
              static_cast<int>(facts->encoding), static_cast<int>(target->color.model),
              static_cast<int>(target->color.primaries), static_cast<int>(target->color.transfer),
              static_cast<int>(target->color.qualification),
              target->key.producerCompletionValue, target->key.producerCompletionGeneration,
              static_cast<int>(begin.status));
        }
        return;
      }
      // BeginPhysicalLifetime atomically superseded the prior producer state.
      // Do not leave the old identity paired with this new physical lifetime.
      m_outputPreparationPublicationIdentity.reset();
    }

    prepared = m_outputPreparationTargetProducer.PublishAvailable(
        facts->executionContextGeneration, facts->encoding, *facts->range,
        facts->allocationWidth, facts->allocationHeight, facts->format, facts->nativeHlg);

    if (accepted(prepared))
    {
      identity = {&graph, target->key.executionContext, target->key.targetGeneration,
                  target->key.imageGeneration, target->key.publicationIdentity, frame->source,
                  frame->rendererExecutionGeneration, frame->runtimeGeneration,
                  prepared.publicationGeneration, target->color,
                  target->key.producerCompletionValue,
                  target->key.producerCompletionGeneration, diagnosticOwner,
                  leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0,
                  static_cast<uint8_t>(diagnosticRoute)};
      m_outputPreparationPublicationIdentity = identity;
      publicationSucceeded = true;
    }
  }

  if (!publicationSucceeded)
  {
    if (ShouldLogOutputPreparationDiagnostic(
            diagnosticOwner, diagnosticRuntime, 2,
            static_cast<uint8_t>(32 + static_cast<uint8_t>(prepared.status))))
    {
      KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGERROR,
          "VULKAN-TARGET-FACTS-PUBLISH result=REJECT reason=AVAILABLE_PUBLICATION "
          "owner={} runtime={} route={} authority={} frame={}:{}:{} handle={} "
          "workTicketPresent={} workAuthority={} workTicket={} targetSource={}:{}:{} "
          "targetPublication={} targetGeneration={} imageGeneration={} factsAvailability={} "
          "factsEncoding={} factsExecution={} factsExtent={}x{} targetColorModel={} "
          "targetPrimaries={} targetTransfer={} targetQualification={} completionValue={} "
          "completionGeneration={} producerGeneration={} status={}",
          diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
          leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
          frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
          workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
          workTicket ? workTicket->identity.value : 0, target->key.source.epoch,
          target->key.source.sequence, target->key.source.timelineGeneration,
          target->key.publicationIdentity, target->key.targetGeneration,
          target->key.imageGeneration, static_cast<int>(facts->availability),
          static_cast<int>(facts->encoding), facts->executionContextGeneration,
          facts->allocationWidth, facts->allocationHeight,
          static_cast<int>(target->color.model), static_cast<int>(target->color.primaries),
          static_cast<int>(target->color.transfer),
          static_cast<int>(target->color.qualification), target->key.producerCompletionValue,
          target->key.producerCompletionGeneration, prepared.publicationGeneration,
          static_cast<int>(prepared.status));
    }
    return;
  }
  record->SetOutputPublicationIdentity(identity);

  // A semantic UNCHANGED result repeats for subsequent frames using this same
  // physical target. The PUBLISHED edge is the useful lineage event and avoids
  // taking the diagnostic deduplication lock on every normal frame.
  if (prepared.status == OutputPreparationProducerPublicationStatus::PUBLISHED &&
      ShouldLogOutputPreparationDiagnostic(
          diagnosticOwner, diagnosticRuntime, 2,
          static_cast<uint8_t>(64 + static_cast<uint8_t>(prepared.status))))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
        "VULKAN-TARGET-FACTS-PUBLISH result=ACCEPTED owner={} runtime={} route={} authority={} "
        "frame={}:{}:{} handle={} workTicketPresent={} workAuthority={} workTicket={} "
        "identitySource={}:{}:{} identityRenderer={} identityRuntime={} "
        "identityExecution={} identityTarget={} identityImage={} identityPublication={} "
        "producerGeneration={} factsAvailability={} factsEncoding={} factsRange={} "
        "factsExecution={} factsExtent={}x{} factsFormat={} targetSource={}:{}:{} "
        "targetExecution={} targetPublication={} targetGeneration={} imageGeneration={} "
        "targetColorModel={} targetPrimaries={} targetTransfer={} targetQualification={} "
        "referenceWhiteIsSdr={} alphaOpaque={} completionValue={} completionGeneration={} "
        "resultStatus={}",
        diagnosticOwner, diagnosticRuntime, static_cast<int>(diagnosticRoute),
        leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0, frame->source.epoch,
        frame->source.sequence, frame->source.timelineGeneration, handle.ToString(),
        workTicket.has_value(), workTicket ? workTicket->identity.authorityGeneration : 0,
        workTicket ? workTicket->identity.value : 0, identity.source.epoch, identity.source.sequence,
        identity.source.timelineGeneration, identity.rendererExecutionGeneration,
        identity.runtimeGeneration, identity.executionContext.contextGeneration,
        identity.targetGeneration, identity.imageGeneration, identity.publicationIdentity,
        identity.producerPublicationGeneration, static_cast<int>(facts->availability),
        static_cast<int>(facts->encoding), facts->range ? static_cast<int>(*facts->range) : -1,
        facts->executionContextGeneration, facts->allocationWidth, facts->allocationHeight,
        static_cast<int>(facts->format), target->key.source.epoch, target->key.source.sequence,
        target->key.source.timelineGeneration, target->key.executionContext.contextGeneration,
        target->key.publicationIdentity, target->key.targetGeneration, target->key.imageGeneration,
        static_cast<int>(target->color.model), static_cast<int>(target->color.primaries),
        static_cast<int>(target->color.transfer), static_cast<int>(target->color.qualification),
        target->referenceWhiteIsSdr, target->alphaOpaque,
        target->key.producerCompletionValue, target->key.producerCompletionGeneration,
        static_cast<int>(prepared.status));
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_RENDERER,
      KODI::UTILS::FlightEvent::COMPLETE, 1, 0,
      {target->key.source.epoch, target->key.source.sequence, target->key.source.timelineGeneration,
       static_cast<uint64_t>(handle.index), handle.generation, facts->executionContextGeneration,
       target->key.targetGeneration, prepared.publicationGeneration,
       target->key.workTicket ? target->key.workTicket->identity.authorityGeneration : 0,
       target->key.workTicket ? target->key.workTicket->identity.value : 0});
}

void VulkanVideoRenderer::PrepareQualifiedOutputRenderTarget(
    const RenderFrameHandle& handle,
    uint32_t fieldFlags)
{
  const auto record = FindFrameRecord(handle, GetRendererExecutionGeneration());
  auto* graph = record ? record->GraphForExecution() : nullptr;
  if (!graph)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "R1-NATIVE-T-PREP result=WAIT "
        "reason=FRAME_GRAPH_MISSING handle={}",
        handle.ToString());
    return;
  }

  // One normal completion progression only. No retry/fallback loop.
  const auto observation = graph->ObserveProducerState();
  if (observation.status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED &&
      observation.facts && observation.facts->pendingSubmission)
    static_cast<void>(graph->ReconcilePendingSubmission());

  PublishOutputPreparationTarget(*graph, record, fieldFlags);
}

bool VulkanVideoRenderer::ConfigChanged(const VideoPicture& picture)
{
  if (!m_configured || !m_configurationKey)
    return true;
  return ConfigurationKey::FromPicture(picture) != *m_configurationKey;
}

RendererSubmissionResult VulkanVideoRenderer::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::RendererQualifiedExecutionAdmission admission)
{
  using namespace KODI::VIDEO;
  const auto reject = [] {
    return RendererSubmissionResult{RendererSubmissionStatus::STALE_HANDLE,
                                    RendererSubmissionDisposition::CALLER_RETAINED};
  };
  if (!admission.IsAccepted() || admission.identity != picture.identity ||
      admission.handle != handle ||
      admission.rendererExecutionGeneration != execution.RendererExecutionGeneration())
    return reject();

  if (!m_executionAuthority)
  {
    if (admission.backendContext)
      return reject();
    return SubmitVideoPicture(picture, handle, execution);
  }

  if (!admission.backendContext ||
      admission.backendContext->BackendTypeTag() != AdmissionContext::TypeTag())
    return reject();
  auto& context = static_cast<AdmissionContext&>(*admission.backendContext);
  const auto* const identity = execution.Identity();
  const auto* const executionHandle = execution.Handle();
  const auto* const process = execution.ProcessRequest();
  const auto* const direct = execution.DirectAuthorization();
  const auto* const desiredOutput = process ? &process->desiredOutput
                                  : direct ? &direct->desiredOutput
                                           : nullptr;
  const auto& acknowledgement = m_outputSignalAcknowledgement;
  if (!identity || !executionHandle || !desiredOutput || !acknowledgement ||
      !context.executionLease || !context.graphLifetimePin ||
      context.identity != *identity || context.identity != picture.identity ||
      context.handle != *executionHandle || context.handle != handle ||
      context.rendererGeneration != admission.rendererGeneration ||
      context.rendererExecutionGeneration != admission.rendererExecutionGeneration ||
      context.rendererExecutionGeneration != GetRendererExecutionGeneration() ||
      context.outputBinding != admission.outputBinding ||
      !SameOutputState(context.output, *desiredOutput) ||
      context.executionLease.SelectedRoute() != context.route ||
      context.executionLease.RuntimeGeneration() != context.runtimeGeneration ||
      context.executionLease.AuthorityGeneration() != context.authorityGeneration ||
      !context.executionLease.Identity() ||
      context.executionLease.Identity()->OwnerIdentity() != context.owner ||
      context.executionLease.Identity()->ExecutionContext() != context.executionContext ||
      context.graphLifetimePin.Graph() != acknowledgement->Graph() ||
      context.executionLease.Identity() != acknowledgement->executionLease.Identity() ||
      !m_executionAuthority->IsCurrent(context.executionLease, context.output))
    return reject();

  if (context.outputBinding)
  {
    const auto* const ticket = execution.contributors.presentationWorkTicket
                                   ? &*execution.contributors.presentationWorkTicket
                                   : nullptr;
    const auto& binding = *context.outputBinding;
    if (!ticket || !ticket->IsValid() || ticket->source != context.identity ||
        ticket->handle != context.handle || ticket->runtimeOwnerIdentity != binding.owner.value ||
        ticket->runtimeGeneration != binding.runtimeGeneration ||
        ticket->executionContextGeneration != binding.executionContextGeneration ||
        ticket->presentationTargetGeneration != binding.presentationGeneration.value ||
        ticket->presentationTargetIdentity != binding.presentationIdentity ||
        ticket->outputPolicyAuthorityIdentity != binding.outputPolicy.authorityIdentity ||
        ticket->outputPolicyGeneration != binding.outputPolicy.generation)
      return reject();
  }
  else if (execution.contributors.presentationWorkTicket)
    return reject();

  // The moved admission context remains alive across the complete synchronous backend Submit.
  // The existing output acknowledgement lease is still transferred independently to the
  // per-source frame record by the legacy overload below; this pin does not outlive submission.
  if (!context.graphOperationClaim.IsFor(*context.graphLifetimePin.Graph()))
    return {RendererSubmissionStatus::OPERATION_BUSY,
            RendererSubmissionDisposition::CALLER_RETAINED};
  return SubmitVideoPictureWithClaim(picture, handle, execution,
                                     context.graphOperationClaim);
}

RendererSubmissionResult VulkanVideoRenderer::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  if (!m_outputSignalAcknowledgement)
    return {RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  auto* const graph = m_outputSignalAcknowledgement->Graph();
  if (!graph)
    return {RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  VulkanRuntimeVideoGraph::OperationClaim operationClaim;
  if (graph->TryAcquireOperationClaim(operationClaim) !=
      VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED)
    return {RendererSubmissionStatus::OPERATION_BUSY,
            RendererSubmissionDisposition::CALLER_RETAINED};
  return SubmitVideoPictureWithClaim(picture, handle, execution, operationClaim);
}

RendererSubmissionResult VulkanVideoRenderer::SubmitVideoPictureWithClaim(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    VulkanRuntimeVideoGraph::OperationClaim& operationClaim)
{
  auto acknowledgement = std::exchange(m_outputSignalAcknowledgement, std::nullopt);
  auto* graph = acknowledgement ? acknowledgement->Graph() : nullptr;
  const auto& sourceLayout = picture.sourceColorState.layout;
  const char* sourcePixelFormat = av_get_pix_fmt_name(sourceLayout.pixelFormat);
  const auto* const workTicket = execution.contributors.presentationWorkTicket
                                     ? &*execution.contributors.presentationWorkTicket
                                     : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity flightIdentity{
      picture.identity.epoch,
      picture.identity.sequence,
      picture.identity.timelineGeneration,
      workTicket ? workTicket->identity.authorityGeneration : 0,
      workTicket ? workTicket->identity.value : 0,
      static_cast<uint64_t>(handle.index),
      handle.generation,
      execution.RendererExecutionGeneration(),
      acknowledgement ? acknowledgement->runtimeGeneration : 0,
      graph ? graph->ExecutionContext().contextGeneration : 0,
      0,
      0};
  KODI::UTILS::FlightVideoTraceScope synchronousLogTrace{flightIdentity};
  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VD5-RENDERER-SUBMIT carrier={} layout={} pixelFormat={} executionIdentity={}:{} "
      "frame={}:{}:{} handle={}",
      picture.vulkanDecodedPicture != nullptr, Vd5LayoutName(sourceLayout.kind),
      sourcePixelFormat ? sourcePixelFormat : "unknown",
      graph ? graph->ExecutionContext().physicalDevice.value : 0,
      graph ? graph->ExecutionContext().contextGeneration : 0, picture.identity.epoch,
      picture.identity.sequence, picture.identity.timelineGeneration, handle.ToString());
  KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO SUBMIT_VIDEO_PICTURE called=true ackPresent={} identity={}:{}:{} "
      "handle={} rendererExecutionGeneration={}",
      acknowledgement.has_value(), picture.identity.epoch, picture.identity.sequence,
      picture.identity.timelineGeneration, handle.ToString(),
      execution.RendererExecutionGeneration());
  const auto* processRequest = execution.ProcessRequest();
  const auto* directAuthorization = execution.DirectAuthorization();
  const auto* desiredOutput = processRequest ? &processRequest->desiredOutput
                              : directAuthorization ? &directAuthorization->desiredOutput
                                                    : nullptr;
  if (!acknowledgement || !desiredOutput || !graph ||
      !operationClaim.IsFor(*graph) ||
      (m_executionAuthority &&
       (!acknowledgement->executionLease ||
        !m_executionAuthority->IsCurrent(acknowledgement->executionLease, *desiredOutput))) ||
      !acknowledgement->runtimeValidity ||
      !acknowledgement->runtimeValidity->load(std::memory_order_acquire) ||
      graph->RuntimeValidityToken() != acknowledgement->runtimeValidity ||
      acknowledgement->runtimeGeneration != graph->RuntimeGeneration() ||
      acknowledgement->outputPolicy != graph->OutputPolicy() ||
      acknowledgement->rendererExecutionGeneration != GetRendererExecutionGeneration() ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration() ||
      !SameOutputState(*desiredOutput, acknowledgement->output))
  {
    KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VulkanDiagnosticCategory::VIDEO, LOGWARNING,
        "VULKAN-VIDEO SUBMIT_VIDEO_PICTURE result=REJECTED "
        "reason=ACKNOWLEDGEMENT_MISMATCH");
    return {RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (!graph || !acknowledgement->runtimeValidity ||
      !acknowledgement->runtimeValidity->load(std::memory_order_acquire) ||
      !m_configured || !handle.HasGeneration() || !picture.identity.IsValid() ||
      !execution.IsGenerationQualified() || execution.Handle() == nullptr ||
      *execution.Handle() != handle || execution.Identity() == nullptr ||
      !SameIdentity(*execution.Identity(), picture.identity) ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration())
  {
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  // Publish the lifetime authority before reconciling prior work so a seek
  // invalidates it. The publication-source authority is updated only after a
  // new producer operation is accepted; that lets the runtime owner finish
  // the second exact Bob operation for the already-submitted source first.
  if (m_sourceLifetime)
    graph->SetCanonicalSourceLifetimeAuthority(*m_sourceLifetime);

  FrameExecutionRecordPtr frameRecord;
  try
  {
    frameRecord = std::make_shared<FrameExecutionRecord>(
        handle, picture.identity, execution.RendererExecutionGeneration(),
        acknowledgement->runtimeGeneration,
        execution.contributors.presentationWorkTicket,
        std::move(acknowledgement->executionLease), graph);
  }
  catch (...)
  {
    return {RendererSubmissionStatus::BACKEND_ERROR,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (!InsertFrameRecord(frameRecord))
    return {RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};

  const auto discardFrameRecord = [&]
  {
    static_cast<void>(RemoveFrameRecordIfCurrent(handle, frameRecord));
  };

  const auto stateBefore = graph->ObserveProducerStateOwned(operationClaim);
  if (stateBefore.status != VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED ||
      !stateBefore.facts)
  {
    discardFrameRecord();
    return {RendererSubmissionStatus::OPERATION_BUSY,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (stateBefore.facts->pendingSubmission || stateBefore.facts->producerTransactionActive)
  {
    const auto pendingIdentity = stateBefore.facts->flightIdentity;
    const bool pendingSubmissionBefore = stateBefore.facts->pendingSubmission;
    const bool activeProducerBefore = stateBefore.facts->producerTransactionActive;
    KODI::UTILS::FlightVideoSpan reconcileSpan{
        KODI::UTILS::FlightVideoStage::RENDERER_PENDING_RECONCILE,
        stateBefore.facts->flightIdentity};
    const auto completion = graph->ReconcilePendingSubmissionOwned(operationClaim);
    reconcileSpan.SetResult(static_cast<uint16_t>(completion.status));
    reconcileSpan.Finish();
    const bool terminal =
        completion.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
        completion.status == KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CONTAINED;
    // CPU_BUSY means the graph operation owner deliberately performed no state
    // observation. Keep the diagnostic honest and avoid peeking into producer
    // state while the competing transaction owns it.
    const bool cpuBusy = completion.status ==
                         KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::CPU_BUSY;
    const auto stateAfter = cpuBusy
                                ? VulkanRuntimeVideoGraph::ProducerStateObservation{}
                                : graph->ObserveProducerStateOwned(operationClaim);
    const bool transactionStateAfterKnown =
        stateAfter.status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED &&
        stateAfter.facts.has_value();
    const bool outstandingOwnershipKnown = transactionStateAfterKnown;
    const bool outstandingOwnershipAfter =
        transactionStateAfterKnown &&
        (stateAfter.facts->producerTransactionActive || stateAfter.facts->pendingSubmission ||
         stateAfter.facts->pendingBobOperation || stateAfter.facts->outstandingReadOwnership);
    const bool pendingSubmissionAfter =
        transactionStateAfterKnown && stateAfter.facts->pendingSubmission;
    const bool producerTransactionAfter =
        transactionStateAfterKnown && stateAfter.facts->producerTransactionActive;
    if (!terminal || outstandingOwnershipAfter)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          (completion.status ==
               KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING ||
           cpuBusy)
              ? LOGDEBUG
              : LOGERROR,
          "VULKAN-VIDEO-SUBMIT stage=PENDING_RECONCILE_BLOCK requested={}:{}:{} "
          "handle={}:{} ticket={}/{} pendingSource={}:{}:{} pendingTicket={}/{} "
          "result={} completed={} pending={} contained={} terminal={} "
          "pendingBefore={} activeBefore={} pendingAfter={} activeAfter={} "
          "transactionStateAfterKnown={} ownershipAfterKnown={} ownershipAfter={}",
          picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
          handle.index, handle.generation,
          execution.contributors.presentationWorkTicket
              ? execution.contributors.presentationWorkTicket->identity.authorityGeneration : 0,
          execution.contributors.presentationWorkTicket
              ? execution.contributors.presentationWorkTicket->identity.value : 0,
          pendingIdentity.sourceEpoch, pendingIdentity.sourceSequence,
          pendingIdentity.timelineGeneration, pendingIdentity.ticketAuthorityGeneration,
          pendingIdentity.ticketValue,
          KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatusName(completion.status),
          completion.completed, completion.pending, completion.contained, terminal,
          pendingSubmissionBefore, activeProducerBefore, pendingSubmissionAfter,
          producerTransactionAfter, transactionStateAfterKnown, outstandingOwnershipKnown,
          outstandingOwnershipAfter);
      discardFrameRecord();
      return {cpuBusy
                  ? RendererSubmissionStatus::OPERATION_BUSY
              : completion.status ==
                      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING
                  ? RendererSubmissionStatus::RETRY_LATER
                  : RendererSubmissionStatus::BACKEND_ERROR,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }
  }

  KODI::VIDEO::VideoColorRenderRequest color;
  if (const auto* request = execution.ProcessRequest())
  {
    color = *request;
  }
  else if (const auto* direct = execution.DirectAuthorization())
  {
    color = direct->ToRenderRequest();
  }
  else
  {
    discardFrameRecord();
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const auto& layout = picture.sourceColorState.layout;
  const uint32_t width = layout.visibleWidth != 0 ? layout.visibleWidth : layout.decodedWidth;
  const uint32_t height = layout.visibleHeight != 0 ? layout.visibleHeight : layout.decodedHeight;
  const auto fieldSequence = KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationSequence(
      color.fieldRequirement, picture.identity, execution.RendererExecutionGeneration(),
      acknowledgement->runtimeGeneration);
  if (!fieldSequence)
  {
    discardFrameRecord();
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto* const ticket = execution.contributors.presentationWorkTicket
                                   ? &*execution.contributors.presentationWorkTicket
                                   : nullptr;
    const uint64_t processing = static_cast<uint64_t>(color.processing.path) |
                                (static_cast<uint64_t>(color.processing.dolbyVisionReshape) << 8) |
                                (static_cast<uint64_t>(color.processing.toneMap) << 16) |
                                (static_cast<uint64_t>(color.processing.dynamicMetadata) << 24);
    const uint64_t authorization = static_cast<uint64_t>(color.disposition) |
                                   (static_cast<uint64_t>(color.execution) << 8) |
                                   (static_cast<uint64_t>(color.safeFallbackExecution) << 16);
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(color.reason),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::AUTHORIZED_OPERATION),
        {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0, execution.RendererExecutionGeneration(),
         ticket ? ticket->runtimeGeneration : acknowledgement->runtimeGeneration, 0, processing,
         authorization, static_cast<uint64_t>(color.source.classification),
         static_cast<uint64_t>(color.desiredOutput.encoding)});
    const auto recordContributor = [&](const SourceContributorIdentity& identity,
                                       uint64_t kind, uint64_t decoderEpoch)
    {
      if (!identity.IsValid())
        return;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(kind),
          static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::CONTRIBUTOR),
          {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
           kind, identity.packetSequence, identity.timelineGeneration, decoderEpoch,
           ticket ? ticket->identity.value : 0,
           ticket ? ticket->identity.authorityGeneration : 0,
           execution.RendererExecutionGeneration(),
           ticket ? ticket->runtimeGeneration : acknowledgement->runtimeGeneration, 0});
    };
    recordContributor(execution.contributors.primary, 1, 0);
    if (execution.contributors.enhancement)
      recordContributor(execution.contributors.enhancement->identity, 2,
                        execution.contributors.enhancement->decoderEpoch);
    if (picture.sourceColorState.dolbyVision)
    {
      const auto& rpu = picture.sourceColorState.dynamicMetadata.dolbyVisionRpu;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(rpu.status),
          static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::CONTRIBUTOR),
          {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
           3, static_cast<uint64_t>(rpu.role), rpu.sideDataPresent, rpu.payload.size(),
           ticket ? ticket->identity.value : 0,
           ticket ? ticket->identity.authorityGeneration : 0,
           execution.RendererExecutionGeneration(),
           ticket ? ticket->runtimeGeneration : acknowledgement->runtimeGeneration, 0});
    }
  }
  KODI::UTILS::FlightVideoSpan graphSubmitSpan{
      KODI::UTILS::FlightVideoStage::RENDERER_GRAPH_SUBMIT, flightIdentity};
  const auto render = graph->SubmitOwned(operationClaim, picture, execution,
                                         std::move(fieldSequence->first), color, width, height,
                                         std::move(fieldSequence->successor));
  graphSubmitSpan.SetResult(static_cast<uint16_t>(render.status));
  graphSubmitSpan.Finish();
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_RENDERER,
      render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
          ? KODI::UTILS::FlightEvent::SUBMIT
          : (render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER ||
             render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY)
                ? KODI::UTILS::FlightEvent::DEFER
                : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(render.status), 0,
      {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
       static_cast<uint64_t>(handle.index), handle.generation,
       execution.RendererExecutionGeneration(),
       acknowledgement->runtimeGeneration, graph->ExecutionContext().contextGeneration,
       execution.contributors.presentationWorkTicket
           ? execution.contributors.presentationWorkTicket->identity.authorityGeneration : 0,
       execution.contributors.presentationWorkTicket
           ? execution.contributors.presentationWorkTicket->identity.value : 0});
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-VIDEO-SUBMIT stage=GRAPH_RESULT status={}({}) sourceLayout={} "
             "pixelFormat={} width={} height={} rendererExecutionGeneration={} "
             "graphExecutionContextGeneration={}",
             OperationStatusName(render.status), static_cast<int>(render.status),
             static_cast<int>(layout.kind), static_cast<int>(layout.pixelFormat), width, height,
             execution.RendererExecutionGeneration(), graph->ExecutionContext().contextGeneration);
  if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    discardFrameRecord();
    return {render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::CPU_BUSY
                ? RendererSubmissionStatus::OPERATION_BUSY
            : render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER
                ? RendererSubmissionStatus::RETRY_LATER
                : RendererSubmissionStatus::BACKEND_ERROR,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const bool preparationRecorded = frameRecord->SetOutputPreparation(
      FrameOutputPreparationRecord{
          picture.identity,
          desiredOutput->encoding,
          acknowledgement->imageDescription
              ? std::optional{acknowledgement->imageDescription->range}
              : (desiredOutput->encoding == KODI::VIDEO::OutputEncoding::SDR_BT709
                     ? std::optional{KODI::VIDEO::OutputColorRange::FULL}
                     : std::nullopt),
          graph,
          execution.RendererExecutionGeneration(),
          acknowledgement->runtimeGeneration});
  if (!preparationRecorded)
  {
    // Submission is already backend-retained. Keep its source/runtime lease
    // until the normal release boundary; this impossible mismatch is observable.
    CLog::Log(LOGERROR,
              "R1-NATIVE-T-PREP result=REJECT "
              "reason=FRAME_PREPARATION_RECORD_IDENTITY_MISMATCH handle={}",
              handle.ToString());
  }

  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-COMPLETION SUBMISSION_ACCEPTED source={}:{}:{} handle={} "
                     "owner=runtime_graph",
             picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
             handle.ToString());
  if (!fieldSequence->successor)
    frameRecord->SetReexecutionInputs(VulkanRuntimeVideoGraph::MakeProcessingReexecutionInputs(
        picture, execution, color, width, height));
  RendererSubmissionResult accepted{RendererSubmissionStatus::ACCEPTED,
                                    RendererSubmissionDisposition::BACKEND_RETAINED};
  const auto& executionContext = graph->ExecutionContext();
  accepted.graphExecution = RendererGraphExecutionObservation{
      picture.identity,
      handle,
      execution.RendererExecutionGeneration(),
      graph->RuntimeGeneration(),
      executionContext.contextGeneration,
      executionContext.physicalDevice.value};
  return accepted;
}

bool VulkanVideoRenderer::RequestProcessingReexecution(
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoPresentationWorkTicket& predecessor,
    const KODI::VIDEO::VideoPresentationWorkTicket& successor,
    const KODI::VIDEO::VideoProcessingColorState& processing)
{
  const auto record = FindFrameRecord(handle);
  auto* const graph = record ? record->GraphForExecution() : nullptr;
  const auto inputs = record ? record->ReexecutionInputs() : nullptr;
  if (!record || !graph || !inputs || record->PresentedWorkTicket() != std::optional{predecessor} ||
      record->runtimeGeneration != graph->RuntimeGeneration())
    return false;
  return graph->RequestProcessingReexecution(inputs, predecessor, successor, processing);
}

RendererProcessingReexecutionStatus VulkanVideoRenderer::ObserveProcessingReexecution(
    const RenderFrameHandle& handle, const KODI::VIDEO::VideoPresentationWorkTicket& successor)
{
  const auto record = FindFrameRecord(handle);
  auto* const graph = record ? record->GraphForExecution() : nullptr;
  if (!record || !graph || successor.source != record->source)
    return RendererProcessingReexecutionStatus::NOT_PENDING;
  return graph->ObserveProcessingReexecution(record->source, successor);
}

void VulkanVideoRenderer::RetireSupersededProcessingOutputs(
    const RenderFrameHandle& handle, const KODI::VIDEO::VideoPresentationWorkTicket& successor)
{
  const auto record = FindFrameRecord(handle);
  auto* const graph = record ? record->GraphForExecution() : nullptr;
  if (!record || successor.source != record->source)
    return;
  record->SetPromotedWorkTicket(successor);
  if (graph)
    graph->RequestSupersededProcessingRetirement(record->source, successor);
}

void VulkanVideoRenderer::RenderUpdate(const RenderFrameHandle& handle,
                                       const RenderFrameHandle&, bool, unsigned int, unsigned int)
{
  VulkanRuntimeExecutionAuthority::Lease configurationLease;
  VulkanRuntimeVideoGraph* graph = nullptr;
  const auto frameRecord = FindFrameRecord(handle);
  if (frameRecord && frameRecord->GraphForExecution())
  {
    graph = frameRecord->GraphForExecution();
    auto* const gui = CServiceBroker::GetGUI();
    auto* const winSystem = CServiceBroker::GetWinSystem();
    if (gui && winSystem)
    {
      const int activeWindow = gui->GetWindowManager().GetActiveWindow();
      const bool fullscreenVideo = winSystem->GetGfxContext().IsFullScreenVideo();
      if (KODI::UTILS::ShouldTraceVulkanBackgroundVideo(
              KODI::UTILS::VulkanBackgroundVideoTraceSite::VULKAN_RENDERER, activeWindow,
              fullscreenVideo))
      {
        const auto observations = m_executionAuthority
                                     ? m_executionAuthority->ObserveExecution()
                                     : VulkanRuntimeExecutionAuthority::ExecutionObservation{};
        const auto& route = frameRecord->executionLease.SelectedRoute() ==
                                    VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE
                                ? observations.candidate
                                : observations.active;
        const auto leaseIdentity = frameRecord->executionLease.Identity();
        const bool executionCurrent =
            leaseIdentity && route.published && route.executable &&
            route.owner == leaseIdentity->OwnerIdentity() &&
            route.runtimeGeneration == leaseIdentity->RuntimeGeneration() &&
            route.authorityGeneration == leaseIdentity->AuthorityGeneration();
        CLog::Log(LOGDEBUG,
                  "VULKAN-BACKGROUND-VIDEO stage=RENDERER_EXECUTION handle={} owner={} "
                  "runtimeGeneration={} authorityGeneration={} routePublished={} routeExecutable={} "
                  "executionCurrent={} videoGraphAvailable={} window={} fullscreenVideo={}",
                  handle.ToString(), leaseIdentity ? leaseIdentity->OwnerIdentity().value : 0,
                  leaseIdentity ? leaseIdentity->RuntimeGeneration() : 0,
                  leaseIdentity ? leaseIdentity->AuthorityGeneration() : 0,
                  route.published, route.executable,
                  executionCurrent, graph != nullptr, activeWindow, fullscreenVideo);
      }
    }
  }
  else
  {
    configurationLease = AcquireConfigurationLease();
    graph = configurationLease && configurationLease.Runtime()
                ? configurationLease.Runtime()->VideoGraphForExecution()
                : m_executionAuthority ? nullptr : m_graph;
  }
  const auto runtimeValid = graph ? graph->RuntimeValidityToken() : m_runtimeValid;
  if (!graph || !runtimeValid || !runtimeValid->load(std::memory_order_acquire))
    return;
  // Refresh the shared presentation geometry authority for resize, view-mode,
  // calibration, and fractional-scale changes before the bridge samples it.
  if (CServiceBroker::GetWinSystem())
    ManageRenderArea();
  static_cast<void>(graph->ReconcilePendingSubmission());
  PublishOutputPreparationTarget(*graph, frameRecord, 0);
}

RendererRetirementNotificationStatus VulkanVideoRenderer::RetireFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  const auto frameRecord = FindFrameRecord(handle);
  VulkanRuntimeVideoGraph* graph = frameRecord ? frameRecord->GraphForExecution() : nullptr;
  VulkanRuntimeExecutionAuthority::Lease configurationLease;
  if (!graph)
  {
    configurationLease = AcquireConfigurationLease();
    graph = configurationLease && configurationLease.Runtime()
                ? configurationLease.Runtime()->VideoGraphForExecution()
                : m_executionAuthority ? nullptr : m_graph;
  }
  if (!graph)
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;
  return graph->RetireFrame(handle, reason);
}

RendererReleaseStatus VulkanVideoRenderer::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  const auto frameRecord = FindFrameRecord(handle);
  VulkanRuntimeVideoGraph* graph = frameRecord ? frameRecord->GraphForExecution() : nullptr;
  VulkanRuntimeExecutionAuthority::Lease configurationLease;
  if (!graph)
  {
    configurationLease = AcquireConfigurationLease();
    graph = configurationLease && configurationLease.Runtime()
                ? configurationLease.Runtime()->VideoGraphForExecution()
                : m_executionAuthority ? nullptr : m_graph;
  }
  if (!graph)
    return RendererReleaseStatus::BACKEND_ERROR;
  const auto status = graph->TryReleaseBuffer(handle);
  if (status == RendererReleaseStatus::RELEASED)
  {
    if (frameRecord)
      RetireOutputPreparationTargetForFrame(frameRecord, "FRAME_RELEASE", 5);
    // The local snapshot and the removed registry entry are released after the
    // map lock is gone. Other readers may still retain frameRecord until their
    // graph operation completes.
    static_cast<void>(
        RemoveFrameRecordAfterRelease(handle, frameRecord, status));
  }
  return status;
}

void VulkanVideoRenderer::UnInit()
{
  RetireOutputPreparationTarget();
  for (const auto& record : SnapshotFrameRecords())
    record->ClearOutputPreparation();
  m_outputSignalAcknowledgement.reset();
  m_configured = false;
  m_configurationKey.reset();
  m_graph = nullptr;
  m_runtimeValid.reset();
}

bool VulkanVideoRenderer::Flush(bool)
{
  std::vector<FrameExecutionRecordPtr> frameRecords;
  try
  {
    frameRecords = SnapshotFrameRecords();
  }
  catch (...)
  {
    return false;
  }

  std::vector<VulkanRuntimeVideoGraph*> graphs;
  graphs.reserve(frameRecords.size() + 1);
  for (const auto& record : frameRecords)
  {
    if (record && record->GraphForExecution())
      graphs.emplace_back(record->GraphForExecution());
  }
  VulkanRuntimeExecutionAuthority::Lease configurationLease = AcquireConfigurationLease();
  auto* current = configurationLease && configurationLease.Runtime()
                      ? configurationLease.Runtime()->VideoGraphForExecution()
                      : m_executionAuthority ? nullptr : m_graph;
  if (current)
    graphs.emplace_back(current);
  if (graphs.empty())
    return false;

  std::sort(graphs.begin(), graphs.end(), std::less<VulkanRuntimeVideoGraph*>{});
  graphs.erase(std::unique(graphs.begin(), graphs.end()), graphs.end());
  bool complete = true;
  for (auto* graph : graphs)
  {
    const auto runtimeValid = graph->RuntimeValidityToken();
    if (!runtimeValid || !runtimeValid->load(std::memory_order_acquire))
    {
      complete = false;
      continue;
    }
    graph->SetPublicationSourceAuthority(std::nullopt);
    static_cast<void>(graph->ReconcilePendingSubmission());
    const auto observation = graph->ObserveProducerState();
    complete = complete &&
               observation.status == VulkanRuntimeVideoGraph::OperationClaimStatus::ACQUIRED &&
               observation.facts && !observation.facts->producerTransactionActive &&
               !observation.facts->pendingSubmission && !observation.facts->pendingBobOperation;
  }
  return complete;
}
} // namespace KODI::RENDERING::VULKAN
