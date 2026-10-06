/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoGuiCompositeParticipant.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"

#include <gtest/gtest.h>
#include <limits>
#include <utility>

using namespace KODI::VIDEO;

namespace
{
OutputPresentationAuthorization Authorization(uint64_t sequence,
                                              uint64_t rendererGeneration = 1,
                                              uint64_t displayGeneration = 1,
                                              uint64_t settingsGeneration = 1)
{
  return {OutputAuthorizationOwner::PRESENTATION,
          {1, sequence, 1},
          {static_cast<int>(sequence + 1), sequence + 10},
          rendererGeneration,
          displayGeneration,
          settingsGeneration,
          std::nullopt};
}

OutputEnvironmentSnapshot Environment(uint64_t displayGeneration = 1,
                                      uint64_t settingsGeneration = 1,
                                      OutputColorRange range = OutputColorRange::FULL,
                                      float referenceWhite = 203.0F)
{
  OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = range;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = referenceWhite;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = displayGeneration;
  environment.settingsGeneration = settingsGeneration;
  return environment;
}

GuiCompositePreparationRequest Request(uint64_t sequence,
                                       GuiCompositeEncoding encoding = GuiCompositeEncoding::SDR_IN_PQ,
                                       uint64_t rendererGeneration = 1,
                                       uint64_t displayGeneration = 1,
                                       uint64_t settingsGeneration = 1)
{
  const auto environment = Environment(displayGeneration, settingsGeneration);
  return {Authorization(sequence, rendererGeneration, displayGeneration, settingsGeneration), environment,
          {encoding, *environment.guiReferenceWhiteNits, *environment.range}};
}

GuiCompositePreparationRequest RequestWithGuiFacts(uint64_t sequence,
                                                   OutputColorRange range,
                                                   float referenceWhite)
{
  const auto environment = Environment(1, 1, range, referenceWhite);
  return {Authorization(sequence), environment,
          {GuiCompositeEncoding::SDR_IN_PQ, *environment.guiReferenceWhiteNits, *environment.range}};
}

GuiRenderPassTargetObservation Target(uint64_t generation, CSizeInt extent, bool available = true)
{
  return {{generation}, extent, available};
}

GuiContentValidity Validity(uint64_t generation,
                            GuiContentKind content,
                            std::vector<CRectInt> regions)
{
  return {{generation}, content, {std::move(regions)}};
}

GuiCompositeParticipantCandidate Candidate(const GuiCompositePreparationRequest& request,
                                           uint64_t resourceGeneration)
{
  return {request, {resourceGeneration}};
}

GuiCompositePromotionLease ReadyAndQualify(GuiCompositeParticipant& participant,
                                           const GuiCompositePreparationRequest& request,
                                           uint64_t resourceGeneration)
{
  EXPECT_EQ(participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  EXPECT_EQ(participant.ReportPreparation(request, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{resourceGeneration}),
            GuiCompositeParticipantStatus::READY);
  const auto candidate = Candidate(request, resourceGeneration);
  GuiCompositePromotionLease lease;
  EXPECT_EQ(participant.QualifyPromotion(candidate, request.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  return lease;
}

PresentationTargetIdentity Target(uint64_t surface, uint64_t drawable)
{
  const auto projection = PresentationTargetOutputProjection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{surface},
      KODI::WINDOWING::PresentationDrawableGeneration{drawable}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
}
} // namespace

TEST(TestVideoGuiCompositeParticipant, GuiSemanticStateDefaultsToUndefinedAndUnexecuted)
{
  const GuiSemanticState state;
  EXPECT_EQ(state.content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(state.renderExecution.executed);
  EXPECT_EQ(state.composition, GuiCompositionRequirement::NOT_REQUIRED);
}

TEST(TestVideoGuiCompositeParticipant, GuiContentKindHasOnlyLogicalContentValues)
{
  GuiSemanticState state;
  state.content = GuiContentKind::TRANSPARENT;
  EXPECT_EQ(state.content, GuiContentKind::TRANSPARENT);
  state.content = GuiContentKind::VALID;
  EXPECT_EQ(state.content, GuiContentKind::VALID);
}

TEST(TestVideoGuiCompositeParticipant, GuiSemanticFactsRemainIndependent)
{
  const GuiSemanticState persistent{GuiContentKind::VALID, {false},
                                    GuiCompositionRequirement::REQUIRED};
  EXPECT_EQ(persistent.content, GuiContentKind::VALID);
  EXPECT_FALSE(persistent.renderExecution.executed);
  EXPECT_EQ(persistent.composition, GuiCompositionRequirement::REQUIRED);

  const GuiSemanticState transparent{GuiContentKind::TRANSPARENT, {true},
                                     GuiCompositionRequirement::NOT_REQUIRED};
  EXPECT_EQ(transparent.content, GuiContentKind::TRANSPARENT);
  EXPECT_TRUE(transparent.renderExecution.executed);
  EXPECT_EQ(transparent.composition, GuiCompositionRequirement::NOT_REQUIRED);

  const GuiSemanticState validWithoutComposition{GuiContentKind::VALID, {true},
                                                 GuiCompositionRequirement::NOT_REQUIRED};
  EXPECT_EQ(validWithoutComposition.content, GuiContentKind::VALID);
  EXPECT_TRUE(validWithoutComposition.renderExecution.executed);
  EXPECT_EQ(validWithoutComposition.composition, GuiCompositionRequirement::NOT_REQUIRED);
}

TEST(TestVideoGuiCompositeParticipant, ConsumerReadinessRequiresCompletedExactProducer)
{
  const GuiContentValidity validity = Validity(7, GuiContentKind::VALID, {{0, 0, 64, 64}});
  const GuiProducerCompletion incomplete{{7}, false};
  const GuiProducerCompletion complete{{7}, true};
  const GuiConsumerObservation consumer{{7}, true};

  EXPECT_EQ(QualifyGuiConsumerUse(validity, incomplete, consumer),
            GuiConsumerReadinessResult::PRODUCER_INCOMPLETE);
  EXPECT_EQ(QualifyGuiConsumerUse(validity, complete, consumer),
            GuiConsumerReadinessResult::READY);
}

TEST(TestVideoGuiCompositeParticipant, ConsumerReadinessRejectsStaleOrInvalidEvidence)
{
  const GuiProducerCompletion complete{{7}, true};
  const GuiConsumerObservation consumer{{7}, true};
  EXPECT_EQ(QualifyGuiConsumerUse(Validity(8, GuiContentKind::VALID, {{0, 0, 64, 64}}),
                                  complete, consumer),
            GuiConsumerReadinessResult::RESOURCE_MISMATCH);
  EXPECT_EQ(QualifyGuiConsumerUse(Validity(7, GuiContentKind::UNDEFINED, {{0, 0, 64, 64}}),
                                  complete, consumer),
            GuiConsumerReadinessResult::CONTENT_INVALID);
  EXPECT_EQ(QualifyGuiConsumerUse(Validity(7, GuiContentKind::VALID, {{0, 0, 64, 64}}),
                                  complete, GuiConsumerObservation{{7}, false}),
            GuiConsumerReadinessResult::CONSUMER_UNAVAILABLE);
}

TEST(TestVideoGuiCompositeParticipant, ConsumerReadinessDoesNotUseOtherGenerations)
{
  const GuiContentValidity validity = Validity(7, GuiContentKind::VALID, {{0, 0, 64, 64}});
  const GuiConsumerObservation consumer{{7}, true};

  EXPECT_EQ(QualifyGuiConsumerUse(validity, GuiProducerCompletion{{8}, true}, consumer),
            GuiConsumerReadinessResult::RESOURCE_MISMATCH);
  EXPECT_EQ(QualifyGuiConsumerUse(validity, GuiProducerCompletion{{7}, true},
                                   GuiConsumerObservation{{8}, true}),
            GuiConsumerReadinessResult::RESOURCE_MISMATCH);
}

TEST(TestVideoGuiCompositeParticipant, GuiContentDoesNotEncodeParticipantOwnership)
{
  const GuiSemanticState state{GuiContentKind::TRANSPARENT, {true},
                               GuiCompositionRequirement::NOT_REQUIRED};
  GuiCompositeParticipant participant;
  EXPECT_EQ(state.content, GuiContentKind::TRANSPARENT);
  EXPECT_EQ(participant.GetSnapshot().state, GuiCompositeParticipantState::ABSENT);

  const auto enumValue = static_cast<int>(state.content);
  EXPECT_GE(enumValue, static_cast<int>(GuiContentKind::UNDEFINED));
  EXPECT_LE(enumValue, static_cast<int>(GuiContentKind::VALID));
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassClearRequestIsBackendNeutral)
{
  const GuiRenderPassRequest request{{17}, {3840, 2161}, GuiContentKind::UNDEFINED,
                                     GuiRenderPassLoadOperation::CLEAR,
                                     {0.0F, 0.0F, 0.0F, 0.0F},
                                     GuiRenderRegion::FullExtent({3840, 2161})};

  EXPECT_TRUE(request.IsWellFormed());
  EXPECT_EQ(request.target.generation, 17U);
  EXPECT_EQ(request.physicalExtent.Width(), 3840);
  EXPECT_EQ(request.physicalExtent.Height(), 2161);
  EXPECT_EQ(request.initialContent, GuiContentKind::UNDEFINED);
  EXPECT_EQ(request.loadOperation, GuiRenderPassLoadOperation::CLEAR);
  EXPECT_EQ(request.clearValue.alpha, 0.0F);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassLoadRequestIsNotPreservationQualification)
{
  const GuiRenderPassRequest request{{17}, {3840, 2161}, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::LOAD, {},
                                     GuiRenderRegion::FullExtent({3840, 2161})};

  EXPECT_TRUE(request.IsWellFormed());
  EXPECT_EQ(request.initialContent, GuiContentKind::VALID);
  EXPECT_EQ(request.loadOperation, GuiRenderPassLoadOperation::LOAD);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassDontCareDeclaresPriorContentIrrelevant)
{
  const GuiRenderPassRequest request{{17}, {3840, 2161}, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::DONT_CARE, {},
                                     GuiRenderRegion::FullExtent({3840, 2161})};

  EXPECT_TRUE(request.IsWellFormed());
  EXPECT_EQ(request.loadOperation, GuiRenderPassLoadOperation::DONT_CARE);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassTargetGenerationIsExact)
{
  const GuiRenderPassRequest first{{17}, {64, 64}, GuiContentKind::UNDEFINED,
                                   GuiRenderPassLoadOperation::CLEAR, {},
                                   GuiRenderRegion::FullExtent({64, 64})};
  const GuiRenderPassRequest successor{{18}, {64, 64}, GuiContentKind::UNDEFINED,
                                       GuiRenderPassLoadOperation::CLEAR, {},
                                       GuiRenderRegion::FullExtent({64, 64})};

  EXPECT_TRUE(first.IsWellFormed());
  EXPECT_TRUE(successor.IsWellFormed());
  EXPECT_NE(first.target, successor.target);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassContentAndLoadOperationAreIndependent)
{
  GuiRenderPassRequest request{{17}, {64, 64}, GuiContentKind::UNDEFINED,
                               GuiRenderPassLoadOperation::LOAD, {},
                               GuiRenderRegion::FullExtent({64, 64})};
  request.initialContent = GuiContentKind::VALID;
  EXPECT_EQ(request.loadOperation, GuiRenderPassLoadOperation::LOAD);

  request.loadOperation = GuiRenderPassLoadOperation::DONT_CARE;
  EXPECT_EQ(request.initialContent, GuiContentKind::VALID);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassRequiresValidTargetExtentAndClearValue)
{
  GuiRenderPassRequest request{{}, {64, 64}, GuiContentKind::UNDEFINED,
                              GuiRenderPassLoadOperation::CLEAR, {},
                              GuiRenderRegion::FullExtent({64, 64})};
  EXPECT_FALSE(request.IsWellFormed());

  request.target = {17};
  request.physicalExtent = {0, 64};
  EXPECT_FALSE(request.IsWellFormed());

  request.physicalExtent = {64, 64};
  request.clearValue.red = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(request.IsWellFormed());
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassQualifiesPartialLoadFromExactUntouchedCoverage)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest request{{42}, extent, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::LOAD, {}, {{{4, 0, 6, 10}}}};
  const auto target = Target(42, extent);
  const auto prior = Validity(42, GuiContentKind::VALID, {{0, 0, 4, 10}, {6, 0, 10, 10}});

  EXPECT_EQ(QualifyGuiRenderPass(request, target, prior),
            GuiRenderPassQualificationResult::QUALIFIED);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassRejectsMissingUntouchedPixel)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest request{{42}, extent, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::LOAD, {}, {{{4, 0, 6, 10}}}};
  const auto prior = Validity(42, GuiContentKind::VALID, {{0, 0, 4, 9}, {6, 0, 10, 10}});

  EXPECT_EQ(QualifyGuiRenderPass(request, Target(42, extent), prior),
            GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassUsesDisjointCoverageNotBoundingBox)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest request{
      {42}, extent, GuiContentKind::VALID, GuiRenderPassLoadOperation::LOAD, {},
      {{{0, 0, 10, 4}, {0, 6, 10, 10}}}};
  const auto prior = Validity(42, GuiContentKind::VALID, {{0, 0, 4, 10}, {6, 0, 10, 10}});

  EXPECT_EQ(QualifyGuiRenderPass(request, Target(42, extent), prior),
            GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassRejectsUndefinedPriorContent)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest request{{42}, extent, GuiContentKind::UNDEFINED,
                                     GuiRenderPassLoadOperation::LOAD, {},
                                     GuiRenderRegion::FullExtent(extent)};

  EXPECT_EQ(QualifyGuiRenderPass(request, Target(42, extent),
                                 Validity(42, GuiContentKind::UNDEFINED, {{0, 0, 10, 10}})),
            GuiRenderPassQualificationResult::PRIOR_CONTENT_UNDEFINED);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassRejectsIdentityAndExtentMismatch)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest request{{42}, extent, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::LOAD, {},
                                     GuiRenderRegion::FullExtent(extent)};
  const auto prior = Validity(42, GuiContentKind::VALID, {{0, 0, 10, 10}});

  EXPECT_EQ(QualifyGuiRenderPass(request, Target(43, extent), prior),
            GuiRenderPassQualificationResult::TARGET_IDENTITY_MISMATCH);
  EXPECT_EQ(QualifyGuiRenderPass(request, Target(42, {10, 11}), prior),
            GuiRenderPassQualificationResult::EXTENT_MISMATCH);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassClearDoesNotRequirePriorValidity)
{
  const CSizeInt extent{3840, 2161};
  const GuiRenderPassRequest request{{42}, extent, GuiContentKind::UNDEFINED,
                                     GuiRenderPassLoadOperation::CLEAR,
                                     {0.0F, 0.0F, 0.0F, 0.0F},
                                     GuiRenderRegion::FullExtent(extent)};

  EXPECT_EQ(QualifyGuiRenderPass(request, Target(42, extent), {}),
            GuiRenderPassQualificationResult::QUALIFIED);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassRejectsInvalidRegionAndUnavailableTarget)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest invalid{{42}, extent, GuiContentKind::VALID,
                                     GuiRenderPassLoadOperation::LOAD, {}, {{{0, 0, 11, 10}}}};
  const auto prior = Validity(42, GuiContentKind::VALID, {{0, 0, 10, 10}});

