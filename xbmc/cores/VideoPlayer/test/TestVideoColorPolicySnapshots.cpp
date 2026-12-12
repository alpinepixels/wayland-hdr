/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "utils/HDRCapabilities.h"

#include <algorithm>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
VideoColorPolicySnapshots Candidate()
{
  VideoColorPolicySnapshots candidate;
  candidate.renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  candidate.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  candidate.display.pqBt2020 = true;
  candidate.settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  candidate.settings.toneMapParameter = 0.75F;
  return candidate;
}

VideoColorPolicySnapshots CandidateWithEnvironment()
{
  auto candidate = Candidate();
  candidate.hasOutputEnvironment = true;
  candidate.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.range = OutputColorRange::FULL;
  candidate.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  candidate.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  return candidate;
}

VideoAuthorityRevocationRequest Request(VideoAuthorityRevocationEvent event)
{
  using Event = VideoAuthorityRevocationEvent;
  using Scope = VideoAuthorityRevocationScope;
  switch (event)
  {
    case Event::TIMELINE_INVALIDATION:
    case Event::PRESENTATION_RESET:
    case Event::CURRENT_PRESENTATION_LOST:
      return {event, Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                         Scope::PLATFORM_PREPARATION};
    case Event::RENDERER_RECONFIGURE:
      return {event, Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                         Scope::POLICY_QUALIFICATION | Scope::PLATFORM_PREPARATION};
    case Event::SHUTDOWN:
    case Event::OWNERSHIP_CONTAINMENT:
      return {event, Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
                         Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION};
    case Event::COLOR_POLICY_CHANGE:
      return {event, Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                         Scope::POLICY_QUALIFICATION | Scope::PLATFORM_PREPARATION};
    case Event::OUTPUT_ADAPTER_CHANGE:
      return {event, Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                         Scope::OUTPUT_TRANSITION | Scope::PLATFORM_PREPARATION};
    case Event::NEWER_OUTPUT_AUTHORIZATION:
      return {event, Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::OUTPUT_TRANSITION};
    case Event::PLATFORM_CAPABILITY_LOSS:
    case Event::SURFACE_REPLACEMENT:
      return {event, Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION};
    case Event::FLUSH_PRESERVE:
      return {event,
              Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::POLICY_QUALIFICATION |
                  Scope::PLATFORM_PREPARATION};
    case Event::FLUSH_INVALIDATE:
      return {event, Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                         Scope::POLICY_QUALIFICATION | Scope::PLATFORM_PREPARATION};
  }
  return {};
}
} // namespace

TEST(TestVideoColorPolicySnapshotRevocation, ExactCurrentTupleRevokesWithoutCleanup)
{
  VideoColorPolicySnapshotOwner owner;
  EXPECT_EQ(owner.GetAuthorityState(), VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED);
  const auto published = owner.Publish(Candidate());
  EXPECT_EQ(owner.GetAuthorityState(), VideoColorPolicySnapshotAuthorityState::CURRENT);

  const auto result = owner.Revoke(Request(VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE),
                                   GetAuthorityTuple(published));
  EXPECT_EQ(result.target, VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY);
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(result.obligation, VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_EQ(result.failureReason, VideoAuthorityTargetFailureReason::NONE);
  EXPECT_FALSE(result.cleanup);
  EXPECT_FALSE(owner.GetPublished());
  EXPECT_EQ(owner.GetAuthorityState(), VideoColorPolicySnapshotAuthorityState::REVOKED);
}

TEST(TestVideoColorPolicySnapshotRevocation, NeverPublishedAndAlreadyRevokedHaveNoObligation)
{
  VideoColorPolicySnapshotOwner owner;
  const VideoColorPolicySnapshotAuthorityTuple first{1, 1, 1};
  auto result = owner.Revoke(Request(VideoAuthorityRevocationEvent::SHUTDOWN), first);
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);

  const auto published = owner.Publish(Candidate());
  result =
      owner.Revoke(Request(VideoAuthorityRevocationEvent::SHUTDOWN), GetAuthorityTuple(published));
  ASSERT_EQ(result.outcome, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  result =
      owner.Revoke(Request(VideoAuthorityRevocationEvent::SHUTDOWN), GetAuthorityTuple(published));
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
}

TEST(TestVideoColorPolicySnapshotRevocation, ExactEventApplicabilityMatchesCorrectedMatrix)
{
  using Event = VideoAuthorityRevocationEvent;
  const std::vector<Event> applicable{Event::RENDERER_RECONFIGURE, Event::SHUTDOWN,
                                      Event::COLOR_POLICY_CHANGE, Event::OWNERSHIP_CONTAINMENT,
                                      Event::FLUSH_PRESERVE, Event::FLUSH_INVALIDATE};
  for (const Event event : GetVideoAuthorityRevocationEvents())
  {
    VideoColorPolicySnapshotOwner owner;
    const auto published = owner.Publish(Candidate());
    const auto result = owner.Revoke(Request(event), GetAuthorityTuple(published));
    const bool expected =
        std::find(applicable.begin(), applicable.end(), event) != applicable.end();
    EXPECT_EQ(result.outcome, expected ? VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED
                                       : VideoAuthorityTargetOutcome::NO_OBLIGATION)
        << ToString(event);
    EXPECT_EQ(owner.GetPublished().has_value(), !expected) << ToString(event);
  }
}

TEST(TestVideoColorPolicySnapshotRevocation, EveryTupleMismatchPreservesNewerAuthority)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());
  auto changed = Candidate();
  changed.renderer.pqToneMapping = true;
  changed.display.hdrOutputRouteEnabled = true;
  changed.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto newer = owner.Publish(changed);
  const auto newerTuple = GetAuthorityTuple(newer);

  for (const auto stale :
       {GetAuthorityTuple(initial),
        VideoColorPolicySnapshotAuthorityTuple{initial.renderer.generation,
                                               newer.display.generation, newer.settings.generation},
        VideoColorPolicySnapshotAuthorityTuple{
            newer.renderer.generation, initial.display.generation, newer.settings.generation},
        VideoColorPolicySnapshotAuthorityTuple{newer.renderer.generation, newer.display.generation,
                                               initial.settings.generation}})
  {
    const auto result =
        owner.Revoke(Request(VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE), stale);
    EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::NO_OBLIGATION);
    ASSERT_TRUE(owner.GetPublished());
    EXPECT_EQ(GetAuthorityTuple(*owner.GetPublished()), newerTuple);
  }
}

