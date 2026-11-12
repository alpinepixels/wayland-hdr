/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FelVideoCapture.h"

#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "VideoColorRenderExecution.h"
#include "VideoColorRenderRequest.h"
#include "VideoRenderers/RendererQualifiedExecution.h"
#include "utils/Digest.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <utility>

extern "C"
{
#include <libavutil/pixdesc.h>
}

namespace KODI::VIDEO
{
namespace
{
constexpr std::size_t MAX_PACKET_IDENTITIES = 256;
constexpr uint64_t MAX_PACKET_OBSERVATIONS = 4096;
constexpr std::size_t MAX_RPU_FINGERPRINT_BYTES = 4 * 1024 * 1024;

struct ContributorKey
{
  uint64_t sequence{};
  uint64_t timeline{};
  friend bool operator<(const ContributorKey& lhs, const ContributorKey& rhs) noexcept
  {
    return lhs.timeline < rhs.timeline ||
           (lhs.timeline == rhs.timeline && lhs.sequence < rhs.sequence);
  }
};

std::string HashBytes(const uint8_t* data, std::size_t size)
{
  if (!data || size == 0 || size > MAX_RPU_FINGERPRINT_BYTES)
    return {};
  return KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, data, size);
}

FelCaptureContributor DescribeContributor(int pixelFormat, int width, int height,
                                          uint32_t decoderEpoch,
                                          SourceContributorIdentity identity)
{
  FelCaptureContributor result;
  result.identity = identity;
  result.decoderEpoch = decoderEpoch;
  result.codec = "UNVERIFIED_CODEC_AND_BACKEND_NOT_PUBLISHED";
  result.width = width > 0 ? static_cast<uint32_t>(width) : 0;
  result.height = height > 0 ? static_cast<uint32_t>(height) : 0;
  const auto format = static_cast<AVPixelFormat>(pixelFormat);
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  const char* name = av_get_pix_fmt_name(format);
  result.pixelFormat = name ? name : "unknown";
  if (!desc || width <= 0 || height <= 0)
  {
    result.measurementStatus = "UNVERIFIED_INVALID_OR_UNKNOWN_PIXEL_FORMAT";
    return result;
  }

  const int planeCount = av_pix_fmt_count_planes(format);
  if (planeCount <= 0 || planeCount > 4)
  {
    result.measurementStatus = "UNVERIFIED_UNKNOWN_PLANE_LAYOUT";
    return result;
  }
  result.planeCount = static_cast<uint8_t>(planeCount);
  for (unsigned int component = 0; component < desc->nb_components; ++component)
    result.sampleDepth =
        std::max(result.sampleDepth, static_cast<uint8_t>(desc->comp[component].depth));
  result.measurementStatus = "UNVERIFIED_PIXEL_BYTES_NOT_READ_DURING_LIVE_CAPTURE";
  return result;
}

FelCaptureContributor HashPrimary(const VideoPicture& picture)
{
  const auto& layout = picture.sourceColorState.layout;
  return DescribeContributor(static_cast<int>(layout.pixelFormat),
                             static_cast<int>(layout.visibleWidth),
                             static_cast<int>(layout.visibleHeight), picture.identity.epoch,
                             picture.sourceContributorIdentity);
}

FelCaptureContributor HashSecondary(const VideoPicture& picture)
{
  FelCaptureContributor result;
  if (!picture.enhancementContributor)
  {
    result.measurementStatus = "NOT_MEASURED_MISSING_CONTRIBUTOR";
    return result;
  }
  const auto& contributor = *picture.enhancementContributor;
  const AVFrame* frame = contributor.GetDecodedFrame();
  if (!frame)
  {
    result.identity = contributor.GetIdentity();
    result.decoderEpoch = contributor.GetFacts().decoderEpoch;
    result.measurementStatus = "UNVERIFIED_DECODED_FRAME_ABSENT";
    return result;
  }
  return DescribeContributor(frame->format, frame->width, frame->height,
                             contributor.GetFacts().decoderEpoch, contributor.GetIdentity());
}
} // namespace

struct FelVideoCapture::State
{
  struct PacketFacts
  {
    int packedStreamId{-1};
    int blRpuStreamId{-1};
    int enhancementStreamId{-1};
    uint64_t packedSize{};
    uint64_t blRpuSize{};
    uint64_t elSize{};
    uint32_t packedDecoderEpoch{};
    uint32_t blRpuDecoderEpoch{};
    uint32_t elDecoderEpoch{};
    bool packedObserved{};
    bool blRpuObserved{};
    bool elObserved{};
  };

