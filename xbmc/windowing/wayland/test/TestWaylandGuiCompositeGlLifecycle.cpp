/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"
#include "ServiceBroker.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
class CTestWaylandGuiCompositeGlLifecycleAccess
{
public:
  using WinSystem = CWinSystemWaylandEGLContextGL;

  static void ObserveDrawable(WinSystem& system,
                              const OpenGLContextLifetimeSnapshot& context,
                              CSizeInt extent,
                              bool replacement = false)
  {
    system.UpdateOpenGLRenderSurfaceLifetime(context, extent, replacement);
  }

  static void SetHooks(WinSystem& system, WinSystem::GuiCompositeBackendTestHooks hooks)
  {
    system.SetGuiCompositeBackendTestHooks(std::move(hooks));
  }

  static bool Prepare(WinSystem& system,
                      const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.PrepareModernGuiCandidate(request, CSizeInt{64, 64});
  }

  static bool PrepareAtSize(
      WinSystem& system,
      const KODI::VIDEO::GuiCompositePreparationRequest& request,
      CSizeInt size)
  {
    return system.PrepareModernGuiCandidate(request, size);
  }

  static bool Begin(WinSystem& system,
                    const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.BeginModernGuiComposite(request, false);
  }

  static bool BeginExecuted(WinSystem& system,
                            const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return system.BeginModernGuiComposite(request, true);
  }

  static void End(WinSystem& system) { system.EndModernGuiComposite(); }

  static GuiCompositeRenderDisposition BeginProduction(WinSystem& system)
  {
    return system.BeginGuiComposite(false);
  }

  static void SetModernRequest(WinSystem& system,
                               const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    std::scoped_lock lock(system.m_modernGuiPreparationMutex);
    system.m_modernGuiPreparation = request;
    system.m_guiCompositingRequested.store(
        request.contract.encoding != KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT,
        std::memory_order_release);
  }

  static std::optional<uint64_t> ActiveGeneration(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->identity.generation;
  }

  static std::optional<KODI::VIDEO::GuiSemanticState> SemanticState(const WinSystem& system)
  {
    return system.GetModernGuiSemanticState();
  }

  static std::optional<KODI::VIDEO::GuiContentValidity>
  ContentValidity(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->contentValidity;
  }

  static std::optional<KODI::VIDEO::GuiProducerCompletion>
  ProducerCompletion(const WinSystem& system)
  {
    if (!system.m_activeModernGuiResource)
      return std::nullopt;
    return system.m_activeModernGuiResource->producerCompletion;
  }

  static void ObserveRenderExecution(WinSystem& system, bool executed)
  {
    system.ObserveGuiRenderExecution(executed);
  }

  static void SetContent(WinSystem& system, KODI::VIDEO::GuiContentKind content)
  {
    ASSERT_TRUE(system.m_activeModernGuiResource);
    system.m_activeModernGuiResource->semantics.content = content;
  }

  static void SetGuiElementCount(WinSystem& system, unsigned int count)
  {
    system.m_GUIElementCount = count;
  }

  static std::optional<uint64_t> CandidateGeneration(const WinSystem& system)
  {
    if (!system.m_candidateModernGuiResource)
      return std::nullopt;
    return system.m_candidateModernGuiResource->identity.generation;
  }

  static bool ShouldProduceCandidate(
      const std::optional<KODI::VIDEO::GuiCompositeParticipantSnapshot>& participant,
      const KODI::VIDEO::GuiCompositePreparationRequest& request)
  {
    return WinSystem::ShouldProduceModernGuiCandidate(participant, request);
  }

  static void Synchronize(WinSystem& system) { system.SynchronizeModernGuiActivation(); }
  static void ContextDestroyed(WinSystem& system) { system.DestroyModernGuiResourcesForContext(); }
  static bool RetireForWindowShutdown(WinSystem& system)
  {
    return system.RetireGuiCompositeResourcesForWindowDestruction();
  }
  static void RequestOutputTeardown(WinSystem& system) { system.RequestModernGuiOutputTeardown(); }
  static void AdoptDirectGuiOutputContract(WinSystem& system)
  {
    system.AdoptDirectGuiOutputContract();
  }

  static void InitializeRecreatedDefaultFramebufferOpaque(WinSystem& system,
                                                           CSizeInt attachedBuffer,
                                                           bool hdr)
  {
    system.InitializeDefaultFramebufferOpaque(attachedBuffer, hdr);
  }

  static WinSystem::HdrSurfaceIsolationGeometry SurfaceIsolationGeometry(
      CSizeInt logicalSurface, CSizeInt attachedBuffer)
  {
    return WinSystem::GetHdrSurfaceIsolationGeometry(logicalSurface, attachedBuffer);
  }

  static void SetOpaqueDefaultFramebufferInitializationHook(
      WinSystem& system, std::function<void(CSizeInt)> hook)
  {
    system.m_guiCompositeBackendTestHooks->initializeOpaqueDefaultFramebuffer = std::move(hook);
  }

  static void SetPresentationHandoffHook(WinSystem& system, std::function<void(CSizeInt)> hook)
  {
    system.m_guiCompositeBackendTestHooks->establishDefaultFramebufferPresentationState =
        std::move(hook);
  }

  static void SetGuiTargetHooks(
      WinSystem& system,
      std::function<bool(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)> begin,
      std::function<void(const KODI::VIDEO::GuiCompositeResourceIdentity&, CSizeInt)> clear)
  {
    system.m_guiCompositeBackendTestHooks->beginGuiTarget = std::move(begin);
    system.m_guiCompositeBackendTestHooks->clearGuiTarget = std::move(clear);
  }

  template<typename Capture, typename Restore>
  static void SetGuiRenderPassStateHooks(WinSystem& system,
                                         Capture capture,
                                         Restore restore)
  {
    system.m_guiCompositeBackendTestHooks->captureGuiRenderPassState = std::move(capture);
    system.m_guiCompositeBackendTestHooks->restoreGuiRenderPassState = std::move(restore);
  }

  static void SetInvocationGlApi(WinSystem& system, WaylandGuiCompositeGlApi api)
  {
    system.m_guiCompositeBackendTestHooks->invocationGlApi = std::move(api);
  }

  static bool CapturePassState(WinSystem& system)
  {
    return system.CaptureGuiRenderPassGlState();
  }

  static bool HasPassState(const WinSystem& system)
  {
    return system.m_guiRenderPassGlState.has_value();
  }

