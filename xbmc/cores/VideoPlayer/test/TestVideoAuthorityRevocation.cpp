/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoAuthorityRevocation.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
using Event = VideoAuthorityRevocationEvent;
using Scope = VideoAuthorityRevocationScope;
using Status = VideoAuthorityRevocationValidationStatus;

struct EventScopes
{
  Event event;
  Scope minimum;
};

constexpr Scope PRESENTATION_OUTPUT =
    Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY;
constexpr Scope PREPARATION_AWARE_PRESENTATION_OUTPUT =
    PRESENTATION_OUTPUT | Scope::PLATFORM_PREPARATION;
constexpr Scope PREPARATION_AWARE_OUTPUT =
    Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION;

constexpr std::array<EventScopes, 13> EVENT_SCOPES{{
    {Event::TIMELINE_INVALIDATION, PREPARATION_AWARE_PRESENTATION_OUTPUT},
    {Event::PRESENTATION_RESET, PREPARATION_AWARE_PRESENTATION_OUTPUT},
    {Event::RENDERER_RECONFIGURE,
     PREPARATION_AWARE_PRESENTATION_OUTPUT | Scope::POLICY_QUALIFICATION},
    {Event::SHUTDOWN, PREPARATION_AWARE_PRESENTATION_OUTPUT | Scope::ADMISSION},
    {Event::COLOR_POLICY_CHANGE,
     PREPARATION_AWARE_OUTPUT | Scope::POLICY_QUALIFICATION},
    {Event::OUTPUT_ADAPTER_CHANGE,
     PREPARATION_AWARE_OUTPUT | Scope::OUTPUT_TRANSITION},
    {Event::CURRENT_PRESENTATION_LOST, PREPARATION_AWARE_PRESENTATION_OUTPUT},
    {Event::OWNERSHIP_CONTAINMENT, PREPARATION_AWARE_PRESENTATION_OUTPUT | Scope::ADMISSION},
    {Event::NEWER_OUTPUT_AUTHORIZATION,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::OUTPUT_TRANSITION},
    {Event::PLATFORM_CAPABILITY_LOSS,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION},
    {Event::SURFACE_REPLACEMENT,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::PLATFORM_PREPARATION},
    {Event::FLUSH_PRESERVE, PREPARATION_AWARE_OUTPUT | Scope::POLICY_QUALIFICATION},
    {Event::FLUSH_INVALIDATE,
     PREPARATION_AWARE_PRESENTATION_OUTPUT | Scope::POLICY_QUALIFICATION},
}};

constexpr std::array<Scope, 7> INDIVIDUAL_SCOPES{{
    Scope::PRESENTATION,
    Scope::ADMISSION,
    Scope::CURRENT_OUTPUT,
    Scope::OUTPUT_AUTHORITY,
    Scope::POLICY_QUALIFICATION,
    Scope::OUTPUT_TRANSITION,
    Scope::PLATFORM_PREPARATION,
}};

template<typename T, typename = void>
struct HasGenerationMember : std::false_type
{
};

template<typename T>
struct HasGenerationMember<T, std::void_t<decltype(std::declval<T>().generation)>> : std::true_type
{
};

static_assert(std::is_aggregate_v<VideoAuthorityRevocationRequest>);
static_assert(std::is_trivially_copyable_v<VideoAuthorityRevocationRequest>);
static_assert(std::is_same_v<decltype(VideoAuthorityRevocationRequest::event), Event>);
static_assert(std::is_same_v<decltype(VideoAuthorityRevocationRequest::scopes), Scope>);
static_assert(!HasGenerationMember<VideoAuthorityRevocationRequest>::value);
} // namespace

TEST(TestVideoAuthorityRevocation, EveryEventAcceptsMinimumScopes)
{
  for (const auto& [event, minimum] : EVENT_SCOPES)
  {
    SCOPED_TRACE(ToString(event));
    EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({event, minimum}), Status::VALID);
  }
}

TEST(TestVideoAuthorityRevocation, EveryEventRejectsEachRequiredScopeWhenOmitted)
{
  for (const auto& [event, minimum] : EVENT_SCOPES)
  {
    for (const Scope scope : INDIVIDUAL_SCOPES)
    {
      if (!HasVideoAuthorityRevocationScopes(minimum, scope))
        continue;

      SCOPED_TRACE(ToString(event));
      SCOPED_TRACE(ToString(scope));
      const Scope omitted =
          static_cast<Scope>(static_cast<uint32_t>(minimum) & ~static_cast<uint32_t>(scope));
      EXPECT_NE(ValidateVideoAuthorityRevocationRequest({event, omitted}), Status::VALID);
    }
  }
}

TEST(TestVideoAuthorityRevocation, NoneIsAlwaysInvalid)
{
  for (const auto& [event, minimum] : EVENT_SCOPES)
  {
    static_cast<void>(minimum);
    SCOPED_TRACE(ToString(event));
    EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({event, Scope::NONE}), Status::EMPTY_SCOPE);
  }
}

TEST(TestVideoAuthorityRevocation, InvalidEventsFailClosedBeforeScopeValidation)
{
  const Event belowRange = static_cast<Event>(-1);
  const Event aboveRange = static_cast<Event>(static_cast<int>(Event::FLUSH_INVALIDATE) + 1);

  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({belowRange, Scope::NONE}),
            Status::INVALID_EVENT);
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({aboveRange, Scope::NONE}),
            Status::INVALID_EVENT);
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationRequest({belowRange, PRESENTATION_OUTPUT | Scope::ADMISSION}),
      Status::INVALID_EVENT);
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest(
                {aboveRange, PRESENTATION_OUTPUT | Scope::POLICY_QUALIFICATION}),
            Status::INVALID_EVENT);
  EXPECT_STREQ(ToString(belowRange), "UNKNOWN");
  EXPECT_STREQ(ToString(aboveRange), "UNKNOWN");
  EXPECT_STREQ(ToString(Status::INVALID_EVENT), "INVALID_EVENT");
}

TEST(TestVideoAuthorityRevocation, IndependentOptionalScopesRemainCombinable)
{
  const Scope scopes = PRESENTATION_OUTPUT | Scope::POLICY_QUALIFICATION |
                       Scope::OUTPUT_TRANSITION | Scope::PLATFORM_PREPARATION;
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::TIMELINE_INVALIDATION, scopes}),
            Status::VALID);
}

TEST(TestVideoAuthorityRevocation, ColorPolicyChangeDoesNotCancelPresentation)
{
  const Scope scopes = Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                       Scope::PLATFORM_PREPARATION | Scope::POLICY_QUALIFICATION;
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::PRESENTATION));
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::COLOR_POLICY_CHANGE, scopes}),
            Status::VALID);
}

