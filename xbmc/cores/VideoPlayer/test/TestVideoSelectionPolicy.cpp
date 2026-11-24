/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoSelectionPolicy.h"
#include "application/ApplicationRendererSelection.h"
#include "ServiceBroker.h"

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using namespace KODI::VIDEO::SELECTION;

RendererCapability Renderer(RenderBackend backend, CapabilityState state)
{
  return {backend, state};
}

DecoderCapability Decoder(StartupDecodeOverride backend,
                          CapabilityState state = CapabilityState::QUALIFIED,
                          CapabilityState vulkanCompatibility = CapabilityState::QUALIFIED,
                          CapabilityState openGlCompatibility = CapabilityState::QUALIFIED)
{
  return {backend, state, vulkanCompatibility, openGlCompatibility};
}

std::vector<RendererCapability> QualifiedRenderers()
{
  return {Renderer(RenderBackend::VULKAN, CapabilityState::QUALIFIED),
          Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED)};
}

std::vector<DecoderCapability> QualifiedDecoders()
{
  return {Decoder(StartupDecodeOverride::VULKAN), Decoder(StartupDecodeOverride::VAAPI),
          Decoder(StartupDecodeOverride::SOFTWARE)};
}

DecoderSelectionResult ResolveDecoderSelection(RenderBackend renderer,
                                               StartupDecodeOverride requested,
                                               const std::vector<DecoderCapability>& capabilities)
{
  const auto rendererSelection = ResolveRendererSelection(
      StartupRendererOverride::AUTO, {Renderer(renderer, CapabilityState::QUALIFIED)});
  return KODI::VIDEO::SELECTION::ResolveDecoderSelection(rendererSelection, renderer, requested,
                                                         capabilities);
}

DecoderPreparationCapability Preparation(
    StartupDecodeOverride backend,
    CapabilityState resourceCompatibility = CapabilityState::UNKNOWN)
{
  return {backend, CapabilityState::QUALIFIED, CapabilityState::QUALIFIED,
          CapabilityState::QUALIFIED, CapabilityState::QUALIFIED, resourceCompatibility};
}

const DecoderPreparationDecision& PreparationDecision(
    const DecoderAttemptOrderResult& result,
    StartupDecodeOverride backend)
{
  const auto found =
      std::find_if(result.decisions.begin(), result.decisions.end(),
                   [backend](const auto& decision) { return decision.backend == backend; });
  if (found == result.decisions.end())
    throw std::runtime_error("decoder preparation decision not found");
  return *found;
}

RejectionReason RendererReason(const RendererSelectionResult& result, RenderBackend backend)
{
  const auto found =
      std::find_if(result.decisions.begin(), result.decisions.end(),
                   [backend](const auto& decision) { return decision.backend == backend; });
  return found == result.decisions.end() ? RejectionReason::NONE : found->reason;
}

RejectionReason DecoderReason(const DecoderSelectionResult& result, StartupDecodeOverride backend)
{
  const auto found =
      std::find_if(result.decisions.begin(), result.decisions.end(),
                   [backend](const auto& decision) { return decision.backend == backend; });
  return found == result.decisions.end() ? RejectionReason::NONE : found->reason;
}

TEST(TestVideoSelectionPolicy, AutoPrefersQualifiedVulkanIndependentlyOfDecoderSupport)
{
  auto renderers = QualifiedRenderers();
  const auto result = ResolveRendererSelection(StartupRendererOverride::AUTO, renderers);

  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 2u);
  EXPECT_EQ(result.orderedEligibleCandidates[0], RenderBackend::VULKAN);
  EXPECT_EQ(result.orderedEligibleCandidates[1], RenderBackend::OPENGL);

  auto decoders = QualifiedDecoders();
  decoders[0].state = CapabilityState::UNAVAILABLE;
  const auto withoutVulkanVideo =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, decoders);
  ASSERT_TRUE(withoutVulkanVideo.requestCanBeSatisfied);
  EXPECT_EQ(withoutVulkanVideo.orderedEligibleCandidates[0], StartupDecodeOverride::VAAPI);
}

TEST(TestVideoSelectionPolicy, StartupAttemptOrderIsProvisionalExactAndRegistrationIndependent)
{
  EXPECT_EQ(GetRendererStartupAttemptOrder(StartupRendererOverride::AUTO),
            (std::vector<RenderBackend>{RenderBackend::VULKAN, RenderBackend::OPENGL}));
  EXPECT_EQ(GetRendererStartupAttemptOrder(StartupRendererOverride::VULKAN),
            (std::vector<RenderBackend>{RenderBackend::VULKAN}));
  EXPECT_EQ(GetRendererStartupAttemptOrder(StartupRendererOverride::GL),
            (std::vector<RenderBackend>{RenderBackend::OPENGL}));
  EXPECT_TRUE(GetRendererStartupAttemptOrder(static_cast<StartupRendererOverride>(99)).empty());
}

