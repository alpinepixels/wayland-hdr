/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "VulkanLibplaceboProducerBundle.h"
#include "VulkanCompositionColor.h"

#include "cores/VideoPlayer/FelVideoCapture.h"
#include "cores/VideoPlayer/QualifiedLayeredSourceInputs.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/QualifiedLayeredPresentationResources.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <mutex>
#include <new>

namespace
{
std::atomic_flag g_signalEnvelopeProducerDiagnosticEmitted = ATOMIC_FLAG_INIT;
std::atomic_flag g_hdr10ContainmentExecutionDiagnosticEmitted = ATOMIC_FLAG_INIT;
std::atomic_flag g_hdr10ContainmentPublicationDiagnosticEmitted = ATOMIC_FLAG_INIT;

struct SignalEnvelopeFailureKey
{
  uint64_t epoch{};
  uint64_t sequence{};
  uint64_t timeline{};
  uint64_t targetGeneration{};
  KODI::VIDEO::VideoSignalEnvelopeQualificationFailure failure{};

  friend bool operator==(const SignalEnvelopeFailureKey&,
                         const SignalEnvelopeFailureKey&) = default;
};

bool ShouldLogSignalEnvelopeFailure(const SignalEnvelopeFailureKey& key)
{
  // Failure-only, fixed-capacity suppression. Successful submissions do not
  // acquire this mutex or perform a lookup; a changed failure reason has a
  // distinct key and remains visible.
  static std::mutex mutex;
  static std::array<SignalEnvelopeFailureKey, 32> recent{};
  static std::size_t next{};
  std::scoped_lock lock{mutex};
  if (std::find(recent.begin(), recent.end(), key) != recent.end())
    return false;
  recent[next] = key;
  next = (next + 1) % recent.size();
  return true;
}

using SignalEnvelopeContractDiagnosticKey = std::array<uint64_t, 128>;

bool ShouldLogSignalEnvelopeContractFailure(const SignalEnvelopeContractDiagnosticKey& key)
{
  // Cache source-contract facts, not picture sequence: the first rejection captures the exact
  // frame identity, while unchanged per-frame failures do not flood the Kodi log. A changed
  // encoding/import/output contract or rejection gate remains observable.
  static std::mutex mutex;
  static std::array<SignalEnvelopeContractDiagnosticKey, 16> recent{};
  static std::array<bool, 16> occupied{};
  static std::size_t next{};
  std::scoped_lock lock{mutex};
  for (std::size_t index = 0; index < recent.size(); ++index)
  {
    if (occupied[index] && recent[index] == key)
      return false;
  }
  recent[next] = key;
  occupied[next] = true;
  next = (next + 1) % recent.size();
  return true;
}

const char* SignalEnvelopeFirstFailedGate(
    const KODI::VIDEO::VideoSignalEnvelopePolicyDecision& policy,
    const KODI::VIDEO::VideoSourceColorState& source,
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const KODI::VIDEO::VideoReconstructionGainQualification& gain,
    uint32_t width,
    uint32_t height,
    bool fullFrame)
{
  using KODI::VIDEO::VideoSignalEnvelopeQualificationFailure;
  const auto& diagnostics = policy.diagnostics;
  if (source.classification == KODI::VIDEO::VideoSourceClassification::SDR &&
      diagnostics.failure == VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID)
  {
    const auto& layout = source.layout;
    if (!diagnostics.sourcePrimariesQualified)
      return "SOURCE_PRIMARIES_UNSUPPORTED";
    if (!diagnostics.sourceTransferQualified)
      return "SOURCE_TRANSFER_UNSUPPORTED";
    const auto organization = layout.pixelStructure.organization;
    if (organization == KODI::VIDEO::VideoSourcePixelOrganization::RGB)
    {
      if (source.encoding.matrix != AVCOL_SPC_RGB)
        return "RGB_MATRIX_NOT_RGB";
      if (source.encoding.range != KODI::VIDEO::VideoColorRange::FULL)
        return "RGB_RANGE_NOT_FULL";
      if (layout.pixelStructure.alpha.presence !=
          KODI::VIDEO::VideoSourceAlphaPresence::ABSENT)
        return "RGB_ALPHA_NOT_ABSENT";
      if (gain.maximumGain < 1.0)
        return "RGB_RECONSTRUCTION_GAIN_BELOW_ONE";
      return "UNCLASSIFIED_RGB_SOURCE_INTERVAL_GATE";
    }
    if (organization != KODI::VIDEO::VideoSourcePixelOrganization::YUV)
      return "SOURCE_PIXEL_ORGANIZATION_UNSUPPORTED";
    if (!diagnostics.sourceMatrixQualified)
      return "YUV_MATRIX_UNSUPPORTED";
    if (!diagnostics.sourceAlphaAbsent)
      return "YUV_ALPHA_NOT_ABSENT";
    if (!diagnostics.sourceSampleDepthSupported)
      return "SAMPLE_DEPTH_OUTSIDE_8_TO_16";
    if (!diagnostics.sourceStorageRepresentationSupported)
      return "STORAGE_DEPTH_NOT_CANONICAL";
    if (!diagnostics.sourcePackingStructurallyValid)
      return "SOURCE_PACKING_INVALID";
    if (!diagnostics.sourcePackingSampleDepthMatches)
      return "PACKING_SAMPLE_DEPTH_MISMATCH";
    if (!diagnostics.sourceStorageMatchesPacking)
      return "PACKING_STORAGE_DEPTH_MISMATCH";
    if (!diagnostics.sourceBitShiftSupported)
    {
      if (!KODI::VIDEO::HasExactImportedPacking(source, request.importedLayout))
        return "IMPORTED_PACKING_MISMATCH";
      return "HARDWARE_PACKING_NOT_SUPPORTED_FOR_SDR";
    }
    if (!diagnostics.sourceAlignmentSupported)
      return "SOURCE_ALIGNMENT_NOT_SUPPORTED";
    if (!diagnostics.sourceRangeSupported)
      return "SOURCE_RANGE_UNKNOWN";
    return "UNCLASSIFIED_SDR_SOURCE_INTERVAL_GATE";
  }
  switch (diagnostics.failure)
  {
    case VideoSignalEnvelopeQualificationFailure::REQUEST_INVALID:
      return !diagnostics.requestGenerationQualified ? "REQUEST_GENERATION" : "SOURCE_SEMANTICS";
    case VideoSignalEnvelopeQualificationFailure::SOURCE_MISMATCH:
      return "REQUEST_SOURCE_IDENTITY";
    case VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED:
      if (!diagnostics.routeDolbyVisionCompatibleBase) return "P81_COMPATIBLE_BASE_PROOF";
      if (!diagnostics.routeDirectSafeFallback) return "DIRECT_SAFE_FALLBACK_ROUTE";
      if (!diagnostics.routeOptionalReshapeSkipped) return "OPTIONAL_RESHAPE_SKIP";
      return "NO_APPLIED_DYNAMIC_METADATA";
    case VideoSignalEnvelopeQualificationFailure::SCAN_UNSUPPORTED:
      return "PROGRESSIVE_SCAN";
    case VideoSignalEnvelopeQualificationFailure::GEOMETRY_UNSUPPORTED:
      return !diagnostics.fullFrameEligible ? "FULL_VISIBLE_FRAME" : "SOURCE_TARGET_EXTENT";
    case VideoSignalEnvelopeQualificationFailure::TARGET_DOMAIN_INVALID:
      if (!diagnostics.targetOutputContractValid) return "PQ_BT2020_OUTPUT_CONTRACT";
      if (!diagnostics.targetEnvironmentPresent) return "OUTPUT_ENVIRONMENT_PRESENT";
      return "AUTHORITATIVE_OUTPUT_ENVIRONMENT_FACTS";
    case VideoSignalEnvelopeQualificationFailure::GENERATION_MISMATCH:
      return "OUTPUT_ENVIRONMENT_GENERATIONS";
    case VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID:
    {
      const auto& layout = source.layout;
      const bool exactHardwareP010 =
          KODI::VIDEO::IsExactHardwareTenInSixteenP010Representation(source,
                                                                      request.importedLayout);
      const bool softwareStorage = layout.kind == KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES &&
                                   layout.packing.bitShift == 0 &&
                                   layout.packing.alignment == KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED;
      const bool canonicalStorage =
          (softwareStorage || exactHardwareP010) &&
          layout.pixelStructure.organization == KODI::VIDEO::VideoSourcePixelOrganization::YUV &&
          layout.pixelStructure.alpha.presence == KODI::VIDEO::VideoSourceAlphaPresence::ABSENT &&
          layout.sampleDepth == 10 && layout.storageDepth == 16 &&
          layout.packing.IsStructurallyValid() && layout.packing.sampleDepth == 10 &&
          layout.packing.storageDepth == 16 &&
          (layout.packing.bitShift == 0 || exactHardwareP010) &&
          (layout.packing.alignment == KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED ||
           exactHardwareP010) &&
          (source.encoding.range == KODI::VIDEO::VideoColorRange::LIMITED ||
           source.encoding.range == KODI::VIDEO::VideoColorRange::FULL) &&
          layout.pixelStructure.IsStructurallyValid() && request.importedLayout.IsStructurallyValid();
      if (!canonicalStorage) return "CANONICAL_SOURCE_IMPORT_STORAGE";
      if (source.encoding.primaries != AVCOL_PRI_BT2020 ||
          source.encoding.transfer != AVCOL_TRC_SMPTE2084 ||
          source.encoding.matrix != AVCOL_SPC_BT2020_NCL)
        return "SOURCE_PQ_BT2020_ENCODING";
      if (!diagnostics.baseLayerProofValid || !diagnostics.baseLayerNoEnhancement ||
          !diagnostics.baseLayerNoResidual)
        return "BASE_LAYER_COMPATIBILITY_OR_RESIDUAL";
      return "COMPATIBLE_BASE_LAYOUT_CONTRACT";
    }
    case VideoSignalEnvelopeQualificationFailure::GAIN_INVALID:
      return "RECONSTRUCTION_GAIN_QUALIFICATION";
    case VideoSignalEnvelopeQualificationFailure::MATRIX_INTERVAL_INVALID:
      return "MATRIX_INTERVAL_FINITE";
    case VideoSignalEnvelopeQualificationFailure::TRANSFER_INTERVAL_INVALID:
      return "TRANSFER_INTERVAL_FINITE";
    case VideoSignalEnvelopeQualificationFailure::COLOR_MAP_UNQUALIFIED:
      return "COLOR_MAP_QUALIFICATION";
    case VideoSignalEnvelopeQualificationFailure::FINAL_INTERVAL_INVALID:
      return "FINAL_LINEAR_INTERVAL";
    case VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED:
      return "CONTAINMENT_EXECUTION_IDENTITY";
    case VideoSignalEnvelopeQualificationFailure::PICTURE_ADJUSTMENT_UNQUALIFIED:
      return "PICTURE_ADJUSTMENT_UNQUALIFIED";
    case VideoSignalEnvelopeQualificationFailure::SAMPLER_FAMILY_UNQUALIFIED:
      return "SAMPLER_FAMILY";
    case VideoSignalEnvelopeQualificationFailure::NONE:
      break;
  }
  return (!fullFrame || width != source.layout.visibleWidth ||
          height != source.layout.visibleHeight || !gain.IsValid())
             ? "QUALIFICATION_OPERANDS"
             : "UNCLASSIFIED_POLICY_GATE";
}

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

const char* OperationStatusName(LibplaceboOperationStatus status) noexcept
{
  using enum LibplaceboOperationStatus;
  switch (status)
  {
    case SUCCESS: return "SUCCESS";
    case RETRY_LATER: return "RETRY_LATER";
    case CPU_BUSY: return "CPU_BUSY";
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

uint64_t PlaneWidth(const LibplaceboImportedResourceLayout* layout, std::size_t index) noexcept
{
  return layout && index < layout->planes.size() ? layout->planes[index].width : 0;
}

uint64_t PlaneHeight(const LibplaceboImportedResourceLayout* layout, std::size_t index) noexcept
{
  return layout && index < layout->planes.size() ? layout->planes[index].height : 0;
}

uint32_t PredicateCode(std::string_view predicate) noexcept
{
  uint32_t hash = 2166136261U;
  for (const unsigned char value : predicate)
  {
    hash ^= value;
    hash *= 16777619U;
  }
  return hash;
}

const char* InvalidRequestFunction(uint16_t boundary) noexcept
{
  using KODI::UTILS::FlightVideoInvalidRequestBoundary;
  switch (static_cast<FlightVideoInvalidRequestBoundary>(boundary))
  {
    case FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD:
      return "VulkanLibplaceboProducerBundle::ExecuteProduction";
    case FlightVideoInvalidRequestBoundary::PRODUCER_IMPORTED_LAYOUT:
      return "ToQualifiedImportedLayout";
    case FlightVideoInvalidRequestBoundary::SOURCE_FRAME_DESCRIPTION:
      return "PopulateLibplaceboDirectSourceFrameDescription";
    case FlightVideoInvalidRequestBoundary::EXECUTOR_SOURCE_FRAME:
    case FlightVideoInvalidRequestBoundary::EXECUTOR_TARGET_FRAME:
    case FlightVideoInvalidRequestBoundary::EXECUTOR_RENDER_PARAMS:
    case FlightVideoInvalidRequestBoundary::EXECUTOR_RESOURCE_BORROW:
    case FlightVideoInvalidRequestBoundary::EXECUTOR_WORK_RESERVATION:
      return "CLibplaceboRenderExecutor::ExecutePrimary";
  }
  return "unknown";
}

const char* ImportAdmissionName(LibplaceboFrameImportAdmission status) noexcept
{
  using enum LibplaceboFrameImportAdmission;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
    case UNSUPPORTED_SOURCE: return "UNSUPPORTED_SOURCE";
    case UNSUPPORTED_CONTEXT: return "UNSUPPORTED_CONTEXT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
  }
  return "UNKNOWN";
}

const char* ImporterKindName(LibplaceboFrameImporterKind kind) noexcept
{
  using enum LibplaceboFrameImporterKind;
  switch (kind)
  {
    case UNKNOWN: return "UNKNOWN";
    case SOFTWARE: return "SOFTWARE";
    case VAAPI: return "VAAPI";
    case EXTERNAL_IMAGE: return "EXTERNAL_IMAGE";
    case VULKAN_FRAME: return "VULKAN_FRAME";
  }
  return "UNKNOWN";
}

const char* AcquireStatusName(RendererSlotAcquireStatus status) noexcept
{
  using enum RendererSlotAcquireStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case INVALID_PRESENTATION: return "INVALID_PRESENTATION";
    case INVALID_RESOURCE_SET: return "INVALID_RESOURCE_SET";
    case INVALID_CONTEXT: return "INVALID_CONTEXT";
    case UNSUPPORTED_RESOURCE_SET: return "UNSUPPORTED_RESOURCE_SET";
    case NO_FREE_SLOT: return "NO_FREE_SLOT";
    case GENERATION_EXHAUSTED: return "GENERATION_EXHAUSTED";
  }
  return "UNKNOWN";
}

const char* StageStatusName(RendererSlotStageStatus status) noexcept
{
  using enum RendererSlotStageStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case STALE_SLOT: return "STALE_SLOT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case INVALID_STATE: return "INVALID_STATE";
  }
  return "UNKNOWN";
}

const char* ImportStatusName(RendererSlotImportStatus status) noexcept
{
  using enum RendererSlotImportStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case STALE_SLOT: return "STALE_SLOT";
    case STALE_CONTEXT: return "STALE_CONTEXT";
    case STALE_RESOURCE: return "STALE_RESOURCE";
    case INVALID_STATE: return "INVALID_STATE";
    case INVALID_IMPORTED_RESOURCE: return "INVALID_IMPORTED_RESOURCE";
    case BACKEND_ERROR: return "BACKEND_ERROR";
  }
  return "UNKNOWN";
}

const char* TargetReservationStatusName(IsolatedTargetReservationStatus status) noexcept
{
  using enum IsolatedTargetReservationStatus;
  switch (status)
  {
    case ACCEPTED: return "ACCEPTED";
    case CAPACITY_EXHAUSTED: return "CAPACITY_EXHAUSTED";
    case ALLOCATION_FAILED: return "ALLOCATION_FAILED";
    case INVALID_REQUEST: return "INVALID_REQUEST";
  }
  return "UNKNOWN";
}


// One frame's colour metadata as the executor consumes it: the exact per-frame RPU (and the
// mapping/luminance parsed from it) and HDR10+ payload. A same-ticket recovery re-renders the
// same picture; it must not render a different frame's dynamic metadata under its identity.
bool HasSameFrameColorMetadata(const KODI::VIDEO::VideoColorRenderRequest& left,
                               const KODI::VIDEO::VideoColorRenderRequest& right)
{
  const auto sameDynamic = [](const KODI::VIDEO::OwnedDynamicMetadata& a,
                              const KODI::VIDEO::OwnedDynamicMetadata& b)
  {
    return a.status == b.status && a.role == b.role && a.sideDataPresent == b.sideDataPresent &&
           a.payload == b.payload;
  };
  const auto& a = left.source;
  const auto& b = right.source;
  const auto& ra = a.dolbyVisionReshape;
  const auto& rb = b.dolbyVisionReshape;
  const auto& la = a.dolbyVisionLuminance;
  const auto& lb = b.dolbyVisionLuminance;
  return a.classification == b.classification &&
         sameDynamic(a.dynamicMetadata.dolbyVisionRpu, b.dynamicMetadata.dolbyVisionRpu) &&
         sameDynamic(a.dynamicMetadata.hdr10Plus, b.dynamicMetadata.hdr10Plus) &&
         ra.status == rb.status && ra.baseLayerBitDepth == rb.baseLayerBitDepth &&
         ra.enhancementLayerBitDepth == rb.enhancementLayerBitDepth &&
         ra.outputBitDepth == rb.outputBitDepth &&
         ra.coefficientLog2Denominator == rb.coefficientLog2Denominator &&
         ra.mappingColorSpace == rb.mappingColorSpace &&
         ra.mappingChromaFormat == rb.mappingChromaFormat &&
         ra.horizontalPartitions == rb.horizontalPartitions &&
         ra.verticalPartitions == rb.verticalPartitions &&
         ra.residualDisabled == rb.residualDisabled &&
         ra.nonlinearOffsets == rb.nonlinearOffsets && ra.nonlinearMatrix == rb.nonlinearMatrix &&
         ra.linearMatrix == rb.linearMatrix && ra.components == rb.components &&
         ra.hasNlq == rb.hasNlq && ra.nlqPivots == rb.nlqPivots && ra.nlq == rb.nlq &&
         la.present == lb.present && la.sourceMinimumPq == lb.sourceMinimumPq &&
         la.sourceMaximumPq == lb.sourceMaximumPq && la.maximumPqY == lb.maximumPqY &&
         la.averagePqY == lb.averagePqY;
}

} // namespace

namespace KODI::RENDERING::VULKAN
{
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

VulkanLibplaceboProducerBundleResult VulkanLibplaceboProducerBundle::Create(
    const VulkanLibplaceboProducerBundleRequest& request)
{
  VulkanLibplaceboProducerBundleResult result;
  if (request.device == nullptr || request.targetPoolCapacity == 0 || request.completionCapacity == 0)
  {
    result.diagnostic = "Vulkan producer bundle requires a device and nonzero capacities";
    return result;
  }

  auto bundle = std::unique_ptr<VulkanLibplaceboProducerBundle>(new VulkanLibplaceboProducerBundle);
  bundle->m_request = request;
  auto backend = CreateVulkanLibplaceboBackend(*request.device, request.backendApi);
  if (!backend.Succeeded())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = backend.diagnostic;
    return result;
  }
  bundle->m_backend = std::move(backend.backend);
  bundle->m_executionDomain = {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
                               request.device->ExecutionContext().contextGeneration};
  if (!bundle->m_backend->BindExecutionDomain(bundle->m_executionDomain))
  {
    result.status = VulkanLibplaceboProducerBundleStatus::BACKEND_FAILED;
    result.diagnostic = "Vulkan backend execution domain rejected";
    return result;
  }

  VulkanCompletionAuthority* completion = request.completion;
  if (completion == nullptr)
  {
    bundle->m_ownedCompletion = std::make_unique<VulkanCompletionAuthority>(
        request.device->Get(), request.device->QueueAuthority(), request.device->ExecutionContext(),
        VulkanQueueCoordinate{request.device->GraphicsFamily(), 0},
        request.device->TimelineSemaphoreMaxValueDifference(), request.completionApi);
    if (bundle->m_ownedCompletion->Initialize() != VulkanCompletionCreateStatus::SUCCESS)
    {
      result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
      result.diagnostic = "Vulkan completion authority initialization failed";
      return result;
    }
    completion = bundle->m_ownedCompletion.get();
  }
  if (completion->ExecutionContext() != request.device->ExecutionContext())
  {
    result.status = VulkanLibplaceboProducerBundleStatus::COMPLETION_FAILED;
    result.diagnostic = "Vulkan completion authority execution identity mismatch";
    return result;
  }
  bundle->m_completionProvider = std::make_unique<VulkanLibplaceboCompletionProvider>(
      bundle->m_backend->Gpu(), *completion, request.device->ExecutionContext(),
      bundle->m_executionDomain, request.completionCapacity, request.completionProviderApi);
  bundle->m_targetRealizer = std::make_unique<CVulkanLibplaceboRenderTargetProvider>(
      *request.device, request.targetApi);
  // targetPoolCapacity is the producer's frame capacity: one renderer slot per in-flight frame,
  // and RenderManager sizes its queue from it (PresentationBufferCapacity()). A Bob frame
  // publishes one output per field from that single slot, each in its own target retained until
  // the frame is released, so a full queue needs two targets per frame. The pool creates targets
  // on demand, so progressive content still allocates only what it uses.
  constexpr uint32_t maxOutputsPerFrame = 2;
  bundle->m_targetPool =
      std::make_unique<CLibplaceboIsolatedTargetPool>(request.targetPoolCapacity * maxOutputsPerFrame);
  bundle->m_slots = std::make_unique<CLibplaceboRendererSlots>(request.targetPoolCapacity);
  bundle->m_retainedJoinedOutputs.resize(request.targetPoolCapacity);
  bundle->m_executor = std::make_unique<CLibplaceboRenderExecutor>();
  result.status = VulkanLibplaceboProducerBundleStatus::SUCCESS;
  result.bundle = std::move(bundle);
  return result;
}

