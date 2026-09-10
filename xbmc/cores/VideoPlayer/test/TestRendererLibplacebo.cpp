/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/StandaloneTerminalOwnershipTransfer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/DVDClock.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

class CTestRendererExecutionGenerationAccess
{
public:
  static RendererExecutionBindResult BindExecutionGeneration(CRenderManager& manager,
                                                             CBaseRenderer& renderer)
  {
    std::unique_lock lifecycleLock(manager.m_rendererLifecycleMutex);
    std::unique_lock stateLock(manager.m_statelock);
    return manager.PublishRendererExecutionLifetimeLocked(renderer);
  }

  static bool SetRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, true);
  }

  static uint64_t CurrentGeneration(const CRenderManager& manager)
  {
    return manager.m_rendererExecutionGeneration;
  }

  static CBaseRenderer* CurrentRenderer(const CRenderManager& manager) { return manager.m_pRenderer; }
};

namespace
{

enum class ShellEvent
{
  BACKEND_SNAPSHOT,
  CORE_CREATE,
  CORE_DESTROY,
  BACKEND_SHUTDOWN,
};

struct ShellObservation
{
  std::vector<ShellEvent> events;
  bool createSucceeds{true};
};

ShellObservation g_observation;
int g_logObject;
int g_gpuObject;
int g_rendererObject;

pl_log FakeLog()
{
  return reinterpret_cast<pl_log>(&g_logObject);
}

pl_gpu FakeGpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpuObject);
}

pl_renderer FakeRenderer()
{
  return reinterpret_cast<pl_renderer>(&g_rendererObject);
}

pl_renderer CreateRenderer(pl_log, pl_gpu)
{
  g_observation.events.emplace_back(ShellEvent::CORE_CREATE);
  return g_observation.createSucceeds ? FakeRenderer() : nullptr;
}

void DestroyRenderer(pl_renderer* renderer)
{
  g_observation.events.emplace_back(ShellEvent::CORE_DESTROY);
  *renderer = nullptr;
}

LibplaceboRendererApi RendererApi()
{
  return {CreateRenderer, DestroyRenderer};
}