TEST(TestVideoSelectionPolicy, DecoderPreferenceOrderIsRendererBoundAndDoesNotClaimQualification)
{
  const auto vulkan =
      ResolveDecoderBackendAttemptOrder(RenderBackend::VULKAN, StartupDecodeOverride::AUTO);
  ASSERT_TRUE(vulkan.requestValid);
  ASSERT_TRUE(vulkan.requestCompatible);
  EXPECT_EQ(vulkan.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));

  const auto openGl =
      ResolveDecoderBackendAttemptOrder(RenderBackend::OPENGL, StartupDecodeOverride::AUTO);
  ASSERT_TRUE(openGl.requestCompatible);
  EXPECT_EQ(openGl.orderedBackends,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));

  const auto incompatible = ResolveDecoderBackendAttemptOrder(
      RenderBackend::OPENGL, StartupDecodeOverride::VULKAN);
  EXPECT_FALSE(incompatible.requestCompatible);
  EXPECT_TRUE(incompatible.orderedBackends.empty());
  EXPECT_EQ(incompatible.rejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestVideoSelectionPolicy, AutoFallsBackToOpenGlWhenVulkanIsUnavailableOrUnqualified)
{
  for (const auto state :
       {CapabilityState::NOT_COMPILED, CapabilityState::UNAVAILABLE, CapabilityState::UNQUALIFIED})
  {
    const std::vector<RendererCapability> capabilities{
        Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED),
        Renderer(RenderBackend::VULKAN, state)};
    const auto result = ResolveRendererSelection(StartupRendererOverride::AUTO, capabilities);
    ASSERT_TRUE(result.requestCanBeSatisfied);
    ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
    EXPECT_EQ(result.orderedEligibleCandidates.front(), RenderBackend::OPENGL);
  }
}

TEST(TestVideoSelectionPolicy, SoftwareVulkanDoesNotDisplaceQualifiedOpenGl)
{
  const std::vector<RendererCapability> capabilities{
      Renderer(RenderBackend::VULKAN, CapabilityState::SOFTWARE_IMPLEMENTATION),
      Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED)};

  const auto result = ResolveRendererSelection(StartupRendererOverride::AUTO, capabilities);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(result.orderedEligibleCandidates.front(), RenderBackend::OPENGL);
  EXPECT_EQ(RendererReason(result, RenderBackend::VULKAN),
            RejectionReason::SOFTWARE_RENDERING_ONLY);
}

TEST(TestVideoSelectionPolicy, ExplicitRendererRequestsAreExact)
{
  const auto capabilities = QualifiedRenderers();
  const auto vulkan = ResolveRendererSelection(StartupRendererOverride::VULKAN, capabilities);
  ASSERT_TRUE(vulkan.requestCanBeSatisfied);
  ASSERT_EQ(vulkan.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(vulkan.orderedEligibleCandidates.front(), RenderBackend::VULKAN);
  EXPECT_EQ(RendererReason(vulkan, RenderBackend::OPENGL), RejectionReason::NOT_REQUESTED);

  const auto openGl = ResolveRendererSelection(StartupRendererOverride::GL, capabilities);
  ASSERT_TRUE(openGl.requestCanBeSatisfied);
  ASSERT_EQ(openGl.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(openGl.orderedEligibleCandidates.front(), RenderBackend::OPENGL);
  EXPECT_EQ(RendererReason(openGl, RenderBackend::VULKAN), RejectionReason::NOT_REQUESTED);

  const auto missingVulkan =
      ResolveRendererSelection(StartupRendererOverride::VULKAN,
                               {Renderer(RenderBackend::VULKAN, CapabilityState::UNAVAILABLE),
                                Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED)});
  EXPECT_FALSE(missingVulkan.requestCanBeSatisfied);
  EXPECT_TRUE(missingVulkan.orderedEligibleCandidates.empty());
  EXPECT_EQ(missingVulkan.requestRejection, RejectionReason::BACKEND_UNAVAILABLE);

  const auto missingOpenGl = ResolveRendererSelection(
      StartupRendererOverride::GL, {Renderer(RenderBackend::VULKAN, CapabilityState::QUALIFIED),
                                    Renderer(RenderBackend::OPENGL, CapabilityState::UNQUALIFIED)});
  EXPECT_FALSE(missingOpenGl.requestCanBeSatisfied);
  EXPECT_TRUE(missingOpenGl.orderedEligibleCandidates.empty());
  EXPECT_EQ(missingOpenGl.requestRejection, RejectionReason::QUALIFICATION_FAILED);
}

TEST(TestVideoSelectionPolicy, NoRendererAndEmptyCapabilitiesFailClosed)
{
  const auto result = ResolveRendererSelection(StartupRendererOverride::AUTO, {});
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedEligibleCandidates.empty());
  EXPECT_EQ(result.requestRejection, RejectionReason::UNKNOWN_QUALIFICATION);
  EXPECT_EQ(RendererReason(result, RenderBackend::VULKAN), RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoSelectionPolicy, RendererCapabilityOrderDoesNotChangeDecisions)
{
  auto capabilities = QualifiedRenderers();
  std::sort(capabilities.begin(), capabilities.end(), [](const auto& lhs, const auto& rhs)
            { return static_cast<int>(lhs.backend) < static_cast<int>(rhs.backend); });
  std::vector<RenderBackend> expected;
  do
  {
    const auto result = ResolveRendererSelection(StartupRendererOverride::AUTO, capabilities);
    ASSERT_TRUE(result.requestCanBeSatisfied);
    std::vector<RenderBackend> actual = result.orderedEligibleCandidates;
    if (expected.empty())
      expected = actual;
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(result.decisions[0].backend, RenderBackend::VULKAN);
    EXPECT_EQ(result.decisions[1].backend, RenderBackend::OPENGL);
  } while (std::next_permutation(
      capabilities.begin(), capabilities.end(), [](const auto& lhs, const auto& rhs)
      { return static_cast<int>(lhs.backend) < static_cast<int>(rhs.backend); }));
}

TEST(TestVideoSelectionPolicy, DuplicateAndUnknownRendererEvidenceCannotQualify)
{
  const std::vector<RendererCapability> capabilities{
      Renderer(RenderBackend::VULKAN, CapabilityState::QUALIFIED),
      Renderer(RenderBackend::VULKAN, CapabilityState::UNAVAILABLE),
      Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED),
      Renderer(static_cast<RenderBackend>(99), CapabilityState::QUALIFIED)};
  const auto result = ResolveRendererSelection(StartupRendererOverride::VULKAN, capabilities);
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.requestRejection, RejectionReason::DUPLICATE_CAPABILITY);
  EXPECT_EQ(RendererReason(result, static_cast<RenderBackend>(99)),
            RejectionReason::INVALID_BACKEND);
}

