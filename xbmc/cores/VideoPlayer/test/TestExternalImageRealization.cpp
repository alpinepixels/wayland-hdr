/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/ExternalImageRealization.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t device, uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{device}, generation};
}
class FakeExternalImageRealizer final : public IExternalImageRealizer
{
public:
  ~FakeExternalImageRealizer() override { ++destructionCount; }

  [[nodiscard]] LibplaceboOperationStatus CanImport(
      const LibplaceboDmaBufImportRequest& request) const override
  {
    observed = request;
    return request.executionContextObservation.IsCurrentFor(request.expectedExecutionContext)
               ? LibplaceboOperationStatus::SUCCESS
               : LibplaceboOperationStatus::STALE_CONTEXT;
  }

  [[nodiscard]] LibplaceboDmaBufImportResult Import(
      const LibplaceboDmaBufImportRequest& request) const override
  {
    return {CanImport(request), std::nullopt};
  }

  [[nodiscard]] LibplaceboPreparedImportIssueResult IssueStagingCopies(
      LibplaceboImportedResourceBundle&, const LibplaceboBackendSnapshot&) const override
  {
    return {LibplaceboOperationStatus::SUCCESS, false};
  }

  [[nodiscard]] LibplaceboOperationStatus Retire(
      LibplaceboImportedResourceBundle&, const LibplaceboBackendSnapshot&) const override
  {
    return LibplaceboOperationStatus::SUCCESS;
  }

  static int destructionCount;
  mutable LibplaceboDmaBufImportRequest observed;
};

int FakeExternalImageRealizer::destructionCount{};
} // namespace

TEST(TestExternalImageRealization, FakeCrossesNeutralIdentityAndObservationSeam)
{
  FakeExternalImageRealizer::destructionCount = 0;
  auto realizer = std::make_unique<FakeExternalImageRealizer>();
  const auto identity = Context(17, 4);
  LibplaceboDmaBufImportRequest request;
  request.expectedExecutionContext = identity;
  request.executionContextObservation = {identity, true};

  EXPECT_EQ(realizer->CanImport(request), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(realizer->observed.expectedExecutionContext, identity);
  EXPECT_EQ(realizer->observed.executionContextObservation.identity, identity);
  EXPECT_EQ(realizer->observed.importDeviceDomain, ExternalImageDeviceDomainIdentity{});

  const auto result = realizer->Import(request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_FALSE(result.imported.has_value());

  realizer.reset();
  EXPECT_EQ(FakeExternalImageRealizer::destructionCount, 1);
}

TEST(TestExternalImageRealization, StaleObservationFailsClosed)
{
  FakeExternalImageRealizer realizer;
  const auto oldContext = Context(17, 4);
  const auto replacement = Context(17, 5);
  LibplaceboDmaBufImportRequest request;
  request.expectedExecutionContext = replacement;
  request.executionContextObservation = {oldContext, true};

  EXPECT_EQ(realizer.CanImport(request), LibplaceboOperationStatus::STALE_CONTEXT);
}