bool VulkanLibplaceboProducerBundle::PrepareTarget(const RendererSlotHandle& slot,
                                                   const VideoPictureIdentity& source,
                                                   RendererFieldRealizationIdentity field,
                                                   const RendererWorkIdentity& work,
                                                   uint32_t width,
                                                   uint32_t height)
{
  if (!m_backend || !m_targetRealizer || !m_targetPool || !m_completionProvider || !m_slots ||
      !m_executor || m_execution || m_work || m_joinedTarget || m_joinedReady || !work.IsValid())
    return false;
  const auto snapshot = m_backend->Snapshot();
  if (m_core && m_coreRuntimeGeneration != m_runtimeGeneration)
  {
    m_core.reset();
    m_coreRuntimeGeneration = 0;
  }
  if (m_core && !m_core->IsExactFor(snapshot))
    return false;
  const auto reservation = m_targetPool->Reserve(
      slot, source, field, [&]()
      {
        return m_targetRealizer
            ->Create(snapshot, {snapshot.executionContext, width, height,
                                LibplaceboRenderTargetFormat::FLOAT_RGBA_16})
            .target;
      });
  if (!reservation.IsAccepted() || !m_targetPool->Commit(reservation, work))
    return false;
  auto* target = m_targetPool->Find(work);
  auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target) : nullptr;
  auto* authority = m_completionProvider->Authority();
  if (!target || !physical || !authority)
    return false;
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      target->Descriptor().identity.targetGeneration, m_request.executionApi);
  if (!m_execution->Initialize())
    return false;
  const bool createRenderer = !m_core;
  if (createRenderer)
    m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  else
    m_core->SetExecutionApi(m_execution->Api());
  if (!m_core->Initialize(snapshot))
    return false;
  if (createRenderer)
    m_coreRuntimeGeneration = m_runtimeGeneration;
  m_work = work;
  return true;
}

std::optional<VulkanGpuCompletionDependency>
VulkanLibplaceboProducerBundle::ObservePendingRenderCompletion() const noexcept
{
  return m_work && m_completionProvider
             ? m_completionProvider->ObservePendingRenderCompletion(*m_work)
             : std::nullopt;
}

bool VulkanLibplaceboProducerBundle::CanDeferPendingRenderReconciliation() const noexcept
{
  // Preserve the normal error, revoked-target reclamation and incomplete
  // producer paths. Only a healthy, exact, sole render reservation can defer.
  if (!m_work || !m_source || !m_backend || !m_completionProvider || !m_slots ||
      !m_targetPool || !m_executor || m_renderFailed || m_revokedCompletedWork)
    return false;
  const auto snapshot = m_backend->Snapshot();
  return snapshot.IsReady() && m_completionProvider->IsSoleRenderCompletionPending(
                                   *m_work, snapshot.executionContext, snapshot.executionDomain);
}

bool VulkanLibplaceboProducerBundle::ShouldRecordInvalidRequest(
    const InvalidRequestDiagnosticKey& key) noexcept
{
  std::lock_guard lock{m_invalidRequestDiagnosticMutex};
  if (m_lastInvalidRequestDiagnostic && *m_lastInvalidRequestDiagnostic == key)
    return false;
  m_lastInvalidRequestDiagnostic = key;
  return true;
}

void VulkanLibplaceboProducerBundle::RecordInvalidRequest(
    const VideoPicture& picture,
    const QualifiedVideoExecution& execution,
    const VideoColorRenderRequest& color,
    uint64_t runtimeGeneration,
    const char* predicate,
    uint16_t boundary,
    uint16_t innerResult,
    const LibplaceboImportedResourceLayout* imported,
    const LibplaceboRenderTargetResource* target)
{
  const auto* const ticket = execution.contributors.presentationWorkTicket
                                 ? &*execution.contributors.presentationWorkTicket
                                 : nullptr;
  const auto* const handle = execution.Handle();
  const auto targetGeneration =
      target ? target->Descriptor().identity.targetGeneration : uint64_t{0};
  const std::string_view predicateView = predicate ? predicate : "UNSPECIFIED_INVALID_REQUEST";
  InvalidRequestDiagnosticKey key{picture.identity.epoch,
                                  picture.identity.sequence,
                                  picture.identity.timelineGeneration,
                                  execution.RendererExecutionGeneration(),
                                  runtimeGeneration,
                                  ticket ? ticket->identity.authorityGeneration : 0,
                                  ticket ? ticket->identity.value : 0,
                                  handle ? static_cast<uint64_t>(handle->index) : 0,
                                  handle ? handle->generation : 0,
                                  targetGeneration,
                                  static_cast<uint64_t>(color.processing.path),
                                  static_cast<uint64_t>(color.processing.dolbyVisionReshape),
                                  static_cast<uint64_t>(color.desiredOutput.encoding),
                                  static_cast<uint64_t>(color.desiredOutput.mode),
                                  boundary,
                                  predicateView};
  if (!ShouldRecordInvalidRequest(key))
    return;

  const uint64_t predicateCode = PredicateCode(predicateView);
  const std::array<uint64_t, 12> facts{
      picture.identity.epoch,
      picture.identity.sequence,
      picture.identity.timelineGeneration,
      execution.RendererExecutionGeneration(),
      runtimeGeneration,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      handle ? static_cast<uint64_t>(handle->index) : 0,
      handle ? handle->generation : 0,
      targetGeneration,
      (static_cast<uint64_t>(boundary) << 32) | predicateCode,
      innerResult};
  KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::VIDEO_RENDERER,
                                 KODI::UTILS::FlightEvent::REJECT, innerResult, boundary, facts);

  const auto& source = picture.sourceColorState;
  const auto& layout = source.layout;
  const auto& crop = color.visibleCrop;
  const auto& output = color.desiredOutput;
  const auto targetContextGeneration =
      target ? target->Descriptor().identity.executionContext.contextGeneration : 0;
  const auto targetBackend = target
                                 ? static_cast<int>(target->Descriptor().identity.executionContext.backendType)
                                 : -1;
  const auto targetPhysicalDevice =
      target ? target->Descriptor().identity.executionContext.physicalDevice.value : 0;
  CLog::Log(
      LOGINFO,
      "VULKAN-INVALID-REQUEST function={} predicate={} boundary={} source={}:{}:{} "
      "rendererGeneration={} runtimeGeneration={} ticketPresent={} ticketAuthority={} ticketValue={} "
      "slot={} slotGeneration={} route={} reshape={} decoded={}x{} coded={}x{} visible={}x{} "
      "sourceCrop={},{},{},{} authorizedCrop={},{},{},{} importedPresent={} imported={}x{} "
      "importedKind={} importedPlanes={} planes=({}x{},{}x{},{}x{},{}x{}) "
      "sourceEncoding=primaries:{},transfer:{},matrix:{},range:{} output=encoding:{},mode:{},"
      "targetMode:{} targetAllocated={} targetIdentity=backend:{},device:{},context:{},generation:{} "
      "targetSize={}x{} innerResult={}({}) graphResult={}({}) "
      "rendererSubmission=BACKEND_ERROR predicateCode={}",
      InvalidRequestFunction(boundary), predicateView, boundary, picture.identity.epoch,
      picture.identity.sequence,
      picture.identity.timelineGeneration, execution.RendererExecutionGeneration(), runtimeGeneration,
      ticket != nullptr, ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0, handle ? handle->index : -1,
      handle ? handle->generation : 0, static_cast<int>(color.processing.path),
      static_cast<int>(color.processing.dolbyVisionReshape), layout.decodedWidth,
      layout.decodedHeight, layout.codedWidth, layout.codedHeight, layout.visibleWidth,
      layout.visibleHeight, layout.cropLeft, layout.cropTop, layout.cropRight, layout.cropBottom,
      crop.left, crop.top, crop.right, crop.bottom, imported != nullptr,
      imported ? imported->decodedWidth : 0, imported ? imported->decodedHeight : 0,
      imported ? static_cast<int>(imported->sourceLayoutKind) : -1,
      imported ? imported->planes.size() : 0, PlaneWidth(imported, 0), PlaneHeight(imported, 0),
      PlaneWidth(imported, 1), PlaneHeight(imported, 1), PlaneWidth(imported, 2),
      PlaneHeight(imported, 2), PlaneWidth(imported, 3), PlaneHeight(imported, 3),
      static_cast<int>(source.encoding.primaries), static_cast<int>(source.encoding.transfer),
      static_cast<int>(source.encoding.matrix), static_cast<int>(source.encoding.range),
      static_cast<int>(output.encoding), static_cast<int>(output.mode),
      static_cast<int>(output.renderTarget.mode), target != nullptr, targetBackend,
      targetPhysicalDevice, targetContextGeneration, targetGeneration,
      target ? target->Descriptor().width : 0, target ? target->Descriptor().height : 0,
      innerResult, OperationStatusName(static_cast<LibplaceboOperationStatus>(innerResult)),
      innerResult, OperationStatusName(static_cast<LibplaceboOperationStatus>(innerResult)),
      predicateCode);
}