TEST(TestVideoSelectionPolicy, VulkanRendererRanksVulkanVideoThenVaapiThenSoftware)
{
  const auto result = ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
                                              QualifiedDecoders());
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 3u);
  EXPECT_EQ(result.orderedEligibleCandidates[0], StartupDecodeOverride::VULKAN);
  EXPECT_EQ(result.orderedEligibleCandidates[1], StartupDecodeOverride::VAAPI);
  EXPECT_EQ(result.orderedEligibleCandidates[2], StartupDecodeOverride::SOFTWARE);
}

TEST(TestVideoSelectionPolicy, VulkanRendererUsesVaapiOrSoftwareWhenHardwareDecodersCannotQualify)
{
  auto decoders = QualifiedDecoders();
  decoders[0].state = CapabilityState::UNAVAILABLE;
  decoders[1].state = CapabilityState::NOT_COMPILED;
  auto result =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, decoders);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(result.orderedEligibleCandidates.front(), StartupDecodeOverride::SOFTWARE);

  decoders[1].state = CapabilityState::QUALIFIED;
  result = ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, decoders);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.front(), StartupDecodeOverride::VAAPI);
}

TEST(TestVideoSelectionPolicy, VulkanRendererSupportsSoftwareForUnacceleratedStreams)
{
  const std::vector<DecoderCapability> decoders{
      Decoder(StartupDecodeOverride::VULKAN, CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED),
      Decoder(StartupDecodeOverride::VAAPI, CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED),
      Decoder(StartupDecodeOverride::SOFTWARE)};
  const auto result =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, decoders);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(result.orderedEligibleCandidates.front(), StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(result.renderer, RenderBackend::VULKAN);
}

TEST(TestVideoSelectionPolicy, VulkanRendererWithNoQualifiedDecoderIsUnsatisfied)
{
  const std::vector<DecoderCapability> decoders{
      Decoder(StartupDecodeOverride::VULKAN, CapabilityState::UNAVAILABLE),
      Decoder(StartupDecodeOverride::VAAPI, CapabilityState::UNQUALIFIED),
      Decoder(StartupDecodeOverride::SOFTWARE, CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED)};
  const auto result =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, decoders);
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedEligibleCandidates.empty());
  EXPECT_EQ(result.requestRejection, RejectionReason::BACKEND_UNAVAILABLE);
}

TEST(TestVideoSelectionPolicy, OpenGlExcludesVulkanVideoAndRanksVaapiBeforeSoftware)
{
  const auto result = ResolveDecoderSelection(RenderBackend::OPENGL, StartupDecodeOverride::AUTO,
                                              QualifiedDecoders());
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 2u);
  EXPECT_EQ(result.orderedEligibleCandidates[0], StartupDecodeOverride::VAAPI);
  EXPECT_EQ(result.orderedEligibleCandidates[1], StartupDecodeOverride::SOFTWARE);
  EXPECT_EQ(DecoderReason(result, StartupDecodeOverride::VULKAN),
            RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestVideoSelectionPolicy, OpenGlCanUseOnlyQualifiedSoftwareDecoder)
{
  const std::vector<DecoderCapability> decoders{
      Decoder(StartupDecodeOverride::VULKAN),
      Decoder(StartupDecodeOverride::VAAPI, CapabilityState::UNAVAILABLE),
      Decoder(StartupDecodeOverride::SOFTWARE)};
  const auto result =
      ResolveDecoderSelection(RenderBackend::OPENGL, StartupDecodeOverride::AUTO, decoders);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
  EXPECT_EQ(result.orderedEligibleCandidates.front(), StartupDecodeOverride::SOFTWARE);
}

TEST(TestVideoSelectionPolicy, EveryExplicitDecoderRequestIsExactForBothRenderers)
{
  for (const auto renderer : {RenderBackend::VULKAN, RenderBackend::OPENGL})
  {
    for (const auto decoder : {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
                               StartupDecodeOverride::SOFTWARE})
    {
      const auto result = ResolveDecoderSelection(renderer, decoder, QualifiedDecoders());
      if (renderer == RenderBackend::OPENGL && decoder == StartupDecodeOverride::VULKAN)
      {
        EXPECT_FALSE(result.requestCanBeSatisfied);
        EXPECT_TRUE(result.orderedEligibleCandidates.empty());
        EXPECT_EQ(result.requestRejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
      }
      else
      {
        ASSERT_TRUE(result.requestCanBeSatisfied);
        ASSERT_EQ(result.orderedEligibleCandidates.size(), 1u);
        EXPECT_EQ(result.orderedEligibleCandidates.front(), decoder);
      }
    }
  }
}

TEST(TestVideoSelectionPolicy, ExplicitDecoderUnavailableDoesNotSubstitute)
{
  const std::vector<DecoderCapability> decoders{
      Decoder(StartupDecodeOverride::VULKAN, CapabilityState::UNAVAILABLE),
      Decoder(StartupDecodeOverride::VAAPI), Decoder(StartupDecodeOverride::SOFTWARE)};
  const auto result =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::VULKAN, decoders);
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedEligibleCandidates.empty());
  EXPECT_EQ(result.requestRejection, RejectionReason::BACKEND_UNAVAILABLE);
  EXPECT_EQ(DecoderReason(result, StartupDecodeOverride::VAAPI), RejectionReason::NOT_REQUESTED);
}

