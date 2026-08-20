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

  void SetDisposition(OpenGLContextRetirementDisposition disposition)
  {
    m_disposition = disposition;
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
  const auto firstRetirement = lifetime.RetireCurrent();
  EXPECT_EQ(firstRetirement.status, OpenGLContextRetirementStatus::QUIESCENT);
  EXPECT_TRUE(firstRetirement.results.empty());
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

  const auto retirement = lifetime.RetireCurrent();
  EXPECT_EQ(retirement.status, OpenGLContextRetirementStatus::QUIESCENT);
  ASSERT_EQ(retirement.results.size(), 1U);
  EXPECT_EQ(retirement.results.front().contextGeneration, generation);
  EXPECT_EQ(retirement.results.front().disposition,
            OpenGLContextRetirementDisposition::QUIESCENT);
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
  const auto retirement = lifetime.RetireCurrent();

  EXPECT_EQ(removed->calls, 0U);
  EXPECT_EQ(retirement.status, OpenGLContextRetirementStatus::HELD);
  ASSERT_EQ(retirement.results.size(), 1U);
  EXPECT_EQ(retirement.results.front().disposition,
            OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION);
  EXPECT_EQ(contained->calls, 1U);

  const auto held = lifetime.Snapshot();
  EXPECT_EQ(held.generation, retirement.contextGeneration);
  EXPECT_EQ(held.state, OpenGLContextLifetimeState::RETIRING);
  EXPECT_FALSE(lifetime.AcquireCurrentLease(held.generation));
  EXPECT_FALSE(lifetime.PublishCurrent());

  contained->SetDisposition(OpenGLContextRetirementDisposition::QUIESCENT);
  const auto retry = lifetime.RetireCurrent();
  EXPECT_EQ(retry.status, OpenGLContextRetirementStatus::QUIESCENT);
  ASSERT_EQ(retry.results.size(), 1U);
  EXPECT_EQ(contained->calls, 2U);
  EXPECT_EQ(lifetime.Snapshot().state, OpenGLContextLifetimeState::INACTIVE);
}

TEST_F(OpenGLContextLifetimeTest, HeldObserverSurvivesRegistrationResetUntilExactQuiescence)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());

  auto observer = std::make_shared<CObserver>(
      lifetime, OpenGLContextRetirementDisposition::CONTAINED);
  std::weak_ptr<CObserver> weakObserver{observer};
  auto registration = lifetime.RegisterRetirementObserver(observer);
  ASSERT_TRUE(registration.IsRegistered());

  const auto retirement = lifetime.RetireCurrent();
  ASSERT_EQ(retirement.status, OpenGLContextRetirementStatus::HELD);
  ASSERT_EQ(observer->calls, 1U);

  registration.Reset();
  observer.reset();

  auto retained = weakObserver.lock();
  ASSERT_TRUE(retained);
  retained->SetDisposition(OpenGLContextRetirementDisposition::QUIESCENT);
  retained.reset();

  const auto retry = lifetime.RetireCurrent();
  EXPECT_EQ(retry.status, OpenGLContextRetirementStatus::QUIESCENT);
  EXPECT_TRUE(weakObserver.expired());
}

TEST_F(OpenGLContextLifetimeTest, FailureRemainsHeldAndDoesNotClearExactContextIdentity)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto generation = lifetime.Snapshot().generation;

  auto observer = std::make_shared<CObserver>(
      lifetime, OpenGLContextRetirementDisposition::FAILURE);
  auto registration = lifetime.RegisterRetirementObserver(observer);
  ASSERT_TRUE(registration.IsRegistered());

  const auto retirement = lifetime.RetireCurrent();
  EXPECT_EQ(retirement.status, OpenGLContextRetirementStatus::FAILURE);
  const auto held = lifetime.Snapshot();
  EXPECT_EQ(held.generation, generation);
  EXPECT_EQ(held.state, OpenGLContextLifetimeState::RETIRING);
  EXPECT_FALSE(lifetime.AcquireCurrentLease(generation));
  EXPECT_FALSE(lifetime.PublishCurrent());

  observer->SetDisposition(OpenGLContextRetirementDisposition::QUIESCENT);
  const auto retry = lifetime.RetireCurrent();
  EXPECT_EQ(retry.status, OpenGLContextRetirementStatus::QUIESCENT);
}