LibplaceboRenderResult VulkanLibplaceboProducerBundle::ExecuteProduction(
    const VideoPicture& picture,
    const QualifiedVideoExecution& execution,
    RendererFieldRealizationIdentity field,
    const VideoColorRenderRequest& color,
    ILibplaceboFrameImporter& importer,
    uint32_t width,
    uint32_t height,
    uint64_t runtimeGeneration,
    ILibplaceboFrameImporter* secondaryImporter,
    CLibplaceboResourcePreparationOwner* preparationOwner,
    VulkanJoinedProducerDestination* joined)
{
  const auto* const ticket = execution.contributors.presentationWorkTicket
                                 ? &*execution.contributors.presentationWorkTicket
                                 : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      picture.identity.epoch,
      picture.identity.sequence,
      picture.identity.timelineGeneration,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      execution.Handle() ? static_cast<uint64_t>(execution.Handle()->index) : 0,
      execution.Handle() ? execution.Handle()->generation : 0,
      execution.RendererExecutionGeneration(),
      runtimeGeneration,
      m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
      0,
      0};
  const auto invalid = [](LibplaceboOperationStatus status)
  { return LibplaceboRenderResult{{}, status, std::nullopt}; };
  const char* guardFailure = nullptr;
  if (!m_backend)
    guardFailure = "BACKEND_MISSING";
  else if (!m_targetRealizer)
    guardFailure = "TARGET_REALIZER_MISSING";
  else if (!m_targetPool)
    guardFailure = "TARGET_POOL_MISSING";
  else if (!m_completionProvider)
    guardFailure = "COMPLETION_PROVIDER_MISSING";
  else if (!m_slots)
    guardFailure = "SLOTS_MISSING";
  else if (!m_executor)
    guardFailure = "EXECUTOR_MISSING";
  else if (m_execution)
    guardFailure = "EXECUTION_ALREADY_ACTIVE";
  else if (m_joinedTarget || m_joinedReady)
    guardFailure = "JOINED_OUTPUT_ALREADY_ACTIVE";
  else if (m_work)
    guardFailure = "WORK_ALREADY_ACTIVE";
  else if (m_targetReservation)
    guardFailure = "TARGET_RESERVATION_ALREADY_ACTIVE";
  else if (!picture.identity.IsPresentationAdmissible())
    guardFailure = "PICTURE_IDENTITY_INVALID";
  else if (!execution.IsGenerationQualified())
    guardFailure = "EXECUTION_NOT_GENERATION_QUALIFIED";
  else if (execution.Identity() == nullptr)
    guardFailure = "EXECUTION_IDENTITY_MISSING";
  else if (execution.Handle() == nullptr)
    guardFailure = "EXECUTION_HANDLE_MISSING";
  else if (picture.identity.epoch != execution.Identity()->epoch ||
           picture.identity.sequence != execution.Identity()->sequence ||
           picture.identity.timelineGeneration != execution.Identity()->timelineGeneration)
    guardFailure = "IDENTITY_MISMATCH";
  else if (execution.contributors.presentationWorkTicket &&
           (!execution.contributors.presentationWorkTicket->IsValid() ||
            execution.contributors.presentationWorkTicket->source != picture.identity ||
            execution.contributors.presentationWorkTicket->handle != *execution.Handle() ||
            execution.contributors.presentationWorkTicket->rendererExecutionGeneration !=
                execution.RendererExecutionGeneration()))
    guardFailure = "WORK_TICKET_MISMATCH";
  else if (!field.IsValid())
    guardFailure = "FIELD_REALIZATION_INVALID";
  else if (width == 0)
    guardFailure = "WIDTH_ZERO";
  else if (height == 0)
    guardFailure = "HEIGHT_ZERO";

  if (guardFailure != nullptr)
  {
    RecordInvalidRequest(picture, execution, color, runtimeGeneration, guardFailure,
                         static_cast<uint16_t>(
                             KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD),
                         static_cast<uint16_t>(LibplaceboOperationStatus::INVALID_REQUEST), nullptr,
                         nullptr);
    auto result = invalid(LibplaceboOperationStatus::INVALID_REQUEST);
    result.rejectionPredicate = guardFailure;
    result.rejectionBoundary = static_cast<uint16_t>(
        KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD);
    return result;
  }

  // A Vulkan Bob output is one exact operation derived from the same decoded
  // source picture. Carry that central qualification and its selected sample
  // into RendererWorkIdentity before target reservation; never infer parity
  // or timing from Vulkan-specific facts here.
  if (field.pass == RendererFieldPass::FIELD0 || field.pass == RendererFieldPass::FIELD1)
  {
    const uint8_t ordinal = field.pass == RendererFieldPass::FIELD0 ? 0 : 1;
    const auto operation = MakeVideoFieldOutputOperationIdentity(
        color.fieldRequirement, picture.identity, execution.RendererExecutionGeneration(),
        runtimeGeneration, ordinal);
    if (!operation ||
        field.field != (operation->sample.IsTopField() ? RendererFieldSelection::TOP
                                                       : RendererFieldSelection::BOTTOM) ||
        (field.outputOperation && *field.outputOperation != *operation))
    {
      RecordInvalidRequest(picture, execution, color, runtimeGeneration,
                           "FIELD_OUTPUT_OPERATION_NOT_QUALIFIED",
                           static_cast<uint16_t>(
                               KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD),
                           static_cast<uint16_t>(LibplaceboOperationStatus::INVALID_REQUEST), nullptr,
                           nullptr);
      auto result = invalid(LibplaceboOperationStatus::INVALID_REQUEST);
      result.rejectionPredicate = "FIELD_OUTPUT_OPERATION_NOT_QUALIFIED";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD);
      return result;
    }
    field.outputOperation = *operation;
  }
  else if (field.outputOperation)
  {
    auto result = invalid(LibplaceboOperationStatus::INVALID_REQUEST);
    result.rejectionPredicate = "FRAME_ROUTE_CARRIES_FIELD_OUTPUT_OPERATION";
    result.rejectionBoundary = static_cast<uint16_t>(
        KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD);
    return result;
  }

  // Only an explicit owner-supplied destination can bypass the ordinary target allocation.
  // The runtime selection owner establishes full-canvas presentation geometry before
  // supplying the destination. SDR scaling happens in the same libplacebo render.
  LibplaceboRenderTargetFormat joinedFormat{LibplaceboRenderTargetFormat::NONE};
  pl_color_transfer joinedTransfer{PL_COLOR_TRC_UNKNOWN};
  LinearSignalEnvelope joinedGuiEnvelope;
  VkFormat joinedNativeFormat{VK_FORMAT_UNDEFINED};
  float joinedGuiWhite{};
  VulkanJoinedProducerOutputBinding joinedBinding;
  uint64_t joinedTargetGeneration{};
  std::optional<VideoPresentationDirectOutputIdentity> joinedDirectIdentity;
  pl_tex joinedWsiTexture{};
  if (joined)
  {
    const auto output = joined->output ? joined->output->ObserveExternalWriteTarget() : std::nullopt;
    const auto* wsi = joined->direct;
    bool wsiQualified = false;
    if (wsi && ticket && !joined->output && !joined->outputHandle.IsValid() && !joined->retiredOutput &&
        wsi->owner.IsReady() && wsi->owner.Swapchain() == &wsi->swapchain &&
        wsi->owner.Lifecycle() == &wsi->lifecycle &&
        wsi->owner.Identity().surface == ticket->presentationTargetIdentity.surface &&
        wsi->owner.Identity().drawable == ticket->presentationTargetIdentity.drawable &&
        wsi->owner.Identity().presentationGeneration == ticket->presentationTargetGeneration &&
        wsi->owner.Identity().swapchainGeneration == joined->binding.realizationGeneration &&
        wsi->owner.Identity().executionContext == m_backend->ExecutionContext() &&
        m_completionProvider->Authority())
    {
      const auto& native = wsi->target;
      const auto* record = wsi->lifecycle.Record(native.acquired.index);
      VkFormat format{};
      VkImageUsageFlags usage{};
      joinedWsiTexture = m_backend->RegisterDirectImage(wsi->swapchain, wsi->lifecycle, native,
                                                       *m_completionProvider->Authority());
      wsiQualified = joinedWsiTexture && record && !record->directProducerStarted &&
          wsi->lifecycle.MatchesDirectWriteTarget(wsi->swapchain, native,
              *m_completionProvider->Authority(), wsi->target.ownershipReturn) &&
          (native.format == VK_FORMAT_R16G16B16A16_SFLOAT ||
           native.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) &&
          native.usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE &&
          IsLibplaceboRenderTargetTextureCompatible(
              native.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32
                  ? LibplaceboRenderTargetFormat::UNORM_A2B10G10R10
                  : LibplaceboRenderTargetFormat::FLOAT_RGBA_16, joinedWsiTexture) &&
          pl_vulkan_unwrap(m_backend->Gpu(), joinedWsiTexture, &format, &usage) == native.image &&
          format == native.format && usage == native.usage &&
          joinedWsiTexture->params.w == static_cast<int>(native.extent.width) &&
          joinedWsiTexture->params.h == static_cast<int>(native.extent.height);
    }
    const VkFormat destinationFormat = output ? output->target.format :
        wsiQualified ? wsi->target.format : VK_FORMAT_UNDEFINED;
    const auto destinationExtent = output ? output->target.extent :
        wsiQualified ? wsi->target.extent : VkExtent2D{};
    // SDR, linear HDR and packed PQ require their exact physical signal. A
    // renderable image alone does not authorize a different colour contract.
    const auto& destinationTransform = joined->binding.transform;
    const bool wsiSignalMatches = wsi &&
        ((wsi->swapchain.PresentationContract().signal == VulkanWaylandPresentationSignal::SDR_LINEAR &&
          destinationTransform.surfaceEncoding == OutputSurfaceEncoding::SDR &&
          destinationTransform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR) ||
         (wsi->swapchain.PresentationContract().signal == VulkanWaylandPresentationSignal::HDR_LINEAR &&
          destinationTransform.surfaceEncoding == OutputSurfaceEncoding::PQ &&
          destinationTransform.IsLinearHdr() && destinationTransform.nativePqPolicy.has_value()) ||
         (wsi->swapchain.PresentationContract().signal == VulkanWaylandPresentationSignal::PQ &&
          wsi->swapchain.PresentationContract().IsDirectHdrStorage(
              wsi->swapchain.Format(), wsi->swapchain.ColorSpace()) &&
          destinationTransform.surfaceEncoding == OutputSurfaceEncoding::PQ &&
          !destinationTransform.IsLinearHdr() && destinationTransform.nativePqPolicy.has_value()));
    const bool destinationQualified = !wsi ? output && output->target.handle == joined->outputHandle &&
        output->target.handle.executionContext == m_backend->ExecutionContext() :
        wsiQualified && wsi->target.executionContext == m_backend->ExecutionContext() &&
        wsiSignalMatches;
    const auto gui = joined->gui.View();
    const auto& layout = color.source.layout;
    const bool pq = color.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
    const bool sdr = color.desiredOutput.encoding == OutputEncoding::SDR_BT709;
    if (destinationQualified && pq && joined->binding.transform.MatchesHdrOutputFormat(destinationFormat))
    {
      // The runtime's physical storage selects the destination transfer. Native linear FP16
      // is the absolute PQ signal stored linearly; the composition hook applies its scale.
      if (joined->binding.transform.IsLinearHdr())
      {
        joinedFormat = LibplaceboRenderTargetFormat::FLOAT_RGBA_16;
        joinedTransfer = PL_COLOR_TRC_LINEAR;
      }
      else
      {
        joinedFormat = LibplaceboRenderTargetFormat::UNORM_A2B10G10R10;
        joinedTransfer = PL_COLOR_TRC_PQ;
      }
    }
    else if (destinationQualified && sdr && joined->binding.transform.MatchesSdrOutputFormat(destinationFormat))
    {
      if (joined->binding.transform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)
      {
        joinedFormat = LibplaceboRenderTargetFormat::FLOAT_RGBA_16;
        joinedTransfer = PL_COLOR_TRC_LINEAR;
      }
      else
      {
        joinedFormat = destinationFormat == VK_FORMAT_B8G8R8A8_UNORM
                           ? LibplaceboRenderTargetFormat::UNORM_BGRA_8
                           : LibplaceboRenderTargetFormat::UNORM_RGBA_8;
        joinedTransfer = PL_COLOR_TRC_BT_1886;
      }
    }
    const auto context = m_backend->ExecutionContext();
    const auto& transform = joined->binding.transform;
    const auto& targetColor = color.desiredOutput.renderTarget;
    const bool nativePq = pq && transform.nativePqPolicy.has_value();
    // A native PQ transform describes the packed signal, not the luminance
    // adaptation of an individual video frame. The generation-qualified process
    // request retains those luminance facts; do not fabricate them on the transform.
    const bool nativePqRequest = nativePq && execution.ProcessRequest() && ticket &&
        IsJoinedNativePqProcessingAdmitted(color) &&
        color.rendererGeneration == ticket->rendererPolicyGeneration &&
        color.displayGeneration == ticket->displayPolicyGeneration &&
        color.settingsGeneration == ticket->settingsPolicyGeneration;
    const bool luminanceMatches = nativePq ? nativePqRequest :
        (transform.minimumLuminanceNits == targetColor.minimumLuminanceNits &&
         transform.peakLuminanceNits == targetColor.peakLuminanceNits &&
         transform.luminanceSource == targetColor.luminanceSource);
    const bool transformMatches = joined->binding.IsValid() &&
        transform.inputExecutionContext == context && transform.range == OutputColorRange::FULL &&
        transform.inputExtent.width == transform.outputWidth &&
        transform.inputExtent.height == transform.outputHeight &&
        transform.encoding == color.desiredOutput.encoding &&
        luminanceMatches &&
        (pq ? transform.surfaceEncoding == OutputSurfaceEncoding::PQ &&
                  transform.primaries == OutputColorPrimaries::BT2020 &&
                  transform.transfer == OutputColorTransfer::PQ && destinationQualified &&
                  transform.MatchesHdrOutputFormat(destinationFormat) &&
                  transform.inputMode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
            : sdr && transform.surfaceEncoding == OutputSurfaceEncoding::SDR &&
                  transform.primaries == OutputColorPrimaries::BT709 &&
                  transform.transfer == OutputColorTransfer::SDR && destinationQualified &&
                  transform.MatchesSdrOutputFormat(destinationFormat) &&
                  transform.inputMode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709);
    const bool policyMatches = ticket &&
        (nativePq ? nativePqRequest &&
             *transform.nativePqPolicy == OutputPolicyGenerationIdentity{
                 ticket->outputPolicyAuthorityIdentity, ticket->outputPolicyGeneration} &&
             joined->activeTarget && joined->activeTarget->IsValid() &&
             *joined->activeTarget == PresentationTargetUseCorrelation{
                 {ticket->presentationTargetGeneration}, ticket->presentationTargetIdentity} &&
             joined->activeTarget->targetIdentity.output == PresentationTargetOutputProjection{
                 transform.surfaceEncoding, transform.primaries, transform.transfer,
                 transform.range, transform.encoding}
         : transform.videoProvenance
             ? transform.videoProvenance->policyRendererGeneration == ticket->rendererPolicyGeneration &&
                   transform.videoProvenance->policyDisplayGeneration == ticket->displayPolicyGeneration &&
                   transform.videoProvenance->policySettingsGeneration == ticket->settingsPolicyGeneration &&
                   transform.videoProvenance->executionContextGeneration == ticket->executionContextGeneration
             : transform.nativeSdrVideoPreparation &&
                   transform.nativeSdrVideoPreparation->MatchesJoinedSource(
                       ticket->source,
                       {ticket->outputPolicyAuthorityIdentity, ticket->outputPolicyGeneration},
                       {{ticket->presentationTargetGeneration}, ticket->presentationTargetIdentity},
                       joined->activeTarget));
    const auto* direct = execution.DirectAuthorization();
    if ((!execution.ProcessRequest() && !direct) ||
        (direct && (!sdr || direct->execution != ColorExecutionDisposition::DIRECT ||
                    direct->source.classification != VideoSourceClassification::SDR ||
                    !direct->processing.pictureAdjustment.IsNeutral())) ||
        !ticket || !joined->ticket.IsValid() ||
        *ticket != joined->ticket || ticket->runtimeGeneration != runtimeGeneration ||
        ticket->executionContextGeneration != context.contextGeneration ||
        !transformMatches || !policyMatches || !color.outputEnvironment ||
        !color.outputEnvironment->HasAuthoritativeGuiFacts() ||
        !color.outputEnvironment->IsValidForDisplay(color.displayGeneration) ||
        color.outputEnvironment->range != std::optional{OutputColorRange::FULL} ||
        color.outputEnvironment->guiReferenceWhiteNits != std::optional{transform.sdrReferenceWhiteNits} ||
        (joined->videoRectangle &&
         ((joinedFormat != LibplaceboRenderTargetFormat::FLOAT_RGBA_16 &&
           joinedFormat != LibplaceboRenderTargetFormat::UNORM_A2B10G10R10) ||
          !IsLibplaceboPartialCanvasRectangleValid(*joined->videoRectangle,
                                                   transform.outputWidth, transform.outputHeight))) ||
        joinedFormat == LibplaceboRenderTargetFormat::NONE || !destinationQualified ||
        destinationExtent.width != transform.outputWidth ||
        destinationExtent.height != transform.outputHeight ||
        !gui.IsValid() || !gui.PremultipliedAlpha() ||
        !joined->guiContent.IsValid() || gui.Identity() != joined->guiContent.target ||
        gui.Identity().executionContext != context ||
        gui.ContentGeneration() != joined->guiContent.contentGeneration ||
        gui.ImageGeneration() != joined->guiContent.imageGeneration ||
        gui.Extent().width != transform.outputWidth ||
        gui.Extent().height != transform.outputHeight ||
        joined->guiPool.CurrentContentIdentity() != std::optional{joined->guiContent} ||
        joined->rowOrder == LibplaceboGuiRowOrder::UNKNOWN ||
        color.scanMode != SourceScanMode::PROGRESSIVE ||
        field.field != RendererFieldSelection::FULL || field.pass != RendererFieldPass::FRAME ||
        layout.visibleWidth != width || layout.visibleHeight != height ||
        layout.cropLeft || layout.cropTop || layout.cropRight || layout.cropBottom ||
        color.desiredOutput.renderTarget.mode !=
            VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
          "VULKAN-G3-DESTINATION rejected=true nativePq={} nativeRequest={} transform={} "
          "policy={} luminance={} activeTarget={} format={} gui={} environment={}",
          nativePq, nativePqRequest, transformMatches, policyMatches, luminanceMatches,
          joined->activeTarget.has_value(), static_cast<int>(joinedFormat), gui.IsValid(),
          color.outputEnvironment.has_value());
      auto rejected = invalid(LibplaceboOperationStatus::UNSUPPORTED);
      rejected.rejectionPredicate = "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED";
      return rejected;
    }
    joinedGuiEnvelope = gui.SignalEnvelope();
    joinedNativeFormat = destinationFormat;
    joinedTargetGeneration = wsi ? wsi->target.acquired.imageGeneration : joined->outputHandle.targetGeneration;
    if (wsi)
    {
      const auto& a = wsi->target.acquired;
      joinedDirectIdentity = VideoPresentationDirectOutputIdentity{wsi->swapchain.SurfaceGeneration(),
          a.swapchainGeneration, a.index, a.imageGeneration, a.acquireSerial};
    }
    joinedGuiWhite = *color.outputEnvironment->guiReferenceWhiteNits;
    joinedBinding = joined->binding;
  }

  m_runtimeGeneration = runtimeGeneration;

  const auto snapshot = m_backend->Snapshot();
  if (m_core && m_coreRuntimeGeneration != runtimeGeneration)
  {
    // The admission guards prove the preceding transaction was reconciled.
    // Do not carry renderer-owned caches across runtime owners, even when
    // those owners happen to borrow the same Vulkan device.
    m_core.reset();
    m_coreRuntimeGeneration = 0;
  }
  if (m_core && !m_core->IsExactFor(snapshot))
    return invalid(LibplaceboOperationStatus::STALE_CONTEXT);

  PresentationResourceSet resources =
      PresentationResourceSet::SinglePrimary(picture.identity, *execution.Handle());
  std::optional<QualifiedLayeredPresentationResources> layeredResources;
  const bool mandatoryFel = execution.resources.auxiliary.requirement ==
                            QualifiedVideoResourceRequirement::REQUIRED;
  if (mandatoryFel)
  {
    const auto* const request = execution.ProcessRequest();
    auto sourceInputs = QualifiedLayeredSourceInputs::Create(
        picture, picture.identity.timelineGeneration);
    const bool exactContributors =
        request && IsS084DolbyVisionFelProcessingAdmitted(*request) &&
        secondaryImporter != nullptr &&
        importer.Kind() == ResolveLibplaceboPrimaryFrameRoute(
                               picture.sourceColorState.layout.kind,
                               picture.vulkanDecodedPicture != nullptr)
                               .value_or(LibplaceboFrameImporterKind::UNKNOWN) &&
        sourceInputs.IsCreated() && sourceInputs.inputs &&
        sourceInputs.inputs->HasEnhancement() && sourceInputs.inputs->EnhancementIdentity() &&
        sourceInputs.inputs->EnhancementDecoderEpoch() != 0 &&
        execution.contributors.primary == sourceInputs.inputs->PrimaryIdentity() &&
        execution.contributors.enhancement &&
        execution.contributors.enhancement->identity ==
            *sourceInputs.inputs->EnhancementIdentity() &&
        execution.contributors.enhancement->decoderEpoch ==
            sourceInputs.inputs->EnhancementDecoderEpoch() &&
        picture.enhancementContributor &&
        picture.enhancementContributor == sourceInputs.inputs->EnhancementImportOwner();
    if (!exactContributors)
    {
      auto result = invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
      result.rejectionPredicate = "FEL_EXACT_CONTRIBUTOR_SET_UNAVAILABLE";
      return result;
    }

    // P2: Observe only the exact FEL primary/enhancement/RPU contributor set,
    // before either decoded owner can be consumed by the importer. The capture
    // is one-shot and performs no pixel reads; without an armed request its
    // initial atomic guard makes this a no-op for normal playback.
    if (KODI::VIDEO::FelVideoCapture::GetInstance().ObserveQualifiedPicture(
            picture, execution, *request))
      CLog::Log(LOGINFO, "MEDIAINFO-O3A FEL picture-selected source={}:{}:{}",
                picture.identity.epoch, picture.identity.sequence,
                picture.identity.timelineGeneration);

    // Reuse the layered presentation lease already used by standalone
    // libplacebo. The lease identity is the exact decoded EL packet sequence
    // and its decoder epoch, distinct from the BL presentation/slot identity.
    const PresentationResourceLeaseIdentity enhancementLease{
        sourceInputs.inputs->EnhancementIdentity()->packetSequence,
        sourceInputs.inputs->EnhancementDecoderEpoch()};
    auto prepared = QualifiedLayeredPresentationResources::Create(
        std::move(*sourceInputs.inputs), picture.identity, *execution.Handle(), enhancementLease);
    if (!prepared.IsCreated() || !prepared.prepared)
    {
      auto result = invalid(LibplaceboOperationStatus::STALE_RESOURCE);
      result.rejectionPredicate = "FEL_LAYERED_RESOURCE_BINDING_INVALID";
      return result;
    }
    resources = prepared.prepared->Resources();
    layeredResources.emplace(std::move(*prepared.prepared));
  }
  const auto expectedImporterKind = ResolveLibplaceboPrimaryFrameRoute(
                                        picture.sourceColorState.layout.kind,
                                        picture.vulkanDecodedPicture != nullptr)
                                      .value_or(LibplaceboFrameImporterKind::UNKNOWN);
  if (!resources.IsStructurallyValid() ||
      (mandatoryFel != !resources.auxiliaryResources.empty()) ||
      importer.Kind() != expectedImporterKind)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO-SUBMIT stage=ROUTE_CHECK status=UNSUPPORTED_SOURCE_RESOURCE "
        "sourceLayout={} importerKind={} importerKindNumeric={} expectedKind={} "
        "expectedKindNumeric={} singlePrimary={}",
        static_cast<int>(picture.sourceColorState.layout.kind), ImporterKindName(importer.Kind()),
        static_cast<int>(importer.Kind()), ImporterKindName(expectedImporterKind),
        static_cast<int>(expectedImporterKind), resources.IsSinglePrimary());
    return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  }

  // A Bob successor field (FIELD1) is a second pass over the same decoded picture. The slot
  // that executed FIELD0 retains this frame's qualified execution and imported resource
  // (CLibplaceboRendererSlots::retainedExecution) precisely so another field can execute
  // "from the same imported resource without retaining or re-importing VideoPicture".
  // Execute it there: reserving a second slot and re-importing would make every Bob frame
  // occupy two slots, so a full RenderManager queue of first fields leaves no slot for any
  // second field and playback deadlocks.
  RendererSlotHandle retainedSlot;
  const auto retainedExecutionForField =
      m_slots->FindRetainedExecution(*execution.Handle(), snapshot.executionContext,
                                     &retainedSlot);
  // A FRAME pass whose handle already holds a retained execution under a different work ticket
  // is a RenderManager successor-ticket re-execution of the same picture (new processing
  // preferences only). It executes from the same retained slot and import, exactly like FIELD1.
  const auto* prior = retainedExecutionForField &&
                              retainedSlot.index < m_retainedJoinedOutputs.size() &&
                              m_retainedJoinedOutputs[retainedSlot.index] &&
                              m_retainedJoinedOutputs[retainedSlot.index]->work.slot == retainedSlot
                          ? &*m_retainedJoinedOutputs[retainedSlot.index] : nullptr;
  const bool sameJoinedTicket = prior && ticket && prior->ticket == *ticket;
  // A recovery re-renders from the frame's exact retained slot. For a layered (FEL) source that
  // slot owns the complete imported set: the BL primary and the exact EL lease. The retained set
  // must equal the freshly bound set; nothing is re-imported or re-staged.
  const auto retainedSlotSnapshot =
      retainedExecutionForField ? m_slots->Snapshot(retainedSlot) : std::nullopt;
  const bool retainedResourceSetExact =
      retainedSlotSnapshot && layeredResources.has_value() == mandatoryFel &&
      retainedSlotSnapshot->resources.primary == resources.primary &&
      retainedSlotSnapshot->resources.auxiliaryResources == resources.auxiliaryResources;
  bool sameTicketRecovery = false;
  if (joined && joined->retiredOutput && joined->heldDirectRecovery)
  {
    auto result = invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    result.rejectionPredicate = "JOINED_RECOVERY_KIND_AMBIGUOUS";
    return result;
  }
  if (joined && (joined->retiredOutput || joined->heldDirectRecovery))
  {
    // Observe only the original pool under the caller's existing owner boundary. A
    // different pool, still-live generation or stale receipt cannot permit another issue.
    const auto* owner = joined->output ? joined->output->Owner() : nullptr;
    const auto retired = owner && joined->retiredOutput
                             ? owner->ObserveSlot(joined->retiredOutput->slot) : std::nullopt;
    // The previous product of this exact ticket: a pool output now provably retired, or a
    // direct WSI write (no pool owner) whose receipt was transferred. A held direct recovery
    // writes a pool output only; it never issues a second WSI write.
    const bool priorRetired = joined->retiredOutput
        ? sameJoinedTicket && prior->receiptTransferred &&
              prior->output == *joined->retiredOutput && prior->owner == owner && retired &&
              retired->targetValid && retired->handle.poolGeneration == prior->output.poolGeneration &&
              retired->handle.executionContext == prior->output.executionContext &&
              retired->handle.imageGeneration == prior->output.imageGeneration &&
              retired->handle.slotGeneration > prior->output.slotGeneration &&
              retired->handle.targetGeneration > prior->output.targetGeneration
        : sameJoinedTicket && prior->receiptTransferred && !prior->owner &&
              !prior->output.IsValid() && owner && !joined->direct;
    sameTicketRecovery = priorRetired &&
        field.pass == RendererFieldPass::FRAME && retainedResourceSetExact &&
        retainedExecutionForField->contributors.presentationWorkTicket == std::optional{*ticket} &&
        retainedExecutionForField->contributors.enhancement.has_value() ==
            execution.contributors.enhancement.has_value() &&
        (!execution.contributors.enhancement ||
         (retainedExecutionForField->contributors.enhancement->identity ==
              execution.contributors.enhancement->identity &&
          retainedExecutionForField->contributors.enhancement->decoderEpoch ==
              execution.contributors.enhancement->decoderEpoch)) &&
        (execution.ProcessRequest()
             ? retainedExecutionForField->ProcessRequest() &&
                   HasSameFrameColorMetadata(*retainedExecutionForField->ProcessRequest(),
                                             *execution.ProcessRequest())
             : !retainedExecutionForField->ProcessRequest()) &&
        prior->work.resource == resources.primary;
    if (!sameTicketRecovery)
    {
      auto result = invalid(LibplaceboOperationStatus::STALE_RESOURCE);
      result.rejectionPredicate = joined->heldDirectRecovery ? "HELD_DIRECT_RECOVERY_NOT_EXACT"
                                                             : "JOINED_RECOVERY_RETIREMENT_NOT_EXACT";
      return result;
    }
  }
  if (sameJoinedTicket && !sameTicketRecovery)
  {
    auto result = invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    result.rejectionPredicate = "JOINED_RECOVERY_REQUIRES_EXACT_RETIRED_OUTPUT";
    return result;
  }
  const bool frameReexecutionFromRetainedSlot =
      field.pass == RendererFieldPass::FRAME && !layeredResources && !mandatoryFel &&
      retainedExecutionForField.has_value() &&
      retainedExecutionForField->contributors.presentationWorkTicket &&
      execution.contributors.presentationWorkTicket &&
      retainedExecutionForField->contributors.presentationWorkTicket->identity !=
          execution.contributors.presentationWorkTicket->identity;
  const bool successorFieldFromRetainedSlot =
      (field.pass == RendererFieldPass::FIELD1 && !layeredResources && !mandatoryFel &&
       retainedExecutionForField.has_value()) ||
      frameReexecutionFromRetainedSlot || sameTicketRecovery;

  // Register before importing or borrowing the source. This is metadata-only;
  // an unavailable exact GUI association is a pre-issue eligibility rejection,
  // not an attempted deferred source with no completion to reconcile.
  if (joined && !joined->guiPool.RegisterLibplaceboGuiImage(joined->gui, *m_backend))
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
        "VULKAN-G3-PRODUCER rejected=true ticket={} stage=GUI_REGISTRATION preIssue=true",
        ticket->identity.value);
    auto rejected = invalid(LibplaceboOperationStatus::UNSUPPORTED);
    rejected.rejectionPredicate = "JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED";
    return rejected;
  }
  RendererSlotAcquireResult staged;
  std::optional<LibplaceboImportedResourceLayout> importedLayoutSource;
  if (successorFieldFromRetainedSlot)
  {
    const auto retainedSnapshot = m_slots->Snapshot(retainedSlot);
    if (!retainedSnapshot ||
        retainedSnapshot->presentationIdentity.epoch != picture.identity.epoch ||
        retainedSnapshot->presentationIdentity.sequence != picture.identity.sequence ||
        retainedSnapshot->presentationIdentity.timelineGeneration !=
            picture.identity.timelineGeneration ||
        retainedSnapshot->resources.primary != resources.primary ||
        retainedSnapshot->resources.auxiliaryResources != resources.auxiliaryResources)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-VIDEO-SUBMIT stage=RETAINED_SLOT status=STALE_RESOURCE "
                                 "reason=RETAINED_SLOT_NOT_EXACT slot={}/{}",
                                 retainedSlot.index, retainedSlot.generation);
      return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    }
    // Read the exact imported layout under a temporary borrow; the executor acquires its own
    // lifetime borrow for GPU issue, exactly as the field-aware OpenGL renderer does.
    auto borrow = m_slots->AcquireImportedResourceBorrow(
        retainedSlot, picture.identity, resources.primary, snapshot.executionContext);
    if (!borrow.IsAccepted() || !borrow.borrow)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-VIDEO-SUBMIT stage=RETAINED_SLOT status=STALE_RESOURCE "
                                 "reason=IMPORTED_RESOURCE_BORROW borrowStatus={} slot={}/{}",
                                 static_cast<int>(borrow.status), retainedSlot.index,
                                 retainedSlot.generation);
      return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    }
    importedLayoutSource = borrow.borrow->Bundle().layout;
    staged = {RendererSlotAcquireStatus::ACCEPTED, retainedSlot};
    traceIdentity.slotIndex = staged.handle.index;
    traceIdentity.slotGeneration = staged.handle.generation;
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-SUBMIT stage=RETAINED_SLOT status=ACCEPTED pass={} "
                               "frame={}:{}:{} slot={}/{}",
                               sameTicketRecovery ? "JOINED_SAME_TICKET_RECOVERY" :
                                   frameReexecutionFromRetainedSlot ? "FRAME_REEXECUTION" : "FIELD1",
                               picture.identity.epoch, picture.identity.sequence,
                               picture.identity.timelineGeneration, staged.handle.index,
                               staged.handle.generation);
  }
  else
  {
    KODI::UTILS::FlightVideoSpan slotStageSpan{
        KODI::UTILS::FlightVideoStage::PRODUCER_SLOT_STAGE, traceIdentity};
    staged = layeredResources
                            ? m_slots->ReserveCurrentLayeredExecution(resources,
                                                                      snapshot.executionContext)
                            : m_slots->ReserveCurrentExecution(resources, snapshot.executionContext);
    if (!staged.IsAccepted())
    {
      // Every producer slot being in use is a capacity condition: a slot frees when its work
      // completes or its frame is released. Report it as RETRY_LATER so the caller retains the
      // operation (in particular a Bob second field, which is otherwise discarded) instead of
      // treating the source as stale.
      const bool capacity = staged.status == KODI::VIDEO::LIBPLACEBO::RendererSlotAcquireStatus::NO_FREE_SLOT;
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-VIDEO-SUBMIT stage=SLOT_RESERVATION status={} "
                                 "reservationStatus={}({})",
                                 capacity ? "RETRY_LATER" : "STALE_RESOURCE",
                                 AcquireStatusName(staged.status), static_cast<int>(staged.status));
      return invalid(capacity ? LibplaceboOperationStatus::RETRY_LATER
                              : LibplaceboOperationStatus::STALE_RESOURCE);
    }
    slotStageSpan.SetRendererSlot(staged.handle.index, staged.handle.generation);
    const auto stageStatus = layeredResources
                                 ? m_slots->StageLayeredSubmission(
                                       staged.handle, snapshot.executionContext, picture, execution,
                                       std::move(*layeredResources))
                                 : m_slots->StageSubmission(
                                       staged.handle, resources.primary, snapshot.executionContext,
                                       picture, execution);
    slotStageSpan.SetResult(static_cast<uint16_t>(stageStatus));
    slotStageSpan.Finish();
    if (stageStatus != RendererSlotStageStatus::ACCEPTED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-VIDEO-SUBMIT stage=STAGE_SUBMISSION status=STALE_RESOURCE "
                                 "stageStatus={}({})",
                                 StageStatusName(stageStatus), static_cast<int>(stageStatus));
      static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
      return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    }
    traceIdentity.slotIndex = staged.handle.index;
    traceIdentity.slotGeneration = staged.handle.generation;

    LibplaceboFrameImportRequest importRequest{&picture, resources.primary, snapshot.executionContext,
                                               snapshot, {}};
    if (importer.Kind() == LibplaceboFrameImporterKind::SOFTWARE)
      importRequest.readiness = ProducerReadinessEvidence::ContextOrdered(
          resources.primary, snapshot.executionContext);
    KODI::UTILS::FlightVideoSpan importAdmissionSpan{
        KODI::UTILS::FlightVideoStage::IMPORT_ADMISSION, traceIdentity};
    const bool hasPreparedResource = preparationOwner &&
                                     preparationOwner->HasPreparationFor(picture.identity);
    const auto admission = hasPreparedResource
                               ? LibplaceboFrameImportAdmission::ACCEPTED
                               : importer.CanImport(importRequest);
    importAdmissionSpan.SetResult(static_cast<uint16_t>(admission));
    importAdmissionSpan.Finish();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-SUBMIT stage=IMPORT_ADMISSION admission={}({}) importerKind={}({})",
        ImportAdmissionName(admission), static_cast<int>(admission),
        ImporterKindName(importer.Kind()), static_cast<int>(importer.Kind()));
    if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
    {
      static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
      return invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
    }
    KODI::UTILS::FlightVideoSpan importSpan{
        KODI::UTILS::FlightVideoStage::DECODED_FRAME_IMPORT, traceIdentity};
    std::optional<LibplaceboFrameImportResult> importedResult;
    std::optional<LibplaceboResourcePreparationIdentity> preparedIdentity;
    if (hasPreparedResource)
    {
      if (!preparationOwner->IsCommittedFor(picture.identity) ||
          preparationOwner->PreparedImporterKind() != importer.Kind() ||
          !preparationOwner->Identity())
      {
        static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
        return invalid(LibplaceboOperationStatus::INVALID_REQUEST);
      }
      preparedIdentity = *preparationOwner->Identity();
      auto handoff = preparationOwner->TransferToPresentation(
          *preparedIdentity, picture.identity, resources.primary);
      if (handoff.status != LibplaceboOperationStatus::SUCCESS || !handoff.handoff)
      {
        static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
        return invalid(handoff.status);
      }
      if (handoff.handoff->imported.importer != importer.Kind())
      {
        const auto restore = preparationOwner->RestoreRejectedHandoff(
            *preparedIdentity, picture.identity, resources.primary, handoff.handoff->imported);
        const auto retirement = restore == LibplaceboOperationStatus::SUCCESS
                                    ? preparationOwner->Retire()
                                    : restore;
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            retirement == LibplaceboOperationStatus::SUCCESS ? LOGDEBUG : LOGERROR,
            "VULKAN-VIDEO rejected provisional importer kind retirementStatus={}",
            static_cast<int>(retirement));
        static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
        return invalid(LibplaceboOperationStatus::INVALID_REQUEST);
      }
      importedResult.emplace();
      importedResult->status = LibplaceboOperationStatus::SUCCESS;
      importedResult->imported.emplace(std::move(handoff.handoff->imported));
    }
    else
      importedResult.emplace(importer.Import(importRequest));
    auto& imported = *importedResult;
    importSpan.SetResult(static_cast<uint16_t>(imported.status));
    importSpan.Finish();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-SUBMIT stage=IMPORT_RESULT status={}({}) importedPresent={}",
        OperationStatusName(imported.status), static_cast<int>(imported.status),
        imported.imported.has_value());
    if (imported.status != LibplaceboOperationStatus::SUCCESS || !imported.imported)
    {
      static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
      return invalid(imported.status);
    }

    KODI::UTILS::FlightVideoSpan attachSpan{
        KODI::UTILS::FlightVideoStage::IMPORTED_RESOURCE_ATTACH, traceIdentity};
    const auto attachStatus = preparedIdentity
                                  ? m_slots->TryAttachImportedResource(
                                        staged.handle, resources.primary,
                                        snapshot.executionContext, *imported.imported, importer,
                                        snapshot)
                                  : m_slots->AttachImportedResource(
                                        staged.handle, resources.primary,
                                        snapshot.executionContext, *imported.imported, importer,
                                        snapshot);
    attachSpan.SetResult(static_cast<uint16_t>(attachStatus));
    attachSpan.Finish();
    if (picture.vulkanDecodedPicture)
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-DECODE-IMPORT-ATTACH status={} importer=VULKAN_FRAME frame={}:{}:{} slot={}/{}",
          attachStatus == RendererSlotImportStatus::ACCEPTED ? "success" : "failure",
          picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
          staged.handle.index, staged.handle.generation);
    if (attachStatus == RendererSlotImportStatus::ACCEPTED && preparedIdentity)
    {
      const auto accepted = preparationOwner->ConfirmPresentationHandoff(*preparedIdentity);
      if (accepted != LibplaceboOperationStatus::SUCCESS)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR, "VULKAN-VIDEO presentation handoff confirmation failed status={}",
            static_cast<int>(accepted));
        static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
        return invalid(accepted);
      }
    }
    if (attachStatus != RendererSlotImportStatus::ACCEPTED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                                 "VULKAN-VIDEO-SUBMIT stage=ATTACH_IMPORTED_RESOURCE status={}({})",
                                 ImportStatusName(attachStatus), static_cast<int>(attachStatus));
      if (preparedIdentity)
      {
        const auto restore = preparationOwner->RestoreRejectedHandoff(
            *preparedIdentity, picture.identity, resources.primary, *imported.imported);
        const auto retirement = restore == LibplaceboOperationStatus::SUCCESS
                                    ? preparationOwner->Retire()
                                    : restore;
        KODI_VIDEO_DIAGNOSTIC_LOGF(retirement == LibplaceboOperationStatus::SUCCESS ? LOGDEBUG
                                                                                    : LOGERROR,
                                   "VULKAN-VIDEO rejected provisional handoff retirementStatus={}",
                                   static_cast<int>(retirement));
      }
      static_cast<void>(m_slots->Retire(staged.handle, snapshot.executionContext));
      return invalid(LibplaceboOperationStatus::STALE_RESOURCE);
    }
    importedLayoutSource = imported.imported->layout;
  }

  const auto importedLayoutForDiagnostics = *importedLayoutSource;
  const char* importedLayoutRejection{};
  const auto qualifiedImportedLayout =
      KODI::VIDEO::LIBPLACEBO::ToQualifiedImportedLayout(importedLayoutForDiagnostics,
                                                          &importedLayoutRejection);

  // Once any member of a layered set has been imported, pre-submit rollback
  // must terminalize/release the complete exact slot resource set. The
  // primary and mandatory EL keep their independently selected importers.
  const auto rollbackImportedSet = [&]() noexcept
  {
    // A successor field borrowed the frame's existing slot; the slot and its import belong to
    // the frame and are released with it, never by a failed FIELD1 pass.
    if (successorFieldFromRetainedSlot)
      return true;
    const auto retired = m_slots->Retire(staged.handle, snapshot.executionContext);
    if (retired != RendererSlotTransitionStatus::ACCEPTED &&
        retired != RendererSlotTransitionStatus::ALREADY_RETIRING)
      return false;
    const auto slotSnapshot = m_slots->Snapshot(staged.handle);
    if (!slotSnapshot)
      return false;
    bool success = true;
    for (const auto& resourceState : slotSnapshot->resourceStates)
    {
      if (resourceState.state == RendererResourceLifecycleState::TERMINAL)
        continue;
      if (resourceState.state == RendererResourceLifecycleState::NOT_IMPORTED ||
          !resourceState.retirementImporterKind)
      {
        const auto terminalized = m_slots->TerminalizeResource(
            staged.handle, resourceState.lease, snapshot.executionContext);
        success = success &&
                  (terminalized == RendererSlotTransitionStatus::ACCEPTED ||
                   terminalized == RendererSlotTransitionStatus::ALREADY_TERMINAL);
        continue;
      }
      ILibplaceboFrameImporter* resourceImporter = &importer;
      if (resourceState.lease.role == PresentationResourceRole::ENHANCEMENT_LAYER)
        resourceImporter = secondaryImporter;
      if (!resourceImporter)
      {
        success = false;
        continue;
      }
      const auto resourceRetired = m_slots->RetireImportedResource(
          staged.handle, resourceState.lease, snapshot, *resourceImporter);
      success = success &&
                (resourceRetired == RendererSlotTransitionStatus::ACCEPTED ||
                 resourceRetired == RendererSlotTransitionStatus::ALREADY_TERMINAL);
    }
    return success;
  };

  // A same-ticket recovery executes from the retained slot, which still owns the exact imported
  // enhancement resource attached at first issue. Never import or attach a second EL instance.
  if (mandatoryFel && !successorFieldFromRetainedSlot)
  {
    const auto& enhancementLease = resources.auxiliaryResources.front();
    const LibplaceboSecondaryContributorImportRequest enhancementRequest{
        picture.enhancementContributor, enhancementLease, snapshot.executionContext, snapshot};
    const auto secondaryAdmission = secondaryImporter->CanImportSecondary(enhancementRequest);
    if (secondaryAdmission != LibplaceboFrameImportAdmission::ACCEPTED)
    {
      static_cast<void>(rollbackImportedSet());
      auto result = invalid(LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
      result.rejectionPredicate = "FEL_SECONDARY_IMPORT_NOT_ADMITTED";
      return result;
    }
    auto enhancement = secondaryImporter->ImportSecondary(enhancementRequest);
    if (enhancement.status != LibplaceboOperationStatus::SUCCESS || !enhancement.imported)
    {
      static_cast<void>(rollbackImportedSet());
      auto result = invalid(enhancement.status);
      result.rejectionPredicate = "FEL_SECONDARY_IMPORT_FAILED";
      return result;
    }
    const auto enhancementAttach = m_slots->AttachImportedResource(
        staged.handle, enhancementLease, snapshot.executionContext, *enhancement.imported,
        *secondaryImporter, snapshot);
    if (enhancementAttach != RendererSlotImportStatus::ACCEPTED)
    {
      static_cast<void>(rollbackImportedSet());
      auto result = invalid(LibplaceboOperationStatus::STALE_RESOURCE);
      result.rejectionPredicate = "FEL_SECONDARY_RESOURCE_ATTACH_FAILED";
      return result;
    }
  }

  if (!qualifiedImportedLayout)
  {
    const bool rolledBack = rollbackImportedSet();
    if (rolledBack)
      RecordInvalidRequest(
          picture, execution, color, runtimeGeneration,
          importedLayoutRejection ? importedLayoutRejection : "IMPORTED_LAYOUT_NOT_QUALIFIABLE",
          static_cast<uint16_t>(
              KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_IMPORTED_LAYOUT),
          static_cast<uint16_t>(LibplaceboOperationStatus::INVALID_REQUEST),
          &importedLayoutForDiagnostics, nullptr);
    auto result = invalid(rolledBack ? LibplaceboOperationStatus::INVALID_REQUEST
                                     : LibplaceboOperationStatus::BACKEND_ERROR);
    if (rolledBack)
    {
      result.rejectionPredicate = "IMPORTED_LAYOUT_NOT_QUALIFIABLE";
      result.rejectionBoundary = static_cast<uint16_t>(
          KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_IMPORTED_LAYOUT);
    }
    return result;
  }

  // The exact qualified plane topology is execution evidence produced by the
  // importer. Bind it to call-scoped copies only after import; never infer it
  // from source format semantics or mutate the RenderManager-owned request.
  QualifiedVideoExecution executionWithImportedLayout = execution;
  VideoColorRenderRequest colorWithImportedLayout = color;
  colorWithImportedLayout.importedLayout = *qualifiedImportedLayout;
  if (auto* process = std::get_if<VideoColorRenderRequest>(&executionWithImportedLayout.value))
    process->importedLayout = *qualifiedImportedLayout;

  // The joined route branches BEFORE the ordinary processed-video target reservation.
  // Source import, renderer slot and completion authority above/below are unchanged.
  if (joined)
  {
    const auto rejectJoined = [&](LibplaceboOperationStatus status, const char* predicate)
    {
      auto result = invalid(status);
      result.rejectionPredicate = predicate;
      return result;
    };
    auto* authority = m_completionProvider->Authority();
    if (!authority || !m_backend->Snapshot().IsReady())
    {
      static_cast<void>(rollbackImportedSet());
      return rejectJoined(LibplaceboOperationStatus::STALE_CONTEXT, "JOINED_CONTEXT_NOT_READY");
    }
    const auto context = snapshot.executionContext;
    const LibplaceboRenderTargetDescriptor descriptor{
        {context, joinedTargetGeneration}, joinedBinding.transform.outputWidth,
        joinedBinding.transform.outputHeight, joinedFormat};
    // Reserve CPU work-accounting storage before either native ownership transfer.
    // This resource never owns the pl_tex; the original output pool retains it.
    auto target = std::unique_ptr<LibplaceboRenderTargetResource>(
        new (std::nothrow) LibplaceboRenderTargetResource(descriptor, nullptr));
    if (!target)
    {
      static_cast<void>(rollbackImportedSet());
      return rejectJoined(LibplaceboOperationStatus::BACKEND_ERROR, "JOINED_TARGET_ACCOUNTING_ALLOCATION_FAILED");
    }
    if (!m_core)
      m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi);
    if (!m_core->Initialize(snapshot))
    {
      m_core.reset();
      m_coreRuntimeGeneration = 0;
      static_cast<void>(rollbackImportedSet());
      return rejectJoined(LibplaceboOperationStatus::BACKEND_ERROR, "JOINED_RENDER_CORE_INITIALIZATION_FAILED");
    }
    m_coreRuntimeGeneration = runtimeGeneration;
    traceIdentity.targetGeneration = descriptor.identity.targetGeneration;
    m_core->SetFlightVideoIdentity(traceIdentity);
    // Consume the old recovery proof before the first external ownership transfer.
    // Any failure after this point is containment, never another attempt with that proof.
    const auto* outputOwner = joined->output ? joined->output->Owner() : nullptr;
    const auto* wsi = joined->direct;
    if (sameTicketRecovery)
      m_retainedJoinedOutputs[staged.handle.index]->receiptTransferred = false;
    else
      m_retainedJoinedOutputs[staged.handle.index].reset();
    auto read = joined->guiPool.BeginLibplaceboRead(std::move(joined->gui), *m_backend);
    if (!read)
    {
      static_cast<void>(rollbackImportedSet());
      return rejectJoined(LibplaceboOperationStatus::BACKEND_ERROR, "JOINED_GUI_READ_TRANSFER_FAILED");
    }
    const auto texture = wsi ? joinedWsiTexture : joined->output->BeginLibplaceboWrite(*m_backend);
    if (!texture)
    {
      read->ContainWithoutCompletion();
      static_cast<void>(rollbackImportedSet());
      return rejectJoined(LibplaceboOperationStatus::BACKEND_ERROR, "JOINED_OUTPUT_WRITE_TRANSFER_FAILED");
    }
    target->m_texture = texture;
    LibplaceboRenderResult render;
    {
      const auto executeJoined = [&](CVulkanLibplaceboOutputRenderExecution& adapter)
      {
        const LibplaceboLinearCompositionRequest composition{
            snapshot.gpu, read->Texture(), texture, joinedFormat,
            {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
             GuiColorDomainQualification::QUALIFIED}, GuiCompositeAlphaSemantics::Canonical(),
            joined->rowOrder, joinedTransfer, joined->videoRectangle};
        m_core->SetExecutionApi(adapter.Api());
        render = m_executor->ExecutePrimary(*m_backend, *m_core, *m_completionProvider, *m_slots,
                                            *target, staged.handle, picture.identity,
                                            resources.primary, executionWithImportedLayout, field,
                                            nullptr, &composition);
        m_core->SetExecutionApi({});
        // AttachAfterIssue is synchronous. Never let its call-scoped receipt escape.
        render.postRenderReceipt.reset();
      };
      if (wsi)
      {
        CVulkanLibplaceboOutputRenderExecution adapter(*m_backend, *authority, wsi->lifecycle,
            wsi->swapchain, wsi->target, *read, texture);
        executeJoined(adapter);
      }
      else
      {
        CVulkanLibplaceboOutputRenderExecution adapter(*m_backend, *authority, *joined->output,
                                                       *read, texture);
        executeJoined(adapter);
      }
    }
    if (!successorFieldFromRetainedSlot)
      m_slots->ClearStagedSubmission(staged.handle, context);
    if (!render.work.IsValid() || !render.completion)
    {
      // The adapter contains both external owners on any incomplete return.
      // The existing work coordinator has cancelled any pre-render reservation.
      static_cast<void>(rollbackImportedSet());
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGERROR,
          "VULKAN-G3-PRODUCER rejected=true ticket={} execution={} stage=EXECUTOR "
          "status={} predicate={} workValid={} completionPresent={}",
          ticket->identity.value, execution.DirectAuthorization() ? "DIRECT" : "PROCESS",
          static_cast<int>(render.status), render.rejectionPredicate,
          render.work.IsValid(), render.completion.has_value());
      render.status = LibplaceboOperationStatus::BACKEND_ERROR;
      if (render.rejectionPredicate.empty())
        render.rejectionPredicate = "JOINED_OWNERSHIP_ISSUED_NO_RENDER_COMPLETION";
      render.ClearProductEvidenceOnFailure();
      render.ClearDolbyVisionEvidenceOnFailure();
      return render;
    }
    const auto* directRecord = wsi ? wsi->lifecycle.Record(wsi->target.acquired.index) : nullptr;
    const bool destinationAccepted = wsi ? directRecord && directRecord->directProducerStarted &&
        !directRecord->directWriteContained && directRecord->directProducerCompletion.IsValid() :
        joined->output->IsValid();
    if (render.status != LibplaceboOperationStatus::SUCCESS ||
        render.renderedProduct != LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED ||
        !destinationAccepted)
    {
      if (wsi)
        wsi->lifecycle.ContainDirectWrite(wsi->swapchain, wsi->target, *authority, wsi->target.ownershipReturn);
      else if (joined->output->IsValid())
        static_cast<void>(joined->output->ContainAfterIssue());
      render.status = LibplaceboOperationStatus::BACKEND_ERROR;
      render.ClearProductEvidenceOnFailure();
      render.ClearDolbyVisionEvidenceOnFailure();
    }
    if (render.status == LibplaceboOperationStatus::SUCCESS)
    {
      m_retainedJoinedOutputs[staged.handle.index] = RetainedJoinedOutput{
          *ticket, render.work, joined->outputHandle, outputOwner, false};
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGINFO,
          "VULKAN-G3-PRODUCER route={} ticket={} target={} format={} recovery={} "
          "processedAllocationAttempted=false execution={}",
          wsi ? "JOINED_WSI" : "JOINED", ticket->identity.value, joinedTargetGeneration,
          static_cast<int>(joinedNativeFormat), sameTicketRecovery,
          execution.DirectAuthorization() ? "DIRECT" : "PROCESS");
    }
    m_joinedTarget = std::move(target);
    m_work = render.work;
    m_source = picture.identity;
    m_workTicket = *ticket;
    m_renderFailed = render.status != LibplaceboOperationStatus::SUCCESS;
    m_qualifiedRpuRenderInputAttached.reset();
    if (!m_renderFailed && render.dolbyVisionInput != LibplaceboDolbyVisionInputEvidence::UNOBSERVED)
      m_qualifiedRpuRenderInputAttached =
          render.dolbyVisionInput == LibplaceboDolbyVisionInputEvidence::ATTACHED;
    // The envelope describes the linear blend BEFORE the destination transfer. Never infer
    // a known interval from normalized storage, successful submission or the output bit depth.
    const auto generation = joinedTargetGeneration;
    const bool pq = color.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
    const GuiCompositionColorDomain domain{GuiColorModel::RGB,
        pq ? GuiColorPrimaries::BT2020 : GuiColorPrimaries::BT709,
        GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
    auto envelope = LinearSignalEnvelope::Unknown(domain, generation);
    // Only explicit post-blend bounds prove the final PQ interval independently
    // of reconstruction gain, GUI interval estimation or partial-canvas geometry.
    if (!m_renderFailed && pq && render.joinedPqDomainBounded &&
        render.renderedProduct == LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED)
      envelope = LinearSignalEnvelope::Proven(domain, 0.0F,
          HdrLinearWorkingScale::NitsToWorkingUnits(10000.0F),
          HdrLinearWorkingScale::NITS_PER_UNIT,
          LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED, generation);
    // The video-only interval does not bound the black and GUI border strips.
    else if (!m_renderFailed && !pq && !joined->videoRectangle)
    {
      const auto video = ResolveVideoSignalEnvelopePolicy(
          picture.sourceColorState, colorWithImportedLayout, render.reconstructionGain,
          descriptor.width, descriptor.height, true, generation, render.hdr10Containment,
          render.work.workGeneration, render.outputDomainContainment);
      if (joinedGuiEnvelope.IsAssociatedWith(joined->guiContent.target.targetGeneration))
      {
        const auto blend = DeriveCompositionSignalEnvelope(video.envelope, joinedGuiEnvelope,
            {domain, GuiBlendOperator::SOURCE_OVER, true, true, 0.0F, 1.0F, generation});
        if (blend.IsValid())
          envelope = blend.envelope;
      }
    }
    m_joinedEvidence = VulkanJoinedProducerCompletion{*ticket, joined->guiContent,
        joined->outputHandle, render.work, {}, envelope, color.desiredOutput.encoding,
        joinedNativeFormat, joinedGuiWhite, m_qualifiedRpuRenderInputAttached, std::move(joinedBinding),
        joinedDirectIdentity};
    return render;
  }

  // Reclaim displaced stable targets only after observing the exact
  // publication/read authority. This is nonblocking and leaves any target
  // with outstanding producer or presentation use owned by the pool.
  KODI::UTILS::FlightVideoSpan reclaimSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_TARGET_RECLAIM, traceIdentity};
  ReclaimTargets();
  reclaimSpan.SetResult(1);
  reclaimSpan.Finish();
  KODI::UTILS::FlightVideoSpan targetReserveSpan{
      KODI::UTILS::FlightVideoStage::TARGET_RECLAIM_AND_RESERVE, traceIdentity};
  if (ticket)
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGINFO,
        "VULKAN-G3-PRODUCER route=RAW ticket={} processedAllocationAttempted=true",
        ticket->identity.value);
  auto targetReservation = m_targetPool->Reserve(
      staged.handle, picture.identity, field,
      [&]()
      {
        KODI::UTILS::FlightVideoSpan realizeSpan{
            KODI::UTILS::FlightVideoStage::TARGET_REALIZE, traceIdentity};
        auto realized = m_targetRealizer->Create(
            snapshot, {snapshot.executionContext, width, height,
                       LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
        if (realized.target)
          realizeSpan.SetTargetGeneration(
              realized.target->Descriptor().identity.targetGeneration);
        realizeSpan.SetResult(static_cast<uint16_t>(realized.status));
        return std::move(realized.target);
      });
  if (targetReservation.target)
    targetReserveSpan.SetTargetGeneration(
        targetReservation.target->Descriptor().identity.targetGeneration);
  targetReserveSpan.SetResult(static_cast<uint16_t>(targetReservation.status));
  targetReserveSpan.Finish();
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    auto reservationIdentity = traceIdentity;
    reservationIdentity.targetGeneration = targetReservation.targetIdentity.targetGeneration;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_PRODUCER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(targetReservation.status),
        static_cast<uint16_t>(KODI::UTILS::FlightProducerTargetReason::RESERVATION_RESULT),
        reservationIdentity.Facts());
    if (targetReservation.status ==
        KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED)
      m_targetPool->RecordCapacitySnapshot(reservationIdentity.Facts());
  }
  if (!targetReservation.IsAccepted())
  {
    const bool rolledBack = rollbackImportedSet();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-TARGET TARGET_RESERVATION_ABORT_ROLLBACK status={}({}) rollback={}",
        TargetReservationStatusName(targetReservation.status),
        static_cast<int>(targetReservation.status), rolledBack);
    // Exhaustion is bounded backpressure, not stale identity. The exact
    // imported resource and renderer slot have been rolled back above, so the
    // caller may retry this still-owned decoded picture through its normal
    // admission path after existing completion/release evidence makes
    // capacity available. Allocation and identity failures remain fail-closed.
    return invalid(targetReservation.status ==
                           KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED
                       ? LibplaceboOperationStatus::RETRY_LATER
                       : LibplaceboOperationStatus::STALE_TARGET);
  }
  auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetReservation.target);
  auto* authority = m_completionProvider->Authority();
  if (!physical || !authority)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-VIDEO-SUBMIT stage=TARGET_PHYSICAL physicalPresent={} authorityPresent={}",
        physical != nullptr, authority != nullptr);
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(rollbackImportedSet());
    return invalid(LibplaceboOperationStatus::STALE_TARGET);
  }
  traceIdentity.targetGeneration = targetReservation.target->Descriptor().identity.targetGeneration;
  m_execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
      snapshot.gpu, *physical, *authority, m_request.device->QueueAuthority(),
      VulkanQueueCoordinate{m_request.device->GraphicsFamily(), 0}, snapshot.executionContext,
      targetReservation.target->Descriptor().identity.targetGeneration, m_request.executionApi);
  m_execution->SetFlightVideoIdentity(traceIdentity);
  KODI::UTILS::FlightVideoSpan semaphoreCreateSpan{
      KODI::UTILS::FlightVideoStage::TIMELINE_SEMAPHORE_CREATE, traceIdentity};
  if (!m_execution->Initialize())
  {
    semaphoreCreateSpan.SetResult(0);
    semaphoreCreateSpan.Finish();
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                               "VULKAN-VIDEO-SUBMIT stage=EXECUTION_INITIALIZE success=false");
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(rollbackImportedSet());
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  semaphoreCreateSpan.SetResult(1);
  semaphoreCreateSpan.Finish();
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                             "VULKAN-VIDEO-SUBMIT stage=EXECUTION_INITIALIZE success=true");
  const bool createRenderer = !m_core;
  KODI::UTILS::FlightVideoSpan rendererCreateSpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_RENDERER_CREATE,
      createRenderer ? std::optional{traceIdentity} : std::nullopt};
  KODI::UTILS::FlightVideoSpan rendererReuseSpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_RENDERER_REUSE,
      createRenderer ? std::nullopt : std::optional{traceIdentity}};
  if (createRenderer)
    m_core = std::make_unique<CLibplaceboRenderCore>(m_request.rendererApi, m_execution->Api());
  else
    m_core->SetExecutionApi(m_execution->Api());
  m_core->SetFlightVideoIdentity(traceIdentity);
  if (!m_core->Initialize(snapshot))
  {
    if (createRenderer)
    {
      rendererCreateSpan.SetResult(0);
      rendererCreateSpan.Finish();
    }
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=CORE_INITIALIZE success=false");
    m_core.reset();
    m_coreRuntimeGeneration = 0;
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    static_cast<void>(rollbackImportedSet());
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  if (createRenderer)
  {
    rendererCreateSpan.SetResult(1);
    rendererCreateSpan.Finish();
    m_coreRuntimeGeneration = runtimeGeneration;
  }
  else
  {
    rendererReuseSpan.SetResult(1);
    rendererReuseSpan.Finish();
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=CORE_INITIALIZE success=true");

  KODI::UTILS::FlightVideoSpan executePrimarySpan{
      KODI::UTILS::FlightVideoStage::EXECUTOR_PRIMARY, traceIdentity};
  m_retainedJoinedOutputs[staged.handle.index].reset();
  const auto render = m_executor->ExecutePrimary(
      *m_backend, *m_core, *m_completionProvider, *m_slots, *targetReservation.target, staged.handle,
      picture.identity, resources.primary, executionWithImportedLayout, field);
  executePrimarySpan.SetResult(static_cast<uint16_t>(render.status));
  executePrimarySpan.Finish();
  if (color.scanMode == SourceScanMode::INTERLACED &&
      render.status == LibplaceboOperationStatus::UNSUPPORTED)
  {
    // The source sequence advances on every refused picture. Keep one first failure per
    // runtime/timeline/predicate on this producer thread and report repeated attempts only
    // when the reason changes. This observes the executor result without changing it.
    struct FieldFailureObservation
    {
      uint64_t epoch{};
      uint64_t timeline{};
      uint64_t runtime{};
      std::string_view predicate;
      uint64_t repeats{};
    };
    static thread_local FieldFailureObservation last;
    const auto predicate = render.rejectionPredicate.empty()
                               ? std::string_view{"EXECUTOR_UNSUPPORTED_UNATTRIBUTED"}
                               : render.rejectionPredicate;
    if (last.epoch != picture.identity.epoch ||
        last.timeline != picture.identity.timelineGeneration ||
        last.runtime != runtimeGeneration || last.predicate != predicate)
    {
      CLog::LogF(LOGWARNING,
                 "VULKAN-INTERLACED-EXECUTOR-REJECTION boundary=EXECUTE_PRIMARY "
                 "predicate={} status={} firstSource={}:{}:{} runtime={} "
                 "scan={} sourceScan={}/{} field={}/{} hardware={} pixelFormat={} "
                 "sampleDepth={} storageDepth={} importedPlanes={} targetGeneration={} "
                 "previousRepeated={}",
                 predicate, static_cast<int>(render.status), picture.identity.epoch,
                 picture.identity.sequence, picture.identity.timelineGeneration,
                 runtimeGeneration, static_cast<int>(color.scanMode),
                 static_cast<int>(picture.sourceScanState.scan),
                 static_cast<int>(picture.sourceScanState.fieldOrder),
                 static_cast<int>(field.field), static_cast<int>(field.pass),
                 picture.vulkanDecodedPicture != nullptr,
                 static_cast<int>(picture.sourceColorState.layout.pixelFormat),
                 picture.sourceColorState.layout.sampleDepth,
                 picture.sourceColorState.layout.storageDepth,
                 importedLayoutForDiagnostics.planes.size(),
                 targetReservation.target->Descriptor().identity.targetGeneration,
                 last.repeats);
      last = {picture.identity.epoch, picture.identity.timelineGeneration,
              runtimeGeneration, predicate, 0};
    }
    else
    {
      ++last.repeats;
      if (last.repeats == 16 || last.repeats == 256 || last.repeats == 1024)
        CLog::LogF(LOGWARNING,
                   "VULKAN-INTERLACED-EXECUTOR-REJECTION repeated={} predicate={} "
                   "sourceGeneration={}:{} runtime={}",
                   last.repeats, predicate, last.epoch, last.timeline, last.runtime);
    }
  }
  if (render.status == LibplaceboOperationStatus::INVALID_REQUEST)
  {
    RecordInvalidRequest(picture, execution, color, runtimeGeneration,
                         render.rejectionPredicate.empty()
                             ? "EXECUTOR_INVALID_REQUEST_UNCLASSIFIED"
                             : render.rejectionPredicate.data(),
                         render.rejectionBoundary != 0
                             ? render.rejectionBoundary
                             : static_cast<uint16_t>(
                                   KODI::UTILS::FlightVideoInvalidRequestBoundary::EXECUTOR_SOURCE_FRAME),
                         static_cast<uint16_t>(render.status), &importedLayoutForDiagnostics,
                         targetReservation.target);
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
                             "VULKAN-VIDEO-SUBMIT stage=EXECUTE_PRIMARY status={}({}) workValid={} "
                             "completionPresent={}",
                             OperationStatusName(render.status), static_cast<int>(render.status),
                             render.work.IsValid(), render.completion.has_value());
  if (!successorFieldFromRetainedSlot)
    m_slots->ClearStagedSubmission(staged.handle, snapshot.executionContext);
  if (!render.work.IsValid())
  {
    m_core.reset();
    m_coreRuntimeGeneration = 0;
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    // No valid render-work identity was returned. Reconcile the exact imported
    // resource using the existing same-context pre-issue rollback contract.
    // If retirement fails, report a backend error and leave ownership contained.
    const bool rolledBack = rollbackImportedSet();
    return rolledBack ? render : invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  if (!render.completion)
  {
    // The executor attaches no completion only when the core rejected before pl_render_image,
    // after cancelling both pre-issue reservations: no GPU work can reference this target.
    // Committing the target to that work would retain a transaction whose completion never
    // arrives, and every later submission would queue behind it. Release the target, the
    // transaction-local execution and the import now, through the same pre-issue rollback.
    if (m_core)
      m_core->SetExecutionApi({});
    m_execution.reset();
    m_targetPool->Cancel(targetReservation);
    const bool rolledBack = rollbackImportedSet();
    // A successful render always carries its completion; without one it cannot be published.
    if (!rolledBack || render.status == LibplaceboOperationStatus::SUCCESS)
      return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
    return render;
  }
  if (!m_targetPool->Commit(targetReservation, render.work))
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=TARGET_COMMIT success=false");
    return invalid(LibplaceboOperationStatus::BACKEND_ERROR);
  }
  KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-VIDEO-SUBMIT stage=TARGET_COMMIT success=true");
  m_targetReservation = targetReservation;
  m_work = render.work;
  m_qualifiedRpuRenderInputAttached.reset();
  m_renderFailed = render.status != LibplaceboOperationStatus::SUCCESS;
  if (render.status == LibplaceboOperationStatus::SUCCESS && render.completion)
  {
    if (render.dolbyVisionInput == LibplaceboDolbyVisionInputEvidence::ATTACHED)
      m_qualifiedRpuRenderInputAttached = true;
    else if (render.dolbyVisionInput == LibplaceboDolbyVisionInputEvidence::ABSENT)
      m_qualifiedRpuRenderInputAttached = false;
  }
  m_source = picture.identity;
  m_workTicket = execution.contributors.presentationWorkTicket;
  if (mandatoryFel)
  {
    // P4: The target-pool commit is accepted and the exact work identity is
    // now retained. P3 is observed separately by the shared libplacebo executor;
    // neither this call nor the work result implies GPU completion or pixels.
    const bool submitted = render.status == LibplaceboOperationStatus::SUCCESS &&
                           render.completion.has_value();
    KODI::VIDEO::FelVideoCapture::GetInstance().ObserveRenderResult(
        picture.identity, targetReservation.target->Descriptor().identity.targetGeneration,
        render.work.workGeneration, "production-target", submitted,
        submitted ? nullptr : "VULKAN_RENDER_SUBMISSION_NOT_CONFIRMED");
  }
  if (picture.vulkanDecodedPicture)
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-WORK-SUBMIT status=success frame={}:{}:{} slot={}/{} workGeneration={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        staged.handle.index, staged.handle.generation, render.work.workGeneration);
  const auto policy = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, colorWithImportedLayout, render.reconstructionGain, width, height,
      field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
      targetReservation.target->Descriptor().identity.targetGeneration, render.hdr10Containment,
      render.work.workGeneration, render.outputDomainContainment);
  m_signalEnvelopePolicy = policy.identity;
  m_signalEnvelope = policy.envelope;
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto* const ticket = execution.contributors.presentationWorkTicket
                                   ? &*execution.contributors.presentationWorkTicket
                                   : nullptr;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_RENDERER, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(policy.diagnostics.failure),
        static_cast<uint16_t>(KODI::UTILS::FlightVideoQualificationReason::SIGNAL_ENVELOPE),
        {picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
         ticket ? ticket->identity.authorityGeneration : 0,
         ticket ? ticket->identity.value : 0,
         ticket ? ticket->runtimeGeneration : 0,
         targetReservation.target->Descriptor().identity.targetGeneration,
         render.work.workGeneration, policy.envelope.IsKnown(),
         static_cast<uint64_t>(std::bit_cast<uint32_t>(policy.envelope.minimumLinearComponent)),
         static_cast<uint64_t>(std::bit_cast<uint32_t>(policy.envelope.maximumLinearComponent)),
         static_cast<uint64_t>(policy.envelope.provenance)});
  }
  const bool p81DirectBaseRequest =
      picture.sourceColorState.classification ==
          VideoSourceClassification::DOLBY_VISION_PROFILE_8_1 &&
      color.disposition == PolicyDisposition::SAFE_FALLBACK &&
      color.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      color.safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION &&
      color.processing.path == ProcessingPath::DIRECT &&
      color.processing.dolbyVisionReshape == DolbyVisionReshapeMode::OPTIONAL_SKIP;
  const uint64_t resolvedTargetGeneration =
      targetReservation.target->Descriptor().identity.targetGeneration;
  if (picture.sourceColorState.classification == VideoSourceClassification::SDR &&
      policy.diagnostics.failure == VideoSignalEnvelopeQualificationFailure::SOURCE_INTERVAL_INVALID)
  {
    const auto& source = picture.sourceColorState;
    const auto& layout = source.layout;
    const auto& imported = importedLayoutForDiagnostics;
    const auto& importedContract = colorWithImportedLayout.importedLayout;
    const char* const firstFailedGate =
        SignalEnvelopeFirstFailedGate(policy, source, colorWithImportedLayout,
                                      render.reconstructionGain, width, height,
                                      field.field == RendererFieldSelection::FULL &&
                                          field.pass == RendererFieldPass::FRAME);
    SignalEnvelopeContractDiagnosticKey key{};
    std::size_t keyIndex{};
    const auto appendKey = [&key, &keyIndex](uint64_t value)
    {
      if (keyIndex < key.size())
        key[keyIndex++] = value;
    };
    appendKey(static_cast<uint64_t>(policy.diagnostics.failure));
    appendKey(PredicateCode(firstFailedGate));
    appendKey(static_cast<uint64_t>(source.classification));
    appendKey(static_cast<uint64_t>(picture.pixelFormat));
    appendKey(static_cast<uint64_t>(picture.color_primaries));
    appendKey(static_cast<uint64_t>(picture.m_originalColorPrimaries));
    appendKey(static_cast<uint64_t>(picture.color_transfer));
    appendKey(static_cast<uint64_t>(picture.color_space));
    appendKey(picture.color_range);
    appendKey(picture.colorBits);
    appendKey(picture.iWidth);
    appendKey(picture.iHeight);
    appendKey(static_cast<uint64_t>(source.encoding.primaries));
    appendKey(static_cast<uint64_t>(source.encoding.transfer));
    appendKey(static_cast<uint64_t>(source.encoding.matrix));
    appendKey(static_cast<uint64_t>(source.encoding.range));
    appendKey(static_cast<uint64_t>(source.encodingProvenance.primaries));
    appendKey(static_cast<uint64_t>(source.encodingProvenance.transfer));
    appendKey(static_cast<uint64_t>(source.encodingProvenance.matrix));
    appendKey(static_cast<uint64_t>(source.encodingProvenance.range));
    appendKey(static_cast<uint64_t>(layout.kind));
    appendKey(static_cast<uint64_t>(layout.pixelFormat));
    appendKey(static_cast<uint64_t>(layout.pixelStructure.organization));
    appendKey(static_cast<uint64_t>(layout.pixelStructure.alpha.presence));
    appendKey(layout.sampleDepth);
    appendKey(layout.storageDepth);
    appendKey(layout.pixelStructure.planeCount);
    appendKey(layout.pixelStructure.componentCount);
    appendKey(layout.packing.sampleDepth);
    appendKey(layout.packing.storageDepth);
    appendKey(layout.packing.bitShift);
    appendKey(static_cast<uint64_t>(layout.packing.alignment));
    appendKey(layout.decodedWidth);
    appendKey(layout.decodedHeight);
    appendKey(layout.codedWidth);
    appendKey(layout.codedHeight);
    appendKey(layout.visibleWidth);
    appendKey(layout.visibleHeight);
    appendKey(layout.cropLeft);
    appendKey(layout.cropTop);
    appendKey(layout.cropRight);
    appendKey(layout.cropBottom);
    appendKey(static_cast<uint64_t>(imported.sourceLayoutKind));
    appendKey(imported.decodedWidth);
    appendKey(imported.decodedHeight);
    appendKey(imported.sampleDepth);
    appendKey(imported.storageDepth);
    appendKey(imported.bitShift);
    appendKey(imported.planes.size());
    appendKey(importedContract.packing.sampleDepth);
    appendKey(importedContract.packing.storageDepth);
    appendKey(importedContract.packing.bitShift);
    appendKey(static_cast<uint64_t>(importedContract.packing.alignment));
    for (const auto& plane : imported.planes)
    {
      appendKey(plane.width);
      appendKey(plane.height);
      appendKey(plane.componentCount);
      for (const auto mapping : plane.componentMapping)
        appendKey(static_cast<uint64_t>(static_cast<int64_t>(mapping)));
    }
    appendKey(static_cast<uint64_t>(color.execution));
    appendKey(static_cast<uint64_t>(color.disposition));
    appendKey(static_cast<uint64_t>(color.safeFallbackExecution));
    appendKey(static_cast<uint64_t>(color.processing.path));
    appendKey(static_cast<uint64_t>(color.processing.dolbyVisionReshape));
    appendKey(static_cast<uint64_t>(color.processing.toneMap));
    appendKey(static_cast<uint64_t>(color.processing.dynamicMetadata));
    appendKey(static_cast<uint64_t>(color.desiredOutput.encoding));
    appendKey(static_cast<uint64_t>(color.desiredOutput.mode));
    appendKey(static_cast<uint64_t>(color.desiredOutput.renderTarget.mode));
    appendKey(color.displayGeneration);
    appendKey(color.settingsGeneration);
    appendKey(color.outputEnvironment ? color.outputEnvironment->displayGeneration : 0);
    appendKey(color.outputEnvironment ? color.outputEnvironment->settingsGeneration : 0);
    appendKey(resolvedTargetGeneration);
    appendKey(width);
    appendKey(height);

    if (ShouldLogSignalEnvelopeContractFailure(key))
    {
      const auto importedPlaneComponent = [&imported](std::size_t plane, std::size_t component)
      {
        return plane < imported.planes.size()
                   ? imported.planes[plane].componentMapping[component]
                   : -1;
      };
      CLog::Log(
          LOGERROR,
          "VULKAN-SDR-SOURCE-ENVELOPE-REJECT source={}:{}:{} failure={} firstFailedGate={} "
          "pictureFormat={} pictureColor=primaries:{}/original:{},transfer:{},matrix:{},rangeFlag:{},"
          "bits:{} pictureSize={}x{} normalizedEncoding={}/{}/{}/{} encodingOrigin={}/{}/{}/{} "
          "sourceLayout=kind:{},format:{},organization:{},alpha:{},sampleDepth:{},storageDepth:{},"
          "pixelPlanes:{},pixelComponents:{},packing:{}/{}/{}/{} decoded={}x{} coded={}x{} "
          "visible={}x{} crop={},{},{},{} imported=kind:{},extent:{}x{},sampleDepth:{},"
          "storageDepth:{},bitShift:{},planeCount:{},packing:{}/{}/{}/{} "
          "p0={}x{}:c{}:map{}/{}/{}/{} p1={}x{}:c{}:map{}/{}/{}/{} "
          "p2={}x{}:c{}:map{}/{}/{}/{} p3={}x{}:c{}:map{}/{}/{}/{} "
          "importedValid={} sourcePackingMatches={} output={}/{}/{} execution={}/{}/{} "
          "displayGeneration={}/{} settingsGeneration={}/{} targetGeneration={} renderExtent={}x{} "
          "evaluated=primariesQualified:{},transferQualified:{},organizationYuv:{},"
          "matrixQualified:{},"
          "alphaAbsent:{},sampleDepthSupported:{},storageRepresentationSupported:{},"
          "packingValid:{},packingSampleMatches:{},storagePackingMatches:{},"
          "importedPackingSupported:{},alignmentSupported:{},rangeSupported:{} "
          "sourceComponentIntervalValid={} lumaCodes={}..{} chromaCodes={}..{}",
          picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
          VideoSignalEnvelopeQualificationFailureName(policy.diagnostics.failure), firstFailedGate,
          static_cast<int>(picture.pixelFormat), static_cast<int>(picture.color_primaries),
          static_cast<int>(picture.m_originalColorPrimaries),
          static_cast<int>(picture.color_transfer), static_cast<int>(picture.color_space),
          picture.color_range, picture.colorBits, picture.iWidth, picture.iHeight,
          static_cast<int>(source.encoding.primaries), static_cast<int>(source.encoding.transfer),
          static_cast<int>(source.encoding.matrix), static_cast<int>(source.encoding.range),
          static_cast<int>(source.encodingProvenance.primaries),
          static_cast<int>(source.encodingProvenance.transfer),
          static_cast<int>(source.encodingProvenance.matrix),
          static_cast<int>(source.encodingProvenance.range), static_cast<int>(layout.kind),
          static_cast<int>(layout.pixelFormat), static_cast<int>(layout.pixelStructure.organization),
          static_cast<int>(layout.pixelStructure.alpha.presence), layout.sampleDepth,
          layout.storageDepth, layout.pixelStructure.planeCount, layout.pixelStructure.componentCount,
          layout.packing.sampleDepth, layout.packing.storageDepth, layout.packing.bitShift,
          static_cast<int>(layout.packing.alignment), layout.decodedWidth, layout.decodedHeight,
          layout.codedWidth, layout.codedHeight, layout.visibleWidth, layout.visibleHeight,
          layout.cropLeft, layout.cropTop, layout.cropRight, layout.cropBottom,
          static_cast<int>(imported.sourceLayoutKind), imported.decodedWidth, imported.decodedHeight,
          imported.sampleDepth, imported.storageDepth, imported.bitShift, imported.planes.size(),
          importedContract.packing.sampleDepth, importedContract.packing.storageDepth,
          importedContract.packing.bitShift, static_cast<int>(importedContract.packing.alignment),
          PlaneWidth(&imported, 0), PlaneHeight(&imported, 0),
          imported.planes.size() > 0 ? imported.planes[0].componentCount : 0,
          importedPlaneComponent(0, 0), importedPlaneComponent(0, 1),
          importedPlaneComponent(0, 2), importedPlaneComponent(0, 3),
          PlaneWidth(&imported, 1), PlaneHeight(&imported, 1),
          imported.planes.size() > 1 ? imported.planes[1].componentCount : 0,
          importedPlaneComponent(1, 0), importedPlaneComponent(1, 1),
          importedPlaneComponent(1, 2), importedPlaneComponent(1, 3),
          PlaneWidth(&imported, 2), PlaneHeight(&imported, 2),
          imported.planes.size() > 2 ? imported.planes[2].componentCount : 0,
          importedPlaneComponent(2, 0), importedPlaneComponent(2, 1),
          importedPlaneComponent(2, 2), importedPlaneComponent(2, 3),
          PlaneWidth(&imported, 3), PlaneHeight(&imported, 3),
          imported.planes.size() > 3 ? imported.planes[3].componentCount : 0,
          importedPlaneComponent(3, 0), importedPlaneComponent(3, 1),
          importedPlaneComponent(3, 2), importedPlaneComponent(3, 3),
          importedContract.IsStructurallyValid(),
          KODI::VIDEO::HasExactImportedPacking(source, importedContract),
          static_cast<int>(color.desiredOutput.encoding), static_cast<int>(color.desiredOutput.mode),
          static_cast<int>(color.desiredOutput.renderTarget.mode), static_cast<int>(color.execution),
          static_cast<int>(color.disposition), static_cast<int>(color.processing.path),
          color.displayGeneration,
          color.outputEnvironment ? color.outputEnvironment->displayGeneration : 0,
          color.settingsGeneration,
          color.outputEnvironment ? color.outputEnvironment->settingsGeneration : 0,
          resolvedTargetGeneration, width, height, policy.diagnostics.sourcePrimariesQualified,
          policy.diagnostics.sourceTransferQualified, policy.diagnostics.sourceOrganizationYuv,
          policy.diagnostics.sourceMatrixQualified, policy.diagnostics.sourceAlphaAbsent,
          policy.diagnostics.sourceSampleDepthSupported,
          policy.diagnostics.sourceStorageRepresentationSupported,
          policy.diagnostics.sourcePackingStructurallyValid,
          policy.diagnostics.sourcePackingSampleDepthMatches,
          policy.diagnostics.sourceStorageMatchesPacking,
          policy.diagnostics.sourceBitShiftSupported,
          policy.diagnostics.sourceAlignmentSupported, policy.diagnostics.sourceRangeSupported,
          policy.diagnostics.sourceComponentIntervalValid,
          policy.diagnostics.lumaCodeInterval.minimum, policy.diagnostics.lumaCodeInterval.maximum,
          policy.diagnostics.chromaCodeInterval.minimum,
          policy.diagnostics.chromaCodeInterval.maximum);
    }
  }
  if (p81DirectBaseRequest && !policy.envelope.IsKnown() &&
      ShouldLogSignalEnvelopeFailure(
          {picture.identity.epoch, picture.identity.sequence,
           picture.identity.timelineGeneration, resolvedTargetGeneration,
           policy.diagnostics.failure}))
  {
    const auto& source = picture.sourceColorState;
    const auto& layout = source.layout;
    const auto& importedLayout = colorWithImportedLayout.importedLayout;
    const auto& dv = source.dolbyVision;
    const auto* environment = color.outputEnvironment ? &*color.outputEnvironment : nullptr;
    CLog::Log(
        LOGERROR,
        "VULKAN-DV81-BASE-ENVELOPE result=UNKNOWN source={}:{}:{} runtimeGeneration={} "
        "rendererGeneration={} rendererExecutionGeneration={} ticket={}/{} targetGeneration={} "
        "failure={} firstFailedGate={} requestGenerationQualified={} sourceSemanticValid={} "
        "sourceRequestIdentityMatch={} routeCompatibleBase={} directSafeFallback={} "
        "reshapeOptionalSkip={} noAppliedDynamicMetadata={} scanMode={} fullFrame={} "
        "sourceClass={} dvPresent={} profile={} compatibilityId={} basePresent={} "
        "baseCompatibility={} enhancementPresent={} residualRequirement={} rpuOwned={} "
        "decoded={}x{} coded={}x{} visible={}x{} crop={},{},{},{} renderExtent={}x{} "
        "layoutKind={} pixelFormat={} organization={} alpha={} sourceYuv={} sourceAlphaAbsent={} "
        "planeCount={} componentCount={} "
        "sampleDepth={} storageDepth={} packing={}/{}/{}/{} importedValid={} importedTextures={} "
        "importedPlanes={} importedPacking={}/{}/{}/{} sourceImportPackingEqual={} "
        "importedExtent={}x{} importedPlane0={}x{}:components{} importedPlane1={}x{}:components{} "
        "importedPlane0Topology={}/{}/{} importedPlane1Topology={}/{}/{} "
        "softwareHdrStorage={} encoding={}/{}/{}/{} output={}/{}/{} peakNits={} "
        "environmentPresent={} displayGeneration={}/{} settingsGeneration={}/{} "
        "hardwareP010Representation={} hardwareP010AcceptedByHdr10Gate={} "
        "baseProof={} noEnhancement={} noResidual={} gainValid={} gain={} gainIdentity={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        runtimeGeneration, color.rendererGeneration, color.rendererExecutionGeneration,
        ticket ? ticket->identity.authorityGeneration : 0, ticket ? ticket->identity.value : 0,
        resolvedTargetGeneration,
        VideoSignalEnvelopeQualificationFailureName(policy.diagnostics.failure),
        SignalEnvelopeFirstFailedGate(policy, source, colorWithImportedLayout,
                                      render.reconstructionGain, width, height,
                                      field.field == RendererFieldSelection::FULL &&
                                          field.pass == RendererFieldPass::FRAME),
        policy.diagnostics.requestGenerationQualified, policy.diagnostics.sourceSemanticValid,
        policy.diagnostics.requestIdentityMatch, policy.diagnostics.routeDolbyVisionCompatibleBase,
        policy.diagnostics.routeDirectSafeFallback, policy.diagnostics.routeOptionalReshapeSkipped,
        policy.diagnostics.routeNoAppliedDynamicMetadata, static_cast<int>(color.scanMode),
        field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
        static_cast<int>(source.classification), dv.has_value(), dv ? dv->profile : 0,
        dv ? dv->compatibilityId : 0, dv ? dv->baseLayerPresent : false,
        dv ? static_cast<int>(dv->baseLayerCompatibility) : -1,
        dv ? dv->enhancementLayerPresent : false,
        dv ? static_cast<int>(dv->residualRequirement) : -1,
        source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata(),
        layout.decodedWidth, layout.decodedHeight, layout.codedWidth, layout.codedHeight,
        layout.visibleWidth, layout.visibleHeight, layout.cropLeft, layout.cropTop,
        layout.cropRight, layout.cropBottom, width, height, static_cast<int>(layout.kind),
        static_cast<int>(layout.pixelFormat), static_cast<int>(layout.pixelStructure.organization),
        static_cast<int>(layout.pixelStructure.alpha.presence),
        layout.pixelStructure.organization == VideoSourcePixelOrganization::YUV,
        layout.pixelStructure.alpha.presence == VideoSourceAlphaPresence::ABSENT,
        layout.pixelStructure.planeCount, layout.pixelStructure.componentCount,
        layout.sampleDepth, layout.storageDepth,
        layout.packing.sampleDepth, layout.packing.storageDepth, layout.packing.bitShift,
        static_cast<int>(layout.packing.alignment), importedLayout.IsStructurallyValid(),
        importedLayout.importedTextureCount, importedLayout.libplaceboPlaneCount,
        importedLayout.packing.sampleDepth, importedLayout.packing.storageDepth,
        importedLayout.packing.bitShift, static_cast<int>(importedLayout.packing.alignment),
        HasExactImportedPacking(source, importedLayout),
        importedLayoutForDiagnostics.decodedWidth, importedLayoutForDiagnostics.decodedHeight,
        importedLayoutForDiagnostics.planes.size() > 0
            ? importedLayoutForDiagnostics.planes[0].width : 0,
        importedLayoutForDiagnostics.planes.size() > 0
            ? importedLayoutForDiagnostics.planes[0].height : 0,
        importedLayoutForDiagnostics.planes.size() > 0
            ? static_cast<int>(importedLayoutForDiagnostics.planes[0].componentCount) : 0,
        importedLayoutForDiagnostics.planes.size() > 1
            ? importedLayoutForDiagnostics.planes[1].width : 0,
        importedLayoutForDiagnostics.planes.size() > 1
            ? importedLayoutForDiagnostics.planes[1].height : 0,
        importedLayoutForDiagnostics.planes.size() > 1
            ? static_cast<int>(importedLayoutForDiagnostics.planes[1].componentCount) : 0,
        importedLayout.planes[0].componentCount, importedLayout.planes[0].widthShift,
        importedLayout.planes[0].heightShift, importedLayout.planes[1].componentCount,
        importedLayout.planes[1].widthShift, importedLayout.planes[1].heightShift,
        layout.kind == VideoSourceLayoutKind::SOFTWARE_PLANES &&
            layout.packing.bitShift == 0 &&
            layout.packing.alignment == VideoSamplePacking::LSB_ALIGNED,
        static_cast<int>(source.encoding.primaries), static_cast<int>(source.encoding.transfer),
        static_cast<int>(source.encoding.matrix), static_cast<int>(source.encoding.range),
        static_cast<int>(color.desiredOutput.encoding), static_cast<int>(color.desiredOutput.mode),
        static_cast<int>(color.desiredOutput.renderTarget.mode),
        color.desiredOutput.renderTarget.peakLuminanceNits.value_or(-1.0F),
        environment != nullptr, environment ? environment->displayGeneration : 0,
        color.displayGeneration, environment ? environment->settingsGeneration : 0,
        color.settingsGeneration,
        IsExactHardwareTenInSixteenP010Representation(source, importedLayout),
        IsExactHardwareTenInSixteenP010Import(source, importedLayout),
        policy.diagnostics.baseLayerProofValid, policy.diagnostics.baseLayerNoEnhancement,
        policy.diagnostics.baseLayerNoResidual, render.reconstructionGain.IsValid(),
        render.reconstructionGain.maximumGain,
        render.reconstructionGain.qualificationIdentity);
  }
  if (picture.sourceColorState.classification == VideoSourceClassification::HDR10 &&
      render.completion &&
      KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG) &&
      !g_hdr10ContainmentExecutionDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
  {
    const auto& evidence = render.hdr10Containment;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
        "VULKAN-HDR10-CONTAINMENT phase=EXECUTION source={}:{}:{} configured={} "
        "routeAdmitted={} rgbContainmentExecuted={} outputContainmentExecuted={} "
        "evidenceValid={} evidenceIdentityMatches={} evidenceTargetGeneration={} "
        "targetGeneration={} evidenceOperationGeneration={} operationGeneration={} "
        "envelopeKnown={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        render.hdr10ContainmentConfigured, policy.diagnostics.routeEligible,
        evidence.preTransferContainmentApplied, evidence.linearTargetContainmentApplied,
        evidence.IsValid(), policy.diagnostics.containmentExecutionIdentityMatches,
        evidence.execution.targetGeneration,
        targetReservation.target->Descriptor().identity.targetGeneration,
        evidence.execution.operationGeneration, render.work.workGeneration,
        policy.envelope.IsKnown(),
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(policy.diagnostics.failure));
  }
  if (render.completion &&
      KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
          KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG) &&
      !g_signalEnvelopeProducerDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
  {
    const auto& diagnostic = policy.diagnostics;
    const bool requestSemanticValid = diagnostic.requestGenerationQualified &&
                                      diagnostic.sourceSemanticValid;
    const auto* outputEnvironment = color.outputEnvironment ? &*color.outputEnvironment : nullptr;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG POLICY source={}:{}:{} packingPolicyVersion={} "
        "requestGenerationEvaluated={} requestGenerationQualified={} "
        "requestSemanticValid={} sourceSemanticEvaluated={} sourceSemanticValid={} "
        "requestIdentityEvaluated={} sourceRequestIdentityMatch={} "
        "sourceClassification={} layoutKind={} pixelOrganization={} alphaPresence={} "
        "sampleDepth={} storageDepth={} packingSampleDepth={} "
        "packingStorageDepth={} packingBitShift={} packingAlignment={} range={} matrix={} "
        "sourceComponentGateEvaluated={} organizationYuvEvaluated={} organizationYuv={} "
        "matrixQualifiedEvaluated={} matrixQualified={} alphaAbsentEvaluated={} alphaAbsent={} "
        "sampleDepthSupportedEvaluated={} sampleDepthSupported={} "
        "storageRepresentationSupportedEvaluated={} storageRepresentationSupported={} "
        "packingStructurallyValidEvaluated={} packingStructurallyValid={} "
        "packingSampleDepthMatchesEvaluated={} packingSampleDepthMatches={} "
        "sourceStorageMatchesPackingEvaluated={} sourceStorageMatchesPacking={} "
        "bitShiftSupportedEvaluated={} bitShiftSupported={} "
        "alignmentSupportedEvaluated={} alignmentSupported={} "
        "rangeKnownSupportedEvaluated={} rangeKnownSupported={} "
        "primaries={} transfer={} directRouteEligible={} routeSourceHdr10={} "
        "routeExecutionQualified={} routeDispositionSupported={} routeNoSafeFallback={} "
        "routeProcessingPathColorProcessor={} routeNoDolbyVisionReshape={} "
        "routeToneMapNone={} routeDynamicMetadataNone={} routeSourceNotDolbyVision={} "
        "routeNoUsableDynamicMetadata={} requestExecution={} requestDisposition={} "
        "safeFallbackExecution={} processingPath={} reshape={} toneMap={} dynamicMetadata={} "
        "sourceDolbyVision={} sourceUsableDynamicMetadata={} "
        "scanEligible={} fullFrameEligible={} mainExtentEligible={} "
        "preparedParamsPresent=true preparedParamsIdentity=logged-by-LIBPLACEBO "
        "samplerFamilyAttempted=true samplerFamilyValid={} familyGainValid={} familyGain={} "
        "qualificationIdentity={} sourceComponentIntervalValid={} "
        "lumaCodeMinimum={} lumaCodeMaximum={} chromaCodeMinimum={} chromaCodeMaximum={} "
        "reconstructedLumaMinimum={} reconstructedLumaMaximum={} "
        "reconstructedChromaDifferenceMinimum={} reconstructedChromaDifferenceMaximum={} "
        "matrixRangeIntervalEvaluated={} matrixRangeIntervalValid={} encodedRgbMinimum={} "
        "encodedRgbMaximum={} transferIntervalEvaluated={} transferIntervalValid={} "
        "colorMapQualificationEvaluated={} colorMapQualified={} "
        "targetDomainGateEvaluated={} "
        "targetDomainQualified={} finalIntervalValid={} finalMinimum={} finalMaximum={} "
        "policyResult={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        VIDEO_SIGNAL_ENVELOPE_PACKING_POLICY_VERSION, diagnostic.requestGenerationEvaluated,
        diagnostic.requestGenerationQualified, requestSemanticValid,
        diagnostic.sourceSemanticEvaluated, diagnostic.sourceSemanticValid,
        diagnostic.requestIdentityEvaluated, diagnostic.requestIdentityMatch,
        static_cast<int>(picture.sourceColorState.classification),
        static_cast<int>(picture.sourceColorState.layout.kind),
        static_cast<int>(picture.sourceColorState.layout.pixelStructure.organization),
        static_cast<int>(picture.sourceColorState.layout.pixelStructure.alpha.presence),
        picture.sourceColorState.layout.sampleDepth, picture.sourceColorState.layout.storageDepth,
        picture.sourceColorState.layout.packing.sampleDepth,
        picture.sourceColorState.layout.packing.storageDepth,
        picture.sourceColorState.layout.packing.bitShift,
        static_cast<int>(picture.sourceColorState.layout.packing.alignment),
        static_cast<int>(picture.sourceColorState.encoding.range),
        static_cast<int>(picture.sourceColorState.encoding.matrix),
        diagnostic.sourceComponentGateEvaluated, diagnostic.sourceOrganizationYuvEvaluated,
        diagnostic.sourceOrganizationYuv, diagnostic.sourceMatrixQualifiedEvaluated,
        diagnostic.sourceMatrixQualified, diagnostic.sourceAlphaAbsentEvaluated,
        diagnostic.sourceAlphaAbsent, diagnostic.sourceSampleDepthSupportedEvaluated,
        diagnostic.sourceSampleDepthSupported,
        diagnostic.sourceStorageRepresentationSupportedEvaluated,
        diagnostic.sourceStorageRepresentationSupported,
        diagnostic.sourcePackingStructurallyValidEvaluated,
        diagnostic.sourcePackingStructurallyValid,
        diagnostic.sourcePackingSampleDepthMatchesEvaluated,
        diagnostic.sourcePackingSampleDepthMatches, diagnostic.sourceStorageMatchesPackingEvaluated,
        diagnostic.sourceStorageMatchesPacking, diagnostic.sourceBitShiftSupportedEvaluated,
        diagnostic.sourceBitShiftSupported, diagnostic.sourceAlignmentSupportedEvaluated,
        diagnostic.sourceAlignmentSupported, diagnostic.sourceRangeSupportedEvaluated,
        diagnostic.sourceRangeSupported,
        static_cast<int>(picture.sourceColorState.encoding.primaries),
        static_cast<int>(picture.sourceColorState.encoding.transfer), diagnostic.routeEligible,
        diagnostic.routeSourceHdr10, diagnostic.routeExecutionQualified,
        diagnostic.routeDispositionSupported, diagnostic.routeNoSafeFallback,
        diagnostic.routeProcessingPathColorProcessor, diagnostic.routeNoDolbyVisionReshape,
        diagnostic.routeToneMapNone, diagnostic.routeDynamicMetadataNone,
        diagnostic.routeSourceNotDolbyVision, diagnostic.routeNoUsableDynamicMetadata,
        static_cast<int>(color.execution), static_cast<int>(color.disposition),
        static_cast<int>(color.safeFallbackExecution), static_cast<int>(color.processing.path),
        static_cast<int>(color.processing.dolbyVisionReshape),
        static_cast<int>(color.processing.toneMap),
        static_cast<int>(color.processing.dynamicMetadata),
        picture.sourceColorState.dolbyVision.has_value(),
        picture.sourceColorState.HasUsableDynamicMetadata(), diagnostic.scanEligible,
        diagnostic.fullFrameEligible, diagnostic.mainExtentEligible,
        render.reconstructionGain.IsValid(), render.reconstructionGain.IsValid(),
        render.reconstructionGain.maximumGain, render.reconstructionGain.qualificationIdentity,
        diagnostic.sourceComponentIntervalValid, diagnostic.lumaCodeInterval.minimum,
        diagnostic.lumaCodeInterval.maximum, diagnostic.chromaCodeInterval.minimum,
        diagnostic.chromaCodeInterval.maximum, diagnostic.reconstructedLuma.minimum,
        diagnostic.reconstructedLuma.maximum, diagnostic.reconstructedChromaDifference.minimum,
        diagnostic.reconstructedChromaDifference.maximum, diagnostic.matrixRangeIntervalEvaluated,
        diagnostic.matrixRangeIntervalValid, diagnostic.encodedRgb.minimum,
        diagnostic.encodedRgb.maximum, diagnostic.transferIntervalEvaluated,
        diagnostic.transferIntervalValid, diagnostic.colorMapQualificationEvaluated,
        diagnostic.colorMapQualified, diagnostic.targetDomainGateEvaluated,
        diagnostic.targetDomainQualified, diagnostic.finalIntervalValid,
        diagnostic.linearTarget.minimum, diagnostic.linearTarget.maximum, policy.IsQualified(),
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure));
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG FLOW source={}:{}:{} "
        "requestGenerationEvaluated={} requestGenerationQualified={} "
        "sourceSemanticEvaluated={} sourceSemanticValid={} "
        "requestIdentityEvaluated={} requestIdentityMatch={} "
        "routeEligibilityEvaluated={} routeEligible={} scanEligibilityEvaluated={} "
        "scanEligible={} fullFrameEligibilityEvaluated={} fullFrameEligible={} "
        "mainExtentEligibilityEvaluated={} mainExtentEligible={} "
        "colorMapQualificationEvaluated={} colorMapQualified={} "
        "targetDomainGateEvaluated={} targetDomainQualified={} "
        "sourceTransferPrimariesEvaluated={} sourcePrimariesQualifiedEvaluated={} "
        "sourcePrimariesQualified={} sourceTransferQualifiedEvaluated={} "
        "sourceTransferQualified={} sourceGamutConversionEvaluated={} "
        "sourceGamutConversionValid={} sourceGamutConversionGain=[{},{}] "
        "reconstructionGainEvaluated={} reconstructionGainValid={} "
        "sourceComponentGateEvaluated={} matrixRangeIntervalEvaluated={} "
        "transferIntervalEvaluated={} finalIntervalEvaluated={} policyFailure={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        diagnostic.requestGenerationEvaluated, diagnostic.requestGenerationQualified,
        diagnostic.sourceSemanticEvaluated, diagnostic.sourceSemanticValid,
        diagnostic.requestIdentityEvaluated, diagnostic.requestIdentityMatch,
        diagnostic.routeEligibilityEvaluated, diagnostic.routeEligible,
        diagnostic.scanEligibilityEvaluated, diagnostic.scanEligible,
        diagnostic.fullFrameEligibilityEvaluated, diagnostic.fullFrameEligible,
        diagnostic.mainExtentEligibilityEvaluated, diagnostic.mainExtentEligible,
        diagnostic.colorMapQualificationEvaluated, diagnostic.colorMapQualified,
        diagnostic.targetDomainGateEvaluated, diagnostic.targetDomainQualified,
        diagnostic.sourceTransferPrimariesEvaluated, diagnostic.sourcePrimariesQualifiedEvaluated,
        diagnostic.sourcePrimariesQualified, diagnostic.sourceTransferQualifiedEvaluated,
        diagnostic.sourceTransferQualified, diagnostic.sourceGamutConversionEvaluated,
        diagnostic.sourceGamutConversionValid, diagnostic.sourceGamutConversionGain.minimum,
        diagnostic.sourceGamutConversionGain.maximum, diagnostic.reconstructionGainEvaluated,
        diagnostic.reconstructionGainValid, diagnostic.sourceComponentGateEvaluated,
        diagnostic.matrixRangeIntervalEvaluated, diagnostic.transferIntervalEvaluated,
        diagnostic.finalIntervalEvaluated,
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure));
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
        "VKSIGNAL-ENVELOPE-DIAG TARGET source={}:{}:{} targetGeneration={} "
        "outputEncoding={} outputMode={} renderTargetMode={} "
        "outputContractEvaluated={} outputContractValid={} "
        "outputEncodingEvaluated={} outputEncodingSdrBt709={} "
        "outputModeEvaluated={} outputModeSdr={} "
        "renderTargetModeEvaluated={} renderTargetLinearComposition={} "
        "environmentPresenceEvaluated={} environmentPresent={} "
        "environmentFactsEvaluated={} rangeStatus={} rangeStatusAvailable={} "
        "rangePresent={} range={} referenceWhiteStatus={} referenceWhiteStatusAvailable={} "
        "referenceWhitePresent={} referenceWhiteNits={} referenceWhitePositive={} "
        "referenceWhiteProvenance={} environmentHasAuthoritativeFacts={} "
        "environmentCurrentEvaluated={} environmentDisplayGeneration={} "
        "requestDisplayGeneration={} environmentDisplayGenerationNonzero={} "
        "environmentDisplayGenerationMatches={} environmentSettingsGeneration={} "
        "videoPolicySettingsGeneration={} environmentSettingsGenerationNonzero={} "
        "environmentSettingsGenerationValid={} environmentCurrent={} "
        "outputSignalDecision={} outputSignalEquivalence={} "
        "targetMinimumLuminancePresent={} targetMinimumLuminanceNits={} "
        "targetPeakLuminancePresent={} targetPeakLuminanceNits={} "
        "targetLuminanceSource={} targetGenerationNonzero={} "
        "failure={} targetDomainQualified={}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        targetReservation.target->Descriptor().identity.targetGeneration,
        static_cast<int>(color.desiredOutput.encoding), static_cast<int>(color.desiredOutput.mode),
        static_cast<int>(color.desiredOutput.renderTarget.mode),
        diagnostic.targetOutputContractEvaluated, diagnostic.targetOutputContractValid,
        diagnostic.targetOutputEncodingEvaluated, diagnostic.targetOutputEncodingSdrBt709,
        diagnostic.targetOutputModeEvaluated, diagnostic.targetOutputModeSdr,
        diagnostic.targetRenderTargetModeEvaluated, diagnostic.targetRenderTargetLinearComposition,
        diagnostic.targetEnvironmentPresenceEvaluated, diagnostic.targetEnvironmentPresent,
        diagnostic.targetEnvironmentFactsEvaluated,
        outputEnvironment ? static_cast<int>(outputEnvironment->rangeStatus) : -1,
        diagnostic.targetRangeStatusAvailable, diagnostic.targetRangeValuePresent,
        outputEnvironment && outputEnvironment->range ? static_cast<int>(*outputEnvironment->range)
                                                      : -1,
        outputEnvironment ? static_cast<int>(outputEnvironment->guiReferenceWhiteStatus) : -1,
        diagnostic.targetReferenceWhiteStatusAvailable, diagnostic.targetReferenceWhiteValuePresent,
        outputEnvironment ? outputEnvironment->guiReferenceWhiteNits.value_or(-1.0F) : -1.0F,
        diagnostic.targetReferenceWhiteValuePositive,
        outputEnvironment ? static_cast<int>(outputEnvironment->guiReferenceWhiteProvenance) : -1,
        diagnostic.targetEnvironmentHasAuthoritativeFacts,
        diagnostic.targetEnvironmentCurrentEvaluated,
        outputEnvironment ? outputEnvironment->displayGeneration : 0, color.displayGeneration,
        diagnostic.targetEnvironmentDisplayGenerationNonzero,
        diagnostic.targetEnvironmentDisplayGenerationMatches,
        outputEnvironment ? outputEnvironment->settingsGeneration : 0, color.settingsGeneration,
        diagnostic.targetEnvironmentSettingsGenerationNonzero,
        diagnostic.targetEnvironmentSettingsGenerationValid, diagnostic.targetEnvironmentCurrent,
        static_cast<int>(color.desiredOutput.outputSignal.decision),
        static_cast<int>(color.desiredOutput.outputSignal.equivalence),
        color.desiredOutput.renderTarget.minimumLuminanceNits.has_value(),
        color.desiredOutput.renderTarget.minimumLuminanceNits.value_or(-1.0F),
        color.desiredOutput.renderTarget.peakLuminanceNits.has_value(),
        color.desiredOutput.renderTarget.peakLuminanceNits.value_or(-1.0F),
        static_cast<int>(color.desiredOutput.renderTarget.luminanceSource),
        targetReservation.target->Descriptor().identity.targetGeneration != 0,
        KODI::VIDEO::VideoSignalEnvelopeQualificationFailureName(diagnostic.failure),
        diagnostic.targetDomainQualified);
  }
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGINFO,
      "VULKAN-SIGNAL-ENVELOPE PRODUCER source={}:{}:{} targetGeneration={} "
      "policyKind={} policyGeneration={} known={} minimum={} maximum={} "
      "unit={} provenance={} envelopeGeneration={} sourceExtent={}x{} targetExtent={}x{} "
      "fullFrame={} sourceClassification={} sourceLayoutKind={} processingPath={} scanMode={}",
      picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
      targetReservation.target->Descriptor().identity.targetGeneration,
      static_cast<int>(policy.identity.kind), policy.identity.generation, policy.envelope.IsKnown(),
      policy.envelope.minimumLinearComponent, policy.envelope.maximumLinearComponent,
      static_cast<int>(policy.envelope.unit), static_cast<int>(policy.envelope.provenance),
      policy.envelope.compositionGeneration, picture.sourceColorState.layout.visibleWidth,
      picture.sourceColorState.layout.visibleHeight, width, height,
      field.field == RendererFieldSelection::FULL && field.pass == RendererFieldPass::FRAME,
      static_cast<int>(picture.sourceColorState.classification),
      static_cast<int>(picture.sourceColorState.layout.kind),
      static_cast<int>(color.processing.path), static_cast<int>(color.scanMode));
  return render;
}