TEST(TestVideoColorPolicySnapshotRevocation, EqualRepublishAfterRevocationGetsFreshTuple)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());
  ASSERT_EQ(owner
                .Revoke(Request(VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT),
                        GetAuthorityTuple(initial))
                .outcome,
            VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  const auto republished = owner.Publish(Candidate());
  EXPECT_EQ(republished.renderer.generation, initial.renderer.generation + 1);
  EXPECT_EQ(republished.display.generation, initial.display.generation + 1);
  EXPECT_EQ(republished.settings.generation, initial.settings.generation + 1);
  EXPECT_EQ(owner.GetAuthorityState(), VideoColorPolicySnapshotAuthorityState::CURRENT);
}

TEST(TestVideoColorPolicySnapshotRevocation, InvalidRequestOrTupleFailsClosed)
{
  VideoColorPolicySnapshotOwner owner;
  static_cast<void>(owner.Publish(Candidate()));
  auto result = owner.Revoke({}, {1, 1, 1});
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::FAILED);
  EXPECT_TRUE(owner.GetPublished());
  result = owner.Revoke(Request(VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE), {});
  EXPECT_EQ(result.outcome, VideoAuthorityTargetOutcome::FAILED);
  EXPECT_TRUE(owner.GetPublished());
}

TEST(TestVideoColorPolicySnapshotRevocation, ResultValidatesInCorrectedSlice5AAggregate)
{
  const auto event = VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE;
  VideoColorPolicySnapshotOwner owner;
  const auto published = owner.Publish(Candidate());
  const auto policyResult = owner.Revoke(Request(event), GetAuthorityTuple(published));
  ASSERT_EQ(policyResult.outcome, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);

  VideoAuthorityRevocationTransactionResult transaction;
  transaction.event = event;
  const auto* rules = GetVideoAuthorityRevocationTargetRules(event);
  ASSERT_NE(rules, nullptr);
  for (const auto& rule : *rules)
  {
    transaction.applicableTargets.push_back(rule.target);
    if (rule.target == VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY)
      transaction.targetResults.push_back(policyResult);
    else if (rule.binding == VideoAuthorityTargetBindingRequirement::CURRENTLY_REQUIRED)
      transaction.targetResults.push_back({rule.target, VideoAuthorityTargetOutcome::NO_OBLIGATION,
                                           VideoAuthorityTargetObligation::NONE,
                                           VideoAuthorityTargetFailureReason::NONE, std::nullopt});
    else
      transaction.targetResults.push_back({rule.target,
                                           VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE,
                                           VideoAuthorityTargetObligation::NONE,
                                           VideoAuthorityTargetFailureReason::NONE, std::nullopt});
  }

  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            VideoAuthorityTargetValidationStatus::VALID);
  const auto summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_TRUE(summary.logicalRevocationComplete);
  EXPECT_NE(std::find(summary.revokedTargets.begin(), summary.revokedTargets.end(),
                      VideoAuthorityRevocationTarget::POLICY_INPUT_SNAPSHOT_AUTHORITY),
            summary.revokedTargets.end());
  EXPECT_TRUE(summary.pendingCleanup.empty());
}