  static auto MakePassState(bool scissorEnabled)
  {
    WinSystem::GuiRenderPassGlStateSnapshot state;
    (void)scissorEnabled;
    state.clearColor[0] = 0.13F;
    state.clearColor[1] = 0.27F;
    state.clearColor[2] = 0.41F;
    state.clearColor[3] = 0.59F;
    state.colorWriteMask[0] = GL_FALSE;
    state.colorWriteMask[1] = GL_TRUE;
    state.colorWriteMask[2] = GL_FALSE;
    state.colorWriteMask[3] = GL_TRUE;
    state.viewport[0] = 7;
    state.viewport[1] = 11;
    state.viewport[2] = 1920;
    state.viewport[3] = 1080;
    state.scissorEnabled = scissorEnabled ? GL_TRUE : GL_FALSE;
    state.scissorBox[0] = 13;
    state.scissorBox[1] = 17;
    state.scissorBox[2] = 1800;
    state.scissorBox[3] = 1000;
    return state;
  }

  static WinSystem::GuiCompositeGlCandidateBuildResult Failure(
      WinSystem::GuiCompositeGlCandidateBuildResult::Status status, int& cleanupCount)
  {
    auto resource = std::make_unique<WinSystem::GuiCompositeGlResource>();
    resource->cleanupObserver = [&cleanupCount] { ++cleanupCount; };
    return {status, std::move(resource)};
  }

  static WinSystem::GuiCompositeGlCandidateBuildResult Ready(int& cleanupCount)
  {
    auto resource = std::make_unique<WinSystem::GuiCompositeGlResource>();
    resource->cleanupObserver = [&cleanupCount] { ++cleanupCount; };
    return {WinSystem::GuiCompositeGlCandidateBuildResult::Status::READY, std::move(resource)};
  }

  static void SetShaderFailureBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Failure(WinSystem::GuiCompositeGlCandidateBuildResult::Status::SHADER_FAILED, cleanupCount); };
  }

  static void SetFboFailureBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Failure(WinSystem::GuiCompositeGlCandidateBuildResult::Status::FBO_FAILED, cleanupCount); };
  }

  static void SetReadyBuild(WinSystem& system, int& cleanupCount)
  {
    system.m_guiCompositeBackendTestHooks->build = [&cleanupCount](const auto&, CSizeInt)
    { return Ready(cleanupCount); };
  }

  static void SetReadyBuildAndCaptureSize(WinSystem& system,
                                          int& cleanupCount,
                                          std::optional<CSizeInt>& requestedSize)
  {
    system.m_guiCompositeBackendTestHooks->build =
        [&cleanupCount, &requestedSize](const auto&, CSizeInt size)
        {
          requestedSize = size;
          return Ready(cleanupCount);
        };
  }
};
} // namespace KODI::WINDOWING::WAYLAND

namespace
{
using namespace KODI::VIDEO;
using KODI::WINDOWING::WAYLAND::CTestWaylandGuiCompositeGlLifecycleAccess;
using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;
using KODI::WINDOWING::WAYLAND::CWaylandGuiCompositeInvocationStateGuard;
using KODI::WINDOWING::WAYLAND::WaylandGuiCompositeGlApi;

OutputPresentationAuthorization Authorization(uint64_t sequence)
{
  return {OutputAuthorizationOwner::PRESENTATION, {1, sequence, 1}, {2, sequence}, 3, 4, 5,
          std::nullopt};
}

GuiCompositePreparationRequest Request(uint64_t sequence, float referenceWhiteNits = 203.0F)
{
  OutputEnvironmentSnapshot environment;
  environment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = referenceWhiteNits;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = 4;
  environment.settingsGeneration = 5;
  return {Authorization(sequence), environment,
          {GuiCompositeEncoding::SDR_IN_PQ, referenceWhiteNits, OutputColorRange::FULL}};
}

struct Fixture
{
  CWinSystemWaylandEGLContextGL system;
  GuiCompositeParticipant participant;
  int cleanupCount{0};
  int readyCount{0};
  int failureCount{0};

  Fixture()
  {
    CTestWaylandGuiCompositeGlLifecycleAccess::SetHooks(
        system,
        {.build = {},
         .report = [this](const auto& request, GuiCompositeBackendPreparationResult result,
                          std::optional<GuiCompositeResourceIdentity> resource)
         {
           if (result == GuiCompositeBackendPreparationResult::READY)
             ++readyCount;
           else
             ++failureCount;
           return participant.ReportPreparation(request, result, resource);
         },
         .snapshot = [this] { return std::optional{participant.GetSnapshot()}; },
         .complete = [this](const auto& resource, auto completion)
         { return participant.CompleteRetirement(resource, completion); },
         .markUnavailable = [this](const auto& resource)
         { return participant.MarkActivePhysicalUnavailable(resource); },
         .revoke = [this](const auto& candidate) { return participant.RevokeCandidate(candidate); },
         .initializeOpaqueDefaultFramebuffer = {},
         .establishDefaultFramebufferPresentationState = {},
         .beginGuiTarget = {},
         .clearGuiTarget = {},
         .captureGuiRenderPassState = {},
         .restoreGuiRenderPassState = {},
         .invocationGlApi = {}});
  }
};

struct FakeInvocationGl
{
  GLint program{17};
  GLuint vertexArray{23};
  GLuint arrayBuffer{31};
  GLenum activeTexture{GL_TEXTURE3};
  GLuint texture0{41};
  GLenum blendSrcRgb{GL_ONE};
  GLenum blendDstRgb{GL_ZERO};
  GLenum blendSrcAlpha{GL_ONE_MINUS_DST_ALPHA};
  GLenum blendDstAlpha{GL_DST_ALPHA};
  bool blendEnabled{false};
  std::array<GLint, 4> viewport{7, 11, 1920, 1080};
  bool scissorEnabled{true};
  std::array<GLint, 4> scissorBox{13, 17, 1800, 1000};
  GLuint generatedVertexArray{91};
  bool failVertexArrayGeneration{false};
  bool deletedPrivateVertexArray{false};