LibplaceboRenderTargetResource* VulkanLibplaceboProducerBundle::Target() const noexcept
{
  return m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
}

KODI::UTILS::FlightVideoWorkIdentity
VulkanLibplaceboProducerBundle::CurrentFlightIdentity() const noexcept
{
  const auto* const target = m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
  const auto* const ticket = m_workTicket ? &*m_workTicket : nullptr;
  return {m_source ? m_source->epoch : 0,
          m_source ? m_source->sequence : 0,
          m_source ? m_source->timelineGeneration : 0,
          ticket ? ticket->identity.authorityGeneration : 0,
          ticket ? ticket->identity.value : 0,
          ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
          ticket ? ticket->handle.generation : 0,
          ticket ? ticket->rendererExecutionGeneration : 0,
          m_runtimeGeneration,
          m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
          target ? target->Descriptor().identity.targetGeneration : 0,
          m_work ? m_work->workGeneration : 0};
}

void VulkanLibplaceboProducerBundle::ReclaimTargets() noexcept
{
  if (!m_backend || !m_targetPool)
    return;
  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return;

  // Read completion belongs to the immutable publication authority. Poll it
  // before reclaim so a completed composition read can release its exact
  // target-use record without making the producer infer completion.
  static_cast<void>(m_publication.PollReadCompletions());
  m_targetPool->Reclaim(backend.executionContext);
}

