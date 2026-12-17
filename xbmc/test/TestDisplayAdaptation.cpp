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
          DisplayAdaptationPolicyRevision{6}, {}, std::nullopt};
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

TEST(TestDisplayAdaptation, ExactCadencePrecedesPreferredDesktopMode)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 23976, "current-23.976");
  const auto exact = Mode(association, 8, 3840, 2160, 24000, "exact-24");
  const auto preferred = Mode(association, 8, 3840, 2160, 144000,
                              "preferred-144", false, true);

  const auto snapshot = SnapshotWithModes(
      association, {current, preferred, exact}, 23976, "current-23.976");

  const auto decision = SelectQualifiedPhysicalDisplayMode(
      snapshot, Content(24), Policy(), kNow);

  EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
  EXPECT_EQ(decision.selectedMode, exact);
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

TEST(TestDisplayAdaptation, AutomaticRefreshRetains4kWhenOnlyLowerGeometryMatchesPulldown)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 59997, "current-4k");
  const auto fractional30 = Mode(association, 8, 3840, 2160, 29970, "4k-29.97");
  const auto qhd = Mode(association, 8, 2560, 1440, 59951, "1440p");
  const auto fhd = Mode(association, 8, 1920, 1080, 59940, "1080p");
  const auto hd = Mode(association, 8, 1280, 720, 59940, "720p");
  const auto snapshot = SnapshotWithModes(association, {current, fractional30, qhd, fhd, hd},
                                          59997, "current-4k");
  auto content = Content(24000, 1001);
  content.dimensions = {{VideoContentDimensions{3840, 2160}},
                        PlaybackEvidenceProvenance::DECODER_OUTPUT,
                        PlaybackEvidenceQualification::QUALIFIED};
  const auto policy = BuildDisplayAdaptationPolicy(DisplayAdaptationSettingsValues{}, {1}, snapshot);
  ASSERT_TRUE(policy);
  ASSERT_TRUE(policy->allowThreeToTwoPulldown);
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, content, *policy, kNow);
  EXPECT_TRUE(decision.IsValid());
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE);
  EXPECT_EQ(decision.selectedMode, current);
  EXPECT_FALSE(decision.usedThreeToTwoPulldown);
}

TEST(TestDisplayAdaptation, AutomaticRefreshRejectsLowerGeometryIntegerCadence)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 59997, "current-4k");
  const auto fhd = Mode(association, 8, 1920, 1080, 23976, "1080p-23.976");
  const auto snapshot = SnapshotWithModes(association, {fhd, current}, 59997, "current-4k");
  auto content = Content(24000, 1001);
  // Lower-resolution content is not implicit authorisation to change desktop geometry.
  content.dimensions = {{VideoContentDimensions{1920, 1080}},
                        PlaybackEvidenceProvenance::DECODER_OUTPUT,
                        PlaybackEvidenceQualification::QUALIFIED};
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, content, Policy(), kNow);
  EXPECT_EQ(decision.action, DisplayModeSelectionAction::RETAIN_CURRENT);
  EXPECT_EQ(decision.selectedMode, current);
  EXPECT_EQ(decision.reason, DisplayModeSelectionReason::NO_PERMITTED_COMPATIBLE_MODE);
}

TEST(TestDisplayAdaptation, AutomaticRefreshPreservesSameGeometryCadenceChoices)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 59997, "current-4k");
  const auto fhd = Mode(association, 8, 1920, 1080, 23976, "1080p-23.976");
  const auto pulldown = Mode(association, 8, 3840, 2160, 59940, "4k-59.94");
  const auto exact = Mode(association, 8, 3840, 2160, 23976, "4k-23.976");
  const auto doubled = Mode(association, 8, 3840, 2160, 47952, "4k-47.952");
  for (const auto& mode : {pulldown, exact, doubled})
  {
    const auto snapshot = SnapshotWithModes(association, {fhd, mode, current}, 59997, "current-4k");
    const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001),
                                                             Policy(), kNow);
    EXPECT_TRUE(decision.IsValid());
    EXPECT_EQ(decision.action, DisplayModeSelectionAction::SELECT_ALTERNATIVE);
    EXPECT_EQ(decision.selectedMode, mode);
    EXPECT_EQ(decision.usedThreeToTwoPulldown, mode.SameMode(pulldown));
  }
}

TEST(TestDisplayAdaptation, ExplicitLowerGeometryPulldownRequiresPermission)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 59997, "current-4k");
  const auto fhd = Mode(association, 8, 1920, 1080, 59940, "1080p-59.94");
  const auto snapshot = SnapshotWithModes(association, {current, fhd}, 59997, "current-4k");
  const auto value = FormatLegacyPhysicalModeValue(fhd.mode);
  ASSERT_TRUE(value);
  DisplayAdaptationSettingsValues settings;
  settings.resolutionWhitelist = {*value};
  for (const bool allow : {false, true})
  {
    settings.allowThreeToTwoPulldown = allow;
    const auto policy = BuildDisplayAdaptationPolicy(settings, {1}, snapshot);
    ASSERT_TRUE(policy);
    const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001),
                                                             *policy, kNow);
    EXPECT_TRUE(decision.IsValid());
    EXPECT_EQ(decision.selectedMode, allow ? fhd : current);
    EXPECT_EQ(decision.action, allow ? DisplayModeSelectionAction::SELECT_ALTERNATIVE
                                     : DisplayModeSelectionAction::RETAIN_CURRENT);
    EXPECT_EQ(decision.usedThreeToTwoPulldown, allow);
  }
}