  WaylandGuiCompositeGlApi Api()
  {
    WaylandGuiCompositeGlApi api;
    api.getInteger = [this](GLenum name, GLint* value)
    {
      switch (name)
      {
        case GL_CURRENT_PROGRAM:
          *value = program;
          break;
        case GL_VERTEX_ARRAY_BINDING:
          *value = static_cast<GLint>(vertexArray);
          break;
        case GL_ARRAY_BUFFER_BINDING:
          *value = static_cast<GLint>(arrayBuffer);
          break;
        case GL_ACTIVE_TEXTURE:
          *value = static_cast<GLint>(activeTexture);
          break;
        case GL_TEXTURE_BINDING_2D:
          *value = static_cast<GLint>(texture0);
          break;
        case GL_BLEND_SRC_RGB:
          *value = static_cast<GLint>(blendSrcRgb);
          break;
        case GL_BLEND_DST_RGB:
          *value = static_cast<GLint>(blendDstRgb);
          break;
        case GL_BLEND_SRC_ALPHA:
          *value = static_cast<GLint>(blendSrcAlpha);
          break;
        case GL_BLEND_DST_ALPHA:
          *value = static_cast<GLint>(blendDstAlpha);
          break;
        case GL_VIEWPORT:
          std::copy(viewport.begin(), viewport.end(), value);
          break;
        case GL_SCISSOR_BOX:
          std::copy(scissorBox.begin(), scissorBox.end(), value);
          break;
        default:
          *value = 0;
          break;
      }
    };
    api.isEnabled = [this](GLenum capability)
    { return capability == GL_BLEND ? blendEnabled : scissorEnabled; };
    api.activeTexture = [this](GLenum texture) { activeTexture = texture; };
    api.genVertexArrays = [this](GLsizei, GLuint* arrays)
    { *arrays = failVertexArrayGeneration ? 0 : generatedVertexArray; };
    api.bindVertexArray = [this](GLuint array) { vertexArray = array; };
    api.useProgram = [this](GLuint value) { program = static_cast<GLint>(value); };
    api.bindBuffer = [this](GLenum, GLuint value) { arrayBuffer = value; };
    api.bindTexture = [this](GLenum, GLuint value) { texture0 = value; };
    api.blendFuncSeparate = [this](GLenum srcRgb, GLenum dstRgb, GLenum srcAlpha,
                                   GLenum dstAlpha)
    {
      blendSrcRgb = srcRgb;
      blendDstRgb = dstRgb;
      blendSrcAlpha = srcAlpha;
      blendDstAlpha = dstAlpha;
    };
    api.enable = [this](GLenum capability)
    {
      if (capability == GL_BLEND)
        blendEnabled = true;
      else if (capability == GL_SCISSOR_TEST)
        scissorEnabled = true;
    };
    api.disable = [this](GLenum capability)
    {
      if (capability == GL_BLEND)
        blendEnabled = false;
      else if (capability == GL_SCISSOR_TEST)
        scissorEnabled = false;
    };
    api.scissor = [this](GLint x, GLint y, GLsizei width, GLsizei height)
    { scissorBox = {x, y, width, height}; };
    api.viewport = [this](GLint x, GLint y, GLsizei width, GLsizei height)
    { viewport = {x, y, width, height}; };
    api.deleteVertexArrays = [this](GLsizei, const GLuint* arrays)
    { deletedPrivateVertexArray = *arrays == generatedVertexArray; };
    return api;
  }
};

void ExpectInvocationStateEqual(const FakeInvocationGl& actual, const FakeInvocationGl& expected)
{
  EXPECT_EQ(actual.program, expected.program);
  EXPECT_EQ(actual.vertexArray, expected.vertexArray);
  EXPECT_EQ(actual.arrayBuffer, expected.arrayBuffer);
  EXPECT_EQ(actual.activeTexture, expected.activeTexture);
  EXPECT_EQ(actual.texture0, expected.texture0);
  EXPECT_EQ(actual.blendSrcRgb, expected.blendSrcRgb);
  EXPECT_EQ(actual.blendDstRgb, expected.blendDstRgb);
  EXPECT_EQ(actual.blendSrcAlpha, expected.blendSrcAlpha);
  EXPECT_EQ(actual.blendDstAlpha, expected.blendDstAlpha);
  EXPECT_EQ(actual.blendEnabled, expected.blendEnabled);
  EXPECT_EQ(actual.viewport, expected.viewport);
  EXPECT_EQ(actual.scissorEnabled, expected.scissorEnabled);
  EXPECT_EQ(actual.scissorBox, expected.scissorBox);
}

void Activate(Fixture& fixture,
              const GuiCompositePreparationRequest& request,
              CSizeInt size = CSizeInt{64, 64})
{
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(
      CTestWaylandGuiCompositeGlLifecycleAccess::PrepareAtSize(fixture.system, request, size));
  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, request.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);
}

class CGeometryPublicationWindowSystem : public CWinSystemWaylandEGLContextGL
{
public:
  bool UseLimitedColor() override { return false; }
};

PresentationTargetIdentity FocusTestPqIdentity()
{
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020, OutputColorTransfer::PQ,
      OutputColorRange::FULL, OutputEncoding::PQ_BT2020};
  return *BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{1},
      KODI::WINDOWING::PresentationDrawableGeneration{2}, projection,
      *BuildPresentationTargetFormatAlphaRequirements(projection));
}

TEST(TestWaylandGuiCompositeGlLifecycle, SelectionTimingAdvancesWithoutSwap)
{
  CGeometryPublicationWindowSystem system;
  CWinSystemBase& windowSystem = system;
  // Sample the actual virtual timing API used by RenderManager. No EGL context,
  // presentation, or Wayland message pump is needed to choose a successor picture.
  const auto start = std::chrono::steady_clock::now();
  const auto before = windowSystem.GetFrameSelectionTiming();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto after = windowSystem.GetFrameSelectionTiming();
  const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
          .count();

  // Model the RenderManager expression with unchanged display latency and an
  // advancing media clock. A 24 fps successor must become due even without a swap.
  constexpr double mediaMs = 6600.0;
  constexpr double displayLatencyMs = 10.0;
  const double selectedBefore = mediaMs + displayLatencyMs -
                                static_cast<double>(before.adjustmentMs);
  const double selectedAfter = mediaMs + elapsedMs + displayLatencyMs -
                               static_cast<double>(after.adjustmentMs);
  EXPECT_FLOAT_EQ(before.adjustmentMs, 0.0f);
  EXPECT_FLOAT_EQ(after.adjustmentMs, 0.0f);
  EXPECT_FALSE(before.anchored);
  EXPECT_FALSE(after.anchored);
  EXPECT_EQ(before.refreshNs, 0);
  EXPECT_EQ(after.refreshNs, 0);
  EXPECT_NEAR(selectedAfter - selectedBefore, elapsedMs, 0.001);
  EXPECT_GT(selectedAfter - selectedBefore, 1000.0 / 24.0);
}

TEST(TestWaylandGuiCompositeGlLifecycle, FocusConfigurePreservesDrawableLifetime)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CGeometryPublicationWindowSystem system;
  const OpenGLContextLifetimeSnapshot context{1, OpenGLContextLifetimeState::CURRENT};
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, context, {3840, 2160}, true);
  const auto first = system.GetOpenGLRenderSurfaceLifetimeSnapshot();
  ASSERT_TRUE(first.IsCurrent());
  for (int i = 0; i < 2; ++i)
  {
    CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, context, {3840, 2160});
    EXPECT_EQ(system.GetOpenGLRenderSurfaceLifetimeSnapshot().surfaceGeneration,
              first.surfaceGeneration);
  }
}