void VulkanLibplaceboProducerBundle::ClearCompletedTransaction() noexcept
{
  const auto* const target = m_work && m_targetPool ? m_targetPool->Find(*m_work) : nullptr;
  const auto* const ticket = m_workTicket ? &*m_workTicket : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      m_source ? m_source->epoch : 0,
      m_source ? m_source->sequence : 0,
      m_source ? m_source->timelineGeneration : 0,
      ticket ? ticket->identity.authorityGeneration : 0,
      ticket ? ticket->identity.value : 0,
      ticket ? static_cast<uint64_t>(ticket->handle.index) : 0,
      ticket ? ticket->handle.generation : 0,
      ticket ? ticket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_backend ? m_backend->ExecutionContext().contextGeneration : 0,
      target ? target->Descriptor().identity.targetGeneration : 0,
      m_work ? m_work->workGeneration : 0};
  KODI::UTILS::FlightVideoSpan clearSpan{
      KODI::UTILS::FlightVideoStage::TARGET_RECONCILE_AND_RECLAIM, traceIdentity};
  m_work.reset();
  m_source.reset();
  m_workTicket.reset();
  m_qualifiedRpuRenderInputAttached.reset();
  m_targetReservation.reset();
  m_joinedTarget.reset();
  m_joinedEvidence.reset();
  m_revokedCompletedWork.reset();
  m_renderFailed = false;
  m_pendingReconcileDiagnosticPolls = 0;
  m_signalEnvelopePolicy = {};
  m_signalEnvelope = {};
  if (m_core)
  {
    // The adapter is transaction-local and points at m_execution. Clear it
    // before destroying that adapter; the exact-domain renderer stays alive.
    m_core->SetExecutionApi({});
  }
  m_execution.reset();
  clearSpan.SetResult(1);
  clearSpan.Finish();
}

