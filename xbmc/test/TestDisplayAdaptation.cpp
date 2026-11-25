/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/DisplayModeSelector.h"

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
                                  std::string nativeIdentity = "native-mode-23",
                                  bool current = false,
                                  bool preferred = false)
{
  return {{CSizeInt{width, height}, refreshMilliHz, current, preferred},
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

QualifiedPhysicalDisplaySnapshot SnapshotWithModes(
    const PhysicalOutputSurfaceAssociation& association,
    std::vector<QualifiedPhysicalDisplayMode> modes,
    std::int32_t currentMilliHz,
    const std::string& currentNativeIdentity,
    std::uint64_t catalogueGeneration = 8,
    PhysicalDisplayBackendCapabilities capabilities = Capabilities())
{
  return {Inventory(association, std::move(modes), catalogueGeneration),
          Observation(association, currentMilliHz, 21, currentNativeIdentity), capabilities};
}

PlaybackVideoContentEvidence Content(std::uint64_t numerator, std::uint64_t denominator = 1)
{
  PlaybackVideoContentEvidence content;
  content.session = {9};
  content.contentRevision = {4};
  const ExactPositiveRational rate{numerator, denominator};
  content.frameRate = {{rate},
                       PlaybackEvidenceProvenance::CONFIGURED_STREAM,
                       PlaybackEvidenceQualification::QUALIFIED};
  content.effectivePresentationCadence = {
      {rate}, PlaybackEvidenceProvenance::DECODER_OUTPUT, PlaybackEvidenceQualification::QUALIFIED};
  return content;
}

DisplayAdaptationPolicy Policy(
    DisplayRefreshAdjustmentMode adjustment = DisplayRefreshAdjustmentMode::ALWAYS)
{
  DisplayAdaptationPolicy policy;
  policy.revision = {6};
  policy.refreshAdjustment = adjustment;
  policy.whitelistEligibility = VideoModeWhitelistEligibility::NOT_CONFIGURED;
  policy.allowThreeToTwoPulldown = true;
  return policy;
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
  policy.whitelistEligibility = VideoModeWhitelistEligibility::NOT_EVALUATED;
  policy.unresolvedWhitelistEntryCount = 1;
  policy.doubleRefreshRatePreferred = true;
  policy.allowThreeToTwoPulldown = false;
  policy.advancedOverrides.push_back({23.976f, 23.976f, 47.952f, 48.0f, false});

  EXPECT_TRUE(policy.IsValid());
  policy.refreshAdjustment = static_cast<DisplayRefreshAdjustmentMode>(255);
  EXPECT_FALSE(policy.IsValid());
}

TEST(TestDisplayAdaptation, ExistingSettingsValuesMapToSharedPolicyWithoutChangingIdentifiers)
{
  const std::vector<std::pair<int, DisplayRefreshAdjustmentMode>> cases{
      {0, DisplayRefreshAdjustmentMode::OFF},
      {1, DisplayRefreshAdjustmentMode::ALWAYS},
      {2, DisplayRefreshAdjustmentMode::ON_START_STOP},
      {3, DisplayRefreshAdjustmentMode::ON_START}};
  DisplayAdaptationPolicyRevision revision{1};
  for (const auto& [setting, expected] : cases)
  {
    DisplayAdaptationSettingsValues values;
    values.refreshAdjustmentSetting = setting;
    const auto policy = BuildDisplayAdaptationPolicy(values, revision, std::nullopt);
    ASSERT_TRUE(policy);
    EXPECT_EQ(policy->refreshAdjustment, expected);
    EXPECT_EQ(policy->whitelistEligibility, VideoModeWhitelistEligibility::NOT_CONFIGURED);
    EXPECT_TRUE(policy->doubleRefreshRatePreferred);
    EXPECT_TRUE(policy->allowThreeToTwoPulldown);
  }
  DisplayAdaptationSettingsValues invalid;
  invalid.refreshAdjustmentSetting = 4;
  EXPECT_FALSE(BuildDisplayAdaptationPolicy(invalid, revision, std::nullopt));
}

TEST(TestDisplayAdaptation, OffPolicyProducesNoAutomaticSelection)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 120000, "native-120");
  const auto snapshot = SnapshotWithModes(association, {current}, 120000, "native-120");
  DisplayAdaptationSettingsValues values;
  values.refreshAdjustmentSetting = 0;
  const auto policy = BuildDisplayAdaptationPolicy(values, {1}, snapshot);
  ASSERT_TRUE(policy);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_TRUE(decision.IsValid());
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::NONE);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::ADAPTATION_DISABLED);
  EXPECT_FALSE(decision.selectedMode);
}

TEST(TestDisplayAdaptation, PolicyRevisionChangesOnlyWhenRelevantSettingsChange)
{
  DisplayAdaptationPolicyRevisionTracker tracker;
  DisplayAdaptationSettingsValues values;
  const auto first = tracker.Observe(values);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->value, 1u);
  EXPECT_EQ(tracker.Observe(values), first);
  values.doubleRefreshRatePreferred = true;
  const auto changed = tracker.Observe(values);
  ASSERT_TRUE(changed);
  EXPECT_EQ(changed->value, first->value + 1);
}

TEST(TestDisplayAdaptation, LegacyWhitelistValuesRoundTripExactMilliHertz)
{
  const PhysicalDisplayMode fractional{CSizeInt{3840, 2160}, 143976, false, false};
  const auto serialized = FormatLegacyPhysicalModeValue(fractional);
  ASSERT_TRUE(serialized);
  EXPECT_EQ(*serialized, "0384002160143.97600pstd");
  EXPECT_EQ(ParseLegacyPhysicalModeValue(*serialized),
            (std::optional{LegacyPhysicalModeValue{3840, 2160, 143976}}));
  EXPECT_FALSE(ParseLegacyPhysicalModeValue("03840021600143.97600istd"));
  EXPECT_FALSE(ParseLegacyPhysicalModeValue("03840021600143.97600psbs"));
  EXPECT_FALSE(ParseLegacyPhysicalModeValue("03840021600143.97600"));
}

