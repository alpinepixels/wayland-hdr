/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "rendering/GraphicsRenderSurfaceIdentity.h"

#include <gtest/gtest.h>

namespace
{
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;
using KODI::RENDERING::GraphicsRenderSurfaceIdentity;

GraphicsExecutionContextIdentity Context(GraphicsBackendType backend = GraphicsBackendType::OPENGL,
                                         uint64_t device = 7,
                                         uint64_t generation = 3)
{
  return {backend, GraphicsPhysicalDeviceIdentity{device}, generation};
}

GraphicsRenderSurfaceIdentity Surface(const GraphicsExecutionContextIdentity& context = Context(),
                                      uint64_t generation = 37)
{
  return {context, generation};
}
} // namespace

TEST(TestGraphicsRenderSurfaceIdentity, ValidityRequiresContextAndSurfaceGeneration)
{
  EXPECT_FALSE(GraphicsRenderSurfaceIdentity{}.IsValid());
  EXPECT_FALSE(Surface(Context(GraphicsBackendType::OPENGL, 7, 0)).IsValid());
  EXPECT_FALSE(Surface(Context(), 0).IsValid());
  EXPECT_TRUE(Surface().IsValid());
}

TEST(TestGraphicsRenderSurfaceIdentity, EqualityIncludesExactContextAndSurfaceLifetime)
{
  EXPECT_EQ(Surface(), Surface());
  EXPECT_NE(Surface(Context(GraphicsBackendType::OPENGL, 8)), Surface());
  EXPECT_NE(Surface(Context(GraphicsBackendType::VULKAN)), Surface());
  EXPECT_NE(Surface(Context(GraphicsBackendType::OPENGL, 7, 4)), Surface());
  EXPECT_NE(Surface(Context(), 38), Surface());
}

TEST(TestGraphicsRenderSurfaceIdentity, ExactWindowSystemGenerationIsPreserved)
{
  const auto identity = Surface(Context(), 37);
  EXPECT_EQ(identity.surfaceGeneration, 37U);
}

TEST(TestGraphicsRenderSurfaceIdentity, LayoutLifetimeCanChangeIndependently)
{
  const auto surface = Surface();
  const auto sameSurface = Surface();
  EXPECT_EQ(surface, sameSurface);
}