TEST(TestDisplayAdaptation, DisallowedGeometryAmbiguityDoesNotBlockRetainedMode)
{
  const auto association = Association();
  const auto current = Mode(association, 8, 3840, 2160, 59997, "current-4k");
  const auto first = Mode(association, 8, 1920, 1080, 23976, "1080p-first");
  const auto second = Mode(association, 8, 1920, 1080, 23976, "1080p-second");
  const auto snapshot = SnapshotWithModes(association, {first, current, second}, 59997, "current-4k");
  const auto decision = SelectQualifiedPhysicalDisplayMode(snapshot, Content(24000, 1001),
                                                           Policy(), kNow);
  EXPECT_TRUE(decision.IsValid());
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
      DisplayAdaptationPolicyRevision{6}, {}, std::nullopt};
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

namespace
{
using ConfigurationDecision = PhysicalDisplayConfigurationDecision;

QualifiedPhysicalDisplaySnapshot ColourSnapshot()
{
  auto snapshot = QualifiedSnapshot(Association());
  snapshot.currentObservation->colour = {true, false, true, false};
  snapshot.capabilities.nativeHdrSubmission = true;
  snapshot.capabilities.physicalHdrObservation = true;
  snapshot.capabilities.physicalHdrVerification = true;
  snapshot.capabilities.nativeWcgSubmission = true;
  snapshot.capabilities.physicalWcgObservation = true;
  snapshot.capabilities.physicalWcgVerification = true;
  return snapshot;
}

PhysicalDisplayModeIntent HdrOnlyIntent(bool enabled = true)
{
  auto intent = AdaptationIntent(Association(), Mode(Association()));
  intent.configuration.mode = PhysicalDisplayModeRequirement::RETAIN;
  intent.configuration.hdr = enabled;
  return intent;
}
} // namespace

TEST(TestDisplayAdaptation, R70LegacyModeOnlyStillQualifiesWithoutColourEvidence)
{
  const auto snapshot = QualifiedSnapshot(Association());
  const auto intent = AdaptationIntent(
      Association(), Mode(Association(), 8, 3840, 2160, 120000, "native-mode-60"));
  ASSERT_TRUE(intent.IsValid());
  EXPECT_TRUE(intent.IsQualifiedBy(snapshot, kNow, kMaxAge));
  const auto assessed = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(assessed.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_TRUE(assessed.changeMode);
  EXPECT_FALSE(assessed.changeHdr);
  EXPECT_FALSE(assessed.changeWcg);
}

TEST(TestDisplayAdaptation, R70HdrOnlyIsProspectiveAndCannotEnterLegacyIngress)
{
  auto snapshot = ColourSnapshot();
  snapshot.capabilities.nativeModeSubmission = false;
  const auto intent = HdrOnlyIntent();
  EXPECT_TRUE(intent.IsConfigurationValid());
  EXPECT_FALSE(intent.IsValid());
  EXPECT_FALSE(intent.IsQualifiedBy(snapshot, kNow, kMaxAge));
  const auto assessed = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(assessed.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_FALSE(assessed.changeMode);
  EXPECT_TRUE(assessed.changeHdr);
  EXPECT_FALSE(assessed.changeWcg);
  EXPECT_EQ(snapshot.currentObservation->colour.hdrEnabled, std::optional{false});
}

TEST(TestDisplayAdaptation, R70PlaybackConfigurationQualificationRequiresColourPermission)
{
  auto snapshot = ColourSnapshot();
  PhysicalDisplayAdaptationBackendStatus backend;
  auto intent = HdrOnlyIntent();
  EXPECT_FALSE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  backend.colourRequestsPermitted = true;
  EXPECT_TRUE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  // HDR-only changes still require a WCG preservation witness.
  snapshot.currentObservation->colour.wcgEnabled.reset();
  EXPECT_FALSE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  snapshot = ColourSnapshot();
  snapshot.capabilities.physicalWcgVerification = false;
  EXPECT_FALSE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  snapshot = ColourSnapshot();
  intent.origin = DisplayModeRequestOrigin::PLAYBACK_SESSION_RESTORATION;
  intent.purpose = DisplayModeRequestPurpose::PLAYBACK_RESTORATION;
  intent.contentRevision.reset();
  EXPECT_TRUE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  backend.colourRequestsPermitted = false;
  EXPECT_FALSE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
  backend.colourRequestsPermitted = true;
  intent.origin = DisplayModeRequestOrigin::EXPERIMENTAL_MANUAL;
  intent.purpose = DisplayModeRequestPurpose::EXPERIMENTAL_MODE_CHANGE;
  intent.session.reset();
  intent.policyRevision.reset();
  ASSERT_TRUE(intent.IsConfigurationValid());
  EXPECT_FALSE(IsPlaybackDisplayConfigurationQualified(intent, snapshot, backend, kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, R70MissingHdrEvidenceIsNotSdr)
{
  auto snapshot = ColourSnapshot();
  snapshot.currentObservation->colour.hdrEnabled.reset();
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(false), snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
}

TEST(TestDisplayAdaptation, R70UnknownSupportDiffersFromUnsupported)
{
  auto snapshot = ColourSnapshot();
  snapshot.currentObservation->colour.hdrSupported.reset();
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
  snapshot.currentObservation->colour.hdrSupported = false;
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow).decision,
            ConfigurationDecision::UNSUPPORTED);
}

TEST(TestDisplayAdaptation, R70HdrMutationNeedsObservationSubmissionAndVerification)
{
  const auto intent = HdrOnlyIntent();
  for (const auto capability : {&PhysicalDisplayBackendCapabilities::physicalHdrObservation,
                               &PhysicalDisplayBackendCapabilities::nativeHdrSubmission,
                               &PhysicalDisplayBackendCapabilities::physicalHdrVerification,
                               &PhysicalDisplayBackendCapabilities::physicalModeVerification})
  {
    auto snapshot = ColourSnapshot();
    snapshot.capabilities.*capability = false;
    const auto assessed = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
    EXPECT_EQ(assessed.decision, ConfigurationDecision::DEFER);
    EXPECT_FALSE(assessed.changeHdr);
  }
}

TEST(TestDisplayAdaptation, R70CombinedConfigurationQualifiesAllRequestedProperties)
{
  auto snapshot = ColourSnapshot();
  auto intent = AdaptationIntent(
      Association(), Mode(Association(), 8, 3840, 2160, 120000, "native-mode-60"));
  intent.configuration.hdr = true;
  const auto assessed = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(assessed.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_TRUE(assessed.changeMode);
  EXPECT_TRUE(assessed.changeHdr);
  EXPECT_FALSE(assessed.changeWcg);
  EXPECT_FALSE(intent.IsQualifiedBy(snapshot, kNow, kMaxAge));

  snapshot.currentObservation->colour.hdrEnabled.reset();
  const auto incomplete = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(incomplete.decision, ConfigurationDecision::DEFER);
  EXPECT_FALSE(incomplete.changeMode);
  EXPECT_FALSE(incomplete.changeHdr);
}

TEST(TestDisplayAdaptation, R70AlreadySatisfiedColourRequiresNoMutation)
{
  auto snapshot = ColourSnapshot();
  snapshot.currentObservation->colour.hdrEnabled = true;
  snapshot.capabilities.nativeHdrSubmission = false;
  const auto assessed = AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow);
  EXPECT_EQ(assessed.decision, ConfigurationDecision::NO_CHANGE);
  EXPECT_FALSE(assessed.changeMode);
  EXPECT_FALSE(assessed.changeHdr);
  const auto disable = AssessPhysicalDisplayConfiguration(HdrOnlyIntent(false), snapshot, kNow);
  EXPECT_EQ(disable.decision, ConfigurationDecision::DEFER);
  snapshot.capabilities.nativeHdrSubmission = true;
  const auto enabled = AssessPhysicalDisplayConfiguration(HdrOnlyIntent(false), snapshot, kNow);
  EXPECT_EQ(enabled.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_TRUE(enabled.changeHdr);
}

TEST(TestDisplayAdaptation, R70WcgIsIndependentAndPreservedUnlessRequested)
{
  auto snapshot = ColourSnapshot();
  auto intent = HdrOnlyIntent();
  snapshot.currentObservation->colour.wcgEnabled = true;
  EXPECT_FALSE(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).changeWcg);
  intent.configuration.wcg = false;
  const auto assessed = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(assessed.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_TRUE(assessed.changeHdr);
  EXPECT_TRUE(assessed.changeWcg);
  snapshot.currentObservation->colour.wcgEnabled.reset();
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
}

TEST(TestDisplayAdaptation, R70RetainedModeRequiresExactCurrentWitness)
{
  auto snapshot = ColourSnapshot();
  snapshot.currentObservation = Observation(Association(), 120000, 22, "native-mode-60");
  snapshot.currentObservation->colour = {true, false, true, false};
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow).decision,
            ConfigurationDecision::INVALID);
  snapshot.currentObservation->currentNativeModeIdentity.reset();
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(HdrOnlyIntent(), snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
}

TEST(TestDisplayAdaptation, R70RejectsStaleOutputAndCatalogueAuthority)
{
  const auto intent = HdrOnlyIntent();
  const auto other = QualifiedSnapshot(Association(4, 5));
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, other, kNow).decision,
            ConfigurationDecision::INVALID);
  auto snapshot = ColourSnapshot();
  snapshot.inventory = Inventory(Association(), {Mode(Association(), 9)}, 9);
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).decision,
            ConfigurationDecision::INVALID);
  snapshot = ColourSnapshot();
  snapshot.currentObservation->state = DisplayQualificationState::STALE;
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).decision,
            ConfigurationDecision::DEFER);
}

