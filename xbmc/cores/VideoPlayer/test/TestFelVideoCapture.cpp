/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/FelVideoCapture.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"

extern "C"
{
#include <libavutil/frame.h>
}

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
FelCaptureAuthority MakeAuthority(uint32_t epoch = 7, uint64_t timeline = 11)
{
  FelCaptureAuthority authority;
  authority.sourceLifetime = {epoch, timeline};
  authority.rendererExecutionGeneration = 13;
  authority.rendererPolicyGeneration = 17;
  authority.displayGeneration = 19;
  authority.settingsGeneration = 23;
  return authority;
}

class CTestPrimaryBuffer final : public CVideoBuffer
{
public:
  CTestPrimaryBuffer() : CVideoBuffer(1) {}

  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override
  {
    planes[0] = m_y.data();
    planes[1] = m_u.data();
    planes[2] = m_v.data();
  }

  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override
  {
    strides[0] = 2;
    strides[1] = 1;
    strides[2] = 1;
  }

private:
  std::array<uint8_t, 4> m_y{1, 2, 3, 4};
  std::array<uint8_t, 1> m_u{5};
  std::array<uint8_t, 1> m_v{6};
};

std::shared_ptr<const SecondaryVideoContributorFrame> MakeFelEnhancement(
    SourceContributorIdentity identity, uint32_t decoderEpoch)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  if (!frame)
    return {};
  frame->format = AV_PIX_FMT_YUV420P;
  frame->width = 2;
  frame->height = 2;
  if (av_frame_get_buffer(frame.get(), 1) < 0)
    return {};
  auto created = SecondaryVideoContributorFrame::Create(identity, std::move(frame), {}, std::nullopt,
                                                        decoderEpoch);
  if (!created.IsCreated())
    return {};
  return std::make_shared<SecondaryVideoContributorFrame>(std::move(*created.contributor));
}

VideoColorRenderRequest MakeFelRequest(const VideoPictureIdentity& identity)
{
  VideoColorRenderRequest request;
  request.identity = identity;
  request.handle = {1, 9};
  request.rendererGeneration = 17;
  request.rendererExecutionGeneration = 13;
  request.displayGeneration = 19;
  request.settingsGeneration = 23;
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  request.source.dolbyVision = {7, 9, 1, true, true,
                                DolbyVisionResidualRequirement::REQUIRED,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  request.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3, 4}};
  return request;
}

void SetFelPictureFacts(VideoPicture& picture)
{
  picture.identity = {7, 42, 11};
  picture.sourceContributorIdentity = {101, 11};
  picture.sourceColorState.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  picture.sourceColorState.dolbyVision = {7, 9, 1, true, true,
                                          DolbyVisionResidualRequirement::REQUIRED,
                                          DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  picture.sourceColorState.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3, 4}};
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  picture.sourceColorState.layout.pixelFormat = AV_PIX_FMT_YUV420P;
  picture.sourceColorState.layout.visibleWidth = 2;
  picture.sourceColorState.layout.visibleHeight = 2;
  picture.sourceColorState.layout.planeCount = 3;
  picture.sourceColorState.layout.sampleDepth = 8;
  picture.doviRpuData = {1, 2, 3, 4};
}