TEST(TestWaylandGuiCompositeGlLifecycle, DrawableResizeAndReplacementAdvanceLifetime)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CGeometryPublicationWindowSystem system;
  const OpenGLContextLifetimeSnapshot context{1, OpenGLContextLifetimeState::CURRENT};
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, context, {3840, 2160}, true);
  const auto first = system.GetOpenGLRenderSurfaceLifetimeSnapshot();
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, context, {1920, 1080});
  const auto resized = system.GetOpenGLRenderSurfaceLifetimeSnapshot();
  EXPECT_GT(resized.surfaceGeneration, first.surfaceGeneration);
  EXPECT_EQ(resized.pixelWidth, 1920U);
  EXPECT_EQ(resized.pixelHeight, 1080U);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, context, {1920, 1080}, true);
  const auto replaced = system.GetOpenGLRenderSurfaceLifetimeSnapshot();
  EXPECT_GT(replaced.surfaceGeneration, resized.surfaceGeneration);
  const OpenGLContextLifetimeSnapshot next{2, OpenGLContextLifetimeState::CURRENT};
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, next, {1920, 1080});
  const auto recreated = system.GetOpenGLRenderSurfaceLifetimeSnapshot();
  EXPECT_GT(recreated.surfaceGeneration, replaced.surfaceGeneration);
  EXPECT_EQ(recreated.contextGeneration, 2U);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, {}, {1920, 1080});
  EXPECT_FALSE(system.GetOpenGLRenderSurfaceLifetimeSnapshot().IsCurrent());
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveDrawable(system, next, {1920, 1080});
  EXPECT_GT(system.GetOpenGLRenderSurfaceLifetimeSnapshot().surfaceGeneration,
            recreated.surfaceGeneration);
}

TEST(TestWaylandGuiCompositeGlLifecycle, FocusConfigurePreservesActivePqTarget)
{
  CGeometryPublicationWindowSystem system;
  auto& authority = system.GetPresentationTargetAuthority();
  const auto identity = FocusTestPqIdentity();
  ASSERT_EQ(authority.PublishSemanticTarget(identity), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto before = authority.Snapshot();
  ASSERT_TRUE(before.active);
  for (int i = 0; i < 2; ++i)
  {
    EXPECT_EQ(system.PublishGuiPresentationTarget(identity.surface, identity.drawable),
              PresentationTargetCoordinatorResult::ACCEPTED);
    const auto after = authority.Snapshot();
    ASSERT_TRUE(after.active);
    EXPECT_EQ(after.active->generation, before.active->generation);
    EXPECT_EQ(after.active->identity, identity);
    EXPECT_TRUE(after.active->AdmitsNewUse());
    EXPECT_FALSE(after.retiring);
    EXPECT_FALSE(after.preparing);
  }
}

TEST(TestWaylandGuiCompositeGlLifecycle, FocusConfigurePreservesPreparingPqTarget)
{
  CGeometryPublicationWindowSystem system;
  auto& authority = system.GetPresentationTargetAuthority();
  const auto identity = FocusTestPqIdentity();
  const auto preparing = authority.BeginPreparing(identity);
  ASSERT_TRUE(preparing);
  EXPECT_EQ(system.PublishGuiPresentationTarget(identity.surface, identity.drawable),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto after = authority.Snapshot();
  EXPECT_FALSE(after.active);
  ASSERT_TRUE(after.preparing);
  EXPECT_EQ(after.preparing->generation, *preparing);
  EXPECT_EQ(after.preparing->identity, identity);
  EXPECT_FALSE(after.retiring);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ChangedDrawableStillPublishesCompatibilitySuccessor)
{
  CGeometryPublicationWindowSystem system;
  auto& authority = system.GetPresentationTargetAuthority();
  const auto identity = FocusTestPqIdentity();
  ASSERT_EQ(authority.PublishSemanticTarget(identity), PresentationTargetCoordinatorResult::ACCEPTED);
  const auto active = authority.Snapshot().active;
  ASSERT_TRUE(active);
  const KODI::WINDOWING::PresentationDrawableGeneration next{3};
  EXPECT_EQ(system.PublishGuiPresentationTarget(identity.surface, next),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto after = authority.Snapshot();
  ASSERT_TRUE(after.active);
  EXPECT_EQ(after.active->identity.drawable, next);
  EXPECT_NE(after.active->generation, active->generation);
  ASSERT_TRUE(after.retiring);
  EXPECT_EQ(after.retiring->generation, active->generation);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     SemanticStateFollowsActiveResourceAndObservesIndependentFrameFacts)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);

  auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->composition, GuiCompositionRequirement::REQUIRED);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetContent(fixture.system,
                                                         GuiContentKind::VALID);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 0);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_TRUE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_TRUE(semantics->renderExecution.executed);
  EXPECT_EQ(semantics->content, GuiContentKind::VALID);
}

TEST(TestWaylandGuiCompositeGlLifecycle, CompositeUsesCanonicalSourceOverBlendFactors)
{
  const auto factors =
      KODI::WINDOWING::WAYLAND::GetWaylandGuiCompositeBlendFactors();
  EXPECT_EQ(factors.sourceRgb, GL_SRC_ALPHA);
  EXPECT_EQ(factors.destinationRgb, GL_ONE_MINUS_SRC_ALPHA);
  EXPECT_EQ(factors.sourceAlpha, GL_ONE);
  EXPECT_EQ(factors.destinationAlpha, GL_ONE_MINUS_SRC_ALPHA);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     ExecutedModernPassClearsBeforeTraversalAndPublishesFullValidityAtEnd)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);

  std::vector<int> sequence;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system,
      [&sequence](const auto&, CSizeInt)
      {
        sequence.push_back(1);
        return true;
      },
      [&sequence](const auto&, CSizeInt) { sequence.push_back(2); });
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  EXPECT_EQ(sequence, std::vector<int>({1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  EXPECT_EQ(sequence, std::vector<int>({1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  EXPECT_EQ(sequence, std::vector<int>({1, 2, 1, 2}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));

  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  const auto validity = CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system);
  ASSERT_TRUE(validity);
  const auto activeGeneration =
      CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(activeGeneration);
  EXPECT_EQ(validity->resource.generation, *activeGeneration);
  EXPECT_EQ(validity->content, GuiContentKind::VALID);
  ASSERT_EQ(validity->validRegion.rectangles.size(), 1U);
  EXPECT_EQ(validity->validRegion.rectangles.front(), (CRectInt{0, 0, 64, 64}));
  const auto completion = CTestWaylandGuiCompositeGlLifecycleAccess::ProducerCompletion(fixture.system);
  ASSERT_TRUE(completion);
  EXPECT_TRUE(completion->completed);
  EXPECT_EQ(completion->resource.generation, *activeGeneration);
}

TEST(TestWaylandGuiCompositeGlLifecycle, RenderPassRestoresExactCapturedState)
{
  for (const bool scissorEnabled : {false, true})
  {
    Fixture fixture;
    const auto request = Request(scissorEnabled ? 10 : 11);
    Activate(fixture, request);

    auto entry = CTestWaylandGuiCompositeGlLifecycleAccess::MakePassState(scissorEnabled);

    std::optional<decltype(entry)> restored;
    CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiRenderPassStateHooks(
        fixture.system, [&entry] { return entry; },
        [&restored](const auto& state) { restored = state; });
    CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
        fixture.system, [](const auto&, CSizeInt) { return true; },
        [](const auto&, CSizeInt) {});

    ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
    CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
    ASSERT_TRUE(restored);
    EXPECT_EQ(std::memcmp(restored->clearColor, entry.clearColor, sizeof(entry.clearColor)), 0);
    EXPECT_EQ(std::memcmp(restored->colorWriteMask, entry.colorWriteMask,
                          sizeof(entry.colorWriteMask)), 0);
    EXPECT_EQ(std::memcmp(restored->viewport, entry.viewport, sizeof(entry.viewport)), 0);
    EXPECT_EQ(restored->scissorEnabled, entry.scissorEnabled);
    EXPECT_EQ(std::memcmp(restored->scissorBox, entry.scissorBox,
                          sizeof(entry.scissorBox)), 0);
  }
}

TEST(TestWaylandGuiCompositeGlLifecycle, SuccessfulPassEstablishesExactPhysicalPresentationHandoff)
{
  Fixture fixture;
  const auto request = Request(22);
  Activate(fixture, request);
  auto entry = CTestWaylandGuiCompositeGlLifecycleAccess::MakePassState(true);
  std::optional<CSizeInt> handoffExtent;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiRenderPassStateHooks(
      fixture.system, [&entry] { return entry; }, [](const auto&) {});
  CTestWaylandGuiCompositeGlLifecycleAccess::SetPresentationHandoffHook(
      fixture.system, [&handoffExtent](CSizeInt extent) { handoffExtent = extent; });
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system, [](const auto&, CSizeInt) { return true; },
      [](const auto&, CSizeInt) {});

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  ASSERT_TRUE(handoffExtent);
  EXPECT_EQ(*handoffExtent, (CSizeInt{64, 64}));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::HasPassState(fixture.system));
}

TEST(TestWaylandGuiCompositeGlLifecycle, RenderPassSnapshotIsDiscardedAtContextRetirement)
{
  Fixture fixture;
  const auto request = Request(20);
  Activate(fixture, request);
  auto entry = CTestWaylandGuiCompositeGlLifecycleAccess::MakePassState(true);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiRenderPassStateHooks(
      fixture.system, [&entry] { return entry; }, [](const auto&) {});
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system, [](const auto&, CSizeInt) { return true; },
      [](const auto&, CSizeInt) {});

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::HasPassState(fixture.system));
  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::HasPassState(fixture.system));
}