LibplaceboBackendSnapshot ReadySnapshot(uint64_t generation = 31)
{
  return {FakeLog(),
          FakeGpu(),
          {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation},
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

class CFakeLibplaceboBackend final : public ILibplaceboBackend
{
public:
  explicit CFakeLibplaceboBackend(LibplaceboBackendSnapshot snapshot) : m_snapshot(snapshot) {}

  LibplaceboBackendSnapshot Snapshot() const override
  {
    g_observation.events.emplace_back(ShellEvent::BACKEND_SNAPSHOT);
    const auto snapshot = m_snapshot;
    if (m_replaceAfterFirstSnapshot && ++m_snapshotCount == 1)
      ++m_snapshot.executionContext.contextGeneration;
    return snapshot;
  }

  void Shutdown() override
  {
    ++shutdownCalls;
    g_observation.events.emplace_back(ShellEvent::BACKEND_SHUTDOWN);
  }

  void ReplaceGenerationAfterFirstSnapshot() { m_replaceAfterFirstSnapshot = true; }

  unsigned int shutdownCalls{};

private:
  mutable LibplaceboBackendSnapshot m_snapshot;
  mutable unsigned int m_snapshotCount{};
  bool m_replaceAfterFirstSnapshot{false};
};

std::size_t EventIndex(ShellEvent event)
{
  const auto it = std::find(g_observation.events.begin(), g_observation.events.end(), event);
  return static_cast<std::size_t>(std::distance(g_observation.events.begin(), it));
}

class RendererLibplaceboTest : public testing::Test
{
protected:
  void SetUp() override { g_observation = {}; }
};

class CTestRenderMsg final : public IRenderMsg
{
protected:
  void VideoParamsChange() override {}
  void GetDebugInfo(std::string&, std::string&, std::string&) override {}
  void UpdateClockSync(bool) override {}
  void UpdateRenderInfo(CRenderInfo&) override {}
  void UpdateRenderBuffers(int, int, int) override {}
  void UpdateGuiRender(bool) override {}
  void UpdateVideoRender(bool) override {}
  CVideoSettings GetVideoSettings() const override { return {}; }
};

class CBindAcknowledgingRenderer final : public CBaseRenderer
{
public:
  explicit CBindAcknowledgingRenderer(RendererExecutionBindStatus acknowledgement)
    : m_acknowledgement(acknowledgement)
  {
  }

  bool Configure(const VideoPicture&, float, unsigned int) override { return true; }
  bool IsConfigured() override { return m_acknowledgement == RendererExecutionBindStatus::ACCEPTED; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override {}
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  void ReleaseBuffer(int) override {}
  bool NeedBuffer(int) override { return false; }
  bool IsGuiLayer() override { return false; }
  bool ConfigChanged(const VideoPicture&) override { return false; }
  CRenderInfo GetRenderInfo() override { return {}; }
  bool Supports(ERENDERFEATURE) const override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }
  bool SupportsMultiPassRendering() override { return false; }

  [[nodiscard]] uint64_t BoundGeneration() const { return GetRendererExecutionGeneration(); }

protected:
  RendererExecutionBindStatus OnRendererExecutionGenerationBound(uint64_t generation) noexcept override
  {
    acknowledgedGeneration = generation;
    return m_acknowledgement;
  }

public:
  uint64_t acknowledgedGeneration{};

private:
  RendererExecutionBindStatus m_acknowledgement;
};
} // namespace

TEST_F(RendererLibplaceboTest, ReadyBackendCreatesOneCoreOwnedRenderer)
{
  auto backend = std::make_unique<CFakeLibplaceboBackend>(ReadySnapshot());
  CRendererLibplacebo renderer{std::move(backend), RendererApi()};

  EXPECT_TRUE(renderer.InitializeLibplacebo());
  EXPECT_TRUE(renderer.IsLibplaceboInitialized());
  EXPECT_TRUE(renderer.IsRendererSlotOwnershipInitialized());
  EXPECT_EQ(
      std::count(g_observation.events.begin(), g_observation.events.end(), ShellEvent::CORE_CREATE),
      1);
}

TEST_F(RendererLibplaceboTest, InvalidBackendSnapshotFailsClosedWithoutCoreOwnership)
{
  auto snapshot = ReadySnapshot();
  snapshot.ready = false;
  auto backend = std::make_unique<CFakeLibplaceboBackend>(snapshot);
  CRendererLibplacebo renderer{std::move(backend), RendererApi()};

  EXPECT_FALSE(renderer.InitializeLibplacebo());
  EXPECT_FALSE(renderer.IsLibplaceboInitialized());
  EXPECT_FALSE(renderer.IsRendererSlotOwnershipInitialized());
  EXPECT_EQ(
      std::count(g_observation.events.begin(), g_observation.events.end(), ShellEvent::CORE_CREATE),
      0);
}

TEST_F(RendererLibplaceboTest, CoreDestroysBeforeBackendShutdown)
{
  auto backend = std::make_unique<CFakeLibplaceboBackend>(ReadySnapshot());
  auto* backendObserver = backend.get();
  CRendererLibplacebo renderer{std::move(backend), RendererApi()};
  ASSERT_TRUE(renderer.InitializeLibplacebo());

  renderer.UnInit();

  EXPECT_LT(EventIndex(ShellEvent::CORE_DESTROY), EventIndex(ShellEvent::BACKEND_SHUTDOWN));
  EXPECT_EQ(backendObserver->shutdownCalls, 1U);
}

TEST_F(RendererLibplaceboTest, RepeatedUnInitDoesNotDoubleDestroyOrShutdownBackend)
{
  auto backend = std::make_unique<CFakeLibplaceboBackend>(ReadySnapshot());
  auto* backendObserver = backend.get();
  CRendererLibplacebo renderer{std::move(backend), RendererApi()};
  ASSERT_TRUE(renderer.InitializeLibplacebo());

  renderer.UnInit();
  renderer.UnInit();

  EXPECT_EQ(std::count(g_observation.events.begin(), g_observation.events.end(),
                       ShellEvent::CORE_DESTROY),
            1);
  EXPECT_EQ(backendObserver->shutdownCalls, 1U);
}

TEST_F(RendererLibplaceboTest, BaseTerminalPhysicalOwnershipTransferFailsClosed)
{
  CBindAcknowledgingRenderer renderer{RendererExecutionBindStatus::ACCEPTED};
  EXPECT_EQ(renderer.TransferTerminalPhysicalOwnership(),
            RendererTerminalPhysicalOwnershipTransferStatus::UNSUPPORTED);
}


TEST_F(RendererLibplaceboTest, RendererTerminalTransferWithoutGraphIsNotRequired)
{
  CRendererLibplacebo renderer{nullptr, RendererApi()};
  EXPECT_EQ(renderer.TransferTerminalPhysicalOwnership(),
            RendererTerminalPhysicalOwnershipTransferStatus::NOT_REQUIRED);
}

TEST_F(RendererLibplaceboTest, TransferDecisionRetainedAuthorizesRendererOwnerRelease)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 41;

  unsigned int calls = 0;
  uint64_t seenGeneration = 0;
  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [&](uint64_t generation)
      {
        ++calls;
        seenGeneration = generation;
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 7,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::RETAINED};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED);
  EXPECT_TRUE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(seenGeneration, input.contextGeneration);
}

