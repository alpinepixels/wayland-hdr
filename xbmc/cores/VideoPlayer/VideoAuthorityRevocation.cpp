/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoAuthorityRevocation.h"

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace KODI::VIDEO
{
namespace
{
constexpr VideoAuthorityRevocationScope PRESENTATION_OUTPUT_SCOPES =
    VideoAuthorityRevocationScope::PRESENTATION | VideoAuthorityRevocationScope::CURRENT_OUTPUT |
    VideoAuthorityRevocationScope::OUTPUT_SHADOW;

constexpr VideoAuthorityRevocationScope PREPARATION_AWARE_PRESENTATION_OUTPUT_SCOPES =
    PRESENTATION_OUTPUT_SCOPES | VideoAuthorityRevocationScope::PLATFORM_PREPARATION;

constexpr VideoAuthorityRevocationScope PREPARATION_AWARE_OUTPUT_SCOPES =
    VideoAuthorityRevocationScope::CURRENT_OUTPUT | VideoAuthorityRevocationScope::OUTPUT_SHADOW |
    VideoAuthorityRevocationScope::PLATFORM_PREPARATION;

constexpr std::optional<VideoAuthorityRevocationScope> RequiredScopes(
    VideoAuthorityRevocationEvent event)
{
  switch (event)
  {
    case VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION:
    case VideoAuthorityRevocationEvent::PRESENTATION_RESET:
    case VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST:
      return PREPARATION_AWARE_PRESENTATION_OUTPUT_SCOPES;
    case VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE:
      return PREPARATION_AWARE_PRESENTATION_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
    case VideoAuthorityRevocationEvent::SHUTDOWN:
    case VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT:
      return PREPARATION_AWARE_PRESENTATION_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::ADMISSION;
    case VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE:
      return PREPARATION_AWARE_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
    case VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE:
      return PREPARATION_AWARE_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::OUTPUT_TRANSITION;
    case VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION:
      return VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             VideoAuthorityRevocationScope::OUTPUT_SHADOW |
             VideoAuthorityRevocationScope::OUTPUT_TRANSITION;
    case VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS:
    case VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT:
      return VideoAuthorityRevocationScope::CURRENT_OUTPUT |
             VideoAuthorityRevocationScope::OUTPUT_SHADOW |
             VideoAuthorityRevocationScope::PLATFORM_PREPARATION;
    case VideoAuthorityRevocationEvent::FLUSH_PRESERVE:
      return PREPARATION_AWARE_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
    case VideoAuthorityRevocationEvent::FLUSH_INVALIDATE:
      return PREPARATION_AWARE_PRESENTATION_OUTPUT_SCOPES |
             VideoAuthorityRevocationScope::POLICY_QUALIFICATION;
  }
  return std::nullopt;
}

struct ScopeName
{
  VideoAuthorityRevocationScope scope;
  const char* name;
};

constexpr std::array<ScopeName, 7> SCOPE_NAMES{{
    {VideoAuthorityRevocationScope::PRESENTATION, "PRESENTATION"},
    {VideoAuthorityRevocationScope::ADMISSION, "ADMISSION"},
    {VideoAuthorityRevocationScope::CURRENT_OUTPUT, "CURRENT_OUTPUT"},
    {VideoAuthorityRevocationScope::OUTPUT_SHADOW, "OUTPUT_SHADOW"},
    {VideoAuthorityRevocationScope::POLICY_QUALIFICATION, "POLICY_QUALIFICATION"},
    {VideoAuthorityRevocationScope::OUTPUT_TRANSITION, "OUTPUT_TRANSITION"},
    {VideoAuthorityRevocationScope::PLATFORM_PREPARATION, "PLATFORM_PREPARATION"},
}};

using Target = VideoAuthorityRevocationTarget;
using Binding = VideoAuthorityTargetBindingRequirement;
using Applicability = VideoAuthorityTargetApplicability;
using Rule = VideoAuthorityRevocationTargetRule;

const std::vector<VideoAuthorityRevocationEvent> EVENTS{
    VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
    VideoAuthorityRevocationEvent::PRESENTATION_RESET,
    VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE,
    VideoAuthorityRevocationEvent::SHUTDOWN,
    VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE,
    VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE,
    VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST,
    VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT,
    VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION,
    VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS,
    VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT,
    VideoAuthorityRevocationEvent::FLUSH_PRESERVE,
    VideoAuthorityRevocationEvent::FLUSH_INVALIDATE,
};

const std::vector<Target> TARGETS{
    Target::ADMISSION_SUBMISSION,
    Target::CURRENT_PRESENTATION,
    Target::POLICY_INPUT_SNAPSHOT_AUTHORITY,
    Target::OUTPUT_SHADOW_AUTHORIZATION,
    Target::OUTPUT_PREPARATION_COLLECTOR,
    Target::PREPARING_RESOURCE_OWNER,
    Target::SURFACE_ACTIVATION_MAILBOX,
    Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
    Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY,
    Target::CLEANUP_OBLIGATION_REPORTER,
};

constexpr Binding ExpectedBinding(Target target)
{
  switch (target)
  {
    case Target::ADMISSION_SUBMISSION:
    case Target::CURRENT_PRESENTATION:
    case Target::POLICY_INPUT_SNAPSHOT_AUTHORITY:
    case Target::OUTPUT_SHADOW_AUTHORIZATION:
    case Target::OUTPUT_PREPARATION_COLLECTOR:
      return Binding::CURRENTLY_REQUIRED;
    case Target::PREPARING_RESOURCE_OWNER:
    case Target::CLEANUP_OBLIGATION_REPORTER:
      return Binding::DEFERRED_UNTIL_PHASE_6;
    case Target::SURFACE_ACTIVATION_MAILBOX:
    case Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX:
      return Binding::DEFERRED_UNTIL_PHASE_7;
    case Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY:
      return Binding::DEFERRED_UNTIL_PHASE_8;
  }
  return Binding::CURRENTLY_REQUIRED;
}

bool IsKnownTarget(Target target)
{
  return std::find(TARGETS.begin(), TARGETS.end(), target) != TARGETS.end();
}

constexpr Rule Required(Target target, bool cleanup = false)
{
  return {target, ExpectedBinding(target), Applicability::REQUIRED, cleanup};
}

constexpr Rule Optional(Target target, bool cleanup = false)
{
  return {target, ExpectedBinding(target), Applicability::OPTIONAL_TARGET, cleanup};
}

const std::vector<Rule> TIMELINE_RULES{
    Required(Target::ADMISSION_SUBMISSION),
    Required(Target::CURRENT_PRESENTATION, true),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

const std::vector<Rule> TERMINAL_RULES{
    Required(Target::ADMISSION_SUBMISSION),
    Required(Target::CURRENT_PRESENTATION, true),
    Required(Target::POLICY_INPUT_SNAPSHOT_AUTHORITY),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

const std::vector<Rule> PRESENTATION_RULES{
    Required(Target::CURRENT_PRESENTATION, true),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

const std::vector<Rule> RECONFIGURE_RULES{
    Required(Target::ADMISSION_SUBMISSION),
    Required(Target::CURRENT_PRESENTATION, true),
    Required(Target::POLICY_INPUT_SNAPSHOT_AUTHORITY),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

const std::vector<Rule> POLICY_RULES{
    Required(Target::POLICY_INPUT_SNAPSHOT_AUTHORITY),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

const std::vector<Rule> OUTPUT_RULES{
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

// A newer exact frame invalidates the old output-shadow authorization, but is
// not by itself evidence that collector facts or any physical output resource
// lifetime changed. Physical invalidation remains owned by policy, adapter,
// platform, surface, reconfigure, reset, timeline and terminal events.
const std::vector<Rule> NEWER_OUTPUT_RULES{
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
};

const std::vector<Rule> PLATFORM_RULES{
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

// A preserve flush retains the displayed LKG frame and its active native resource,
// but any policy/output preparation work from the preceding decoder epoch must no
// longer be able to publish or activate.
const std::vector<Rule> FLUSH_PRESERVE_RULES{
    Required(Target::POLICY_INPUT_SNAPSHOT_AUTHORITY),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

// An invalidating flush retains the existing presentation-reset semantics while
// also revoking policy/output preparation work that can outlive decoder output.
const std::vector<Rule> FLUSH_INVALIDATE_RULES{
    Required(Target::CURRENT_PRESENTATION, true),
    Required(Target::POLICY_INPUT_SNAPSHOT_AUTHORITY),
    Required(Target::OUTPUT_SHADOW_AUTHORIZATION),
    Required(Target::OUTPUT_PREPARATION_COLLECTOR),
    Required(Target::PREPARING_RESOURCE_OWNER, true),
    Required(Target::SURFACE_ACTIVATION_MAILBOX, true),
    Required(Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, true),
    Required(Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, true),
    Optional(Target::CLEANUP_OBLIGATION_REPORTER, true),
};

bool ProfileRequiresBinding(Binding binding, VideoAuthorityBindingValidationProfile profile)
{
  if (binding == Binding::CURRENTLY_REQUIRED)
    return true;
  if (binding == Binding::DEFERRED_UNTIL_PHASE_6)
    return profile != VideoAuthorityBindingValidationProfile::PHASE_5_INTERFACES;
  if (binding == Binding::DEFERRED_UNTIL_PHASE_7)
    return profile == VideoAuthorityBindingValidationProfile::PHASE_7_BINDINGS_COMPLETE ||
           profile == VideoAuthorityBindingValidationProfile::PHASE_8_BINDINGS_COMPLETE;
  return profile == VideoAuthorityBindingValidationProfile::PHASE_8_BINDINGS_COMPLETE;
}

const Rule* FindRule(const std::vector<Rule>& rules, Target target)
{
  const auto it = std::find_if(rules.begin(), rules.end(),
                               [target](const Rule& rule) { return rule.target == target; });
  return it == rules.end() ? nullptr : &*it;
}

VideoAuthorityTargetValidationStatus ValidateTargetResult(
    const VideoAuthorityTargetResult& result,
    const Rule& rule,
    VideoAuthorityBindingValidationProfile profile)
{
  if (result.target != rule.target)
    return VideoAuthorityTargetValidationStatus::UNEXPECTED_TARGET;

  if (result.outcome == VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE)
  {
    if (ProfileRequiresBinding(rule.binding, profile))
      return VideoAuthorityTargetValidationStatus::REQUIRED_TARGET_UNAVAILABLE;
    if (result.obligation != VideoAuthorityTargetObligation::NONE || result.cleanup ||
        result.failureReason != VideoAuthorityTargetFailureReason::NONE)
      return VideoAuthorityTargetValidationStatus::INVALID_OUTCOME;
    return VideoAuthorityTargetValidationStatus::VALID;
  }

  if (result.outcome == VideoAuthorityTargetOutcome::FAILED)
  {
    if (result.failureReason == VideoAuthorityTargetFailureReason::NONE)
      return VideoAuthorityTargetValidationStatus::INVALID_FAILURE_REASON;
    if (result.cleanup && result.cleanup->state == VideoAuthorityCleanupState::COMPLETE)
      return VideoAuthorityTargetValidationStatus::INVALID_CLEANUP_OBLIGATION;
    return VideoAuthorityTargetValidationStatus::VALID;
  }

  if (result.failureReason != VideoAuthorityTargetFailureReason::NONE)
    return VideoAuthorityTargetValidationStatus::INVALID_FAILURE_REASON;

  switch (result.outcome)
  {
    case VideoAuthorityTargetOutcome::NO_OBLIGATION:
      return result.obligation == VideoAuthorityTargetObligation::NONE && !result.cleanup
                 ? VideoAuthorityTargetValidationStatus::VALID
                 : VideoAuthorityTargetValidationStatus::INVALID_OUTCOME;
    case VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED:
      return result.obligation == VideoAuthorityTargetObligation::LOGICAL_AUTHORITY &&
                     !result.cleanup
                 ? VideoAuthorityTargetValidationStatus::VALID
                 : VideoAuthorityTargetValidationStatus::INVALID_OUTCOME;
    case VideoAuthorityTargetOutcome::CLEANUP_PENDING:
    case VideoAuthorityTargetOutcome::CLEANUP_COMPLETE:
    {
      if (!rule.physicalCleanupMayRemainPending ||
          result.obligation != VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL ||
          !result.cleanup || result.cleanup->target != result.target)
        return VideoAuthorityTargetValidationStatus::INVALID_CLEANUP_OBLIGATION;
      const auto expected = result.outcome == VideoAuthorityTargetOutcome::CLEANUP_PENDING
                                ? VideoAuthorityCleanupState::PENDING
                                : VideoAuthorityCleanupState::COMPLETE;
      if (result.cleanup->state != expected || !result.cleanup->identity ||
          !result.cleanup->identity->IsValid() ||
          result.cleanup->diagnostic == VideoAuthorityCleanupDiagnostic::NONE)
        return VideoAuthorityTargetValidationStatus::INVALID_CLEANUP_OBLIGATION;
      return VideoAuthorityTargetValidationStatus::VALID;
    }
    case VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE:
    case VideoAuthorityTargetOutcome::FAILED:
      break;
  }
  return VideoAuthorityTargetValidationStatus::INVALID_OUTCOME;
}
} // namespace


namespace
{
const std::vector<VideoAuthorityRevocationTarget> DEFERRED_TARGETS{
    VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER,
    VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX,
    VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
    VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY,
    VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER,
};

std::optional<std::size_t> DeferredTargetIndex(
    VideoAuthorityRevocationTarget target)
{
  const auto it =
      std::find(DEFERRED_TARGETS.begin(), DEFERRED_TARGETS.end(), target);
  if (it == DEFERRED_TARGETS.end())
    return std::nullopt;

  return static_cast<std::size_t>(
      std::distance(DEFERRED_TARGETS.begin(), it));
}

VideoAuthorityTargetResult FailedDeferredTargetResult(
    VideoAuthorityRevocationTarget target)
{
  return {
      target,
      VideoAuthorityTargetOutcome::FAILED,
      VideoAuthorityTargetObligation::NONE,
      VideoAuthorityTargetFailureReason::INVALID_RESULT,
      std::nullopt,
  };
}
} // namespace

struct VideoAuthorityDeferredRegistrationDomain
{
};

struct VideoAuthorityDeferredTargetRegistry::Impl
{
  struct Entry
  {
    uint64_t nextGeneration{1};
    uint64_t activeGeneration{0};
    VideoAuthorityDeferredBindingKind bindingKind{
        VideoAuthorityDeferredBindingKind::TEST_ONLY};
    std::shared_ptr<const VideoAuthorityDeferredRegistrationDomain> domain{
        std::make_shared<VideoAuthorityDeferredRegistrationDomain>()};
    std::shared_ptr<IVideoAuthorityDeferredTarget> owner;
  };

  static VideoAuthorityDeferredBindingSnapshot MakeSnapshot(
      VideoAuthorityRevocationTarget target,
      const Entry& entry)
  {
    VideoAuthorityDeferredBindingSnapshot snapshot;
    snapshot.target = target;
    snapshot.registrationGeneration = entry.activeGeneration;

    if (!entry.owner)
    {
      snapshot.state =
          VideoAuthorityDeferredBindingState::REVOCATION_INTERFACE_AVAILABLE;
    }
    else if (entry.bindingKind ==
             VideoAuthorityDeferredBindingKind::PRODUCTION)
    {
      snapshot.state = VideoAuthorityDeferredBindingState::TARGET_BOUND;
    }
    else
    {
      snapshot.state =
          VideoAuthorityDeferredBindingState::TEST_ADAPTER_BOUND;
    }

    return snapshot;
  }

  mutable std::mutex mutex;
  std::array<Entry, 5> entries;
};

VideoAuthorityDeferredTargetRegistry::VideoAuthorityDeferredTargetRegistry()
  : m_impl(std::make_unique<Impl>())
{
}

VideoAuthorityDeferredTargetRegistry::~VideoAuthorityDeferredTargetRegistry() =
    default;

bool IsVideoAuthorityDeferredTarget(
    VideoAuthorityRevocationTarget target)
{
  return DeferredTargetIndex(target).has_value();
}

const std::vector<VideoAuthorityRevocationTarget>&
GetVideoAuthorityDeferredTargets()
{
  return DEFERRED_TARGETS;
}

VideoAuthorityDeferredRegistrationResult
VideoAuthorityDeferredTargetRegistry::Register(
    VideoAuthorityRevocationTarget target,
    std::shared_ptr<IVideoAuthorityDeferredTarget> owner)
{
  VideoAuthorityDeferredRegistrationResult result;
  result.binding.target = target;

  const auto index = DeferredTargetIndex(target);
  if (!index)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::INVALID_TARGET;
    result.binding.state =
        VideoAuthorityDeferredBindingState::INVALID_TARGET;
    return result;
  }

  if (!owner)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::NULL_OWNER;
    return result;
  }

  const auto ownerTarget = owner->GetTarget();
  if (ownerTarget != target)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::WRONG_TARGET;
    return result;
  }

  const auto bindingKind = owner->GetBindingKind();
  if (bindingKind != VideoAuthorityDeferredBindingKind::TEST_ONLY &&
      bindingKind != VideoAuthorityDeferredBindingKind::PRODUCTION)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::INVALID_BINDING_KIND;
    return result;
  }

  std::lock_guard lock(m_impl->mutex);
  Impl::Entry& entry = m_impl->entries[*index];

  if (entry.owner)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::DUPLICATE_BINDING;
    result.binding = Impl::MakeSnapshot(target, entry);
    return result;
  }

  if (entry.nextGeneration == 0)
  {
    result.status =
        VideoAuthorityDeferredRegistrationStatus::GENERATION_EXHAUSTED;
    result.binding = Impl::MakeSnapshot(target, entry);
    return result;
  }

  const uint64_t generation = entry.nextGeneration;
  const uint64_t nextGeneration =
      generation == std::numeric_limits<uint64_t>::max()
          ? 0
          : generation + 1;

  // CORRECTED-PHASE-5-SLICE-5E-PER-REGISTRATION-DOMAIN
  const auto registrationDomain =
      std::make_shared<VideoAuthorityDeferredRegistrationDomain>();

  entry.owner = std::move(owner);
  entry.bindingKind = bindingKind;
  entry.domain = registrationDomain;
  entry.activeGeneration = generation;
  entry.nextGeneration = nextGeneration;

  result.status = VideoAuthorityDeferredRegistrationStatus::REGISTERED;
  result.registration =
      VideoAuthorityDeferredRegistrationToken{
          target, generation, entry.domain};
  result.binding = Impl::MakeSnapshot(target, entry);
  return result;
}

VideoAuthorityDeferredUnregistrationResult
VideoAuthorityDeferredTargetRegistry::Unregister(
    const VideoAuthorityDeferredRegistrationToken& registration)
{
  VideoAuthorityDeferredUnregistrationResult result;
  result.binding.target = registration.target;

  const auto index = DeferredTargetIndex(registration.target);
  if (!index)
  {
    result.status =
        VideoAuthorityDeferredUnregistrationStatus::INVALID_TARGET;
    return result;
  }

  std::lock_guard lock(m_impl->mutex);
  Impl::Entry& entry = m_impl->entries[*index];

  if (!registration.domain ||
      registration.domain != entry.domain)
  {
    result.status =
        VideoAuthorityDeferredUnregistrationStatus::
            WRONG_REGISTRATION_DOMAIN;
    result.binding =
        Impl::MakeSnapshot(registration.target, entry);
    return result;
  }

  if (!entry.owner)
  {
    result.status =
        VideoAuthorityDeferredUnregistrationStatus::NOT_BOUND;
    result.binding = Impl::MakeSnapshot(registration.target, entry);
    return result;
  }

  if (!registration.IsValid() ||
      registration.generation != entry.activeGeneration)
  {
    result.status =
        VideoAuthorityDeferredUnregistrationStatus::STALE_REGISTRATION;
    result.binding = Impl::MakeSnapshot(registration.target, entry);
    return result;
  }

  entry.owner.reset();
  entry.activeGeneration = 0;

  result.status =
      VideoAuthorityDeferredUnregistrationStatus::UNREGISTERED;
  result.binding = Impl::MakeSnapshot(registration.target, entry);
  return result;
}

VideoAuthorityDeferredBindingSnapshot
VideoAuthorityDeferredTargetRegistry::Snapshot(
    VideoAuthorityRevocationTarget target) const
{
  const auto index = DeferredTargetIndex(target);
  if (!index)
  {
    return {
        target,
        VideoAuthorityDeferredBindingState::INVALID_TARGET,
        0,
    };
  }

  std::lock_guard lock(m_impl->mutex);
  return Impl::MakeSnapshot(target, m_impl->entries[*index]);
}

VideoAuthorityDeferredInvocationResult
VideoAuthorityDeferredTargetRegistry::Invoke(
    const VideoAuthorityDeferredTargetRequest& request) const
{
  VideoAuthorityDeferredInvocationResult invocation;
  invocation.binding = Snapshot(request.target);
  invocation.targetResult = FailedDeferredTargetResult(request.target);

  const auto index = DeferredTargetIndex(request.target);
  if (!index)
    return invocation;

  if (ValidateVideoAuthorityRevocationRequest(request.revocation) !=
      VideoAuthorityRevocationValidationStatus::VALID)
  {
    invocation.binding = Snapshot(request.target);
    return invocation;
  }

  const auto* rules =
      GetVideoAuthorityRevocationTargetRules(request.revocation.event);
  if (!rules)
  {
    invocation.binding = Snapshot(request.target);
    return invocation;
  }

  const Rule* rule = FindRule(*rules, request.target);
  if (!rule)
  {
    invocation.binding = Snapshot(request.target);
    return invocation;
  }

  std::shared_ptr<IVideoAuthorityDeferredTarget> owner;
  {
    std::lock_guard lock(m_impl->mutex);
    const Impl::Entry& entry = m_impl->entries[*index];
    invocation.binding = Impl::MakeSnapshot(request.target, entry);
    owner = entry.owner;
  }

  if (!owner)
  {
    invocation.targetResult = {
        request.target,
        VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE,
        VideoAuthorityTargetObligation::NONE,
        VideoAuthorityTargetFailureReason::NONE,
        std::nullopt,
    };
    return invocation;
  }

  const VideoAuthorityDeferredTargetRequest copiedRequest = request;

  VideoAuthorityTargetResult returned;
  try
  {
    returned = owner->Revoke(copiedRequest);
  }
  catch (...)
  {
    invocation.targetResult =
        FailedDeferredTargetResult(request.target);
    return invocation;
  }

  if (returned.outcome ==
          VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE ||
      ValidateTargetResult(
          returned,
          *rule,
          VideoAuthorityBindingValidationProfile::PHASE_5_INTERFACES) !=
          VideoAuthorityTargetValidationStatus::VALID)
  {
    invocation.targetResult =
        FailedDeferredTargetResult(request.target);
    return invocation;
  }

  invocation.targetResult = std::move(returned);
  return invocation;
}


VideoAuthorityRevocationValidationStatus ValidateVideoAuthorityRevocationRequest(
    const VideoAuthorityRevocationRequest& request)
{
  const auto requiredScopes = RequiredScopes(request.event);
  if (!requiredScopes)
    return VideoAuthorityRevocationValidationStatus::INVALID_EVENT;

  if (request.scopes == VideoAuthorityRevocationScope::NONE)
    return VideoAuthorityRevocationValidationStatus::EMPTY_SCOPE;

  if (!HasVideoAuthorityRevocationScopes(request.scopes, *requiredScopes))
    return VideoAuthorityRevocationValidationStatus::MISSING_REQUIRED_SCOPE;

  return VideoAuthorityRevocationValidationStatus::VALID;
}

const std::vector<VideoAuthorityRevocationEvent>& GetVideoAuthorityRevocationEvents()
{
  return EVENTS;
}

const std::vector<VideoAuthorityRevocationTarget>& GetVideoAuthorityRevocationTargets()
{
  return TARGETS;
}

const std::vector<VideoAuthorityRevocationTargetRule>* GetVideoAuthorityRevocationTargetRules(
    VideoAuthorityRevocationEvent event)
{
  switch (event)
  {
    case VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION:
      return &TIMELINE_RULES;
    case VideoAuthorityRevocationEvent::SHUTDOWN:
    case VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT:
      return &TERMINAL_RULES;
    case VideoAuthorityRevocationEvent::PRESENTATION_RESET:
    case VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST:
      return &PRESENTATION_RULES;
    case VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE:
      return &RECONFIGURE_RULES;
    case VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE:
      return &POLICY_RULES;
    case VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE:
      return &OUTPUT_RULES;
    case VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION:
      return &NEWER_OUTPUT_RULES;
    case VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS:
    case VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT:
      return &PLATFORM_RULES;
    case VideoAuthorityRevocationEvent::FLUSH_PRESERVE:
      return &FLUSH_PRESERVE_RULES;
    case VideoAuthorityRevocationEvent::FLUSH_INVALIDATE:
      return &FLUSH_INVALIDATE_RULES;
  }
  return nullptr;
}

VideoAuthorityTargetValidationStatus ValidateVideoAuthorityRevocationTargetRules(
    VideoAuthorityRevocationEvent event, const std::vector<Rule>& rules)
{
  const auto* authoritative = GetVideoAuthorityRevocationTargetRules(event);
  if (!authoritative)
    return VideoAuthorityTargetValidationStatus::INVALID_EVENT;
  if (rules.empty())
    return VideoAuthorityTargetValidationStatus::NO_TARGET_MAPPING;

  std::vector<Target> seen;
  for (const Rule& rule : rules)
  {
    if (!IsKnownTarget(rule.target))
      return VideoAuthorityTargetValidationStatus::INVALID_TARGET;
    if (std::find(seen.begin(), seen.end(), rule.target) != seen.end())
      return VideoAuthorityTargetValidationStatus::DUPLICATE_TARGET;
    seen.push_back(rule.target);
    if (rule.binding != ExpectedBinding(rule.target))
      return VideoAuthorityTargetValidationStatus::INVALID_BINDING_REQUIREMENT;
    if (rule.applicability != Applicability::REQUIRED &&
        rule.applicability != Applicability::OPTIONAL_TARGET)
      return VideoAuthorityTargetValidationStatus::CONTRADICTORY_EXPECTATION;
  }

  for (const Rule& expected : *authoritative)
  {
    const Rule* actual = FindRule(rules, expected.target);
    if (!actual)
      return expected.applicability == Applicability::REQUIRED
                 ? VideoAuthorityTargetValidationStatus::MISSING_REQUIRED_TARGET
                 : VideoAuthorityTargetValidationStatus::CONTRADICTORY_EXPECTATION;
    if (actual->binding != expected.binding || actual->applicability != expected.applicability ||
        actual->physicalCleanupMayRemainPending != expected.physicalCleanupMayRemainPending)
      return VideoAuthorityTargetValidationStatus::CONTRADICTORY_EXPECTATION;
  }
  if (rules.size() != authoritative->size())
    return VideoAuthorityTargetValidationStatus::UNEXPECTED_TARGET;
  return VideoAuthorityTargetValidationStatus::VALID;
}

VideoAuthorityTargetValidationStatus ValidateVideoAuthorityRevocationTransaction(
    const VideoAuthorityRevocationTransactionResult& transaction,
    VideoAuthorityBindingValidationProfile profile)
{
  const auto* rules = GetVideoAuthorityRevocationTargetRules(transaction.event);
  if (!rules)
    return VideoAuthorityTargetValidationStatus::INVALID_EVENT;
  if (transaction.applicableTargets.size() != rules->size())
    return VideoAuthorityTargetValidationStatus::MISSING_REQUIRED_TARGET;
  for (std::size_t index = 0; index < rules->size(); ++index)
  {
    if (transaction.applicableTargets[index] != (*rules)[index].target)
      return VideoAuthorityTargetValidationStatus::CONTRADICTORY_EXPECTATION;
  }
  if (transaction.targetResults.size() != rules->size())
    return VideoAuthorityTargetValidationStatus::MISSING_REQUIRED_TARGET;

  std::vector<Target> seen;
  for (const auto& result : transaction.targetResults)
  {
    if (std::find(seen.begin(), seen.end(), result.target) != seen.end())
      return VideoAuthorityTargetValidationStatus::DUPLICATE_TARGET;
    seen.push_back(result.target);
    const Rule* rule = FindRule(*rules, result.target);
    if (!rule)
      return VideoAuthorityTargetValidationStatus::UNEXPECTED_TARGET;
    const auto status = ValidateTargetResult(result, *rule, profile);
    if (status != VideoAuthorityTargetValidationStatus::VALID)
      return status;
  }
  return VideoAuthorityTargetValidationStatus::VALID;
}

VideoAuthorityRevocationAggregateSummary SummarizeVideoAuthorityRevocationTransaction(
    const VideoAuthorityRevocationTransactionResult& transaction,
    VideoAuthorityBindingValidationProfile profile)
{
  VideoAuthorityRevocationAggregateSummary summary;
  summary.validation = ValidateVideoAuthorityRevocationTransaction(transaction, profile);
  summary.mappingValid = summary.validation == VideoAuthorityTargetValidationStatus::VALID;
  if (!summary.mappingValid)
    return summary;

  summary.logicalRevocationComplete = true;
  const auto* rules = GetVideoAuthorityRevocationTargetRules(transaction.event);
  for (const auto& result : transaction.targetResults)
  {
    const Rule* rule = FindRule(*rules, result.target);
    switch (result.outcome)
    {
      case VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED:
      case VideoAuthorityTargetOutcome::CLEANUP_PENDING:
      case VideoAuthorityTargetOutcome::CLEANUP_COMPLETE:
        summary.revokedTargets.push_back(result.target);
        break;
      case VideoAuthorityTargetOutcome::FAILED:
        summary.failedTargets.push_back(result.target);
        if (rule->applicability == Applicability::REQUIRED)
          summary.logicalRevocationComplete = false;
        break;
      case VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE:
        summary.unavailableDeferredTargets.push_back(result.target);
        break;
      case VideoAuthorityTargetOutcome::NO_OBLIGATION:
        break;
    }
    if (result.cleanup && result.cleanup->state == VideoAuthorityCleanupState::PENDING)
      summary.pendingCleanup.push_back(*result.cleanup);
  }
  return summary;
}

const char* ToString(VideoAuthorityRevocationEvent event)
{
  switch (event)
  {
    case VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION:
      return "TIMELINE_INVALIDATION";
    case VideoAuthorityRevocationEvent::PRESENTATION_RESET:
      return "PRESENTATION_RESET";
    case VideoAuthorityRevocationEvent::RENDERER_RECONFIGURE:
      return "RENDERER_RECONFIGURE";
    case VideoAuthorityRevocationEvent::SHUTDOWN:
      return "SHUTDOWN";
    case VideoAuthorityRevocationEvent::COLOR_POLICY_CHANGE:
      return "COLOR_POLICY_CHANGE";
    case VideoAuthorityRevocationEvent::OUTPUT_ADAPTER_CHANGE:
      return "OUTPUT_ADAPTER_CHANGE";
    case VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST:
      return "CURRENT_PRESENTATION_LOST";
    case VideoAuthorityRevocationEvent::OWNERSHIP_CONTAINMENT:
      return "OWNERSHIP_CONTAINMENT";
    case VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION:
      return "NEWER_OUTPUT_AUTHORIZATION";
    case VideoAuthorityRevocationEvent::PLATFORM_CAPABILITY_LOSS:
      return "PLATFORM_CAPABILITY_LOSS";
    case VideoAuthorityRevocationEvent::SURFACE_REPLACEMENT:
      return "SURFACE_REPLACEMENT";
    case VideoAuthorityRevocationEvent::FLUSH_PRESERVE:
      return "FLUSH_PRESERVE";
    case VideoAuthorityRevocationEvent::FLUSH_INVALIDATE:
      return "FLUSH_INVALIDATE";
  }
  return "UNKNOWN";
}

std::string ToString(VideoAuthorityRevocationScope scopes)
{
  if (scopes == VideoAuthorityRevocationScope::NONE)
    return "NONE";

  std::string result;
  uint32_t remaining = static_cast<uint32_t>(scopes);
  for (const auto& [scope, name] : SCOPE_NAMES)
  {
    if (!HasVideoAuthorityRevocationScopes(scopes, scope))
      continue;

    if (!result.empty())
      result += '|';
    result += name;
    remaining &= ~static_cast<uint32_t>(scope);
  }

  if (remaining != 0)
  {
    if (!result.empty())
      result += '|';
    result += "UNKNOWN";
  }
  return result;
}

const char* ToString(VideoAuthorityRevocationValidationStatus status)
{
  switch (status)
  {
    case VideoAuthorityRevocationValidationStatus::VALID:
      return "VALID";
    case VideoAuthorityRevocationValidationStatus::INVALID_EVENT:
      return "INVALID_EVENT";
    case VideoAuthorityRevocationValidationStatus::EMPTY_SCOPE:
      return "EMPTY_SCOPE";
    case VideoAuthorityRevocationValidationStatus::MISSING_REQUIRED_SCOPE:
      return "MISSING_REQUIRED_SCOPE";
  }
  return "UNKNOWN";
}

const char* ToString(VideoAuthorityRevocationTarget target)
{
  switch (target)
  {
    case Target::ADMISSION_SUBMISSION:
      return "ADMISSION_SUBMISSION";
    case Target::CURRENT_PRESENTATION:
      return "CURRENT_PRESENTATION";
    case Target::POLICY_INPUT_SNAPSHOT_AUTHORITY:
      return "POLICY_INPUT_SNAPSHOT_AUTHORITY";
    case Target::OUTPUT_SHADOW_AUTHORIZATION:
      return "OUTPUT_SHADOW_AUTHORIZATION";
    case Target::OUTPUT_PREPARATION_COLLECTOR:
      return "OUTPUT_PREPARATION_COLLECTOR";
    case Target::PREPARING_RESOURCE_OWNER:
      return "PREPARING_RESOURCE_OWNER";
    case Target::SURFACE_ACTIVATION_MAILBOX:
      return "SURFACE_ACTIVATION_MAILBOX";
    case Target::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX:
      return "IMAGE_DESCRIPTION_ACTIVATION_MAILBOX";
    case Target::ACTIVE_OUTPUT_RESOURCE_AUTHORITY:
      return "ACTIVE_OUTPUT_RESOURCE_AUTHORITY";
    case Target::CLEANUP_OBLIGATION_REPORTER:
      return "CLEANUP_OBLIGATION_REPORTER";
  }
  return "UNKNOWN";
}

const char* ToString(VideoAuthorityTargetOutcome outcome)
{
  switch (outcome)
  {
    case VideoAuthorityTargetOutcome::TARGET_UNAVAILABLE:
      return "TARGET_UNAVAILABLE";
    case VideoAuthorityTargetOutcome::NO_OBLIGATION:
      return "NO_OBLIGATION";
    case VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED:
      return "LOGICAL_AUTHORITY_REVOKED";
    case VideoAuthorityTargetOutcome::CLEANUP_PENDING:
      return "CLEANUP_PENDING";
    case VideoAuthorityTargetOutcome::CLEANUP_COMPLETE:
      return "CLEANUP_COMPLETE";
    case VideoAuthorityTargetOutcome::FAILED:
      return "FAILED";
  }
  return "UNKNOWN";
}

const char* ToString(VideoAuthorityTargetValidationStatus status)
{
  switch (status)
  {
    case VideoAuthorityTargetValidationStatus::VALID:
      return "VALID";
    case VideoAuthorityTargetValidationStatus::INVALID_EVENT:
      return "INVALID_EVENT";
    case VideoAuthorityTargetValidationStatus::NO_TARGET_MAPPING:
      return "NO_TARGET_MAPPING";
    case VideoAuthorityTargetValidationStatus::INVALID_TARGET:
      return "INVALID_TARGET";
    case VideoAuthorityTargetValidationStatus::DUPLICATE_TARGET:
      return "DUPLICATE_TARGET";
    case VideoAuthorityTargetValidationStatus::MISSING_REQUIRED_TARGET:
      return "MISSING_REQUIRED_TARGET";
    case VideoAuthorityTargetValidationStatus::UNEXPECTED_TARGET:
      return "UNEXPECTED_TARGET";
    case VideoAuthorityTargetValidationStatus::CONTRADICTORY_EXPECTATION:
      return "CONTRADICTORY_EXPECTATION";
    case VideoAuthorityTargetValidationStatus::INVALID_BINDING_REQUIREMENT:
      return "INVALID_BINDING_REQUIREMENT";
    case VideoAuthorityTargetValidationStatus::REQUIRED_TARGET_UNAVAILABLE:
      return "REQUIRED_TARGET_UNAVAILABLE";
    case VideoAuthorityTargetValidationStatus::INVALID_OUTCOME:
      return "INVALID_OUTCOME";
    case VideoAuthorityTargetValidationStatus::INVALID_FAILURE_REASON:
      return "INVALID_FAILURE_REASON";
    case VideoAuthorityTargetValidationStatus::INVALID_CLEANUP_OBLIGATION:
      return "INVALID_CLEANUP_OBLIGATION";
  }
  return "UNKNOWN";
}

} // namespace KODI::VIDEO