  struct Request
  {
    uint64_t id{};
    FelCaptureAuthority authority;
    std::map<ContributorKey, PacketFacts> packets;
    uint64_t packetCount{};
    bool selected{};
    VideoPictureIdentity selectedPicture;
    bool inputsObserved{};
    bool renderResultObserved{};
    FelCaptureSnapshot draft;
  };

  mutable std::mutex mutex;
  std::optional<Request> request;
  std::shared_ptr<const FelCaptureSnapshot> published;
  uint64_t nextId{};
  std::atomic_bool armed{false};
  std::atomic_bool trackingSelected{false};
};

FelVideoCapture::FelVideoCapture() : m_state(std::make_unique<State>())
{
}

FelVideoCapture::~FelVideoCapture() = default;

FelVideoCapture& FelVideoCapture::GetInstance()
{
  static FelVideoCapture capture;
  return capture;
}

uint64_t FelVideoCapture::Begin(FelCaptureAuthority authority)
{
  std::lock_guard lock(m_state->mutex);
  const uint64_t id = ++m_state->nextId;
  State::Request request;
  request.id = id;
  request.authority = authority;
  request.draft.requestId = id;
  m_state->published.reset();
  if (!authority.sourceLifetime.IsValid() || authority.rendererExecutionGeneration == 0 ||
      authority.rendererPolicyGeneration == 0 || authority.displayGeneration == 0 ||
      authority.settingsGeneration == 0)
  {
    request.draft.outcome = FelCaptureOutcome::PARTIAL;
    request.draft.terminalReason = !authority.sourceLifetime.IsValid()
                                      ? "NO_CURRENT_PLAYBACK_GENERATION"
                                      : "EXACT_RENDERER_OR_POLICY_GENERATION_UNAVAILABLE";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(request.draft);
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
    return id;
  }
  m_state->request = std::move(request);
  m_state->armed = true;
  m_state->trackingSelected = false;
  return id;
}

void FelVideoCapture::Cancel(uint64_t requestId) noexcept
{
  std::lock_guard lock(m_state->mutex);
  if (m_state->request && m_state->request->id == requestId)
  {
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
  }
  if (m_state->published && m_state->published->requestId == requestId)
    m_state->published.reset();
}

void FelVideoCapture::Invalidate(uint32_t decoderEpoch,
                                 uint64_t timelineGeneration,
                                 const char* reason) noexcept
{
  std::lock_guard lock(m_state->mutex);
  if (!m_state->request)
    return;
  const auto& lifetime = m_state->request->authority.sourceLifetime;
  if (lifetime.epoch == decoderEpoch && lifetime.timelineGeneration == timelineGeneration)
    return;
  auto partial = m_state->request->draft;
  partial.outcome = FelCaptureOutcome::INVALIDATED;
  partial.terminalReason = reason ? reason : "PLAYBACK_GENERATION_CHANGED";
  m_state->published = std::make_shared<const FelCaptureSnapshot>(std::move(partial));
  m_state->request.reset();
  m_state->armed = false;
  m_state->trackingSelected = false;
}

std::shared_ptr<const FelCaptureSnapshot> FelVideoCapture::GetSnapshot(uint64_t requestId) const noexcept
{
  std::lock_guard lock(m_state->mutex);
  return m_state->published && m_state->published->requestId == requestId
             ? m_state->published
             : nullptr;
}

bool FelVideoCapture::IsArmedFor(VideoSourceLifetimeIdentity lifetime) const noexcept
{
  if (!m_state->armed.load(std::memory_order_acquire))
    return false;
  std::lock_guard lock(m_state->mutex);
  return m_state->armed.load(std::memory_order_relaxed) && m_state->request &&
         m_state->request->authority.sourceLifetime == lifetime;
}