VideoPresentationPermit MakePermit(const VideoPictureIdentity& source)
{
  PresentationTargetIdentity presentationTarget;
  presentationTarget.surface.generation = 2;
  presentationTarget.drawable.value = 3;
  presentationTarget.output = {OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                               OutputColorTransfer::PQ, OutputColorRange::FULL,
                               OutputEncoding::PQ_BT2020};
  presentationTarget.formatAlpha = {PresentationTargetComponentModel::RGB,
                                    PresentationTargetPrecisionRequirement::UNKNOWN,
                                    PresentationTargetAlphaRequirement::UNKNOWN};

  VideoPresentationWorkTicket ticket;
  ticket.identity = {31, 32};
  ticket.source = source;
  ticket.handle = {0, 1};
  ticket.timelineGeneration = source.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 33;
  ticket.rendererLifecycleGeneration = 34;
  ticket.rendererExecutionGeneration = 13;
  ticket.runtimeOwnerIdentity = 35;
  ticket.runtimeGeneration = 36;
  ticket.executionContextGeneration = 37;
  ticket.presentationTargetGeneration = 41;
  ticket.presentationTargetIdentity = presentationTarget;
  ticket.outputPolicyAuthorityIdentity = 42;
  ticket.outputPolicyGeneration = 43;
  ticket.rendererPolicyGeneration = 17;
  ticket.displayPolicyGeneration = 19;
  ticket.settingsPolicyGeneration = 23;

  VideoPresentationPermit permit;
  permit.identity = {44, 45};
  permit.workTicket = ticket;
  permit.workTicketIdentity = ticket.identity;
  permit.source = source;
  permit.handle = ticket.handle;
  permit.timelineGeneration = ticket.timelineGeneration;
  permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
  permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
  permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
  permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
  permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
  permit.runtimeGeneration = ticket.runtimeGeneration;
  permit.executionContextGeneration = ticket.executionContextGeneration;
  permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
  permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
  permit.output = {ticket.identity, source, 46, 47, 1, 48, 49, 50, 37, 35, 36,
                   std::nullopt};
  permit.feedbackId = 51;
  return permit;
}
} // namespace

TEST(FelVideoCaptureTest, WindowRequestArmsForOnlyItsPlaybackLifetime)
{
  auto& capture = FelVideoCapture::GetInstance();
  const auto authority = MakeAuthority();
  const uint64_t request = capture.Begin(authority);

  ASSERT_NE(request, 0u);
  EXPECT_TRUE(capture.IsArmedFor(authority.sourceLifetime));
  EXPECT_FALSE(capture.IsArmedFor({authority.sourceLifetime.epoch + 1,
                                  authority.sourceLifetime.timelineGeneration}));
  EXPECT_FALSE(capture.GetSnapshot(request));

  capture.Cancel(request);
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));
  EXPECT_FALSE(capture.GetSnapshot(request));
}

TEST(FelVideoCaptureTest, GenerationChangePublishesImmutablePartialAndDisarms)
{
  auto& capture = FelVideoCapture::GetInstance();
  const auto authority = MakeAuthority();
  const uint64_t request = capture.Begin(authority);
  capture.Invalidate(authority.sourceLifetime.epoch,
                     authority.sourceLifetime.timelineGeneration + 1, "SEEK");

  const auto snapshot = capture.GetSnapshot(request);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->outcome, FelCaptureOutcome::INVALIDATED);
  EXPECT_EQ(snapshot->terminalReason, "SEEK");
  EXPECT_EQ(snapshot->presentationStatus, "UNCONFIRMED");
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));
  EXPECT_EQ(capture.GetSnapshot(request), snapshot);

  capture.Cancel(request);
  EXPECT_FALSE(capture.GetSnapshot(request));
}

TEST(FelVideoCaptureTest, ReopeningStartsANewUniqueRequest)
{
  auto& capture = FelVideoCapture::GetInstance();
  const auto authority = MakeAuthority();
  const uint64_t first = capture.Begin(authority);
  capture.Cancel(first);
  const uint64_t second = capture.Begin(authority);

  EXPECT_NE(first, second);
  EXPECT_TRUE(capture.IsArmedFor(authority.sourceLifetime));
  EXPECT_FALSE(capture.GetSnapshot(first));

  capture.Cancel(second);
}

TEST(FelVideoCaptureTest, MissingGenerationAuthorityProducesExplicitPartialResult)
{
  auto& capture = FelVideoCapture::GetInstance();
  auto authority = MakeAuthority();
  authority.rendererExecutionGeneration = 0;
  const uint64_t request = capture.Begin(authority);

  const auto snapshot = capture.GetSnapshot(request);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->outcome, FelCaptureOutcome::PARTIAL);
  EXPECT_EQ(snapshot->terminalReason, "EXACT_RENDERER_OR_POLICY_GENERATION_UNAVAILABLE");
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));

  capture.Cancel(request);
}