TEST(TestDisplayAdaptation, ExplicitWhitelistMapsToExactCurrentNativeIdentity)
{
  const auto association = Association();
  const auto permitted = Mode(association, 8, 3840, 2160, 120000, "native-120");
  const auto snapshot = SnapshotWithModes(
      association, {Mode(association, 8, 3840, 2160, 143976, "native-mode-23"), permitted}, 143976,
      "native-mode-23");
  const auto value = FormatLegacyPhysicalModeValue(permitted.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.refreshAdjustmentSetting = 1;
  settings.resolutionWhitelist = {*value};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->IsValid());
  ASSERT_EQ(policy->whitelistEligibility, VideoModeWhitelistEligibility::ELIGIBLE);
  ASSERT_EQ(policy->explicitWhitelistModeGroups.size(), 1u);
  EXPECT_EQ(policy->explicitWhitelistModeGroups.front().nativeCandidates,
            (std::vector{permitted}));

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(decision.selectedMode, permitted);
}

TEST(TestDisplayAdaptation, DuplicateNativeModesProjectToOnePersistedNumericalOption)
{
  const auto association = Association();
  const auto modes = std::vector{
      Mode(association, 8, 3840, 2160, 60000, "12"),
      Mode(association, 8, 3840, 2160, 60000, "13"),
      Mode(association, 8, 3840, 2160, 59940, "14"),
      Mode(association, 8, 3840, 2160, 59940, "15"),
      Mode(association, 8, 3840, 2160, 50000, "17"),
      Mode(association, 8, 3840, 2160, 50000, "18")};
  const auto projected = ProjectLegacyPhysicalModeWhitelistOptions(Inventory(association, modes));
  ASSERT_EQ(projected.size(), 3u);

  const auto checkGroup = [&](std::int32_t refreshMilliHz,
                              const std::vector<std::string>& expectedIdentities)
  {
    const auto option = std::find_if(projected.begin(), projected.end(),
                                     [&](const auto& item)
                                     { return item.numericalValue.refreshMilliHz == refreshMilliHz; });
    ASSERT_NE(option, projected.end());
    EXPECT_EQ(option->numericalValue.width, 3840);
    EXPECT_EQ(option->numericalValue.height, 2160);
    ASSERT_EQ(option->nativeCandidates.size(), expectedIdentities.size());
    std::vector<std::string> identities;
    for (const auto& candidate : option->nativeCandidates)
      identities.push_back(candidate.nativeModeIdentity.value);
    EXPECT_EQ(identities, expectedIdentities);
    EXPECT_TRUE(option->HasAmbiguousNativeIdentities());
  };
  checkGroup(60000, {"12", "13"});
  checkGroup(59940, {"14", "15"});
  checkGroup(50000, {"17", "18"});
}

TEST(TestDisplayAdaptation, DuplicateWhitelistRetainsExactCurrentNativeIdentity)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 60000, "13", true);
  const auto alternate = Mode(association, 8, 3840, 2160, 60000, "12");
  const auto snapshot =
      SnapshotWithModes(association, {alternate, current}, 60000, "13");
  const auto value = FormatLegacyPhysicalModeValue(current.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->IsValid());
  ASSERT_EQ(policy->explicitWhitelistModeGroups.size(), 1u);
  ASSERT_EQ(policy->explicitWhitelistModeGroups.front().nativeCandidates.size(), 2u);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(60), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  ASSERT_TRUE(decision.selectedMode);
  EXPECT_EQ(decision.selectedMode->nativeModeIdentity.value, "13");
  const auto intent = AdaptationIntent(association, *decision.selectedMode);
  EXPECT_EQ(intent.target.nativeModeIdentity.value, "13");
  EXPECT_TRUE(intent.IsQualifiedBy(snapshot, kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, UnrestrictedDuplicateNativeModesRequireCurrentOrUniquePreferredIdentity)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional");
  const auto first = Mode(association, 8, 3840, 2160, 60000, "opaque-12");
  const auto second = Mode(association, 8, 3840, 2160, 60000, "opaque-13");
  auto snapshot =
      SnapshotWithModes(association, {current, first, second}, 143976, "current-fractional");
  auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(60), Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::DEFER);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::AMBIGUOUS_NATIVE_MODE_IDENTITY);

  snapshot.inventory.modes[1].mode.preferred = true;
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(60), Policy(), kNow);
  ASSERT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  ASSERT_TRUE(decision.selectedMode);
  EXPECT_EQ(decision.selectedMode->nativeModeIdentity.value, "opaque-12");
}

TEST(TestDisplayAdaptation, AdvancedOverrideCannotSelectAmbiguousOpaqueNativeIdentity)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional");
  const auto first = Mode(association, 8, 3840, 2160, 60000, "opaque-12");
  const auto second = Mode(association, 8, 3840, 2160, 60000, "opaque-13");
  const auto snapshot =
      SnapshotWithModes(association, {current, first, second}, 143976, "current-fractional");
  auto policy = Policy();
  policy.advancedOverrides.push_back({24.0f, 26.0f, 59.0f, 61.0f, false});
  auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(25), policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::DEFER);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::AMBIGUOUS_NATIVE_MODE_IDENTITY);

  policy.advancedOverrides.front().fallback = true;
  policy.advancedOverrides.front().frameRateMinimum = 0.0f;
  policy.advancedOverrides.front().frameRateMaximum = 0.0f;
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(25), policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::DEFER);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::AMBIGUOUS_NATIVE_MODE_IDENTITY);
}

TEST(TestDisplayAdaptation, ResolvedWhitelistDeduplicatesDifferentStringsWithSameNumericalKey)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional");
  const auto permitted = Mode(association, 8, 3840, 2160, 60000, "native-60");
  const auto snapshot =
      SnapshotWithModes(association, {current, permitted}, 143976, "current-fractional");
  auto canonical = FormatLegacyPhysicalModeValue(permitted.mode);
  ASSERT_TRUE(canonical);
  auto roundedEquivalent = *canonical;
  roundedEquivalent.replace(14, 5, "00049");
  ASSERT_NE(roundedEquivalent, *canonical);

  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*canonical, roundedEquivalent};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->IsValid());
  ASSERT_EQ(policy->explicitWhitelistModeGroups.size(), 1u);
  EXPECT_EQ(policy->unresolvedWhitelistEntryCount, 0u);
  EXPECT_EQ(settings.resolutionWhitelist.size(), 2u);
}