TEST(TestVideoColorPolicySnapshots, InitialAndUnchangedPublicationPreserveGenerations)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());
  EXPECT_EQ(initial.renderer.generation, 1U);
  EXPECT_EQ(initial.display.generation, 1U);
  EXPECT_EQ(initial.settings.generation, 1U);
  EXPECT_TRUE(initial.HasValidGenerations());

  auto identical = Candidate();
  identical.renderer.generation = 99;
  identical.display.generation = 98;
  identical.settings.generation = 97;
  const auto repeated = owner.Publish(identical);
  EXPECT_EQ(repeated.renderer.generation, 1U);
  EXPECT_EQ(repeated.display.generation, 1U);
  EXPECT_EQ(repeated.settings.generation, 1U);
}

TEST(TestVideoColorPolicyAuthority, ExistsBeforeRenderManagerAndPublishesEnvironment)
{
  VideoColorPolicyAuthority authority;
  EXPECT_EQ(authority.GetAuthorityState(), VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED);

  auto candidate = Candidate();
  candidate.hasOutputEnvironment = true;
  candidate.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.range = OutputColorRange::FULL;
  candidate.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  candidate.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::POLICY_FALLBACK;

  const auto published = authority.Publish(candidate);
  ASSERT_TRUE(published.HasValidGenerations());
  ASSERT_TRUE(published.hasOutputEnvironment);
  EXPECT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());
  EXPECT_EQ(published.outputEnvironment.displayGeneration, published.display.generation);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration, 1U);
  EXPECT_NE(published.outputEnvironment.settingsGeneration, 0U);
}

TEST(TestVideoColorPolicyAuthority, EquivalentPublicationPreservesAllGenerations)
{
  VideoColorPolicyAuthority authority;
  const auto initial = authority.Publish(Candidate());
  const auto repeated = authority.Publish(Candidate());
  EXPECT_EQ(GetAuthorityTuple(repeated), GetAuthorityTuple(initial));
}

TEST(TestVideoColorPolicyAuthority, ComponentChangesAdvanceOnlyTheirDomain)
{
  VideoColorPolicyAuthority authority;
  const auto initial = authority.Publish(Candidate());

  auto renderer = Candidate();
  renderer.renderer.pqToneMapping = true;
  const auto rendererChanged = authority.Publish(renderer);
  EXPECT_NE(rendererChanged.renderer.generation, initial.renderer.generation);
  EXPECT_EQ(rendererChanged.display.generation, initial.display.generation);
  EXPECT_EQ(rendererChanged.settings.generation, initial.settings.generation);

  auto display = renderer;
  display.display.hdrOutputRouteEnabled = true;
  const auto displayChanged = authority.Publish(display);
  EXPECT_EQ(displayChanged.renderer.generation, rendererChanged.renderer.generation);
  EXPECT_NE(displayChanged.display.generation, rendererChanged.display.generation);
  EXPECT_EQ(displayChanged.settings.generation, rendererChanged.settings.generation);

  auto settings = display;
  settings.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto settingsChanged = authority.Publish(settings);
  EXPECT_EQ(settingsChanged.renderer.generation, displayChanged.renderer.generation);
  EXPECT_EQ(settingsChanged.display.generation, displayChanged.display.generation);
  EXPECT_NE(settingsChanged.settings.generation, displayChanged.settings.generation);
}

TEST(TestVideoColorPolicySnapshots, VideoOnlySettingsPreserveOutputEnvironmentIdentity)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  auto changed = CandidateWithEnvironment();
  changed.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;

  const auto published = owner.Publish(changed);
  EXPECT_EQ(published.settings.generation, initial.settings.generation + 1U);
  EXPECT_EQ(published.display.generation, initial.display.generation);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration);
  EXPECT_EQ(published.outputEnvironment.Identity(), initial.outputEnvironment.Identity());
  EXPECT_EQ(published.outputEnvironment.guiReferenceWhiteNits,
            initial.outputEnvironment.guiReferenceWhiteNits);
  EXPECT_EQ(published.outputEnvironment.range, initial.outputEnvironment.range);
}

