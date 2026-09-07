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