TEST(TestVideoAuthorityRevocation, NewerOutputAuthorizationDoesNotCancelPresentationOrAdmission)
{
  const Scope scopes = Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY | Scope::OUTPUT_TRANSITION;
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::PRESENTATION));
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::ADMISSION));
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::NEWER_OUTPUT_AUTHORIZATION, scopes}),
            Status::VALID);
}

TEST(TestVideoAuthorityRevocation, ShutdownRequiresAdmission)
{
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest(
                {Event::SHUTDOWN, PREPARATION_AWARE_PRESENTATION_OUTPUT}),
            Status::MISSING_REQUIRED_SCOPE);
}

TEST(TestVideoAuthorityRevocation, PreparingOwnerEventsRequirePlatformPreparation)
{
  for (const auto event : {Event::SHUTDOWN, Event::RENDERER_RECONFIGURE,
                           Event::FLUSH_INVALIDATE})
  {
    const auto it = std::find_if(EVENT_SCOPES.cbegin(), EVENT_SCOPES.cend(),
                                 [event](const EventScopes& entry) { return entry.event == event; });
    ASSERT_NE(it, EVENT_SCOPES.cend());
    EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({event, it->minimum}), Status::VALID);
    const Scope missingPlatform = static_cast<Scope>(
        static_cast<uint32_t>(it->minimum) & ~static_cast<uint32_t>(Scope::PLATFORM_PREPARATION));
    EXPECT_EQ(ValidateVideoAuthorityRevocationRequest(
                  {event, missingPlatform}),
              Status::MISSING_REQUIRED_SCOPE);
  }
}

TEST(TestVideoAuthorityRevocation, PlatformPreparationIsADeferredLogicalScope)
{
  const VideoAuthorityRevocationRequest request{Event::SURFACE_REPLACEMENT,
                                                Scope::CURRENT_OUTPUT | Scope::OUTPUT_AUTHORITY |
                                                    Scope::PLATFORM_PREPARATION};
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest(request), Status::VALID);
  EXPECT_TRUE(std::is_trivially_copyable_v<decltype(request)>);
}

TEST(TestVideoAuthorityRevocation, FormattingIsStableAndOrdered)
{
  EXPECT_STREQ(ToString(Event::RENDERER_RECONFIGURE), "RENDERER_RECONFIGURE");
  EXPECT_STREQ(ToString(Status::MISSING_REQUIRED_SCOPE), "MISSING_REQUIRED_SCOPE");
  EXPECT_EQ(ToString(Scope::NONE), "NONE");
  EXPECT_EQ(ToString(Scope::PLATFORM_PREPARATION | Scope::PRESENTATION |
                     Scope::POLICY_QUALIFICATION | Scope::CURRENT_OUTPUT),
            "PRESENTATION|CURRENT_OUTPUT|POLICY_QUALIFICATION|PLATFORM_PREPARATION");
  const Scope unknown = static_cast<Scope>(1U << 31);
  EXPECT_EQ(ToString(unknown), "UNKNOWN");
  EXPECT_EQ(ToString(Scope::OUTPUT_AUTHORITY | Scope::PRESENTATION | unknown),
            "PRESENTATION|OUTPUT_AUTHORITY|UNKNOWN");
}

TEST(TestVideoAuthorityRevocation, DefaultRequestCannotValidate)
{
  const VideoAuthorityRevocationRequest request{};
  EXPECT_EQ(request.scopes, Scope::NONE);
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest(request), Status::EMPTY_SCOPE);
}

TEST(TestVideoAuthorityRevocation, ModelContainsOnlyEventAndLogicalScopes)
{
  EXPECT_TRUE(std::is_standard_layout_v<VideoAuthorityRevocationRequest>);
  EXPECT_TRUE((std::is_same_v<decltype(VideoAuthorityRevocationRequest::event), Event>));
  EXPECT_TRUE((std::is_same_v<decltype(VideoAuthorityRevocationRequest::scopes), Scope>));
}

namespace
{
using Target = VideoAuthorityRevocationTarget;
using Binding = VideoAuthorityTargetBindingRequirement;
using TargetStatus = VideoAuthorityTargetValidationStatus;
using Outcome = VideoAuthorityTargetOutcome;
using Obligation = VideoAuthorityTargetObligation;
using Profile = VideoAuthorityBindingValidationProfile;

VideoAuthorityRevocationTransactionResult CompleteNoLiveObligationTransaction(Event event)
{
  VideoAuthorityRevocationTransactionResult transaction;
  transaction.event = event;
  const auto* rules = GetVideoAuthorityRevocationTargetRules(event);
  if (!rules)
    return transaction;

  for (const auto& rule : *rules)
  {
    transaction.applicableTargets.push_back(rule.target);
    const bool deferred = rule.binding != Binding::CURRENTLY_REQUIRED;
    transaction.targetResults.push_back(
        {rule.target, deferred ? Outcome::TARGET_UNAVAILABLE : Outcome::NO_OBLIGATION,
         Obligation::NONE, VideoAuthorityTargetFailureReason::NONE, std::nullopt});
  }
  return transaction;
}

VideoAuthorityCleanupObligationSnapshot Cleanup(Target target, VideoAuthorityCleanupState state)
{
  return {target, state, VideoAuthorityCleanupIdentity{41, 73},
          VideoAuthorityCleanupDiagnostic::BACKEND_RELEASE};
}

VideoAuthorityTargetResult* FindResult(VideoAuthorityRevocationTransactionResult& transaction,
                                       Target target)
{
  const auto it = std::find_if(transaction.targetResults.begin(), transaction.targetResults.end(),
                               [target](const auto& result) { return result.target == target; });
  return it == transaction.targetResults.end() ? nullptr : &*it;
}
} // namespace

TEST(TestVideoAuthorityRevocationTargetContract, EveryOfficialEventHasOneValidatedMapping)
{
  const auto& events = GetVideoAuthorityRevocationEvents();
  EXPECT_EQ(events.size(), 13U);
  for (std::size_t index = 0; index < events.size(); ++index)
  {
    EXPECT_EQ(std::find(events.begin() + index + 1, events.end(), events[index]), events.end());
    const auto* rules = GetVideoAuthorityRevocationTargetRules(events[index]);
    ASSERT_NE(rules, nullptr) << ToString(events[index]);
    EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(events[index], *rules),
              TargetStatus::VALID)
        << ToString(events[index]);
  }
}