TEST(TestDisplayAdaptation, AmbiguousNoncurrentWhitelistIdentityDefersSelection)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional", true);
  const auto first = Mode(association, 8, 3840, 2160, 60000, "12");
  const auto second = Mode(association, 8, 3840, 2160, 60000, "13");
  const auto snapshot = SnapshotWithModes(
      association, {current, first, second}, 143976, "current-fractional");
  const auto value = FormatLegacyPhysicalModeValue(first.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_EQ(policy->whitelistEligibility, VideoModeWhitelistEligibility::ELIGIBLE);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(60), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::DEFER);
  EXPECT_EQ(decision.reason,
            DisplayModeSelectionReason::AMBIGUOUS_WHITELIST_NATIVE_MODE_IDENTITY);
  EXPECT_FALSE(decision.selectedMode);
}

TEST(TestDisplayAdaptation, MixedWhitelistKeepsResolvedModesAndCountsUnresolvedEntries)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional", true);
  const auto permitted = Mode(association, 8, 3840, 2160, 120000, "native-120");
  const auto snapshot = SnapshotWithModes(
      association, {current, permitted}, 143976, "current-fractional");
  const auto permittedValue = FormatLegacyPhysicalModeValue(permitted.mode);
  ASSERT_TRUE(permittedValue);
  const auto unavailableValue = FormatLegacyPhysicalModeValue(
      PhysicalDisplayMode{CSizeInt{1920, 1080}, 100000, false, false});
  ASSERT_TRUE(unavailableValue);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*permittedValue, "malformed", *unavailableValue};
  const auto persistedSettings = settings.resolutionWhitelist;
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->IsValid());
  EXPECT_EQ(policy->whitelistEligibility, VideoModeWhitelistEligibility::ELIGIBLE);
  ASSERT_EQ(policy->explicitWhitelistModeGroups.size(), 1u);
  EXPECT_EQ(policy->unresolvedWhitelistEntryCount, 2u);
  EXPECT_EQ(settings.resolutionWhitelist, persistedSettings);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(decision.selectedMode, permitted);
}

TEST(TestDisplayAdaptation, EntirelyUnresolvedWhitelistRemainsRestrictive)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 143976, "current-fractional", true);
  const auto unrelated = Mode(association, 8, 3840, 2160, 60000, "native-60");
  const auto snapshot = SnapshotWithModes(
      association, {current, unrelated}, 143976, "current-fractional");
  const auto unavailableValue = FormatLegacyPhysicalModeValue(
      PhysicalDisplayMode{CSizeInt{1920, 1080}, 100000, false, false});
  ASSERT_TRUE(unavailableValue);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {"malformed", *unavailableValue};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->IsValid());
  EXPECT_EQ(policy->whitelistEligibility, VideoModeWhitelistEligibility::INELIGIBLE);
  EXPECT_TRUE(policy->explicitWhitelistModeGroups.empty());
  EXPECT_EQ(policy->unresolvedWhitelistEntryCount, 2u);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(60), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE);
  EXPECT_EQ(decision.selectedMode, current);
}

TEST(TestDisplayAdaptation, CatalogueReplacementInvalidatesPreviouslyMappedWhitelistAuthority)
{
  const auto association = Association();
  const auto oldMode = Mode(association, 8, 3840, 2160, 120000, "native-120");
  const auto oldSnapshot = SnapshotWithModes(
      association, {Mode(association, 8, 3840, 2160, 143976, "native-mode-23"), oldMode}, 143976,
      "native-mode-23");
  const auto value = FormatLegacyPhysicalModeValue(oldMode.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, oldSnapshot);
  ASSERT_TRUE(policy);

  const auto newCurrent = Mode(association, 9, 3840, 2160, 143976, "native-mode-23");
  const auto newPermitted = Mode(association, 9, 3840, 2160, 120000, "native-120");
  const auto newSnapshot =
      SnapshotWithModes(association, {newCurrent, newPermitted}, 143976, "native-mode-23", 9);
  const auto decision = SelectQualifiedPhysicalDisplayMode(newSnapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::DEFER);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY);
}

TEST(TestDisplayAdaptation, SelectionUsesQualifiedObservationWithoutMutationPermission)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 120000, "native-120");
  auto snapshot = SnapshotWithModes(association, {current}, 120000, "native-120", 8,
                                    {true, true, false, true, false});
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::CURRENT_MODE_ALREADY_SUITABLE);
  EXPECT_EQ(decision.selectedMode, current);
}

TEST(TestDisplayAdaptation, ExactCadenceTableRetainsOrSelectsExpectedMode)
{
  struct Case
  {
    std::uint64_t numerator;
    std::uint64_t denominator;
    std::int32_t currentMilliHz;
    std::int32_t alternativeMilliHz;
    std::string currentId;
    std::string alternativeId;
    std::uint64_t expectedMultiple;
    bool expectAlternative;
  };
  const std::vector<Case> cases{
      {24, 1, 144000, 0, "current", "", 6, false},
      {24, 1, 120000, 0, "current", "", 5, false},
      {24000, 1001, 144000, 143856, "current", "fractional-match", 6, true},
      {25, 1, 100000, 0, "current", "", 4, false},
      {30, 1, 120000, 0, "current", "", 4, false},
      {30000, 1001, 119880, 0, "current", "", 4, false},
      {50, 1, 100000, 0, "current", "", 2, false},
      {60000, 1001, 119880, 0, "current", "", 2, false},
      {60, 1, 120000, 0, "current", "", 2, false},
  };

  for (const auto& test : cases)
  {
    const auto association = Association();
    std::vector<QualifiedPhysicalDisplayMode> modes{
        Mode(association, 8, 3840, 2160, test.currentMilliHz, test.currentId)};
    if (test.expectAlternative)
      modes.push_back(
          Mode(association, 8, 3840, 2160, test.alternativeMilliHz, test.alternativeId));
    const auto snapshot =
        SnapshotWithModes(association, std::move(modes), test.currentMilliHz, test.currentId);
    const auto decision = SelectQualifiedPhysicalDisplayMode(
        snapshot, Content(test.numerator, test.denominator), Policy(), kNow);
    ASSERT_TRUE(decision.IsValid());
    ASSERT_TRUE(decision.cadenceMultiple);
    EXPECT_EQ(*decision.cadenceMultiple, test.expectedMultiple);
    EXPECT_EQ(decision.action, test.expectAlternative
                                   ? DisplayModeSelectionAction::SELECT_ALTERNATIVE
                                   : DisplayModeSelectionAction::RETAIN_CURRENT);
    if (test.expectAlternative)
    {
      EXPECT_EQ(decision.selectedMode->mode.refreshMilliHz, test.alternativeMilliHz);
    }
  }
}

