/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboBackend.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{

enum class BackendEvent
{
  LOG_CREATE,
  OPENGL_CREATE,
  OPENGL_DESTROY,
  LOG_DESTROY,
};

struct OpenGLLifetimeObservation
{
  std::vector<BackendEvent> events;
  bool logCreateSucceeds{true};
  bool openGlCreateSucceeds{true};
  bool gpuAvailable{true};
  int logApiVersion{};
  bool logParamsProvided{false};
  decltype(pl_log_params{}.log_cb) logCallback{};
  enum pl_log_level logLevel{};
  pl_log openGlLog{};
  bool hasEglImageStorage{false};
  int extensionQueryCount{};
  std::string queriedExtension;
  pl_voidfunc_t (*getProc)(const char*){};
  void* display{};
  void* context{};
};

OpenGLLifetimeObservation g_observation;
int g_logObject;
int g_gpuObject;
pl_opengl_t g_openGlObject;

pl_log FakeLog()
{
  return reinterpret_cast<pl_log>(&g_logObject);
}

pl_gpu FakeGpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpuObject);
}

pl_opengl FakeOpenGL()
{
  return &g_openGlObject;
}

pl_voidfunc_t FakeGetProc(const char*)
{
  return nullptr;
}

void CompletionProc()
{
}

pl_voidfunc_t CompleteSyncGetProc(const char* name)
{
  return std::strcmp(name, "glFenceSync") == 0 || std::strcmp(name, "glClientWaitSync") == 0 ||
                 std::strcmp(name, "glDeleteSync") == 0
             ? reinterpret_cast<pl_voidfunc_t>(CompletionProc)
             : nullptr;
}

pl_voidfunc_t MissingWaitSyncGetProc(const char* name)
{
  return std::strcmp(name, "glClientWaitSync") == 0
             ? nullptr
             : reinterpret_cast<pl_voidfunc_t>(CompletionProc);
}

LibplaceboBackendCapabilities QueryCapabilities(pl_gpu)
{
  return {false, false, true, 0, false, false};
}

bool QueryExplicitCompletionEvidence(pl_voidfunc_t (*)(const char*))
{
  return false;
}

bool QueryAvailableExplicitCompletionEvidence(pl_voidfunc_t (*)(const char*))
{
  return true;
}

bool HasOpenGLExtension(pl_opengl, const char* extension)
{
  ++g_observation.extensionQueryCount;
  g_observation.queriedExtension = extension != nullptr ? extension : "";
  return g_observation.hasEglImageStorage;
}

ExternalImageDeviceDomainIdentity QueryImportDeviceDomain(EGLDisplay)
{
  return {47};
}

pl_log CreateLog(int apiVersion, const pl_log_params* params)
{
  g_observation.events.emplace_back(BackendEvent::LOG_CREATE);
  g_observation.logApiVersion = apiVersion;
  g_observation.logParamsProvided = params != nullptr;
  if (params != nullptr)
  {
    g_observation.logCallback = params->log_cb;
    g_observation.logLevel = params->log_level;
  }
  return g_observation.logCreateSucceeds ? FakeLog() : nullptr;
}

void DestroyLog(pl_log* log)
{
  g_observation.events.emplace_back(BackendEvent::LOG_DESTROY);
  *log = nullptr;
}

pl_opengl CreateOpenGL(pl_log log, const pl_opengl_params* params)
{
  g_observation.events.emplace_back(BackendEvent::OPENGL_CREATE);
  g_observation.openGlLog = log;
  g_observation.getProc = params->get_proc_addr;
  g_observation.display = params->egl_display;
  g_observation.context = params->egl_context;
  if (!g_observation.openGlCreateSucceeds)
    return nullptr;

  g_openGlObject.gpu = g_observation.gpuAvailable ? FakeGpu() : nullptr;
  return FakeOpenGL();
}

void DestroyOpenGL(pl_opengl* opengl)
{
  g_observation.events.emplace_back(BackendEvent::OPENGL_DESTROY);
  *opengl = nullptr;
}