TEST(TestWaylandGuiCompositeGlLifecycle, DuplicateRenderPassCaptureFailsWithoutOverwritingEntry)
{
  Fixture fixture;
  const auto request = Request(21);
  Activate(fixture, request);
  auto entry = CTestWaylandGuiCompositeGlLifecycleAccess::MakePassState(false);
  int captureCount = 0;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiRenderPassStateHooks(
      fixture.system,
      [&entry, &captureCount]
      {
        ++captureCount;
        return entry;
      },
      [](const auto&) {});
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system, [](const auto&, CSizeInt) { return true; },
      [](const auto&, CSizeInt) {});

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::HasPassState(fixture.system));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  EXPECT_EQ(captureCount, 1);
  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::HasPassState(fixture.system));
  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
}

TEST(TestWaylandGuiCompositeGlLifecycle, InvocationGuardRestoresExactStateAndPrivateVao)
{
  for (const bool scissorEnabled : {false, true})
  {
    for (const bool blendEnabled : {false, true})
    {
      FakeInvocationGl fake;
      fake.scissorEnabled = scissorEnabled;
      fake.blendEnabled = blendEnabled;
      const auto expected = fake;
      auto api = fake.Api();
      {
        CWaylandGuiCompositeInvocationStateGuard guard(api);
        ASSERT_TRUE(guard.IsValid());
        EXPECT_EQ(fake.vertexArray, fake.generatedVertexArray);

        fake.program = 101;
        fake.vertexArray = 202;
        fake.arrayBuffer = 303;
        fake.activeTexture = GL_TEXTURE7;
        fake.texture0 = 404;
        fake.blendSrcRgb = GL_SRC_ALPHA;
        fake.blendDstRgb = GL_ONE_MINUS_SRC_ALPHA;
        fake.blendSrcAlpha = GL_ONE;
        fake.blendDstAlpha = GL_ZERO;
        fake.blendEnabled = !blendEnabled;
        fake.viewport = {1, 2, 3, 4};
        fake.scissorEnabled = !scissorEnabled;
        fake.scissorBox = {5, 6, 7, 8};
      }
      ExpectInvocationStateEqual(fake, expected);
      EXPECT_TRUE(fake.deletedPrivateVertexArray);
    }
  }
}

TEST(TestWaylandGuiCompositeGlLifecycle, InvocationGuardRestoresStateOnEarlyReturn)
{
  FakeInvocationGl fake;
  const auto expected = fake;
  auto api = fake.Api();
  const auto containedEarlyReturn = [&]
  {
    CWaylandGuiCompositeInvocationStateGuard guard(api);
    ASSERT_TRUE(guard.IsValid());
    fake.program = 909;
    fake.activeTexture = GL_TEXTURE6;
    fake.scissorEnabled = false;
    return;
  };
  containedEarlyReturn();
  ExpectInvocationStateEqual(fake, expected);
}

TEST(TestWaylandGuiCompositeGlLifecycle, InvocationGuardFailureRestoresConstructionState)
{
  FakeInvocationGl fake;
  fake.failVertexArrayGeneration = true;
  const auto expected = fake;
  auto api = fake.Api();
  {
    CWaylandGuiCompositeInvocationStateGuard guard(api);
    EXPECT_FALSE(guard.IsValid());
  }
  ExpectInvocationStateEqual(fake, expected);
  EXPECT_FALSE(fake.deletedPrivateVertexArray);
}

TEST(TestWaylandGuiCompositeGlLifecycle, InvocationGuardRepeatedUseDoesNotLeakState)
{
  FakeInvocationGl fake;
  auto api = fake.Api();
  const auto first = fake;
  {
    CWaylandGuiCompositeInvocationStateGuard guard(api);
    ASSERT_TRUE(guard.IsValid());
    fake.program = 1001;
    fake.vertexArray = 1002;
  }
  ExpectInvocationStateEqual(fake, first);

  fake.program = 2001;
  fake.vertexArray = 2002;
  const auto second = fake;
  {
    CWaylandGuiCompositeInvocationStateGuard guard(api);
    ASSERT_TRUE(guard.IsValid());
    fake.program = 3001;
    fake.vertexArray = 3002;
  }
  ExpectInvocationStateEqual(fake, second);
}