void FelVideoCapture::ObservePacket(int streamId,
                                    const AVPacket& packet,
                                    const SourceContributorIdentity& identity,
                                    uint32_t decoderEpoch,
                                    FelCapturePacketStage stage) noexcept
{
  if (!m_state->armed.load(std::memory_order_acquire) || !identity.IsValid() || !packet.data ||
      packet.size <= 0)
    return;
  std::lock_guard lock(m_state->mutex);
  if (!m_state->request || m_state->request->selected ||
      m_state->request->authority.sourceLifetime.timelineGeneration != identity.timelineGeneration)
    return;
  auto& request = *m_state->request;
  auto& facts = request.packets[{identity.packetSequence, identity.timelineGeneration}];
  ++request.packetCount;
  switch (stage)
  {
    case FelCapturePacketStage::PACKED_ACCESS_UNIT:
      facts.packedStreamId = streamId;
      facts.packedSize = static_cast<uint64_t>(packet.size);
      facts.packedDecoderEpoch = decoderEpoch;
      facts.packedObserved = true;
      break;
    case FelCapturePacketStage::BL_RPU_ACCESS_UNIT:
      facts.blRpuStreamId = streamId;
      facts.blRpuSize = static_cast<uint64_t>(packet.size);
      facts.blRpuDecoderEpoch = decoderEpoch;
      facts.blRpuObserved = true;
      break;
    case FelCapturePacketStage::EL_ACCESS_UNIT:
      facts.enhancementStreamId = streamId;
      facts.elSize = static_cast<uint64_t>(packet.size);
      facts.elDecoderEpoch = decoderEpoch;
      facts.elObserved = true;
      break;
  }
  while (request.packets.size() > MAX_PACKET_IDENTITIES)
    request.packets.erase(request.packets.begin());
  if (request.packetCount >= MAX_PACKET_OBSERVATIONS)
  {
    request.draft.outcome = FelCaptureOutcome::PARTIAL;
    request.draft.terminalReason = "FINITE_PACKET_BUDGET_EXHAUSTED_BEFORE_EXACT_FEL_FRAME";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(request.draft);
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
  }
}

