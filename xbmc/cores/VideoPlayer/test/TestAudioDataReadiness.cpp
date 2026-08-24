/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/AudioEngine/Interfaces/AEStream.h"

#include <chrono>
#include <memory>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(TestAudioDataReadiness, DefaultIsValidAndUnsignaled)
{
  IAEStream::DataReadiness readiness;

  const auto generation =
      readiness.Capture();

  EXPECT_NE(generation, 0u);
  EXPECT_TRUE(readiness.IsValid());
  EXPECT_FALSE(readiness.Changed(generation));
  EXPECT_FALSE(readiness.Event().Wait(0ms));
}

TEST(TestAudioDataReadiness, NotifyAdvancesGenerationAndPersistsWake)
{
  IAEStream::DataReadiness readiness;

  const auto generation =
      readiness.Capture();

  readiness.Notify();

  EXPECT_TRUE(readiness.Changed(generation));
  EXPECT_TRUE(readiness.Event().Wait(0ms));
  EXPECT_FALSE(readiness.Event().Wait(0ms));
}

TEST(TestAudioDataReadiness, InvalidateAdvancesGenerationAndWakes)
{
  IAEStream::DataReadiness readiness;

  const auto generation =
      readiness.Capture();

  readiness.Invalidate();

  EXPECT_FALSE(readiness.IsValid());
  EXPECT_TRUE(readiness.Changed(generation));
  EXPECT_TRUE(readiness.Event().Wait(0ms));
}

TEST(TestAudioDataReadiness, StreamStatesAreIndependent)
{
  auto first =
      std::make_shared<IAEStream::DataReadiness>();

  auto second =
      std::make_shared<IAEStream::DataReadiness>();

  const auto firstGeneration =
      first->Capture();

  const auto secondGeneration =
      second->Capture();

  first->Notify();

  EXPECT_TRUE(first->Changed(firstGeneration));
  EXPECT_FALSE(second->Changed(secondGeneration));

  EXPECT_TRUE(first->Event().Wait(0ms));
  EXPECT_FALSE(second->Event().Wait(0ms));
}