OpenGLLibplaceboApi BackendApi()
{
  return {CreateLog,
          DestroyLog,
          CreateOpenGL,
          DestroyOpenGL,
          HasOpenGLExtension,
          QueryCapabilities,
          QueryExplicitCompletionEvidence,
          QueryImportDeviceDomain};
}

OpenGLLibplaceboContext ValidContext(uint64_t generation = 67)
{
  return {reinterpret_cast<EGLDisplay>(uintptr_t{1}), reinterpret_cast<EGLContext>(uintptr_t{2}),
          FakeGetProc, generation};
}

class OpenGLLibplaceboBackendTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_observation = {};
    g_openGlObject = {};
  }
};
} // namespace

TEST_F(OpenGLLibplaceboBackendTest, SuccessfulInitializationPublishesExactBorrowedSnapshot)
{
  const auto context = ValidContext(71);
  COpenGLLibplaceboBackend backend{context, BackendApi()};

  ASSERT_TRUE(backend.Initialize());
  ASSERT_TRUE(backend.BindExecutionDomain({LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 1001}));
  const auto snapshot = backend.Snapshot();

  EXPECT_EQ(g_observation.events,
            std::vector<BackendEvent>({BackendEvent::LOG_CREATE, BackendEvent::OPENGL_CREATE}));
  EXPECT_EQ(g_observation.logApiVersion, PL_API_VER);
  EXPECT_TRUE(g_observation.logParamsProvided);
  EXPECT_NE(g_observation.logCallback, nullptr);
  EXPECT_EQ(g_observation.logLevel, PL_LOG_DEBUG);
  EXPECT_EQ(g_observation.openGlLog, FakeLog());
  EXPECT_EQ(g_observation.extensionQueryCount, 1);
  EXPECT_EQ(g_observation.queriedExtension, "GL_EXT_EGL_image_storage");
  EXPECT_EQ(g_observation.getProc, context.getProc);
  EXPECT_EQ(g_observation.display, context.display);
  EXPECT_EQ(g_observation.context, context.context);
  EXPECT_TRUE(snapshot.ready);
  EXPECT_EQ(snapshot.log, FakeLog());
  EXPECT_EQ(snapshot.gpu, FakeGpu());
  EXPECT_EQ(snapshot.executionContext.backendType, GraphicsBackendType::OPENGL);
  EXPECT_EQ(snapshot.executionContext.physicalDevice, GraphicsPhysicalDeviceIdentity({47}));
  EXPECT_EQ(snapshot.executionContext.contextGeneration, 71U);
  EXPECT_EQ(snapshot.capabilities,
            LibplaceboBackendCapabilities({false, false, true, 0, false, false}));
  EXPECT_EQ(backend.DeviceDomain(), GraphicsPhysicalDeviceIdentity({47}));
  EXPECT_EQ(snapshot.executionContext.physicalDevice, backend.DeviceDomain());

  EXPECT_TRUE(backend.Initialize());
  EXPECT_EQ(g_observation.events.size(), 2U);
}

TEST_F(OpenGLLibplaceboBackendTest, QueriesEglImageStorageBranchFromExactCreatedOpenGL)
{
  g_observation.hasEglImageStorage = true;
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};

  ASSERT_TRUE(backend.Initialize());
  EXPECT_EQ(g_observation.extensionQueryCount, 1);
  EXPECT_EQ(g_observation.queriedExtension, "GL_EXT_EGL_image_storage");
}

TEST_F(OpenGLLibplaceboBackendTest, ExecutionDomainMustBeBoundAndIsIndependentFromContext)
{
  COpenGLLibplaceboBackend backend{ValidContext(71), BackendApi()};
  ASSERT_TRUE(backend.Initialize());
  EXPECT_FALSE(backend.Snapshot().IsReady());
  ASSERT_TRUE(backend.BindExecutionDomain({LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 1002}));
  EXPECT_TRUE(backend.Snapshot().IsReady());
  EXPECT_EQ(backend.Snapshot().executionContext.contextGeneration, 71U);
  EXPECT_EQ(backend.Snapshot().executionDomain.generation, 1002U);
  EXPECT_FALSE(backend.BindExecutionDomain({LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 1003}));
}