  EXPECT_EQ(QualifyGuiRenderPass(invalid, Target(42, extent), prior),
            GuiRenderPassQualificationResult::RENDER_REGION_INVALID);
  const auto partial = GuiRenderPassRequest{{42}, extent, GuiContentKind::VALID,
                                             GuiRenderPassLoadOperation::LOAD, {},
                                             GuiRenderRegion::FullExtent(extent)};
  EXPECT_EQ(QualifyGuiRenderPass(partial, Target(42, extent, false), prior),
            GuiRenderPassQualificationResult::TARGET_UNAVAILABLE);
}

TEST(TestVideoGuiCompositeParticipant, GuiRenderPassDontCareRequiresCompleteReconstruction)
{
  const CSizeInt extent{10, 10};
  const GuiRenderPassRequest partial{{42}, extent, GuiContentKind::UNDEFINED,
                                     GuiRenderPassLoadOperation::DONT_CARE, {}, {{{0, 0, 5, 10}}}};
  const GuiRenderPassRequest full{{42}, extent, GuiContentKind::UNDEFINED,
                                  GuiRenderPassLoadOperation::DONT_CARE, {},
                                  GuiRenderRegion::FullExtent(extent)};

  EXPECT_EQ(QualifyGuiRenderPass(partial, Target(42, extent), {}),
            GuiRenderPassQualificationResult::VALID_REGION_INCOMPLETE);
  EXPECT_EQ(QualifyGuiRenderPass(full, Target(42, extent), {}),
            GuiRenderPassQualificationResult::QUALIFIED);
}