TEST(TestVideoSelectionPolicy, ExplicitVulkanVideoWithOpenGlIsIncompatible)
{
  const auto result = ResolveDecoderSelection(RenderBackend::OPENGL, StartupDecodeOverride::VULKAN,
                                              QualifiedDecoders());
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.requestRejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
  EXPECT_TRUE(result.orderedEligibleCandidates.empty());
}

TEST(TestVideoSelectionPolicy, DuplicateDecoderCapabilityRecordsFailClosed)
{
  const auto result = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
      {Decoder(StartupDecodeOverride::VULKAN), Decoder(StartupDecodeOverride::VULKAN),
       Decoder(StartupDecodeOverride::VAAPI), Decoder(StartupDecodeOverride::SOFTWARE)});
  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.orderedEligibleCandidates.front(), StartupDecodeOverride::VAAPI);
  EXPECT_EQ(DecoderReason(result, StartupDecodeOverride::VULKAN),
            RejectionReason::DUPLICATE_CAPABILITY);
}

TEST(TestVideoSelectionPolicy, PendingPrimaryProcessingNeverQualifiesFinalDecoder)
{
  const auto result = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
      {Decoder(StartupDecodeOverride::VULKAN,
               CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING),
       Decoder(StartupDecodeOverride::VAAPI), Decoder(StartupDecodeOverride::SOFTWARE)});

  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.orderedEligibleCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  EXPECT_EQ(DecoderReason(result, StartupDecodeOverride::VULKAN),
            RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoSelectionPolicy, DecoderCapabilityOrderDoesNotChangeDecisions)
{
  auto capabilities = QualifiedDecoders();
  std::sort(capabilities.begin(), capabilities.end(), [](const auto& lhs, const auto& rhs)
            { return static_cast<int>(lhs.backend) < static_cast<int>(rhs.backend); });
  std::vector<StartupDecodeOverride> expected;
  do
  {
    const auto result =
        ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, capabilities);
    ASSERT_TRUE(result.requestCanBeSatisfied);
    if (expected.empty())
      expected = result.orderedEligibleCandidates;
    EXPECT_EQ(result.orderedEligibleCandidates, expected);
    EXPECT_EQ(result.decisions[0].backend, StartupDecodeOverride::VULKAN);
    EXPECT_EQ(result.decisions[1].backend, StartupDecodeOverride::VAAPI);
    EXPECT_EQ(result.decisions[2].backend, StartupDecodeOverride::SOFTWARE);
  } while (std::next_permutation(
      capabilities.begin(), capabilities.end(), [](const auto& lhs, const auto& rhs)
      { return static_cast<int>(lhs.backend) < static_cast<int>(rhs.backend); }));
}

TEST(TestVideoSelectionPolicy, QualificationFailuresExposeSpecificStableReasons)
{
  const std::array<CapabilityState, 9> states{CapabilityState::NOT_COMPILED,
                                              CapabilityState::UNAVAILABLE,
                                              CapabilityState::UNQUALIFIED,
                                              CapabilityState::BACKEND_IDENTITY_MISMATCH,
                                              CapabilityState::SOFTWARE_IMPLEMENTATION,
                                              CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED,
                                              CapabilityState::RESOURCE_INCOMPATIBLE,
                                              CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED,
                                              CapabilityState::TEMPORARILY_UNAVAILABLE};
  const std::array<RejectionReason, 9> expected{
      RejectionReason::BACKEND_NOT_COMPILED,
      RejectionReason::BACKEND_UNAVAILABLE,
      RejectionReason::QUALIFICATION_FAILED,
      RejectionReason::BACKEND_IDENTITY_MISMATCH,
      RejectionReason::SOFTWARE_RENDERING_ONLY,
      RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED,
      RejectionReason::RESOURCE_INCOMPATIBLE,
      RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED,
      RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE};
  for (std::size_t i = 0; i < states.size(); ++i)
  {
    const auto result =
        ResolveRendererSelection(StartupRendererOverride::VULKAN,
                                 {Renderer(RenderBackend::VULKAN, states[i]),
                                  Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED)});
    EXPECT_FALSE(result.requestCanBeSatisfied);
    EXPECT_EQ(result.requestRejection, expected[i]);
  }
}

TEST(TestVideoSelectionPolicy, TemporaryCandidateIsDistinctFromUnqualifiedAndVisibleInResult)
{
  const auto renderer = ResolveRendererSelection(
      StartupRendererOverride::AUTO,
      {Renderer(RenderBackend::VULKAN, CapabilityState::TEMPORARILY_UNAVAILABLE),
       Renderer(RenderBackend::OPENGL, CapabilityState::QUALIFIED)});
  EXPECT_TRUE(renderer.requestCanBeSatisfied);
  EXPECT_TRUE(renderer.preferredCandidateTemporarilyUnavailable);
  EXPECT_EQ(RendererReason(renderer, RenderBackend::VULKAN),
            RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE);

  const auto decoder = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
      {Decoder(StartupDecodeOverride::VULKAN, CapabilityState::TEMPORARILY_UNAVAILABLE),
       Decoder(StartupDecodeOverride::VAAPI), Decoder(StartupDecodeOverride::SOFTWARE)});
  EXPECT_TRUE(decoder.requestCanBeSatisfied);
  EXPECT_TRUE(decoder.preferredCandidateTemporarilyUnavailable);
  EXPECT_EQ(DecoderReason(decoder, StartupDecodeOverride::VULKAN),
            RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE);

  const auto explicitDecoder = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::VAAPI,
      {Decoder(StartupDecodeOverride::VAAPI, CapabilityState::TEMPORARILY_UNAVAILABLE)});
  EXPECT_FALSE(explicitDecoder.requestCanBeSatisfied);
  EXPECT_TRUE(explicitDecoder.preferredCandidateTemporarilyUnavailable);
  EXPECT_EQ(explicitDecoder.requestRejection, RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE);
}

