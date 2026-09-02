/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/SourceGeneration.h"
#include "filesystem/SourceOperation.h"
#include "filesystem/TransportCancellation.h"

#include <gtest/gtest.h>

using XFILE::CSourceGeneration;

TEST(TestSourceGeneration, StaleWorkCannotCommit)
{
  CSourceGeneration generations;
  const auto oldGeneration = generations.Advance();
  int currentState = 0;

  (void)generations.Advance();
  if (oldGeneration.IsCurrent())
    currentState = 1;

  EXPECT_EQ(0, currentState);
  EXPECT_FALSE(oldGeneration.IsCurrent());
}

TEST(TestSourceGeneration, ReopenStartsFreshGeneration)
{
  CSourceGeneration generations;
  const auto first = generations.Advance();
  generations.Revoke();
  const auto second = generations.Advance();

  EXPECT_GT(second.Value(), first.Value());
  EXPECT_FALSE(first.IsCurrent());
  EXPECT_TRUE(second.IsCurrent());
}

TEST(TestSourceGeneration, OrdinaryWorkRemainsAuthorized)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();

  EXPECT_TRUE(generation.IsValid());
  EXPECT_TRUE(generation.IsCurrent());
}

TEST(TestSourceGeneration, CancellationAndGenerationAreIndependent)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  XFILE::CTransportCancellation cancellation;

  cancellation.Cancel();
  EXPECT_TRUE(cancellation.IsCancelled());
  EXPECT_TRUE(generation.IsCurrent());

  (void)generations.Advance();
  EXPECT_FALSE(generation.IsCurrent());
  EXPECT_TRUE(cancellation.IsCancelled());
}

TEST(TestSourceGeneration, OperationSequenceIsDistinctFromGeneration)
{
  CSourceGeneration generations;
  const auto generation = generations.Advance();
  XFILE::SourceOperationSequence operations;

  const auto read = operations.Next(generation, XFILE::SourceOperationKind::READ);
  const auto retry = operations.Next(generation, XFILE::SourceOperationKind::RETRY,
                                    read.sequence);

  EXPECT_EQ(generation.Value(), read.generation.Value());
  EXPECT_EQ(generation.Value(), retry.generation.Value());
  EXPECT_LT(read.sequence, retry.sequence);
  EXPECT_EQ(read.sequence, retry.parent);
}