bool FelVideoCapture::ObserveQualifiedPicture(const VideoPicture& picture,
                                             const QualifiedVideoExecution& execution,
                                             const VideoColorRenderRequest& requestData)
{
  const auto* admittedRequest = execution.ProcessRequest();
  if (!m_state->armed.load(std::memory_order_acquire) || !picture.identity.IsPresentationAdmissible() ||
      admittedRequest != &requestData || requestData.identity != picture.identity ||
      !picture.enhancementContributor || !execution.contributors.enhancement ||
      execution.contributors.primary != picture.sourceContributorIdentity ||
      execution.contributors.enhancement->identity != picture.enhancementContributor->GetIdentity() ||
      execution.contributors.enhancement->decoderEpoch !=
          picture.enhancementContributor->GetFacts().decoderEpoch ||
      picture.sourceColorState.classification != VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
      !picture.sourceColorState.dolbyVision ||
      picture.sourceColorState.dolbyVision->profile != 7 ||
      !picture.sourceColorState.dolbyVision->enhancementLayerPresent ||
      picture.sourceColorState.dolbyVision->residualRequirement !=
          DolbyVisionResidualRequirement::REQUIRED ||
      !requestData.source.dolbyVision || requestData.source.dolbyVision->profile != 7 ||
      !requestData.source.dolbyVision->enhancementLayerPresent ||
      requestData.source.dolbyVision->residualRequirement !=
          DolbyVisionResidualRequirement::REQUIRED ||
      picture.doviRpuData.empty() ||
      requestData.source.dynamicMetadata.dolbyVisionRpu.payload != picture.doviRpuData ||
      !requestData.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata() ||
      !picture.sourceColorState.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata() ||
      picture.sourceColorState.dynamicMetadata.dolbyVisionRpu.payload != picture.doviRpuData)
  {
    return false;
  }

  const VideoSourceLifetimeIdentity lifetime = VideoSourceLifetimeIdentity::FromPicture(picture.identity);
  uint64_t requestId{};
  {
    std::lock_guard lock(m_state->mutex);
    if (!m_state->request || m_state->request->selected ||
        m_state->request->authority.sourceLifetime != lifetime)
      return false;
    requestId = m_state->request->id;
  }

  // Hash the two real decoded contributors once, while their exact production
  // owners are live and before the importer is allowed to consume them.
  FelCaptureContributor bl = HashPrimary(picture);
  FelCaptureContributor el = HashSecondary(picture);
  const std::string rpuHash = HashBytes(picture.doviRpuData.data(), picture.doviRpuData.size());

  std::lock_guard lock(m_state->mutex);
  if (!m_state->request || m_state->request->id != requestId || m_state->request->selected)
    return false;
  auto& current = *m_state->request;
  current.selected = true;
  current.selectedPicture = picture.identity;
  current.draft.picture = picture.identity;
  current.draft.baseLayer = std::move(bl);
  current.draft.enhancementLayer = std::move(el);
  current.draft.rpuPayloadSize = picture.doviRpuData.size();
  current.draft.rpuSha256 = rpuHash;
  current.draft.rpuStatus =
      rpuHash.empty()
          ? picture.doviRpuData.size() > MAX_RPU_FINGERPRINT_BYTES
                ? "VALID_EXACT_FRAME_FINGERPRINT_SKIPPED_SIZE_LIMIT"
                : "REJECTED_OR_ABSENT"
          : "VALID_EXACT_FRAME";
  current.draft.sourceStatus = "DOLBY_VISION_PROFILE_7_FEL_EXACT_FRAME";
  current.draft.baseLayerStatus = picture.videoBuffer
                                      ? "DECODED_EXACT_PRIMARY_CONTRIBUTOR"
                                      : "UNVERIFIED_PRIMARY_BUFFER_ABSENT";
  current.draft.enhancementLayerStatus = picture.enhancementContributor->GetDecodedFrame()
                                            ? "DECODED_EXACT_ENHANCEMENT_CONTRIBUTOR"
                                            : "UNVERIFIED_ENHANCEMENT_FRAME_ABSENT";
  const ContributorKey primaryKey{picture.sourceContributorIdentity.packetSequence,
                                  picture.sourceContributorIdentity.timelineGeneration};
  // Captured packets are keyed by the access unit they were observed in, which
  // is the contributor's provenance rather than its association.
  const ContributorKey enhancementKey{
      picture.enhancementContributor->GetSourcePacketIdentity().packetSequence,
      picture.enhancementContributor->GetSourcePacketIdentity().timelineGeneration};
  current.draft.packet.baseContributor = picture.sourceContributorIdentity;
  current.draft.packet.enhancementContributor =
      picture.enhancementContributor->GetSourcePacketIdentity();
  const auto primaryPacket = current.packets.find(primaryKey);
  if (primaryPacket != current.packets.end() &&
      primaryPacket->second.packedDecoderEpoch == current.draft.baseLayer.decoderEpoch)
  {
    current.draft.packet.packedStreamId = primaryPacket->second.packedStreamId;
    current.draft.packet.packedAccessUnitSize = primaryPacket->second.packedSize;
    current.draft.packet.packedDecoderEpoch = primaryPacket->second.packedDecoderEpoch;
    current.draft.packet.packedAccessUnitObserved = primaryPacket->second.packedObserved;
  }
  if (primaryPacket != current.packets.end() &&
      primaryPacket->second.blRpuDecoderEpoch == current.draft.baseLayer.decoderEpoch)
  {
    current.draft.packet.blRpuStreamId = primaryPacket->second.blRpuStreamId;
    current.draft.packet.blRpuAccessUnitSize = primaryPacket->second.blRpuSize;
    current.draft.packet.blRpuDecoderEpoch = primaryPacket->second.blRpuDecoderEpoch;
    current.draft.packet.blRpuAccessUnitObserved = primaryPacket->second.blRpuObserved;
  }
  const auto enhancementPacket = current.packets.find(enhancementKey);
  if (enhancementPacket != current.packets.end() &&
      enhancementPacket->second.elDecoderEpoch == current.draft.enhancementLayer.decoderEpoch)
  {
    current.draft.packet.enhancementStreamId = enhancementPacket->second.enhancementStreamId;
    current.draft.packet.enhancementAccessUnitSize = enhancementPacket->second.elSize;
    current.draft.packet.enhancementDecoderEpoch = enhancementPacket->second.elDecoderEpoch;
    current.draft.packet.enhancementAccessUnitObserved = enhancementPacket->second.elObserved;
  }
  m_state->armed = false;
  m_state->trackingSelected = true;
  return true;
}