TEST(TestDisplayAdaptation, R70RequiresPlaybackIdentityRevisionAndLiveDeadline)
{
  const auto snapshot = ColourSnapshot();
  auto intent = HdrOnlyIntent();
  intent.contentRevision.reset();
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).decision,
            ConfigurationDecision::INVALID);
  intent = HdrOnlyIntent();
  intent.policyRevision = DisplayAdaptationPolicyRevision{};
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, kNow).decision,
            ConfigurationDecision::INVALID);
  intent = HdrOnlyIntent();
  EXPECT_TRUE(intent.IsExpired(intent.admissionDeadline));
  EXPECT_EQ(AssessPhysicalDisplayConfiguration(intent, snapshot, intent.admissionDeadline).decision,
            ConfigurationDecision::INVALID);
}

TEST(TestDisplayAdaptation, R70LegacyModeVerificationCannotCertifyColourIntent)
{
  const auto intent = HdrOnlyIntent();
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.transaction = Transaction(intent.identity);
  outcome.verifiedPhysicalState = Observation(Association());
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(outcome.IsValid());
  EXPECT_FALSE(outcome.MatchesIntent(intent));
}

namespace
{
using RestorationScope = PhysicalDisplayRestorationScope;
using RestorationDisposition = PlaybackDisplayRestorationDisposition;
using ConfigurationComparison = PhysicalDisplayConfigurationComparison;
constexpr auto kColourScope = RestorationScope::MODE_AND_COLOUR;

KodiVerifiedPhysicalDisplayMode ColourOwner(const QualifiedPhysicalDisplaySnapshot& snapshot)
{
  const auto& observation = *snapshot.currentObservation;
  const auto found = std::find_if(snapshot.inventory.modes.begin(), snapshot.inventory.modes.end(),
                                  [&](const auto& mode)
                                  {
                                    return mode.nativeModeIdentity ==
                                           observation.currentNativeModeIdentity;
                                  });
  return {{9}, *found, Transaction({7, 12}), observation, kColourScope};
}

QualifiedPhysicalDisplaySnapshot HdrAdjustedSnapshot()
{
  auto snapshot = ColourSnapshot();
  snapshot.currentObservation->identity.generation++;
  snapshot.currentObservation->colour.hdrEnabled = true;
  return snapshot;
}
} // namespace