TEST_F(RendererLibplaceboTest, TransferDecisionAlreadyRetainedAuthorizesRendererOwnerRelease)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 42;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 8,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::ALREADY_RETAINED};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED);
  EXPECT_TRUE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionAlreadyTransferredIsIdempotent)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.alreadyTransferred = true;

  unsigned int calls = 0;
  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [&](uint64_t)
      {
        ++calls;
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED);
  EXPECT_FALSE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 0U);
}

TEST_F(RendererLibplaceboTest, TransferDecisionStaleGenerationPreservesRendererOwners)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 43;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 0,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::STALE_GENERATION};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::STALE_CONTEXT);
  EXPECT_FALSE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionContextUnavailablePreservesRendererOwners)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 44;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 0,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::CONTEXT_UNAVAILABLE};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE);
  EXPECT_FALSE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionWrongStatePreservesRendererOwners)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 45;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 0,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::WRONG_STATE};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE);
  EXPECT_FALSE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionInvalidObserverFailsClosed)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 46;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 0,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::INVALID_OBSERVER};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR);
  EXPECT_FALSE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionIdExhaustedFailsClosed)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = true;
  input.contextGeneration = 47;

  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [](uint64_t generation)
      {
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{
            generation, 0,
            KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionStatus::ID_EXHAUSTED};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR);
  EXPECT_FALSE(decision.releaseRendererOwners);
}

TEST_F(RendererLibplaceboTest, TransferDecisionWindowSystemMismatchFailsClosedBeforeRetentionCall)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = true;
  input.sameWindowSystemIdentity = false;
  input.contextGeneration = 48;

  unsigned int calls = 0;
  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [&](uint64_t)
      {
        ++calls;
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::STALE_CONTEXT);
  EXPECT_FALSE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 0U);
}

TEST_F(RendererLibplaceboTest, TransferDecisionMissingObserverOrGenerationFailsClosedBeforeRetentionCall)
{
  unsigned int calls = 0;
  const auto retain = [&](uint64_t)
  {
    ++calls;
    return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{};
  };

  StandaloneTerminalOwnershipTransferInput missingObserver;
  missingObserver.graphPresent = true;
  missingObserver.currentWindowSystemAvailable = true;
  missingObserver.sameWindowSystemIdentity = true;
  missingObserver.contextGeneration = 49;

  auto decision = EvaluateStandaloneTerminalOwnershipTransfer(missingObserver, retain);
  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR);
  EXPECT_FALSE(decision.releaseRendererOwners);

  StandaloneTerminalOwnershipTransferInput missingGeneration = missingObserver;
  missingGeneration.observerPresent = true;
  missingGeneration.contextGeneration = 0;

  decision = EvaluateStandaloneTerminalOwnershipTransfer(missingGeneration, retain);
  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR);
  EXPECT_FALSE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 0U);
}

TEST_F(RendererLibplaceboTest, TransferDecisionCurrentWindowSystemUnavailableFailsBeforeRetentionCall)
{
  StandaloneTerminalOwnershipTransferInput input;
  input.graphPresent = true;
  input.observerPresent = true;
  input.currentWindowSystemAvailable = false;
  input.sameWindowSystemIdentity = false;
  input.contextGeneration = 50;

  unsigned int calls = 0;
  const auto decision = EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [&](uint64_t)
      {
        ++calls;
        return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{};
      });

  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE);
  EXPECT_FALSE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 0U);
}

