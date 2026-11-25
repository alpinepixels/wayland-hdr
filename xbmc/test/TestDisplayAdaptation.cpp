/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/DisplayAdaptation.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;

namespace
{
using Clock = std::chrono::steady_clock;
constexpr auto kNow = Clock::time_point{std::chrono::seconds{200}};
constexpr auto kMaxAge = std::chrono::seconds{10};

PhysicalOutputSurfaceAssociation Association(std::uint64_t outputLifetime = 2,
                                             std::uint64_t associationGeneration = 5)
{
  PhysicalDisplayOutputAuthority output;
  output.description.backendId = "backend-display-description";
  output.description.displayName = "Monitor name is descriptive only";
  output.stablePhysicalIdentity = BackendScopedDisplayIdentity{"edid-provider", "opaque-panel"};
  output.backendOutputIdentity = {"test-backend", "output-object-3"};
  output.outputLifetime = outputLifetime;
  return {output, {"test-backend", "surface-object-1"}, associationGeneration};
}

PhysicalModeCatalogueIdentity Catalogue(const PhysicalOutputSurfaceAssociation& association,
                                        std::uint64_t generation = 8)
{
  return {association, {"test-backend", "mode-catalogue"}, generation};
}

QualifiedPhysicalDisplayMode Mode(const PhysicalOutputSurfaceAssociation& association,
                                  std::uint64_t catalogueGeneration = 8,
                                  std::int32_t width = 3840,
                                  std::int32_t height = 2160,
                                  std::int32_t refreshMilliHz = 143976,
                                  std::string nativeIdentity = "native-mode-23")
{
  return {{CSizeInt{width, height}, refreshMilliHz, false, false},
          {"test-backend", std::move(nativeIdentity)},
          association,
          Catalogue(association, catalogueGeneration)};
}

QualifiedPhysicalModeInventory Inventory(const PhysicalOutputSurfaceAssociation& association,
                                         std::vector<QualifiedPhysicalDisplayMode> modes,
                                         std::uint64_t catalogueGeneration = 8)
{
  return {association, Catalogue(association, catalogueGeneration),
          DisplayQualificationState::CURRENT, std::move(modes)};
}

PhysicalDisplayModeObservation Observation(const PhysicalOutputSurfaceAssociation& association,
                                           std::int32_t refreshMilliHz = 143976,
                                           std::uint64_t generation = 21,
                                           std::string nativeModeIdentity = "native-mode-23")
{
  return {association,
          {{"test-backend", "physical-observer"}, generation},
          PhysicalDisplayMode{CSizeInt{3840, 2160}, refreshMilliHz, true, false},
          BackendScopedDisplayIdentity{"test-backend", std::move(nativeModeIdentity)},
          kNow - std::chrono::seconds{1},
          DisplayQualificationState::CURRENT};
}

PhysicalDisplayBackendCapabilities Capabilities()
{
  return {true, true, true, true, true};
}

QualifiedPhysicalDisplaySnapshot QualifiedSnapshot(
    const PhysicalOutputSurfaceAssociation& association)
{
  return {Inventory(association, {Mode(association),
                                  Mode(association, 8, 3840, 2160, 120000, "native-mode-60")}),
          Observation(association), Capabilities()};
}

PhysicalDisplayModeIntent AdaptationIntent(const PhysicalOutputSurfaceAssociation& association,
                                           const QualifiedPhysicalDisplayMode& target)
{
  return {{7, 12},
          DisplayModeRequestOrigin::PLAYBACK_POLICY,
          DisplayModeRequestPurpose::PLAYBACK_ADAPTATION,
          PlaybackSessionIdentity{9},
          association,
          target,
          kNow + std::chrono::seconds{5},
          PlaybackContentRevision{4},
          DisplayAdaptationPolicyRevision{6}};
}

PhysicalDisplayTransactionIdentity Transaction(DisplayModeRequestIdentity request)
{
  return {{"test-backend", "native-configuration-owner"}, 3, 14, request};
}
} // namespace