TEST(TestVideoAuthorityRevocationTargetContract, UnknownEventAndEmptyMappingFailClosed)
{
  const auto unknown = static_cast<Event>(-1);
  EXPECT_EQ(GetVideoAuthorityRevocationTargetRules(unknown), nullptr);
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(unknown, {}), TargetStatus::INVALID_EVENT);
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, {}),
            TargetStatus::NO_TARGET_MAPPING);
}

TEST(TestVideoAuthorityRevocationTargetContract, VocabularyContainsAllDistinctCategories)
{
  const auto& targets = GetVideoAuthorityRevocationTargets();
  EXPECT_EQ(targets.size(), 10U);
  for (std::size_t index = 0; index < targets.size(); ++index)
    EXPECT_EQ(std::find(targets.begin() + index + 1, targets.end(), targets[index]), targets.end());

  EXPECT_NE(std::find(targets.begin(), targets.end(), Target::PREPARING_RESOURCE_OWNER),
            targets.end());
  EXPECT_NE(std::find(targets.begin(), targets.end(), Target::SURFACE_ACTIVATION_MAILBOX),
            targets.end());
  EXPECT_NE(std::find(targets.begin(), targets.end(), Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX),
            targets.end());
  EXPECT_NE(Target::SURFACE_ACTIVATION_MAILBOX, Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  EXPECT_NE(std::find(targets.begin(), targets.end(), Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY),
            targets.end());
  EXPECT_NE(std::find(targets.begin(), targets.end(), Target::CLEANUP_OBLIGATION_REPORTER),
            targets.end());
}

TEST(TestVideoAuthorityRevocationTargetContract, CurrentTargetsNameOnlyRealProductionAuthorities)
{
  constexpr std::array<Target, 5> currentAuthorities{{
      Target::ADMISSION_SUBMISSION,
      Target::CURRENT_PRESENTATION,
      Target::POLICY_INPUT_SNAPSHOT_AUTHORITY,
      Target::OUTPUT_AUTHORIZATION,
      Target::OUTPUT_PREPARATION_COLLECTOR,
  }};

  for (const Target target : currentAuthorities)
  {
    const auto& targets = GetVideoAuthorityRevocationTargets();
    EXPECT_NE(std::find(targets.begin(), targets.end(), target), targets.end());
    bool found{false};
    for (const Event event : GetVideoAuthorityRevocationEvents())
    {
      const auto* rules = GetVideoAuthorityRevocationTargetRules(event);
      ASSERT_NE(rules, nullptr);
      const auto rule = std::find_if(rules->begin(), rules->end(), [target](const auto& value)
                                     { return value.target == target; });
      if (rule == rules->end())
        continue;
      found = true;
      EXPECT_EQ(rule->binding, Binding::CURRENTLY_REQUIRED);
    }
    EXPECT_TRUE(found) << ToString(target);
  }

  for (const Target target : GetVideoAuthorityRevocationTargets())
  {
    const std::string name = ToString(target);
    EXPECT_NE(name, "POLICY_RESULT_PUBLICATION");
    EXPECT_NE(name, "CANDIDATE_OUTPUT_CONTRACT_PUBLICATION");
  }
}

TEST(TestVideoAuthorityRevocationTargetContract, FrameValuesAndDiagnosticsAreNotTargets)
{
  const auto& targets = GetVideoAuthorityRevocationTargets();
  EXPECT_EQ(targets.size(), 10U);
  for (const Target target : targets)
  {
    const std::string name = ToString(target);
    EXPECT_EQ(name.find("POLICY_RESULT"), std::string::npos);
    EXPECT_EQ(name.find("SEMANTIC_CANDIDATE"), std::string::npos);
    EXPECT_EQ(name.find("OUTPUT_CONTRACT"), std::string::npos);
    EXPECT_EQ(name.find("DIAGNOSTIC"), std::string::npos);
  }
}

TEST(TestVideoAuthorityRevocationTargetContract, ContractsRemainUnderVideoOutputAuthority)
{
  for (const Event event : {Event::OUTPUT_ADAPTER_CHANGE, Event::NEWER_OUTPUT_AUTHORIZATION,
                            Event::PLATFORM_CAPABILITY_LOSS, Event::SURFACE_REPLACEMENT})
  {
    const auto* rules = GetVideoAuthorityRevocationTargetRules(event);
    ASSERT_NE(rules, nullptr);
    EXPECT_NE(std::find_if(rules->begin(), rules->end(), [](const auto& rule)
                           { return rule.target == Target::OUTPUT_AUTHORIZATION; }),
              rules->end());
  }
}

TEST(TestVideoAuthorityRevocationTargetContract,
     PolicyInputSnapshotsFollowQualificationNotTimelineAuthority)
{
  const auto hasPolicyInputAuthority = [](Event event)
  {
    const auto* rules = GetVideoAuthorityRevocationTargetRules(event);
    if (!rules)
      return false;
    return std::any_of(rules->begin(), rules->end(), [](const auto& rule)
                       { return rule.target == Target::POLICY_INPUT_SNAPSHOT_AUTHORITY; });
  };

  EXPECT_FALSE(hasPolicyInputAuthority(Event::TIMELINE_INVALIDATION));
  EXPECT_FALSE(hasPolicyInputAuthority(Event::PRESENTATION_RESET));
  EXPECT_TRUE(hasPolicyInputAuthority(Event::RENDERER_RECONFIGURE));
  EXPECT_TRUE(hasPolicyInputAuthority(Event::COLOR_POLICY_CHANGE));
  EXPECT_TRUE(hasPolicyInputAuthority(Event::SHUTDOWN));
  EXPECT_TRUE(hasPolicyInputAuthority(Event::OWNERSHIP_CONTAINMENT));
}

TEST(TestVideoAuthorityRevocationTargetContract, ObsoleteAndUnknownTargetsCannotValidate)
{
  const auto* authoritative = GetVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION);
  ASSERT_NE(authoritative, nullptr);
  auto malformed = *authoritative;
  malformed.front().target = static_cast<Target>(-1);
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::INVALID_TARGET);
  EXPECT_EQ(std::string{ToString(static_cast<Target>(-1))}, "UNKNOWN");
}

TEST(TestVideoAuthorityRevocationTargetContract, MappingIsExactAndDeterministicallyOrdered)
{
  for (const Event event : GetVideoAuthorityRevocationEvents())
  {
    const auto* first = GetVideoAuthorityRevocationTargetRules(event);
    const auto* second = GetVideoAuthorityRevocationTargetRules(event);
    ASSERT_NE(first, nullptr);
    ASSERT_EQ(first, second);
    ASSERT_FALSE(first->empty());
    for (std::size_t index = 0; index < first->size(); ++index)
    {
      EXPECT_EQ((*first)[index].target,
                GetVideoAuthorityRevocationTargetRules(event)->at(index).target);
      EXPECT_NE(ToString((*first)[index].target), std::string{"UNKNOWN"});
    }
  }
}