TEST(TestDisplayAdaptation, FractionalAndIntegerCadenceFamiliesAreNotConflated)
{
  const auto association = Association();
  const auto integer144 = Mode(association, 8, 3840, 2160, 144000, "144-integer");
  const auto snapshot = SnapshotWithModes(association, {integer144}, 144000, "144-integer");
  const auto fractional =
      SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001), Policy(), kNow);
  EXPECT_EQ(fractional.reason, DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE);
  EXPECT_EQ(fractional.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  const auto integer = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), Policy(), kNow);
  EXPECT_EQ(integer.reason, DisplayModeSelectionReason::CURRENT_MODE_ALREADY_SUITABLE);
}

TEST(TestDisplayAdaptation, FractionalCadenceToleranceIsSymmetricAndBounded)
{
  const auto association = Association();
  const auto outside = Mode(association, 8, 3840, 2160, 143858, "outside-tolerance");
  const auto inside = Mode(association, 8, 3840, 2160, 143857, "inside-tolerance");
  const auto snapshot = SnapshotWithModes(association, {outside, inside}, 143858,
                                          "outside-tolerance");
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001),
                                                           Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(decision.selectedMode, inside);
  EXPECT_EQ(decision.cadenceMultiple, 6u);

  const auto belowTolerance = Mode(association, 8, 3840, 2160, 143855, "below-tolerance");
  const auto lowerInside = Mode(association, 8, 3840, 2160, 143856, "lower-inside-tolerance");
  const auto lowerSnapshot = SnapshotWithModes(association, {belowTolerance, lowerInside},
                                               143855, "below-tolerance");
  const auto lowerDecision = SelectQualifiedPhysicalDisplayMode(
      lowerSnapshot, Content(24000, 1001), Policy(), kNow);
  EXPECT_EQ(lowerDecision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(lowerDecision.selectedMode, lowerInside);
  EXPECT_EQ(lowerDecision.cadenceMultiple, 6u);
}

TEST(TestDisplayAdaptation, HigherIntegerMultiplesAreConsidered)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 240000, "240-hz");
  const auto snapshot = SnapshotWithModes(association, {current}, 240000, "240-hz");
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), Policy(), kNow);
  ASSERT_TRUE(decision.cadenceMultiple);
  EXPECT_EQ(*decision.cadenceMultiple, 10u);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::CURRENT_MODE_ALREADY_SUITABLE);
}

TEST(TestDisplayAdaptation, DoubleRefreshPreferencePrefersTwoTimesWithoutExcludingHigherMultiples)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto doubleMode = Mode(association, 8, 3840, 2160, 47999, "double-near");
  const auto tripleMode = Mode(association, 8, 3840, 2160, 72000, "triple-exact");
  const auto snapshot =
      SnapshotWithModes(association, {current, doubleMode, tripleMode}, 144000, "current-144");
  const auto doubleValue = FormatLegacyPhysicalModeValue(doubleMode.mode);
  const auto tripleValue = FormatLegacyPhysicalModeValue(tripleMode.mode);
  ASSERT_TRUE(doubleValue && tripleValue);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*doubleValue, *tripleValue};
  settings.doubleRefreshRatePreferred = true;
  auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.selectedMode, doubleMode);
  EXPECT_EQ(decision.cadenceMultiple, 2u);

  settings.doubleRefreshRatePreferred = false;
  policy = BuildDisplayAdaptationPolicy(settings, {7}, snapshot);
  ASSERT_TRUE(policy);
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.selectedMode, tripleMode);
  EXPECT_EQ(decision.cadenceMultiple, 3u);
}

TEST(TestDisplayAdaptation, ExactSingleRefreshPrecedesPreferredDoubleRefresh)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto single = Mode(association, 8, 3840, 2160, 24000, "single-24");
  const auto doubled = Mode(association, 8, 3840, 2160, 48000, "double-48");
  const auto tripled = Mode(association, 8, 3840, 2160, 72000, "triple-72");
  const auto snapshot = SnapshotWithModes(association, {current, tripled, doubled, single},
                                          144000, "current-144");
  const auto singleValue = FormatLegacyPhysicalModeValue(single.mode);
  const auto doubleValue = FormatLegacyPhysicalModeValue(doubled.mode);
  const auto tripleValue = FormatLegacyPhysicalModeValue(tripled.mode);
  ASSERT_TRUE(singleValue && doubleValue && tripleValue);
  DisplayAdaptationSettingsValues values;
  values.resolutionWhitelist = {*singleValue, *doubleValue, *tripleValue};
  values.doubleRefreshRatePreferred = true;
  const auto policy = BuildDisplayAdaptationPolicy(values, {1}, snapshot);
  ASSERT_TRUE(policy);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.selectedMode, single);
  EXPECT_EQ(decision.cadenceMultiple, 1u);
}

TEST(TestDisplayAdaptation, QualifiedPreferredNativeModeBreaksEquivalentCadenceTie)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto ordinary = Mode(association, 8, 3840, 2160, 120000, "ordinary-120");
  const auto preferred = Mode(association, 8, 3840, 2160, 90000, "preferred-90", false, true);
  const auto snapshot = SnapshotWithModes(association, {current, ordinary, preferred}, 144000,
                                          "current-144");
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(30), Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(decision.selectedMode, preferred);
  EXPECT_EQ(decision.cadenceMultiple, 3u);
}

TEST(TestDisplayAdaptation, ThreeToTwoPulldownIsFallbackAndExplicitPreferenceIsMeaningful)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 60000, "60-hz");
  const auto snapshot = SnapshotWithModes(association, {current}, 60000, "60-hz");
  auto noWhitelist = Policy();
  auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), noWhitelist, kNow);
  EXPECT_TRUE(decision.usedThreeToTwoPulldown);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::CURRENT_MODE_ALREADY_SUITABLE);

  const auto value = FormatLegacyPhysicalModeValue(current.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  settings.allowThreeToTwoPulldown = false;
  auto explicitPolicy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(explicitPolicy);
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *explicitPolicy, kNow);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE);

  settings.allowThreeToTwoPulldown = true;
  explicitPolicy = BuildDisplayAdaptationPolicy(settings, {7}, snapshot);
  ASSERT_TRUE(explicitPolicy);
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *explicitPolicy, kNow);
  EXPECT_TRUE(decision.usedThreeToTwoPulldown);
}

