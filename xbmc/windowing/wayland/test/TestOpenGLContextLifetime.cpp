/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/OpenGLContextLifetime.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING::WAYLAND;

namespace
{
EGLDisplay g_display{EGL_NO_DISPLAY};
EGLContext g_context{EGL_NO_CONTEXT};

EGLDisplay CurrentDisplay()
{
  return g_display;
}

EGLContext CurrentContext()
{
  return g_context;
}

class CObserver final : public IOpenGLContextRetirementObserver
{
public:
  explicit CObserver(COpenGLContextLifetime& lifetime,
                     OpenGLContextRetirementDisposition disposition =
                         OpenGLContextRetirementDisposition::QUIESCENT)
    : m_lifetime(lifetime),
      m_disposition(disposition)
  {
  }

  OpenGLContextRetirementResult OnOpenGLContextRetiring(
      const OpenGLContextLifetimeLease& lease) override
  {
    ++calls;
    generation = lease.Generation();
    sawRetiring = lease.IsValid() && lease.State() == OpenGLContextLifetimeState::RETIRING;
    leaseStillAdmits = m_lifetime.AcquireCurrentLease(generation).has_value();
    return {generation, m_disposition};
  }

  unsigned int calls{};
  uint64_t generation{};
  bool sawRetiring{};
  bool leaseStillAdmits{};

private:
  COpenGLContextLifetime& m_lifetime;
  OpenGLContextRetirementDisposition m_disposition;
};

class OpenGLContextLifetimeTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_display = reinterpret_cast<EGLDisplay>(0x101);
    g_context = reinterpret_cast<EGLContext>(0x201);
  }

  COpenGLContextLifetime NewLifetime()
  {
    return COpenGLContextLifetime{{CurrentDisplay, CurrentContext}};
  }
};
} // unnamed namespace

TEST_F(OpenGLContextLifetimeTest, ContextGenerationIsIndependentOfDisplayAndNativeHandle)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto first = lifetime.Snapshot();
  ASSERT_TRUE(first.IsCurrent());
  ASSERT_NE(first.generation, 0U);
  auto firstLease = lifetime.AcquireCurrentLease(first.generation);
  ASSERT_TRUE(firstLease);
  EXPECT_TRUE(firstLease->IsValid());

  // The exact same native values may describe a later lifetime; they never
  // authorize reuse of the old generation.
  EXPECT_TRUE(lifetime.RetireCurrent().empty());
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto second = lifetime.Snapshot();
  EXPECT_GT(second.generation, first.generation);
  EXPECT_NE(second.generation, first.generation);
  EXPECT_FALSE(firstLease->IsValid());
  EXPECT_EQ(firstLease->Generation(), first.generation);
  EXPECT_FALSE(lifetime.AcquireCurrentLease(first.generation));
  EXPECT_TRUE(lifetime.AcquireCurrentLease(second.generation));
}

TEST_F(OpenGLContextLifetimeTest, RetiringGenerationStopsNewLeasesBeforeObserverRuns)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto generation = lifetime.Snapshot().generation;
  auto observer = std::make_shared<CObserver>(lifetime);
  auto registration = lifetime.RegisterRetirementObserver(observer);
  ASSERT_TRUE(registration.IsRegistered());

  const auto results = lifetime.RetireCurrent();
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.front().contextGeneration, generation);
  EXPECT_EQ(results.front().disposition, OpenGLContextRetirementDisposition::QUIESCENT);
  EXPECT_EQ(observer->calls, 1U);
  EXPECT_EQ(observer->generation, generation);
  EXPECT_TRUE(observer->sawRetiring);
  EXPECT_FALSE(observer->leaseStillAdmits);
  EXPECT_FALSE(lifetime.Snapshot().IsCurrent());
}

TEST_F(OpenGLContextLifetimeTest, UnregisteredAndContainedObserversRemainExact)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  auto removed = std::make_shared<CObserver>(lifetime);
  auto removedRegistration = lifetime.RegisterRetirementObserver(removed);
  removedRegistration.Reset();

  auto contained = std::make_shared<CObserver>(
      lifetime, OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION);
  auto containedRegistration = lifetime.RegisterRetirementObserver(contained);
  const auto results = lifetime.RetireCurrent();

  EXPECT_EQ(removed->calls, 0U);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.front().disposition,
            OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION);
  EXPECT_NE(results.front().disposition, OpenGLContextRetirementDisposition::QUIESCENT);
  EXPECT_EQ(contained->calls, 1U);
}
