/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO
{

enum class VideoAuthorityRevocationEvent
{
  TIMELINE_INVALIDATION,
  PRESENTATION_RESET,
  RENDERER_RECONFIGURE,
  SHUTDOWN,
  COLOR_POLICY_CHANGE,
  OUTPUT_ADAPTER_CHANGE,
  CURRENT_PRESENTATION_LOST,
  OWNERSHIP_CONTAINMENT,
  NEWER_OUTPUT_AUTHORIZATION,
  PLATFORM_CAPABILITY_LOSS,
  SURFACE_REPLACEMENT,
  FLUSH_PRESERVE,
  FLUSH_INVALIDATE,
};

enum class VideoAuthorityRevocationScope : uint32_t
{
  NONE = 0,
  PRESENTATION = 1U << 0,
  ADMISSION = 1U << 1,
  CURRENT_OUTPUT = 1U << 2,
  OUTPUT_SHADOW = 1U << 3,
  POLICY_QUALIFICATION = 1U << 4,
  OUTPUT_TRANSITION = 1U << 5,
  PLATFORM_PREPARATION = 1U << 6,
};

constexpr VideoAuthorityRevocationScope operator|(VideoAuthorityRevocationScope left,
                                                  VideoAuthorityRevocationScope right)
{
  return static_cast<VideoAuthorityRevocationScope>(static_cast<uint32_t>(left) |
                                                    static_cast<uint32_t>(right));
}

constexpr VideoAuthorityRevocationScope operator&(VideoAuthorityRevocationScope left,
                                                  VideoAuthorityRevocationScope right)
{
  return static_cast<VideoAuthorityRevocationScope>(static_cast<uint32_t>(left) &
                                                    static_cast<uint32_t>(right));
}

constexpr VideoAuthorityRevocationScope& operator|=(VideoAuthorityRevocationScope& left,
                                                    VideoAuthorityRevocationScope right)
{
  left = left | right;
  return left;
}

constexpr bool HasVideoAuthorityRevocationScopes(VideoAuthorityRevocationScope scopes,
                                                 VideoAuthorityRevocationScope required)
{
  return (scopes & required) == required;
}

struct VideoAuthorityRevocationRequest
{
  VideoAuthorityRevocationEvent event{VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION};
  VideoAuthorityRevocationScope scopes{VideoAuthorityRevocationScope::NONE};
};

enum class VideoAuthorityRevocationValidationStatus
{
  VALID,
  INVALID_EVENT,
  EMPTY_SCOPE,
  MISSING_REQUIRED_SCOPE,
};

enum class VideoAuthorityRevocationTarget
{
  ADMISSION_SUBMISSION,
  CURRENT_PRESENTATION,
  POLICY_INPUT_SNAPSHOT_AUTHORITY,
  OUTPUT_SHADOW_AUTHORIZATION,
  OUTPUT_PREPARATION_COLLECTOR,
  PREPARING_RESOURCE_OWNER,
  SURFACE_ACTIVATION_MAILBOX,
  IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
  ACTIVE_OUTPUT_RESOURCE_AUTHORITY,
  CLEANUP_OBLIGATION_REPORTER,
};

enum class VideoAuthorityTargetBindingRequirement
{
  CURRENTLY_REQUIRED,
  DEFERRED_UNTIL_PHASE_6,
  DEFERRED_UNTIL_PHASE_7,
  DEFERRED_UNTIL_PHASE_8,
};

enum class VideoAuthorityTargetApplicability
{
  REQUIRED,
  OPTIONAL_TARGET,
};

struct VideoAuthorityRevocationTargetRule
{
  VideoAuthorityRevocationTarget target{VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION};
  VideoAuthorityTargetBindingRequirement binding{
      VideoAuthorityTargetBindingRequirement::CURRENTLY_REQUIRED};
  VideoAuthorityTargetApplicability applicability{VideoAuthorityTargetApplicability::REQUIRED};
  bool physicalCleanupMayRemainPending{false};
};

enum class VideoAuthorityTargetOutcome
{
  TARGET_UNAVAILABLE,
  NO_OBLIGATION,
  LOGICAL_AUTHORITY_REVOKED,
  CLEANUP_PENDING,
  CLEANUP_COMPLETE,
  FAILED,
};

enum class VideoAuthorityTargetObligation
{
  NONE,
  LOGICAL_AUTHORITY,
  LOGICAL_AND_PHYSICAL,
};

enum class VideoAuthorityTargetFailureReason
{
  NONE,
  LOGICAL_MUTATION_FAILED,
  INVALID_RESULT,
  INVALID_CLEANUP_REPORT,
  STALE_IDENTITY,
};

enum class VideoAuthorityCleanupState
{
  NONE,
  PENDING,
  COMPLETE,
};

enum class VideoAuthorityCleanupDiagnostic
{
  NONE,
  BACKEND_RELEASE,
  NATIVE_RESOURCE_RETIREMENT,
  CALLBACK_RECONCILIATION,
  INVALID_IDENTITY,
};

struct VideoAuthorityCleanupIdentity
{
  uint64_t ownerIdentity{0};
  uint64_t resourceGeneration{0};

  [[nodiscard]] bool IsValid() const { return ownerIdentity != 0 && resourceGeneration != 0; }
};

struct VideoAuthorityCleanupObligationSnapshot
{
  VideoAuthorityRevocationTarget target{VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION};
  VideoAuthorityCleanupState state{VideoAuthorityCleanupState::NONE};
  std::optional<VideoAuthorityCleanupIdentity> identity;
  VideoAuthorityCleanupDiagnostic diagnostic{VideoAuthorityCleanupDiagnostic::NONE};
};

struct VideoAuthorityTargetResult
{
  VideoAuthorityRevocationTarget target{VideoAuthorityRevocationTarget::ADMISSION_SUBMISSION};
  VideoAuthorityTargetOutcome outcome{VideoAuthorityTargetOutcome::FAILED};
  VideoAuthorityTargetObligation obligation{VideoAuthorityTargetObligation::NONE};
  VideoAuthorityTargetFailureReason failureReason{VideoAuthorityTargetFailureReason::NONE};
  std::optional<VideoAuthorityCleanupObligationSnapshot> cleanup;
};

// CORRECTED-PHASE-5-SLICE-5E-DEFERRED-TARGET-INTERFACES
enum class VideoAuthorityDeferredBindingState
{
  INVALID_TARGET,
  REVOCATION_INTERFACE_AVAILABLE,
  TEST_ADAPTER_BOUND,
  TARGET_BOUND,
};

enum class VideoAuthorityDeferredBindingKind
{
  TEST_ONLY,
  PRODUCTION,
};

enum class VideoAuthorityDeferredRegistrationStatus
{
  REGISTERED,
  INVALID_TARGET,
  NULL_OWNER,
  WRONG_TARGET,
  INVALID_BINDING_KIND,
  DUPLICATE_BINDING,
  GENERATION_EXHAUSTED,
};

enum class VideoAuthorityDeferredUnregistrationStatus
{
  UNREGISTERED,
  INVALID_TARGET,
  WRONG_REGISTRATION_DOMAIN,
  NOT_BOUND,
  STALE_REGISTRATION,
};

// CORRECTED-PHASE-5-SLICE-5E-EXACT-REGISTRATION-DOMAIN
struct VideoAuthorityDeferredRegistrationDomain;

struct VideoAuthorityDeferredRegistrationToken
{
  VideoAuthorityRevocationTarget target{
      VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER};
  uint64_t generation{0};
  std::shared_ptr<const VideoAuthorityDeferredRegistrationDomain> domain;

  [[nodiscard]] bool IsValid() const
  {
    return generation != 0 && domain;
  }
};

struct VideoAuthorityDeferredBindingSnapshot
{
  VideoAuthorityRevocationTarget target{
      VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER};
  VideoAuthorityDeferredBindingState state{
      VideoAuthorityDeferredBindingState::REVOCATION_INTERFACE_AVAILABLE};
  uint64_t registrationGeneration{0};

  [[nodiscard]] constexpr bool HasInvocationBinding() const
  {
    return state == VideoAuthorityDeferredBindingState::TEST_ADAPTER_BOUND ||
           state == VideoAuthorityDeferredBindingState::TARGET_BOUND;
  }

  [[nodiscard]] constexpr bool IsProductionBound() const
  {
    return state == VideoAuthorityDeferredBindingState::TARGET_BOUND;
  }
};

struct VideoAuthorityDeferredRegistrationResult
{
  VideoAuthorityDeferredRegistrationStatus status{
      VideoAuthorityDeferredRegistrationStatus::INVALID_TARGET};
  std::optional<VideoAuthorityDeferredRegistrationToken> registration;
  VideoAuthorityDeferredBindingSnapshot binding;
};

struct VideoAuthorityDeferredUnregistrationResult
{
  VideoAuthorityDeferredUnregistrationStatus status{
      VideoAuthorityDeferredUnregistrationStatus::INVALID_TARGET};
  VideoAuthorityDeferredBindingSnapshot binding;
};

struct VideoAuthorityDeferredTargetRequest
{
  VideoAuthorityRevocationTarget target{
      VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER};
  VideoAuthorityRevocationRequest revocation;
};

struct VideoAuthorityDeferredInvocationResult
{
  VideoAuthorityDeferredBindingSnapshot binding;
  VideoAuthorityTargetResult targetResult;
};

class IVideoAuthorityDeferredTarget
{
public:
  virtual ~IVideoAuthorityDeferredTarget() = default;

  [[nodiscard]] virtual VideoAuthorityRevocationTarget GetTarget() const noexcept = 0;
  [[nodiscard]] virtual VideoAuthorityDeferredBindingKind GetBindingKind() const noexcept = 0;
  [[nodiscard]] virtual VideoAuthorityTargetResult Revoke(
      const VideoAuthorityDeferredTargetRequest& request) = 0;
};

class VideoAuthorityDeferredTargetRegistry
{
public:
  VideoAuthorityDeferredTargetRegistry();
  ~VideoAuthorityDeferredTargetRegistry();

  VideoAuthorityDeferredTargetRegistry(
      const VideoAuthorityDeferredTargetRegistry&) = delete;
  VideoAuthorityDeferredTargetRegistry& operator=(
      const VideoAuthorityDeferredTargetRegistry&) = delete;
  VideoAuthorityDeferredTargetRegistry(
      VideoAuthorityDeferredTargetRegistry&&) = delete;
  VideoAuthorityDeferredTargetRegistry& operator=(
      VideoAuthorityDeferredTargetRegistry&&) = delete;

  [[nodiscard]] VideoAuthorityDeferredRegistrationResult Register(
      VideoAuthorityRevocationTarget target,
      std::shared_ptr<IVideoAuthorityDeferredTarget> owner);
  [[nodiscard]] VideoAuthorityDeferredUnregistrationResult Unregister(
      const VideoAuthorityDeferredRegistrationToken& registration);
  [[nodiscard]] VideoAuthorityDeferredBindingSnapshot Snapshot(
      VideoAuthorityRevocationTarget target) const;
  [[nodiscard]] VideoAuthorityDeferredInvocationResult Invoke(
      const VideoAuthorityDeferredTargetRequest& request) const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

enum class VideoAuthorityBindingValidationProfile
{
  PHASE_5_INTERFACES,
  PHASE_6_BINDINGS_COMPLETE,
  PHASE_7_BINDINGS_COMPLETE,
  PHASE_8_BINDINGS_COMPLETE,
};

enum class VideoAuthorityTargetValidationStatus
{
  VALID,
  INVALID_EVENT,
  NO_TARGET_MAPPING,
  INVALID_TARGET,
  DUPLICATE_TARGET,
  MISSING_REQUIRED_TARGET,
  UNEXPECTED_TARGET,
  CONTRADICTORY_EXPECTATION,
  INVALID_BINDING_REQUIREMENT,
  REQUIRED_TARGET_UNAVAILABLE,
  INVALID_OUTCOME,
  INVALID_FAILURE_REASON,
  INVALID_CLEANUP_OBLIGATION,
};

struct VideoAuthorityRevocationTransactionResult
{
  VideoAuthorityRevocationEvent event{VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION};
  std::vector<VideoAuthorityRevocationTarget> applicableTargets;
  std::vector<VideoAuthorityTargetResult> targetResults;
};

struct VideoAuthorityRevocationAggregateSummary
{
  bool mappingValid{false};
  bool logicalRevocationComplete{false};
  std::vector<VideoAuthorityRevocationTarget> revokedTargets;
  std::vector<VideoAuthorityCleanupObligationSnapshot> pendingCleanup;
  std::vector<VideoAuthorityRevocationTarget> failedTargets;
  std::vector<VideoAuthorityRevocationTarget> unavailableDeferredTargets;
  VideoAuthorityTargetValidationStatus validation{
      VideoAuthorityTargetValidationStatus::NO_TARGET_MAPPING};
};


[[nodiscard]] bool IsVideoAuthorityDeferredTarget(
    VideoAuthorityRevocationTarget target);
[[nodiscard]] const std::vector<VideoAuthorityRevocationTarget>&
GetVideoAuthorityDeferredTargets();

[[nodiscard]] VideoAuthorityRevocationValidationStatus ValidateVideoAuthorityRevocationRequest(
    const VideoAuthorityRevocationRequest& request);

[[nodiscard]] const std::vector<VideoAuthorityRevocationEvent>& GetVideoAuthorityRevocationEvents();
[[nodiscard]] const std::vector<VideoAuthorityRevocationTarget>&
GetVideoAuthorityRevocationTargets();
[[nodiscard]] const std::vector<VideoAuthorityRevocationTargetRule>*
GetVideoAuthorityRevocationTargetRules(VideoAuthorityRevocationEvent event);
[[nodiscard]] VideoAuthorityTargetValidationStatus ValidateVideoAuthorityRevocationTargetRules(
    VideoAuthorityRevocationEvent event,
    const std::vector<VideoAuthorityRevocationTargetRule>& rules);
[[nodiscard]] VideoAuthorityTargetValidationStatus ValidateVideoAuthorityRevocationTransaction(
    const VideoAuthorityRevocationTransactionResult& transaction,
    VideoAuthorityBindingValidationProfile profile =
        VideoAuthorityBindingValidationProfile::PHASE_5_INTERFACES);
[[nodiscard]] VideoAuthorityRevocationAggregateSummary SummarizeVideoAuthorityRevocationTransaction(
    const VideoAuthorityRevocationTransactionResult& transaction,
    VideoAuthorityBindingValidationProfile profile =
        VideoAuthorityBindingValidationProfile::PHASE_5_INTERFACES);

[[nodiscard]] const char* ToString(VideoAuthorityRevocationEvent event);
[[nodiscard]] std::string ToString(VideoAuthorityRevocationScope scopes);
[[nodiscard]] const char* ToString(VideoAuthorityRevocationValidationStatus status);
[[nodiscard]] const char* ToString(VideoAuthorityRevocationTarget target);
[[nodiscard]] const char* ToString(VideoAuthorityTargetOutcome outcome);
[[nodiscard]] const char* ToString(VideoAuthorityTargetValidationStatus status);

} // namespace KODI::VIDEO
