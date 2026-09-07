/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetRealization.h"
#include "rendering/GraphicsRenderTargetIdentity.h"

#include <gtest/gtest.h>

namespace
{
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;
using KODI::RENDERING::GraphicsRenderTargetIdentity;
using KODI::VIDEO::PresentationTargetGeneration;
using KODI::VIDEO::PresentationTargetIdentity;
using KODI::VIDEO::PresentationTargetOutputProjection;
using KODI::VIDEO::PresentationTargetRealizationBinding;
using KODI::VIDEO::PresentationTargetRealizationLifecycle;
using KODI::VIDEO::PresentationTargetRealizationObservation;

GraphicsExecutionContextIdentity Context(uint64_t generation, uint64_t device = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{device}, generation};
}

GraphicsRenderTargetIdentity Target(uint64_t contextGeneration = 3,
                                    uint64_t targetGeneration = 11)
{
  return {Context(contextGeneration), targetGeneration};
}

} // namespace

TEST(TestGraphicsRenderTargetIdentity, ValidityRequiresExactContextAndProviderGeneration)
{
  const GraphicsRenderTargetIdentity invalidContext{Context(0), 1};
  const GraphicsRenderTargetIdentity invalidGeneration{Context(1), 0};
  EXPECT_FALSE(GraphicsRenderTargetIdentity{}.IsValid());
  EXPECT_FALSE(invalidContext.IsValid());
  EXPECT_FALSE(invalidGeneration.IsValid());
  EXPECT_TRUE(Target().IsValid());
}

TEST(TestGraphicsRenderTargetIdentity, EqualityIncludesContextAndGeneration)
{
  const auto differentDevice = GraphicsRenderTargetIdentity{Context(3, 8), 11};
  EXPECT_EQ(Target(), Target());
  EXPECT_NE(Target(4), Target(5));
  EXPECT_NE(Target(3, 11), Target(3, 12));
  EXPECT_NE(Target(), differentDevice);
}

TEST(TestGraphicsRenderTargetIdentity, BindingUsesCanonicalNeutralIdentity)
{
  const PresentationTargetRealizationBinding binding{
      PresentationTargetGeneration{4}, PresentationTargetIdentity{}, Target()};
  const PresentationTargetRealizationObservation observation{
      binding, PresentationTargetRealizationLifecycle::READY, true};
  EXPECT_EQ(observation.binding.realizationIdentity, Target());
}