TEST_F(RendererLibplaceboTest, TransferDecisionNoGraphOrRetiredGraphIsNotRequired)
{
  unsigned int calls = 0;
  const auto retain = [&](uint64_t)
  {
    ++calls;
    return KODI::WINDOWING::WAYLAND::OpenGLContextObserverRetentionResult{};
  };

  StandaloneTerminalOwnershipTransferInput noGraph;
  auto decision = EvaluateStandaloneTerminalOwnershipTransfer(noGraph, retain);
  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::NOT_REQUIRED);
  EXPECT_FALSE(decision.releaseRendererOwners);

  StandaloneTerminalOwnershipTransferInput retired;
  retired.graphPresent = true;
  retired.nativeResourcesRetired = true;
  decision = EvaluateStandaloneTerminalOwnershipTransfer(retired, retain);
  EXPECT_EQ(decision.status, RendererTerminalPhysicalOwnershipTransferStatus::NOT_REQUIRED);
  EXPECT_FALSE(decision.releaseRendererOwners);
  EXPECT_EQ(calls, 0U);
}

TEST_F(RendererLibplaceboTest, SubmissionRemainsUnsupportedAndCallerRetained)
{
  CRendererLibplacebo renderer{nullptr, RendererApi()};
  VideoPicture picture;
  const RenderFrameHandle handle{3, 5};
  KODI::VIDEO::VideoColorRenderRequest request;

  const auto direct = renderer.SubmitVideoPicture(picture, handle);
  const auto qualified = renderer.SubmitVideoPicture(picture, handle, request);

  EXPECT_EQ(direct.status, RendererSubmissionStatus::UNSUPPORTED_RESOURCE);
  EXPECT_EQ(direct.disposition, RendererSubmissionDisposition::CALLER_RETAINED);
  EXPECT_EQ(qualified.status, RendererSubmissionStatus::UNSUPPORTED_RESOURCE);
  EXPECT_EQ(qualified.disposition, RendererSubmissionDisposition::CALLER_RETAINED);
  EXPECT_FALSE(renderer.HasBufferOwnership(handle));
  EXPECT_FALSE(renderer.NeedBuffer(handle.index));
  EXPECT_EQ(renderer.TryReleaseBuffer(handle), RendererReleaseStatus::BACKEND_ERROR);
}

TEST_F(RendererLibplaceboTest, CapabilitiesAndOutputHooksRemainFailClosed)
{
  CRendererLibplacebo renderer{nullptr, RendererApi()};
  const auto execution = renderer.GetQualifiedExecutionCapability();
  const auto colors = renderer.GetColorCapabilities();
  KODI::VIDEO::VideoColorRenderRequest request;

  EXPECT_EQ(renderer.GetQualifiedExecutionClass(),
            KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY);
  EXPECT_FALSE(execution.exactExecution);
  EXPECT_FALSE(execution.authorizedSafeFallback);
  EXPECT_EQ(colors.sourceImport, KODI::VIDEO::SourceImportCapability::UNSUPPORTED);
  EXPECT_EQ(colors.dolbyVision, KODI::VIDEO::DolbyVisionProcessingCapability::NONE);
  EXPECT_EQ(colors.hlg, KODI::VIDEO::HlgProcessingCapability::NONE);
  EXPECT_EQ(colors.hdr10Plus, KODI::VIDEO::Hdr10PlusCapability::NONE);
  EXPECT_FALSE(colors.pqToneMapping);
  // Legacy ERENDERFEATURE describes whether the renderer can expose the
  // setting. Exact current execution capability remains independently
  // fail-closed until this renderer lifetime is qualified.
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_TONEMAP));
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_STRETCH));
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_ZOOM));
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_VERTICAL_SHIFT));
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_PIXEL_RATIO));
  EXPECT_TRUE(renderer.Supports(RENDERFEATURE_ROTATION));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_NONLINSTRETCH));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_BRIGHTNESS));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_CONTRAST));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_GAMMA));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_POSTPROCESS));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_NOISE));
  EXPECT_FALSE(renderer.Supports(RENDERFEATURE_SHARPNESS));
  EXPECT_FALSE(renderer.Supports(VS_SCALINGMETHOD_LINEAR));
  EXPECT_FALSE(colors.nativePlatformPresentation);
  EXPECT_FALSE(renderer.AdmitQualifiedExecution(request).IsAccepted());
  EXPECT_EQ(renderer.AdmitQualifiedExecution(request).rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  EXPECT_FALSE(renderer.GetOutputPreparationRenderTargetSnapshot().IsValid());
  EXPECT_EQ(renderer.SubmitColorOutputSignal({}),
            KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH);
}

