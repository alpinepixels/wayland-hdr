/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"
#include "RendererQualifiedExecution.h"

/*!
 * \brief Pure policy intent selected from one qualified realization
 * failure.
 *
 * This vocabulary describes what a later execution layer may attempt.
 * It performs no recovery itself.
 */
enum class RendererFallbackPolicyAction
{
  NO_ACTION,
  RETRY_CURRENT_ROUTE,
  REQUEST_LOWER_DECODE_RESOURCE,
  REQUALIFY_BACKEND,
  CONTINUE_WITHOUT_OPTIONAL_AUXILIARY,
  REQUIRED_RESOURCE_UNAVAILABLE,
  FAIL_CLOSED,
};

/*!
 * \brief Backend-neutral realization-failure facts consumed by the
 * fallback classifier.
 */
struct RendererFallbackPolicyInput
{
  RendererRouteFailureReason routeFailure{
      RendererRouteFailureReason::NONE};

  RendererRealizationRouteKind routeKind{
      RendererRealizationRouteKind::NONE};

  RendererRealizationResourceRole resourceRole{
      RendererRealizationResourceRole::NONE};

  KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind{
      KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN};

  KODI::VIDEO::QualifiedVideoResourceRequirement
      resourceRequirement{
          KODI::VIDEO::QualifiedVideoResourceRequirement::NONE};
};