TEST(TestWaylandGuiCompositeGlLifecycle, FullValidityRetainsOddPhysicalBackingExtent)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request, {3840, 2161});

  std::optional<CSizeInt> clearedExtent;
  std::optional<CSizeInt> handoffExtent;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiTargetHooks(
      fixture.system,
      [](const auto&, CSizeInt) { return true; },
      [&clearedExtent](const auto&, CSizeInt extent) { clearedExtent = extent; });
  CTestWaylandGuiCompositeGlLifecycleAccess::SetPresentationHandoffHook(
      fixture.system, [&handoffExtent](CSizeInt extent) { handoffExtent = extent; });

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::BeginExecuted(fixture.system, request));
  ASSERT_TRUE(clearedExtent);
  EXPECT_EQ(*clearedExtent, (CSizeInt{3840, 2161}));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetGuiElementCount(fixture.system, 1);
  CTestWaylandGuiCompositeGlLifecycleAccess::ObserveRenderExecution(fixture.system, true);
  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  ASSERT_TRUE(handoffExtent);
  EXPECT_EQ(*handoffExtent, (CSizeInt{3840, 2161}));

  const auto validity = CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system);
  ASSERT_TRUE(validity);
  ASSERT_EQ(validity->validRegion.rectangles.size(), 1U);
  EXPECT_EQ(validity->validRegion.rectangles.front(), (CRectInt{0, 0, 3840, 2161}));
}

TEST(TestWaylandGuiCompositeGlLifecycle, TransparentGuiStillEstablishesPresentationHandoff)
{
  Fixture fixture;
  const auto request = Request(23);
  Activate(fixture, request, {3840, 2161});
  CTestWaylandGuiCompositeGlLifecycleAccess::SetContent(
      fixture.system, GuiContentKind::TRANSPARENT);
  std::optional<CSizeInt> handoffExtent;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetPresentationHandoffHook(
      fixture.system, [&handoffExtent](CSizeInt extent) { handoffExtent = extent; });

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  ASSERT_TRUE(handoffExtent);
  EXPECT_EQ(*handoffExtent, (CSizeInt{3840, 2161}));
}

TEST(TestWaylandGuiCompositeGlLifecycle, GuiSkippedStillEstablishesPresentationHandoff)
{
  Fixture fixture;
  const auto request = Request(24);
  Activate(fixture, request, {3840, 2161});
  std::optional<CSizeInt> handoffExtent;
  CTestWaylandGuiCompositeGlLifecycleAccess::SetPresentationHandoffHook(
      fixture.system, [&handoffExtent](CSizeInt extent) { handoffExtent = extent; });

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  CTestWaylandGuiCompositeGlLifecycleAccess::End(fixture.system);
  ASSERT_TRUE(handoffExtent);
  EXPECT_EQ(*handoffExtent, (CSizeInt{3840, 2161}));
}

TEST(TestWaylandGuiCompositeGlLifecycle, NewActiveResourceStartsWithUndefinedContent)
{
  Fixture fixture;
  const auto first = Request(1);
  Activate(fixture, first);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetContent(fixture.system,
                                                         GuiContentKind::VALID);

  const auto successor = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(successor), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, successor));
  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, successor.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, successor.authorization),
            GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);

  const auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->content, GuiContentKind::UNDEFINED);
  EXPECT_FALSE(semantics->renderExecution.executed);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ContentValidity(fixture.system));
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     OutputTeardownClearsRetiringModernAuthorityBeforeIdleDirectRendering)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));

  // This is the same common-authority state produced by surface replacement:
  // the old HDR GUI contract is no longer active but has an exact physical
  // retirement obligation.
  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);
  CTestWaylandGuiCompositeGlLifecycleAccess::AdoptDirectGuiOutputContract(fixture.system);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::DIRECT);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::ABSENT);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     WindowShutdownCompletesExactRetirementBeforeOwnerAdmissionCloses)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  const auto identity = CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(identity);

  // This is the exact common transition performed by the shutdown close
  // boundary before the current-context hook runs.
  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::RetireForWindowShutdown(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_EQ(snapshot.state, GuiCompositeParticipantState::ABSENT);
  EXPECT_TRUE(snapshot.retiring.empty());
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     WindowShutdownRetainsTheExactRetiringIdentityUntilItsCompletionArrives)
{
  Fixture fixture;
  const auto request = Request(1);
  Activate(fixture, request);
  const auto identity = CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system);
  ASSERT_TRUE(identity);

  fixture.participant.RevokeAll();
  ASSERT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);
  // Hold the exact completion as a deterministic shutdown barrier. The local
  // GL bundle may be deleted, but common retirement remains live until its
  // matching identity is completed.
  CTestWaylandGuiCompositeGlLifecycleAccess::SetHooks(
      fixture.system,
      {.build = {},
       .report = {},
       .snapshot = {},
       .complete = [](const auto&, auto) { return GuiCompositeParticipantStatus::RETIRING; },
       .markUnavailable = {},
       .revoke = {},
       .initializeOpaqueDefaultFramebuffer = {},
       .establishDefaultFramebufferPresentationState = {},
       .beginGuiTarget = {},
       .clearGuiTarget = {},
       .captureGuiRenderPassState = {},
       .restoreGuiRenderPassState = {},
       .invocationGlApi = {}});

  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::RetireForWindowShutdown(fixture.system));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::RETIRING);
  ASSERT_EQ(fixture.participant.GetSnapshot().retiring.size(), 1U);
  EXPECT_EQ(fixture.participant.GetSnapshot().retiring.front().candidate.resource.generation,
            *identity);

  EXPECT_EQ(fixture.participant.CompleteRetirement(GuiCompositeResourceIdentity{*identity + 1},
                                                    GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
  EXPECT_EQ(fixture.participant.CompleteRetirement(GuiCompositeResourceIdentity{*identity},
                                                    GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::COMPLETE);
  EXPECT_EQ(fixture.participant.GetSnapshot().state, GuiCompositeParticipantState::ABSENT);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ShaderFailureReportsTypedFailureWithoutIdentity)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetShaderFailureBuild(fixture.system,
                                                                    fixture.cleanupCount);

  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.failureCount, 1);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.active);
  EXPECT_TRUE(snapshot.retiring.empty());
}

TEST(TestWaylandGuiCompositeGlLifecycle, FboFailureCleansPartialCandidateWithoutIdentity)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetFboFailureBuild(fixture.system,
                                                                 fixture.cleanupCount);

  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.failureCount, 1);
  EXPECT_FALSE(fixture.participant.GetSnapshot().ready);
}

TEST(TestWaylandGuiCompositeGlLifecycle, BackendCandidateFailuresPreserveTheActiveLkg)
{
  Fixture fixture;
  const auto a = Request(1);
  Activate(fixture, a);
  ASSERT_TRUE(fixture.participant.GetSnapshot().active);
  EXPECT_EQ(fixture.participant.GetSnapshot().active->resource.generation, 1U);

  const auto shaderFailure = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(shaderFailure), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetShaderFailureBuild(fixture.system,
                                                                    fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, shaderFailure));
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_FALSE(snapshot.ready);

  const auto fboFailure = Request(3, 205.0F);
  ASSERT_EQ(fixture.participant.Request(fboFailure), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetFboFailureBuild(fixture.system,
                                                                 fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, fboFailure));
  snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 2);
}