TEST(TestDisplayAdaptation, ExactMilliHertzAndNativeIdentityRemainPartOfModeIdentity)
{
  const auto association = Association();
  const auto fractional = Mode(association);
  const auto integer = Mode(association, 8, 3840, 2160, 144000, "native-mode-23");
  const auto alternateNativeId = Mode(association, 8, 3840, 2160, 143976, "native-mode-alias");
  EXPECT_TRUE(fractional.IsValid());
  EXPECT_TRUE(integer.IsValid());
  EXPECT_FALSE(fractional.SameMode(integer));
  EXPECT_FALSE(fractional.SameMode(alternateNativeId));

  auto observationFlagChange = fractional;
  observationFlagChange.mode.current = true;
  observationFlagChange.mode.preferred = true;
  EXPECT_TRUE(fractional.SameMode(observationFlagChange));
}

TEST(TestDisplayAdaptation, EqualNumericModesOnDifferentOutputLifetimesAreNotInterchangeable)
{
  const auto firstOutput = Association(2, 5);
  const auto secondOutput = Association(3, 5);
  const auto firstMode = Mode(firstOutput);
  const auto secondMode = Mode(secondOutput);

  EXPECT_FALSE(firstMode.SameMode(secondMode));
  EXPECT_FALSE(Inventory(firstOutput, {firstMode}).Contains(secondMode));
}

TEST(TestDisplayAdaptation, DescriptiveOutputNameDoesNotReplaceOrInvalidateAuthority)
{
  auto first = Association();
  auto renamed = first;
  renamed.output.description.displayName = "A different friendly label";

  EXPECT_EQ(first, renamed);
  EXPECT_TRUE(Mode(first).SameMode(Mode(renamed)));
}

