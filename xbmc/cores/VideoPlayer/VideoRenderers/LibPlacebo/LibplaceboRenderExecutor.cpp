/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboRenderExecutor.h"

#include "LibplaceboGpuStageFences.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/VideoDiagnosticKeys.h"
#include "utils/log.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>

#include <libavutil/pixdesc.h>
#include <libplacebo/opengl.h>
#include <libplacebo/vulkan.h>

#include "system_gl.h"

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
std::atomic_flag g_renderedEnvelopeDiagnosticEmitted = ATOMIC_FLAG_INIT;
std::mutex g_imageQualityDiagnosticMutex;
std::string g_lastSourceDiagnosticKey;
std::string g_lastParamsDiagnosticKey;
std::string g_lastTargetDiagnosticKey;
std::optional<KODI::UTILS::Hdr10ContainmentConfigurationKey>
    g_lastHdr10ContainmentConfigDiagnosticKey;
std::atomic_flag g_felQ1DiagnosticConsumed = ATOMIC_FLAG_INIT;

const LibplaceboFelQ1Selection& FelQ1Selection()
{
  static const LibplaceboFelQ1Selection selection = []
  {
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
    const char* source = std::getenv("KODI_FEL_Q1_SOURCE");
    const char* path = std::getenv("KODI_FEL_Q1_RESULT");
    return MakeLibplaceboFelQ1Selection(source, path);
#else
    return MakeLibplaceboFelQ1Selection(nullptr, nullptr);
#endif
  }();
  return selection;
}

bool ShouldEmitImageQualityDiagnostic(std::string& lastKey, const std::string& key)
{
  std::lock_guard lock(g_imageQualityDiagnosticMutex);
  if (key == lastKey)
    return false;
  lastKey = key;
  return true;
}

const char* PlChannelName(int channel)
{
  switch (channel)
  {
    case PL_CHANNEL_NONE: return "NONE";
    case PL_CHANNEL_R: return "R/Y";
    case PL_CHANNEL_G: return "G/Cb";
    case PL_CHANNEL_B: return "B/Cr";
    case PL_CHANNEL_A: return "A";
    default: return "UNKNOWN";
  }
}

const char* PlLevelsName(pl_color_levels levels)
{
  switch (levels)
  {
    case PL_COLOR_LEVELS_UNKNOWN: return "UNKNOWN";
    case PL_COLOR_LEVELS_LIMITED: return "LIMITED";
    case PL_COLOR_LEVELS_FULL: return "FULL";
    default: return "INVALID";
  }
}

const char* PlAlphaName(pl_alpha_mode alpha)
{
  switch (alpha)
  {
    case PL_ALPHA_UNKNOWN: return "UNKNOWN";
    case PL_ALPHA_INDEPENDENT: return "INDEPENDENT";
    case PL_ALPHA_PREMULTIPLIED: return "PREMULTIPLIED";
    case PL_ALPHA_NONE: return "NONE";
    default: return "INVALID";
  }
}

const char* ChromaLocationOrigin(AVChromaLocation location, bool yuv)
{
  if (!yuv)
    return "NOT_APPLICABLE";
  return location == AVCHROMA_LOC_UNSPECIFIED ? "IMPORTER_NEUTRAL_FALLBACK"
                                               : "SOURCE_METADATA";
}

const char* FilterName(const pl_filter_config* config)
{
  return config && config->name ? config->name : "<null>";
}

LibplaceboOperationStatus ToStatus(RendererSlotBorrowStatus status)
{
  switch (status)
  {
    case RendererSlotBorrowStatus::STALE_CONTEXT:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case RendererSlotBorrowStatus::STALE_SLOT:
    case RendererSlotBorrowStatus::STALE_PRESENTATION:
    case RendererSlotBorrowStatus::STALE_RESOURCE:
      return LibplaceboOperationStatus::STALE_RESOURCE;
    default:
      return LibplaceboOperationStatus::INVALID_REQUEST;
  }
}
LibplaceboOperationStatus ToStatus(LibplaceboRenderWorkReservationStatus status)
{
  switch (status)
  {
    case LibplaceboRenderWorkReservationStatus::STALE_CONTEXT:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case LibplaceboRenderWorkReservationStatus::STALE_TARGET:
      return LibplaceboOperationStatus::STALE_TARGET;
    case LibplaceboRenderWorkReservationStatus::STALE_SOURCE:
      return LibplaceboOperationStatus::STALE_RESOURCE;
    case LibplaceboRenderWorkReservationStatus::ADMISSION_CLOSED:
      return LibplaceboOperationStatus::RETRY_LATER;
    default:
      return LibplaceboOperationStatus::INVALID_REQUEST;
  }
}
LibplaceboOperationStatus ToStatus(RendererCompletionProviderStatus status)
{
  switch (status)
  {
    case RendererCompletionProviderStatus::RETRY_LATER:
      return LibplaceboOperationStatus::RETRY_LATER;
    case RendererCompletionProviderStatus::STALE_CONTEXT:
    case RendererCompletionProviderStatus::STALE_DOMAIN:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case RendererCompletionProviderStatus::BACKEND_LOST:
      return LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST;
    default:
      return LibplaceboOperationStatus::BACKEND_ERROR;
  }
}

enum class ImportedTextureApi
{
  NONE,
  OPENGL,
  VULKAN,
};

// Resource-identity diagnostics only. Each backend's unwrap entry point accepts only its own
// textures: libplacebo reports a Vulkan texture handed to pl_opengl_unwrap as an invalid
// pseudo-texture. Inspect with the executing backend's API, never across backends.
std::string ImportedTextureIds(pl_gpu gpu,
                               const LibplaceboImportedResourceBundle& bundle,
                               ImportedTextureApi api)
{
  std::ostringstream result;
  result << '[';
  for (std::size_t index = 0; index < bundle.planes.size(); ++index)
  {
    if (index != 0)
      result << ',';

    const pl_tex texture = bundle.planes[index].texture;
    if (!texture || api == ImportedTextureApi::NONE)
    {
      result << 0;
      continue;
    }
    if (api == ImportedTextureApi::VULKAN)
    {
      VkFormat format{};
      VkImageUsageFlags usage{};
      const VkImage image = pl_vulkan_unwrap(gpu, texture, &format, &usage);
      // VkImage is a pointer on 64-bit and a uint64_t handle on 32-bit targets.
      result << "0x" << std::hex << (uint64_t)(image) << std::dec;
      continue;
    }
    unsigned int target{};
    unsigned int framebuffer{};
    int internalFormat{};
    result << pl_opengl_unwrap(gpu, texture, &target, &internalFormat, &framebuffer);
  }
  result << ']';
  return result.str();
}

bool FelResourceIdentityDiagnosticsEnabled()
{
  return KODI::UTILS::VideoDiagnosticControl::IsEnabled(
      KODI::UTILS::VideoDiagnosticCategory::COLOR);
}

bool DiagnosticP7BlOnlyProbeEnabled(const KODI::VIDEO::VideoColorRenderRequest* color)
{
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
  static const bool enabled =
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_BL_ONLY") != nullptr ||
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr;
#else
  constexpr bool enabled = false;
#endif
  return enabled && color &&
         color->source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
}

bool DiagnosticP7SoftwarePrimaryProbeEnabled(const KODI::VIDEO::VideoColorRenderRequest* color)
{
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
  static const bool enabled =
      std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr;
#else
  constexpr bool enabled = false;
#endif
  return enabled && color &&
         color->source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
}
} // namespace

LibplaceboRenderResult CLibplaceboRenderExecutor::ExecutePrimary(
    ILibplaceboBackend& backend,
    CLibplaceboRenderCore& core,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const KODI::VIDEO::VideoColorRenderRequest& color)
{
  return ExecutePrimary(backend, core, completionProvider, slots, target, slot, presentation, primary,
                        KODI::VIDEO::QualifiedVideoExecution::Process(color));
}