TEST(TestDisplayAdaptation, AdvancedOverrideKeepsLegacyPrecedenceButCannotInventModes)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto overrideMode = Mode(association, 8, 3840, 2160, 48000, "override-48");
  const auto snapshot =
      SnapshotWithModes(association, {current, overrideMode}, 144000, "current-144");
  const auto currentValue = FormatLegacyPhysicalModeValue(current.mode);
  ASSERT_TRUE(currentValue);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*currentValue};
  settings.advancedOverrides.push_back({23.9f, 24.1f, 47.9f, 48.1f, false});
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  const auto decision =
      SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001), *policy, kNow);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::EXPLICIT_OVERRIDE_APPLIED);
  EXPECT_EQ(decision.selectedMode, overrideMode);

  auto unavailableSnapshot = SnapshotWithModes(association, {current}, 144000, "current-144");
  settings.advancedOverrides = {{24.9f, 25.1f, 47.9f, 48.1f, false}};
  const auto unavailablePolicy = BuildDisplayAdaptationPolicy(settings, {7}, unavailableSnapshot);
  ASSERT_TRUE(unavailablePolicy);
  const auto unavailable = SelectQualifiedPhysicalDisplayMode(unavailableSnapshot, Content(25),
                                                              *unavailablePolicy, kNow);
  EXPECT_EQ(unavailable.reason, DisplayModeSelectionReason::EXPLICIT_OVERRIDE_UNAVAILABLE);
  EXPECT_EQ(unavailable.selectedMode, current);
}

TEST(TestDisplayAdaptation, AdvancedFallbackRetainsLegacyPrecedenceOverCadenceSelection)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto cadenceMode = Mode(association, 8, 3840, 2160, 120000, "cadence-120");
  const auto fallbackMode = Mode(association, 8, 3840, 2160, 60000, "fallback-60");
  const auto snapshot = SnapshotWithModes(association, {current, cadenceMode, fallbackMode},
                                          144000, "current-144");
  DisplayAdaptationSettingsValues values;
  values.advancedOverrides.push_back({0.0f, 0.0f, 59.99f, 60.01f, true});
  const auto policy = BuildDisplayAdaptationPolicy(values, {1}, snapshot);
  ASSERT_TRUE(policy);

  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(30), *policy, kNow);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::EXPLICIT_OVERRIDE_APPLIED);
  EXPECT_EQ(decision.selectedMode, fallbackMode);
}

TEST(TestDisplayAdaptation, NativeGeometryIsRetainedForLowerResolutionContent)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 120000, "current-120");
  const auto snapshot = SnapshotWithModes(association, {current}, 120000, "current-120");
  auto content = Content(24);
  content.dimensions = {{VideoContentDimensions{1920, 1080}},
                        PlaybackEvidenceProvenance::DECODER_OUTPUT,
                        PlaybackEvidenceQualification::QUALIFIED};
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, content, Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  EXPECT_EQ(decision.selectedMode, current);
}

TEST(TestDisplayAdaptation, ExplicitWhitelistCanSelectAlternativeGeometry)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto permitted = Mode(association, 8, 1920, 1080, 120000, "permitted-120");
  const auto snapshot = SnapshotWithModes(association, {current, permitted}, 144000, "current-144");
  const auto value = FormatLegacyPhysicalModeValue(permitted.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  const auto policy = BuildDisplayAdaptationPolicy(settings, {6}, snapshot);
  ASSERT_TRUE(policy);
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), *policy, kNow);
  EXPECT_EQ(decision.selectedMode, permitted);
}

TEST(TestDisplayAdaptation, UnqualifiedContentAndStalePhysicalAuthorityDeferSelection)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 120000, "current-120");
  auto snapshot = SnapshotWithModes(association, {current}, 120000, "current-120");
  auto content = Content(24000, 1001);
  content.effectivePresentationCadence.qualification = PlaybackEvidenceQualification::PROVISIONAL;
  auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, content, Policy(), kNow);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::INSUFFICIENT_QUALIFIED_CONTENT_EVIDENCE);

  content = Content(24);
  snapshot.currentObservation->state = DisplayQualificationState::STALE;
  decision = SelectQualifiedPhysicalDisplayMode(snapshot, content, Policy(), kNow);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::INSUFFICIENT_PHYSICAL_DISPLAY_AUTHORITY);
}

TEST(TestDisplayAdaptation, EventQualifiedCurrentModeDoesNotExpireWithoutInvalidatingEvent)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 120000, "current-120");
  auto snapshot = SnapshotWithModes(association, {current}, 120000, "current-120");
  snapshot.currentObservation->observedAt = kNow - std::chrono::hours{48};
  EXPECT_FALSE(snapshot.HasFreshCurrentMode(kNow, kMaxAge));
  EXPECT_TRUE(snapshot.HasQualifiedCurrentMode());
  EXPECT_TRUE(snapshot.CanRequestMode(kNow, kMaxAge));
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24), Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);

  snapshot.currentObservation->state = DisplayQualificationState::STALE;
  EXPECT_FALSE(snapshot.HasQualifiedCurrentMode());
  EXPECT_FALSE(snapshot.CanRequestMode(kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, SelectionIsIndependentOfInventoryEnumerationOrder)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 144000, "current-144");
  const auto first = Mode(association, 8, 3840, 2160, 120000, "candidate-120");
  const auto second = Mode(association, 8, 1920, 1080, 100000, "candidate-100");
  const auto firstSnapshot =
      SnapshotWithModes(association, {current, first, second}, 144000, "current-144");
  const auto reverseSnapshot =
      SnapshotWithModes(association, {second, first, current}, 144000, "current-144");
  const auto firstDecision =
      SelectQualifiedPhysicalDisplayMode(firstSnapshot, Content(25), Policy(), kNow);
  const auto reverseDecision =
      SelectQualifiedPhysicalDisplayMode(reverseSnapshot, Content(25), Policy(), kNow);
  EXPECT_EQ(firstDecision.selectedMode, reverseDecision.selectedMode);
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

TEST(TestDisplayAdaptation, ShutdownWithoutDisplayAdaptationObligationCompletes)
{
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, false, false, PlaybackDisplayRestorationDisposition::NOT_REQUIRED),
            PlaybackDisplayShutdownProgress::COMPLETE);
}