TEST(TestVideoColorPolicySnapshots, EffectiveGuiReferenceWhiteChangeAdvancesEnvironmentDomain)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  auto changed = CandidateWithEnvironment();
  changed.outputEnvironment.guiReferenceWhiteNits = 250.0F;

  const auto published = owner.Publish(changed);
  EXPECT_EQ(published.settings.generation, initial.settings.generation + 1U);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration + 1U);
  EXPECT_NE(published.outputEnvironment.Identity(), initial.outputEnvironment.Identity());
  EXPECT_FLOAT_EQ(*initial.outputEnvironment.guiReferenceWhiteNits, 203.0F);
  EXPECT_FLOAT_EQ(*published.outputEnvironment.guiReferenceWhiteNits, 250.0F);
}

TEST(TestVideoColorPolicySnapshots, EffectiveRangeChangeAdvancesEnvironmentDomain)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  auto changed = CandidateWithEnvironment();
  changed.outputEnvironment.range = OutputColorRange::LIMITED;

  const auto published = owner.Publish(changed);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration + 1U);
  EXPECT_EQ(published.display.generation, initial.display.generation);
  EXPECT_EQ(published.outputEnvironment.range, OutputColorRange::LIMITED);
}

TEST(TestVideoColorPolicySnapshots, DisplayOnlyChangeAdvancesOnlyDisplayEnvironmentIdentity)
{
  VideoColorPolicySnapshotOwner owner;
  auto initialCandidate = CandidateWithEnvironment();
  initialCandidate.outputEnvironment.displayQuery.status =
      DisplayCapabilityQueryStatus::AVAILABLE;
  initialCandidate.outputEnvironment.displayQuery.peakLuminanceNits = 500.0F;
  const auto initial = owner.Publish(initialCandidate);

  auto changed = initialCandidate;
  changed.outputEnvironment.displayQuery.peakLuminanceNits = 750.0F;
  const auto published = owner.Publish(changed);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration);
  EXPECT_EQ(published.display.generation, initial.display.generation + 1U);
  EXPECT_EQ(published.settings.generation, initial.settings.generation);
  EXPECT_NE(published.outputEnvironment.Identity(), initial.outputEnvironment.Identity());
}

TEST(TestVideoColorPolicySnapshots, EffectiveHdrRouteChangeIsNotEquivalentRepublication)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = CandidateWithEnvironment();
  candidate.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  candidate.outputEnvironment.displayQuery.capabilities.SetHDR10();
  candidate.display = MakeConservativeDisplayColorCapabilities(
      candidate.outputEnvironment.displayQuery, false);
  const auto sdr = owner.Publish(candidate);
  candidate.display = MakeConservativeDisplayColorCapabilities(
      candidate.outputEnvironment.displayQuery, true);
  const auto hdr = owner.Publish(candidate);

  EXPECT_EQ(hdr.display.generation, sdr.display.generation + 1U);
  EXPECT_EQ(hdr.outputEnvironment.settingsGeneration, sdr.outputEnvironment.settingsGeneration);
  EXPECT_FALSE(HasSameOutputEnvironmentDisplayFacts(sdr.outputEnvironment, hdr.outputEnvironment));
  EXPECT_FALSE(HasSameOutputEnvironmentSnapshot(sdr.outputEnvironment, hdr.outputEnvironment));
  EXPECT_TRUE(HasSameOutputEnvironmentPolicyFacts(sdr.outputEnvironment, hdr.outputEnvironment));

  const auto repeated = owner.Publish(candidate);
  EXPECT_EQ(repeated.outputEnvironment.Identity(), hdr.outputEnvironment.Identity());
  EXPECT_TRUE(HasSameOutputEnvironmentSnapshot(repeated.outputEnvironment, hdr.outputEnvironment));

  ASSERT_EQ(owner.Revoke(Request(VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE),
                         GetAuthorityTuple(repeated)).outcome,
            VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  const auto republished = owner.Publish(candidate);
  EXPECT_NE(republished.outputEnvironment.Identity(), hdr.outputEnvironment.Identity());
  EXPECT_TRUE(HasSameOutputEnvironmentSnapshot(republished.outputEnvironment, hdr.outputEnvironment));

  candidate.display = MakeConservativeDisplayColorCapabilities(
      candidate.outputEnvironment.displayQuery, false);
  const auto restored = owner.Publish(candidate);
  EXPECT_FALSE(HasSameOutputEnvironmentSnapshot(republished.outputEnvironment,
                                                restored.outputEnvironment));
  EXPECT_TRUE(HasSameOutputEnvironmentSnapshot(sdr.outputEnvironment, restored.outputEnvironment));
}