TEST(TestVideoSelectionPolicy, UnknownQualificationAndRendererCompatibilityFailClosed)
{
  const auto renderer = ResolveRendererSelection(
      StartupRendererOverride::VULKAN, {Renderer(RenderBackend::VULKAN, CapabilityState::UNKNOWN)});
  EXPECT_FALSE(renderer.requestCanBeSatisfied);
  EXPECT_EQ(renderer.requestRejection, RejectionReason::UNKNOWN_QUALIFICATION);

  const auto resourceMismatch =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::VULKAN,
                              {Decoder(StartupDecodeOverride::VULKAN, CapabilityState::QUALIFIED,
                                       CapabilityState::RESOURCE_INCOMPATIBLE)});
  EXPECT_FALSE(resourceMismatch.requestCanBeSatisfied);
  EXPECT_EQ(resourceMismatch.requestRejection, RejectionReason::RESOURCE_INCOMPATIBLE);

  const auto unknownCompatibility =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::VAAPI,
                              {Decoder(StartupDecodeOverride::VAAPI, CapabilityState::QUALIFIED,
                                       CapabilityState::UNKNOWN)});
  EXPECT_FALSE(unknownCompatibility.requestCanBeSatisfied);
  EXPECT_EQ(unknownCompatibility.requestRejection, RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoSelectionPolicy, MissingCapabilitiesAndUnresolvedRendererDoNotAdmitDecoder)
{
  const auto missing =
      ResolveDecoderSelection(RenderBackend::VULKAN, StartupDecodeOverride::AUTO, {});
  EXPECT_FALSE(missing.requestCanBeSatisfied);
  EXPECT_EQ(missing.requestRejection, RejectionReason::UNKNOWN_QUALIFICATION);

  const auto unresolved = ResolveDecoderSelection(RenderBackend::UNKNOWN,
                                                  StartupDecodeOverride::AUTO, QualifiedDecoders());
  EXPECT_FALSE(unresolved.requestCanBeSatisfied);
  EXPECT_TRUE(unresolved.decisions.empty());
  EXPECT_EQ(unresolved.requestRejection, RejectionReason::RENDERER_NOT_RESOLVED);

  const auto unqualifiedRenderer =
      ResolveRendererSelection(StartupRendererOverride::VULKAN,
                               {Renderer(RenderBackend::VULKAN, CapabilityState::UNQUALIFIED)});
  const auto blockedDecoder = KODI::VIDEO::SELECTION::ResolveDecoderSelection(
      unqualifiedRenderer, RenderBackend::VULKAN, StartupDecodeOverride::AUTO, QualifiedDecoders());
  EXPECT_FALSE(blockedDecoder.requestCanBeSatisfied);
  EXPECT_EQ(blockedDecoder.requestRejection, RejectionReason::RENDERER_NOT_RESOLVED);
}

TEST(TestVideoSelectionPolicy, InvalidPreferencesAndBackendsAreRejected)
{
  const auto renderer =
      ResolveRendererSelection(static_cast<StartupRendererOverride>(99), QualifiedRenderers());
  EXPECT_FALSE(renderer.requestValid);
  EXPECT_EQ(renderer.requestRejection, RejectionReason::INVALID_PREFERENCE);

  const auto decoder = ResolveDecoderSelection(
      RenderBackend::VULKAN, static_cast<StartupDecodeOverride>(99), QualifiedDecoders());
  EXPECT_FALSE(decoder.requestValid);
  EXPECT_EQ(decoder.requestRejection, RejectionReason::INVALID_PREFERENCE);

  const auto invalidRenderer = ResolveDecoderSelection(
      static_cast<RenderBackend>(99), StartupDecodeOverride::AUTO, QualifiedDecoders());
  EXPECT_FALSE(invalidRenderer.requestCanBeSatisfied);
  EXPECT_EQ(invalidRenderer.requestRejection, RejectionReason::INVALID_BACKEND);

  const auto invalidDecoderBackend = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
      {Decoder(static_cast<StartupDecodeOverride>(99), CapabilityState::QUALIFIED)});
  EXPECT_EQ(DecoderReason(invalidDecoderBackend, static_cast<StartupDecodeOverride>(99)),
            RejectionReason::INVALID_BACKEND);
}