TEST_F(OpenGLLibplaceboBackendTest, ShutdownDestroysOpenGLBeforeLog)
{
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};
  ASSERT_TRUE(backend.Initialize());

  backend.Shutdown();

  EXPECT_EQ(g_observation.events,
            std::vector<BackendEvent>({BackendEvent::LOG_CREATE, BackendEvent::OPENGL_CREATE,
                                       BackendEvent::OPENGL_DESTROY, BackendEvent::LOG_DESTROY}));
}

TEST_F(OpenGLLibplaceboBackendTest, LogCreationFailureDoesNotCreateOrDestroyResources)
{
  g_observation.logCreateSucceeds = false;
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};

  EXPECT_FALSE(backend.Initialize());
  EXPECT_EQ(g_observation.events, std::vector<BackendEvent>({BackendEvent::LOG_CREATE}));
  EXPECT_FALSE(backend.Snapshot().ready);
}

TEST_F(OpenGLLibplaceboBackendTest, OpenGLCreationFailureDestroysOnlyCreatedLog)
{
  g_observation.openGlCreateSucceeds = false;
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};

  EXPECT_FALSE(backend.Initialize());
  EXPECT_EQ(g_observation.events,
            std::vector<BackendEvent>({BackendEvent::LOG_CREATE, BackendEvent::OPENGL_CREATE,
                                       BackendEvent::LOG_DESTROY}));
  EXPECT_FALSE(backend.Snapshot().ready);
}

TEST_F(OpenGLLibplaceboBackendTest, MissingGpuTearsDownPartialOpenGLAndLog)
{
  g_observation.gpuAvailable = false;
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};

  EXPECT_FALSE(backend.Initialize());
  EXPECT_EQ(g_observation.events,
            std::vector<BackendEvent>({BackendEvent::LOG_CREATE, BackendEvent::OPENGL_CREATE,
                                       BackendEvent::OPENGL_DESTROY, BackendEvent::LOG_DESTROY}));
  EXPECT_FALSE(backend.Snapshot().ready);
}

TEST_F(OpenGLLibplaceboBackendTest, InvalidContextFactsFailBeforeResourceConstruction)
{
  const std::vector<OpenGLLibplaceboContext> invalidContexts = {
      {EGL_NO_DISPLAY, reinterpret_cast<EGLContext>(uintptr_t{2}), FakeGetProc, 1},
      {reinterpret_cast<EGLDisplay>(uintptr_t{1}), EGL_NO_CONTEXT, FakeGetProc, 1},
      {reinterpret_cast<EGLDisplay>(uintptr_t{1}), reinterpret_cast<EGLContext>(uintptr_t{2}),
       nullptr, 1},
      {reinterpret_cast<EGLDisplay>(uintptr_t{1}), reinterpret_cast<EGLContext>(uintptr_t{2}),
       FakeGetProc, 0},
  };

  for (const auto& context : invalidContexts)
  {
    g_observation = {};
    COpenGLLibplaceboBackend backend{context, BackendApi()};
    EXPECT_FALSE(backend.Initialize());
    EXPECT_TRUE(g_observation.events.empty());
    EXPECT_FALSE(backend.Snapshot().ready);
  }
}

TEST_F(OpenGLLibplaceboBackendTest, RepeatedShutdownDoesNotDoubleDestroy)
{
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};
  ASSERT_TRUE(backend.Initialize());

  backend.Shutdown();
  backend.Shutdown();

  EXPECT_EQ(g_observation.events,
            std::vector<BackendEvent>({BackendEvent::LOG_CREATE, BackendEvent::OPENGL_CREATE,
                                       BackendEvent::OPENGL_DESTROY, BackendEvent::LOG_DESTROY}));
}

TEST_F(OpenGLLibplaceboBackendTest, SnapshotAfterShutdownDoesNotExposeStaleBorrowedFacts)
{
  COpenGLLibplaceboBackend backend{ValidContext(), BackendApi()};
  ASSERT_TRUE(backend.Initialize());

  backend.Shutdown();
  const auto snapshot = backend.Snapshot();

  EXPECT_FALSE(snapshot.ready);
  EXPECT_EQ(snapshot.log, nullptr);
  EXPECT_EQ(snapshot.gpu, nullptr);
  EXPECT_FALSE(snapshot.executionContext.IsValid());
}