TEST(TestDisplayAdaptation, ShutdownWaitsForPlaybackStopAndAcceptedRequests)
{
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                true, false, true,
                PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_PLAYBACK_STOP);
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, true, false,
                PlaybackDisplayRestorationDisposition::NOT_REQUIRED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_NATIVE_RESOLUTION);
}

TEST(TestDisplayAdaptation, PhysicalVerificationDoesNotReplaceNativeConfigurationRelease)
{
  // A physically verified result can still have an owned native configuration. The shutdown
  // assessment receives that owner state as outstanding work and must keep the owner alive.
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, true, true,
                PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_NATIVE_RESOLUTION);
}

TEST(TestDisplayAdaptation, ResolvedAdaptationWaitsForRestorationRequest)
{
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, false, true,
                PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_RESTORATION);
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, false, true,
                PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE),
            PlaybackDisplayShutdownProgress::WAITING_FOR_RESTORATION);
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, true, true,
                PlaybackDisplayRestorationDisposition::RESTORATION_REQUESTED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_NATIVE_RESOLUTION);
}

TEST(TestDisplayAdaptation, ShutdownCompletesOnlyAfterRestorationIsReleased)
{
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, false, false,
                PlaybackDisplayRestorationDisposition::RESTORATION_VERIFIED_AND_RELEASED),
            PlaybackDisplayShutdownProgress::COMPLETE);
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, false, false,
                PlaybackDisplayRestorationDisposition::ALREADY_AT_ORIGINAL_MODE),
            PlaybackDisplayShutdownProgress::COMPLETE);
}

TEST(TestDisplayAdaptation, ShutdownReportsTerminalUnrestorableAuthorityExplicitly)
{
  for (const auto disposition : {PlaybackDisplayRestorationDisposition::OUTPUT_REMOVED,
                                 PlaybackDisplayRestorationDisposition::OUTPUT_IDENTITY_MISMATCH,
                                 PlaybackDisplayRestorationDisposition::ORIGINAL_MODE_UNAVAILABLE,
                                 PlaybackDisplayRestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED})
  {
    EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(false, false, true, disposition),
              PlaybackDisplayShutdownProgress::TERMINAL_UNRESTORABLE);
  }

  // Authority loss does not make a still-owned or unresolved native transaction terminal.
  EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(
                false, true, true,
                PlaybackDisplayRestorationDisposition::OUTPUT_REMOVED),
            PlaybackDisplayShutdownProgress::WAITING_FOR_NATIVE_RESOLUTION);
}

TEST(TestDisplayAdaptation, RestorationRequalifiesOnlyOriginalNativeModeOnSamePhysicalDisplay)
{
  const auto originalAssociation = Association(2, 5);
  const auto original = Observation(originalAssociation, 143976, 21, "native-original");

  auto reboundAssociation = originalAssociation;
  reboundAssociation.output.backendOutputIdentity = {"test-backend", "rebound-output"};
  reboundAssociation.output.outputLifetime = 7;
  reboundAssociation.presentationSurfaceIdentity = {"test-backend", "rebound-surface"};
  reboundAssociation.associationGeneration = 9;
  const auto reboundMode = Mode(reboundAssociation, 12, 3840, 2160, 143976, "native-original");
  const auto adjustedMode =
      Mode(reboundAssociation, 12, 3840, 2160, 120000, "native-adjusted", true);
  const QualifiedPhysicalDisplaySnapshot reboundSnapshot{
      Inventory(reboundAssociation, {reboundMode, adjustedMode}, 12),
      Observation(reboundAssociation, 120000, 30, "native-adjusted"), Capabilities()};

  const KodiVerifiedPhysicalDisplayMode lastOwnedMode{
      {44},
      adjustedMode,
      Transaction({7, 12}),
      Observation(reboundAssociation, 120000, 30, "native-adjusted")};
  const auto qualified =
      AssessPlaybackDisplayRestoration(original, lastOwnedMode, reboundSnapshot, true, false);
  ASSERT_TRUE(qualified.target);
  EXPECT_EQ(qualified.disposition, PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED);
  EXPECT_EQ(qualified.target->nativeModeIdentity.value, "native-original");
  EXPECT_EQ(qualified.target->association, reboundAssociation);

  const PhysicalDisplayModeIntent restoration{
      {19, 1},
      DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION,
      DisplayModeRequestPurpose::PLAYBACK_RESTORATION,
      PlaybackSessionIdentity{44},
      reboundAssociation,
      *qualified.target,
      kNow + std::chrono::seconds{5},
      std::nullopt,
      DisplayAdaptationPolicyRevision{6}};
  EXPECT_TRUE(restoration.IsValid());
  EXPECT_TRUE(restoration.IsQualifiedBy(reboundSnapshot, kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, RestorationRejectsNumericalAliasForMissingOriginalNativeIdentity)
{
  const auto originalAssociation = Association(2, 5);
  const auto original = Observation(originalAssociation, 143976, 21, "native-original");
  const auto currentAssociation = Association(2, 8);
  const auto numericalAlias = Mode(currentAssociation, 11, 3840, 2160, 143976, "native-alias");
  const auto adjustedMode =
      Mode(currentAssociation, 11, 3840, 2160, 120000, "native-adjusted", true);
  const QualifiedPhysicalDisplaySnapshot snapshot{
      Inventory(currentAssociation, {numericalAlias, adjustedMode}, 11),
      Observation(currentAssociation, 120000, 30, "native-adjusted"), Capabilities()};

  const KodiVerifiedPhysicalDisplayMode lastOwnedMode{
      {44},
      adjustedMode,
      Transaction({7, 12}),
      Observation(currentAssociation, 120000, 30, "native-adjusted")};
  const auto result =
      AssessPlaybackDisplayRestoration(original, lastOwnedMode, snapshot, true, false);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(result.disposition, PlaybackDisplayRestorationDisposition::ORIGINAL_MODE_UNAVAILABLE);
}

TEST(TestDisplayAdaptation, RestorationDoesNotRedirectToAnotherPhysicalOutput)
{
  const auto originalAssociation = Association(2, 5);
  const auto original = Observation(originalAssociation);
  auto unrelatedAssociation = Association(3, 8);
  unrelatedAssociation.output.stablePhysicalIdentity =
      BackendScopedDisplayIdentity{"edid-provider", "other-panel"};
  const auto unrelatedMode = Mode(unrelatedAssociation, 11);
  const QualifiedPhysicalDisplaySnapshot snapshot{
      Inventory(unrelatedAssociation, {unrelatedMode}, 11), Observation(unrelatedAssociation),
      Capabilities()};

  const auto result =
      AssessPlaybackDisplayRestoration(original, std::nullopt, snapshot, true, false);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(result.disposition, PlaybackDisplayRestorationDisposition::OUTPUT_IDENTITY_MISMATCH);
}

TEST(TestDisplayAdaptation, RestorationWaitsForCurrentNativeAuthority)
{
  const auto association = Association();
  const auto original = Observation(association);
  auto unavailableCapabilities = Capabilities();
  unavailableCapabilities.nativeModeSubmission = false;
  const auto adjustedMode = Mode(association, 8, 3840, 2160, 120000, "native-adjusted", true);
  auto snapshot = SnapshotWithModes(association, {Mode(association), adjustedMode}, 120000,
                                    "native-adjusted", 8, unavailableCapabilities);
  const KodiVerifiedPhysicalDisplayMode lastOwnedMode{
      {9},
      adjustedMode,
      Transaction({7, 12}),
      Observation(association, 120000, 22, "native-adjusted")};
  const auto result =
      AssessPlaybackDisplayRestoration(original, lastOwnedMode, snapshot, true, false);
  EXPECT_FALSE(result.target);
  EXPECT_EQ(result.disposition,
            PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
}

TEST(TestDisplayAdaptation, RestorationAssessmentRetainsEveryNonterminalDisposition)
{
  const auto association = Association();
  const auto original = Observation(association, 143976, 21, "native-mode-23");
  const auto adjusted = Mode(association, 8, 3840, 2160, 120000, "native-adjusted", true);
  const auto adjustedSnapshot =
      SnapshotWithModes(association, {Mode(association), adjusted}, 120000, "native-adjusted");
  const KodiVerifiedPhysicalDisplayMode owned{
      {9}, adjusted, Transaction({7, 12}), Observation(association, 120000, 22, "native-adjusted")};

  auto assessment = AssessPlaybackDisplayRestoration(original, owned, adjustedSnapshot, true, true);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::WAITING_FOR_NATIVE_RESOLUTION);
  EXPECT_FALSE(assessment.target);

  assessment = AssessPlaybackDisplayRestoration(original, owned, std::nullopt, false, false);
  EXPECT_EQ(assessment.disposition, PlaybackDisplayRestorationDisposition::OUTPUT_REMOVED);
  assessment = AssessPlaybackDisplayRestoration(original, owned, std::nullopt, true, false);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
  auto invalidSnapshot = adjustedSnapshot;
  invalidSnapshot.currentObservation.reset();
  assessment = AssessPlaybackDisplayRestoration(original, owned, invalidSnapshot, true, false);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
  assessment = AssessPlaybackDisplayRestoration(std::nullopt, owned, adjustedSnapshot, true, false);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::ORIGINAL_MODE_UNAVAILABLE);

  const auto externallyChanged = SnapshotWithModes(
      association,
      {Mode(association), Mode(association, 8, 3840, 2160, 90000, "external-mode", true)}, 90000,
      "external-mode");
  assessment = AssessPlaybackDisplayRestoration(original, owned, externallyChanged, true, false);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED);

  assessment = AssessPlaybackDisplayRestoration(original, owned, QualifiedSnapshot(association),
                                                true, false);
  EXPECT_EQ(assessment.disposition,
            PlaybackDisplayRestorationDisposition::ALREADY_AT_ORIGINAL_MODE);
  EXPECT_FALSE(assessment.target);
}