TEST(TestVideoSelectionPolicy, CliSavedAndDefaultPreferencePrecedencePreservesExplicitAuto)
{
  PreferenceLayers<StartupRendererOverride> rendererLayers;
  rendererLayers.savedPreference = StartupRendererOverride::VULKAN;
  auto renderer = ResolvePreference(rendererLayers);
  EXPECT_EQ(renderer.value, StartupRendererOverride::VULKAN);
  EXPECT_EQ(renderer.source, PreferenceSource::SAVED);

  rendererLayers.savedPreference = StartupRendererOverride::AUTO;
  renderer = ResolvePreference(rendererLayers);
  EXPECT_EQ(renderer.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(renderer.source, PreferenceSource::SAVED);

  rendererLayers.commandLineOverride = StartupRendererOverride::AUTO;
  rendererLayers.savedPreference = StartupRendererOverride::VULKAN;
  renderer = ResolvePreference(rendererLayers);
  EXPECT_EQ(renderer.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(renderer.source, PreferenceSource::COMMAND_LINE);

  rendererLayers.commandLineOverride = StartupRendererOverride::GL;
  rendererLayers.savedPreference = StartupRendererOverride::AUTO;
  renderer = ResolvePreference(rendererLayers);
  EXPECT_EQ(renderer.value, StartupRendererOverride::GL);
  EXPECT_EQ(renderer.source, PreferenceSource::COMMAND_LINE);

  rendererLayers.commandLineOverride.reset();
  rendererLayers.savedPreference.reset();
  rendererLayers.defaultPreference = StartupRendererOverride::AUTO;
  renderer = ResolvePreference(rendererLayers);
  EXPECT_EQ(renderer.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(renderer.source, PreferenceSource::DEFAULT);

  PreferenceLayers<StartupDecodeOverride> decoderLayers;
  decoderLayers.commandLineOverride = StartupDecodeOverride::AUTO;
  decoderLayers.savedPreference = StartupDecodeOverride::VAAPI;
  const auto decoder = ResolvePreference(decoderLayers);
  EXPECT_EQ(decoder.value, StartupDecodeOverride::AUTO);
  EXPECT_EQ(decoder.source, PreferenceSource::COMMAND_LINE);
}

TEST(TestVideoSelectionPolicy, SavedDecoderPreferenceHonoursCliAndRejectsInvalidValues)
{
  EXPECT_EQ(ResolveStartupDecoderPreference(std::nullopt, std::string_view{"vaapi"}).value,
            StartupDecodeOverride::VAAPI);
  EXPECT_EQ(ResolveStartupDecoderPreference(std::nullopt, std::string_view{"vaapi"}).source,
            PreferenceSource::SAVED);

  const auto explicitAuto = ResolveStartupDecoderPreference(
      StartupDecodeOverride::AUTO, std::string_view{"vulkan"});
  EXPECT_TRUE(explicitAuto.valid);
  EXPECT_EQ(explicitAuto.value, StartupDecodeOverride::AUTO);
  EXPECT_EQ(explicitAuto.source, PreferenceSource::COMMAND_LINE);

  const auto cliVulkan = ResolveStartupDecoderPreference(
      StartupDecodeOverride::VULKAN, std::string_view{"auto"});
  EXPECT_TRUE(cliVulkan.valid);
  EXPECT_EQ(cliVulkan.value, StartupDecodeOverride::VULKAN);

  const auto invalidHiddenByCli = ResolveStartupDecoderPreference(
      StartupDecodeOverride::SOFTWARE, std::string_view{"bogus"});
  EXPECT_TRUE(invalidHiddenByCli.valid);
  EXPECT_EQ(invalidHiddenByCli.value, StartupDecodeOverride::SOFTWARE);

  EXPECT_FALSE(ResolveStartupDecoderPreference(std::nullopt, std::string_view{"bogus"}).valid);
  const auto noPreference = ResolveStartupDecoderPreference(std::nullopt, std::nullopt);
  EXPECT_TRUE(noPreference.valid);
  EXPECT_EQ(noPreference.value, StartupDecodeOverride::AUTO);
  EXPECT_EQ(noPreference.source, PreferenceSource::DEFAULT);
}

TEST(TestVideoSelectionPolicy, RendererPreferenceRestartStatusUsesCommittedBackend)
{
  EXPECT_TRUE(IsRendererPreferencePendingRestart("vulkan", RenderBackend::OPENGL));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("gl", RenderBackend::OPENGL));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("gl", RenderBackend::VULKAN));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("auto", RenderBackend::OPENGL));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("auto", RenderBackend::VULKAN));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("", RenderBackend::OPENGL));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("", RenderBackend::VULKAN));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("invalid", RenderBackend::VULKAN));
}