namespace RENDERER_FALLBACK_POLICY_DETAIL
{

[[nodiscard]] constexpr bool IsPermanentPathFailure(
    RendererRouteFailureReason reason) noexcept
{
  switch (reason)
  {
    case RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE:
    case RendererRouteFailureReason::PRODUCER_RESOURCE_UNSUPPORTED:
    case RendererRouteFailureReason::TRANSPORT_FAILED:
    case RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE:
    case RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED:
    case RendererRouteFailureReason::BACKEND_REALIZATION_FAILED:
      return true;

    case RendererRouteFailureReason::NONE:
    case RendererRouteFailureReason::PRODUCER_READINESS_FAILED:
    case RendererRouteFailureReason::BACKEND_UNAVAILABLE:
    case RendererRouteFailureReason::EXECUTION_REVOKED:
    case RendererRouteFailureReason::TRANSIENT_UNAVAILABLE:
    case RendererRouteFailureReason::INTERNAL_ERROR:
      return false;
  }

  return false;
}

[[nodiscard]] constexpr bool IsHardwareLikeSource(
    KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind) noexcept
{
  return sourceLayoutKind ==
             KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES ||
         sourceLayoutKind ==
             KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE;
}

[[nodiscard]] constexpr RendererFallbackPolicyAction
ClassifySoftwarePermanentPathFailure(
    RendererRouteFailureReason reason) noexcept
{
  switch (reason)
  {
    // The source is already host/software-addressable. These failures
    // describe route/backend selection rather than a useful opportunity
    // to ask the decoder for "software" again.
    case RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE:
    case RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE:
    case RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED:
    case RendererRouteFailureReason::BACKEND_REALIZATION_FAILED:
      return RendererFallbackPolicyAction::REQUALIFY_BACKEND;

    // There is no proven lower decoded-resource route beneath an
    // already-software source for these producer/transport failures.
    case RendererRouteFailureReason::PRODUCER_RESOURCE_UNSUPPORTED:
    case RendererRouteFailureReason::TRANSPORT_FAILED:
      return RendererFallbackPolicyAction::FAIL_CLOSED;

    case RendererRouteFailureReason::NONE:
    case RendererRouteFailureReason::PRODUCER_READINESS_FAILED:
    case RendererRouteFailureReason::BACKEND_UNAVAILABLE:
    case RendererRouteFailureReason::EXECUTION_REVOKED:
    case RendererRouteFailureReason::TRANSIENT_UNAVAILABLE:
    case RendererRouteFailureReason::INTERNAL_ERROR:
      return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  return RendererFallbackPolicyAction::FAIL_CLOSED;
}

} // namespace RENDERER_FALLBACK_POLICY_DETAIL

/*!
 * \brief Classify one realization failure into pure fallback intent.
 *
 * Ordering matters:
 *
 *  - contradictory core evidence fails closed;
 *  - invariant/programming failures are never hidden by downgrade;
 *  - an unneeded resource may be ignored;
 *  - stale/revoked execution never drives fallback;
 *  - transient/readiness failures retry before permanent downgrade;
 *  - backend loss requalifies the backend rather than blaming source
 *    semantics;
 *  - required auxiliary failure never silently degrades primary
 *    semantics;
 *  - a lower decoded-resource request is emitted only for a required
 *    PRIMARY hardware/opaque source with sufficiently strong route
 *    evidence.
 */
[[nodiscard]] constexpr RendererFallbackPolicyAction
ClassifyRendererFallbackPolicy(
    const RendererFallbackPolicyInput& input) noexcept
{
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;
  using SourceLayout =
      KODI::VIDEO::VideoSourceLayoutKind;

  if (input.routeFailure == RendererRouteFailureReason::NONE ||
      input.resourceRole == RendererRealizationResourceRole::NONE)
  {
    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  if (input.resourceRole ==
          RendererRealizationResourceRole::PRIMARY &&
      input.resourceRequirement != Requirement::REQUIRED)
  {
    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  // Never conceal an invariant/programming failure behind either
  // optional-resource suppression or quality downgrade.
  if (input.routeFailure ==
      RendererRouteFailureReason::INTERNAL_ERROR)
  {
    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  if (input.resourceRequirement == Requirement::NONE)
    return RendererFallbackPolicyAction::NO_ACTION;

  if (input.routeFailure ==
      RendererRouteFailureReason::EXECUTION_REVOKED)
  {
    return RendererFallbackPolicyAction::NO_ACTION;
  }

  if (input.routeFailure ==
          RendererRouteFailureReason::TRANSIENT_UNAVAILABLE ||
      input.routeFailure ==
          RendererRouteFailureReason::PRODUCER_READINESS_FAILED)
  {
    return RendererFallbackPolicyAction::RETRY_CURRENT_ROUTE;
  }

  if (input.routeFailure ==
      RendererRouteFailureReason::BACKEND_UNAVAILABLE)
  {
    return RendererFallbackPolicyAction::REQUALIFY_BACKEND;
  }

  // At this point only permanent path failures should remain.
  if (!RENDERER_FALLBACK_POLICY_DETAIL::IsPermanentPathFailure(
          input.routeFailure))
  {
    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  if (input.resourceRole ==
      RendererRealizationResourceRole::AUXILIARY)
  {
    switch (input.resourceRequirement)
    {
      case Requirement::OPTIONAL:
        return RendererFallbackPolicyAction::
            CONTINUE_WITHOUT_OPTIONAL_AUXILIARY;

      case Requirement::REQUIRED:
        return RendererFallbackPolicyAction::
            REQUIRED_RESOURCE_UNAVAILABLE;

      case Requirement::NONE:
        return RendererFallbackPolicyAction::NO_ACTION;
    }

    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  if (input.resourceRole !=
      RendererRealizationResourceRole::PRIMARY)
  {
    return RendererFallbackPolicyAction::FAIL_CLOSED;
  }

  switch (input.sourceLayoutKind)
  {
    case SourceLayout::UNKNOWN:
      return RendererFallbackPolicyAction::FAIL_CLOSED;

    case SourceLayout::SOFTWARE_PLANES:
      return RENDERER_FALLBACK_POLICY_DETAIL::
          ClassifySoftwarePermanentPathFailure(
              input.routeFailure);

    case SourceLayout::HARDWARE_PLANES:
    case SourceLayout::PLATFORM_OPAQUE:
      break;
  }

  // A selected external-resource route plus hardware/opaque source
  // provides the strongest evidence that changing decoded-resource
  // route can remove the failed realization dependency.
  if (input.routeKind ==
      RendererRealizationRouteKind::EXTERNAL_RESOURCE)
  {
    return RendererFallbackPolicyAction::
        REQUEST_LOWER_DECODE_RESOURCE;
  }

  // No route may be admitted at all. B3-B made the source resource
  // independently observable, so IMPORT_ROUTE_UNAVAILABLE on a
  // hardware/opaque PRIMARY can still request the lower resource.
  if (input.routeKind ==
          RendererRealizationRouteKind::NONE &&
      input.routeFailure ==
          RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE)
  {
    return RendererFallbackPolicyAction::
        REQUEST_LOWER_DECODE_RESOURCE;
  }

  // In particular, HOST_PLANES never requests a lower decoded
  // resource merely because the original source was hardware/opaque.
  return RendererFallbackPolicyAction::FAIL_CLOSED;
}