LibplaceboRenderResult CLibplaceboRenderExecutor::ExecutePrimary(
    ILibplaceboBackend& backend,
    CLibplaceboRenderCore& core,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& primary,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    RendererFieldRealizationIdentity fieldRealization,
    CLibplaceboGpuStageFenceTrace* gpuStageFences,
    const LibplaceboFelQ1ExecutionApi* felQ1ExecutionApi,
    const LibplaceboLinearCompositionRequest* composition)
{
  const auto* color = execution.ProcessRequest();
  const auto* direct = execution.DirectAuthorization();
  const bool policyResidualFel = color && IsS084DolbyVisionFelProcessingAdmitted(*color);
  const bool diagnosticP7BlOnly = DiagnosticP7BlOnlyProbeEnabled(color);
  const bool diagnosticP7SoftwarePrimary = DiagnosticP7SoftwarePrimaryProbeEnabled(color);
  const bool mandatoryEnhancement =
      execution.resources.auxiliary.requirement ==
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED;
  const bool residualFel =
      mandatoryEnhancement && policyResidualFel && !diagnosticP7BlOnly;
  if (!execution.IsGenerationQualified() || (color == nullptr && direct == nullptr) ||
      (color && mandatoryEnhancement != policyResidualFel) ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color) && !policyResidualFel))
  {
    LibplaceboRenderResult result{{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    result.rejectionPredicate = !execution.IsGenerationQualified()
                                    ? "EXECUTION_NOT_GENERATION_QUALIFIED"
                                : color == nullptr && direct == nullptr
                                    ? "EXECUTION_REQUEST_ABSENT"
                                : color && mandatoryEnhancement != policyResidualFel
                                    ? "MANDATORY_ENHANCEMENT_MISMATCH"
                                    : "COLOR_PROCESSING_NOT_ADMITTED";
    return result;
  }

  const auto scanMode = color ? color->scanMode : direct->scanMode;
  const auto& fieldRequirement = color ? color->fieldRequirement : direct->fieldRequirement;
  bool exactFieldExecution =
      (scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE &&
       fieldRealization.field == RendererFieldSelection::FULL &&
       fieldRealization.pass == RendererFieldPass::FRAME) ||
      (scanMode == KODI::VIDEO::SourceScanMode::INTERLACED &&
       (fieldRealization.field == RendererFieldSelection::TOP ||
        fieldRealization.field == RendererFieldSelection::BOTTOM) &&
       (fieldRealization.pass == RendererFieldPass::FIELD0 ||
        fieldRealization.pass == RendererFieldPass::FIELD1));
  const char* fieldRejection = "FIELD_REALIZATION_SCAN_MISMATCH";

  if (scanMode == KODI::VIDEO::SourceScanMode::INTERLACED &&
      fieldRequirement.deinterlace == KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB)
  {
    if (!fieldRequirement.HasCompleteRequiredFieldFacts())
    {
      exactFieldExecution = false;
      fieldRejection = "FIELD_REQUIREMENT_INCOMPLETE";
    }
    else if (fieldRealization.pass != RendererFieldPass::FIELD0 &&
             fieldRealization.pass != RendererFieldPass::FIELD1)
    {
      exactFieldExecution = false;
      fieldRejection = "BOB_PASS_IDENTITY_MISSING";
    }
    else
    {
      const uint8_t ordinal = fieldRealization.pass == RendererFieldPass::FIELD0 ? 0 : 1;
      const auto sample = KODI::VIDEO::ResolveVideoFieldExecutionSample(
          fieldRequirement, presentation, ordinal);
      if (!sample)
      {
        exactFieldExecution = false;
        fieldRejection = "FIELD_REQUIREMENT_SOURCE_MISMATCH";
      }
      else
      {
        const bool selectedTop = fieldRealization.field == RendererFieldSelection::TOP;
        exactFieldExecution = exactFieldExecution && selectedTop == sample->IsTopField();
        if (!exactFieldExecution)
          fieldRejection = "FIELD_REALIZATION_FIELD_ORDER_MISMATCH";
      }
    }
  }

  if (!exactFieldExecution)
  {
    LibplaceboRenderResult result{{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
    result.rejectionPredicate = fieldRejection;
    return result;
  }

  const auto snapshot = backend.Snapshot();


  if (!snapshot.IsReady() || !core.IsExactFor(snapshot))
    return {{}, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  const auto* identity = execution.Identity();
  const auto* handle = execution.Handle();
  const bool samePresentation = identity && identity->epoch == presentation.epoch &&
                                identity->sequence == presentation.sequence &&
                                identity->timelineGeneration == presentation.timelineGeneration;
  if (!samePresentation || !handle || !primary.primaryHandle || *handle != *primary.primaryHandle)
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_PRIMARY_EXECUTION_BINDING handle={} slot={}:{} "
          "identity={}:{}:{} executionIdentityPresent={} executionIdentity={}:{}:{} "
          "executionHandlePresent={} executionHandle={} primaryHandlePresent={} primaryHandle={} "
          "samePresentation={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, identity != nullptr, identity ? identity->epoch : 0,
          identity ? identity->sequence : 0, identity ? identity->timelineGeneration : 0,
          handle != nullptr, handle ? handle->ToString() : "<none>",
          primary.primaryHandle.has_value(),
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", samePresentation);
    }
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
  }
  if (target.Descriptor().identity.executionContext != snapshot.executionContext)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};

  const auto* const workTicket = execution.contributors.presentationWorkTicket
                                     ? &*execution.contributors.presentationWorkTicket
                                     : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity flightIdentity{
      presentation.epoch,
      presentation.sequence,
      presentation.timelineGeneration,
      workTicket ? workTicket->identity.authorityGeneration : 0,
      workTicket ? workTicket->identity.value : 0,
      static_cast<uint64_t>(slot.index),
      slot.generation,
      execution.RendererExecutionGeneration(),
      workTicket ? workTicket->runtimeGeneration : 0,
      snapshot.executionContext.contextGeneration,
      target.Descriptor().identity.targetGeneration,
      0};
  KODI::UTILS::FlightVideoSpan sourceTargetParamsSpan{
      KODI::UTILS::FlightVideoStage::EXECUTOR_SOURCE_TARGET_PARAMS, flightIdentity};
  auto sourceBorrow =
      slots.AcquireImportedResourceBorrow(slot, presentation, primary, snapshot.executionContext);
  if (!sourceBorrow.IsAccepted())
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_PRIMARY_IMPORTED_BORROW handle={} slot={}:{} identity={}:{}:{} "
          "borrowStatus={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, static_cast<int>(sourceBorrow.status));
    }
    LibplaceboRenderResult result{{}, ToStatus(sourceBorrow.status), std::nullopt};
    if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
    {
      result.rejectionPredicate = "SOURCE_RESOURCE_BORROW_REJECTED";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_RESOURCE_BORROW);
    }
    return result;
  }

  std::optional<PresentationResourceLease> enhancementLease;
  std::optional<LibplaceboImportedResourceBorrow> enhancementBorrow;
  if (residualFel)
  {
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    const auto slotSnapshot = slots.Snapshot(slot);
    const bool slotPresent = slotSnapshot.has_value();
    const bool slotContextMatches =
        slotPresent && slotSnapshot->executionContext == snapshot.executionContext;
    const bool slotPresentationMatches =
        slotPresent && slotSnapshot->presentationIdentity.epoch == presentation.epoch &&
        slotSnapshot->presentationIdentity.sequence == presentation.sequence &&
        slotSnapshot->presentationIdentity.timelineGeneration == presentation.timelineGeneration;
    const bool auxiliaryLeasePresent =
        slotPresent && slotSnapshot->resources.auxiliaryResources.size() == 1 &&
        slotSnapshot->resources.auxiliaryResources.front().role ==
            PresentationResourceRole::ENHANCEMENT_LAYER;
    const bool enhancementPresent = execution.contributors.enhancement.has_value();
    const bool exactAssociation =
        enhancementPresent && execution.contributors.primary == execution.contributors.enhancement->identity &&
        execution.contributors.primary.timelineGeneration == presentation.timelineGeneration;
    if (!slotContextMatches || !slotPresentationMatches || !auxiliaryLeasePresent ||
        !exactAssociation)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_ENHANCEMENT_RESOURCE_PRECONDITION handle={} slot={}:{} "
          "identity={}:{}:{} primarySequence={} primaryTimeline={} "
          "expectedEnhancementSequence={} enhancementPresent={} enhancementSequence={} "
          "enhancementTimeline={} decoderEpoch={} slotPresent={} slotContextMatches={} "
          "slotPresentationMatches={} auxiliaryLeasePresent={} exactAssociation={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, execution.contributors.primary.packetSequence,
          execution.contributors.primary.timelineGeneration,
          execution.contributors.primary.packetSequence, enhancementPresent,
          enhancementPresent ? execution.contributors.enhancement->identity.packetSequence : 0,
          enhancementPresent ? execution.contributors.enhancement->identity.timelineGeneration : 0,
          enhancementPresent ? execution.contributors.enhancement->decoderEpoch : 0, slotPresent,
          slotContextMatches, slotPresentationMatches, auxiliaryLeasePresent, exactAssociation);
      return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};
    }

    enhancementLease = slotSnapshot->resources.auxiliaryResources.front();
    auto borrowed = slots.AcquireImportedResourceBorrow(slot, presentation, *enhancementLease,
                                                         snapshot.executionContext);
    if (!borrowed.IsAccepted())
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL realization rejected status=STALE_RESOURCE "
          "predicate=FEL_ENHANCEMENT_IMPORTED_BORROW handle={} slot={}:{} "
          "identity={}:{}:{} leaseResource={} leaseGeneration={} borrowStatus={}",
          primary.primaryHandle ? primary.primaryHandle->ToString() : "<none>", slot.index,
          slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration,
          enhancementLease->auxiliaryIdentity ? enhancementLease->auxiliaryIdentity->resourceId : 0,
          enhancementLease->auxiliaryIdentity
              ? enhancementLease->auxiliaryIdentity->lifetimeGeneration
              : 0,
          static_cast<int>(borrowed.status));
      LibplaceboRenderResult result{{}, ToStatus(borrowed.status), std::nullopt};
      if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
      {
        result.rejectionPredicate = "ENHANCEMENT_RESOURCE_BORROW_REJECTED";
        result.rejectionBoundary = static_cast<uint16_t>(
            KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_RESOURCE_BORROW);
      }
      return result;
    }
    enhancementBorrow.emplace(std::move(*borrowed.borrow));