TEST(TestDisplayAdaptation, R70RestorationHdrOnlyRetainsExactMode)
{
  const auto original = ColourSnapshot().currentObservation;
  auto snapshot = HdrAdjustedSnapshot();
  snapshot.capabilities.nativeModeSubmission = false;
  const auto owner = ColourOwner(snapshot);
  ASSERT_TRUE(owner.IsValid());
  const auto assessed =
      AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false, kColourScope);
  ASSERT_TRUE(assessed.target);
  EXPECT_EQ(assessed.disposition, RestorationDisposition::RESTORATION_REQUIRED);
  EXPECT_EQ(assessed.configuration.mode, PhysicalDisplayModeRequirement::RETAIN);
  EXPECT_EQ(assessed.configuration.hdr, std::optional{false});
  EXPECT_EQ(assessed.configuration.wcg, std::optional{false});
  EXPECT_EQ(assessed.target->nativeModeIdentity, original->currentNativeModeIdentity);
}

TEST(TestDisplayAdaptation, R70RestorationCombinedModeHdrAndWcg)
{
  auto original = ColourSnapshot().currentObservation;
  original->colour.wcgEnabled = true;
  auto snapshot = HdrAdjustedSnapshot();
  snapshot.currentObservation->currentMode = snapshot.inventory.modes[1].mode;
  snapshot.currentObservation->currentNativeModeIdentity = snapshot.inventory.modes[1].nativeModeIdentity;
  const auto owner = ColourOwner(snapshot);
  ASSERT_TRUE(owner.IsValid());
  const auto assessed =
      AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false, kColourScope);
  ASSERT_TRUE(assessed.target);
  EXPECT_EQ(assessed.configuration.mode, PhysicalDisplayModeRequirement::SELECT);
  EXPECT_EQ(assessed.configuration.hdr, std::optional{false});
  EXPECT_EQ(assessed.configuration.wcg, std::optional{true});
  EXPECT_EQ(assessed.target->nativeModeIdentity, original->currentNativeModeIdentity);
  snapshot.capabilities.nativeWcgSubmission = false;
  EXPECT_FALSE(AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false,
                                               kColourScope).target);
  snapshot.capabilities.nativeWcgSubmission = true;
  snapshot.capabilities.nativeModeSubmission = false;
  EXPECT_FALSE(AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false,
                                               kColourScope).target);
}

TEST(TestDisplayAdaptation, R70RestorationExternalHdrOrWcgChangeSupersedesOwnership)
{
  auto original = ColourSnapshot().currentObservation;
  original->colour.wcgEnabled = true;
  const auto adjusted = HdrAdjustedSnapshot();
  const auto owner = ColourOwner(adjusted);
  for (const auto field : {&PhysicalDisplayColourObservation::hdrEnabled,
                           &PhysicalDisplayColourObservation::wcgEnabled})
  {
    auto external = adjusted;
    external.currentObservation->identity.generation++;
    auto& colour = external.currentObservation->colour;
    colour.*field = !*(colour.*field);
    EXPECT_EQ(CompareCurrentKodiVerifiedConfiguration(*external.currentObservation, owner),
              ConfigurationComparison::MISMATCH);
    const auto assessed = AssessPlaybackDisplayRestoration(original, owner, external, true, false,
                                                           kColourScope);
    EXPECT_EQ(assessed.disposition, RestorationDisposition::EXTERNAL_OWNERSHIP_SUPERSEDED);
    EXPECT_FALSE(assessed.target);
  }
}

TEST(TestDisplayAdaptation, R70RestorationAlreadyAtExactOriginalConfiguration)
{
  const auto original = ColourSnapshot().currentObservation;
  const auto adjusted = HdrAdjustedSnapshot();
  const auto owner = ColourOwner(adjusted);
  auto restored = ColourSnapshot();
  restored.currentObservation->identity.generation = owner.observation.identity.generation + 1;
  const auto assessed =
      AssessPlaybackDisplayRestoration(original, owner, restored, true, false, kColourScope);
  EXPECT_EQ(assessed.disposition, RestorationDisposition::ALREADY_AT_ORIGINAL_MODE);
  EXPECT_FALSE(assessed.target);
}