TEST_F(RendererLibplaceboTest, ConstructionDoesNotRegisterWithRendererFactory)
{
  const auto before = VIDEOPLAYER::CRendererFactory::GetRenderers();
  {
    CRendererLibplacebo renderer{nullptr, RendererApi()};
    EXPECT_EQ(VIDEOPLAYER::CRendererFactory::GetRenderers(), before);
  }

  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::GetRenderers(), before);
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::CreateRenderer("s01.3-libplacebo-shell", nullptr),
            nullptr);
}

TEST_F(RendererLibplaceboTest, ChangedBackendGenerationCannotPublishOrReplaceCore)
{
  auto backend = std::make_unique<CFakeLibplaceboBackend>(ReadySnapshot(41));
  backend->ReplaceGenerationAfterFirstSnapshot();
  CRendererLibplacebo renderer{std::move(backend), RendererApi()};

  EXPECT_FALSE(renderer.InitializeLibplacebo());
  EXPECT_FALSE(renderer.IsLibplaceboInitialized());
  EXPECT_EQ(
      std::count(g_observation.events.begin(), g_observation.events.end(), ShellEvent::CORE_CREATE),
      1);
  EXPECT_EQ(std::count(g_observation.events.begin(), g_observation.events.end(),
                       ShellEvent::CORE_DESTROY),
            1);
}

TEST_F(RendererLibplaceboTest, PreInitShellBindingReservesManagerGenerationWithoutAdmittingFrames)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CRendererLibplacebo renderer{nullptr, RendererApi()};
  EXPECT_EQ(renderer.BoundRendererExecutionGenerationForFutureComposition(), 0U);

  const auto bind = CTestRendererExecutionGenerationAccess::BindExecutionGeneration(manager, renderer);
  EXPECT_TRUE(bind.IsAccepted());
  EXPECT_EQ(bind.status, RendererExecutionBindStatus::ACCEPTED);
  EXPECT_NE(bind.generation, 0U);
  EXPECT_NE(renderer.BoundRendererExecutionGenerationForFutureComposition(), 0U);
  EXPECT_FALSE(renderer.IsConfigured());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);
}

TEST_F(RendererLibplaceboTest, RejectedExecutionBindingRemainsUnpublishedAndGenerationIsNotReused)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CBindAcknowledgingRenderer stale{RendererExecutionBindStatus::STALE_CONTEXT};
  CBindAcknowledgingRenderer contained{RendererExecutionBindStatus::CONTAINED};
  CBindAcknowledgingRenderer lost{RendererExecutionBindStatus::BACKEND_LOST};
  CBindAcknowledgingRenderer accepted{RendererExecutionBindStatus::ACCEPTED};

  EXPECT_FALSE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &stale));
  EXPECT_EQ(stale.acknowledgedGeneration, stale.BoundGeneration());
  EXPECT_NE(stale.BoundGeneration(), 0U);
  EXPECT_EQ(CTestRendererExecutionGenerationAccess::CurrentRenderer(manager), nullptr);
  const auto staleGeneration = CTestRendererExecutionGenerationAccess::CurrentGeneration(manager);

  EXPECT_FALSE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &contained));
  EXPECT_FALSE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &lost));
  EXPECT_TRUE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, &accepted));
  EXPECT_EQ(CTestRendererExecutionGenerationAccess::CurrentRenderer(manager), &accepted);
  EXPECT_GT(accepted.BoundGeneration(), staleGeneration);
  EXPECT_EQ(accepted.acknowledgedGeneration, accepted.BoundGeneration());

  EXPECT_TRUE(CTestRendererExecutionGenerationAccess::SetRenderer(manager, nullptr));
}

TEST_F(RendererLibplaceboTest, ConfigureWithoutAuthoritativeCurrentContextFailsAtomically)
{
  CRendererLibplacebo renderer{nullptr, RendererApi()};
  VideoPicture picture;

  EXPECT_FALSE(renderer.Configure(picture, 24.0F, 0));
  EXPECT_EQ(renderer.Lifecycle(), StandaloneLibplaceboLifecycle::UNCONFIGURED);
  EXPECT_FALSE(renderer.IsConfigured());
  EXPECT_EQ(renderer.GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);
  EXPECT_EQ(renderer.SubmitVideoPicture(picture, {0, 1}).status,
            RendererSubmissionStatus::UNSUPPORTED_RESOURCE);
}