TEST(TestVideoAuthorityRevocationTargetContract,
     MissingDuplicateUnexpectedAndContradictoryRulesFail)
{
  const auto* authoritative = GetVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION);
  ASSERT_NE(authoritative, nullptr);

  auto malformed = *authoritative;
  malformed.erase(malformed.begin());
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::MISSING_REQUIRED_TARGET);

  malformed = *authoritative;
  malformed.push_back(malformed.front());
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::DUPLICATE_TARGET);

  malformed = *authoritative;
  malformed.front().binding = Binding::DEFERRED_UNTIL_PHASE_6;
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::INVALID_BINDING_REQUIREMENT);

  malformed = *authoritative;
  malformed.front().physicalCleanupMayRemainPending =
      !malformed.front().physicalCleanupMayRemainPending;
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::CONTRADICTORY_EXPECTATION);

  malformed = *authoritative;
  malformed.front().target = static_cast<Target>(-1);
  EXPECT_EQ(ValidateVideoAuthorityRevocationTargetRules(Event::TIMELINE_INVALIDATION, malformed),
            TargetStatus::INVALID_TARGET);
}

TEST(TestVideoAuthorityRevocationTargetContract, AggregateRejectsOmissionAndDuplicate)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  ASSERT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction), TargetStatus::VALID);
  transaction.targetResults.pop_back();
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::MISSING_REQUIRED_TARGET);

  transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  transaction.targetResults.back() = transaction.targetResults.front();
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::DUPLICATE_TARGET);
  EXPECT_FALSE(SummarizeVideoAuthorityRevocationTransaction(transaction).logicalRevocationComplete);
}

TEST(TestVideoAuthorityRevocationTargetContract, DeferredUnavailableIsVisibleButNeverRevoked)
{
  const auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  const auto summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_EQ(summary.validation, TargetStatus::VALID);
  EXPECT_TRUE(summary.logicalRevocationComplete);
  EXPECT_FALSE(summary.unavailableDeferredTargets.empty());
  for (const Target target : summary.unavailableDeferredTargets)
    EXPECT_EQ(std::find(summary.revokedTargets.begin(), summary.revokedTargets.end(), target),
              summary.revokedTargets.end());
}

TEST(TestVideoAuthorityRevocationTargetContract, CurrentMandatoryTargetCannotBeUnavailable)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* admission = FindResult(transaction, Target::ADMISSION_SUBMISSION);
  ASSERT_NE(admission, nullptr);
  admission->outcome = Outcome::TARGET_UNAVAILABLE;
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::REQUIRED_TARGET_UNAVAILABLE);
}

TEST(TestVideoAuthorityRevocationTargetContract, NoObligationCannotHideObservedAuthority)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* admission = FindResult(transaction, Target::ADMISSION_SUBMISSION);
  ASSERT_NE(admission, nullptr);
  admission->obligation = Obligation::LOGICAL_AUTHORITY;
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::INVALID_OUTCOME);
}

TEST(TestVideoAuthorityRevocationTargetContract, LogicalRevocationDoesNotClaimPhysicalCompletion)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* admission = FindResult(transaction, Target::ADMISSION_SUBMISSION);
  ASSERT_NE(admission, nullptr);
  *admission = {Target::ADMISSION_SUBMISSION, Outcome::LOGICAL_AUTHORITY_REVOKED,
                Obligation::LOGICAL_AUTHORITY, VideoAuthorityTargetFailureReason::NONE,
                std::nullopt};
  const auto summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_EQ(summary.validation, TargetStatus::VALID);
  EXPECT_TRUE(summary.logicalRevocationComplete);
  EXPECT_TRUE(summary.pendingCleanup.empty());
  EXPECT_NE(std::find(summary.revokedTargets.begin(), summary.revokedTargets.end(),
                      Target::ADMISSION_SUBMISSION),
            summary.revokedTargets.end());
}

TEST(TestVideoAuthorityRevocationTargetContract, PendingAndCompleteCleanupAreExactAndSeparate)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* presentation = FindResult(transaction, Target::CURRENT_PRESENTATION);
  ASSERT_NE(presentation, nullptr);
  *presentation = {Target::CURRENT_PRESENTATION, Outcome::CLEANUP_PENDING,
                   Obligation::LOGICAL_AND_PHYSICAL, VideoAuthorityTargetFailureReason::NONE,
                   Cleanup(Target::CURRENT_PRESENTATION, VideoAuthorityCleanupState::PENDING)};
  auto summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_EQ(summary.validation, TargetStatus::VALID);
  EXPECT_TRUE(summary.logicalRevocationComplete);
  ASSERT_EQ(summary.pendingCleanup.size(), 1U);
  EXPECT_EQ(summary.pendingCleanup.front().state, VideoAuthorityCleanupState::PENDING);

  presentation->outcome = Outcome::CLEANUP_COMPLETE;
  presentation->cleanup =
      Cleanup(Target::CURRENT_PRESENTATION, VideoAuthorityCleanupState::COMPLETE);
  summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_EQ(summary.validation, TargetStatus::VALID);
  EXPECT_TRUE(summary.pendingCleanup.empty());
}

TEST(TestVideoAuthorityRevocationTargetContract, InvalidCleanupClaimsFailClosed)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* admission = FindResult(transaction, Target::ADMISSION_SUBMISSION);
  ASSERT_NE(admission, nullptr);
  *admission = {Target::ADMISSION_SUBMISSION, Outcome::CLEANUP_COMPLETE,
                Obligation::LOGICAL_AND_PHYSICAL, VideoAuthorityTargetFailureReason::NONE,
                Cleanup(Target::ADMISSION_SUBMISSION, VideoAuthorityCleanupState::COMPLETE)};
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::INVALID_CLEANUP_OBLIGATION);

  auto* presentation = FindResult(transaction, Target::CURRENT_PRESENTATION);
  ASSERT_NE(presentation, nullptr);
  *presentation = {Target::CURRENT_PRESENTATION, Outcome::CLEANUP_PENDING,
                   Obligation::LOGICAL_AND_PHYSICAL, VideoAuthorityTargetFailureReason::NONE,
                   std::nullopt};
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction),
            TargetStatus::INVALID_CLEANUP_OBLIGATION);
}