TEST(TestDisplayAdaptation, IntentRequiresCurrentExactCatalogueAndOutputAuthority)
{
  const auto association = Association();
  const auto oldTarget = Mode(association, 8);
  const auto intent = AdaptationIntent(association, oldTarget);
  ASSERT_TRUE(intent.IsValid());
  EXPECT_TRUE(intent.IsQualifiedBy(QualifiedSnapshot(association), kNow, kMaxAge));

  const auto newerCatalogueTarget = Mode(association, 9);
  auto newInventory = Inventory(association, {newerCatalogueTarget}, 9);
  ASSERT_TRUE(newInventory.IsCurrent());
  ASSERT_TRUE(newInventory.Contains(newerCatalogueTarget));
  auto snapshot = QualifiedSnapshot(association);
  snapshot.inventory = std::move(newInventory);
  EXPECT_FALSE(intent.IsQualifiedBy(snapshot, kNow, kMaxAge));

  auto otherLifetime = QualifiedSnapshot(Association(4, 5));
  EXPECT_FALSE(intent.IsQualifiedBy(otherLifetime, kNow, kMaxAge));

  auto expired = intent;
  expired.admissionDeadline = kNow - std::chrono::seconds{1};
  EXPECT_TRUE(expired.IsExpired(kNow));
  EXPECT_FALSE(expired.IsQualifiedBy(QualifiedSnapshot(association), kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, CatalogueInventoryAndCurrentModeObservationAreIndependent)
{
  const auto association = Association();
  auto snapshot = QualifiedSnapshot(association);
  const auto inventoryIdentity = snapshot.inventory.catalogue;
  const auto oldObservationIdentity = snapshot.currentObservation->identity;

  snapshot.currentObservation = Observation(association, 120000, 22, "native-mode-60");
  EXPECT_EQ(snapshot.inventory.catalogue, inventoryIdentity);
  EXPECT_NE(snapshot.currentObservation->identity, oldObservationIdentity);
  EXPECT_TRUE(snapshot.CanRequestMode(kNow, kMaxAge));

  snapshot.currentObservation->state = DisplayQualificationState::STALE;
  EXPECT_FALSE(snapshot.HasFreshCurrentMode(kNow, kMaxAge));
  EXPECT_FALSE(snapshot.CanRequestMode(kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, ProvisionalDemuxerFactsDoNotBecomeQualifiedCadence)
{
  PlaybackVideoContentEvidence evidence;
  evidence.session = {9};
  evidence.contentRevision = {4};
  evidence.dimensions = {{VideoContentDimensions{3840, 2160}},
                         PlaybackEvidenceProvenance::CONFIGURED_STREAM,
                         PlaybackEvidenceQualification::QUALIFIED};
  evidence.frameRate = {{ExactPositiveRational{24000, 1001}},
                        PlaybackEvidenceProvenance::DEMUXER_HINT,
                        PlaybackEvidenceQualification::PROVISIONAL};

  ASSERT_TRUE(evidence.IsValid());
  EXPECT_TRUE(evidence.dimensions.IsQualified());
  EXPECT_TRUE(evidence.frameRate.IsProvisional());
  EXPECT_FALSE(evidence.frameRate.IsQualified());
  EXPECT_FALSE(evidence.effectivePresentationCadence.value.has_value());

  auto promotedDemuxerHint = evidence;
  promotedDemuxerHint.frameRate.qualification = PlaybackEvidenceQualification::QUALIFIED;
  EXPECT_FALSE(promotedDemuxerHint.frameRate.IsQualified());
  EXPECT_FALSE(promotedDemuxerHint.IsValid());

  auto guessedEffectiveCadence = evidence;
  guessedEffectiveCadence.effectivePresentationCadence = {{ExactPositiveRational{24000, 1001}},
                                                          PlaybackEvidenceProvenance::DEMUXER_HINT,
                                                          PlaybackEvidenceQualification::QUALIFIED};
  EXPECT_FALSE(guessedEffectiveCadence.IsValid());

  evidence.effectivePresentationCadence = {{ExactPositiveRational{48000, 1001}},
                                           PlaybackEvidenceProvenance::FIELD_REALIZATION,
                                           PlaybackEvidenceQualification::QUALIFIED};
  EXPECT_TRUE(evidence.IsValid());
  EXPECT_TRUE(evidence.effectivePresentationCadence.IsQualified());
  const ExactPositiveRational ntscRate{24000, 1001};
  const ExactPositiveRational integerRate{24, 1};
  EXPECT_FALSE(ntscRate.Equivalent(integerRate));
}

TEST(TestDisplayAdaptation, InconsistentEvidenceQualificationIsRejected)
{
  PlaybackVideoContentEvidence evidence;
  evidence.session = {9};
  evidence.contentRevision = {4};
  evidence.frameRate = {{ExactPositiveRational{25, 1}},
                        PlaybackEvidenceProvenance::DEMUXER_HINT,
                        PlaybackEvidenceQualification::UNKNOWN};

  EXPECT_FALSE(evidence.IsValid());
}

TEST(TestDisplayAdaptation, PolicyCarriesExistingAdjustmentWhitelistAndOverrideInputs)
{
  DisplayAdaptationPolicy policy;
  policy.revision = {3};
  policy.refreshAdjustment = DisplayRefreshAdjustmentMode::ON_START_STOP;
  policy.whitelistEligibility = VideoModeWhitelistEligibility::ELIGIBLE;
  policy.doubleRefreshRatePreferred = true;
  policy.allowThreeToTwoPulldown = false;
  policy.advancedOverrides.push_back({23.976f, 23.976f, 47.952f, 48.0f, false});

  EXPECT_TRUE(policy.IsValid());
  policy.refreshAdjustment = static_cast<DisplayRefreshAdjustmentMode>(255);
  EXPECT_FALSE(policy.IsValid());
}

TEST(TestDisplayAdaptation, RequestPurposeRequiresMatchingOriginAndSessionAuthority)
{
  const auto association = Association();
  const auto target = Mode(association);
  auto adaptation = AdaptationIntent(association, target);
  EXPECT_TRUE(adaptation.IsValid());

  auto restoration = adaptation;
  restoration.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
  restoration.purpose = DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
  restoration.contentRevision.reset();
  EXPECT_TRUE(restoration.IsValid());

  restoration.origin = DisplayModeRequestOrigin::PLAYBACK_POLICY;
  EXPECT_FALSE(restoration.IsValid());

  auto manual = adaptation;
  manual.origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  manual.purpose = DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE;
  manual.session.reset();
  manual.contentRevision.reset();
  manual.policyRevision.reset();
  EXPECT_TRUE(manual.IsValid());
}

TEST(TestDisplayAdaptation, AcknowledgementIsNotPhysicalVerification)
{
  const DisplayModeRequestIdentity request{7, 12};
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = request;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::ACKNOWLEDGED;
  outcome.transaction = Transaction(request);
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;

  ASSERT_TRUE(outcome.IsValid());
  EXPECT_TRUE(outcome.HasOutstandingNativeReconciliation());
  EXPECT_FALSE(outcome.IsPhysicallyVerified());
  EXPECT_TRUE(outcome.MatchesIntent(AdaptationIntent(Association(), Mode(Association()))));

  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.verifiedPhysicalState = Observation(Association(), 143976, 22, "native-mode-23");
  EXPECT_TRUE(outcome.IsValid());
  EXPECT_TRUE(outcome.IsPhysicallyVerified());
  EXPECT_FALSE(outcome.HasOutstandingNativeReconciliation());
  EXPECT_TRUE(outcome.HasOutstandingNativeConfiguration());
  EXPECT_FALSE(outcome.CanStartAnotherNativeTransaction());
  EXPECT_TRUE(outcome.MatchesIntent(AdaptationIntent(Association(), Mode(Association()))));
  EXPECT_FALSE(outcome.MatchesIntent(AdaptationIntent(
      Association(), Mode(Association(), 8, 3840, 2160, 120000, "native-mode-60"))));

  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  EXPECT_TRUE(outcome.IsPhysicallyVerified());
  EXPECT_FALSE(outcome.HasOutstandingNativeConfiguration());
  EXPECT_TRUE(outcome.CanStartAnotherNativeTransaction());
}

TEST(TestDisplayAdaptation, SubmittedFailureRequiresBackendResolutionAndOwnerRelease)
{
  const DisplayModeRequestIdentity request{7, 12};
  PhysicalDisplayTransactionOutcome failedBeforeSubmission;
  failedBeforeSubmission.request = request;
  failedBeforeSubmission.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_BEFORE_SUBMISSION;
  EXPECT_TRUE(failedBeforeSubmission.IsValid());
  EXPECT_TRUE(failedBeforeSubmission.CanStartAnotherNativeTransaction());

  PhysicalDisplayTransactionOutcome failedAfterSubmission;
  failedAfterSubmission.request = request;
  failedAfterSubmission.outcome =
      PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  failedAfterSubmission.transaction = Transaction(request);
  failedAfterSubmission.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK,
      *failedAfterSubmission.transaction, std::nullopt};
  failedAfterSubmission.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  ASSERT_TRUE(failedAfterSubmission.IsValid());
  EXPECT_FALSE(failedAfterSubmission.HasOutstandingNativeReconciliation());
  EXPECT_TRUE(failedAfterSubmission.HasOutstandingNativeConfiguration());
  EXPECT_FALSE(failedAfterSubmission.CanStartAnotherNativeTransaction());

  failedAfterSubmission.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  EXPECT_TRUE(failedAfterSubmission.IsValid());
  EXPECT_TRUE(failedAfterSubmission.CanStartAnotherNativeTransaction());

  auto unproven = failedAfterSubmission;
  unproven.resolutionEvidence.reset();
  EXPECT_FALSE(unproven.IsValid());

  failedAfterSubmission.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  failedAfterSubmission.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::POST_ACKNOWLEDGEMENT_PHYSICAL_MISMATCH,
      *failedAfterSubmission.transaction, Observation(Association(), 120000, 22, "native-mode-60")};
  EXPECT_TRUE(failedAfterSubmission.IsValid());
  EXPECT_TRUE(
      failedAfterSubmission.MatchesIntent(AdaptationIntent(Association(), Mode(Association()))));
}

TEST(TestDisplayAdaptation, SubmittedCancellationRequiresChangedOutputEvidence)
{
  const auto original = Association();
  const DisplayModeRequestIdentity request{7, 12};
  PhysicalDisplayTransactionOutcome cancelled;
  cancelled.request = request;
  cancelled.outcome = PhysicalDisplayTransactionOutcomeKind::CANCELLED_AFTER_SUBMISSION_RESOLVED;
  cancelled.transaction = Transaction(request);

  auto replacement = Association(3, 6);
  replacement.output.stablePhysicalIdentity =
      BackendScopedDisplayIdentity{"edid-provider", "replacement-panel"};
  replacement.output.backendOutputIdentity = {"test-backend", "output-object-4"};
  replacement.presentationSurfaceIdentity = {"test-backend", "surface-object-2"};
  cancelled.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::OUTPUT_AUTHORITY_REPLACED, *cancelled.transaction,
      Observation(replacement)};
  cancelled.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;

  const auto intent = AdaptationIntent(original, Mode(original));
  EXPECT_TRUE(cancelled.IsValid());
  EXPECT_TRUE(cancelled.MatchesIntent(intent));

  auto sameOutput = cancelled;
  sameOutput.resolutionEvidence->physicalObservation = Observation(original);
  EXPECT_TRUE(sameOutput.IsValid());
  EXPECT_FALSE(sameOutput.MatchesIntent(intent));

  auto localTimeout = cancelled;
  localTimeout.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  localTimeout.resolutionEvidence.reset();
  localTimeout.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  EXPECT_TRUE(localTimeout.IsValid());
  EXPECT_TRUE(localTimeout.HasOutstandingNativeReconciliation());
  EXPECT_FALSE(localTimeout.CanStartAnotherNativeTransaction());
}

TEST(TestDisplayAdaptation, ExpiryAndPreSubmissionSupersessionDifferFromUnresolvedSubmission)
{
  const DisplayModeRequestIdentity request{7, 12};
  PhysicalDisplayTransactionOutcome expired;
  expired.request = request;
  expired.outcome = PhysicalDisplayTransactionOutcomeKind::EXPIRED_BEFORE_SUBMISSION;
  EXPECT_TRUE(expired.IsValid());
  EXPECT_FALSE(expired.HasOutstandingNativeReconciliation());

  PhysicalDisplayTransactionOutcome unresolved;
  unresolved.request = request;
  unresolved.outcome = PhysicalDisplayTransactionOutcomeKind::UNRESOLVED_AFTER_SUBMISSION;
  unresolved.transaction = Transaction(request);
  unresolved.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  EXPECT_TRUE(unresolved.IsValid());
  EXPECT_TRUE(unresolved.HasOutstandingNativeReconciliation());

  auto invalid = expired;
  invalid.transaction = Transaction(request);
  EXPECT_FALSE(invalid.IsValid());
}

TEST(TestDisplayAdaptation, SessionProgressCannotReplaceOriginalPhysicalBaseline)
{
  const auto association = Association();
  const auto original = Observation(association, 144000, 21, "native-mode-24");
  auto session = PlaybackDisplaySessionContract::Begin({9}, original, {4}, kNow, kMaxAge);
  ASSERT_TRUE(session);

  PlaybackDisplaySessionProgress progress;
  progress.contentRevision = {5};
  progress.lastKodiVerifiedMode =
      KodiVerifiedPhysicalDisplayMode{{9},
                                      Mode(association, 8, 3840, 2160, 120000, "native-mode-60"),
                                      Transaction({7, 12}),
                                      Observation(association, 120000, 22, "native-mode-60")};
  progress.pendingRequest = PlaybackSessionRequestIdentity{{9}, {7, 13}};
  progress.submittedTransaction = PlaybackSessionTransactionIdentity{{9}, Transaction({7, 12})};
  progress.restorationObligation = true;
  auto advanced = session->WithProgress(progress);
  ASSERT_TRUE(advanced);

  const PlaybackSessionIdentity expectedSession{9};
  EXPECT_EQ(advanced->Session(), expectedSession);
  EXPECT_EQ(advanced->OriginalPhysicalState(), session->OriginalPhysicalState());
  EXPECT_EQ(advanced->OriginalPhysicalState().currentMode->refreshMilliHz, 144000);
  EXPECT_EQ(advanced->Progress().lastKodiVerifiedMode->mode.mode.refreshMilliHz, 120000);
  EXPECT_TRUE(advanced->Progress().restorationObligation);

  progress.pendingRequest->session = {10};
  EXPECT_FALSE(session->WithProgress(progress));
}

TEST(TestDisplayAdaptation, SessionProgressRequiresSamePhysicalDisplayAcrossSurfaceRebind)
{
  const auto originalAssociation = Association();
  auto session = PlaybackDisplaySessionContract::Begin({9}, Observation(originalAssociation), {4},
                                                       kNow, kMaxAge);
  ASSERT_TRUE(session);

  auto reboundAssociation = originalAssociation;
  reboundAssociation.output.backendOutputIdentity = {"test-backend", "output-object-4"};
  reboundAssociation.output.outputLifetime = 7;
  reboundAssociation.presentationSurfaceIdentity = {"test-backend", "surface-object-2"};
  reboundAssociation.associationGeneration = 6;

  PlaybackDisplaySessionProgress progress;
  progress.contentRevision = {5};
  progress.lastKodiVerifiedMode = KodiVerifiedPhysicalDisplayMode{
      {9},
      Mode(reboundAssociation, 8, 3840, 2160, 120000, "native-mode-60"),
      Transaction({7, 12}),
      Observation(reboundAssociation, 120000, 22, "native-mode-60")};
  ASSERT_TRUE(session->WithProgress(progress));

  auto unrelated = reboundAssociation;
  unrelated.output.stablePhysicalIdentity =
      BackendScopedDisplayIdentity{"edid-provider", "unrelated-panel"};
  progress.lastKodiVerifiedMode->mode = Mode(unrelated, 8, 3840, 2160, 120000, "native-mode-60");
  progress.lastKodiVerifiedMode->observation = Observation(unrelated, 120000, 22, "native-mode-60");
  EXPECT_FALSE(session->WithProgress(progress));
}

TEST(TestDisplayAdaptation, CurrentModeAdmissionRequiresExactInventoryWitness)
{
  const auto association = Association();
  auto snapshot = QualifiedSnapshot(association);
  ASSERT_TRUE(snapshot.CanRequestMode(kNow, kMaxAge));

  snapshot.currentObservation->currentNativeModeIdentity =
      BackendScopedDisplayIdentity{"test-backend", "unknown-native-mode"};
  EXPECT_FALSE(snapshot.CanRequestMode(kNow, kMaxAge));

  snapshot.currentObservation->currentNativeModeIdentity =
      BackendScopedDisplayIdentity{"test-backend", "native-mode-23"};
  snapshot.currentObservation->currentMode->refreshMilliHz = 120000;
  EXPECT_FALSE(snapshot.CanRequestMode(kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, SessionCannotCaptureAnUnqualifiedOrStaleBaseline)
{
  auto stale = Observation(Association());
  stale.state = DisplayQualificationState::STALE;
  EXPECT_FALSE(PlaybackDisplaySessionContract::Begin({9}, stale, {4}, kNow, kMaxAge));

  auto missingMode = Observation(Association());
  missingMode.currentMode.reset();
  EXPECT_FALSE(PlaybackDisplaySessionContract::Begin({9}, missingMode, {4}, kNow, kMaxAge));

  auto missingNativeModeIdentity = Observation(Association());
  missingNativeModeIdentity.currentNativeModeIdentity.reset();
  EXPECT_FALSE(
      PlaybackDisplaySessionContract::Begin({9}, missingNativeModeIdentity, {4}, kNow, kMaxAge));
}