#else
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
#endif
  }

  const bool felPrimaryValid = sourceBorrow.borrow && sourceBorrow.borrow->IsValid();
  const auto felPrimaryPlanes = felPrimaryValid ? sourceBorrow.borrow->Bundle().planes.size() : 0;
  const bool felEnhancementValid =
      enhancementBorrow && enhancementBorrow->IsValid();
  const auto felEnhancementPlanes =
      felEnhancementValid ? enhancementBorrow->Bundle().planes.size() : 0;
  if (diagnosticP7BlOnly)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG, "PLAYBACK-P7 bl-only-probe identity={}:{}:{} enabled=true policyResidualFel={}",
        presentation.epoch, presentation.sequence, presentation.timelineGeneration,
        policyResidualFel);
  }
  auto source = m_sourceBuilder.BuildPrimary(
      {std::move(*sourceBorrow.borrow), nullptr, &execution, fieldRealization,
       std::move(enhancementBorrow), diagnosticP7BlOnly});
  if (!source.IsSuccess())
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL source-frame build rejected handle={}:{} identity={}:{}:{} status={} "
          "primaryValid={} enhancementValid={} primaryPlanes={} enhancementPlanes={}",
          slot.index, slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, static_cast<int>(source.status), felPrimaryValid,
          felEnhancementValid, felPrimaryPlanes, felEnhancementPlanes);
    }
    LibplaceboRenderResult result{{},
                                 source.status == LibplaceboFrameBuildStatus::UNSUPPORTED_FIELD_REALIZATION
                                     ? LibplaceboOperationStatus::UNSUPPORTED
                                     : LibplaceboOperationStatus::INVALID_REQUEST,
                                 std::nullopt};
    if (result.status == LibplaceboOperationStatus::UNSUPPORTED)
      result.rejectionPredicate = "SOURCE_FRAME_FIELD_REALIZATION_UNSUPPORTED";
    if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
    {
      result.rejectionPredicate = source.rejectionPredicate
                                      ? source.rejectionPredicate
                                      : "SOURCE_FRAME_BUILD_REJECTED";
      result.rejectionBoundary = static_cast<uint16_t>(
          source.rejectionPredicate
              ? KODI::UTILS::FlightVideoInvalidRequestBoundary::SOURCE_FRAME_DESCRIPTION
              : KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_SOURCE_FRAME);
    }
    return result;
  }
  if (diagnosticP7SoftwarePrimary)
  {
    const auto& sourceFrame = source.prepared->Frames().front().Frame();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-P7 software-primary-render identity={}:{}:{} dovi={} enhancement={} "
        "transfer={} primaries={}",
        presentation.epoch, presentation.sequence, presentation.timelineGeneration,
        sourceFrame.repr.dovi != nullptr, sourceFrame.enhancement_layer != nullptr,
        sourceFrame.color.transfer == PL_COLOR_TRC_PQ ? "PQ" : "OTHER",
        sourceFrame.color.primaries == PL_COLOR_PRIM_BT_2020 ? "BT2020" : "OTHER");
  }
  auto targetBorrow = target.Borrow();


  if (!targetBorrow)
    return {{}, LibplaceboOperationStatus::STALE_TARGET, std::nullopt};
  auto targetFrame = color ? m_targetBuilder.Build(std::move(*targetBorrow), *color)
                           : m_targetBuilder.BuildDirect(std::move(*targetBorrow), *direct);
  if (!targetFrame.IsSuccess())
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL target-frame build rejected handle={}:{} identity={}:{}:{} status={}",
          slot.index, slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, static_cast<int>(targetFrame.status));
    }
    LibplaceboRenderResult result{{},
                                 targetFrame.status == LibplaceboTargetFrameBuildStatus::UNSUPPORTED_PROCESSING
                                     ? LibplaceboOperationStatus::UNSUPPORTED
                                     : targetFrame.status == LibplaceboTargetFrameBuildStatus::INVALID_TARGET
                                           ? LibplaceboOperationStatus::STALE_TARGET
                                           : LibplaceboOperationStatus::INVALID_REQUEST,
                                 std::nullopt};
    if (result.status == LibplaceboOperationStatus::UNSUPPORTED)
      result.rejectionPredicate = "TARGET_PROCESSING_UNSUPPORTED";
    if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
    {
      result.rejectionPredicate = "TARGET_FRAME_BUILD_REJECTED";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_TARGET_FRAME);
    }
    return result;
  }
  const auto* envelopeSource = color ? &color->source : direct ? &direct->source : nullptr;
  const bool oneToOneFullFrame =
      envelopeSource != nullptr && fieldRealization.field == RendererFieldSelection::FULL &&
      fieldRealization.pass == RendererFieldPass::FRAME &&
      envelopeSource->layout.cropLeft == 0 && envelopeSource->layout.cropTop == 0 &&
      envelopeSource->layout.cropRight == 0 && envelopeSource->layout.cropBottom == 0 &&
      envelopeSource->layout.visibleWidth == target.Descriptor().width &&
      envelopeSource->layout.visibleHeight == target.Descriptor().height;
  const bool requestHdr10Containment =
      color && oneToOneFullFrame &&
      m_paramsBuilder.CanUseHdr10Containment(*color, fieldRealization);
  if (composition &&
      (composition->gpu != snapshot.gpu ||
       composition->targetTexture != targetFrame.prepared->Frame().planes[0].texture ||
       composition->targetFormat != target.Descriptor().format ||
       targetFrame.prepared->Frame().color.transfer != PL_COLOR_TRC_LINEAR))
  {
    LibplaceboRenderResult result{{}, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    result.rejectionPredicate = "COMPOSITION_DESTINATION_MISMATCH";
    return result;
  }
  auto params = composition
                    ? (color ? m_paramsBuilder.BuildWithLinearComposition(
                                   *color, fieldRealization, requestHdr10Containment, *composition)
                             : m_paramsBuilder.BuildWithLinearComposition(
                                   *direct, fieldRealization, *composition))
                    : (color ? m_paramsBuilder.Build(*color, fieldRealization, requestHdr10Containment)
                             : m_paramsBuilder.BuildDirect(*direct, fieldRealization));
  if (!params.IsSuccess())
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL render-params build rejected handle={}:{} identity={}:{}:{} status={}",
          slot.index, slot.generation, presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, static_cast<int>(params.status));
    }
    LibplaceboRenderResult result{{},
                                 params.status == LibplaceboRenderParamsBuildStatus::UNSUPPORTED_PROCESSING
                                     ? LibplaceboOperationStatus::UNSUPPORTED
                                     : LibplaceboOperationStatus::INVALID_REQUEST,
                                 std::nullopt};
    if (result.status == LibplaceboOperationStatus::UNSUPPORTED)
      result.rejectionPredicate = "RENDER_PARAMS_PROCESSING_UNSUPPORTED";
    if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
    {
      result.rejectionPredicate = "RENDER_PARAMS_BUILD_REJECTED";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_RENDER_PARAMS);
    }
    return result;
  }
  sourceTargetParamsSpan.SetResult(1);
  sourceTargetParamsSpan.Finish();

  if (color && color->source.classification == KODI::VIDEO::VideoSourceClassification::HDR10)
  {
    if (KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
            KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG))
    {
      const auto& effectiveParams = params.prepared->Params();
      const auto* const containmentHook =
          m_paramsBuilder.FindHdr10ContainmentHook(effectiveParams);
      // Preserve the existing single-hook diagnostic for other operations.
      const auto* const hook = containmentHook ? containmentHook
                              : effectiveParams.num_hooks == 1 && effectiveParams.hooks
                                  ? effectiveParams.hooks[0]
                                  : nullptr;
      const bool containmentConfigured = requestHdr10Containment &&
                                         params.prepared->Hdr10ContainmentEnabled() &&
                                         containmentHook != nullptr;
      const KODI::UTILS::Hdr10ContainmentConfigurationValues configuration{
          color->rendererGeneration,
          color->rendererExecutionGeneration,
          color->displayGeneration,
          color->settingsGeneration,
          target.Descriptor().identity.targetGeneration,
          PL_API_VER,
          oneToOneFullFrame,
          requestHdr10Containment,
          containmentConfigured,
          static_cast<uint32_t>(effectiveParams.num_hooks),
          hook ? static_cast<uint32_t>(hook->stages) : 0U,
          hook ? hook->signature : uint64_t{0},
          static_cast<int32_t>(color->execution),
          static_cast<int32_t>(color->disposition),
          static_cast<int32_t>(color->safeFallbackExecution),
          static_cast<int32_t>(color->processing.path),
          static_cast<int32_t>(color->processing.dolbyVisionReshape),
          static_cast<int32_t>(color->processing.toneMap),
          static_cast<int32_t>(color->processing.dynamicMetadata),
          static_cast<int32_t>(color->processing.colorMap.mode),
          static_cast<int32_t>(color->desiredOutput.encoding),
          static_cast<int32_t>(color->desiredOutput.mode)};
      const auto configKey = KODI::UTILS::MakeHdr10ContainmentConfigurationKey(configuration);
      bool emitConfiguration{};
      {
        std::lock_guard lock(g_imageQualityDiagnosticMutex);
        emitConfiguration = KODI::UTILS::ShouldEmitImageQualityDiagnostic(
            g_lastHdr10ContainmentConfigDiagnosticKey, configKey);
      }
      if (emitConfiguration)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
            KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
            "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION source={}:{}:{} "
            "rendererGeneration={} executionGeneration={} displayGeneration={} "
            "settingsGeneration={} targetGeneration={} libplaceboApiVersion={} "
            "oneToOneFullFrame={} containmentCandidate={} containmentConfigured={} "
            "hookCount={} hookStages={} hookSignature={} execution={} disposition={} "
            "safeFallbackExecution={} processingPath={} reshape={} toneMap={} "
            "dynamicMetadata={} colorMapMode={} outputEncoding={} outputMode={}",
            presentation.epoch, presentation.sequence, presentation.timelineGeneration,
            color->rendererGeneration, color->rendererExecutionGeneration, color->displayGeneration,
            color->settingsGeneration, target.Descriptor().identity.targetGeneration, PL_API_VER,
            oneToOneFullFrame, requestHdr10Containment, containmentConfigured,
            effectiveParams.num_hooks, hook ? static_cast<uint32_t>(hook->stages) : 0U,
            hook ? hook->signature : uint64_t{0}, static_cast<int>(color->execution),
            static_cast<int>(color->disposition), static_cast<int>(color->safeFallbackExecution),
            static_cast<int>(color->processing.path),
            static_cast<int>(color->processing.dolbyVisionReshape),
            static_cast<int>(color->processing.toneMap),
            static_cast<int>(color->processing.dynamicMetadata),
            static_cast<int>(color->processing.colorMap.mode),
            static_cast<int>(color->desiredOutput.encoding),
            static_cast<int>(color->desiredOutput.mode));
      }
    }
  }

  // All transient descriptions were built from this one immutable S08
  // transport. DIRECT stays separate from PROCESS while sharing exact work
  // reservation and completion ownership.
  if (!execution.IsGenerationQualified() ||
      (color && !IsS083DolbyVisionProcessingAdmitted(*color) && !residualFel) ||
      (direct && !direct->IsGenerationQualified()))
    return {{}, LibplaceboOperationStatus::STALE_RESOURCE, std::nullopt};

  KODI::UTILS::FlightVideoSpan backendLeaseSpan{
      KODI::UTILS::FlightVideoStage::EXECUTOR_BACKEND_LEASE, flightIdentity};
  const auto lease =
      backend.AcquireExecutionLease(snapshot.executionContext, snapshot.executionDomain);
  backendLeaseSpan.SetResult(static_cast<uint16_t>(lease.status));
  backendLeaseSpan.Finish();


  if (!lease.IsAccepted())
    return {{},
            lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
                ? LibplaceboOperationStatus::RETRY_LATER
            : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
                ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                : LibplaceboOperationStatus::STALE_CONTEXT,
            std::nullopt};

  RendererWorkContributors contributors = RendererWorkContributors::SinglePrimary(primary);
  if (enhancementLease)
    contributors.auxiliary.emplace_back(*enhancementLease);
  KODI::UTILS::FlightVideoSpan workReservationSpan{
      KODI::UTILS::FlightVideoStage::EXECUTOR_WORK_COMPLETION_RESERVATION, flightIdentity};
  const auto reservation = m_workCoordinator.Reserve(slots, target, slot, presentation, contributors,
                                                      snapshot.executionContext, fieldRealization);
  if (!reservation.IsAccepted())
  {
    LibplaceboRenderResult result{{}, ToStatus(reservation.status), std::nullopt};
    if (result.status == LibplaceboOperationStatus::INVALID_REQUEST)
    {
      result.rejectionPredicate = "WORK_RESERVATION_REJECTED";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_WORK_RESERVATION);
    }
    return result;
  }
  flightIdentity.workGeneration = reservation.work.workGeneration;
  core.SetFlightVideoIdentity(flightIdentity);
  if (requestHdr10Containment && !params.prepared->BindHdr10ContainmentExecution(
                                     {presentation, target.Descriptor().identity.targetGeneration,
                                      reservation.work.workGeneration}))
  {
    if (!m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  }
  const bool requestOutputDomainContainment =
      params.prepared->OutputDomainContainmentEnabled();
  if (requestOutputDomainContainment &&
      !params.prepared->BindOutputDomainContainmentExecution(
          {presentation, target.Descriptor().identity.targetGeneration,
           reservation.work.workGeneration}))
  {
    if (!m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  }
  const auto completionReservation =
      completionProvider.Reserve(RendererCompletionKey::Render(reservation.work),
                                 snapshot.executionContext, snapshot.executionDomain);
  workReservationSpan.SetResult(static_cast<uint16_t>(completionReservation.status));
  workReservationSpan.Finish();


  if (!completionReservation.IsAccepted())
  {
    if (!m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return {{}, ToStatus(completionReservation.status), std::nullopt};
  }
  const auto& sourceFrame = source.prepared->Frames().front();
  const bool sourceDovi = sourceFrame.Frame().repr.dovi != nullptr;
  const bool sourceNlq = sourceDovi && sourceFrame.Frame().repr.dovi->nlq_active;
  const bool sourceEnhancement = sourceFrame.Frame().enhancement_layer != nullptr;
  if (color && residualFel)
  {
    const auto& outputFrame = targetFrame.prepared->Frame();
    const pl_fmt_t* outputFormat = outputFrame.num_planes > 0 && outputFrame.planes[0].texture
                                       ? outputFrame.planes[0].texture->params.format
                                       : nullptr;
    const bool exactEnhancement = source.prepared->Frames().size() == 2 &&
                                  sourceFrame.Frame().enhancement_layer ==
                                      &source.prepared->Frames().back().Frame();
    KODI::VIDEO::FelVideoCapture::GetInstance().ObserveLibplaceboInputs(
        presentation, execution, *color, color->rendererExecutionGeneration,
        static_cast<uint8_t>(target.Descriptor().identity.executionContext.backendType),
        target.Descriptor().identity.executionContext.physicalDevice.value,
        target.Descriptor().identity.executionContext.contextGeneration,
        target.Descriptor().identity.targetGeneration,
        reservation.content.contentGeneration, reservation.work.workGeneration,
        outputFormat && outputFormat->name ? outputFormat->name : "unknown",
        sourceDovi && sourceNlq, exactEnhancement);
  }
  const auto& actualSourceFrame = sourceFrame.Frame();
  const auto& actualImported = sourceFrame.Imported();
  const auto* sourceSemantics = color ? &color->source : direct ? &direct->source : nullptr;
  const auto* const vulkanBackend =
      dynamic_cast<const KODI::RENDERING::VULKAN::VulkanLibplaceboBackend*>(&backend);
  const bool nativeVulkanTextureAccess =
      vulkanBackend && vulkanBackend->UsesNativeLibplaceboVulkanApi();
  const auto* pixelFormatName = sourceSemantics
                                    ? av_get_pix_fmt_name(sourceSemantics->layout.pixelFormat)
                                    : nullptr;
  const bool sourceYuv = pl_color_system_is_ycbcr_like(actualSourceFrame.repr.sys);
  if (sourceSemantics)
  {
    std::ostringstream key;
    key << (color ? color->rendererGeneration : direct->rendererGeneration) << ':'
        << (color ? color->rendererExecutionGeneration : direct->rendererExecutionGeneration) << ':'
        << static_cast<int>(sourceSemantics->layout.pixelFormat) << ':'
        << sourceSemantics->layout.decodedWidth << 'x' << sourceSemantics->layout.decodedHeight
        << ':' << static_cast<int>(sourceSemantics->encoding.range) << ':'
        << static_cast<int>(sourceSemantics->encoding.matrix) << ':'
        << static_cast<int>(sourceSemantics->encoding.primaries) << ':'
        << static_cast<int>(sourceSemantics->encoding.transfer) << ':'
        << static_cast<int>(sourceSemantics->encoding.chromaLocation) << ':'
        << static_cast<int>(actualSourceFrame.repr.sys) << ':'
        << static_cast<int>(actualSourceFrame.repr.levels) << ':'
        << static_cast<int>(actualSourceFrame.color.primaries) << ':'
        << static_cast<int>(actualSourceFrame.color.transfer) << ':'
        << actualImported.layout.sampleDepth << ':' << actualImported.layout.storageDepth << ':'
        << static_cast<unsigned int>(actualImported.layout.bitShift);
    for (std::size_t index = 0; index < actualImported.planes.size(); ++index)
    {
      const auto& plane = actualImported.planes[index];
      const auto* const format = nativeVulkanTextureAccess && plane.plane.texture
                                     ? plane.plane.texture->params.format
                                     : nullptr;
      key << ':' << plane.descriptor.width << 'x' << plane.descriptor.height << ':'
          << (format ? format->signature : 0);
      if (actualImported.softwareUploadDiagnostics &&
          index < actualImported.softwareUploadDiagnostics->planes.size())
      {
        const auto& upload = actualImported.softwareUploadDiagnostics->planes[index];
        key << ':' << upload.originalRowStride << ':' << upload.normalizedRowStride;
      }
    }

    if (ShouldEmitImageQualityDiagnostic(g_lastSourceDiagnosticKey, key.str()))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "LIBPLACEBO-SOURCE-DIAG config={} sourceFormat={}({}) planeCount={} "
          "sourceExtent={}x{} actualCrop={},{},{},{} sampleDepth={} storageDepth={} "
          "bitShift={} libplaceboSampleDepth={} libplaceboColorDepth={} "
          "libplaceboBitShift={} sourceRange={} sourceMatrix={} sourcePrimaries={} "
          "sourceTransfer={} levels={}({}) matrix={}({}) primaries={}({}) "
          "transfer={}({}) chromaLocation={} chromaOrigin={} alpha={}({}) "
          "frameField={} filmGrainType={}",
          key.str(), pixelFormatName ? pixelFormatName : "unknown",
          static_cast<int>(sourceSemantics->layout.pixelFormat), actualSourceFrame.num_planes,
          sourceSemantics->layout.decodedWidth, sourceSemantics->layout.decodedHeight,
          actualSourceFrame.crop.x0, actualSourceFrame.crop.y0, actualSourceFrame.crop.x1,
          actualSourceFrame.crop.y1, actualImported.layout.sampleDepth,
          actualImported.layout.storageDepth, actualImported.layout.bitShift,
          actualSourceFrame.repr.bits.sample_depth, actualSourceFrame.repr.bits.color_depth,
          actualSourceFrame.repr.bits.bit_shift, static_cast<int>(sourceSemantics->encoding.range),
          static_cast<int>(sourceSemantics->encoding.matrix),
          static_cast<int>(sourceSemantics->encoding.primaries),
          static_cast<int>(sourceSemantics->encoding.transfer),
          PlLevelsName(actualSourceFrame.repr.levels),
          static_cast<int>(actualSourceFrame.repr.levels),
          pl_color_system_name(actualSourceFrame.repr.sys),
          static_cast<int>(actualSourceFrame.repr.sys),
          pl_color_primaries_name(actualSourceFrame.color.primaries),
          static_cast<int>(actualSourceFrame.color.primaries),
          pl_color_transfer_name(actualSourceFrame.color.transfer),
          static_cast<int>(actualSourceFrame.color.transfer),
          static_cast<int>(sourceSemantics->encoding.chromaLocation),
          ChromaLocationOrigin(sourceSemantics->encoding.chromaLocation, sourceYuv),
          PlAlphaName(actualSourceFrame.repr.alpha), static_cast<int>(actualSourceFrame.repr.alpha),
          static_cast<int>(actualSourceFrame.field),
          static_cast<int>(actualSourceFrame.film_grain.type));

      for (std::size_t index = 0; index < actualImported.planes.size(); ++index)
      {
        const auto& importedPlane = actualImported.planes[index];
        const auto& plane = actualSourceFrame.planes[index];
        const pl_fmt_t* format = nullptr;
        int rowStride = -1;
        uint64_t normalizedRowStride = 0;
        if (actualImported.softwareUploadDiagnostics &&
            index < actualImported.softwareUploadDiagnostics->planes.size())
        {
          const auto& upload = actualImported.softwareUploadDiagnostics->planes[index];
          rowStride = upload.originalRowStride;
          normalizedRowStride = upload.normalizedRowStride;
        }
        VkFormat vkFormat = VK_FORMAT_UNDEFINED;
        VkImage image = VK_NULL_HANDLE;
        if (nativeVulkanTextureAccess && plane.texture)
        {
          format = plane.texture->params.format;
          image = pl_vulkan_unwrap(snapshot.gpu, plane.texture, &vkFormat, nullptr);
        }
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGINFO,
            "LIBPLACEBO-SOURCE-DIAG plane={} role={} extent={}x{} rowStride={} "
            "normalizedRowStride={} plFormat={} plFormatSignature={} vkImage={} "
            "vkFormat={} components={} swizzle=[{},{},{},{}] shifts={},{} flipped={} "
            "componentDepth=[{},{},{},{}]",
            index,
            sourceYuv ? (index == 0   ? "Y"
                         : index == 1 ? "U/Cb"
                         : index == 2 ? "V/Cr"
                                      : "A/other")
                      : "RGB/other",
            importedPlane.descriptor.width, importedPlane.descriptor.height, rowStride,
            normalizedRowStride, format && format->name ? format->name : "unknown",
            format ? format->signature : 0,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image)), static_cast<int>(vkFormat),
            plane.components, PlChannelName(plane.component_mapping[0]),
            PlChannelName(plane.component_mapping[1]), PlChannelName(plane.component_mapping[2]),
            PlChannelName(plane.component_mapping[3]), plane.shift_x, plane.shift_y, plane.flipped,
            format ? format->component_depth[0] : 0, format ? format->component_depth[1] : 0,
            format ? format->component_depth[2] : 0, format ? format->component_depth[3] : 0);
      }
    }
  }
  const auto preparedEnhancementPlanes =
      source.prepared->Frames().size() == 2 ? source.prepared->Frames().back().Frame().num_planes : 0;
  std::vector<const LibplaceboImportedResourceBundle*> importedResources{&sourceFrame.Imported()};
  if (residualFel)
  {
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    if (source.prepared->Frames().size() != 2 ||
        sourceFrame.Frame().enhancement_layer != &source.prepared->Frames().back().Frame())
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL prepared-frame linkage rejected handle={}:{} work={} frames={} "
          "enhancementAttached={} enhancementPlanes={}",
          slot.index, slot.generation, reservation.work.workGeneration,
          source.prepared->Frames().size(), sourceEnhancement, preparedEnhancementPlanes);
      if (completionProvider.CancelPreIssue(completionReservation.reservation) !=
              RendererCompletionProviderStatus::SUCCESS ||
          !m_workCoordinator.CancelPreIssue(slots, target, reservation))
        return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
      return {{}, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    }
    importedResources.emplace_back(&source.prepared->Frames().back().Imported());