TEST(TestVideoGuiCompositeParticipant, PreparingRequestHasNoPhysicalResourceOrPromotionLease)
{
  GuiCompositeParticipant participant;
  const auto request = Request(1);
  ASSERT_EQ(participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  const auto snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::PREPARING);
  EXPECT_FALSE(snapshot.active);
  EXPECT_TRUE(snapshot.retiring.empty());
  GuiCompositePromotionLease lease;
  EXPECT_EQ(participant.QualifyPromotion(Candidate(request, 1), request.authorization, lease),
            GuiCompositeParticipantStatus::STALE);
  EXPECT_EQ(participant.ReportPreparation(request, GuiCompositeBackendPreparationResult::READY),
            GuiCompositeParticipantStatus::INVALID);
  EXPECT_EQ(participant.ReportPreparation(request, GuiCompositeBackendPreparationResult::FAILED,
                                          GuiCompositeResourceIdentity{1}),
            GuiCompositeParticipantStatus::INVALID);
  EXPECT_EQ(participant.GetSnapshot().state, GuiCompositeParticipantState::PREPARING);
}

TEST(TestVideoGuiCompositeParticipant, ConsumerUseIsExactAndSidecarToGuiResource)
{
  GuiCompositeParticipant participant;
  const auto request = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, request, 101), request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  const PresentationTargetUseCorrelation first{{42}, Target(7, 19)};
  const PresentationTargetUseCorrelation successor{{43}, Target(7, 20)};

  EXPECT_EQ(participant.BeginConsumerUse({101}, first), GuiCompositeParticipantStatus::ACCEPTED);
  EXPECT_EQ(participant.BeginConsumerUse({101}, first), GuiCompositeParticipantStatus::DUPLICATE);
  EXPECT_EQ(participant.BeginConsumerUse({101}, successor), GuiCompositeParticipantStatus::STALE);
  EXPECT_EQ(participant.EndConsumerUse({102}, first), GuiCompositeParticipantStatus::STALE);
  EXPECT_EQ(participant.EndConsumerUse({101}, first), GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_FALSE(participant.GetSnapshot().consumerUse);
}