TEST(TestVideoColorPolicySnapshots, IdenticalEffectiveEnvironmentDoesNotAdvanceItsGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  auto equivalent = CandidateWithEnvironment();
  equivalent.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto changedVideoPolicy = owner.Publish(equivalent);
  const auto repeated = owner.Publish(equivalent);

  EXPECT_EQ(changedVideoPolicy.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration);
  EXPECT_EQ(repeated.outputEnvironment.settingsGeneration,
            changedVideoPolicy.outputEnvironment.settingsGeneration);
  EXPECT_EQ(repeated.outputEnvironment.Identity(), changedVideoPolicy.outputEnvironment.Identity());
}

TEST(TestVideoColorPolicySnapshots, IndependentGenerationDomainsRequireTheirOwnAuthority)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());

  auto changed = CandidateWithEnvironment();
  changed.settings.toneMapMethod = VideoToneMapMethod::REINHARD;
  changed.settings.toneMapParameter = 0.5F;

  const auto current = owner.Publish(changed);

  ASSERT_NE(current.settings.generation, initial.settings.generation);
  ASSERT_EQ(current.outputEnvironment.Identity(),
            initial.outputEnvironment.Identity());
  ASSERT_NE(current.settings.generation,
            current.outputEnvironment.settingsGeneration);

  EXPECT_TRUE(MatchesPolicyAndOutputEnvironment(
      current, GetAuthorityTuple(current), current.outputEnvironment));

  EXPECT_FALSE(MatchesPolicyAndOutputEnvironment(
      current, GetAuthorityTuple(initial), current.outputEnvironment));

  auto wrongEnvironment = current.outputEnvironment;
  ++wrongEnvironment.settingsGeneration;

  EXPECT_FALSE(MatchesPolicyAndOutputEnvironment(
      current, GetAuthorityTuple(current), wrongEnvironment));

  auto forgedPolicy = GetAuthorityTuple(current);
  forgedPolicy.settingsGeneration = current.outputEnvironment.settingsGeneration;

  EXPECT_FALSE(MatchesPolicyAndOutputEnvironment(
      current, forgedPolicy, current.outputEnvironment));

  auto forgedFacts = current.outputEnvironment;
  forgedFacts.guiReferenceWhiteNits = 999.0F;

  EXPECT_FALSE(MatchesPolicyAndOutputEnvironment(
      current, GetAuthorityTuple(current), forgedFacts));
}

TEST(TestVideoColorPolicySnapshots, MixedChangesAdvanceBothSettingsDomainsIndependently)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  auto videoOnly = CandidateWithEnvironment();
  videoOnly.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto videoChanged = owner.Publish(videoOnly);

  auto changed = CandidateWithEnvironment();
  changed.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  changed.outputEnvironment.guiReferenceWhiteNits = 250.0F;

  const auto published = owner.Publish(changed);
  EXPECT_EQ(videoChanged.settings.generation, initial.settings.generation + 1U);
  EXPECT_EQ(videoChanged.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration);
  EXPECT_EQ(published.settings.generation, videoChanged.settings.generation + 1U);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            videoChanged.outputEnvironment.settingsGeneration + 1U);
  EXPECT_NE(published.settings.generation,
            published.outputEnvironment.settingsGeneration);
}

TEST(TestVideoColorPolicySnapshots, RevocationNeverReusesEnvironmentSettingsIdentity)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());
  ASSERT_TRUE(initial.HasValidGenerations());
  const auto revoked = owner.Revoke(Request(VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT),
                                    GetAuthorityTuple(initial));
  ASSERT_EQ(revoked.outcome, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);

  const auto republished = owner.Publish(CandidateWithEnvironment());
  EXPECT_EQ(republished.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration + 1U);
  EXPECT_NE(republished.outputEnvironment.Identity(), initial.outputEnvironment.Identity());
  EXPECT_TRUE(republished.HasValidGenerations());
}

TEST(TestVideoColorPolicySnapshots, ReferenceWhiteValuesRemainRepresentable)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = CandidateWithEnvironment();
  for (const float nits : {100.0F, 203.0F, 250.0F, 1000.0F})
  {
    candidate.outputEnvironment.guiReferenceWhiteNits = nits;
    const auto published = owner.Publish(candidate);
    ASSERT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());
    EXPECT_FLOAT_EQ(*published.outputEnvironment.guiReferenceWhiteNits, nits);
    EXPECT_TRUE(published.outputEnvironment.Identity().IsValid());
  }
}