bool VulkanLibplaceboProducerBundle::RollbackImportedResource(
    const RendererSlotHandle& slot,
    const PresentationResourceLease& resource,
    const LibplaceboBackendSnapshot& backend,
    ILibplaceboFrameImporter& importer) noexcept
{
  const auto retired = m_slots->Retire(slot, backend.executionContext);
  if (retired != RendererSlotTransitionStatus::ACCEPTED &&
      retired != RendererSlotTransitionStatus::ALREADY_RETIRING)
    return false;

  const auto released = m_slots->RetireImportedResource(slot, resource, backend, importer);
  return released == RendererSlotTransitionStatus::ACCEPTED ||
         released == RendererSlotTransitionStatus::ALREADY_TERMINAL;
}

std::optional<VulkanOutputTargetHandle>
VulkanLibplaceboProducerBundle::ObserveRetiredJoinedOutput(
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    const VulkanOutputTargetPool& pool) const noexcept
{
  for (const auto& retained : m_retainedJoinedOutputs)
  {
    if (!retained || retained->ticket != ticket || !retained->receiptTransferred ||
        retained->owner != &pool)
      continue;
    const auto& prior = retained->output;
    const auto slot = pool.ObserveSlot(prior.slot);
    if (slot && slot->targetValid && slot->handle.poolGeneration == prior.poolGeneration &&
        slot->handle.executionContext == prior.executionContext &&
        slot->handle.imageGeneration == prior.imageGeneration &&
        slot->handle.slotGeneration > prior.slotGeneration &&
        slot->handle.targetGeneration > prior.targetGeneration)
      return prior;
  }
  return std::nullopt;
}