void FelVideoCapture::ObserveLibplaceboInputs(const VideoPictureIdentity& picture,
                                              const QualifiedVideoExecution& execution,
                                              const VideoColorRenderRequest& requestData,
                                              uint64_t rendererExecutionGeneration,
                                              uint8_t renderBackend,
                                              uint64_t renderPhysicalDevice,
                                              uint64_t renderContextGeneration,
                                              uint64_t targetGeneration,
                                              uint64_t targetContentGeneration,
                                              uint64_t workGeneration,
                                              const char* outputFormat,
                                              bool exactDolbyVisionMetadata,
                                              bool exactEnhancementLayer)
{
  if (!m_state->trackingSelected.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(m_state->mutex);
  if (!m_state->request || !m_state->request->selected ||
      m_state->request->selectedPicture != picture || m_state->request->inputsObserved)
    return;
  m_state->request->inputsObserved = true;
  auto& request = *m_state->request;
  const auto& authority = request.authority;
  const bool generationsMatch =
      authority.rendererExecutionGeneration == rendererExecutionGeneration &&
      authority.rendererPolicyGeneration == requestData.rendererGeneration &&
      authority.displayGeneration == requestData.displayGeneration &&
      authority.settingsGeneration == requestData.settingsGeneration;
  const bool contributorsMatch =
      requestData.identity == picture && execution.Identity() &&
      *execution.Identity() == picture && execution.ProcessRequest() == &requestData &&
      execution.contributors.primary == request.draft.baseLayer.identity &&
      execution.contributors.enhancement &&
      execution.contributors.enhancement->identity == request.draft.enhancementLayer.identity &&
      execution.contributors.enhancement->decoderEpoch ==
          request.draft.enhancementLayer.decoderEpoch;
  request.draft.rendererExecutionGeneration = rendererExecutionGeneration;
  request.draft.renderBackend = renderBackend;
  request.draft.renderPhysicalDevice = renderPhysicalDevice;
  request.draft.renderContextGeneration = renderContextGeneration;
  request.draft.targetGeneration = targetGeneration;
  request.draft.targetContentGeneration = targetContentGeneration;
  request.draft.workGeneration = workGeneration;
  request.draft.outputFormat = outputFormat ? outputFormat : "unknown";
  request.draft.libplaceboInputStatus = generationsMatch && contributorsMatch &&
                                                exactDolbyVisionMetadata && exactEnhancementLayer
                                            ? "BOUND_TO_EXACT_PRODUCTION_FRAME"
                                            : "REJECTED_IDENTITY_OR_GENERATION_MISMATCH";
  request.draft.residualInputActive = exactDolbyVisionMetadata;
  request.draft.outcome = FelCaptureOutcome::PARTIAL;
  request.draft.terminalReason = "AWAITING_RENDER_SUBMISSION_AND_EXACT_PRESENTATION_FEEDBACK";
  request.draft.residualExecutionStatus = "UNVERIFIED_AWAITING_RENDER_SUBMISSION";
  request.draft.reconstructedPixelStatus = "UNVERIFIED_NO_TRUSTED_VDR_REFERENCE";
  request.draft.productionTargetStatus = "UNVERIFIED_NO_P5_PIXEL_READBACK";
  request.draft.compositionStatus = "UNVERIFIED_NO_P6_PIXEL_LINEAGE";
  request.draft.presentationStatus = "UNCONFIRMED_NO_P7_FEEDBACK_JOIN";
  if (!generationsMatch || !contributorsMatch || !exactDolbyVisionMetadata ||
      !exactEnhancementLayer)
  {
    request.draft.outcome = FelCaptureOutcome::INVALIDATED;
    request.draft.terminalReason = !generationsMatch
                                       ? "RENDERER_OR_POLICY_GENERATION_MISMATCH"
                                       : !contributorsMatch
                                             ? "LIBPLACEBO_CONTRIBUTOR_IDENTITY_MISMATCH"
                                             : !exactDolbyVisionMetadata
                                                   ? "DOLBY_VISION_METADATA_NOT_BOUND"
                                                   : "ENHANCEMENT_LAYER_NOT_BOUND";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(request.draft);
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
  }
}

void FelVideoCapture::ObserveRenderResult(const VideoPictureIdentity& picture,
                                          uint64_t targetGeneration,
                                          uint64_t workGeneration,
                                          const char* outputFormat,
                                          bool renderSubmitted,
                                          const char* failureReason)
{
  if (!m_state->trackingSelected.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(m_state->mutex);
  if (!m_state->request || !m_state->request->selected ||
      m_state->request->selectedPicture != picture || m_state->request->renderResultObserved)
    return;
  m_state->request->renderResultObserved = true;
  auto& draft = m_state->request->draft;
  if (draft.libplaceboInputStatus != "BOUND_TO_EXACT_PRODUCTION_FRAME")
  {
    draft.outcome = FelCaptureOutcome::PARTIAL;
    draft.terminalReason = "P3_EXACT_LIBPLACEBO_INPUT_BINDING_NOT_ESTABLISHED";
    draft.residualExecutionStatus = "UNVERIFIED_NO_QUALIFIED_P3_INPUT_BINDING";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
    m_state->request.reset();
    m_state->trackingSelected = false;
    return;
  }
  if (draft.targetGeneration != targetGeneration || draft.workGeneration != workGeneration)
  {
    draft.outcome = FelCaptureOutcome::INVALIDATED;
    draft.terminalReason = "P3_P4_RENDER_TARGET_OR_WORK_IDENTITY_MISMATCH";
    draft.productionTargetStatus = "UNVERIFIED_RENDER_TARGET_OR_WORK_IDENTITY_MISMATCH";
    draft.presentationStatus = "UNCONFIRMED";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
    m_state->request.reset();
    m_state->trackingSelected = false;
    return;
  }
  draft.targetGeneration = targetGeneration;
  draft.workGeneration = workGeneration;
  if (outputFormat && outputFormat[0] != '\0')
    draft.outputFormat = outputFormat;
  if (renderSubmitted)
  {
    draft.residualExecutionStatus = "LIBPLACEBO_RENDER_SUBMITTED_GPU_COMPLETION_PENDING";
    draft.productionTargetStatus = "EXACT_PRODUCTION_TARGET_CONTENT_SUBMISSION_ACCEPTED";
    return;
  }
  draft.outcome = FelCaptureOutcome::PARTIAL;
  draft.terminalReason = failureReason ? failureReason : "EXACT_FRAME_RENDER_NOT_SUBMITTED";
  draft.residualExecutionStatus = "NOT_SUBMITTED";
  draft.productionTargetStatus = "UNVERIFIED_RENDER_NOT_SUBMITTED";
  m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
  m_state->request.reset();
  m_state->trackingSelected = false;
}

void FelVideoCapture::ObservePresentationFeedback(
    const VideoPresentationPermit& permit,
    const VideoPresentationNativeAttemptIdentity& nativeAttempt,
    VideoPresentationFeedbackOutcome outcome) noexcept
{
  if (!m_state->trackingSelected.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(m_state->mutex);
  if (!m_state->request || !m_state->request->selected ||
      m_state->request->selectedPicture != permit.source || !permit.IsValid() ||
      permit.rendererExecutionGeneration != m_state->request->draft.rendererExecutionGeneration ||
      permit.output.source != m_state->request->selectedPicture)
    return;
  auto& draft = m_state->request->draft;
  if (!nativeAttempt.IsValid())
  {
    draft.outcome = FelCaptureOutcome::PARTIAL;
    draft.terminalReason = "FEEDBACK_WITHOUT_EXACT_NATIVE_ATTEMPT_IDENTITY";
    draft.presentationStatus = "UNCONFIRMED_NATIVE_ATTEMPT_IDENTITY_UNAVAILABLE";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
    return;
  }
  const auto expectedPresentationTarget =
      m_state->request->authority.presentationTargetGeneration;
  if (expectedPresentationTarget != 0 &&
      expectedPresentationTarget != permit.presentationTargetGeneration)
  {
    draft.outcome = FelCaptureOutcome::INVALIDATED;
    draft.terminalReason = "PRESENTATION_TARGET_GENERATION_CHANGED";
    draft.presentationStatus = "UNVERIFIED_TARGET_GENERATION_MISMATCH";
    m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
    m_state->request.reset();
    m_state->armed = false;
    m_state->trackingSelected = false;
    return;
  }
  draft.feedbackId = permit.feedbackId;
  draft.presentationTargetGeneration = permit.presentationTargetGeneration;
  draft.nativeAttempt = nativeAttempt;
  draft.outputIdentity = permit.output;
  draft.presentationStatus = outcome == VideoPresentationFeedbackOutcome::PRESENTED
                                 ? "CONFIRMED_EXACT_PRESENTED_FEEDBACK"
                                 : "DISCARDED_EXACT_FEEDBACK";
  draft.residualExecutionStatus = outcome == VideoPresentationFeedbackOutcome::PRESENTED
                                      ? "RENDER_REACHED_EXACT_PRESENTED_OUTPUT_PIXEL_CONTRIBUTION_UNVERIFIED"
                                      : draft.residualExecutionStatus;
  draft.outcome = FelCaptureOutcome::PARTIAL;
  draft.terminalReason = outcome == VideoPresentationFeedbackOutcome::PRESENTED
                             ? "P7_PRESENTED_PIXEL_CORRECTNESS_UNVERIFIED"
                             : "EXACT_OUTPUT_DISCARDED";
  draft.compositionStatus = "UNVERIFIED_NO_EXACT_COMPOSITION_RESOURCE_ID_IN_PRESENT_PERMIT";
  m_state->published = std::make_shared<const FelCaptureSnapshot>(draft);
  m_state->request.reset();
  m_state->armed = false;
  m_state->trackingSelected = false;
}

} // namespace KODI::VIDEO