TEST(TestVideoColorPolicySnapshots, ConservativePqDisplayPublishesNamedTargetPeak)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities = capabilities;
  const auto display = MakeConservativeDisplayColorCapabilities(query, true);
  ASSERT_TRUE(display.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*display.peakLuminanceNits, CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS);
  EXPECT_FALSE(display.minimumLuminanceNits);
  EXPECT_EQ(display.luminanceSource, HdrOutputLuminanceSource::PLATFORM_FALLBACK);
}

TEST(TestVideoColorPolicySnapshots, OutputSdrWitnessIsADisplayFact)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities = capabilities;
  const auto hdrOutput = MakeConservativeDisplayColorCapabilities(query, true);
  auto witnessedSdr = hdrOutput;
  witnessedSdr.compositorOutputHdrState = false;
  // A witness change must republish the display snapshot even though the compositor's PQ
  // route and its fallback luminance are unchanged.
  EXPECT_FALSE(HasSameDisplayColorCapabilities(hdrOutput, witnessedSdr));
  EXPECT_FALSE(hdrOutput.compositorOutputHdrState);
}

TEST(TestVideoColorPolicySnapshots, UnknownHdrWitnessDiffersFromWitnessedHdrAndSdr)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = Candidate();
  candidate.display.hdrOutputRouteEnabled = true;
  candidate.display.compositorOutputHdrState = std::nullopt;
  const auto unknown = owner.Publish(candidate);

  candidate.display.compositorOutputHdrState = true;
  const auto witnessedHdr = owner.Publish(candidate);
  EXPECT_EQ(witnessedHdr.display.generation, unknown.display.generation);
  EXPECT_EQ(witnessedHdr.outputEnvironment.displayGeneration,
            unknown.outputEnvironment.displayGeneration);
  EXPECT_EQ(witnessedHdr.display.compositorOutputHdrState, std::optional<bool>{true});
  EXPECT_FALSE(HasSameDisplayColorCapabilities(unknown.display, witnessedHdr.display));

  candidate.display.compositorOutputHdrState = false;
  const auto witnessedSdr = owner.Publish(candidate);
  EXPECT_EQ(witnessedSdr.display.generation, witnessedHdr.display.generation + 1);
  EXPECT_EQ(witnessedSdr.display.compositorOutputHdrState, std::optional<bool>{false});

  candidate.display.compositorOutputHdrState = true;
  const auto restoredHdr = owner.Publish(candidate);
  EXPECT_EQ(restoredHdr.display.generation, witnessedSdr.display.generation + 1);
  EXPECT_EQ(restoredHdr.display.compositorOutputHdrState, std::optional<bool>{true});

  candidate.display.compositorOutputHdrState = std::nullopt;
  const auto restoredUnknown = owner.Publish(candidate);
  EXPECT_EQ(restoredUnknown.display.generation, restoredHdr.display.generation);
  EXPECT_FALSE(restoredUnknown.display.compositorOutputHdrState);
  EXPECT_FALSE(HasSameDisplayColorCapabilities(restoredHdr.display, restoredUnknown.display));
}

TEST(TestVideoColorPolicySnapshots, CompositorWitnessChangesWithoutHdrRouteDoNotAdvanceGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = CandidateWithEnvironment();
  candidate.display.hdrOutputRouteEnabled = false;
  candidate.display.compositorOutputHdrState = std::nullopt;
  const auto unknown = owner.Publish(candidate);

  candidate.display.compositorOutputHdrState = true;
  const auto witnessedHdr = owner.Publish(candidate);
  EXPECT_EQ(witnessedHdr.display.generation, unknown.display.generation);
  EXPECT_EQ(witnessedHdr.display.compositorOutputHdrState, std::optional<bool>{true});
  EXPECT_FALSE(HasSameDisplayColorCapabilities(unknown.display, witnessedHdr.display));

  candidate.display.compositorOutputHdrState = false;
  const auto witnessedSdr = owner.Publish(candidate);
  EXPECT_EQ(witnessedSdr.display.generation, unknown.display.generation);
  EXPECT_EQ(witnessedSdr.outputEnvironment.displayGeneration,
            unknown.outputEnvironment.displayGeneration);
  EXPECT_EQ(witnessedSdr.display.compositorOutputHdrState, std::optional<bool>{false});
  EXPECT_TRUE(witnessedSdr.HasValidGenerations());
}

TEST(TestVideoColorPolicySnapshots, DisplayLuminanceChangeAdvancesOnlyDisplayGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = Candidate();
  candidate.display.hdrOutputRouteEnabled = true;
  candidate.display.peakLuminanceNits = 750.0F;
  candidate.display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  const auto initial = owner.Publish(candidate);

  candidate.display.peakLuminanceNits = 1000.0F;
  const auto changed = owner.Publish(candidate);
  EXPECT_EQ(changed.renderer.generation, initial.renderer.generation);
  EXPECT_EQ(changed.display.generation, initial.display.generation + 1);
  EXPECT_EQ(changed.settings.generation, initial.settings.generation);
}