TEST(TestVideoSelectionPolicy, ExhaustiveRendererAndDecoderPreferenceMatrixIsDeterministic)
{
  const std::array rendererPreferences{
      StartupRendererOverride::AUTO, StartupRendererOverride::VULKAN, StartupRendererOverride::GL};
  const std::array decoderPreferences{StartupDecodeOverride::AUTO, StartupDecodeOverride::VULKAN,
                                      StartupDecodeOverride::VAAPI,
                                      StartupDecodeOverride::SOFTWARE};
  const std::array rendererStates{CapabilityState::UNKNOWN, CapabilityState::UNAVAILABLE,
                                  CapabilityState::UNQUALIFIED, CapabilityState::QUALIFIED};
  const std::array decoderStates{CapabilityState::UNKNOWN, CapabilityState::UNAVAILABLE,
                                 CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED,
                                 CapabilityState::QUALIFIED};

  for (const auto rendererPreference : rendererPreferences)
  {
    for (const auto vulkanState : rendererStates)
    {
      for (const auto openGlState : rendererStates)
      {
        const std::vector<RendererCapability> renderers{
            Renderer(RenderBackend::OPENGL, openGlState),
            Renderer(RenderBackend::VULKAN, vulkanState)};
        const auto rendererResult = ResolveRendererSelection(rendererPreference, renderers);
        EXPECT_EQ(rendererResult.requestCanBeSatisfied,
                  !rendererResult.orderedEligibleCandidates.empty());
        for (const auto selectedRenderer : rendererResult.orderedEligibleCandidates)
        {
          for (const auto decoderPreference : decoderPreferences)
          {
            for (const auto vulkanVideoState : decoderStates)
            {
              for (const auto vaapiState : decoderStates)
              {
                for (const auto softwareState : decoderStates)
                {
                  const std::vector<DecoderCapability> decoders{
                      Decoder(StartupDecodeOverride::SOFTWARE, softwareState),
                      Decoder(StartupDecodeOverride::VAAPI, vaapiState),
                      Decoder(StartupDecodeOverride::VULKAN, vulkanVideoState)};
                  const auto decoderResult = KODI::VIDEO::SELECTION::ResolveDecoderSelection(
                      rendererResult, selectedRenderer, decoderPreference, decoders);
                  EXPECT_EQ(decoderResult.requestCanBeSatisfied,
                            !decoderResult.orderedEligibleCandidates.empty());
                  if (selectedRenderer == RenderBackend::OPENGL &&
                      (decoderPreference == StartupDecodeOverride::AUTO ||
                       decoderPreference == StartupDecodeOverride::VULKAN))
                  {
                    EXPECT_EQ(DecoderReason(decoderResult, StartupDecodeOverride::VULKAN),
                              RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
                  }
                }
              }
            }
          }
        }
      }
    }
  }
}

TEST(TestVideoSelectionPolicy, ProvisionalVulkanAttemptOrderUsesC1Priority)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const std::vector<DecoderPreparationCapability> evidence{
      Preparation(StartupDecodeOverride::SOFTWARE), Preparation(StartupDecodeOverride::VAAPI),
      Preparation(StartupDecodeOverride::VULKAN)};

  const auto result = ResolveProvisionalDecoderAttemptOrder(session, StartupDecodeOverride::AUTO,
                                                            evidence);
  ASSERT_TRUE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.IsCurrent(session));
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VULKAN,
                                                StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  for (const auto& decision : result.decisions)
  {
    if (decision.eligibility == DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE)
    {
      EXPECT_FALSE(decision.reason == RejectionReason::UNKNOWN_QUALIFICATION);
    }
  }
}

TEST(TestVideoSelectionPolicy, ProvisionalOpenGlOrderExcludesVulkanVideo)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::SOFTWARE),
       Preparation(StartupDecodeOverride::VAAPI)});

  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VULKAN).reason,
            RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
}

TEST(TestVideoSelectionPolicy, MissingCommittedGraphicsSessionFailsClosed)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::VAAPI),
       Preparation(StartupDecodeOverride::SOFTWARE)});
  EXPECT_FALSE(result.sessionValid);
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_EQ(result.requestRejection, RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED);
}

TEST(TestVideoSelectionPolicy, VulkanVideoUnsupportedForStreamLeavesSoftwareProvisional)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  auto vulkan = Preparation(StartupDecodeOverride::VULKAN);
  vulkan.streamRequirements = CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED;

  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {vulkan, Preparation(StartupDecodeOverride::SOFTWARE)});
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VULKAN).reason,
            RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED);
}

TEST(TestVideoSelectionPolicy, UnknownRendererResourceEvidenceAllowsPreparationOnly)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::SOFTWARE), Preparation(StartupDecodeOverride::VULKAN)});
  const auto& decision = PreparationDecision(result, StartupDecodeOverride::VULKAN);
  EXPECT_EQ(decision.eligibility, DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE);
  EXPECT_TRUE(decision.rendererResourceEvidencePending);
  EXPECT_EQ(decision.reason, RejectionReason::NONE);

  const auto c1 = ResolveDecoderSelection(
      RenderBackend::VULKAN, StartupDecodeOverride::AUTO,
      {Decoder(StartupDecodeOverride::VULKAN, CapabilityState::QUALIFIED,
               CapabilityState::UNKNOWN)});
  EXPECT_FALSE(c1.requestCanBeSatisfied);
}

TEST(TestVideoSelectionPolicy, UnknownMandatoryFactsDoNotBecomeProvisionalEligibility)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  auto decoder = Preparation(StartupDecodeOverride::VAAPI);
  decoder.mandatoryProcessing = CapabilityState::UNKNOWN;

  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO, {decoder});
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VAAPI).reason,
            RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestVideoSelectionPolicy, KnownUnsupportedProfileAndMissingQueueRejectPreparation)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  auto unsupportedProfile = Preparation(StartupDecodeOverride::VULKAN);
  unsupportedProfile.streamRequirements = CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED;
  auto missingQueue = Preparation(StartupDecodeOverride::VAAPI);
  missingQueue.operationalAvailability = CapabilityState::UNAVAILABLE;

  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO, {unsupportedProfile, missingQueue});
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VULKAN).reason,
            RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED);
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VAAPI).reason,
            RejectionReason::BACKEND_UNAVAILABLE);
}

TEST(TestVideoSelectionPolicy, KnownDeviceMismatchRejectsBeforePreparation)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  auto vaapi = Preparation(StartupDecodeOverride::VAAPI);
  vaapi.rendererResourceCompatibility = CapabilityState::RESOURCE_INCOMPATIBLE;

  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO, {vaapi});
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VAAPI).reason,
            RejectionReason::RESOURCE_INCOMPATIBLE);
}

