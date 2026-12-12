/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
using namespace KODI::VIDEO;
using KODI::WINDOWING::PresentationDrawableGeneration;
using KODI::WINDOWING::PresentationSurfaceIdentity;

GraphicsExecutionContextIdentity Context(uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

PresentationTargetIdentity CommonTarget(uint64_t surface = 1, uint64_t drawable = 1)
{
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const PresentationTargetFormatAlphaRequirements requirements{
      PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::UNKNOWN};
  return *BuildPresentationTargetIdentity(PresentationSurfaceIdentity{surface},
                                           PresentationDrawableGeneration{drawable}, projection,
                                           requirements);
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
  const LibplaceboRenderTargetRequest request{
      context, 3840, 2161, LibplaceboRenderTargetFormat::FLOAT_RGBA_16};
  LibplaceboBackendSnapshot backend;
  backend.executionContext = context;

  EXPECT_EQ(realizer->CanProvide(backend, request),
            LibplaceboRenderTargetAdmission::ACCEPTED);
  const auto result = realizer->Create(backend, request);
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_EQ(realizer->observedContext, context);

  const auto stale = LibplaceboRenderTargetRequest{
      Context(5), 3840, 2161, LibplaceboRenderTargetFormat::FLOAT_RGBA_16};
  EXPECT_EQ(realizer->CanProvide(backend, stale),
            LibplaceboRenderTargetAdmission::STALE_CONTEXT);
  realizer.reset();
  EXPECT_EQ(FakeTargetRealizer::destructionCount, 1);
}

TEST(TestLibplaceboRenderTargetRealization, BindingCorrelatesOneRealizationToOneTargetGeneration)
{
  const PresentationTargetGeneration targetGeneration{42};
  const auto targetIdentity = CommonTarget();
  const PresentationTargetRealizationBinding binding{
      targetGeneration, targetIdentity, {Context(4), 7}};
  const PresentationTargetRealizationObservation ready{
      binding, PresentationTargetRealizationLifecycle::READY, true};

  EXPECT_TRUE(binding.IsStructurallyValid());
  EXPECT_EQ(QualifyPresentationTargetRealization(targetGeneration, targetIdentity, binding, ready),
            PresentationTargetRealizationQualification::READY);
}

TEST(TestLibplaceboRenderTargetRealization, SameTargetCanUseSequentialRealizations)
{
  const PresentationTargetGeneration targetGeneration{42};
  const auto targetIdentity = CommonTarget();
  const PresentationTargetRealizationBinding oldBinding{
      targetGeneration, targetIdentity, {Context(4), 7}};
  const PresentationTargetRealizationBinding newBinding{
      targetGeneration, targetIdentity, {Context(5), 8}};
  const PresentationTargetRealizationObservation oldReady{
      oldBinding, PresentationTargetRealizationLifecycle::READY, true};
  const PresentationTargetRealizationObservation newReady{
      newBinding, PresentationTargetRealizationLifecycle::READY, true};

  EXPECT_EQ(QualifyPresentationTargetRealization(targetGeneration, targetIdentity, newBinding,
                                                 oldReady),
            PresentationTargetRealizationQualification::STALE_REALIZATION);
  EXPECT_EQ(QualifyPresentationTargetRealization(targetGeneration, targetIdentity, newBinding,
                                                 newReady),
            PresentationTargetRealizationQualification::READY);
  EXPECT_EQ(newBinding.targetGeneration, targetGeneration);
}

TEST(TestLibplaceboRenderTargetRealization, WrongTargetGenerationOrIdentityFailsClosed)
{
  const auto targetIdentity = CommonTarget();
  const PresentationTargetRealizationBinding binding{{42}, targetIdentity, {Context(4), 7}};
  const PresentationTargetRealizationObservation ready{
      binding, PresentationTargetRealizationLifecycle::READY, true};
  EXPECT_EQ(QualifyPresentationTargetRealization({43}, targetIdentity, binding, ready),
            PresentationTargetRealizationQualification::STALE_TARGET_GENERATION);
  EXPECT_EQ(QualifyPresentationTargetRealization({42}, CommonTarget(2), binding, ready),
            PresentationTargetRealizationQualification::STALE_TARGET_IDENTITY);
}

TEST(TestLibplaceboRenderTargetRealization, NotCurrentOrNotReadyCannotAuthorizeReadiness)
{
  const PresentationTargetGeneration targetGeneration{42};
  const auto targetIdentity = CommonTarget();
  const PresentationTargetRealizationBinding binding{
      targetGeneration, targetIdentity, {Context(4), 7}};
  auto observation = PresentationTargetRealizationObservation{
      binding, PresentationTargetRealizationLifecycle::PREPARING, true};
  EXPECT_EQ(QualifyPresentationTargetRealization(targetGeneration, targetIdentity, binding,
                                                 observation),
            PresentationTargetRealizationQualification::NOT_READY);
  observation.lifecycle = PresentationTargetRealizationLifecycle::READY;
  observation.current = false;
  EXPECT_EQ(QualifyPresentationTargetRealization(targetGeneration, targetIdentity, binding,
                                                 observation),
            PresentationTargetRealizationQualification::STALE_REALIZATION);
}

TEST(TestLibplaceboRenderTargetRealization, AllRetainingRealizationsMustBeTerminal)
{
  const PresentationTargetGeneration targetGeneration{42};
  const auto targetIdentity = CommonTarget();
  const PresentationTargetRealizationBinding first{
      targetGeneration, targetIdentity, {Context(4), 7}};
  const PresentationTargetRealizationBinding second{
      targetGeneration, targetIdentity, {Context(5), 8}};
  PresentationTargetRealizationRetirementObservation observation{
      targetGeneration,
      targetIdentity,
      {{first, PresentationTargetRealizationLifecycle::TERMINAL, false},
       {second, PresentationTargetRealizationLifecycle::RETIRING, false}}};
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(observation));
  observation.realizations[1].lifecycle = PresentationTargetRealizationLifecycle::TERMINAL;
  EXPECT_TRUE(QualifyPresentationTargetRealizationRetirement(observation));
}

TEST(TestLibplaceboRenderTargetRealization, TerminalEvidenceCannotAffectAnotherTarget)
{
  const PresentationTargetRealizationBinding binding{{42}, CommonTarget(), {Context(4), 7}};
  const PresentationTargetRealizationRetirementObservation observation{
      {43}, CommonTarget(2), {{binding, PresentationTargetRealizationLifecycle::TERMINAL, false}}};
  EXPECT_FALSE(QualifyPresentationTargetRealizationRetirement(observation));
}