TEST(TestDisplayAdaptation, RestorationSettingsAndPlaylistLifecycleGateAreExact)
{
  EXPECT_FALSE(RequiresPlaybackModeRestoration(DisplayRefreshAdjustmentMode::OFF));
  EXPECT_FALSE(RequiresPlaybackModeRestoration(DisplayRefreshAdjustmentMode::ON_START));
  EXPECT_TRUE(RequiresPlaybackModeRestoration(DisplayRefreshAdjustmentMode::ON_START_STOP));
  EXPECT_TRUE(RequiresPlaybackModeRestoration(DisplayRefreshAdjustmentMode::ALWAYS));

  EXPECT_FALSE(ShouldBeginPlaybackModeRestoration(false, false, true));
  EXPECT_FALSE(ShouldBeginPlaybackModeRestoration(true, true, true));
  EXPECT_FALSE(ShouldBeginPlaybackModeRestoration(true, false, false));
  EXPECT_TRUE(ShouldBeginPlaybackModeRestoration(true, false, true));
}

TEST(TestDisplayAdaptation, DisplaySessionIdentitySurvivesPerItemRequestProgress)
{
  const auto association = Association();
  const auto original = Observation(association);
  const PlaybackSessionIdentity displaySession{52};
  const PlaybackSessionIdentity itemSession{9};
  auto session =
      PlaybackDisplaySessionContract::Begin(displaySession, original, {4}, kNow, kMaxAge);
  ASSERT_TRUE(session);

  PlaybackDisplaySessionProgress progress;
  progress.contentRevision = {8};
  progress.pendingRequest = PlaybackSessionRequestIdentity{displaySession, {7, 14}};
  progress.restorationObligation = true;
  progress.restorationDisposition = PlaybackDisplayRestorationDisposition::RESTORATION_REQUIRED;
  const auto updated = session->WithProgress(progress);
  ASSERT_TRUE(updated);
  EXPECT_EQ(updated->Session(), displaySession);
  EXPECT_NE(updated->Session(), itemSession);
  EXPECT_EQ(updated->OriginalPhysicalState(), original);
  EXPECT_EQ(updated->Progress().pendingRequest->session, displaySession);
  EXPECT_TRUE(updated->Progress().restorationObligation);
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

TEST(TestDisplayAdaptation,
     PlaybackEvidenceKeepsHintsProvisionalAndRequiresDecodedProgressiveCadence)
{
  auto hint =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 24000, 1001, false, false, false);
  ASSERT_TRUE(hint.IsValid());
  EXPECT_TRUE(hint.dimensions.IsProvisional());
  EXPECT_TRUE(hint.frameRate.IsProvisional());
  EXPECT_FALSE(hint.effectivePresentationCadence.IsQualified());
  EXPECT_EQ(SelectQualifiedPhysicalDisplayMode(QualifiedSnapshot(Association()), hint, Policy(),
                                               kNow, kMaxAge)
                .reason,
            DisplayModeSelectionReason::INSUFFICIENT_QUALIFIED_CONTENT_EVIDENCE);

  auto configuredWithoutDecodedScan =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 24000, 1001, false, false, true);
  ASSERT_TRUE(configuredWithoutDecodedScan.IsValid());
  EXPECT_TRUE(configuredWithoutDecodedScan.dimensions.IsQualified());
  EXPECT_TRUE(configuredWithoutDecodedScan.frameRate.IsQualified());
  EXPECT_FALSE(configuredWithoutDecodedScan.scanType.value);
  EXPECT_FALSE(configuredWithoutDecodedScan.effectivePresentationCadence.IsQualified());

  auto progressive =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 24000, 1001, false, false, true,
                                       VideoScanType::PROGRESSIVE, VideoScanType::PROGRESSIVE,
                                       ExactPositiveRational{24000, 1001});
  ASSERT_TRUE(progressive.IsValid());
  EXPECT_EQ(*progressive.effectivePresentationCadence.value, (ExactPositiveRational{24000, 1001}));
  EXPECT_EQ(progressive.effectivePresentationCadence.provenance,
            PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION);

  const auto progressiveWithoutConfiguredRate = MakePlaybackVideoContentEvidence(
      {9}, {4}, 1920, 1080, 24000, 1001, false, false, true,
      VideoScanType::PROGRESSIVE, VideoScanType::PROGRESSIVE);
  EXPECT_FALSE(progressiveWithoutConfiguredRate.effectivePresentationCadence.IsQualified());

  auto interlaced =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 25, 1, false, false, true,
                                       VideoScanType::INTERLACED, VideoScanType::PROGRESSIVE);
  ASSERT_TRUE(interlaced.IsValid());
  EXPECT_FALSE(interlaced.effectivePresentationCadence.IsQualified());

  auto mismatchedScan =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 24000, 1001, false, false, true,
                                       VideoScanType::PROGRESSIVE, VideoScanType::INTERLACED);
  EXPECT_FALSE(mismatchedScan.effectivePresentationCadence.IsQualified());

  auto variableRate =
      MakePlaybackVideoContentEvidence({9}, {4}, 1920, 1080, 24000, 1001, true, false, true,
                                       VideoScanType::PROGRESSIVE, VideoScanType::PROGRESSIVE);
  EXPECT_FALSE(variableRate.frameDurationNanoseconds.value);
  EXPECT_FALSE(variableRate.effectivePresentationCadence.IsQualified());
}