TEST(TestVideoGuiCompositeParticipant, ConsumerUseRequiresActiveExactResource)
{
  GuiCompositeParticipant participant;
  const auto request = Request(1);
  const PresentationTargetUseCorrelation target{{42}, Target(7, 19)};

  EXPECT_EQ(participant.BeginConsumerUse({101}, target), GuiCompositeParticipantStatus::STALE);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, request, 101), request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  EXPECT_EQ(participant.BeginConsumerUse({102}, target), GuiCompositeParticipantStatus::STALE);
}

TEST(TestVideoGuiCompositeParticipant, ActiveRemainsAuthoritativeUntilExactReplacementCommit)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto b = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  auto snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 101U);
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::PREPARING);

  ASSERT_EQ(participant.ReportPreparation(b, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{102}),
            GuiCompositeParticipantStatus::READY);
  snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 101U);
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::READY);

  GuiCompositePromotionLease bLease;
  const auto bCandidate = Candidate(b, 102);
  ASSERT_EQ(participant.QualifyPromotion(bCandidate, b.authorization, bLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(participant.Commit(bLease, b.authorization), GuiCompositeParticipantStatus::COMMITTED);
  snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 102U);
  ASSERT_EQ(snapshot.retiring.size(), 1U);
  EXPECT_EQ(snapshot.retiring.front().candidate.resource.generation, 101U);
}