TEST(TestVideoAuthorityRevocationTargetContract, FailurePreservesOtherOutcomesAndCleanup)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  auto* admission = FindResult(transaction, Target::ADMISSION_SUBMISSION);
  auto* presentation = FindResult(transaction, Target::CURRENT_PRESENTATION);
  ASSERT_NE(admission, nullptr);
  ASSERT_NE(presentation, nullptr);
  *admission = {Target::ADMISSION_SUBMISSION, Outcome::FAILED, Obligation::LOGICAL_AUTHORITY,
                VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED, std::nullopt};
  *presentation = {Target::CURRENT_PRESENTATION, Outcome::CLEANUP_PENDING,
                   Obligation::LOGICAL_AND_PHYSICAL, VideoAuthorityTargetFailureReason::NONE,
                   Cleanup(Target::CURRENT_PRESENTATION, VideoAuthorityCleanupState::PENDING)};

  const auto summary = SummarizeVideoAuthorityRevocationTransaction(transaction);
  EXPECT_EQ(summary.validation, TargetStatus::VALID);
  EXPECT_FALSE(summary.logicalRevocationComplete);
  EXPECT_EQ(summary.failedTargets, std::vector<Target>{Target::ADMISSION_SUBMISSION});
  ASSERT_EQ(summary.pendingCleanup.size(), 1U);
  EXPECT_NE(std::find(summary.revokedTargets.begin(), summary.revokedTargets.end(),
                      Target::CURRENT_PRESENTATION),
            summary.revokedTargets.end());
}

TEST(TestVideoAuthorityRevocationTargetContract, LaterBindingProfilesForbidUnavailableTargets)
{
  auto transaction = CompleteNoLiveObligationTransaction(Event::TIMELINE_INVALIDATION);
  EXPECT_EQ(ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_5_INTERFACES),
            TargetStatus::VALID);
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_6_BINDINGS_COMPLETE),
      TargetStatus::REQUIRED_TARGET_UNAVAILABLE);

  for (auto& result : transaction.targetResults)
  {
    if (result.target == Target::PREPARING_RESOURCE_OWNER ||
        result.target == Target::CLEANUP_OBLIGATION_REPORTER)
      result = {result.target, Outcome::NO_OBLIGATION, Obligation::NONE,
                VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  }
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_6_BINDINGS_COMPLETE),
      TargetStatus::VALID);
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_7_BINDINGS_COMPLETE),
      TargetStatus::REQUIRED_TARGET_UNAVAILABLE);

  for (auto& result : transaction.targetResults)
  {
    if (result.target == Target::SURFACE_ACTIVATION_MAILBOX ||
        result.target == Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
      result = {result.target, Outcome::NO_OBLIGATION, Obligation::NONE,
                VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  }
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_7_BINDINGS_COMPLETE),
      TargetStatus::VALID);
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_8_BINDINGS_COMPLETE),
      TargetStatus::REQUIRED_TARGET_UNAVAILABLE);

  auto* active = FindResult(transaction, Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);
  ASSERT_NE(active, nullptr);
  *active = {Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, Outcome::NO_OBLIGATION, Obligation::NONE,
             VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  EXPECT_EQ(
      ValidateVideoAuthorityRevocationTransaction(transaction, Profile::PHASE_8_BINDINGS_COMPLETE),
      TargetStatus::VALID);
}

TEST(TestVideoAuthorityRevocationTargetContract, AggregateIntroducesNoGenerationDomain)
{
  static_assert(!HasGenerationMember<VideoAuthorityRevocationTransactionResult>::value);
  static_assert(!HasGenerationMember<VideoAuthorityRevocationAggregateSummary>::value);
  EXPECT_TRUE(std::is_copy_constructible_v<VideoAuthorityCleanupObligationSnapshot>);
  EXPECT_TRUE(std::is_copy_constructible_v<VideoAuthorityRevocationTransactionResult>);
}


// CORRECTED-PHASE-5-SLICE-5E-DEFERRED-TARGET-INTERFACES-TESTS
namespace
{
using DeferredTarget = VideoAuthorityRevocationTarget;
using DeferredKind = VideoAuthorityDeferredBindingKind;
using DeferredState = VideoAuthorityDeferredBindingState;
using DeferredRegistrationStatus =
    VideoAuthorityDeferredRegistrationStatus;
using DeferredUnregistrationStatus =
    VideoAuthorityDeferredUnregistrationStatus;
using DeferredRequest = VideoAuthorityDeferredTargetRequest;
using DeferredInvocation = VideoAuthorityDeferredInvocationResult;

class FakeVideoAuthorityDeferredTarget final
  : public IVideoAuthorityDeferredTarget
{
public:
  using Handler =
      std::function<VideoAuthorityTargetResult(const DeferredRequest&)>;

  FakeVideoAuthorityDeferredTarget(
      DeferredTarget target,
      DeferredKind kind = DeferredKind::TEST_ONLY)
    : m_target(target),
      m_kind(kind),
      m_handler([target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::NO_OBLIGATION,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      })
  {
  }

  DeferredTarget GetTarget() const noexcept override
  {
    return m_target;
  }

  DeferredKind GetBindingKind() const noexcept override
  {
    return m_kind;
  }

  VideoAuthorityTargetResult Revoke(
      const DeferredRequest& request) override
  {
    return m_handler(request);
  }

  void SetHandler(Handler handler)
  {
    m_handler = std::move(handler);
  }

private:
  DeferredTarget m_target;
  DeferredKind m_kind;
  Handler m_handler;
};

DeferredRequest MakeDeferredRequest(DeferredTarget target)
{
  return {
      target,
      {
          Event::TIMELINE_INVALIDATION,
          PREPARATION_AWARE_PRESENTATION_OUTPUT,
      },
  };
}

VideoAuthorityCleanupObligationSnapshot DeferredCleanup(
    DeferredTarget target,
    VideoAuthorityCleanupState state)
{
  return {
      target,
      state,
      VideoAuthorityCleanupIdentity{83, 109},
      VideoAuthorityCleanupDiagnostic::NATIVE_RESOURCE_RETIREMENT,
  };
}
} // namespace