TEST(TestDisplayAdaptation, R70RestorationUnknownColourDefersWithoutRevokingOwner)
{
  const auto original = ColourSnapshot().currentObservation;
  const auto adjusted = HdrAdjustedSnapshot();
  const auto owner = ColourOwner(adjusted);
  for (const auto field : {&PhysicalDisplayColourObservation::hdrEnabled,
                           &PhysicalDisplayColourObservation::wcgEnabled})
  {
    auto incomplete = adjusted;
    incomplete.currentObservation->identity.generation++;
    (incomplete.currentObservation->colour.*field).reset();
    EXPECT_EQ(CompareCurrentKodiVerifiedConfiguration(*incomplete.currentObservation, owner),
              ConfigurationComparison::UNKNOWN);
    const auto assessed = AssessPlaybackDisplayRestoration(original, owner, incomplete, true,
                                                           false, kColourScope);
    EXPECT_EQ(assessed.disposition, RestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
    EXPECT_FALSE(assessed.target);
  }
}

TEST(TestDisplayAdaptation, R70RestorationNeedsVerificationAndChangedPropertyCapability)
{
  const auto original = ColourSnapshot().currentObservation;
  const auto adjusted = HdrAdjustedSnapshot();
  const auto owner = ColourOwner(adjusted);
  for (const auto capability : {&PhysicalDisplayBackendCapabilities::physicalModeObservation,
                                &PhysicalDisplayBackendCapabilities::physicalHdrObservation,
                                &PhysicalDisplayBackendCapabilities::physicalWcgObservation,
                                &PhysicalDisplayBackendCapabilities::physicalModeVerification,
                                &PhysicalDisplayBackendCapabilities::nativeHdrSubmission,
                                &PhysicalDisplayBackendCapabilities::physicalHdrVerification,
                                &PhysicalDisplayBackendCapabilities::physicalWcgVerification})
  {
    auto incomplete = adjusted;
    incomplete.capabilities.*capability = false;
    const auto assessed = AssessPlaybackDisplayRestoration(original, owner, incomplete, true,
                                                           false, kColourScope);
    EXPECT_EQ(assessed.disposition, RestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
    EXPECT_FALSE(assessed.target);
  }
  auto unsupported = adjusted;
  unsupported.currentObservation->colour.hdrSupported = false;
  EXPECT_FALSE(AssessPlaybackDisplayRestoration(original, owner, unsupported, true, false,
                                               kColourScope).target);
}

TEST(TestDisplayAdaptation, R70RestorationStaleObservationCannotDischargeObligation)
{
  const auto original = ColourSnapshot().currentObservation;
  const auto adjusted = HdrAdjustedSnapshot();
  const auto owner = ColourOwner(adjusted);
  auto replay = ColourSnapshot();
  for (auto generation : {owner.observation.identity.generation - 1,
                          owner.observation.identity.generation})
  {
    replay.currentObservation->identity.generation = generation;
    const auto assessed =
        AssessPlaybackDisplayRestoration(original, owner, replay, true, false, kColourScope);
    EXPECT_EQ(assessed.disposition, RestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
    EXPECT_FALSE(assessed.target);
  }
  EXPECT_EQ(AssessPlaybackDisplayRestoration(original, owner, adjusted, true, true, kColourScope)
                .disposition,
            RestorationDisposition::WAITING_FOR_NATIVE_RESOLUTION);
}

TEST(TestDisplayAdaptation, R70ColourSessionBaselineAndScopeRemainImmutable)
{
  const auto original = *ColourSnapshot().currentObservation;
  const auto session = PlaybackDisplaySessionContract::Begin({9}, original, {4}, kNow, kMaxAge,
                                                              kColourScope);
  ASSERT_TRUE(session);
  auto progress = session->Progress();
  progress.contentRevision = {5};
  progress.lastKodiVerifiedMode = ColourOwner(HdrAdjustedSnapshot());
  progress.restorationObligation = true;
  const auto advanced = session->WithProgress(progress);
  ASSERT_TRUE(advanced);
  EXPECT_EQ(advanced->OriginalPhysicalState(), original);
  EXPECT_EQ(advanced->RestorationScope(), kColourScope);
  progress.lastKodiVerifiedMode->scope = RestorationScope::MODE_ONLY;
  EXPECT_FALSE(session->WithProgress(progress));
  auto missing = original;
  missing.colour.wcgEnabled.reset();
  EXPECT_FALSE(PlaybackDisplaySessionContract::Begin({9}, missing, {4}, kNow, kMaxAge,
                                                     kColourScope));
  EXPECT_TRUE(PlaybackDisplaySessionContract::Begin({9}, missing, {4}, kNow, kMaxAge));
}

TEST(TestDisplayAdaptation, R70RestorationLegacyIngressCannotDowngradeColourScope)
{
  const auto original = ColourSnapshot().currentObservation;
  const auto snapshot = HdrAdjustedSnapshot();
  auto owner = ColourOwner(snapshot);
  const auto legacy = AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false);
  EXPECT_EQ(legacy.disposition, RestorationDisposition::AUTHORITY_TEMPORARILY_UNAVAILABLE);
  EXPECT_FALSE(legacy.target);
  owner.scope = RestorationScope::MODE_ONLY;
  EXPECT_FALSE(AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false,
                                               kColourScope).target);
  EXPECT_EQ(AssessPlaybackDisplayRestoration(original, owner, snapshot, true, false).disposition,
            RestorationDisposition::ALREADY_AT_ORIGINAL_MODE);
}

TEST(TestDisplayAdaptation, R70ConfigurationEffectDistinguishesBaselineTargetAndDivergence)
{
  using Effect = PhysicalDisplayConfigurationEffect;
  const auto snapshot = ColourSnapshot();
  const auto baseline = *snapshot.currentObservation;
  auto intent = AdaptationIntent(Association(), snapshot.inventory.modes[1]);
  intent.configuration.hdr = true;
  intent.configuration.wcg = true;
  auto observed = baseline;
  ++observed.identity.generation;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed),
            Effect::BASELINE_UNCHANGED);
  observed.colour.hdrEnabled = true;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::DIVERGED);
  observed.currentMode = intent.target.mode;
  observed.currentNativeModeIdentity = intent.target.nativeModeIdentity;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::DIVERGED);
  observed.colour.wcgEnabled = true;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed),
            Effect::TARGET_SATISFIED);
}

TEST(TestDisplayAdaptation, R70ConfigurationEffectRejectsIncompleteOrStaleWitness)
{
  using Effect = PhysicalDisplayConfigurationEffect;
  const auto baseline = *ColourSnapshot().currentObservation;
  const auto intent = HdrOnlyIntent();
  auto observed = baseline;
  observed.colour.hdrEnabled = true;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
  ++observed.identity.generation;
  observed.colour.wcgEnabled.reset();
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
  observed.colour.wcgEnabled = false;
  observed.identity.publisher.value = "different-publisher";
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
  observed.identity.publisher = baseline.identity.publisher;
  observed.observedAt = baseline.observedAt - std::chrono::seconds{1};
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
  observed.observedAt = baseline.observedAt;
  observed.association = Association(3);
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
  observed.association = baseline.association;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed),
            Effect::TARGET_SATISFIED);
}