TEST(TestVideoColorPolicySnapshots, DolbyVisionResidualCapabilityAdvancesOnlyRendererGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());

  auto candidate = Candidate();
  candidate.renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  const auto changed = owner.Publish(candidate);
  EXPECT_EQ(changed.renderer.generation, initial.renderer.generation + 1);
  EXPECT_EQ(changed.display.generation, initial.display.generation);
  EXPECT_EQ(changed.settings.generation, initial.settings.generation);
}

TEST(TestVideoColorPolicySnapshots, CapabilityAuthorityStatusChangesDisplayGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto candidate = Candidate();
  candidate.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::NOT_QUERIED;
  candidate.display.pqBt2020 = false;
  const auto unknown = owner.Publish(candidate);

  candidate.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  const auto availableFalse = owner.Publish(candidate);
  EXPECT_EQ(availableFalse.display.generation, unknown.display.generation + 1);

  candidate.display.pqBt2020 = true;
  const auto availableTrue = owner.Publish(candidate);
  EXPECT_EQ(availableTrue.display.generation, availableFalse.display.generation + 1);
}

TEST(TestVideoColorPolicySnapshots, ComponentsAdvanceIndependentlyAndAtomically)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());

  auto rendererChange = Candidate();
  rendererChange.renderer.pqToneMapping = true;
  const auto renderer = owner.Publish(rendererChange);
  EXPECT_EQ(renderer.renderer.generation, 2U);
  EXPECT_EQ(renderer.display.generation, initial.display.generation);
  EXPECT_EQ(renderer.settings.generation, initial.settings.generation);

  auto displayChange = rendererChange;
  displayChange.display.hdrOutputRouteEnabled = true;
  const auto display = owner.Publish(displayChange);
  EXPECT_EQ(display.renderer.generation, renderer.renderer.generation);
  EXPECT_EQ(display.display.generation, 2U);
  EXPECT_EQ(display.settings.generation, renderer.settings.generation);

  auto settingsChange = displayChange;
  settingsChange.settings.toneMapParameter = 1.25F;
  const auto settings = owner.Publish(settingsChange);
  EXPECT_EQ(settings.renderer.generation, display.renderer.generation);
  EXPECT_EQ(settings.display.generation, display.display.generation);
  EXPECT_EQ(settings.settings.generation, 2U);

  auto allChange = settingsChange;
  allChange.renderer.hlg = HlgProcessingCapability::CONVERT_TO_SDR;
  allChange.display.pqBt2020 = false;
  allChange.settings.rendererPreference = RendererPreference::COLOR_PROCESSOR;
  const auto all = owner.Publish(allChange);
  EXPECT_EQ(all.renderer.generation, 3U);
  EXPECT_EQ(all.display.generation, 3U);
  EXPECT_EQ(all.settings.generation, 3U);
}

TEST(TestVideoColorPolicySnapshots, NormalizationAvoidsMeaninglessSettingsGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  auto first = Candidate();
  first.settings.toneMapMethod = VideoToneMapMethod::OFF;
  first.settings.toneMapParameter = 0.5F;
  const auto initial = owner.Publish(first);

  auto equivalent = first;
  equivalent.settings.toneMapParameter = 4.0F;
  const auto repeated = owner.Publish(equivalent);
  EXPECT_EQ(repeated.settings.generation, initial.settings.generation);
  EXPECT_FLOAT_EQ(repeated.settings.toneMapParameter, 1.0F);
}

TEST(TestVideoColorPolicySnapshots, PeakDetectionPreferenceAdvancesSettingsGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(Candidate());

  auto changed = Candidate();
  changed.settings.peakDetectionPreference = VideoPeakDetectionPreference::ON;
  EXPECT_FALSE(HasSameVideoColorPolicySettings(initial.settings, changed.settings));

  const auto published = owner.Publish(changed);
  EXPECT_EQ(published.settings.generation, initial.settings.generation + 1U);
  EXPECT_EQ(published.settings.peakDetectionPreference,
            VideoPeakDetectionPreference::ON);
}

