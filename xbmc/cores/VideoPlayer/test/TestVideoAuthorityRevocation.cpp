/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoAuthorityRevocation.h"

#include <array>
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
    Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW;

constexpr std::array<EventScopes, 11> EVENT_SCOPES{{
    {Event::TIMELINE_INVALIDATION, PRESENTATION_OUTPUT},
    {Event::PRESENTATION_RESET, PRESENTATION_OUTPUT},
    {Event::RENDERER_RECONFIGURE, PRESENTATION_OUTPUT | Scope::POLICY_QUALIFICATION},
    {Event::SHUTDOWN, PRESENTATION_OUTPUT | Scope::ADMISSION},
    {Event::COLOR_POLICY_CHANGE,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::POLICY_QUALIFICATION},
    {Event::OUTPUT_ADAPTER_CHANGE,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::OUTPUT_TRANSITION},
    {Event::CURRENT_PRESENTATION_LOST, PRESENTATION_OUTPUT},
    {Event::OWNERSHIP_CONTAINMENT, PRESENTATION_OUTPUT | Scope::ADMISSION},
    {Event::NEWER_OUTPUT_AUTHORIZATION,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::OUTPUT_TRANSITION},
    {Event::PLATFORM_CAPABILITY_LOSS,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION},
    {Event::SURFACE_REPLACEMENT,
     Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION},
}};

constexpr std::array<Scope, 7> INDIVIDUAL_SCOPES{{
    Scope::PRESENTATION,
    Scope::ADMISSION,
    Scope::CURRENT_OUTPUT,
    Scope::OUTPUT_SHADOW,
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
  const Event aboveRange = static_cast<Event>(static_cast<int>(Event::SURFACE_REPLACEMENT) + 1);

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
  const Scope scopes = Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::POLICY_QUALIFICATION;
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::PRESENTATION));
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::COLOR_POLICY_CHANGE, scopes}),
            Status::VALID);
}

TEST(TestVideoAuthorityRevocation, NewerOutputAuthorizationDoesNotCancelPresentationOrAdmission)
{
  const Scope scopes = Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::OUTPUT_TRANSITION;
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::PRESENTATION));
  EXPECT_FALSE(HasVideoAuthorityRevocationScopes(scopes, Scope::ADMISSION));
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::NEWER_OUTPUT_AUTHORIZATION, scopes}),
            Status::VALID);
}

TEST(TestVideoAuthorityRevocation, ShutdownRequiresAdmission)
{
  EXPECT_EQ(ValidateVideoAuthorityRevocationRequest({Event::SHUTDOWN, PRESENTATION_OUTPUT}),
            Status::MISSING_REQUIRED_SCOPE);
}

TEST(TestVideoAuthorityRevocation, PlatformPreparationIsADeferredLogicalScope)
{
  const VideoAuthorityRevocationRequest request{Event::SURFACE_REPLACEMENT,
                                                Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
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
  EXPECT_EQ(ToString(Scope::OUTPUT_SHADOW | Scope::PRESENTATION | unknown),
            "PRESENTATION|OUTPUT_SHADOW|UNKNOWN");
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
