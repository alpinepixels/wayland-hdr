/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/SourceContributorIdentity.h"
#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "VideoRenderers/VideoPresentationWorkTicket.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

struct AVFrame;
struct AVPacket;
struct VideoPicture;

namespace KODI::VIDEO
{
class QualifiedVideoExecution;
class VideoColorRenderRequest;

enum class FelCaptureOutcome
{
  PENDING,
  PARTIAL,
  INVALIDATED,
};

struct FelCaptureAuthority
{
  VideoSourceLifetimeIdentity sourceLifetime;
  uint64_t rendererExecutionGeneration{};
  uint64_t rendererPolicyGeneration{};
  uint64_t displayGeneration{};
  uint64_t settingsGeneration{};
  // RenderManager's presentation-target namespace. This is deliberately
  // separate from the libplacebo render-target generation captured at P3.
  uint64_t presentationTargetGeneration{};
};

struct FelCaptureContributor
{
  SourceContributorIdentity identity;
  uint32_t decoderEpoch{};
  std::string codec;
  std::string pixelFormat;
  uint32_t width{};
  uint32_t height{};
  uint8_t sampleDepth{};
  uint8_t planeCount{};
  std::string pixelSha256;
  std::string measurementStatus{"UNVERIFIED"};
};

struct FelCapturePacketEvidence
{
  int packedStreamId{-1};
  int blRpuStreamId{-1};
  int enhancementStreamId{-1};
  SourceContributorIdentity baseContributor;
  SourceContributorIdentity enhancementContributor;
  uint64_t packedAccessUnitSize{};
  uint64_t blRpuAccessUnitSize{};
  uint64_t enhancementAccessUnitSize{};
  uint32_t packedDecoderEpoch{};
  uint32_t blRpuDecoderEpoch{};
  uint32_t enhancementDecoderEpoch{};
  bool packedAccessUnitObserved{};
  bool blRpuAccessUnitObserved{};
  bool enhancementAccessUnitObserved{};
};

// Immutable after publication. A PARTIAL result states exactly which stages
// were measured; later production stages are never inferred from earlier ones.
struct FelCaptureSnapshot
{
  uint64_t requestId{};
  FelCaptureOutcome outcome{FelCaptureOutcome::PENDING};
  std::string terminalReason;
  VideoPictureIdentity picture;
  std::string sourceStatus{"UNVERIFIED"};
  FelCaptureContributor baseLayer;
  FelCaptureContributor enhancementLayer;
  std::string baseLayerStatus{"UNVERIFIED"};
  std::string enhancementLayerStatus{"UNVERIFIED"};
  FelCapturePacketEvidence packet;
  uint64_t rpuPayloadSize{};
  std::string rpuSha256;
  std::string rpuStatus{"UNVERIFIED"};
  std::string libplaceboInputStatus{"UNVERIFIED"};
  bool residualInputActive{};
  std::string residualExecutionStatus{"UNVERIFIED"};
  std::string reconstructedPixelStatus{"UNVERIFIED"};
  std::string productionTargetStatus{"UNVERIFIED"};
  std::string compositionStatus{"UNVERIFIED"};
  std::string presentationStatus{"UNCONFIRMED"};
  uint64_t rendererExecutionGeneration{};
  uint8_t renderBackend{};
  uint64_t renderPhysicalDevice{};
  uint64_t renderContextGeneration{};
  uint64_t targetGeneration{};
  uint64_t targetContentGeneration{};
  uint64_t workGeneration{};
  uint64_t feedbackId{};
  uint64_t presentationTargetGeneration{};
  VideoPresentationNativeAttemptIdentity nativeAttempt;
  VideoPresentationOutputIdentity outputIdentity;
  std::string outputFormat;
};

enum class FelCapturePacketStage
{
  PACKED_ACCESS_UNIT,
  BL_RPU_ACCESS_UNIT,
  EL_ACCESS_UNIT,
};

class FelVideoCapture
{
public:
  static FelVideoCapture& GetInstance();
  ~FelVideoCapture();

  [[nodiscard]] uint64_t Begin(FelCaptureAuthority authority);
  void Cancel(uint64_t requestId) noexcept;
  void Invalidate(uint32_t decoderEpoch, uint64_t timelineGeneration,
                  const char* reason) noexcept;
  [[nodiscard]] std::shared_ptr<const FelCaptureSnapshot> GetSnapshot(
      uint64_t requestId) const noexcept;
  [[nodiscard]] bool IsArmedFor(VideoSourceLifetimeIdentity lifetime) const noexcept;

  void ObservePacket(int streamId, const AVPacket& packet,
                     const SourceContributorIdentity& identity, uint32_t decoderEpoch,
                     FelCapturePacketStage stage) noexcept;
  [[nodiscard]] bool ObserveQualifiedPicture(const VideoPicture& picture,
                                             const QualifiedVideoExecution& execution,
                                             const VideoColorRenderRequest& request);
  void ObserveLibplaceboInputs(const VideoPictureIdentity& picture,
                               const QualifiedVideoExecution& execution,
                               const VideoColorRenderRequest& request,
                               uint64_t rendererExecutionGeneration,
                               uint8_t renderBackend,
                               uint64_t renderPhysicalDevice,
                               uint64_t renderContextGeneration,
                               uint64_t targetGeneration,
                               uint64_t targetContentGeneration,
                               uint64_t workGeneration,
                               const char* outputFormat,
                               bool exactDolbyVisionMetadata,
                               bool exactEnhancementLayer);
  void ObserveRenderResult(const VideoPictureIdentity& picture,
                           uint64_t targetGeneration,
                           uint64_t workGeneration,
                           const char* outputFormat,
                           bool renderSubmitted,
                           const char* failureReason);
  void ObservePresentationFeedback(const VideoPresentationPermit& permit,
                                  const VideoPresentationNativeAttemptIdentity& nativeAttempt,
                                  VideoPresentationFeedbackOutcome outcome) noexcept;

private:
  FelVideoCapture();
  struct State;
  std::unique_ptr<State> m_state;
};

} // namespace KODI::VIDEO