TEST(TestVideoSelectionPolicy, SoftwareUploadEvidenceCanRemainPendingForEitherRenderer)
{
  for (const auto renderer : {RenderBackend::VULKAN, RenderBackend::OPENGL})
  {
    KODI::RENDERING::CGraphicsSessionAuthority session;
    ASSERT_EQ(session.Commit(renderer, renderer == RenderBackend::VULKAN ? "wayland-vulkan"
                                                                         : "wayland"),
              KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
    const auto result = ResolveProvisionalDecoderAttemptOrder(
        session, StartupDecodeOverride::AUTO,
        {Preparation(StartupDecodeOverride::SOFTWARE)});
    ASSERT_EQ(result.orderedProvisionalCandidates,
              (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));
    EXPECT_TRUE(PreparationDecision(result, StartupDecodeOverride::SOFTWARE)
                    .rendererResourceEvidencePending);
  }
}

TEST(TestVideoSelectionPolicy, ExplicitDecoderPreparationRemainsExact)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const std::vector<DecoderPreparationCapability> evidence{
      Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::VAAPI),
      Preparation(StartupDecodeOverride::SOFTWARE)};
  for (const auto requested : {StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI,
                               StartupDecodeOverride::SOFTWARE})
  {
    const auto result = ResolveProvisionalDecoderAttemptOrder(session, requested, evidence);
    ASSERT_EQ(result.orderedProvisionalCandidates.size(), 1U);
    EXPECT_EQ(result.orderedProvisionalCandidates.front(), requested);
  }
}

TEST(TestVideoSelectionPolicy, ExplicitUnavailableDecoderDoesNotSubstitute)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  auto unavailableVaapi = Preparation(StartupDecodeOverride::VAAPI);
  unavailableVaapi.operationalAvailability = CapabilityState::UNAVAILABLE;
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::VAAPI,
      {unavailableVaapi, Preparation(StartupDecodeOverride::SOFTWARE)});
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.requestRejection, RejectionReason::BACKEND_UNAVAILABLE);
}

TEST(TestVideoSelectionPolicy, ExplicitVulkanVideoWithOpenGlDoesNotFallBack)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::VULKAN,
      {Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::VAAPI)});
  EXPECT_TRUE(result.orderedProvisionalCandidates.empty());
  EXPECT_FALSE(result.requestCanBeSatisfied);
  EXPECT_EQ(result.requestRejection, RejectionReason::RENDERER_DECODER_INCOMPATIBLE);
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VAAPI).reason,
            RejectionReason::NOT_REQUESTED);
}

TEST(TestVideoSelectionPolicy, DuplicatePreparationEvidenceFailsClosed)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::VULKAN),
       Preparation(StartupDecodeOverride::SOFTWARE)});
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::SOFTWARE}));
  EXPECT_EQ(PreparationDecision(result, StartupDecodeOverride::VULKAN).reason,
            RejectionReason::DUPLICATE_CAPABILITY);
}

TEST(TestVideoSelectionPolicy, ProvisionalOrderIgnoresEvidenceRegistrationOrder)
{
  const auto run = [](std::vector<DecoderPreparationCapability> evidence)
  {
    auto session = std::make_unique<KODI::RENDERING::CGraphicsSessionAuthority>();
    EXPECT_EQ(session->Commit(RenderBackend::VULKAN, "wayland-vulkan"),
              KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
    return ResolveProvisionalDecoderAttemptOrder(*session, StartupDecodeOverride::AUTO, evidence)
        .orderedProvisionalCandidates;
  };
  const std::vector<DecoderPreparationCapability> facts{
      Preparation(StartupDecodeOverride::SOFTWARE), Preparation(StartupDecodeOverride::VAAPI),
      Preparation(StartupDecodeOverride::VULKAN)};
  EXPECT_EQ(run(facts),
            run(std::vector<DecoderPreparationCapability>(facts.rbegin(), facts.rend())));
}

TEST(TestVideoSelectionPolicy, PendingRendererPreferenceCannotChangeActiveSessionEligibility)
{
  KODI::RENDERING::CGraphicsSessionAuthority session;
  ASSERT_EQ(session.Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const StartupRendererOverride pendingPreference = StartupRendererOverride::VULKAN;
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      session, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::VULKAN), Preparation(StartupDecodeOverride::VAAPI),
       Preparation(StartupDecodeOverride::SOFTWARE)});
  static_cast<void>(pendingPreference);
  EXPECT_EQ(result.renderer, RenderBackend::OPENGL);
  EXPECT_EQ(result.orderedProvisionalCandidates,
            (std::vector<StartupDecodeOverride>{StartupDecodeOverride::VAAPI,
                                                StartupDecodeOverride::SOFTWARE}));
}

TEST(TestVideoSelectionPolicy, ProvisionalApiUsesCommittedSessionFromServiceBroker)
{
  if (CServiceBroker::GetGraphicsSessionAuthority())
    GTEST_SKIP() << "another application test owns the graphics-session service";
  auto session = std::make_shared<KODI::RENDERING::CGraphicsSessionAuthority>();
  ASSERT_EQ(session->Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  ASSERT_TRUE(CServiceBroker::RegisterGraphicsSessionAuthority(session));

  const auto owner = CServiceBroker::GetGraphicsSessionAuthority();
  ASSERT_EQ(owner, session);
  const auto result = ResolveProvisionalDecoderAttemptOrder(
      *owner, StartupDecodeOverride::AUTO,
      {Preparation(StartupDecodeOverride::SOFTWARE), Preparation(StartupDecodeOverride::VAAPI),
       Preparation(StartupDecodeOverride::VULKAN)});
  EXPECT_TRUE(result.IsCurrent(*owner));
  EXPECT_EQ(result.orderedProvisionalCandidates.front(), StartupDecodeOverride::VULKAN);

  session->Retire();
  CServiceBroker::UnregisterGraphicsSessionAuthority(session.get());
  EXPECT_FALSE(result.IsCurrent(*owner));
}

} // namespace