TEST(TestVideoColorPolicySnapshots, ProcessingPreferencesPublishWithoutAdvancingAnyGeneration)
{
  VideoColorPolicySnapshotOwner owner;
  const auto initial = owner.Publish(CandidateWithEnvironment());

  // Brightness, contrast and the scaler preset reach every later picture through the published
  // snapshot, without revoking the committed output.
  auto adjusted = CandidateWithEnvironment();
  adjusted.settings.pictureAdjustment = {65.0F, 40.0F};
  adjusted.settings.scalerPreset = VideoScalerPreset::MITCHELL;
  const auto published = owner.Publish(adjusted);
  EXPECT_EQ(published.renderer.generation, initial.renderer.generation);
  EXPECT_EQ(published.display.generation, initial.display.generation);
  EXPECT_EQ(published.settings.generation, initial.settings.generation);
  EXPECT_EQ(published.outputEnvironment.settingsGeneration,
            initial.outputEnvironment.settingsGeneration);
  EXPECT_EQ(published.settings.pictureAdjustment, adjusted.settings.pictureAdjustment);
  EXPECT_EQ(published.settings.scalerPreset, VideoScalerPreset::MITCHELL);
  ASSERT_TRUE(owner.GetPublished());
  EXPECT_EQ(owner.GetPublished()->settings.pictureAdjustment,
            adjusted.settings.pictureAdjustment);

  // An output-policy preference in the same publication still advances the settings generation.
  auto rerouted = adjusted;
  rerouted.settings.peakDetectionPreference = VideoPeakDetectionPreference::ON;
  const auto requalified = owner.Publish(rerouted);
  EXPECT_EQ(requalified.settings.generation, published.settings.generation + 1U);
}

TEST(TestVideoColorPolicySnapshots, GenerationOverflowCannotPublishZeroOrDuplicate)
{
  EXPECT_EQ(NextSemanticGeneration(0), 1U);
  EXPECT_EQ(NextSemanticGeneration(41), 42U);
  EXPECT_THROW((void)NextSemanticGeneration(std::numeric_limits<uint64_t>::max()),
               std::overflow_error);
}

TEST(TestVideoColorPolicySnapshots, SemanticEqualityIgnoresGeneration)
{
  auto left = Candidate();
  auto right = left;
  left.renderer.generation = 1;
  right.renderer.generation = 99;
  left.display.generation = 2;
  right.display.generation = 98;
  left.settings.generation = 3;
  right.settings.generation = 97;
  EXPECT_TRUE(HasSameRendererColorCapabilities(left.renderer, right.renderer));
  right.renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  EXPECT_FALSE(HasSameRendererColorCapabilities(left.renderer, right.renderer));
  right = left;
  right.renderer.renderTargetMode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  EXPECT_FALSE(HasSameRendererColorCapabilities(left.renderer, right.renderer));
  right = left;
  right.renderer.toneMapMethods = VideoToneMapMethodCapability::REINHARD |
                                  VideoToneMapMethodCapability::HABLE;
  EXPECT_FALSE(HasSameRendererColorCapabilities(left.renderer, right.renderer));
  EXPECT_TRUE(HasSameDisplayColorCapabilities(left.display, right.display));
  EXPECT_TRUE(HasSameVideoColorPolicySettings(left.settings, right.settings));
}

TEST(TestVideoColorPolicySnapshots, ConservativeDisplayAdapterDoesNotOverclaimNativeOutput)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  capabilities.SetHLG();
  capabilities.SetHDR10Plus();
  capabilities.SetDolbyVision();

  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities = capabilities;
  const auto display = MakeConservativeDisplayColorCapabilities(query, true);
  EXPECT_TRUE(display.hdrOutputRouteEnabled);
  EXPECT_TRUE(display.pqBt2020);
  EXPECT_EQ(display.hlg, HlgOutputCapability::NONE);
  EXPECT_FALSE(display.hdr10Plus);
  EXPECT_FALSE(display.nativeDolbyVision);
  ASSERT_TRUE(display.peakLuminanceNits);
  EXPECT_FLOAT_EQ(*display.peakLuminanceNits, CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS);
  EXPECT_EQ(display.luminanceSource, HdrOutputLuminanceSource::PLATFORM_FALLBACK);
}

TEST(TestVideoColorPolicySnapshots, HdrPolicyCanPrecedeSurfaceActivation)
{
  CHDRCapabilities capabilities;
  capabilities.SetHDR10();
  EXPECT_TRUE(IsHdrPolicyOutputEnabled(capabilities, false, true));
  EXPECT_TRUE(IsHdrPolicyOutputEnabled(capabilities, true, false));
  EXPECT_FALSE(IsHdrPolicyOutputEnabled(capabilities, false, false));

  CHDRCapabilities sdrCapabilities;
  EXPECT_FALSE(IsHdrPolicyOutputEnabled(sdrCapabilities, false, true));
}