#else
    return {{}, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
#endif
  }
  const auto diagnosticResources = importedResources;
  LibplaceboRenderRequest authority{presentation,
                                    reservation.work,
                                    std::move(importedResources),
                                    reservation.target,
                                    reservation.content,
                                    snapshot.executionDomain,
                                    color,
                                    &execution};

  // Imports preceded the work reservation, but all their commands are in the
  // same render-context stream. This diagnostic fence is therefore issued
  // only after the exact work identity exists and before pl_render_image.
  // It has no completion/retirement authority.
  if (gpuStageFences)
    gpuStageFences->IssueUploadFence(snapshot, reservation.work, presentation,
                                     diagnosticResources);

  if (residualFel)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-FEL render prepared handle={}:{} work={} dovi={} nlq={} enhancement={} "
        "primaryPlanes={} enhancementPlanes={} targetValid={} authorityValid={}",
        slot.index, slot.generation, reservation.work.workGeneration, sourceDovi, sourceNlq,
        sourceEnhancement, sourceFrame.Frame().num_planes, preparedEnhancementPlanes,
        targetFrame.prepared.has_value(), authority.IsStructurallyValid());

    const auto& contributors = execution.contributors;
    const auto enhancementResource = enhancementLease->auxiliaryIdentity;
    const ImportedTextureApi textureApi =
        nativeVulkanTextureAccess ? ImportedTextureApi::VULKAN
        : snapshot.executionContext.backendType ==
                  KODI::RENDERING::GraphicsBackendType::OPENGL
            ? ImportedTextureApi::OPENGL
            : ImportedTextureApi::NONE;
    const std::string primaryTextures = FelResourceIdentityDiagnosticsEnabled()
                                            ? ImportedTextureIds(snapshot.gpu, sourceFrame.Imported(), textureApi)
                                            : "<disabled>";
    const std::string enhancementTextures =
        FelResourceIdentityDiagnosticsEnabled()
            ? ImportedTextureIds(snapshot.gpu, source.prepared->Frames().back().Imported(),
                                 textureApi)
            : "<disabled>";
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-FEL resource issue primaryIdentity={}:{}:{} primarySource={}:{} "
        "enhancementSource={}:{} decoderEpoch={} slot={}:{} work={} targetGeneration={} "
        "blTextures={} elTextures={} enhancementLease={}:{}",
        presentation.epoch, presentation.sequence, presentation.timelineGeneration,
        contributors.primary.packetSequence, contributors.primary.timelineGeneration,
        contributors.enhancement->identity.packetSequence,
        contributors.enhancement->identity.timelineGeneration,
        contributors.enhancement->decoderEpoch, slot.index, slot.generation,
        reservation.work.workGeneration, reservation.target.targetGeneration, primaryTextures,
        enhancementTextures, enhancementResource ? enhancementResource->resourceId : 0,
        enhancementResource ? enhancementResource->lifetimeGeneration : 0);
  }

  const auto* const renderParamsAddress = &params.prepared->Params();
  const auto& effectiveParams = params.prepared->Params();
  const auto& effectiveTargetFrame = targetFrame.prepared->Frame();
  const auto* const outputEnvironment = color ? &color->outputEnvironment : &direct->outputEnvironment;
  const auto* const paramsColorMap = effectiveParams.color_map_params;
  const auto* const paramsDeband = effectiveParams.deband_params;
  const auto* const paramsDither = effectiveParams.dither_params;
  const auto* const paramsPeak = effectiveParams.peak_detect_params;

  std::ostringstream paramsKey;
  paramsKey << (color ? color->rendererGeneration : direct->rendererGeneration) << ':'
            << (color ? color->rendererExecutionGeneration : direct->rendererExecutionGeneration)
            << ':' << (color ? color->settingsGeneration : direct->settingsGeneration) << ':'
            << FilterName(effectiveParams.upscaler) << ':'
            << FilterName(effectiveParams.downscaler) << ':'
            << FilterName(effectiveParams.plane_upscaler) << ':'
            << FilterName(effectiveParams.plane_downscaler) << ':'
            << effectiveParams.antiringing_strength << ':' << (paramsDeband != nullptr) << ':'
            << (paramsDeband ? paramsDeband->iterations : 0) << ':'
            << (paramsDeband ? paramsDeband->threshold : 0.0F) << ':'
            << (paramsDeband ? paramsDeband->radius : 0.0F) << ':'
            << (paramsDeband ? paramsDeband->grain : 0.0F) << ':'
            << (paramsDither ? static_cast<int>(paramsDither->method) : -1) << ':'
            << (paramsDither ? paramsDither->lut_size : -1) << ':'
            << (paramsColorMap && paramsColorMap->tone_mapping_function
                    ? paramsColorMap->tone_mapping_function->name
                    : "none")
            << ':' << (paramsColorMap && paramsColorMap->gamut_mapping
                           ? paramsColorMap->gamut_mapping->name
                           : "none")
            << ':' << (paramsColorMap ? paramsColorMap->contrast_recovery : 0.0F) << ':'
            << (paramsPeak != nullptr) << ':' << effectiveParams.num_hooks << ':'
            << (effectiveParams.lut != nullptr) << ':'
            << static_cast<int>(actualSourceFrame.film_grain.type);
  if (ShouldEmitImageQualityDiagnostic(g_lastParamsDiagnosticKey, paramsKey.str()))
  {
    const auto* targetFormat =
        nativeVulkanTextureAccess && effectiveTargetFrame.planes[0].texture
            ? effectiveTargetFrame.planes[0].texture->params.format
            : nullptr;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "LIBPLACEBO-IMAGE-QUALITY rendererGeneration={} executionGeneration={} "
        "settingsGeneration={} preset=pl_render_default_params upscaler={} downscaler={} "
        "chromaUpscaler={} chromaDownscaler={} debandEnabled={} debandIterations={} "
        "debandThreshold={} debandRadius={} debandGrain={} ditheringEnabled={} "
        "ditherMethod={} ditherLutSize={} targetDepth={} sharpening=filter_defined "
        "antiringing={} contrastRecovery={} peakDetection={} toneMapping={} gamutMapping={} "
        "sigmoidization={} sigmoidCenter={} sigmoidSlope={} customHooks={} "
        "lutPresent={} distortion={} blending={} "
        "filmGrainType={} filmGrainPresent={}",
        color ? color->rendererGeneration : direct->rendererGeneration,
        color ? color->rendererExecutionGeneration : direct->rendererExecutionGeneration,
        color ? color->settingsGeneration : direct->settingsGeneration,
        FilterName(effectiveParams.upscaler), FilterName(effectiveParams.downscaler),
        FilterName(effectiveParams.plane_upscaler), FilterName(effectiveParams.plane_downscaler),
        paramsDeband != nullptr, paramsDeband ? paramsDeband->iterations : 0,
        paramsDeband ? paramsDeband->threshold : 0.0F, paramsDeband ? paramsDeband->radius : 0.0F,
        paramsDeband ? paramsDeband->grain : 0.0F, paramsDither != nullptr,
        paramsDither ? static_cast<int>(paramsDither->method) : -1,
        paramsDither ? paramsDither->lut_size : -1,
        targetFormat ? targetFormat->component_depth[0] : 0, effectiveParams.antiringing_strength,
        paramsColorMap ? paramsColorMap->contrast_recovery : 0.0F, paramsPeak != nullptr,
        paramsColorMap && paramsColorMap->tone_mapping_function
            ? paramsColorMap->tone_mapping_function->name
            : "none",
        paramsColorMap && paramsColorMap->gamut_mapping ? paramsColorMap->gamut_mapping->name
                                                        : "none",
        effectiveParams.sigmoid_params != nullptr,
        effectiveParams.sigmoid_params ? effectiveParams.sigmoid_params->center : 0.0F,
        effectiveParams.sigmoid_params ? effectiveParams.sigmoid_params->slope : 0.0F,
        effectiveParams.num_hooks, effectiveParams.lut != nullptr,
        effectiveParams.distort_params != nullptr, effectiveParams.blend_params != nullptr,
        static_cast<int>(actualSourceFrame.film_grain.type),
        actualSourceFrame.film_grain.type != PL_FILM_GRAIN_NONE);
  }

  const auto& targetIdentity = targetFrame.prepared->Identity();

  // W3-B3-E: diagnostic-only observation of the actual target.
  // Do not modify the prepared frame or execution authorization.
  const auto& qualifiedOutput = color ? color->desiredOutput : direct->desiredOutput;
  const auto& qualifiedTarget = qualifiedOutput.renderTarget;
  const char* executionRoute = color ? "PROCESS" : "DIRECT";
  const float actualTargetMinNits = effectiveTargetFrame.color.hdr.min_luma;
  const float actualTargetMaxNits = effectiveTargetFrame.color.hdr.max_luma;

  const auto* targetPlane = &effectiveTargetFrame.planes[0];
  const pl_fmt_t* targetPlFormat = nullptr;
  std::ostringstream targetKey;
  targetKey << targetIdentity.executionContext.contextGeneration << ':'
            << targetIdentity.targetGeneration << ':' << reservation.content.contentGeneration
            << ':' << target.Descriptor().width << 'x' << target.Descriptor().height << ':'
            << (targetPlFormat ? targetPlFormat->signature : 0);
  // Include changes to effective luminance, route and provenance in
  // the existing diagnostic deduplication key.
  targetKey << ':' << executionRoute
            << ':' << static_cast<int>(qualifiedOutput.encoding)
            << ':' << static_cast<int>(qualifiedTarget.luminanceSource)
            << ':' << qualifiedTarget.peakLuminanceNits.has_value()
            << ':' << std::hexfloat
            << qualifiedTarget.peakLuminanceNits.value_or(0.0F)
            << ':' << actualTargetMinNits
            << ':' << actualTargetMaxNits;
  if (ShouldEmitImageQualityDiagnostic(g_lastTargetDiagnosticKey, targetKey.str()))
  {
    VkFormat vkTargetFormat = VK_FORMAT_UNDEFINED;
    VkImage vkTargetImage = VK_NULL_HANDLE;
    if (nativeVulkanTextureAccess && targetPlane->texture)
    {
      targetPlFormat = targetPlane->texture->params.format;
      vkTargetImage = pl_vulkan_unwrap(snapshot.gpu, targetPlane->texture, &vkTargetFormat, nullptr);
    }
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "LIBPLACEBO-TARGET-DIAG targetGeneration={} contentGeneration={} extent={}x{} "
        "planeCount={} plFormat={} plFormatSignature={} vkImage={} vkFormat={} "
        "componentDepth={} primaries={}({}) transfer={}({}) levels={}({}) system={}({}) "
        "alpha={}({}) linear={} referenceWhiteNits={} crop={},{},{},{} "
        "executionRoute={} targetMinLumaNits={} targetMaxLumaNits={} "
        "qualifiedPeakPresent={} qualifiedPeakNits={} luminanceSource={}",
        targetIdentity.targetGeneration, reservation.content.contentGeneration,
        target.Descriptor().width, target.Descriptor().height, effectiveTargetFrame.num_planes,
        targetPlFormat && targetPlFormat->name ? targetPlFormat->name : "unknown",
        targetPlFormat ? targetPlFormat->signature : 0,
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vkTargetImage)),
        static_cast<int>(vkTargetFormat), targetPlFormat ? targetPlFormat->component_depth[0] : 0,
        pl_color_primaries_name(effectiveTargetFrame.color.primaries),
        static_cast<int>(effectiveTargetFrame.color.primaries),
        pl_color_transfer_name(effectiveTargetFrame.color.transfer),
        static_cast<int>(effectiveTargetFrame.color.transfer),
        PlLevelsName(effectiveTargetFrame.repr.levels),
        static_cast<int>(effectiveTargetFrame.repr.levels),
        pl_color_system_name(effectiveTargetFrame.repr.sys),
        static_cast<int>(effectiveTargetFrame.repr.sys),
        PlAlphaName(effectiveTargetFrame.repr.alpha),
        static_cast<int>(effectiveTargetFrame.repr.alpha),
        effectiveTargetFrame.color.transfer == PL_COLOR_TRC_LINEAR,
        outputEnvironment && *outputEnvironment && (*outputEnvironment)->guiReferenceWhiteNits
            ? *(*outputEnvironment)->guiReferenceWhiteNits
            : 0.0F,
        effectiveTargetFrame.crop.x0, effectiveTargetFrame.crop.y0, effectiveTargetFrame.crop.x1,
        effectiveTargetFrame.crop.y1, executionRoute, actualTargetMinNits, actualTargetMaxNits,
        qualifiedTarget.peakLuminanceNits.has_value(),
        qualifiedTarget.peakLuminanceNits.value_or(0.0F),
        static_cast<int>(qualifiedTarget.luminanceSource));
  }
  if (felQ1ExecutionApi && residualFel && color && execution.contributors.enhancement)
  {
    const auto& selection = FelQ1Selection();
    const bool selected = selection.enabled &&
                          (selection.firstQualified ||
                           FelQ1SelectionMatches(selection.source.c_str(), presentation));
    if (selected &&
        !g_felQ1DiagnosticConsumed.test_and_set(std::memory_order_acq_rel))
    {
      const auto& contributor = *execution.contributors.enhancement;
      const auto& outputTarget = target.Descriptor();
      const auto* const targetTexture = effectiveTargetFrame.planes[0].texture;
      LibplaceboFelQ1Identity diagnosticIdentity{
          presentation,
          execution.contributors.primary,
          contributor.identity,
          contributor.decoderEpoch,
          execution.contributors.presentationWorkTicket
              ? execution.contributors.presentationWorkTicket->runtimeGeneration
              : 0,
          color->rendererExecutionGeneration,
          outputTarget.identity.targetGeneration,
          reservation.work.workGeneration};
      const auto diagnostic = RunLibplaceboFelQ1(
          snapshot.log, snapshot.gpu, sourceFrame.Frame(), effectiveTargetFrame,
          targetTexture ? targetTexture->params.format : nullptr, outputTarget.width,
          outputTarget.height, *color, fieldRealization,
          params.prepared->Hdr10ContainmentEnabled(), diagnosticIdentity,
          color->source.dynamicMetadata.dolbyVisionRpu.payload, *felQ1ExecutionApi);
      const bool wroteResult = WriteLibplaceboFelQ1Result(selection.resultPath, diagnostic);
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          diagnostic.status == LibplaceboFelQ1Status::SUCCESS ? LOGINFO : LOGERROR,
          "FEL-Q1 status={} picture={}:{}:{} rpuSha256={} conclusion={} resultFileWritten={}",
          LibplaceboFelQ1StatusName(diagnostic.status), presentation.epoch, presentation.sequence,
          presentation.timelineGeneration, diagnostic.rpuSha256, diagnostic.conclusion,
          wroteResult);
    }
  }

  auto result = core.ExecuteRenderRequest({std::move(authority), &sourceFrame.Frame(),
                                           &targetFrame.prepared->Frame(), renderParamsAddress,
                                           lease, nullptr,
                                           composition ? &*params.prepared : nullptr});
  result.hdr10ContainmentConfigured = requestHdr10Containment;
  result.outputDomainContainmentConfigured = requestOutputDomainContainment;

  const auto* const qualificationParamsAddress = &params.prepared->Params();
  const auto samplerQualification =
      m_paramsBuilder.DiagnoseOneToOneSamplerFamily(*qualificationParamsAddress);
  // The reconstruction evidence must describe the operation this work unit
  // realised. A whole-frame pass may only carry whole-frame evidence; a
  // RenderManager Bob scheduler pass (FIELD0/FIELD1) may only carry the Bob
  // line-average evidence derived from the parameters handed to libplacebo.
  // Both require the same one-to-one main-image geometry: Bob reconstructs the
  // full frame height from one field, so the visible extent still maps 1:1.
  const bool bobFieldPass =
      (fieldRealization.field == RendererFieldSelection::TOP ||
       fieldRealization.field == RendererFieldSelection::BOTTOM) &&
      (fieldRealization.pass == RendererFieldPass::FIELD0 ||
       fieldRealization.pass == RendererFieldPass::FIELD1);
  const bool oneToOneBobField =
      envelopeSource != nullptr && bobFieldPass && envelopeSource->layout.cropLeft == 0 &&
      envelopeSource->layout.cropTop == 0 && envelopeSource->layout.cropRight == 0 &&
      envelopeSource->layout.cropBottom == 0 &&
      envelopeSource->layout.visibleWidth == target.Descriptor().width &&
      envelopeSource->layout.visibleHeight == target.Descriptor().height;
  const auto evidencedOperation = samplerQualification.evidence.fieldOperation;
  const bool reconstructionEvidenceMatchesRealization =
      (oneToOneFullFrame &&
       evidencedOperation == KODI::VIDEO::VideoReconstructionFieldOperation::NONE) ||
      (oneToOneBobField &&
       evidencedOperation == KODI::VIDEO::VideoReconstructionFieldOperation::BOB_LINE_AVERAGE);
  if (result.status == LibplaceboOperationStatus::SUCCESS &&
      reconstructionEvidenceMatchesRealization)
    result.reconstructionGain = samplerQualification.evidence;

  const bool renderedEnvelopeRoute =
      color && color->source.classification == VideoSourceClassification::SDR &&
      color->execution == ColorExecutionDisposition::DIRECT &&
      color->processing.path == ProcessingPath::DIRECT &&
      color->scanMode == SourceScanMode::PROGRESSIVE &&
      fieldRealization.field == RendererFieldSelection::FULL &&
      fieldRealization.pass == RendererFieldPass::FRAME;
  if (result.completion && renderedEnvelopeRoute &&
      !g_renderedEnvelopeDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
  {
    const auto* const requestSource = &color->source;
    const auto& effectiveParams = params.prepared->Params();
    const auto* const preparedParamsAddress = &effectiveParams;
    CLog::LogF(
        LOGINFO,
        "VKSIGNAL-ENVELOPE-DIAG LIBPLACEBO source={}:{}:{} requestGenerationValid={} "
        "sourceSemanticValid={} executionIdentityMatch={} processingValid={} outputValid={} execution={} "
        "processingPath={} scanMode={} scanEligible={} fullFrame={} "
        "sourceExtent={}x{} targetExtent={}x{} mainExtentEligible={} preparedParamsPresent={} "
        "preparedParamsIdentity={:x} preparedRendererGeneration={} "
        "preparedExecutionGeneration={} preparedDisplayGeneration={} preparedSettingsGeneration={} "
        "renderParamsIdentity={:x} "
        "qualificationParamsIdentity={:x} renderQualificationParamsMatch={} rendererGeneration={} "
        "executionGeneration={} displayGeneration={} settingsGeneration={} libplaceboApiVersion={} "
        "samplerAttempted=true samplerValid={} samplerFailure={} upscaler={} upscalerConfig={:x} "
        "downscaler={} downscalerConfig={:x} planeUpscaler={} planeUpscalerConfig={:x} "
        "planeDownscaler={} planeDownscalerConfig={:x} antiringingStrength={} "
        "sigmoidIdentity={:x} colorMapParamsPresent={} colorMapParamsIdentity={:x} "
        "colorMapToneMapFunction={:x} colorMapMode={} toneMapMethod={} peakDetection={} "
        "peakDetectParamsPresent={} "
        "peakDetectParamsIdentity={:x} familyGainValid={} familyGain={} qualificationIdentity={}",
        presentation.epoch, presentation.sequence, presentation.timelineGeneration,
        color->IsGenerationQualified(), requestSource->IsStructurallyValid(),
        samePresentation,
        IsVideoColorProcessingStateValid(color->processing),
        IsVideoColorOutputStateValid(color->desiredOutput),
        static_cast<int>(color->execution), static_cast<int>(color->processing.path),
        static_cast<int>(color->scanMode), color->scanMode == SourceScanMode::PROGRESSIVE,
        oneToOneFullFrame,
        requestSource->layout.visibleWidth, requestSource->layout.visibleHeight,
        target.Descriptor().width,
        target.Descriptor().height,
        requestSource->layout.visibleWidth == target.Descriptor().width &&
            requestSource->layout.visibleHeight == target.Descriptor().height,
        params.prepared.has_value(),
        reinterpret_cast<uintptr_t>(preparedParamsAddress),
        color->rendererGeneration, color->rendererExecutionGeneration, color->displayGeneration,
        color->settingsGeneration,
        reinterpret_cast<uintptr_t>(renderParamsAddress),
        reinterpret_cast<uintptr_t>(qualificationParamsAddress),
        renderParamsAddress == qualificationParamsAddress, color->rendererGeneration,
        color->rendererExecutionGeneration, color->displayGeneration,
        color->settingsGeneration, PL_API_VER,
        samplerQualification.IsValid(),
        LibplaceboSamplerFamilyFailureName(samplerQualification.failure),
        FilterName(effectiveParams.upscaler), reinterpret_cast<uintptr_t>(effectiveParams.upscaler),
        FilterName(effectiveParams.downscaler),
        reinterpret_cast<uintptr_t>(effectiveParams.downscaler),
        FilterName(effectiveParams.plane_upscaler),
        reinterpret_cast<uintptr_t>(effectiveParams.plane_upscaler),
        FilterName(effectiveParams.plane_downscaler),
        reinterpret_cast<uintptr_t>(effectiveParams.plane_downscaler),
        effectiveParams.antiringing_strength,
        reinterpret_cast<uintptr_t>(effectiveParams.sigmoid_params),
        effectiveParams.color_map_params != nullptr,
        reinterpret_cast<uintptr_t>(effectiveParams.color_map_params),
        effectiveParams.color_map_params
            ? reinterpret_cast<uintptr_t>(effectiveParams.color_map_params->tone_mapping_function)
            : uintptr_t{0},
        static_cast<int>(color->processing.colorMap.mode),
        static_cast<int>(color->processing.colorMap.toneMapMethod),
        static_cast<int>(color->processing.colorMap.peakDetection),
        effectiveParams.peak_detect_params != nullptr,
        reinterpret_cast<uintptr_t>(effectiveParams.peak_detect_params),
        samplerQualification.evidence.IsValid(), samplerQualification.evidence.maximumGain,
        samplerQualification.evidence.qualificationIdentity);
  }

  if (gpuStageFences && result.status != LibplaceboOperationStatus::SUCCESS)
    gpuStageFences->Snapshot("RENDER_CORE_FAILURE");

  if (gpuStageFences && result.status == LibplaceboOperationStatus::SUCCESS)
  {
    gpuStageFences->IssueRenderFence(snapshot, reservation.work, presentation, diagnosticResources,
                                     targetFrame.prepared->Frame().planes[0].texture);
  }

  if (result.completion && requestHdr10Containment)
  {
    result.hdr10Containment = params.prepared->Hdr10ContainmentEvidence();
    if (!result.hdr10Containment.IsValid())
    {
      // The core may have issued commands even if libplacebo skipped or
      // disabled a required hook. Preserve its exact completion token and
      // resource ownership, but never publish this target as qualified.
      result.status = LibplaceboOperationStatus::BACKEND_ERROR;
    }
  }

  if (result.completion && requestOutputDomainContainment &&
      result.status == LibplaceboOperationStatus::SUCCESS)
  {
    result.outputDomainContainment = params.prepared->OutputDomainContainmentEvidence();
    if (!result.outputDomainContainment.IsOutputDomainQualified())
    {
      // Preserve issued work and its completion ownership, but keep the target
      // unpublished as a qualified PQ input if libplacebo did not execute the
      // required final-output hook for this exact operation.
      result.status = LibplaceboOperationStatus::BACKEND_ERROR;
    }
  }


  // A later executor qualification can downgrade a successful libplacebo
  // operation. Fail closed before result publication or completion attachment.
  result.ClearDolbyVisionEvidenceOnFailure();
  result.ClearProductEvidenceOnFailure();

  if (!result.completion)
  {
    // The core rejected before calling pl_render_image, so no GPU issue is
    // possible and both exact reservations may be cancelled.
    if (completionProvider.CancelPreIssue(completionReservation.reservation) !=
            RendererCompletionProviderStatus::SUCCESS ||
        !m_workCoordinator.CancelPreIssue(slots, target, reservation))
      return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
    return result;
  }

  // pl_render_image can return false after it has emitted native commands.
  // Attach exact evidence on both outcomes before changing content visibility.
  const auto attach = completionProvider.AttachAfterIssue(
      completionReservation.reservation,
      result.postRenderReceipt.value_or(LibplaceboPostRenderReceipt{}));


  if (attach != RendererCompletionProviderStatus::SUCCESS)
  {
    static_cast<void>(
        target.MarkContentSubmission(reservation.content, false, snapshot.executionContext));
    return {reservation.work, ToStatus(attach), result.completion};
  }

  const bool submitted = result.status == LibplaceboOperationStatus::SUCCESS;
  const auto markStatus =
      target.MarkContentSubmission(reservation.content, submitted, snapshot.executionContext);


  if (markStatus != LibplaceboRenderTargetStatus::SUCCESS)
    return {reservation.work, LibplaceboOperationStatus::BACKEND_ERROR, result.completion};
  return result;
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target)
{
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady())
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  return m_completionCoordinator.PollAndReconcile(
      completionProvider, slots, target, snapshot.executionContext, snapshot.executionDomain);
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver)
{
  return MaintainCompletions(backend, completionProvider, slots, targetResolver, {});
}

RendererCompletionReconcileResult CLibplaceboRenderExecutor::MaintainCompletions(
    ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    CLibplaceboRendererSlots& slots,
    const CLibplaceboCompletionCoordinator::TargetResolver& targetResolver,
    const CLibplaceboCompletionCoordinator::RenderCompletionObserver& observer)
{
  const auto snapshot = backend.Snapshot();
  if (!snapshot.IsReady())
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
  return m_completionCoordinator.PollAndReconcile(completionProvider, slots, targetResolver,
                                                   snapshot.executionContext, snapshot.executionDomain,
                                                   observer);
}

bool CLibplaceboRenderExecutor::ReconcileSyntheticCompletion(
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const LibplaceboRenderWorkReservation& reservation,
    const RendererCompletionToken& completion)
{
  return m_workCoordinator.ReconcileSyntheticCompletion(slots, target, reservation, completion);
}
} // namespace KODI::VIDEO::LIBPLACEBO