std::optional<VulkanJoinedProducerCompletion> VulkanLibplaceboProducerBundle::TakeJoinedCompletion(
    const VideoPresentationWorkTicket& ticket, const VulkanOutputTargetHandle& output) noexcept
{
  if (!m_joinedReady || m_joinedReady->directOutput || m_joinedReady->ticket != ticket ||
      m_joinedReady->outputHandle != output)
    return std::nullopt;
  auto result = m_joinedReady;
  const auto index = result->work.slot.index;
  if (index < m_retainedJoinedOutputs.size())
  {
    auto& prior = m_retainedJoinedOutputs[index];
    if (prior && prior->work == result->work && prior->ticket == ticket && prior->output == output)
      prior->receiptTransferred = true;
  }
  m_joinedReady.reset();
  return result;
}

std::optional<VulkanJoinedProducerCompletion> VulkanLibplaceboProducerBundle::TakeDirectJoinedCompletion(
    const VideoPresentationWorkTicket& ticket, const VideoPresentationDirectOutputIdentity& output) noexcept
{
  if (!m_joinedReady || !output.IsValid() || m_joinedReady->ticket != ticket ||
      m_joinedReady->directOutput != std::optional{output} || m_joinedReady->outputHandle.IsValid() ||
      !m_joinedReady->directDependency || !m_joinedReady->directDependency->IsValid() ||
      m_joinedReady->directDependency->Token() != m_joinedReady->completion)
    return std::nullopt;
  auto result = m_joinedReady;
  // The direct receipt now has its single owner. Only this transfer qualifies the slot's
  // record as the prior product of a later held direct recovery of the same ticket.
  const auto index = result->work.slot.index;
  if (index < m_retainedJoinedOutputs.size())
  {
    auto& prior = m_retainedJoinedOutputs[index];
    if (prior && prior->work == result->work && prior->ticket == ticket && !prior->owner &&
        !prior->output.IsValid())
      prior->receiptTransferred = true;
  }
  m_joinedReady.reset();
  return result;
}

std::optional<bool> VulkanLibplaceboProducerBundle::ObserveRetainedRendererFrame(
    const RenderFrameHandle& handle) const noexcept
{
  if (!m_backend || !m_slots || !handle.HasGeneration())
    return std::nullopt;
  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return std::nullopt;
  try
  {
    return !m_slots->FindSlotsForPresentation(handle, backend.executionContext).empty();
  }
  catch (...)
  {
    return std::nullopt;
  }
}

RendererRetirementNotificationStatus VulkanLibplaceboProducerBundle::RetireRendererFrame(
    const RenderFrameHandle& handle, RendererRetirementReason reason)
{
  if (m_joinedReady && m_joinedReady->ticket.handle == handle)
  {
    if (m_joinedReady->directOutput)
      m_joinedReady->directReleaseOnly = true;
    else
      m_joinedReady.reset();
  }
  for (auto& prior : m_retainedJoinedOutputs)
    if (prior && prior->ticket.handle == handle)
      prior.reset();
  if (handle.index < 0 || !handle.HasGeneration())
    return RendererRetirementNotificationStatus::INVALID_HANDLE;
  if (!m_backend || !m_slots)
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;

  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;

  const auto slots = m_slots->FindSlotsForPresentation(handle, backend.executionContext);
  if (slots.empty())
    return RendererRetirementNotificationStatus::STALE_HANDLE;
  std::optional<VideoPictureIdentity> source;
  for (const auto& slot : slots)
  {
    const auto snapshot = m_slots->Snapshot(slot);
    if (!snapshot || snapshot->resources.presentationIdentity != snapshot->presentationIdentity ||
        snapshot->resources.primary.primaryHandle != handle ||
        (source && *source != snapshot->presentationIdentity))
      return RendererRetirementNotificationStatus::STALE_HANDLE;
    source = snapshot->presentationIdentity;
  }

  bool newlyRetired = false;
  for (const auto& slot : slots)
  {
    const auto status = m_slots->Retire(slot, backend.executionContext);
    if (status == RendererSlotTransitionStatus::ACCEPTED)
    {
      newlyRetired = true;
      continue;
    }
    if (status == RendererSlotTransitionStatus::ALREADY_RETIRING)
      continue;

    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGWARNING,
        "VULKAN-VIDEO renderer retirement rejected handle={} slot={}:{} reason={} status={}",
        handle.ToString(), slot.index, slot.generation, static_cast<int>(reason),
        static_cast<int>(status));
    return RendererRetirementNotificationStatus::BACKEND_ERROR;
  }
  if (newlyRetired)
  {
    if (m_joinedTarget && m_workTicket && m_workTicket->handle == handle)
    {
      if (m_joinedEvidence && m_joinedEvidence->directOutput)
        m_joinedEvidence->directReleaseOnly = true;
      else
        m_renderFailed = true;
    }
    if (source)
      static_cast<void>(m_publication.RetireSource(*source));
    ReclaimTargets();
  }
  return newlyRetired ? RendererRetirementNotificationStatus::ACCEPTED
                      : RendererRetirementNotificationStatus::ALREADY_RETIRING;
}