TEST(TestVideoAuthorityDeferredTargets,
     InterfacesAreAvailableAndDeterministicallyOrdered)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto& targets = GetVideoAuthorityDeferredTargets();

  ASSERT_EQ(targets.size(), 5U);
  EXPECT_EQ(targets[0], DeferredTarget::PREPARING_RESOURCE_OWNER);
  EXPECT_EQ(targets[1], DeferredTarget::SURFACE_ACTIVATION_MAILBOX);
  EXPECT_EQ(
      targets[2],
      DeferredTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  EXPECT_EQ(
      targets[3],
      DeferredTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);
  EXPECT_EQ(targets[4], DeferredTarget::CLEANUP_OBLIGATION_REPORTER);

  for (std::size_t index = 0; index < targets.size(); ++index)
  {
    EXPECT_TRUE(IsVideoAuthorityDeferredTarget(targets[index]));
    EXPECT_EQ(
        std::find(
            targets.begin() + index + 1,
            targets.end(),
            targets[index]),
        targets.end());

    const auto binding = registry.Snapshot(targets[index]);
    EXPECT_EQ(
        binding.state,
        DeferredState::REVOCATION_INTERFACE_AVAILABLE);
    EXPECT_FALSE(binding.HasInvocationBinding());
    EXPECT_FALSE(binding.IsProductionBound());
    EXPECT_EQ(binding.registrationGeneration, 0U);
  }

  EXPECT_FALSE(IsVideoAuthorityDeferredTarget(
      DeferredTarget::CURRENT_PRESENTATION));

  const auto invalid =
      registry.Snapshot(DeferredTarget::CURRENT_PRESENTATION);
  EXPECT_EQ(invalid.state, DeferredState::INVALID_TARGET);
  EXPECT_FALSE(invalid.HasInvocationBinding());
  EXPECT_FALSE(invalid.IsProductionBound());

  const auto invalidInvocation =
      registry.Invoke(
          MakeDeferredRequest(DeferredTarget::CURRENT_PRESENTATION));
  EXPECT_EQ(
      invalidInvocation.binding.state,
      DeferredState::INVALID_TARGET);
  EXPECT_EQ(
      invalidInvocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::FAILED);
}

TEST(TestVideoAuthorityDeferredTargets,
     UnboundInvocationIsVisibleAsTargetUnavailable)
{
  VideoAuthorityDeferredTargetRegistry registry;

  for (const DeferredTarget target :
       GetVideoAuthorityDeferredTargets())
  {
    const auto invocation =
        registry.Invoke(MakeDeferredRequest(target));

    EXPECT_EQ(
        invocation.binding.state,
        DeferredState::REVOCATION_INTERFACE_AVAILABLE);
    EXPECT_EQ(
        invocation.targetResult.outcome,
        VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE);
    EXPECT_EQ(
        invocation.targetResult.obligation,
        VideoAuthorityTargetObligation::NONE);
    EXPECT_EQ(
        invocation.targetResult.failureReason,
        VideoAuthorityTargetFailureReason::NONE);
    EXPECT_FALSE(invocation.targetResult.cleanup);
  }
}

TEST(TestVideoAuthorityDeferredTargets,
     TestAdaptersCoverEveryCategoryWithoutProductionBinding)
{
  VideoAuthorityDeferredTargetRegistry registry;

  for (const DeferredTarget target :
       GetVideoAuthorityDeferredTargets())
  {
    auto owner =
        std::make_shared<FakeVideoAuthorityDeferredTarget>(target);
    const auto registration = registry.Register(target, owner);

    ASSERT_EQ(
        registration.status,
        DeferredRegistrationStatus::REGISTERED);
    ASSERT_TRUE(registration.registration);
    EXPECT_EQ(
        registration.binding.state,
        DeferredState::TEST_ADAPTER_BOUND);
    EXPECT_TRUE(registration.binding.HasInvocationBinding());
    EXPECT_FALSE(registration.binding.IsProductionBound());

    const auto invocation =
        registry.Invoke(MakeDeferredRequest(target));
    EXPECT_EQ(
        invocation.binding.state,
        DeferredState::TEST_ADAPTER_BOUND);
    EXPECT_EQ(
        invocation.targetResult.outcome,
        VideoAuthorityTargetOutcome::NO_OBLIGATION);
  }

  const VideoAuthorityDeferredBindingSnapshot productionContract{
      DeferredTarget::PREPARING_RESOURCE_OWNER,
      DeferredState::TARGET_BOUND,
      7};
  EXPECT_TRUE(productionContract.IsProductionBound());
}

TEST(TestVideoAuthorityDeferredTargets,
     InvalidNullWrongDuplicateAndContradictoryRegistrationFail)
{
  VideoAuthorityDeferredTargetRegistry registry;

  std::shared_ptr<IVideoAuthorityDeferredTarget> nullOwner;
  EXPECT_EQ(
      registry
          .Register(
              DeferredTarget::PREPARING_RESOURCE_OWNER,
              nullOwner)
          .status,
      DeferredRegistrationStatus::NULL_OWNER);

  auto currentOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::CURRENT_PRESENTATION);
  EXPECT_EQ(
      registry
          .Register(
              DeferredTarget::CURRENT_PRESENTATION,
              currentOwner)
          .status,
      DeferredRegistrationStatus::INVALID_TARGET);

  auto wrongOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::SURFACE_ACTIVATION_MAILBOX);
  EXPECT_EQ(
      registry
          .Register(
              DeferredTarget::PREPARING_RESOURCE_OWNER,
              wrongOwner)
          .status,
      DeferredRegistrationStatus::WRONG_TARGET);

  auto invalidKind =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER,
          static_cast<DeferredKind>(-1));
  EXPECT_EQ(
      registry
          .Register(
              DeferredTarget::PREPARING_RESOURCE_OWNER,
              invalidKind)
          .status,
      DeferredRegistrationStatus::INVALID_BINDING_KIND);

  auto first =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);
  ASSERT_EQ(
      registry
          .Register(
              DeferredTarget::PREPARING_RESOURCE_OWNER,
              first)
          .status,
      DeferredRegistrationStatus::REGISTERED);

  auto duplicate =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);
  EXPECT_EQ(
      registry
          .Register(
              DeferredTarget::PREPARING_RESOURCE_OWNER,
              duplicate)
          .status,
      DeferredRegistrationStatus::DUPLICATE_BINDING);
}