TEST(TestDisplayAdaptation, InitialOnlyAcceptedRequestSurvivesTemporaryOwnerDeferral)
{
  for (const auto mode : {DisplayRefreshAdjustmentMode::ON_START,
                          DisplayRefreshAdjustmentMode::ON_START_STOP})
  {
    EXPECT_TRUE(IsInitialOnlyPlaybackRequestEligible(mode, true, {4}, {4}, false));
    EXPECT_TRUE(IsInitialOnlyPlaybackRequestEligible(mode, false, {4}, {4}, true));
    EXPECT_FALSE(IsInitialOnlyPlaybackRequestEligible(mode, false, {4}, {5}, false));
    EXPECT_FALSE(IsInitialOnlyPlaybackRequestEligible(mode, false, {}, {4}, false));
    EXPECT_TRUE(IsInitialOnlyPlaybackRequestEligible(DisplayRefreshAdjustmentMode::ALWAYS,
                                                     false, {}, {5}, false));
  }
}

TEST(TestDisplayAdaptation, ConfiguredPresentationRateUsesExactRenderManagerFloatValue)
{
  const auto configured = ExactPositiveRationalFromFloat(59.94f);
  ASSERT_TRUE(configured);
  EXPECT_TRUE(configured->IsValid());
  const auto reconstructed = static_cast<float>(static_cast<double>(configured->numerator) /
                                                static_cast<double>(configured->denominator));
  EXPECT_EQ(reconstructed, 59.94f);
  EXPECT_FALSE(ExactPositiveRationalFromFloat(0.0f));
  EXPECT_FALSE(ExactPositiveRationalFromFloat(std::numeric_limits<float>::infinity()));
}

TEST(TestDisplayAdaptation, PhysicalAdjustmentRequiresFullscreenVideoAndFullscreenRoot)
{
  EXPECT_FALSE(IsPlaybackDisplayAdaptationEligible(false, false));
  EXPECT_FALSE(IsPlaybackDisplayAdaptationEligible(false, true));
  EXPECT_FALSE(IsPlaybackDisplayAdaptationEligible(true, false));
  EXPECT_TRUE(IsPlaybackDisplayAdaptationEligible(true, true));
}

TEST(TestDisplayAdaptation, SupportedNativeBackendNeverFallsBackForTransientOrDisabledAuthority)
{
  PhysicalDisplayAdaptationBackendStatus status;
  EXPECT_FALSE(UsesNativePlaybackDisplayAdaptation(status));

  status.supported = true;
  status.nativeExecutionAvailable = true;
  status.physicalOutputAvailable = false;
  EXPECT_TRUE(UsesNativePlaybackDisplayAdaptation(status));
  EXPECT_EQ(status.State(), PhysicalDisplayAdaptationBackendState::TEMPORARILY_UNAVAILABLE);

  status.physicalOutputAvailable = true;
  status.currentModeQualified = true;
  status.newRequestsPermitted = false;
  EXPECT_TRUE(UsesNativePlaybackDisplayAdaptation(status));
  EXPECT_EQ(status.State(), PhysicalDisplayAdaptationBackendState::DISABLED);

  status.newRequestsPermitted = true;
  status.transactionOutstanding = true;
  EXPECT_TRUE(UsesNativePlaybackDisplayAdaptation(status));
  EXPECT_EQ(status.State(), PhysicalDisplayAdaptationBackendState::BUSY);
}

TEST(TestDisplayAdaptation, NativeBackendSupportRequiresBothKWinProtocolCapabilities)
{
  EXPECT_FALSE(HasNativePhysicalDisplayAdaptationCapability(false, false));
  EXPECT_FALSE(HasNativePhysicalDisplayAdaptationCapability(true, false));
  EXPECT_FALSE(HasNativePhysicalDisplayAdaptationCapability(false, true));
  EXPECT_TRUE(HasNativePhysicalDisplayAdaptationCapability(true, true));
}