TEST(TestDisplayAdaptation, R70ConfigurationEffectPreservesRetainedModeAndUnrequestedWcg)
{
  using Effect = PhysicalDisplayConfigurationEffect;
  auto baseline = *ColourSnapshot().currentObservation;
  baseline.colour.hdrEnabled = true;
  baseline.colour.wcgEnabled = true;
  const auto intent = HdrOnlyIntent(false);
  auto observed = baseline;
  ++observed.identity.generation;
  observed.colour.hdrEnabled = false;
  observed.colour.wcgEnabled = false;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::DIVERGED);
  observed.colour.wcgEnabled = true;
  observed.currentNativeModeIdentity->value = "native-alias";
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::DIVERGED);
  observed.currentNativeModeIdentity = baseline.currentNativeModeIdentity;
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed),
            Effect::TARGET_SATISFIED);
  baseline.currentNativeModeIdentity->value = "different-baseline-mode";
  EXPECT_EQ(AssessPhysicalConfigurationEffect(intent, baseline, observed), Effect::UNKNOWN);
}

TEST(TestDisplayAdaptation, R70VerifiedConfigurationOutcomeRequiresCompleteExactWitness)
{
  const auto intent = HdrOnlyIntent();
  const auto baseline = *ColourSnapshot().currentObservation;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.transaction = Transaction(intent.identity);
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.verifiedPhysicalState = baseline;
  ++outcome.verifiedPhysicalState->identity.generation;
  EXPECT_FALSE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
  outcome.verifiedPhysicalState->colour.hdrEnabled = true;
  EXPECT_FALSE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      *outcome.transaction, baseline};
  EXPECT_TRUE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
  EXPECT_FALSE(outcome.CanStartAnotherNativeTransaction());
  EXPECT_FALSE(outcome.MatchesIntent(intent)); // Legacy ingress remains gated.
  outcome.verifiedPhysicalState->colour.wcgEnabled = true;
  EXPECT_FALSE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
  outcome.verifiedPhysicalState->colour.wcgEnabled = false;
  outcome.request.sequence++;
  outcome.transaction = Transaction(outcome.request);
  EXPECT_FALSE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
}

TEST(TestDisplayAdaptation, R70BoundConfigurationBaselineRejectsForeignTransaction)
{
  const auto intent = HdrOnlyIntent();
  auto baseline = *ColourSnapshot().currentObservation;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.transaction = Transaction(intent.identity);
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.verifiedPhysicalState = baseline;
  ++outcome.verifiedPhysicalState->identity.generation;
  outcome.verifiedPhysicalState->colour.hdrEnabled = true;
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      *outcome.transaction, baseline};
  ASSERT_TRUE(MatchesVerifiedPhysicalConfigurationOutcome(outcome, intent));
  auto foreign = outcome;
  ++foreign.configurationBaseline->transaction.sequence;
  EXPECT_FALSE(foreign.IsValid());
  EXPECT_FALSE(MatchesVerifiedPhysicalConfigurationOutcome(foreign, intent));
  auto stale = outcome;
  stale.configurationBaseline->observation.identity.generation =
      stale.verifiedPhysicalState->identity.generation;
  EXPECT_FALSE(stale.IsValid());
  auto unrelated = outcome;
  unrelated.configurationBaseline->observation.identity.publisher.value = "other-publisher";
  EXPECT_FALSE(unrelated.IsValid());
  auto unknown = outcome;
  unknown.configurationBaseline->observation.colour.wcgEnabled.reset();
  EXPECT_FALSE(unknown.IsValid());
  auto legacy = intent;
  legacy.configuration = {};
  EXPECT_FALSE(outcome.MatchesIntent(legacy));
}

TEST(TestDisplayAdaptation, R70PlaybackTracksColourTransactionOnlyWithBoundBaseline)
{
  using O = PhysicalDisplayTransactionOutcomeKind;
  const auto intent = HdrOnlyIntent();
  const auto baseline = *ColourSnapshot().currentObservation;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.outcome = O::PENDING_ADMISSION;
  EXPECT_TRUE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  outcome.transaction = Transaction(intent.identity);
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  for (const auto phase : {O::PREPARED, O::SUBMITTED, O::ACKNOWLEDGED,
                           O::UNRESOLVED_AFTER_SUBMISSION})
  {
    outcome.outcome = phase;
    outcome.configurationBaseline.reset();
    EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
    outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
        *outcome.transaction, baseline};
    EXPECT_TRUE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
    EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(
        outcome, intent, {9}, PhysicalDisplayRestorationScope::MODE_AND_COLOUR));
    outcome.configurationBaseline->observation.currentNativeModeIdentity->value = "wrong-mode";
    EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  }
}

TEST(TestDisplayAdaptation, R70PlaybackCannotConsumeUnqualifiedColourFailure)
{
  const auto intent = HdrOnlyIntent();
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.transaction = Transaction(intent.identity);
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      *outcome.transaction, *ColourSnapshot().currentObservation};
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      PhysicalDisplayResolutionEvidenceKind::NATIVE_FAILURE_CALLBACK, *outcome.transaction, {}};
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  ASSERT_TRUE(outcome.IsValid());
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(
      outcome, intent, {9}, PhysicalDisplayRestorationScope::MODE_AND_COLOUR));
}

TEST(TestDisplayAdaptation, R70PlaybackVerifiedHdrOnlyChangeCreatesColourOwner)
{
  using Scope = PhysicalDisplayRestorationScope;
  using Comparison = PhysicalDisplayConfigurationComparison;
  const auto intent = HdrOnlyIntent();
  auto snapshot = ColourSnapshot();
  const auto baseline = *snapshot.currentObservation;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.transaction = Transaction(intent.identity);
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      *outcome.transaction, baseline};
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::PHYSICALLY_VERIFIED;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  outcome.verifiedPhysicalState = baseline;
  ++outcome.verifiedPhysicalState->identity.generation;
  outcome.verifiedPhysicalState->colour.hdrEnabled = true;
  ASSERT_TRUE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(outcome, intent, {9}, Scope::MODE_ONLY));
  const auto owner =
      MakeKodiVerifiedPhysicalConfiguration(outcome, intent, {9}, Scope::MODE_AND_COLOUR);
  ASSERT_TRUE(owner);
  EXPECT_EQ(owner->scope, Scope::MODE_AND_COLOUR);
  EXPECT_EQ(ComparePhysicalDisplayConfiguration(owner->observation, baseline, Scope::MODE_ONLY),
            Comparison::MATCH);
  EXPECT_EQ(ComparePhysicalDisplayConfiguration(owner->observation, baseline, owner->scope),
            Comparison::MISMATCH);
  EXPECT_FALSE(outcome.CanStartAnotherNativeTransaction());
  snapshot.currentObservation = owner->observation;
  const auto restore =
      AssessPlaybackDisplayRestoration(baseline, owner, snapshot, true, false, owner->scope);
  ASSERT_TRUE(restore.target);
  EXPECT_EQ(restore.configuration.mode, PhysicalDisplayModeRequirement::RETAIN);
  EXPECT_EQ(restore.configuration.hdr, std::optional{false});
  EXPECT_EQ(restore.configuration.wcg, std::optional{false});
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  EXPECT_TRUE(outcome.CanStartAnotherNativeTransaction());
  outcome.verifiedPhysicalState->colour.wcgEnabled = true;
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(outcome, intent, {9}, Scope::MODE_AND_COLOUR));
}