TEST(TestVideoAuthorityDeferredTargets,
     WrongTargetAndCrossRegistryTokensFailClosed)
{
  VideoAuthorityDeferredTargetRegistry firstRegistry;

  auto preparing =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);
  auto surface =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::SURFACE_ACTIVATION_MAILBOX);

  const auto preparingRegistration =
      firstRegistry.Register(
          DeferredTarget::PREPARING_RESOURCE_OWNER,
          preparing);
  const auto surfaceRegistration =
      firstRegistry.Register(
          DeferredTarget::SURFACE_ACTIVATION_MAILBOX,
          surface);

  ASSERT_EQ(
      preparingRegistration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(
      surfaceRegistration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(preparingRegistration.registration);
  ASSERT_TRUE(surfaceRegistration.registration);

  auto wrongTargetToken =
      *preparingRegistration.registration;
  wrongTargetToken.target =
      DeferredTarget::SURFACE_ACTIVATION_MAILBOX;

  EXPECT_EQ(
      firstRegistry.Unregister(wrongTargetToken).status,
      DeferredUnregistrationStatus::
          WRONG_REGISTRATION_DOMAIN);

  EXPECT_EQ(
      firstRegistry
          .Snapshot(
              DeferredTarget::PREPARING_RESOURCE_OWNER)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);
  EXPECT_EQ(
      firstRegistry
          .Snapshot(
              DeferredTarget::SURFACE_ACTIVATION_MAILBOX)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);

  VideoAuthorityDeferredTargetRegistry secondRegistry;
  auto secondPreparing =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);

  const auto secondRegistration =
      secondRegistry.Register(
          DeferredTarget::PREPARING_RESOURCE_OWNER,
          secondPreparing);

  ASSERT_EQ(
      secondRegistration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(secondRegistration.registration);

  EXPECT_EQ(
      secondRegistry
          .Unregister(*preparingRegistration.registration)
          .status,
      DeferredUnregistrationStatus::
          WRONG_REGISTRATION_DOMAIN);

  EXPECT_EQ(
      secondRegistry
          .Snapshot(
              DeferredTarget::PREPARING_RESOURCE_OWNER)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);

  EXPECT_NE(
      preparingRegistration.registration->domain,
      surfaceRegistration.registration->domain);
  EXPECT_NE(
      preparingRegistration.registration->domain,
      secondRegistration.registration->domain);
}

TEST(TestVideoAuthorityDeferredTargets,
     ExactUnregistrationAndTargetLocalLifetimesArePreserved)
{
  VideoAuthorityDeferredTargetRegistry registry;

  auto firstOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);
  const auto first = registry.Register(
      DeferredTarget::PREPARING_RESOURCE_OWNER,
      firstOwner);
  ASSERT_EQ(
      first.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(first.registration);

  EXPECT_EQ(
      registry.Unregister(*first.registration).status,
      DeferredUnregistrationStatus::UNREGISTERED);
  EXPECT_EQ(
      registry
          .Snapshot(DeferredTarget::PREPARING_RESOURCE_OWNER)
          .state,
      DeferredState::REVOCATION_INTERFACE_AVAILABLE);

  auto secondOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::PREPARING_RESOURCE_OWNER);
  const auto second = registry.Register(
      DeferredTarget::PREPARING_RESOURCE_OWNER,
      secondOwner);
  ASSERT_EQ(
      second.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(second.registration);
  EXPECT_GT(
      second.registration->generation,
      first.registration->generation);

  EXPECT_EQ(
      registry.Unregister(*first.registration).status,
      DeferredUnregistrationStatus::WRONG_REGISTRATION_DOMAIN);
  EXPECT_EQ(
      registry
          .Snapshot(DeferredTarget::PREPARING_RESOURCE_OWNER)
          .registrationGeneration,
      second.registration->generation);

  auto mailboxOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::SURFACE_ACTIVATION_MAILBOX);
  const auto mailbox = registry.Register(
      DeferredTarget::SURFACE_ACTIVATION_MAILBOX,
      mailboxOwner);
  ASSERT_EQ(
      mailbox.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(mailbox.registration);

  EXPECT_EQ(
      mailbox.registration->generation,
      first.registration->generation);
}


TEST(TestVideoAuthorityDeferredTargets,
     StaleTokenCannotForgeReregisteredGeneration)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto target =
      DeferredTarget::PREPARING_RESOURCE_OWNER;

  auto firstOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          target);
  const auto first =
      registry.Register(target, firstOwner);

  ASSERT_EQ(
      first.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(first.registration);

  EXPECT_EQ(
      registry.Unregister(*first.registration).status,
      DeferredUnregistrationStatus::UNREGISTERED);

  auto secondOwner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          target);
  const auto second =
      registry.Register(target, secondOwner);

  ASSERT_EQ(
      second.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(second.registration);

  EXPECT_NE(
      first.registration->domain,
      second.registration->domain);
  EXPECT_GT(
      second.registration->generation,
      first.registration->generation);

  auto forgedStaleToken = *first.registration;
  forgedStaleToken.generation =
      second.registration->generation;

  EXPECT_EQ(
      registry.Unregister(forgedStaleToken).status,
      DeferredUnregistrationStatus::
          WRONG_REGISTRATION_DOMAIN);

  const auto stillBound = registry.Snapshot(target);
  EXPECT_EQ(
      stillBound.state,
      DeferredState::TEST_ADAPTER_BOUND);
  EXPECT_EQ(
      stillBound.registrationGeneration,
      second.registration->generation);

  EXPECT_EQ(
      registry.Unregister(*second.registration).status,
      DeferredUnregistrationStatus::UNREGISTERED);
}

TEST(TestVideoAuthorityDeferredTargets,
     CurrentDomainWrongGenerationIsStale)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto target =
      DeferredTarget::PREPARING_RESOURCE_OWNER;

  auto owner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          target);
  const auto registration =
      registry.Register(target, owner);

  ASSERT_EQ(
      registration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(registration.registration);

  auto wrongGeneration = *registration.registration;
  ++wrongGeneration.generation;

  EXPECT_EQ(
      registry.Unregister(wrongGeneration).status,
      DeferredUnregistrationStatus::STALE_REGISTRATION);

  const auto stillBound = registry.Snapshot(target);
  EXPECT_EQ(
      stillBound.state,
      DeferredState::TEST_ADAPTER_BOUND);
  EXPECT_EQ(
      stillBound.registrationGeneration,
      registration.registration->generation);

  EXPECT_EQ(
      registry
          .Unregister(*registration.registration)
          .status,
      DeferredUnregistrationStatus::UNREGISTERED);
}

TEST(TestVideoAuthorityDeferredTargets,
     BoundOutcomesAndCleanupRemainExactAndSeparate)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto target = DeferredTarget::PREPARING_RESOURCE_OWNER;
  auto owner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(target);

  ASSERT_EQ(
      registry.Register(target, owner).status,
      DeferredRegistrationStatus::REGISTERED);

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
            VideoAuthorityTargetObligation::LOGICAL_AUTHORITY,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });
  auto invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_FALSE(invocation.targetResult.cleanup);

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::CLEANUP_PENDING,
            VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
            VideoAuthorityTargetFailureReason::NONE,
            DeferredCleanup(
                target,
                VideoAuthorityCleanupState::PENDING)};
      });
  invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::CLEANUP_PENDING);
  ASSERT_TRUE(invocation.targetResult.cleanup);
  EXPECT_EQ(
      invocation.targetResult.cleanup->state,
      VideoAuthorityCleanupState::PENDING);
  ASSERT_TRUE(invocation.targetResult.cleanup->identity);
  EXPECT_TRUE(invocation.targetResult.cleanup->identity->IsValid());

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::CLEANUP_COMPLETE,
            VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
            VideoAuthorityTargetFailureReason::NONE,
            DeferredCleanup(
                target,
                VideoAuthorityCleanupState::COMPLETE)};
      });
  invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::CLEANUP_COMPLETE);
  ASSERT_TRUE(invocation.targetResult.cleanup);
  EXPECT_EQ(
      invocation.targetResult.cleanup->state,
      VideoAuthorityCleanupState::COMPLETE);

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::FAILED,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::
                LOGICAL_MUTATION_FAILED,
            std::nullopt};
      });
  invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::FAILED);
  EXPECT_EQ(
      invocation.targetResult.failureReason,
      VideoAuthorityTargetFailureReason::
          LOGICAL_MUTATION_FAILED);
}