TEST_F(OpenGLContextLifetimeTest, ProactiveRetentionKeepsCurrentStateAndSurvivesRegistrationReset)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto generation = lifetime.Snapshot().generation;

  auto observer = std::make_shared<CObserver>(lifetime);
  std::weak_ptr<CObserver> weakObserver{observer};
  auto registration = lifetime.RegisterRetirementObserver(observer);
  ASSERT_TRUE(registration.IsRegistered());

  const auto retained = lifetime.RetainRetirementObserver(generation, observer);
  ASSERT_TRUE(retained.IsRetained());
  EXPECT_EQ(retained.status, OpenGLContextObserverRetentionStatus::RETAINED);
  EXPECT_NE(retained.retentionId, 0U);
  EXPECT_EQ(lifetime.Snapshot().state, OpenGLContextLifetimeState::CURRENT);

  registration.Reset();
  observer.reset();
  auto exactRetained = weakObserver.lock();
  ASSERT_TRUE(exactRetained);

  const auto retirement = lifetime.RetireCurrent();
  EXPECT_EQ(retirement.status, OpenGLContextRetirementStatus::QUIESCENT);
  ASSERT_EQ(retirement.results.size(), 1U);
  EXPECT_EQ(exactRetained->calls, 1U);
  exactRetained.reset();
  EXPECT_TRUE(weakObserver.expired());
}

TEST_F(OpenGLContextLifetimeTest, ProactiveRetentionDeduplicatesRegisteredObserverCallback)
{
  auto lifetime = NewLifetime();
  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto generation = lifetime.Snapshot().generation;

  auto observer = std::make_shared<CObserver>(
      lifetime, OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION);
  auto registration = lifetime.RegisterRetirementObserver(observer);
  ASSERT_TRUE(registration.IsRegistered());

  const auto firstRetention = lifetime.RetainRetirementObserver(generation, observer);
  ASSERT_EQ(firstRetention.status, OpenGLContextObserverRetentionStatus::RETAINED);
  const auto secondRetention = lifetime.RetainRetirementObserver(generation, observer);
  EXPECT_EQ(secondRetention.status, OpenGLContextObserverRetentionStatus::ALREADY_RETAINED);
  EXPECT_EQ(secondRetention.retentionId, firstRetention.retentionId);

  const auto retirement = lifetime.RetireCurrent();
  EXPECT_EQ(retirement.status, OpenGLContextRetirementStatus::HELD);
  ASSERT_EQ(retirement.results.size(), 1U);
  EXPECT_EQ(observer->calls, 1U);

  observer->SetDisposition(OpenGLContextRetirementDisposition::QUIESCENT);
  const auto retry = lifetime.RetireCurrent();
  EXPECT_EQ(retry.status, OpenGLContextRetirementStatus::QUIESCENT);
  ASSERT_EQ(retry.results.size(), 1U);
  EXPECT_EQ(observer->calls, 2U);
}

TEST_F(OpenGLContextLifetimeTest, ProactiveRetentionRejectsInvalidOrStaleAuthority)
{
  auto lifetime = NewLifetime();

  auto observer = std::make_shared<CObserver>(lifetime);
  const auto inactive = lifetime.RetainRetirementObserver(1, observer);
  EXPECT_EQ(inactive.status, OpenGLContextObserverRetentionStatus::STALE_GENERATION);

  ASSERT_TRUE(lifetime.PublishCurrent());
  const auto generation = lifetime.Snapshot().generation;

  const auto zeroGeneration = lifetime.RetainRetirementObserver(0, observer);
  EXPECT_EQ(zeroGeneration.status, OpenGLContextObserverRetentionStatus::STALE_GENERATION);

  const auto stale = lifetime.RetainRetirementObserver(generation + 1, observer);
  EXPECT_EQ(stale.status, OpenGLContextObserverRetentionStatus::STALE_GENERATION);

  const auto invalid = lifetime.RetainRetirementObserver(
      generation, std::shared_ptr<IOpenGLContextRetirementObserver>{});
  EXPECT_EQ(invalid.status, OpenGLContextObserverRetentionStatus::INVALID_OBSERVER);

  EXPECT_EQ(lifetime.Snapshot().state, OpenGLContextLifetimeState::CURRENT);
}