TEST(TestWaylandGuiCompositeGlLifecycle, SupersededReadyCandidateIsRetiredBeforeNewReadyAuthority)
{
  Fixture fixture;
  Activate(fixture, Request(1));

  const auto b = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  const auto bReady = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(bReady);
  EXPECT_EQ(bReady->resource.generation, 2U);

  const auto c = Request(3, 205.0F);
  fixture.participant.InvalidateForNewerOutput(c.authorization);
  ASSERT_EQ(fixture.participant.Request(c), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, c));

  const auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  ASSERT_TRUE(snapshot.ready);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_EQ(snapshot.ready->resource.generation, 3U);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 1);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossReconcilesReadyCandidateAndPreservesActiveContract)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.ready);
  const auto candidate = *snapshot.ready;

  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.preparing);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.cleanupCount, 1);
  EXPECT_EQ(fixture.participant.CompleteRetirement(candidate.resource,
                                                   GuiCompositeRetirementCompletion::COMPLETE),
            GuiCompositeParticipantStatus::STALE);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossInvalidatesPreparingRequestBeforeItCanBuild)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);

  // The exact request is logical-only at this boundary: no GL bundle and no
  // physical generation exist. Context destruction must invalidate it rather
  // than permit an old-context request to allocate after recreation.
  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  const auto snapshot = fixture.participant.GetSnapshot();
  EXPECT_FALSE(snapshot.preparing);
  EXPECT_FALSE(snapshot.ready);
  EXPECT_FALSE(snapshot.active);
  EXPECT_TRUE(snapshot.retiring.empty());
  EXPECT_EQ(fixture.failureCount, 1);
  EXPECT_EQ(fixture.cleanupCount, 0);

  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, request));
  EXPECT_EQ(fixture.readyCount, 0);
  EXPECT_EQ(fixture.cleanupCount, 0);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ContextLossRetainsSemanticActiveButRequiresFreshPreparation)
{
  Fixture fixture;
  const auto a = Request(1);
  ASSERT_EQ(fixture.participant.Request(a), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, a));
  auto candidate = *fixture.participant.GetSnapshot().ready;
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(candidate, a.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, a.authorization), GuiCompositeParticipantStatus::COMMITTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);

  CTestWaylandGuiCompositeGlLifecycleAccess::ContextDestroyed(fixture.system);
  auto snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.active);
  EXPECT_EQ(snapshot.active->resource.generation, 1U);
  EXPECT_FALSE(snapshot.activePhysicalResourceAvailable);
  EXPECT_EQ(fixture.cleanupCount, 1);

  // No fresh PREPARING authority means recreation cannot fabricate resource 2.
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::Begin(fixture.system, a));
  EXPECT_EQ(fixture.readyCount, 1);

  const auto b = Request(2);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  snapshot = fixture.participant.GetSnapshot();
  ASSERT_TRUE(snapshot.ready);
  EXPECT_EQ(snapshot.ready->resource.generation, 2U);
  EXPECT_EQ(fixture.readyCount, 2);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ModernPreparingRequestBlocksDefaultFramebufferRendering)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);

  // BeginGuiComposite follows the production dispatch path. This fixture has
  // no live coordinator snapshot source, so the logical PREPARING request
  // remains PREPARING. It still must not permit default-framebuffer rendering
  // before the participant has committed an exact resource ACTIVE.
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::CandidateGeneration(fixture.system));
  EXPECT_TRUE(fixture.participant.GetSnapshot().preparing);
}

TEST(TestWaylandGuiCompositeGlLifecycle, ReadyCandidateBlocksUntilExactPromotionThenRendersActive)
{
  Fixture fixture;
  const auto request = Request(1);
  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, request));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, request);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_FALSE(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system));

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, request.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, request.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     SameContractPhysicalGenerationSuccessorRequiresCandidateProduction)
{
  Fixture fixture;
  const auto a = Request(1);

  ASSERT_EQ(fixture.participant.Request(a), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, a));

  const auto aReady = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(aReady);

  GuiCompositePromotionLease aLease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*aReady, a.authorization, aLease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(aLease, a.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  CTestWaylandGuiCompositeGlLifecycleAccess::Synchronize(fixture.system);
  ASSERT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);

  // Same GUI representation, but a new renderer physical-preparation lifetime.
  // This must not requalify A as B's physical resource.
  auto b = Request(2);
  ++b.authorization.rendererGeneration;

  ASSERT_TRUE(b.IsValid());
  EXPECT_TRUE(HasSameGuiCompositeContract(a.contract, b.contract));
  EXPECT_FALSE(HasSameGuiCompositePhysicalPreparation(a, b));

  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);

  const auto pending = fixture.participant.GetSnapshot();
  ASSERT_TRUE(pending.active);
  ASSERT_TRUE(pending.preparing);
  EXPECT_FALSE(pending.ready);
  EXPECT_EQ(pending.active->resource.generation, 1U);

  // The old ACTIVE resource remains the LKG, but PREPARING B independently
  // obligates the backend producer to construct an exact READY candidate.
  EXPECT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::ShouldProduceCandidate(pending, b));
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
}

TEST(TestWaylandGuiCompositeGlLifecycle, IncompatibleActiveResourceBlocksUntilReplacementIsActive)
{
  Fixture fixture;
  const auto a = Request(1);
  Activate(fixture, a);
  ASSERT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);

  const auto b = Request(2, 204.0F);
  ASSERT_EQ(fixture.participant.Request(b), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuild(fixture.system, fixture.cleanupCount);
  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::Prepare(fixture.system, b));
  CTestWaylandGuiCompositeGlLifecycleAccess::SetModernRequest(fixture.system, b);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::BLOCKED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 1U);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::CandidateGeneration(fixture.system), 2U);
  const auto semantics = CTestWaylandGuiCompositeGlLifecycleAccess::SemanticState(fixture.system);
  ASSERT_TRUE(semantics);
  EXPECT_EQ(semantics->composition, GuiCompositionRequirement::REQUIRED);
  EXPECT_EQ(fixture.system.GetGuiCompositeRenderDisposition(),
            GuiCompositeRenderDisposition::BLOCKED);

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  GuiCompositePromotionLease lease;
  ASSERT_EQ(fixture.participant.QualifyPromotion(*ready, b.authorization, lease),
            GuiCompositeParticipantStatus::QUALIFIED);
  ASSERT_EQ(fixture.participant.Commit(lease, b.authorization),
            GuiCompositeParticipantStatus::COMMITTED);

  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::BeginProduction(fixture.system),
            GuiCompositeRenderDisposition::COMPOSITED);
  EXPECT_EQ(CTestWaylandGuiCompositeGlLifecycleAccess::ActiveGeneration(fixture.system), 2U);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     PhysicalGuiPreparationPropagatesExactRequestedExtent)
{
  Fixture fixture;
  const auto request = Request(1);
  const CSizeInt physicalExtent{3840, 2161};
  std::optional<CSizeInt> backendSize;

  ASSERT_EQ(fixture.participant.Request(request), GuiCompositeParticipantStatus::ACCEPTED);
  CTestWaylandGuiCompositeGlLifecycleAccess::SetReadyBuildAndCaptureSize(
      fixture.system, fixture.cleanupCount, backendSize);

  ASSERT_TRUE(CTestWaylandGuiCompositeGlLifecycleAccess::PrepareAtSize(
      fixture.system, request, physicalExtent));

  ASSERT_TRUE(backendSize);
  EXPECT_EQ(*backendSize, physicalExtent);

  const auto ready = fixture.participant.GetSnapshot().ready;
  ASSERT_TRUE(ready);
  EXPECT_EQ(fixture.readyCount, 1);
}

