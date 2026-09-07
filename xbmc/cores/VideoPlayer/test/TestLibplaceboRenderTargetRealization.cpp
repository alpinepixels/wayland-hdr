/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}
class FakeTargetRealizer final : public IBackendRenderTargetRealizer
{
public:
  ~FakeTargetRealizer() override { ++destructionCount; }

  [[nodiscard]] LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) const override
  {
    return backend.executionContext == request.executionContext
               ? LibplaceboRenderTargetAdmission::ACCEPTED
               : LibplaceboRenderTargetAdmission::STALE_CONTEXT;
  }

  [[nodiscard]] LibplaceboRenderTargetResult Create(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) override
  {
    observedContext = request.executionContext;
    return {CanProvide(backend, request) == LibplaceboRenderTargetAdmission::ACCEPTED
                ? LibplaceboRenderTargetStatus::UNAVAILABLE
                : LibplaceboRenderTargetStatus::STALE_CONTEXT,
            {}};
  }

  [[nodiscard]] LibplaceboRenderTargetStatus Retire(
      LibplaceboRenderTargetResource&, const LibplaceboBackendSnapshot&) const override
  {
    return LibplaceboRenderTargetStatus::UNAVAILABLE;
  }

  static int destructionCount;
  GraphicsExecutionContextIdentity observedContext;
};

int FakeTargetRealizer::destructionCount{};
} // namespace

TEST(TestLibplaceboRenderTargetRealization, FakeUsesNeutralExactContextContract)
{
  FakeTargetRealizer::destructionCount = 0;
  auto realizer = std::make_unique<FakeTargetRealizer>();
  const auto context = Context(4);
  const LibplaceboRenderTargetRequest request{context, 3840, 2161};
  LibplaceboBackendSnapshot backend;
  backend.executionContext = context;

  EXPECT_EQ(realizer->CanProvide(backend, request),
            LibplaceboRenderTargetAdmission::ACCEPTED);
  const auto result = realizer->Create(backend, request);
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_EQ(realizer->observedContext, context);

  const auto stale = LibplaceboRenderTargetRequest{Context(5), 3840, 2161};
  EXPECT_EQ(realizer->CanProvide(backend, stale),
            LibplaceboRenderTargetAdmission::STALE_CONTEXT);
  realizer.reset();
  EXPECT_EQ(FakeTargetRealizer::destructionCount, 1);
}