TEST(TestVideoAuthorityDeferredTargets,
     MalformedAndContradictoryAdapterResultsFailClosed)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto target = DeferredTarget::PREPARING_RESOURCE_OWNER;
  auto owner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(target);

  ASSERT_EQ(
      registry.Register(target, owner).status,
      DeferredRegistrationStatus::REGISTERED);

  owner->SetHandler(
      [](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            DeferredTarget::SURFACE_ACTIVATION_MAILBOX,
            VideoAuthorityTargetOutcome::NO_OBLIGATION,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });
  auto invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::FAILED);
  EXPECT_EQ(
      invocation.targetResult.failureReason,
      VideoAuthorityTargetFailureReason::INVALID_RESULT);

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });
  invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::FAILED);

  owner->SetHandler(
      [target](const DeferredRequest&)
      {
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::CLEANUP_PENDING,
            VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });
  invocation = registry.Invoke(MakeDeferredRequest(target));
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::FAILED);
}

TEST(TestVideoAuthorityDeferredTargets,
     ActivationMailboxBindingsRemainDistinct)
{
  VideoAuthorityDeferredTargetRegistry registry;

  auto surface =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::SURFACE_ACTIVATION_MAILBOX);
  auto image =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(
          DeferredTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);

  const auto surfaceRegistration = registry.Register(
      DeferredTarget::SURFACE_ACTIVATION_MAILBOX,
      surface);
  const auto imageRegistration = registry.Register(
      DeferredTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
      image);

  ASSERT_EQ(
      surfaceRegistration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(
      imageRegistration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(surfaceRegistration.registration);
  ASSERT_TRUE(imageRegistration.registration);

  EXPECT_EQ(
      registry
          .Snapshot(DeferredTarget::SURFACE_ACTIVATION_MAILBOX)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);
  EXPECT_EQ(
      registry
          .Snapshot(
              DeferredTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);

  EXPECT_EQ(
      registry
          .Unregister(*surfaceRegistration.registration)
          .status,
      DeferredUnregistrationStatus::UNREGISTERED);

  EXPECT_EQ(
      registry
          .Snapshot(DeferredTarget::SURFACE_ACTIVATION_MAILBOX)
          .state,
      DeferredState::REVOCATION_INTERFACE_AVAILABLE);
  EXPECT_EQ(
      registry
          .Snapshot(
              DeferredTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
          .state,
      DeferredState::TEST_ADAPTER_BOUND);
}

TEST(TestVideoAuthorityDeferredTargets,
     CallbackRunsOutsideRegistryLock)
{
  VideoAuthorityDeferredTargetRegistry registry;
  const auto target = DeferredTarget::PREPARING_RESOURCE_OWNER;

  std::optional<VideoAuthorityDeferredRegistrationToken> token;
  VideoAuthorityDeferredUnregistrationStatus callbackStatus{
      VideoAuthorityDeferredUnregistrationStatus::INVALID_TARGET};

  auto owner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(target);
  owner->SetHandler(
      [&](const DeferredRequest&)
      {
        callbackStatus = registry.Unregister(*token).status;
        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::NO_OBLIGATION,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });

  const auto registration = registry.Register(target, owner);
  ASSERT_EQ(
      registration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(registration.registration);
  token = registration.registration;

  const auto invocation =
      registry.Invoke(MakeDeferredRequest(target));

  EXPECT_EQ(
      callbackStatus,
      DeferredUnregistrationStatus::UNREGISTERED);
  EXPECT_EQ(
      invocation.binding.state,
      DeferredState::TEST_ADAPTER_BOUND);
  EXPECT_EQ(
      invocation.targetResult.outcome,
      VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_EQ(
      registry.Snapshot(target).state,
      DeferredState::REVOCATION_INTERFACE_AVAILABLE);
}

TEST(TestVideoAuthorityDeferredTargets,
     InFlightInvocationRetainsOwnerAcrossConcurrentUnregistration)
{
  struct Barrier
  {
    std::mutex mutex;
    std::condition_variable condition;
    bool entered{false};
    bool release{false};
  };

  VideoAuthorityDeferredTargetRegistry registry;
  const auto target = DeferredTarget::PREPARING_RESOURCE_OWNER;
  auto barrier = std::make_shared<Barrier>();

  auto owner =
      std::make_shared<FakeVideoAuthorityDeferredTarget>(target);
  owner->SetHandler(
      [barrier, target](const DeferredRequest&)
      {
        std::unique_lock lock(barrier->mutex);
        barrier->entered = true;
        barrier->condition.notify_all();
        barrier->condition.wait(
            lock,
            [&] { return barrier->release; });

        return VideoAuthorityTargetResult{
            target,
            VideoAuthorityTargetOutcome::NO_OBLIGATION,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE,
            std::nullopt};
      });

  std::weak_ptr<FakeVideoAuthorityDeferredTarget> weakOwner = owner;

  const auto registration = registry.Register(target, owner);
  ASSERT_EQ(
      registration.status,
      DeferredRegistrationStatus::REGISTERED);
  ASSERT_TRUE(registration.registration);

  std::optional<DeferredInvocation> invocation;
  std::thread worker(
      [&]
      {
        invocation =
            registry.Invoke(MakeDeferredRequest(target));
      });

  {
    std::unique_lock lock(barrier->mutex);
    barrier->condition.wait(
        lock,
        [&] { return barrier->entered; });
  }

  EXPECT_EQ(
      registry.Unregister(*registration.registration).status,
      DeferredUnregistrationStatus::UNREGISTERED);

  owner.reset();
  EXPECT_FALSE(weakOwner.expired());

  {
    std::lock_guard lock(barrier->mutex);
    barrier->release = true;
  }
  barrier->condition.notify_all();
  worker.join();

  ASSERT_TRUE(invocation);
  EXPECT_EQ(
      invocation->targetResult.outcome,
      VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_TRUE(weakOwner.expired());
}