TEST(TestVideoGuiCompositeParticipant, RuntimeLocalResourceGenerationsAreOwnerQualified)
{
  GuiCompositeParticipant participant;
  const OutputOwnerInstanceIdentity predecessorOwner{41};
  const OutputOwnerInstanceIdentity successorOwner{42};
  const GuiCompositeResourceIdentity predecessorResource{1, predecessorOwner};
  const GuiCompositeResourceIdentity successorResource{1, successorOwner};
  ASSERT_NE(predecessorResource, successorResource);

  const auto predecessorRequest = Request(1);
  ASSERT_EQ(participant.Request(predecessorRequest), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(predecessorRequest,
                                          GuiCompositeBackendPreparationResult::READY,
                                          predecessorResource),
            GuiCompositeParticipantStatus::READY);
  GuiCompositePromotionLease predecessorLease;
  ASSERT_EQ(participant.QualifyPromotion(
                {predecessorRequest, predecessorResource}, predecessorRequest.authorization,
                predecessorLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(participant.Commit(predecessorLease, predecessorRequest.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto successorRequest = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(successorRequest), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(successorRequest,
                                          GuiCompositeBackendPreparationResult::READY,
                                          successorResource),
            GuiCompositeParticipantStatus::READY);
  GuiCompositePromotionLease successorLease;
  ASSERT_EQ(participant.QualifyPromotion(
                {successorRequest, successorResource}, successorRequest.authorization,
                successorLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(participant.Commit(successorLease, successorRequest.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_FALSE(participant.IsResourceTerminal(predecessorResource));
  EXPECT_FALSE(participant.IsResourceTerminal(successorResource));
  ASSERT_EQ(participant.CompleteRetirement(predecessorResource,
                                           GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_TRUE(participant.IsResourceTerminal(predecessorResource));
  EXPECT_FALSE(participant.IsResourceTerminal(successorResource));
}

TEST(TestVideoGuiCompositeParticipant, FailedOrRevokedRequestCannotRetireActive)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto failed = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(failed), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(failed, GuiCompositeBackendPreparationResult::FAILED),
            GuiCompositeParticipantStatus::ACCEPTED);
  auto snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 101U);
  EXPECT_TRUE(snapshot.retiring.empty());

  const auto revoked = Request(3, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(revoked), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.RevokeRequest(revoked), GuiCompositeParticipantStatus::ACCEPTED);
  snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 101U);
  EXPECT_TRUE(snapshot.retiring.empty());
}

TEST(TestVideoGuiCompositeParticipant, RetirementCompletionIsGenerationQualifiedAndIdempotent)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  const auto b = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, b, 102), b.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_EQ(participant.CompleteRetirement({102}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
  EXPECT_FALSE(participant.IsResourceTerminal({101}));
  EXPECT_EQ(participant.CompleteRetirement({101}, GuiCompositeRetirementCompletion::FAILED),
            GuiCompositeParticipantStatus::RETIRING);
  EXPECT_FALSE(participant.IsResourceTerminal({101}));
  EXPECT_EQ(participant.CompleteRetirement({101}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_TRUE(participant.IsResourceTerminal({101}));
  EXPECT_EQ(participant.CompleteRetirement({101}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
}

TEST(TestVideoGuiCompositeParticipant, StaleAuthorityAndContextLossFailClosedWithoutLosingContract)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto b = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(b, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{102}),
            GuiCompositeParticipantStatus::READY);
  GuiCompositePromotionLease lease;
  const auto staleAuthorization = Authorization(2, 1, 1, 2);
  EXPECT_EQ(participant.QualifyPromotion(Candidate(b, 102), staleAuthorization, lease),
            GuiCompositeParticipantStatus::STALE);
  ASSERT_EQ(participant.RevokeRequest(b), GuiCompositeParticipantStatus::ACCEPTED);

  EXPECT_EQ(participant.MarkActivePhysicalUnavailable({101}), GuiCompositeParticipantStatus::ACCEPTED);
  const auto snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->request.contract.encoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_FALSE(snapshot.activePhysicalResourceAvailable);
}

TEST(TestVideoGuiCompositeParticipant, NewerAuthorizationSupersedesOnlyPreparingRequest)
{
  GuiCompositeParticipant participant;
  const auto older = Request(1);
  const auto newer = Request(2);
  ASSERT_EQ(participant.Request(older), GuiCompositeParticipantStatus::ACCEPTED);
  participant.InvalidateForNewerOutput(newer.authorization);
  EXPECT_EQ(participant.GetSnapshot().state, GuiCompositeParticipantState::ABSENT);
  EXPECT_EQ(participant.Request(newer), GuiCompositeParticipantStatus::ACCEPTED);
  EXPECT_EQ(participant.ReportPreparation(older, GuiCompositeBackendPreparationResult::FAILED),
            GuiCompositeParticipantStatus::STALE);
}

TEST(TestVideoGuiCompositeParticipant, UnsupportedNeverCreatesFakeReadyCandidate)
{
  GuiCompositeParticipant participant;
  const auto request = Request(1);
  ASSERT_EQ(participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  EXPECT_EQ(participant.ReportPreparation(request, GuiCompositeBackendPreparationResult::UNSUPPORTED),
            GuiCompositeParticipantStatus::UNSUPPORTED);
  const auto snapshot = participant.GetSnapshot();
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::ABSENT);
  EXPECT_FALSE(snapshot.active);
  EXPECT_FALSE(snapshot.preparing);
}

TEST(TestVideoGuiCompositeParticipant, EquivalentSuccessorReusesActivePhysicalResource)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto b = Request(2);
  EXPECT_EQ(participant.Request(b), GuiCompositeParticipantStatus::REQUALIFIED);
  const auto beforeCommit = participant.GetSnapshot();
  ASSERT_TRUE(beforeCommit.active);
  EXPECT_EQ(beforeCommit.active->resource.generation, 101U);
  EXPECT_FALSE(beforeCommit.preparing);
  EXPECT_FALSE(beforeCommit.ready);
  EXPECT_TRUE(beforeCommit.requalifying);

  EXPECT_EQ(participant.CommitActiveRequalification(b.authorization),
            GuiCompositeParticipantStatus::REQUALIFIED);
  const auto afterCommit = participant.GetSnapshot();
  ASSERT_TRUE(afterCommit.active);
  EXPECT_EQ(afterCommit.active->resource.generation, 101U);
  EXPECT_TRUE(afterCommit.retiring.empty());
}

TEST(TestVideoGuiCompositeParticipant,
     EquivalentFrameRequalifiesReadyCandidateWithoutReplacingItsPhysicalResource)
{
  GuiCompositeParticipant participant;
  const auto firstFrame = Request(1);
  ASSERT_EQ(participant.Request(firstFrame), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(firstFrame, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{101}),
            GuiCompositeParticipantStatus::READY);

  // This models the observed HDR/Dolby-Vision-like cadence: presentation and
  // render-request identity advance every frame while the output environment
  // and GUI contract remain physically identical. The already-owned FBO/shader
  // bundle must be requalified, not retired and rebuilt.
  const auto secondFrame = Request(2);
  EXPECT_NE(firstFrame.authorization.identity.sequence, secondFrame.authorization.identity.sequence);
  EXPECT_NE(firstFrame.authorization.handle, secondFrame.authorization.handle);
  EXPECT_TRUE(HasSameGuiCompositePhysicalPreparation(firstFrame, secondFrame));
  ASSERT_EQ(participant.Request(secondFrame), GuiCompositeParticipantStatus::REQUALIFIED);

  const auto ready = participant.GetSnapshot();
  ASSERT_TRUE(ready.preparing);
  ASSERT_TRUE(ready.ready);
  EXPECT_EQ(ready.state, GuiCompositeParticipantState::READY);
  EXPECT_EQ(ready.ready->resource.generation, 101U);
  EXPECT_EQ(ready.ready->request.authorization.identity.sequence, 2U);
  EXPECT_TRUE(ready.retiring.empty());

  // The former exact authority cannot publish after the new exact frame has
  // superseded it; the requalified request is the only one that can commit.
  GuiCompositePromotionLease staleLease;
  EXPECT_EQ(participant.QualifyPromotion(Candidate(firstFrame, 101), firstFrame.authorization,
                                         staleLease),
            GuiCompositeParticipantStatus::STALE);

  GuiCompositePromotionLease lease;
  ASSERT_EQ(participant.QualifyPromotion(Candidate(secondFrame, 101),
                                         secondFrame.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(participant.Commit(lease, secondFrame.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  const auto active = participant.GetSnapshot();
  ASSERT_TRUE(active.active);
  EXPECT_EQ(active.active->resource.generation, 101U);
  EXPECT_EQ(active.active->request.authorization.identity.sequence, 2U);
  EXPECT_TRUE(active.retiring.empty());
}

TEST(TestVideoGuiCompositeParticipant, UnavailableActivePhysicalResourceRequiresNewCandidate)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  ASSERT_EQ(participant.MarkActivePhysicalUnavailable({101}),
            GuiCompositeParticipantStatus::ACCEPTED);

  const auto b = Request(2);
  EXPECT_EQ(participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  const auto snapshot = participant.GetSnapshot();
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::PREPARING);
  ASSERT_TRUE(snapshot.preparing);
  EXPECT_FALSE(snapshot.ready);
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 101U);
}

TEST(TestVideoGuiCompositeParticipant, RangeAndReferenceWhiteChangesRequireExactReplacement)
{
  GuiCompositeParticipant participant;
  const auto a = RequestWithGuiFacts(1, OutputColorRange::FULL, 203.0F);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto limited = RequestWithGuiFacts(2, OutputColorRange::LIMITED, 203.0F);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, limited, 102), limited.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  ASSERT_TRUE(participant.GetSnapshot().active);
  EXPECT_EQ(participant.GetSnapshot().active->resource.generation, 102U);

  const auto brighter = RequestWithGuiFacts(3, OutputColorRange::LIMITED, 204.0F);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, brighter, 103), brighter.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  const auto snapshot = participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 103U);
  ASSERT_EQ(snapshot.retiring.size(), 2U);
  EXPECT_EQ(snapshot.retiring[0].candidate.resource.generation, 101U);
  EXPECT_EQ(snapshot.retiring[1].candidate.resource.generation, 102U);
}

TEST(TestVideoGuiCompositeParticipant, QualifiedOrShutdownCandidatesCannotMutateTheLkg)
{
  GuiCompositeParticipant participant;
  const auto a = Request(1);
  ASSERT_EQ(participant.Commit(ReadyAndQualify(participant, a, 101), a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  const auto b = Request(2, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(b, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{102}),
            GuiCompositeParticipantStatus::READY);
  GuiCompositePromotionLease bLease;
  const auto bCandidate = Candidate(b, 102);
  ASSERT_EQ(participant.QualifyPromotion(bCandidate, b.authorization, bLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(participant.RevokeCandidate(bCandidate), GuiCompositeParticipantStatus::RETIRING);
  EXPECT_EQ(participant.Commit(bLease, b.authorization), GuiCompositeParticipantStatus::STALE);
  ASSERT_TRUE(participant.GetSnapshot().active);
  EXPECT_EQ(participant.GetSnapshot().active->resource.generation, 101U);
  EXPECT_EQ(participant.CompleteRetirement({102}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);

  // The coordinator's close/revocation path uses RevokeAll. It must retain
  // exact physical retirement obligations for every live resource rather than
  // silently clearing PREPARING/READY/ACTIVE ownership.
  const auto c = Request(3, GuiCompositeEncoding::SDR_DIRECT);
  ASSERT_EQ(participant.Request(c), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_EQ(participant.ReportPreparation(c, GuiCompositeBackendPreparationResult::READY,
                                          GuiCompositeResourceIdentity{103}),
            GuiCompositeParticipantStatus::READY);
  participant.RevokeAll();
  const auto shutdown = participant.GetSnapshot();
  EXPECT_FALSE(shutdown.preparing);
  EXPECT_FALSE(shutdown.ready);
  EXPECT_FALSE(shutdown.active);
  ASSERT_EQ(shutdown.retiring.size(), 2U);
  EXPECT_EQ(participant.CompleteRetirement({101}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_EQ(participant.CompleteRetirement({103}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_EQ(participant.CompleteRetirement({103}, GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
}
