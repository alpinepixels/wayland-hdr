/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <cstdint>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{

enum class TargetEvent
{
  FIND_FORMAT,
  CREATE_TEXTURE,
  DESTROY_TEXTURE,
};

struct TargetObservation
{
  std::vector<TargetEvent> events;
  bool formatAvailable{true};
  bool createSucceeds{true};
  pl_gpu createGpu{};
  pl_gpu destroyGpu{};
  pl_tex_params params{};
};

TargetObservation g_observation;
int g_log;
int g_gpu;
int g_format;
int g_textures[8];
size_t g_nextTexture;

pl_log FakeLog()
{
  return reinterpret_cast<pl_log>(&g_log);
}

pl_gpu FakeGpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}

pl_fmt FindFormat(pl_gpu gpu,
                  enum pl_fmt_type type,
                  int components,
                  int minDepth,
                  int hostBits,
                  enum pl_fmt_caps caps)
{
  g_observation.events.emplace_back(TargetEvent::FIND_FORMAT);
  EXPECT_EQ(gpu, FakeGpu());
  EXPECT_EQ(type, PL_FMT_FLOAT);
  EXPECT_EQ(components, 4);
  EXPECT_EQ(minDepth, 16);
  EXPECT_EQ(hostBits, 16);
  EXPECT_TRUE(caps & PL_FMT_CAP_RENDERABLE);
  EXPECT_TRUE(caps & PL_FMT_CAP_SAMPLEABLE);
  return g_observation.formatAvailable ? reinterpret_cast<pl_fmt>(&g_format) : nullptr;
}

pl_tex CreateTexture(pl_gpu gpu, const pl_tex_params* params)
{
  g_observation.events.emplace_back(TargetEvent::CREATE_TEXTURE);
  g_observation.createGpu = gpu;
  g_observation.params = *params;
  if (!g_observation.createSucceeds)
    return nullptr;
  return reinterpret_cast<pl_tex>(&g_textures[g_nextTexture++]);
}

void DestroyTexture(pl_gpu gpu, pl_tex* texture)
{
  g_observation.events.emplace_back(TargetEvent::DESTROY_TEXTURE);
  g_observation.destroyGpu = gpu;
  *texture = nullptr;
}

OpenGLLibplaceboRenderTargetApi Api()
{
  return {FindFormat, CreateTexture, DestroyTexture};
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 9)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot Backend(uint64_t generation = 9)
{
  return {FakeLog(),
          FakeGpu(),
          Context(generation),
          {false, false, true, 0},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

LibplaceboRenderTargetRequest Request(uint32_t width = 1280,
                                      uint32_t height = 720,
                                      uint64_t generation = 9)
{
  return {Context(generation), width, height, LibplaceboRenderTargetFormat::FLOAT_RGBA_16};
}

RendererWorkIdentity Work(uint64_t generation = 1)
{
  return {{0, 1}, PresentationResourceLease::Primary({0, 1}), generation};
}
VideoPictureIdentity Presentation()
{
  return {1, 2, 3};
}

class OpenGLLibplaceboRenderTargetTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_observation = {};
    g_nextTexture = 0;
  }
};

} // namespace

TEST_F(OpenGLLibplaceboRenderTargetTest, CandidatePublishesOneNeutralTextureWithProviderGeneration)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto result = provider.Create(Backend(), Request());

  ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_NE(result.target, nullptr);
  EXPECT_EQ(result.target->Descriptor().identity.executionContext, Context());
  EXPECT_EQ(result.target->Descriptor().identity.targetGeneration, 1U);
  EXPECT_EQ(result.target->Descriptor().format,
            LibplaceboRenderTargetFormat::FLOAT_RGBA_16);
  EXPECT_EQ(g_observation.events,
            std::vector<TargetEvent>({TargetEvent::FIND_FORMAT, TargetEvent::CREATE_TEXTURE}));
  EXPECT_EQ(g_observation.createGpu, FakeGpu());
  EXPECT_EQ(g_observation.params.w, 1280);
  EXPECT_EQ(g_observation.params.h, 720);
  EXPECT_TRUE(g_observation.params.sampleable);
  EXPECT_TRUE(g_observation.params.renderable);

  auto borrow = result.target->Borrow();
  ASSERT_TRUE(borrow);
  EXPECT_TRUE(borrow->View().IsStructurallyValid());
  EXPECT_EQ(borrow->View().descriptor.identity, result.target->Descriptor().identity);
  EXPECT_EQ(result.target->RequestRetirement(), LibplaceboRenderTargetStatus::PENDING_BORROW);
  borrow.reset();
  EXPECT_EQ(provider.Retire(*result.target, Backend()),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(g_observation.events.back(), TargetEvent::DESTROY_TEXTURE);
}

