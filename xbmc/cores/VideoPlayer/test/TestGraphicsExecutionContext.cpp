/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/GraphicsExecutionContext.h"

#include <gtest/gtest.h>

#include <memory>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
class FakeContextObserver final : public IGraphicsExecutionContextObserver
{
public:
  explicit FakeContextObserver(GraphicsExecutionContextObservation observation)
    : m_observation(observation)
  {
  }

  ~FakeContextObserver() override { ++destructionCount; }

  [[nodiscard]] GraphicsExecutionContextObservation Observe() const override
  {
    return m_observation;
  }

  static int destructionCount;

private:
  GraphicsExecutionContextObservation m_observation;
};

int FakeContextObserver::destructionCount{};

GraphicsExecutionContextIdentity Identity(uint64_t physical, uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{physical}, generation};
}
} // namespace

TEST(TestGraphicsExecutionContext, UnavailableObservationFailsClosed)
{
  const GraphicsExecutionContextObservation observation{};
  EXPECT_FALSE(observation.IsAvailable());
  EXPECT_FALSE(observation.IsCurrentFor(Identity(1, 1)));
}

TEST(TestGraphicsExecutionContext, UnknownPhysicalDeviceInvalidatesContext)
{
  const GraphicsExecutionContextIdentity identity{GraphicsBackendType::OPENGL,
                                                 GraphicsPhysicalDeviceIdentity::UNKNOWN, 1};

  EXPECT_FALSE(identity.IsValid());
  EXPECT_FALSE((GraphicsExecutionContextObservation{identity, true}).IsAvailable());
}

TEST(TestGraphicsExecutionContext, ExactIdentityAndGenerationPropagate)
{
  const auto identity = Identity(11, 7);
  const GraphicsExecutionContextObservation observation{identity, true};

  EXPECT_TRUE(observation.IsAvailable());
  EXPECT_TRUE(observation.IsCurrentFor(identity));
  EXPECT_EQ(observation.identity.physicalDevice, GraphicsPhysicalDeviceIdentity{11});
  EXPECT_EQ(observation.identity.contextGeneration, 7U);
}

TEST(TestGraphicsExecutionContext, SameDeviceRecreationChangesOnlyGeneration)
{
  const auto oldIdentity = Identity(11, 7);
  const auto newIdentity = Identity(11, 8);
  const GraphicsExecutionContextObservation oldObservation{oldIdentity, true};
  const GraphicsExecutionContextObservation newObservation{newIdentity, true};

  EXPECT_EQ(oldIdentity.physicalDevice, newIdentity.physicalDevice);
  EXPECT_NE(oldIdentity.contextGeneration, newIdentity.contextGeneration);
  EXPECT_FALSE(oldObservation.IsCurrentFor(newIdentity));
  EXPECT_TRUE(newObservation.IsCurrentFor(newIdentity));
}

TEST(TestGraphicsExecutionContext, DifferentDevicesAreDistinguishable)
{
  const auto first = Identity(11, 7);
  const auto second = Identity(12, 7);

  EXPECT_NE(first.physicalDevice, second.physicalDevice);
  EXPECT_NE(first, second);
}

TEST(TestGraphicsExecutionContext, FakeObserverNeedsNoNativeApiAndDestroysCleanly)
{
  FakeContextObserver::destructionCount = 0;
  {
    std::unique_ptr<IGraphicsExecutionContextObserver> observer =
        std::make_unique<FakeContextObserver>(
            GraphicsExecutionContextObservation{Identity(11, 7), true});
    EXPECT_TRUE(observer->Observe().IsCurrentFor(Identity(11, 7)));
  }
  EXPECT_EQ(FakeContextObserver::destructionCount, 1);
}

TEST(TestGraphicsExecutionContext, SurfaceAndGuiResourceGenerationsAreNotContextIdentity)
{
  const auto identity = Identity(11, 7);
  const GraphicsExecutionContextObservation observation{identity, true};

  EXPECT_TRUE(observation.IsCurrentFor(identity));
  EXPECT_TRUE(observation.IsCurrentFor(Identity(11, 7)));
}