RendererReleaseStatus VulkanLibplaceboProducerBundle::ReleaseRendererFrame(
    const RenderFrameHandle& handle,
    ILibplaceboFrameImporter& softwareImporter,
    ILibplaceboFrameImporter& vaapiImporter,
    ILibplaceboFrameImporter* vulkanImporter)
{
  if (!m_backend || !m_slots)
    return RendererReleaseStatus::BACKEND_ERROR;

  const auto backend = m_backend->Snapshot();
  if (!backend.IsReady())
    return RendererReleaseStatus::SYNC_ERROR;
  const auto slots = m_slots->FindSlotsForPresentation(handle, backend.executionContext);
  if (slots.empty())
    return RendererReleaseStatus::STALE_HANDLE;

  bool pending{false};
  for (const auto& slot : slots)
  {
    const auto snapshot = m_slots->Snapshot(slot);
    if (!snapshot || snapshot->resourceStates.empty())
      return RendererReleaseStatus::BACKEND_ERROR;
    for (const auto& resource : snapshot->resourceStates)
    {
      if (resource.state == RendererResourceLifecycleState::TERMINAL)
        continue;

      if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED ||
          !resource.retirementImporterKind)
      {
        const auto terminalized =
            m_slots->TerminalizeResource(slot, resource.lease, backend.executionContext);
        if (terminalized == RendererSlotTransitionStatus::ACCEPTED ||
            terminalized == RendererSlotTransitionStatus::ALREADY_TERMINAL)
          continue;
        if (terminalized == RendererSlotTransitionStatus::PENDING_COMPLETION ||
            terminalized == RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
        {
          pending = true;
          continue;
        }
        return RendererReleaseStatus::SYNC_ERROR;
      }

      ILibplaceboFrameImporter* importer{};
      // Dispatch retirement through the importer that attached and owns the
      // complete source lifetime. The imported bundle's importerKind describes
      // its inner realization (for example EXTERNAL_IMAGE for VAAPI DMA-BUF).
      switch (*resource.retirementImporterKind)
      {
        case LibplaceboFrameImporterKind::SOFTWARE:
          importer = &softwareImporter;
          break;
        case LibplaceboFrameImporterKind::VAAPI:
          importer = &vaapiImporter;
          break;
        case LibplaceboFrameImporterKind::VULKAN_FRAME:
          importer = vulkanImporter;
          if (importer == nullptr)
            return RendererReleaseStatus::SYNC_ERROR;
          break;
        case LibplaceboFrameImporterKind::UNKNOWN:
        case LibplaceboFrameImporterKind::EXTERNAL_IMAGE:
          return RendererReleaseStatus::SYNC_ERROR;
      }

      const auto retired =
          m_slots->RetireImportedResource(slot, resource.lease, backend, *importer);
      if (resource.retirementImporterKind == LibplaceboFrameImporterKind::VULKAN_FRAME)
      {
        const bool terminal = retired == RendererSlotTransitionStatus::ACCEPTED ||
                              retired == RendererSlotTransitionStatus::ALREADY_TERMINAL;
        KODI_VIDEO_DIAGNOSTIC_LOGF(terminal ? LOGINFO : LOGDEBUG,
                                   "VULKAN-DECODE-RETIRE requested={} handle={} slot={}:{} "
                                   "activeBorrows={} outstandingWork={} "
                                   "unmapCount={} terminal={} status={}",
                                   resource.retirementRequested, handle.ToString(), slot.index,
                                   slot.generation, resource.activeBorrows,
                                   resource.outstandingWork.size(), terminal ? 1 : 0, terminal,
                                   static_cast<int>(retired));
      }
      if (retired == RendererSlotTransitionStatus::ACCEPTED ||
          retired == RendererSlotTransitionStatus::ALREADY_TERMINAL)
        continue;
      if (retired == RendererSlotTransitionStatus::PENDING_COMPLETION ||
          retired == RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
      {
        pending = true;
        continue;
      }
      return RendererReleaseStatus::SYNC_ERROR;
    }
  }

  return pending ? RendererReleaseStatus::PENDING : RendererReleaseStatus::RELEASED;
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::Reconcile(
    const VideoPictureIdentity& presentationSource,
    const VideoSourceLifetimeIdentity& currentLifetime,
    const GuiCompositionColorDomain& color,
    bool referenceWhiteIsSdr,
    bool alphaOpaque)
{
  return ReconcileInternal(presentationSource, currentLifetime, color, referenceWhiteIsSdr,
                           alphaOpaque, nullptr, nullptr);
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::ReconcileForPreparation(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot,
    const VideoPictureIdentity& schedulerCurrent,
    const GuiCompositionColorDomain& color) noexcept
{
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!snapshot.IsValid() || !current.valid || !current.current ||
      current.identity != schedulerCurrent || current.identity == snapshot.workTicket.source ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_work ||
      !m_source || !m_workTicket || *m_workTicket != snapshot.workTicket ||
      *m_source != snapshot.workTicket.source ||
      (!m_joinedTarget && !m_signalEnvelope.IsStructurallyValid()))
    return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};

  const VideoSourceLifetimeIdentity currentLifetime{snapshot.workTicket.source.epoch,
                                                     snapshot.workTicket.timelineGeneration};
  return ReconcileInternal(schedulerCurrent, currentLifetime, color, true, true,
                           &renderManager, &snapshot);
}

VulkanCompletedVideoTargetReadStatus VulkanLibplaceboProducerBundle::AcquirePreparationRead(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot,
    VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept
{
  lease = {};
  if (!snapshot.IsValid() ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_targetPool ||
      !m_completionProvider || !m_completionProvider->Authority())
    return VulkanCompletedVideoTargetReadStatus::STALE_SOURCE;
  return m_publication.AcquirePreparationRead(*m_targetPool, snapshot,
                                               *m_completionProvider->Authority(), lease);
}

VulkanCompletedVideoTargetPublicationStatus VulkanLibplaceboProducerBundle::AdoptPrepared(
    CRenderManager& renderManager,
    const VideoPresentationPreparationSnapshot& snapshot) noexcept
{
  const auto current = renderManager.GetVideoPresentationInfo();
  if (!snapshot.IsValid() ||
      !current.valid || !current.current || current.identity != snapshot.workTicket.source ||
      !current.workTicket || *current.workTicket != snapshot.workTicket ||
      renderManager.GetVideoPresentationWorkTicketState(snapshot.workTicket) !=
          VideoPresentationWorkTicketState::VALID ||
      !renderManager.ValidateVideoPresentationPreparationSnapshot(snapshot) || !m_targetPool)
    return VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
  return m_publication.AdoptPrepared(
      *m_targetPool, snapshot.workTicket,
      {snapshot.workTicket.source.epoch, snapshot.workTicket.timelineGeneration});
}

bool VulkanLibplaceboProducerBundle::RevokePreparedCandidate(
    const VideoPresentationWorkTicket& ticket) noexcept
{
  if (!m_targetPool)
    return false;
  const auto work = m_publication.PreparedWork(ticket);
  if (!work)
    return false;
  const bool retirementRequested = m_publication.RetireSource(ticket.source);
  if (!retirementRequested)
    return false;
  ReclaimTargets();
  const bool targetStillOwned = m_targetPool->Find(*work) != nullptr;
  KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
      KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
      "VULKAN-VIDEO-PREPARATION candidate_revoked source={}:{}:{} ticket={} "
      "workGeneration={} stableOwnershipRevoked={} targetStillOwned={} "
      "inFlightOwnershipPreserved=true",
      ticket.source.epoch, ticket.source.sequence, ticket.source.timelineGeneration,
      ticket.identity.value, work->workGeneration, retirementRequested, targetStillOwned);
  return true;
}

RendererCompletionReconcileResult VulkanLibplaceboProducerBundle::ReconcileInternal(
    const VideoPictureIdentity& presentationSource,
    const VideoSourceLifetimeIdentity& currentLifetime,
    const GuiCompositionColorDomain& color,
    bool referenceWhiteIsSdr,
    bool alphaOpaque,
    CRenderManager* preparationAuthority,
    const VideoPresentationPreparationSnapshot* preparationSnapshot)
{
  if (m_revokedCompletedWork)
  {
    ReclaimTargets();
    if (m_targetPool && m_targetPool->Find(*m_revokedCompletedWork) != nullptr)
      return {RendererCompletionReconcileStatus::PENDING, 0, 1, 0};

    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_COMPLETED workGeneration={} "
        "publicationSuppressed=true targetReclaimed=true",
        m_revokedCompletedWork->workGeneration);
    ClearCompletedTransaction();
    return {RendererCompletionReconcileStatus::CONTAINED, 0, 0, 1};
  }

  if (!m_backend || !m_completionProvider || !m_slots || !m_targetPool || !m_executor || !m_work)
    return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};

  if (m_joinedTarget)
  {
    if (!m_joinedEvidence || m_joinedEvidence->work != *m_work || !m_source)
      return {RendererCompletionReconcileStatus::STALE_IDENTITY, 0, 0, 0};
    const auto result = m_executor->MaintainCompletions(
        *m_backend, *m_completionProvider, *m_slots,
        [this](const RendererWorkIdentity& work)
        {
          return m_work && work == *m_work ? m_joinedTarget.get() : m_targetPool->Find(work);
        },
        [this](const RendererCompletionReservation& reservation,
               LibplaceboRenderTargetResource& target, const TargetRenderUseRecord&,
               const RendererCompletionToken&)
        {
          if (&target != m_joinedTarget.get() || !m_joinedEvidence ||
              reservation.key.kind != RendererCompletionWorkKind::RENDER ||
              reservation.key.renderWork != m_joinedEvidence->work)
            return;
          if (const auto token = m_completionProvider->CompletionToken(reservation))
          {
            m_joinedEvidence->completion = *token;
            if (m_joinedEvidence->directOutput)
              m_joinedEvidence->directDependency = m_completionProvider->AcceptedCompletionDependency(reservation);
          }
        });
    // The observer may have run before provider acknowledgement. Preserve its exact witness
    // across retry; never publish on a pending or failed acknowledgement.
    if (result.status != RendererCompletionReconcileStatus::SUCCESS ||
        !m_joinedEvidence->completion.IsValid())
      return result.status == RendererCompletionReconcileStatus::SUCCESS
          ? RendererCompletionReconcileResult{RendererCompletionReconcileStatus::INVALID_RESULT,
                                               result.completed, result.pending, result.contained}
          : result;
    const bool sourceCurrent = currentLifetime.IsValid() &&
        currentLifetime.epoch == m_source->epoch &&
        currentLifetime.timelineGeneration == m_source->timelineGeneration;
    const bool preparationCurrent = !preparationSnapshot ||
        (preparationAuthority &&
         preparationAuthority->ValidateVideoPresentationPreparationSnapshot(*preparationSnapshot) &&
         preparationAuthority->GetVideoPresentationWorkTicketState(m_joinedEvidence->ticket) ==
             VideoPresentationWorkTicketState::VALID);
    // A completed direct write must retain its exact release evidence even when
    // source or preparation authority has been revoked. Actual render failures
    // still cannot manufacture completion evidence.
    const bool direct = m_joinedEvidence->directOutput.has_value();
    if (direct && (!sourceCurrent || !preparationCurrent))
      m_joinedEvidence->directReleaseOnly = true;
    const bool ready = !m_renderFailed &&
        (direct ? (m_joinedEvidence->directDependency &&
                   m_joinedEvidence->directDependency->IsValid() &&
                   m_joinedEvidence->directDependency->Token() == m_joinedEvidence->completion)
                : sourceCurrent && preparationCurrent);
    if (ready)
      m_joinedReady = m_joinedEvidence;
    ClearCompletedTransaction();
    ReclaimTargets();
    // Do not publish into VulkanCompletedVideoTargetPublication. The existing runtime output
    // owner must adopt this typed completion through its own selected output transaction.
    return ready ? result : RendererCompletionReconcileResult{
        RendererCompletionReconcileStatus::CONTAINED, result.completed, result.pending,
        result.contained + 1};
  }

  // Presentation may lag both producer completion and seek invalidation. Its
  // identity is diagnostic only; publication lifetime comes from the
  // independently transported RenderManager/decoder authority.
  const bool sourceLifetimeCurrent =
      currentLifetime.IsValid() && m_source &&
      currentLifetime.epoch == m_source->epoch &&
      currentLifetime.timelineGeneration == m_source->timelineGeneration;
  const auto renderedSource = m_source;
  bool published = false;
  bool preparationRetained = false;
  bool preparationRevoked = false;
  VulkanCompletedVideoTargetPublicationStatus publicationStatus{
      VulkanCompletedVideoTargetPublicationStatus::INVALID_CANDIDATE};
  const auto workTicket = m_workTicket;
  const auto* const currentTarget = m_work ? m_targetPool->Find(*m_work) : nullptr;
  KODI::UTILS::FlightVideoWorkIdentity traceIdentity{
      m_source ? m_source->epoch : 0,
      m_source ? m_source->sequence : 0,
      m_source ? m_source->timelineGeneration : 0,
      workTicket ? workTicket->identity.authorityGeneration : 0,
      workTicket ? workTicket->identity.value : 0,
      workTicket ? static_cast<uint64_t>(workTicket->handle.index) : 0,
      workTicket ? workTicket->handle.generation : 0,
      workTicket ? workTicket->rendererExecutionGeneration : 0,
      m_runtimeGeneration,
      m_backend->ExecutionContext().contextGeneration,
      currentTarget ? currentTarget->Descriptor().identity.targetGeneration : 0,
      m_work ? m_work->workGeneration : 0};
  const auto observer =
      [this, &presentationSource, &currentLifetime, &color, workTicket, referenceWhiteIsSdr,
       alphaOpaque, sourceLifetimeCurrent, renderedSource, preparationAuthority,
       preparationSnapshot, &published, &preparationRetained, &preparationRevoked,
       &publicationStatus](const RendererCompletionReservation& reservation,
                           LibplaceboRenderTargetResource& target, const TargetRenderUseRecord& use,
                           const RendererCompletionToken& completion)
  {
    if (reservation.key.kind != RendererCompletionWorkKind::RENDER || !m_completionProvider ||
        !m_work || !m_source || reservation.key.renderWork != *m_work)
      return;
    if (!sourceLifetimeCurrent || !renderedSource || m_renderFailed)
      return;
    const auto token = m_completionProvider->CompletionToken(reservation);
    if (!token)
      return;
    const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(target);
    if (!physical)
      return;
    VulkanCompletedVideoTargetCandidate candidate{
        *renderedSource,
        reservation.key.renderWork,
        use.content,
        m_backend->ExecutionContext(),
        target.Descriptor().identity.targetGeneration,
        physical->ImageGeneration(),
        *token,
        color,
        referenceWhiteIsSdr,
        alphaOpaque,
        m_signalEnvelope.IsStructurallyValid()
            ? m_signalEnvelope
            : KODI::VIDEO::LinearSignalEnvelope::Unknown(
                  color, target.Descriptor().identity.targetGeneration),
        m_signalEnvelopePolicy,
        workTicket,
        m_qualifiedRpuRenderInputAttached};
    static_cast<void>(completion);
    if (preparationSnapshot)
    {
      if (!preparationAuthority ||
          !preparationAuthority->ValidateVideoPresentationPreparationSnapshot(
              *preparationSnapshot) ||
          preparationAuthority->GetVideoPresentationWorkTicketState(workTicket.value_or(
              KODI::VIDEO::VideoPresentationWorkTicket{})) !=
              KODI::VIDEO::VideoPresentationWorkTicketState::VALID)
      {
        preparationRevoked = true;
        publicationStatus = VulkanCompletedVideoTargetPublicationStatus::STALE_SOURCE;
      }
      else
      {
        publicationStatus = m_publication.RetainForPreparation(
            *m_targetPool, target, candidate, currentLifetime);
        preparationRetained =
            publicationStatus == VulkanCompletedVideoTargetPublicationStatus::SUCCESS ||
            publicationStatus == VulkanCompletedVideoTargetPublicationStatus::ALREADY_CURRENT;
      }
    }
    else
    {
      publicationStatus = m_publication.Publish(*m_targetPool, target, candidate, currentLifetime);
      published = publicationStatus == VulkanCompletedVideoTargetPublicationStatus::SUCCESS;
    }
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::COMPLETION, LOGDEBUG,
        "VULKAN-VIDEO-COMPLETION PUBLICATION_RESULT status={} published={} "
        "source={}:{}:{} presentationSource={}:{}:{} canonicalLifetime={}:{} "
        "sourceLifetimeCurrent={}",
        static_cast<int>(publicationStatus), published, renderedSource->epoch,
        renderedSource->sequence, renderedSource->timelineGeneration, presentationSource.epoch,
        presentationSource.sequence, presentationSource.timelineGeneration, currentLifetime.epoch,
        currentLifetime.timelineGeneration, sourceLifetimeCurrent);
    if (published && candidate.signalEnvelope.IsKnown() &&
        candidate.signalEnvelopePolicy.kind ==
            KODI::VIDEO::LinearSignalEnvelopePolicyKind::HDR10_YUV_PRE_PQ_CONTAINED &&
        KODI::UTILS::VideoDiagnosticControl::ShouldLogCategory(
            KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG) &&
        !g_hdr10ContainmentPublicationDiagnosticEmitted.test_and_set(std::memory_order_relaxed))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
          KODI::UTILS::VideoDiagnosticCategory::COLOR, LOGDEBUG,
          "VULKAN-HDR10-CONTAINMENT phase=PUBLICATION source={}:{}:{} targetGeneration={} "
          "imageGeneration={} envelopeKnown={} minimum={} maximum={} publicationStatus={}",
          candidate.source.epoch, candidate.source.sequence, candidate.source.timelineGeneration,
          candidate.targetGeneration, candidate.imageGeneration, candidate.signalEnvelope.IsKnown(),
          candidate.signalEnvelope.minimumLinearComponent,
          candidate.signalEnvelope.maximumLinearComponent, static_cast<int>(publicationStatus));
    }
  };
  KODI::UTILS::FlightVideoSpan completionPollSpan{
      KODI::UTILS::FlightVideoStage::PRODUCER_COMPLETION_POLL, traceIdentity};
  const auto result = m_executor->MaintainCompletions(
      *m_backend, *m_completionProvider, *m_slots,
      [this](const RendererWorkIdentity& work) { return m_targetPool->Find(work); }, observer);
  completionPollSpan.SetResult(static_cast<uint16_t>(result.status));
  completionPollSpan.Finish();
  if (result.status == RendererCompletionReconcileStatus::PENDING && m_work && m_source)
  {
    ++m_pendingReconcileDiagnosticPolls;
    if (m_pendingReconcileDiagnosticPolls == 1 || m_pendingReconcileDiagnosticPolls % 120 == 0)
    {
      const auto* target = m_targetPool->Find(*m_work);
      const auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target)
                                    : nullptr;
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-VIDEO-COMPLETION RENDER_USE_PENDING polls={} source={}:{}:{} "
          "rendererHandle={} renderSlot={}:{} workGeneration={} executionDomainGeneration={} "
          "targetGeneration={} imageGeneration={} targetFound={} physicalTargetFound={}",
          m_pendingReconcileDiagnosticPolls, m_source->epoch, m_source->sequence,
          m_source->timelineGeneration,
          m_work->resource.primaryHandle ? m_work->resource.primaryHandle->ToString() : "<none>",
          m_work->slot.index, m_work->slot.generation, m_work->workGeneration,
          m_executionDomain.generation, target ? target->Descriptor().identity.targetGeneration : 0,
          physical ? physical->ImageGeneration() : 0, target != nullptr, physical != nullptr);
    }
  }
  if (result.status == RendererCompletionReconcileStatus::SUCCESS &&
      (published || preparationRetained))
  {
    // The exact work, target and source have already been transferred to the
    // immutable publication and the pool's STABLE entry.  Release only the
    // driver call state so the next transaction can obtain fresh identities;
    // the authorities remain the owners of completion and retirement.
    ClearCompletedTransaction();
    ReclaimTargets();
  }
  else if (result.status == RendererCompletionReconcileStatus::SUCCESS && !published &&
           !preparationRetained)
  {
    // A failed render completes like any other GPU work; its target is released, not published.
    if (!sourceLifetimeCurrent || preparationRevoked || m_renderFailed)
    {
      const auto revokedWork = *m_work;
      if (!m_targetPool->RequestRelease(revokedWork))
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR,
            "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_RELEASE_REJECTED "
            "workGeneration={} publicationSuppressed=true",
            revokedWork.workGeneration);
        return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed,
                result.pending, result.contained};
      }

      m_revokedCompletedWork = revokedWork;
      ReclaimTargets();
      const bool targetReclaimed = m_targetPool->Find(revokedWork) == nullptr;
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-VIDEO-COMPLETION outcome=REVOKED_SOURCE_COMPLETED "
          "source={}:{}:{} presentationSource={}:{}:{} canonicalLifetime={}:{} "
          "physicalCompletion=COMPLETE sourceLifetimeCurrent={} "
          "workGeneration={} targetGeneration={} completionObserved=true "
          "publicationSuppressed=true targetReleaseRequested=true targetReclaimed={}",
          m_source ? m_source->epoch : 0, m_source ? m_source->sequence : 0,
          m_source ? m_source->timelineGeneration : 0, presentationSource.epoch,
          presentationSource.sequence, presentationSource.timelineGeneration, currentLifetime.epoch,
          currentLifetime.timelineGeneration, sourceLifetimeCurrent, revokedWork.workGeneration,
          m_targetReservation ? m_targetReservation->targetIdentity.targetGeneration : 0,
          targetReclaimed);
      if (targetReclaimed)
      {
        ClearCompletedTransaction();
        return {RendererCompletionReconcileStatus::CONTAINED, result.completed,
                result.pending, result.contained + 1};
      }
      return {RendererCompletionReconcileStatus::PENDING, result.completed, 1,
              result.contained};
    }

    // Completion was observed, but the immutable publication contract did not
    // accept the candidate. Do not report SUCCESS: the caller must retain the
    // accepted transaction rather than admitting a second one as if ownership
    // had transferred.
    return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed, result.pending,
            result.contained};
  }
  return result;
}
} // namespace KODI::RENDERING::VULKAN