TEST_F(OpenGLLibplaceboRenderTargetTest,
       ReplacementUsesDistinctGenerationAndCandidateFailureKeepsPredecessor)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto predecessor = provider.Create(Backend(), Request());
  ASSERT_EQ(predecessor.status, LibplaceboRenderTargetStatus::SUCCESS);
  const auto predecessorIdentity = predecessor.target->Descriptor().identity;

  g_observation.createSucceeds = false;
  auto failed = provider.Create(Backend(), Request(1920, 1080));
  EXPECT_EQ(failed.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_EQ(failed.target, nullptr);
  EXPECT_EQ(predecessor.target->Lifecycle(), LibplaceboRenderTargetLifecycle::ACTIVE);
  EXPECT_TRUE(predecessor.target->Borrow());

  g_observation.createSucceeds = true;
  auto successor = provider.Create(Backend(), Request(1920, 1080));
  ASSERT_EQ(successor.status, LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_NE(successor.target->Descriptor().identity, predecessorIdentity);
  EXPECT_EQ(successor.target->Descriptor().identity.targetGeneration, 3U);

  ASSERT_EQ(predecessor.target->RequestRetirement(), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(predecessor.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(successor.target->RequestRetirement(), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(successor.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::SUCCESS);
}

TEST_F(OpenGLLibplaceboRenderTargetTest, UnsupportedFormatOrTextureFailurePublishesNoTarget)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto unsupportedStorage = provider.Create(
      Backend(), {Context(), 1280, 720, LibplaceboRenderTargetFormat::UNORM_RGBA_8});
  EXPECT_EQ(unsupportedStorage.status, LibplaceboRenderTargetStatus::UNSUPPORTED);
  EXPECT_EQ(unsupportedStorage.target, nullptr);
  EXPECT_TRUE(g_observation.events.empty());

  g_observation.formatAvailable = false;
  auto unsupported = provider.Create(Backend(), Request());
  EXPECT_EQ(unsupported.status, LibplaceboRenderTargetStatus::UNSUPPORTED);
  EXPECT_EQ(unsupported.target, nullptr);

  g_observation.formatAvailable = true;
  g_observation.createSucceeds = false;
  auto unavailable = provider.Create(Backend(), Request());
  EXPECT_EQ(unavailable.status, LibplaceboRenderTargetStatus::UNAVAILABLE);
  EXPECT_EQ(unavailable.target, nullptr);
}

TEST_F(OpenGLLibplaceboRenderTargetTest, BorrowAndOutstandingUseDeferExactRetirement)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto result = provider.Create(Backend(), Request());
  ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
  auto borrow = result.target->Borrow();
  ASSERT_TRUE(borrow);
  const auto work = Work();
  EXPECT_EQ(result.target->RegisterWork(work, Context()), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(result.target->RequestRetirement(), LibplaceboRenderTargetStatus::PENDING_BORROW);
  EXPECT_EQ(result.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::PENDING_BORROW);
  borrow.reset();
  EXPECT_EQ(result.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::PENDING_BORROW);
  EXPECT_EQ(result.target->ReconcileWork({Context(), work, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(result.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(result.target->Lifecycle(), LibplaceboRenderTargetLifecycle::TERMINAL);
}

TEST_F(OpenGLLibplaceboRenderTargetTest, RetainedPresentableContentIsDiscardedAtTargetRetirement)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto result = provider.Create(Backend(), Request());
  ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);

  const auto work = Work();
  const RenderTargetContentIdentity content{result.target->Descriptor().identity, work, 1};
  ASSERT_EQ(result.target->RegisterWork(work, content, Presentation(), Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->ReserveContent(content, Presentation(), Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->CommitContent(content, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->MarkContentSubmission(content, true, Context()),
            LibplaceboRenderTargetStatus::SUCCESS);

  const RendererPresentationUseIdentity use{Presentation(), work, content,
                                             result.target->Descriptor().identity, Context(), 1};
  ASSERT_EQ(result.target->ReservePresentationUse(use), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->SubmitPresentationUse(use, true),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_TRUE(result.target->CurrentContent());
  EXPECT_TRUE(result.target->CurrentContent()->IsPresentable());

  ASSERT_EQ(result.target->ReconcileWork({Context(), work, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->ReconcilePresentationUse(
                {Context(), use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(result.target->OutstandingUseCount(), 0U);

  EXPECT_EQ(result.target->RequestRetirement(), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_FALSE(result.target->CurrentContent());
  EXPECT_EQ(result.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::SUCCESS);
}

TEST_F(OpenGLLibplaceboRenderTargetTest, StaleContextNeverDestroysTextureThroughReplacementGpu)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  auto result = provider.Create(Backend(), Request());
  ASSERT_EQ(result.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(result.target->RequestRetirement(), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(result.target->Retire(Backend(10), DestroyTexture),
            LibplaceboRenderTargetStatus::STALE_CONTEXT);
  EXPECT_EQ(g_observation.events,
            std::vector<TargetEvent>({TargetEvent::FIND_FORMAT, TargetEvent::CREATE_TEXTURE}));
  EXPECT_EQ(result.target->Lifecycle(), LibplaceboRenderTargetLifecycle::RETIRING);
  EXPECT_EQ(result.target->Retire(Backend(), DestroyTexture),
            LibplaceboRenderTargetStatus::SUCCESS);
}

TEST_F(OpenGLLibplaceboRenderTargetTest, ContextMismatchRejectsBeforeAllocation)
{
  COpenGLLibplaceboRenderTargetProvider provider{Api()};
  const auto result = provider.Create(Backend(), Request(1280, 720, 10));
  EXPECT_EQ(result.status, LibplaceboRenderTargetStatus::STALE_CONTEXT);
  EXPECT_EQ(result.target, nullptr);
  EXPECT_TRUE(g_observation.events.empty());
}

static_assert(!std::is_copy_constructible_v<LibplaceboRenderTargetResource>);
static_assert(!std::is_copy_constructible_v<LibplaceboRenderTargetBorrow>);