TEST_F(OpenGLLibplaceboBackendTest, ContextGenerationIsPreservedWithoutAdvancement)
{
  COpenGLLibplaceboBackend backend{ValidContext(93), BackendApi()};
  ASSERT_TRUE(backend.Initialize());

  EXPECT_EQ(backend.Snapshot().executionContext.contextGeneration, 93U);
  EXPECT_EQ(backend.Snapshot().executionContext.contextGeneration, 93U);
}

TEST(GraphicsPhysicalDeviceIdentityTest, IsOneCanonicalTypeAcrossConsumers)
{
  static_assert(std::is_same_v<GraphicsPhysicalDeviceIdentity,
                               ExternalImageDeviceDomainIdentity>);
  EXPECT_FALSE(GraphicsPhysicalDeviceIdentity::UNKNOWN.IsValid());
}

TEST(GraphicsPhysicalDeviceIdentityTest, SameDrmDeviceNumbersProduceSameIdentity)
{
  const auto first = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto second = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto different = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 129);

  EXPECT_TRUE(first.IsValid());
  EXPECT_EQ(first, second);
  EXPECT_NE(first, different);
}

TEST(GraphicsPhysicalDeviceIdentityTest, VaapiAndOpenGlUseTheSameDrmIdentity)
{
  const auto vaapiIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const auto openGlIdentity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);

  EXPECT_EQ(vaapiIdentity, openGlIdentity);
}

TEST(GraphicsPhysicalDeviceIdentityTest, InvalidDrmDeviceNumbersRemainUnknown)
{
  EXPECT_FALSE(GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(
                   static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()) + 1U, 1)
                   .IsValid());
}

TEST(GraphicsPhysicalDeviceIdentityTest, PhysicalIdentityIsIndependentOfContextGeneration)
{
  const auto physicalDevice = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
  const GraphicsExecutionContextIdentity first{GraphicsBackendType::OPENGL, physicalDevice, 41};
  const GraphicsExecutionContextIdentity second{GraphicsBackendType::OPENGL, physicalDevice, 42};

  EXPECT_EQ(first.physicalDevice, second.physicalDevice);
  EXPECT_NE(first.contextGeneration, second.contextGeneration);
  EXPECT_NE(first, second);
}

TEST_F(OpenGLLibplaceboBackendTest, DmaBufCapabilitiesFollowOnlyLiveGpuImportEvidence)
{
  pl_gpu_t gpu{};
  EXPECT_EQ(DefaultOpenGLLibplaceboCapabilities(&gpu),
            LibplaceboBackendCapabilities({false, false, true, 0, false, false}));

  gpu.import_caps.tex = PL_HANDLE_DMA_BUF;
  EXPECT_EQ(DefaultOpenGLLibplaceboCapabilities(&gpu),
            LibplaceboBackendCapabilities({true, false, true, PL_MAX_PLANES, true, true}));
}

TEST_F(OpenGLLibplaceboBackendTest, ExplicitCompletionCapabilityRequiresEveryLoadedSyncEntryPoint)
{
  EXPECT_FALSE(DefaultOpenGLExplicitCompletionEvidence(nullptr));
  EXPECT_FALSE(DefaultOpenGLExplicitCompletionEvidence(FakeGetProc));
  EXPECT_FALSE(DefaultOpenGLExplicitCompletionEvidence(MissingWaitSyncGetProc));
  EXPECT_TRUE(DefaultOpenGLExplicitCompletionEvidence(CompleteSyncGetProc));
}

TEST_F(OpenGLLibplaceboBackendTest, SnapshotPublishesExplicitCompletionOnlyFromBackendProof)
{
  auto api = BackendApi();
  api.queryExplicitCompletionEvidence = QueryAvailableExplicitCompletionEvidence;
  COpenGLLibplaceboBackend backend{ValidContext(), api};
  ASSERT_TRUE(backend.Initialize());
  EXPECT_TRUE(backend.Snapshot().capabilities.explicitCompletionEvidence);
}