TEST(FelVideoCaptureTest, PacketObservationBudgetTerminatesWithExplicitPartialResult)
{
  auto& capture = FelVideoCapture::GetInstance();
  const auto authority = MakeAuthority();
  const uint64_t request = capture.Begin(authority);
  AVPacket packet{};
  const uint8_t bytes[]{0x01};
  packet.data = const_cast<uint8_t*>(bytes);
  packet.size = sizeof(bytes);
  for (uint64_t sequence = 1; sequence <= 4096; ++sequence)
  {
    capture.ObservePacket(1, packet, {sequence, authority.sourceLifetime.timelineGeneration},
                          authority.sourceLifetime.epoch,
                          FelCapturePacketStage::PACKED_ACCESS_UNIT);
  }

  const auto snapshot = capture.GetSnapshot(request);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->outcome, FelCaptureOutcome::PARTIAL);
  EXPECT_EQ(snapshot->terminalReason,
            "FINITE_PACKET_BUDGET_EXHAUSTED_BEFORE_EXACT_FEL_FRAME");
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));
  capture.Cancel(request);
}

TEST(FelVideoCaptureTest, ExactDecodedFelFrameIsSampledOnceAndRemainsPartialUntilTerminalEvent)
{
  auto& capture = FelVideoCapture::GetInstance();
  const auto authority = MakeAuthority(7, 11);
  auto captureAuthority = authority;
  captureAuthority.presentationTargetGeneration = 41;
  const uint64_t requestId = capture.Begin(captureAuthority);

  CTestPrimaryBuffer primaryBuffer;
  VideoPicture picture;
  SetFelPictureFacts(picture);
  picture.videoBuffer = &primaryBuffer;
  picture.enhancementContributor = MakeFelEnhancement({101, 11}, 5);
  ASSERT_TRUE(picture.enhancementContributor);

  auto request = MakeFelRequest(picture.identity);
  EnhancedVideoContributorExecutionFacts enhancement;
  enhancement.identity = picture.enhancementContributor->GetIdentity();
  enhancement.decoderEpoch = picture.enhancementContributor->GetFacts().decoderEpoch;
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = picture.sourceContributorIdentity;
  contributors.enhancement = enhancement;
  auto execution = QualifiedVideoExecution::Process(request, contributors);
  const auto* admittedRequest = execution.ProcessRequest();
  ASSERT_NE(admittedRequest, nullptr);

  // The EL decoder has its own epoch. Its exact contributor packet remains
  // attributable even though that epoch differs from the primary playback epoch.
  AVPacket enhancementPacket{};
  const uint8_t packetBytes[]{1, 2, 3};
  enhancementPacket.data = const_cast<uint8_t*>(packetBytes);
  enhancementPacket.size = sizeof(packetBytes);
  capture.ObservePacket(-1, enhancementPacket, {101, 11}, 5,
                        FelCapturePacketStage::EL_ACCESS_UNIT);

  auto foreignRequest = MakeFelRequest({7, 43, 11});
  auto foreignExecution = QualifiedVideoExecution::Process(foreignRequest, contributors);
  ASSERT_NE(foreignExecution.ProcessRequest(), nullptr);
  EXPECT_FALSE(capture.ObserveQualifiedPicture(
      picture, foreignExecution, *foreignExecution.ProcessRequest()));

  auto mismatchedRpuRequest = MakeFelRequest(picture.identity);
  mismatchedRpuRequest.source.dynamicMetadata.dolbyVisionRpu.payload = {9, 9, 9};
  auto mismatchedRpuExecution =
      QualifiedVideoExecution::Process(mismatchedRpuRequest, contributors);
  ASSERT_NE(mismatchedRpuExecution.ProcessRequest(), nullptr);
  EXPECT_FALSE(capture.ObserveQualifiedPicture(
      picture, mismatchedRpuExecution, *mismatchedRpuExecution.ProcessRequest()));
  EXPECT_TRUE(capture.IsArmedFor(authority.sourceLifetime));

  ASSERT_TRUE(capture.ObserveQualifiedPicture(picture, execution, *admittedRequest));
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));
  EXPECT_FALSE(capture.GetSnapshot(requestId));

  EXPECT_FALSE(capture.ObserveQualifiedPicture(picture, execution, *admittedRequest));
  EXPECT_FALSE(capture.GetSnapshot(requestId));

  capture.ObserveLibplaceboInputs(picture.identity, execution, *admittedRequest, 13, 2, 0xabc,
                                  4, 77, 88, 99, "rgba16f", true, true);
  EXPECT_FALSE(capture.GetSnapshot(requestId));
  capture.ObserveRenderResult(picture.identity, 77, 99, "rgba16f", true, nullptr);
  EXPECT_FALSE(capture.GetSnapshot(requestId));

  auto foreignPermit = MakePermit({7, 43, 11});
  capture.ObservePresentationFeedback(
      foreignPermit, {37, 2, 3, 5, 52}, VideoPresentationFeedbackOutcome::PRESENTED);
  EXPECT_FALSE(capture.GetSnapshot(requestId));

  const auto permit = MakePermit(picture.identity);
  ASSERT_TRUE(permit.IsValid());
  capture.ObservePresentationFeedback(
      permit, {37, 2, 3, 5, 53}, VideoPresentationFeedbackOutcome::PRESENTED);
  const auto snapshot = capture.GetSnapshot(requestId);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->outcome, FelCaptureOutcome::PARTIAL);
  EXPECT_EQ(snapshot->picture, picture.identity);
  EXPECT_EQ(snapshot->sourceStatus, "DOLBY_VISION_PROFILE_7_FEL_EXACT_FRAME");
  EXPECT_EQ(snapshot->baseLayer.identity, picture.sourceContributorIdentity);
  EXPECT_EQ(snapshot->enhancementLayer.identity, picture.enhancementContributor->GetIdentity());
  EXPECT_EQ(snapshot->baseLayer.measurementStatus,
            "UNVERIFIED_PIXEL_BYTES_NOT_READ_DURING_LIVE_CAPTURE");
  EXPECT_EQ(snapshot->enhancementLayer.measurementStatus,
            "UNVERIFIED_PIXEL_BYTES_NOT_READ_DURING_LIVE_CAPTURE");
  EXPECT_TRUE(snapshot->packet.enhancementAccessUnitObserved);
  EXPECT_EQ(snapshot->packet.enhancementDecoderEpoch, 5u);
  EXPECT_FALSE(snapshot->rpuSha256.empty());
  EXPECT_EQ(snapshot->rpuStatus, "VALID_EXACT_FRAME");
  EXPECT_EQ(snapshot->libplaceboInputStatus, "BOUND_TO_EXACT_PRODUCTION_FRAME");
  EXPECT_EQ(snapshot->residualExecutionStatus,
            "RENDER_REACHED_EXACT_PRESENTED_OUTPUT_PIXEL_CONTRIBUTION_UNVERIFIED");
  EXPECT_EQ(snapshot->reconstructedPixelStatus, "UNVERIFIED_NO_TRUSTED_VDR_REFERENCE");
  EXPECT_EQ(snapshot->presentationStatus, "CONFIRMED_EXACT_PRESENTED_FEEDBACK");
  EXPECT_EQ(snapshot->feedbackId, 51u);
  EXPECT_EQ(snapshot->nativeAttempt.serial, 53u);

  capture.ObservePresentationFeedback(
      permit, {37, 2, 3, 5, 54}, VideoPresentationFeedbackOutcome::PRESENTED);
  EXPECT_EQ(capture.GetSnapshot(requestId), snapshot);
  EXPECT_FALSE(capture.IsArmedFor(authority.sourceLifetime));

  capture.Cancel(requestId);
}