TEST(TestDisplayAdaptation, R70TerminalColourEffectRequiresBoundPostCallbackEvidence)
{
  using Kind = PhysicalDisplayResolutionEvidenceKind;
  using Effect = PhysicalDisplayConfigurationEffect;
  const auto intent = HdrOnlyIntent();
  const auto baseline = *ColourSnapshot().currentObservation;
  PhysicalDisplayTransactionOutcome outcome;
  outcome.request = intent.identity;
  outcome.transaction = Transaction(intent.identity);
  outcome.configurationBaseline = PhysicalDisplayTransactionConfigurationBaseline{
      *outcome.transaction, baseline};
  outcome.outcome = PhysicalDisplayTransactionOutcomeKind::FAILED_AFTER_SUBMISSION_RESOLVED;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::OWNED;
  const auto callback = baseline.observedAt + std::chrono::milliseconds{1};
  outcome.resolutionEvidence = PhysicalDisplayResolutionEvidence{
      Kind::COLOUR_FAILED_CALLBACK_RECONCILED, *outcome.transaction, {}, callback};
  ASSERT_TRUE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(outcome, intent),
            std::optional{Effect::UNKNOWN});
  EXPECT_FALSE(outcome.CanStartAnotherNativeTransaction());
  auto observed = baseline;
  ++observed.identity.generation;
  observed.observedAt = callback;
  outcome.resolutionEvidence->physicalObservation = observed;
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  observed.observedAt += std::chrono::milliseconds{1};
  outcome.resolutionEvidence->physicalObservation = observed;
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(outcome, intent),
            std::optional{Effect::BASELINE_UNCHANGED});
  outcome.resolutionEvidence->physicalObservation->colour.wcgEnabled = true;
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(outcome, intent),
            std::optional{Effect::DIVERGED});
  outcome.resolutionEvidence->physicalObservation->colour.wcgEnabled.reset();
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  outcome.resolutionEvidence->physicalObservation = observed;
  outcome.resolutionEvidence->physicalObservation->colour.hdrEnabled = true;
  EXPECT_EQ(AssessTerminalColourConfigurationEffect(outcome, intent),
            std::optional{Effect::TARGET_SATISFIED});
  EXPECT_FALSE(MakeKodiVerifiedPhysicalConfiguration(
      outcome, intent, {9}, PhysicalDisplayRestorationScope::MODE_AND_COLOUR));
  outcome.resolutionEvidence->kind = Kind::COLOUR_ACKNOWLEDGED_UNVERIFIED;
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  outcome.resolutionEvidence->physicalObservation = observed;
  outcome.nativeConfiguration = NativeConfigurationReleaseState::RELEASED;
  EXPECT_TRUE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
  EXPECT_TRUE(outcome.CanStartAnotherNativeTransaction());
  ++outcome.resolutionEvidence->transaction.sequence;
  EXPECT_FALSE(MatchesPlaybackDisplayConfigurationOutcome(outcome, intent));
}

TEST(TestDisplayAdaptation, R70TerminalColourShutdownReportsUnrestorableAfterRelease)
{
  using Disposition = PlaybackDisplayRestorationDisposition;
  using Progress = PlaybackDisplayShutdownProgress;
  for (const auto disposition : {Disposition::COLOUR_EFFECT_UNATTRIBUTED,
                                 Disposition::COLOUR_RESTORATION_FAILED})
  {
    EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(true, false, true, disposition),
              Progress::WAITING_FOR_PLAYBACK_STOP);
    EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(false, true, true, disposition),
              Progress::WAITING_FOR_NATIVE_RESOLUTION);
    EXPECT_EQ(AssessPlaybackDisplayShutdownProgress(false, false, true, disposition),
              Progress::TERMINAL_UNRESTORABLE);
  }
}

TEST(TestDisplayAdaptation, ProspectiveColourRequiresQualifiedRendererEvidence)
{
  PlaybackVideoContentEvidence evidence;
  evidence.session = {1};
  evidence.contentRevision = {2};
  EXPECT_TRUE(evidence.IsValid());
  evidence.nativeColourRequirement = {
      PlaybackNativeColourRequirement::REQUIRE_HDR, PlaybackEvidenceProvenance::DEMUXER_HINT,
      PlaybackEvidenceQualification::PROVISIONAL};
  EXPECT_FALSE(evidence.IsValid());
  evidence.nativeColourRequirement = {
      PlaybackNativeColourRequirement::REQUIRE_HDR,
      PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
      PlaybackEvidenceQualification::QUALIFIED};
  EXPECT_TRUE(evidence.IsValid());
}