TEST(TestWaylandGuiCompositeGlLifecycle,
     RecreatedSurfacesInitializeOpaqueFramebufferBeforeAnyGuiComposite)
{
  // Explicit fractional-scale geometry: logical Wayland coordinates are
  // smaller than the physical framebuffer backing the presentation target.
  const CSizeInt logicalSurface{2259, 1271};
  const CSizeInt attachedBuffer{3840, 2161};
  const auto geometry = CTestWaylandGuiCompositeGlLifecycleAccess::SurfaceIsolationGeometry(
      logicalSurface, attachedBuffer);
  EXPECT_EQ(geometry.logicalSurface, logicalSurface);
  EXPECT_EQ(geometry.attachedBuffer, attachedBuffer);

  for (const bool hdr : {false, true})
  {
    Fixture fixture;
    std::optional<CSizeInt> initialized;
    CTestWaylandGuiCompositeGlLifecycleAccess::SetOpaqueDefaultFramebufferInitializationHook(
        fixture.system, [&initialized](CSizeInt size) { initialized = size; });

    // A newly current surface must be initialized even when no modern GUI
    // resource is active yet. This is the exact first-visible-frame boundary.
    CTestWaylandGuiCompositeGlLifecycleAccess::InitializeRecreatedDefaultFramebufferOpaque(
        fixture.system, attachedBuffer, hdr);

    ASSERT_TRUE(initialized);
    EXPECT_EQ(*initialized, attachedBuffer);
    EXPECT_NE(*initialized, logicalSurface);
  }
}
TEST(TestWaylandGlHdrPolicy, PqSurfacePolicyIgnoresPhysicalSwitchPreferences)
{
  class QueryWindowSystem : public CWinSystemWaylandEGLContextGL
  {
  public:
    DisplayCapabilityQuery query;
    DisplayCapabilityQuery QueryDisplayCapabilities() const override { return query; }
  } system;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  ASSERT_NE(settings, nullptr);
  const auto legacy = settings->GetSetting(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY);
  const auto automaticHdr = settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR);
  const auto automaticSdr = settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR);
  ASSERT_NE(legacy, nullptr);
  ASSERT_NE(automaticHdr, nullptr);
  ASSERT_NE(automaticSdr, nullptr);
  struct SettingsRestore
  {
    std::shared_ptr<CSettings> settings;
    bool legacy;
    bool hdr;
    bool sdr;
    bool limited;
    ~SettingsRestore()
    {
      settings->SetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY, legacy);
      settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR, hdr);
      settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR, sdr);
      settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, limited);
    }
  } restore{settings,
            settings->GetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY),
            settings->GetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR),
            settings->GetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR),
            settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE)};

  ASSERT_TRUE(system.UsesCompositorManagedHdrOutput());
  DisplayCapabilityQuery query{DisplayCapabilityQueryStatus::AVAILABLE};
  query.capabilities.SetHDR10();
  system.query = query;
  ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, true));
  const auto initial = system.PublishInitialVideoColorPolicySnapshot();
  EXPECT_FALSE(system.UseLimitedColor());
  EXPECT_EQ(initial.outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);

  for (const bool limited : {false, true})
  {
    ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, limited));
    EXPECT_EQ(settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE), limited);
    EXPECT_FALSE(system.UseLimitedColor());
    const auto environment = system.ResolveVideoColorPolicyEnvironment();
    EXPECT_EQ(environment.outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);
    const auto refreshed = system.RefreshVideoColorPolicyEnvironment();
    ASSERT_TRUE(refreshed);
    EXPECT_EQ(refreshed->outputEnvironment.range, KODI::VIDEO::OutputColorRange::FULL);
    EXPECT_EQ(refreshed->outputEnvironment.Identity(), initial.outputEnvironment.Identity());
  }
  ASSERT_TRUE(initial.display.hdrOutputRouteEnabled);
  ASSERT_TRUE(initial.HasValidGenerations());
  for (const bool legacyEnabled : {false, true})
  {
    ASSERT_TRUE(settings->SetBool(CWinSystemBase::SETTING_WINSYSTEM_IS_HDR_DISPLAY,
                                  legacyEnabled));
    for (const bool hdrEnabled : {false, true})
    {
      ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICHDR, hdrEnabled));
      for (const bool sdrEnabled : {false, true})
      {
        ASSERT_TRUE(settings->SetBool(CSettings::SETTING_VIDEOPLAYER_AUTOMATICSDR, sdrEnabled));
        EXPECT_EQ(system.IsHDRDisplaySettingEnabled(), hdrEnabled);
        const auto environment = system.ResolveVideoColorPolicyEnvironment();
        EXPECT_TRUE(environment.display.hdrOutputRouteEnabled);
        EXPECT_TRUE(environment.display.pqBt2020);
        EXPECT_TRUE(environment.display.peakLuminanceNits.has_value());
        const auto published = system.RefreshVideoColorPolicyEnvironment();
        ASSERT_TRUE(published);
        EXPECT_EQ(published->display.generation, initial.display.generation);
        EXPECT_EQ(published->outputEnvironment.Identity(), initial.outputEnvironment.Identity());
        EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
      }
    }
  }

  // No preference may fabricate an available capability or PQ support.
  query.status = DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE;
  system.query = query;
  EXPECT_FALSE(system.ResolveVideoColorPolicyEnvironment().display.hdrOutputRouteEnabled);
  query = DisplayCapabilityQuery{DisplayCapabilityQueryStatus::AVAILABLE};
  system.query = query;
  EXPECT_FALSE(system.ResolveVideoColorPolicyEnvironment().display.hdrOutputRouteEnabled);
  EXPECT_EQ(system.GetOSHDRStatus(), HDR_STATUS::HDR_OFF);
}

} // namespace
