/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetRealization.h"

#include <gtest/gtest.h>

namespace
{
using namespace KODI::VIDEO;

PresentationTargetRealizationBinding Binding()
{
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const PresentationTargetFormatAlphaRequirements requirements{
      PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::UNKNOWN};
  const auto target = *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{1},
      KODI::WINDOWING::PresentationDrawableGeneration{1}, projection, requirements);
  return {PresentationTargetGeneration{5}, target,
          {{KODI::RENDERING::GraphicsBackendType::OPENGL,
            KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 8}, 8}};
}

class FakeParticipant
{
public:
  void Bind(const PresentationTargetRealizationBinding& binding) { m_binding = binding; }

  PresentationTargetRealizationRetirementRequestResult RequestRetirement(
      const PresentationTargetGeneration& generation, const PresentationTargetIdentity& identity)
  {
    if (!generation.IsValid() || !identity.IsValid())
      return PresentationTargetRealizationRetirementRequestResult::INVALID_REQUEST;
    if (!m_binding || m_binding->targetGeneration != generation ||
        m_binding->targetIdentity != identity)
      return PresentationTargetRealizationRetirementRequestResult::STALE_TARGET;
    if (m_retirementRequested)
      return PresentationTargetRealizationRetirementRequestResult::ALREADY_REQUESTED;
    m_retirementRequested = true;
    return PresentationTargetRealizationRetirementRequestResult::REQUESTED;
  }

  PresentationTargetRealizationParticipantObservation Observe() const
  {
    PresentationTargetRealizationParticipantObservation result;
    result.participation = PresentationTargetRealizationParticipation::PARTICIPATING;
    result.realization = PresentationTargetRealizationObservation{
        *m_binding, PresentationTargetRealizationLifecycle::READY, true};
    result.retirement = PresentationTargetRealizationRetirementObservation{
        m_binding->targetGeneration, m_binding->targetIdentity, {*result.realization}};
    result.current = true;
    return result;
  }

private:
  std::optional<PresentationTargetRealizationBinding> m_binding;
  bool m_retirementRequested{};
};
} // namespace

TEST(TestPresentationTargetRealizationParticipant, DefaultIsNotParticipating)
{
  const PresentationTargetRealizationParticipantObservation observation;
  EXPECT_FALSE(observation.IsParticipating());
  EXPECT_FALSE(observation.current);
  EXPECT_FALSE(observation.realization);
  EXPECT_FALSE(observation.retirement);
}

TEST(TestPresentationTargetRealizationParticipant, ParticipationIsNotReadiness)
{
  PresentationTargetRealizationParticipantObservation observation;
  observation.participation = PresentationTargetRealizationParticipation::PARTICIPATING;
  EXPECT_TRUE(observation.IsParticipating());
  EXPECT_FALSE(observation.realization);
  EXPECT_FALSE(observation.retirement);
}

TEST(TestPresentationTargetRealizationParticipant, IdentityValidityAndEqualityAreExact)
{
  const auto binding = Binding();
  const PresentationTargetRealizationParticipantIdentity identity{
      binding.targetGeneration, binding.targetIdentity, 23};
  EXPECT_TRUE(identity.IsStructurallyValid());
  EXPECT_EQ(identity, identity);

  auto differentRenderer = identity;
  ++differentRenderer.rendererExecutionGeneration;
  auto differentTarget = identity;
  differentTarget.targetGeneration = PresentationTargetGeneration{6};
  auto differentIdentity = identity;
  differentIdentity.targetIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{2};

  EXPECT_NE(identity, differentRenderer);
  EXPECT_NE(identity, differentTarget);
  EXPECT_NE(identity, differentIdentity);
  EXPECT_FALSE((PresentationTargetRealizationParticipantIdentity{}).IsStructurallyValid());
}

TEST(TestPresentationTargetRealizationParticipant, FakePreservesExactEvidence)
{
  FakeParticipant participant;
  const auto binding = Binding();
  participant.Bind(binding);

  const auto observation = participant.Observe();
  ASSERT_TRUE(observation.IsParticipating());
  ASSERT_TRUE(observation.current);
  ASSERT_TRUE(observation.realization);
  ASSERT_TRUE(observation.retirement);
  EXPECT_EQ(observation.realization->binding, binding);
  EXPECT_EQ(observation.retirement->targetGeneration, binding.targetGeneration);
}

TEST(TestPresentationTargetRealizationParticipant, StaleGenerationRemainsStale)
{
  FakeParticipant participant;
  const auto binding = Binding();
  participant.Bind(binding);
  const auto observation = participant.Observe();
  auto replacement = binding;
  replacement.targetGeneration = PresentationTargetGeneration{9};

  ASSERT_TRUE(observation.realization);
  EXPECT_EQ(QualifyPresentationTargetRealization(
                replacement.targetGeneration, replacement.targetIdentity, binding,
                *observation.realization),
            PresentationTargetRealizationQualification::STALE_TARGET_GENERATION);
}

TEST(TestPresentationTargetRealizationParticipant, ExactRetirementRequestIsIdempotent)
{
  FakeParticipant participant;
  const auto binding = Binding();
  participant.Bind(binding);

  EXPECT_EQ(participant.RequestRetirement(binding.targetGeneration, binding.targetIdentity),
            PresentationTargetRealizationRetirementRequestResult::REQUESTED);
  EXPECT_EQ(participant.RequestRetirement(binding.targetGeneration, binding.targetIdentity),
            PresentationTargetRealizationRetirementRequestResult::ALREADY_REQUESTED);
}

TEST(TestPresentationTargetRealizationParticipant, WrongRetirementCorrelationIsRejected)
{
  FakeParticipant participant;
  const auto binding = Binding();
  participant.Bind(binding);

  auto wrongIdentity = binding.targetIdentity;
  wrongIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{2};

  EXPECT_EQ(participant.RequestRetirement(PresentationTargetGeneration{6}, binding.targetIdentity),
            PresentationTargetRealizationRetirementRequestResult::STALE_TARGET);
  EXPECT_EQ(participant.RequestRetirement(binding.targetGeneration, wrongIdentity),
            PresentationTargetRealizationRetirementRequestResult::STALE_TARGET);
}

TEST(TestPresentationTargetRealizationParticipant, DisplacedTerminalityRequiresExactBinding)
{
  const auto binding = Binding();
  const PresentationTargetRealizationParticipantIdentity terminality{
      binding.targetGeneration, binding.targetIdentity, 23};
  const DisplacedPresentationTargetRealizationRetirementResult result{
      DisplacedPresentationTargetRealizationTerminalityStatus::TERMINAL, terminality};

  EXPECT_TRUE(QualifyDisplacedPresentationTargetRealizationTerminality(
      result, binding.targetGeneration, binding.targetIdentity, 23));
  EXPECT_FALSE(QualifyDisplacedPresentationTargetRealizationTerminality(
      result, PresentationTargetGeneration{6}, binding.targetIdentity, 23));
  EXPECT_FALSE(QualifyDisplacedPresentationTargetRealizationTerminality(
      result, binding.targetGeneration, binding.targetIdentity, 24));
}

TEST(TestPresentationTargetRealizationParticipant, DisplacedNonTerminalEvidenceFailsClosed)
{
  const auto binding = Binding();
  const DisplacedPresentationTargetRealizationRetirementResult result{
      DisplacedPresentationTargetRealizationTerminalityStatus::RETRY_LATER, std::nullopt};
  EXPECT_FALSE(QualifyDisplacedPresentationTargetRealizationTerminality(
      result, binding.targetGeneration, binding.targetIdentity, 23));
}
