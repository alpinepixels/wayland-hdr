/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ServiceBroker.h"
#include "rendering/GraphicsSessionAuthority.h"

#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using KODI::RENDERING::CGraphicsSessionAuthority;
using KODI::RENDERING::GraphicsBackendType;
using KODI::RENDERING::GraphicsExecutionContextIdentity;
using KODI::RENDERING::GraphicsPhysicalDeviceIdentity;
using KODI::RENDERING::GraphicsSessionCommitStatus;
using KODI::RENDERING::GraphicsSessionContextStatus;
using KODI::RENDERING::GraphicsSessionIdentity;
} // namespace

TEST(TestGraphicsSessionAuthority, SnapshotIsAbsentUntilStartupOwnerCommits)
{
  CGraphicsSessionAuthority authority;
  EXPECT_FALSE(authority.Snapshot());

  EXPECT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto snapshot = authority.Snapshot();
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot->Backend(), RenderBackend::VULKAN);
  EXPECT_EQ(snapshot->WindowSystem(), "wayland-vulkan");
  EXPECT_FALSE(snapshot->ExecutionContext());
  EXPECT_TRUE(snapshot->IsActive());
  EXPECT_TRUE(authority.IsCurrent(*snapshot));
}

TEST(TestGraphicsSessionAuthority, InvalidBackendAndWindowIdentityCannotCommit)
{
  CGraphicsSessionAuthority invalidBackend;
  EXPECT_EQ(invalidBackend.Commit(RenderBackend::UNKNOWN, "wayland"),
            GraphicsSessionCommitStatus::INVALID_BACKEND);
  EXPECT_FALSE(invalidBackend.Snapshot());

  CGraphicsSessionAuthority invalidWindow;
  EXPECT_EQ(invalidWindow.Commit(RenderBackend::OPENGL, ""),
            GraphicsSessionCommitStatus::INVALID_WINDOW_SYSTEM);
  EXPECT_FALSE(invalidWindow.Snapshot());
}

TEST(TestGraphicsSessionAuthority, CommittedBackendIsImmutable)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::OPENGL, "wayland"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto first = authority.Snapshot();
  ASSERT_TRUE(first);

  EXPECT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::ALREADY_COMMITTED);
  const auto second = authority.Snapshot();
  ASSERT_TRUE(second);
  EXPECT_TRUE(first->SameSession(*second));
  EXPECT_EQ(second->Backend(), RenderBackend::OPENGL);
  EXPECT_EQ(second->WindowSystem(), "wayland");
}

TEST(TestGraphicsSessionAuthority, ExecutionContextIsDeferredAndBoundToActiveBackend)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto session = authority.Snapshot();
  ASSERT_TRUE(session);
  EXPECT_FALSE(session->ExecutionContext());

  const GraphicsExecutionContextIdentity wrongBackend{
      GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{5}, 7};
  EXPECT_EQ(authority.AssociateExecutionContext(*session, wrongBackend),
            GraphicsSessionContextStatus::BACKEND_MISMATCH);

  const GraphicsExecutionContextIdentity invalidContext{
      GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity::UNKNOWN, 7};
  EXPECT_EQ(authority.AssociateExecutionContext(*session, invalidContext),
            GraphicsSessionContextStatus::INVALID_CONTEXT);

  const GraphicsExecutionContextIdentity context{
      GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{5}, 7};
  EXPECT_EQ(authority.AssociateExecutionContext(*session, context),
            GraphicsSessionContextStatus::ASSOCIATED);
  EXPECT_TRUE(authority.IsCurrent(*session));

  const auto updated = authority.Snapshot();
  ASSERT_TRUE(updated);
  ASSERT_TRUE(updated->ExecutionContext());
  EXPECT_EQ(*updated->ExecutionContext(), context);
  EXPECT_TRUE(session->SameSession(*updated));
  EXPECT_EQ(authority.AssociateExecutionContext(*updated, context),
            GraphicsSessionContextStatus::ALREADY_ASSOCIATED);

  const GraphicsExecutionContextIdentity replacement{
      GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{5}, 8};
  EXPECT_EQ(authority.AssociateExecutionContext(*updated, replacement),
            GraphicsSessionContextStatus::CONTEXT_ALREADY_BOUND);
}

TEST(TestGraphicsSessionAuthority, RetireInvalidatesEveryCopiedIdentity)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto first = authority.Snapshot();
  ASSERT_TRUE(first);
  const GraphicsSessionIdentity copied = *first;

  authority.Retire();
  EXPECT_FALSE(first->IsActive());
  EXPECT_FALSE(copied.IsActive());
  EXPECT_FALSE(authority.Snapshot());
  EXPECT_FALSE(authority.IsCurrent(copied));
  EXPECT_EQ(authority.Commit(RenderBackend::OPENGL, "wayland"),
            GraphicsSessionCommitStatus::RETIRED);
}

TEST(TestGraphicsSessionAuthority, ContextAssociationRejectsRetiredIdentity)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::OPENGL, "wayland"),
            GraphicsSessionCommitStatus::COMMITTED);
  const auto stale = authority.Snapshot();
  ASSERT_TRUE(stale);
  authority.Retire();

  const GraphicsExecutionContextIdentity context{
      GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{2}, 1};
  EXPECT_EQ(authority.AssociateExecutionContext(*stale, context),
            GraphicsSessionContextStatus::NO_ACTIVE_SESSION);
}

TEST(TestGraphicsSessionAuthority, SharedSnapshotReadsAreSafeAcrossThreads)
{
  CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            GraphicsSessionCommitStatus::COMMITTED);
  std::atomic_bool failed{false};
  std::vector<std::thread> readers;
  for (int index = 0; index < 8; ++index)
  {
    readers.emplace_back([&]
    {
      for (int read = 0; read < 1000; ++read)
      {
        const auto snapshot = authority.Snapshot();
        if (!snapshot || snapshot->Backend() != RenderBackend::VULKAN ||
            !authority.IsCurrent(*snapshot))
          failed.store(true, std::memory_order_relaxed);
      }
    });
  }
  for (auto& reader : readers)
    reader.join();
  EXPECT_FALSE(failed.load());
}

TEST(TestGraphicsSessionAuthority, ServiceBrokerReturnsSharedAuthorityOwner)
{
  if (CServiceBroker::GetGraphicsSessionAuthority())
    GTEST_SKIP() << "another application test owns the graphics-session service";

  auto authority = std::make_shared<CGraphicsSessionAuthority>();
  ASSERT_EQ(authority->Commit(RenderBackend::OPENGL, "test-window-system"),
            GraphicsSessionCommitStatus::COMMITTED);
  ASSERT_TRUE(CServiceBroker::RegisterGraphicsSessionAuthority(authority));
  EXPECT_EQ(CServiceBroker::GetGraphicsSessionAuthority(), authority);
  authority->Retire();
  CServiceBroker::UnregisterGraphicsSessionAuthority(authority.get());
  EXPECT_FALSE(CServiceBroker::GetGraphicsSessionAuthority());
  EXPECT_FALSE(authority->Snapshot());
}