TEST(TestDisplayAdaptation, ProspectiveColourMergeRejectsStaleContentAndSupportsRevocation)
{
  PlaybackVideoContentEvidence current;
  current.session = {1};
  current.contentRevision = {2};
  auto decoded = current;
  decoded.nativeColourRequirement = {
      PlaybackNativeColourRequirement::REQUIRE_HDR,
      PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
      PlaybackEvidenceQualification::QUALIFIED};
  ASSERT_TRUE(MergePlaybackNativeColourEvidence(current, decoded));
  EXPECT_EQ(current.nativeColourRequirement, decoded.nativeColourRequirement);
  decoded.contentRevision = {1};
  decoded.nativeColourRequirement = {};
  EXPECT_FALSE(MergePlaybackNativeColourEvidence(current, decoded));
  EXPECT_TRUE(current.nativeColourRequirement.IsQualified());
  decoded.contentRevision = {2};
  decoded.session = {3};
  EXPECT_FALSE(MergePlaybackNativeColourEvidence(current, decoded));
  decoded.session = {1};
  ASSERT_TRUE(MergePlaybackNativeColourEvidence(current, decoded));
  EXPECT_FALSE(current.nativeColourRequirement.value.has_value());
}

TEST(TestDisplayAdaptation, R70AutomaticHdrAndSdrPolicyAreIndependentOfRefresh)
{
  DisplayAdaptationSettingsValues values;
  values.refreshAdjustmentSetting = 0;
  DisplayAdaptationPolicyRevisionTracker tracker;
  auto revision = tracker.Observe(values);
  ASSERT_TRUE(revision);
  auto evidence = Content(24);
  evidence.nativeColourRequirement = {{PlaybackNativeColourRequirement::REQUIRE_HDR},
      PlaybackEvidenceProvenance::RENDER_MANAGER_CONFIGURATION,
      PlaybackEvidenceQualification::QUALIFIED};
  auto policy = BuildDisplayAdaptationPolicy(values, *revision, std::nullopt);
  ASSERT_TRUE(policy);
  EXPECT_FALSE(ResolvePlaybackNativeHdrTarget(evidence, *policy));
  values.automaticHdr = true;
  const auto nextRevision = tracker.Observe(values);
  ASSERT_TRUE(nextRevision);
  EXPECT_NE(revision, nextRevision);
  policy = BuildDisplayAdaptationPolicy(values, *nextRevision, std::nullopt);
  ASSERT_TRUE(policy);
  EXPECT_EQ(ResolvePlaybackNativeHdrTarget(evidence, *policy), std::optional{true});
  evidence.nativeColourRequirement.value = PlaybackNativeColourRequirement::REQUIRE_SDR;
  EXPECT_FALSE(ResolvePlaybackNativeHdrTarget(evidence, *policy));
  values.automaticSdr = true;
  policy = BuildDisplayAdaptationPolicy(values, *nextRevision, std::nullopt);
  ASSERT_TRUE(policy);
  EXPECT_EQ(ResolvePlaybackNativeHdrTarget(evidence, *policy), std::optional{false});
  evidence.nativeColourRequirement = {};
  EXPECT_FALSE(ResolvePlaybackNativeHdrTarget(evidence, *policy));
}

TEST(TestDisplayAdaptation, R70ColourAwareModeOnlyRequestPreservesBothColourProperties)
{
  const auto snapshot = ColourSnapshot();
  const auto scope = PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  auto requirement = BuildPlaybackConfigurationRequirement(scope, *snapshot.currentObservation,
                                                            true, std::nullopt);
  ASSERT_TRUE(requirement);
  EXPECT_FALSE(requirement->IsLegacyModeOnly());
  EXPECT_TRUE(requirement->requireColourWitness);
  EXPECT_FALSE(requirement->hdr);
  EXPECT_FALSE(requirement->wcg);
  auto intent = AdaptationIntent(snapshot.inventory.association, snapshot.inventory.modes[1]);
  intent.configuration = *requirement;
  const auto assessment = AssessPhysicalDisplayConfiguration(intent, snapshot, kNow);
  EXPECT_EQ(assessment.decision, ConfigurationDecision::CHANGE_REQUIRED);
  EXPECT_TRUE(assessment.changeMode);
  EXPECT_FALSE(assessment.changeHdr);
  EXPECT_FALSE(assessment.changeWcg);
}

TEST(TestDisplayAdaptation, R70HdrOnlyAndCombinedRequirementsRetainExactScope)
{
  auto snapshot = ColourSnapshot();
  const auto scope = PhysicalDisplayRestorationScope::MODE_AND_COLOUR;
  const auto& current = *snapshot.currentObservation;
  ASSERT_TRUE(current.colour.hdrEnabled.has_value());
  const bool target = !*current.colour.hdrEnabled;
  auto requirement = BuildPlaybackConfigurationRequirement(scope, current, false, target);
  ASSERT_TRUE(requirement);
  EXPECT_EQ(requirement->mode, PhysicalDisplayModeRequirement::RETAIN);
  EXPECT_EQ(requirement->hdr, std::optional{target});
  EXPECT_FALSE(requirement->wcg);
  EXPECT_FALSE(BuildPlaybackConfigurationRequirement(scope, current, false, current.colour.hdrEnabled));
  const auto satisfied = BuildPlaybackConfigurationRequirement(scope, current, true,
                                                                 current.colour.hdrEnabled);
  ASSERT_TRUE(satisfied);
  EXPECT_FALSE(satisfied->hdr);
  requirement = BuildPlaybackConfigurationRequirement(scope, current, true, target);
  ASSERT_TRUE(requirement);
  EXPECT_EQ(requirement->mode, PhysicalDisplayModeRequirement::SELECT);
  EXPECT_EQ(requirement->hdr, std::optional{target});
  EXPECT_FALSE(BuildPlaybackConfigurationRequirement(PhysicalDisplayRestorationScope::MODE_ONLY,
                                                     current, true, target));
  snapshot.currentObservation->colour.wcgEnabled.reset();
  EXPECT_FALSE(BuildPlaybackConfigurationRequirement(scope, *snapshot.currentObservation,
                                                     true, target));
}
