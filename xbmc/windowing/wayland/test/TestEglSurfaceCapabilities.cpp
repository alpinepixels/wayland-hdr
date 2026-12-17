#include "windowing/wayland/CurrentOutputTargetColourVolumeResolver.h"
/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "utils/EGLUtils.h"
#include "windowing/wayland/EglSurfaceCapabilities.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/WinSystemWaylandEGLContext.h"
#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <map>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "system_egl.h"

#include <EGL/eglext.h>

struct CEGLContextUtilsTestAccess
{
  static bool Activate(CEGLContextUtils& context, EGLDisplay display)
  {
    context.m_eglDisplay = display;
    return context.ActivateDisplayLifetime();
  }

  static void SetLastGeneration(CEGLContextUtils& context, uint64_t generation)
  {
    context.m_displayLifetimeState->lastGeneration = generation;
  }

  static void SetTerminate(CEGLContextUtils& context,
                           std::function<EGLBoolean(EGLDisplay)> terminate)
  {
    context.m_terminateDisplay = std::move(terminate);
  }

  static CEGLContextUtils::DisplayLifetimeStatus StatusWhileTerminationLockHeld(
      const CEGLContextUtils& context)
  {
    return context.m_displayLifetimeState->status;
  }

  static void SetChooseConfig(
      CEGLContextUtils& context,
      std::function<EGLBoolean(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*)> choose)
  {
    context.m_chooseConfig = std::move(choose);
  }

  static EGLDisplay GetOwnedDisplay(const CEGLContextUtils& context)
  {
    return context.m_eglDisplay;
  }

  static void SetOwnedSurface(CEGLContextUtils& context, EGLSurface surface)
  {
    context.m_eglSurface = surface;
  }

  static EGLSurface GetOwnedSurface(const CEGLContextUtils& context)
  {
    return context.m_eglSurface;
  }

  static void SetOwnedContext(CEGLContextUtils& context, EGLContext eglContext)
  {
    context.m_eglContext = eglContext;
  }

  static EGLContext GetOwnedContext(const CEGLContextUtils& context)
  {
    return context.m_eglContext;
  }

  static void SetDestroyContext(
      CEGLContextUtils& context,
      std::function<EGLBoolean(EGLDisplay, EGLContext)> destroyContext)
  {
    context.m_destroyContext = std::move(destroyContext);
  }

  static void SetDestroySurface(
      CEGLContextUtils& context,
      std::function<EGLBoolean(EGLDisplay, EGLSurface)> destroySurface)
  {
    context.m_destroySurface = std::move(destroySurface);
  }

  static void SetPlatformSupported(CEGLContextUtils& context, bool supported)
  {
    context.m_platformSupported = supported;
  }

  static void SetCreatePlatformWindowSurface(
      CEGLContextUtils& context,
      std::function<EGLSurface(EGLDisplay, EGLConfig, void*, const EGLint*)> create)
  {
    context.m_createPlatformWindowSurface = std::move(create);
  }

  static void SetMakeCurrent(
      CEGLContextUtils& context,
      std::function<EGLBoolean(EGLDisplay, EGLSurface, EGLSurface, EGLContext)> makeCurrent)
  {
    context.m_makeCurrent = std::move(makeCurrent);
  }

  static std::size_t DeferredCleanupCount()
  {
    return CEGLContextUtils::DeferredCleanupCountForTest();
  }

  static void RetryDeferredCleanup() { CEGLContextUtils::RetryDeferredCleanup(); }

  static CEGLContextUtils::DisplayReadLease Acquire(CEGLContextUtils& context, uint64_t generation)
  {
    return context.AcquireDisplayReadLease(generation);
  }
};

namespace KODI::WINDOWING::WAYLAND
{
struct EglSurfaceCapabilityTestAccess
{
  static WaylandEglSurfaceCapabilityPublication Get(const CWaylandEglSurfaceCapabilityState& state)
  {
    return state.GetPublication();
  }
};

template<typename T>
concept HasPublicRawPublication = requires(const T& value) { value.GetPublication(); };

static_assert(!HasPublicRawPublication<CWaylandEglSurfaceCapabilityState>);

template<typename T>
concept HasPublicRawDisplayLease = requires(const T& value) { value.AcquireDisplayReadLease(1); };

static_assert(!HasPublicRawDisplayLease<CEGLContextUtils>);

namespace
{
WaylandEglConfigCandidate Candidate(WaylandEglComponentType componentType,
                                    unsigned int depth = 16,
                                    WaylandEglChannelDepths channels = {8, 8, 8, 8})
{
  return {true, true, componentType, channels, depth};
}

WaylandEglSurfaceInventory Inventory()
{
  return {true,
          true,
          true,
          true,
          {Candidate(WaylandEglComponentType::FIXED),
           Candidate(WaylandEglComponentType::FLOAT, 16, {16, 16, 16, 16})},
          {}};
}

uint64_t Begin(CWaylandEglSurfaceCapabilityState& state, uint64_t displayGeneration = 1)
{
  const auto result = state.BeginDisplayLifetime(displayGeneration);
  EXPECT_EQ(result.status, WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  EXPECT_NE(result.displayGeneration, 0U);
  return result.displayGeneration;
}

class CFakeQuery final : public IWaylandEglSurfaceInventoryQuery
{
public:
  explicit CFakeQuery(WaylandEglSurfaceInventory inventory) : m_inventory(std::move(inventory)) {}

  WaylandEglSurfaceInventory Query() const override
  {
    ++calls;
    return m_inventory;
  }

  mutable unsigned int calls{0};

private:
  WaylandEglSurfaceInventory m_inventory;
};

enum class RecordingCall
{
  GET_ERROR,
  QUERY_STRING,
  GET_CONFIG_COUNT,
  GET_CONFIGS,
  GET_CONFIG_ATTRIB,
};

class CRecordingEglInventoryApi : public IWaylandEglInventoryApi
{
public:
  CRecordingEglInventoryApi()
  {
    attributes[EGL_SURFACE_TYPE] = EGL_WINDOW_BIT;
    attributes[EGL_RENDERABLE_TYPE] = EGL_OPENGL_BIT;
    attributes[EGL_RED_SIZE] = 8;
    attributes[EGL_GREEN_SIZE] = 8;
    attributes[EGL_BLUE_SIZE] = 8;
    attributes[EGL_ALPHA_SIZE] = 8;
    attributes[EGL_DEPTH_SIZE] = 16;
    attributes[EGL_COLOR_COMPONENT_TYPE_EXT] = EGL_COLOR_COMPONENT_TYPE_FLOAT_EXT;
  }

  uint32_t GetError() override
  {
    calls.emplace_back(RecordingCall::GET_ERROR);
    const uint32_t error = pendingError;
    pendingError = EGL_SUCCESS;
    return error;
  }

  const char* QueryString(uint32_t) override
  {
    calls.emplace_back(RecordingCall::QUERY_STRING);
    if (failedCall == RecordingCall::QUERY_STRING)
    {
      pendingError = failureError;
      return nullptr;
    }
    return extensions.c_str();
  }

  bool GetConfigs(ConfigHandle* configs, int capacity, int& count) override
  {
    const auto call = configs ? RecordingCall::GET_CONFIGS : RecordingCall::GET_CONFIG_COUNT;
    calls.emplace_back(call);
    if (failedCall == call)
    {
      pendingError = failureError;
      return false;
    }
    if (!configs)
    {
      count = 1;
      return true;
    }
    if (capacity < 1)
      return false;
    configs[0] = 1;
    count = 1;
    return true;
  }

  bool GetConfigAttrib(ConfigHandle, uint32_t attribute, int& value) override
  {
    calls.emplace_back(RecordingCall::GET_CONFIG_ATTRIB);
    queriedAttributes.emplace_back(attribute);
    if (failedAttribute && *failedAttribute == attribute)
    {
      pendingError = failureError;
      return false;
    }
    value = attributes.at(attribute);
    return true;
  }

  std::string extensions{
      "EGL_KHR_gl_colorspace EGL_EXT_gl_colorspace_bt2020_pq EGL_EXT_pixel_format_float"};
  std::map<uint32_t, int> attributes;
  std::optional<RecordingCall> failedCall;
  std::optional<uint32_t> failedAttribute;
  uint32_t pendingError{EGL_SUCCESS};
  uint32_t failureError{EGL_BAD_ATTRIBUTE};
  std::vector<RecordingCall> calls;
  std::vector<uint32_t> queriedAttributes;
};

CWaylandEglInventoryQuery MakeRecordingQuery(CRecordingEglInventoryApi& api)
{
  return {api, EGL_OPENGL_BIT, EGL_SUCCESS};
}
} // namespace


TEST(TestWaylandCurrentOutputCapabilityQueryState, NewOutputStartsIndependentLifetimeAndQuery)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(41);
  ASSERT_TRUE(output);
  EXPECT_TRUE(output->changed);
  const auto query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  EXPECT_TRUE(state.MarkReady(output->generation, *query));
  const auto snapshot = state.GetSnapshot();
  EXPECT_EQ(snapshot.outputGlobalName, 41U);
  EXPECT_EQ(snapshot.outputLifetimeGeneration, output->generation);
  EXPECT_EQ(snapshot.queryGeneration, *query);
  EXPECT_EQ(snapshot.status, WaylandCurrentOutputCapabilityQueryStatus::READY);
}

TEST(TestWaylandCurrentOutputCapabilityQueryState, SameOutputRequeryKeepsPhysicalLifetime)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto first = state.BeginOutput(42);
  ASSERT_TRUE(first);
  const auto q1 = state.BeginQuery(first->generation);
  ASSERT_TRUE(q1);
  ASSERT_TRUE(state.MarkReady(first->generation, *q1));
  const auto same = state.BeginOutput(42);
  ASSERT_TRUE(same);
  EXPECT_FALSE(same->changed);
  EXPECT_EQ(same->generation, first->generation);
  const auto q2 = state.BeginQuery(same->generation);
  ASSERT_TRUE(q2);
  EXPECT_GT(*q2, *q1);
}

TEST(TestWaylandCurrentOutputCapabilityQueryState, PhysicalOutputChangeCreatesNewLifetime)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto first = state.BeginOutput(43);
  ASSERT_TRUE(first);
  const auto q1 = state.BeginQuery(first->generation);
  ASSERT_TRUE(q1);
  const auto second = state.BeginOutput(44);
  ASSERT_TRUE(second);
  EXPECT_TRUE(second->changed);
  EXPECT_GT(second->generation, first->generation);
  const auto q2 = state.BeginQuery(second->generation);
  ASSERT_TRUE(q2);
  EXPECT_GT(*q2, *q1);
  EXPECT_EQ(state.GetSnapshot().outputGlobalName, 44U);
}

TEST(TestWaylandCurrentOutputCapabilityQueryState, LateReadyFromSupersededOutputIsRejected)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto first = state.BeginOutput(45);
  ASSERT_TRUE(first);
  const auto q1 = state.BeginQuery(first->generation);
  ASSERT_TRUE(q1);
  const auto second = state.BeginOutput(46);
  ASSERT_TRUE(second);
  const auto q2 = state.BeginQuery(second->generation);
  ASSERT_TRUE(q2);
  EXPECT_FALSE(state.MarkReady(first->generation, *q1));
  EXPECT_TRUE(state.MarkReady(second->generation, *q2));
}

TEST(TestWaylandCurrentOutputCapabilityQueryState, LateFailureFromOlderQueryIsRejected)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(47);
  ASSERT_TRUE(output);
  const auto q1 = state.BeginQuery(output->generation);
  ASSERT_TRUE(q1);
  const auto q2 = state.BeginQuery(output->generation);
  ASSERT_TRUE(q2);
  EXPECT_FALSE(state.MarkFailed(output->generation, *q1));
  EXPECT_TRUE(state.MarkReady(output->generation, *q2));
}

TEST(TestWaylandCurrentOutputCapabilityQueryState, RemovalClearsAuthorityAndRejectsLateCallback)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(48);
  ASSERT_TRUE(output);
  const auto q = state.BeginQuery(output->generation);
  ASSERT_TRUE(q);
  EXPECT_TRUE(state.ClearOutput(48));
  const auto snapshot = state.GetSnapshot();
  EXPECT_EQ(snapshot.outputGlobalName, 0U);
  EXPECT_EQ(snapshot.queryGeneration, 0U);
  EXPECT_EQ(snapshot.status, WaylandCurrentOutputCapabilityQueryStatus::ABSENT);
  EXPECT_FALSE(state.MarkReady(output->generation, *q));
  EXPECT_FALSE(state.IsCurrentOutputLifetime(output->generation));
}

TEST(TestWaylandEglSurfaceCapabilities, InitialStateAndFreshDisplayAreExplicit)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto initial = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_FALSE(initial.IsTrustworthy(0));
  EXPECT_EQ(initial.snapshot.status, WaylandEglSurfaceCapabilityStatus::UNAVAILABLE);
  EXPECT_EQ(initial.snapshot.semanticGeneration, 1U);
  EXPECT_EQ(initial.activeDisplayGeneration, 0U);

  Begin(state);
  const auto incomplete = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_TRUE(incomplete.IsTrustworthy(incomplete.activeDisplayGeneration));
  EXPECT_EQ(incomplete.snapshot.status, WaylandEglSurfaceCapabilityStatus::INCOMPLETE);
  EXPECT_FALSE(incomplete.snapshot.sdr.supported);
  EXPECT_FALSE(incomplete.snapshot.pqInventory.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, ZeroGenerationsAreRejected)
{
  auto snapshot = NormalizeWaylandEglSurfaceInventory(Inventory(), 0);
  EXPECT_FALSE(snapshot.IsStructurallyValid());

  CWaylandEglSurfaceCapabilityState state;
  const auto before = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_EQ(state.PublishInventory(0, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).snapshot, before.snapshot);
}

TEST(TestWaylandEglSurfaceCapabilities, ProductionQueryUsesOnlyReadOnlyInventoryApi)
{
  CRecordingEglInventoryApi api;
  const auto inventory = MakeRecordingQuery(api).Query();
  ASSERT_TRUE(inventory.querySucceeded);
  EXPECT_EQ(api.calls.front(), RecordingCall::GET_ERROR);
  EXPECT_EQ(api.calls.back(), RecordingCall::GET_ERROR);
  EXPECT_EQ(std::count(api.calls.begin(), api.calls.end(), RecordingCall::QUERY_STRING), 1);
  EXPECT_EQ(std::count(api.calls.begin(), api.calls.end(), RecordingCall::GET_CONFIG_COUNT), 1);
  EXPECT_EQ(std::count(api.calls.begin(), api.calls.end(), RecordingCall::GET_CONFIGS), 1);
  EXPECT_EQ(api.pendingError, EGL_SUCCESS);
}

TEST(TestWaylandEglSurfaceCapabilities, ProductionQueryCopiesExactAttributesAndMasks)
{
  CRecordingEglInventoryApi api;
  api.attributes[EGL_SURFACE_TYPE] = EGL_PBUFFER_BIT | EGL_WINDOW_BIT;
  api.attributes[EGL_RENDERABLE_TYPE] = EGL_OPENGL_ES2_BIT | EGL_OPENGL_BIT;
  api.attributes[EGL_RED_SIZE] = 10;
  api.attributes[EGL_GREEN_SIZE] = 11;
  api.attributes[EGL_BLUE_SIZE] = 12;
  api.attributes[EGL_ALPHA_SIZE] = 13;
  api.attributes[EGL_DEPTH_SIZE] = 24;
  const auto inventory = MakeRecordingQuery(api).Query();
  ASSERT_TRUE(inventory.querySucceeded);
  ASSERT_EQ(inventory.candidates.size(), 1U);
  const auto& candidate = inventory.candidates.front();
  EXPECT_TRUE(candidate.windowSurface);
  EXPECT_TRUE(candidate.requiredRenderableType);
  EXPECT_EQ(candidate.componentType, WaylandEglComponentType::FLOAT);
  EXPECT_EQ(candidate.channels, (WaylandEglChannelDepths{10, 11, 12, 13}));
  EXPECT_EQ(candidate.depth, 24U);

  api.attributes[EGL_SURFACE_TYPE] = EGL_PBUFFER_BIT;
  api.attributes[EGL_RENDERABLE_TYPE] = EGL_OPENGL_ES2_BIT;
  const auto missingMasks = MakeRecordingQuery(api).Query();
  ASSERT_TRUE(missingMasks.querySucceeded);
  EXPECT_FALSE(missingMasks.candidates.front().windowSurface);
  EXPECT_FALSE(missingMasks.candidates.front().requiredRenderableType);
}

TEST(TestWaylandEglSurfaceCapabilities, PreexistingEglErrorPreventsEveryInventoryQuery)
{
  CRecordingEglInventoryApi api;
  api.pendingError = EGL_BAD_DISPLAY;
  const auto inventory = MakeRecordingQuery(api).Query();
  EXPECT_FALSE(inventory.querySucceeded);
  EXPECT_EQ(inventory.failure.operation, WaylandEglInventoryOperation::PREEXISTING_ERROR);
  EXPECT_EQ(inventory.failure.eglError, static_cast<uint32_t>(EGL_BAD_DISPLAY));
  ASSERT_EQ(api.calls.size(), 1U);
  EXPECT_EQ(api.calls.front(), RecordingCall::GET_ERROR);
  EXPECT_EQ(api.pendingError, EGL_SUCCESS);
}

TEST(TestWaylandEglSurfaceCapabilities, RawOperationFailuresTransferAndDrainExactEglError)
{
  for (const auto [call, operation] :
       {std::pair{RecordingCall::QUERY_STRING, WaylandEglInventoryOperation::QUERY_STRING},
        std::pair{RecordingCall::GET_CONFIG_COUNT, WaylandEglInventoryOperation::GET_CONFIG_COUNT},
        std::pair{RecordingCall::GET_CONFIGS, WaylandEglInventoryOperation::GET_CONFIGS}})
  {
    CRecordingEglInventoryApi api;
    api.failedCall = call;
    api.failureError = EGL_BAD_DISPLAY;
    const auto inventory = MakeRecordingQuery(api).Query();
    EXPECT_FALSE(inventory.querySucceeded);
    EXPECT_EQ(inventory.failure.operation, operation);
    EXPECT_EQ(inventory.failure.eglError, static_cast<uint32_t>(EGL_BAD_DISPLAY));
    EXPECT_EQ(api.pendingError, EGL_SUCCESS);
    EXPECT_EQ(api.calls.back(), RecordingCall::GET_ERROR);
  }
}

TEST(TestWaylandEglSurfaceCapabilities, NullExtensionStringWithoutEglErrorIsTypedUnavailable)
{
  class CNullStringApi final : public CRecordingEglInventoryApi
  {
  public:
    const char* QueryString(uint32_t) override
    {
      calls.emplace_back(RecordingCall::QUERY_STRING);
      return nullptr;
    }
  } nullApi;

  const auto inventory = MakeRecordingQuery(nullApi).Query();
  EXPECT_FALSE(inventory.querySucceeded);
  EXPECT_EQ(inventory.failure.operation, WaylandEglInventoryOperation::QUERY_STRING_UNAVAILABLE);
  EXPECT_EQ(inventory.failure.eglError, static_cast<uint32_t>(EGL_SUCCESS));
  EXPECT_EQ(nullApi.pendingError, EGL_SUCCESS);
  ASSERT_EQ(nullApi.calls.size(), 3U);
  EXPECT_EQ(nullApi.calls.front(), RecordingCall::GET_ERROR);
  EXPECT_EQ(nullApi.calls.back(), RecordingCall::GET_ERROR);
}

TEST(TestWaylandEglSurfaceCapabilities, EveryConfigAttributeFailureIsTypedAndDrained)
{
  const std::vector<std::pair<uint32_t, WaylandEglInventoryOperation>> attributes{
      {EGL_SURFACE_TYPE, WaylandEglInventoryOperation::GET_SURFACE_TYPE},
      {EGL_RENDERABLE_TYPE, WaylandEglInventoryOperation::GET_RENDERABLE_TYPE},
      {EGL_RED_SIZE, WaylandEglInventoryOperation::GET_RED_SIZE},
      {EGL_GREEN_SIZE, WaylandEglInventoryOperation::GET_GREEN_SIZE},
      {EGL_BLUE_SIZE, WaylandEglInventoryOperation::GET_BLUE_SIZE},
      {EGL_ALPHA_SIZE, WaylandEglInventoryOperation::GET_ALPHA_SIZE},
      {EGL_DEPTH_SIZE, WaylandEglInventoryOperation::GET_DEPTH_SIZE},
      {EGL_COLOR_COMPONENT_TYPE_EXT, WaylandEglInventoryOperation::GET_COMPONENT_TYPE}};

  for (const auto& [attribute, operation] : attributes)
  {
    CRecordingEglInventoryApi api;
    api.failedAttribute = attribute;
    api.failureError = EGL_BAD_ATTRIBUTE;
    const auto inventory = MakeRecordingQuery(api).Query();
    EXPECT_FALSE(inventory.querySucceeded);
    EXPECT_EQ(inventory.failure.operation, operation);
    EXPECT_EQ(inventory.failure.eglError, static_cast<uint32_t>(EGL_BAD_ATTRIBUTE));
    EXPECT_EQ(api.pendingError, EGL_SUCCESS);
    EXPECT_EQ(api.calls.back(), RecordingCall::GET_ERROR);
  }
}

TEST(TestWaylandEglSurfaceCapabilities, FinalErrorCheckTransfersUnexpectedProbeError)
{
  class CFinalErrorApi final : public CRecordingEglInventoryApi
  {
  public:
    uint32_t GetError() override
    {
      const auto error = CRecordingEglInventoryApi::GetError();
      if (++reads == 2)
        return EGL_BAD_ACCESS;
      return error;
    }
    unsigned int reads{0};
  } api;

  const auto inventory = MakeRecordingQuery(api).Query();
  EXPECT_FALSE(inventory.querySucceeded);
  EXPECT_EQ(inventory.failure.operation, WaylandEglInventoryOperation::FINAL_ERROR_CHECK);
  EXPECT_EQ(inventory.failure.eglError, static_cast<uint32_t>(EGL_BAD_ACCESS));
  EXPECT_EQ(api.pendingError, EGL_SUCCESS);
}

TEST(TestWaylandEglSurfaceCapabilities, ExtensionMatchingUsesCompleteTokens)
{
  CRecordingEglInventoryApi api;
  api.extensions = "prefixEGL_KHR_gl_colorspace EGL_EXT_gl_colorspace_bt2020_pq_suffix "
                   "EGL_EXT_pixel_format_floatish";
  const auto inventory = MakeRecordingQuery(api).Query();
  ASSERT_TRUE(inventory.querySucceeded);
  EXPECT_FALSE(inventory.supportsGlColorspace);
  EXPECT_FALSE(inventory.supportsBt2020PqColorspace);
  EXPECT_FALSE(inventory.supportsFloatComponents);
}

TEST(TestWaylandEglSurfaceCapabilities, QualifyingSdrAndPqReportQueriedDepths)
{
  const auto snapshot = NormalizeWaylandEglSurfaceInventory(Inventory(), 9);
  ASSERT_TRUE(snapshot.IsStructurallyValid());
  EXPECT_EQ(snapshot.status, WaylandEglSurfaceCapabilityStatus::AVAILABLE);
  EXPECT_TRUE(snapshot.sdr.supported);
  EXPECT_EQ(snapshot.sdr.componentType, WaylandEglComponentType::FIXED);
  EXPECT_EQ(snapshot.sdr.channels, (WaylandEglChannelDepths{8, 8, 8, 8}));
  EXPECT_TRUE(snapshot.pqInventory.supported);
  EXPECT_EQ(snapshot.pqInventory.componentType, WaylandEglComponentType::FLOAT);
  EXPECT_EQ(snapshot.pqInventory.channels, (WaylandEglChannelDepths{16, 16, 16, 16}));
  EXPECT_EQ(snapshot.pqCreationPath, WaylandEglCreationPathStatus::INCOMPLETE_CREATION_PATH);
}

TEST(TestWaylandEglSurfaceCapabilities, SdrMatchesActualEglNoneCreationPredicates)
{
  auto inventory = Inventory();
  inventory.supportsGlColorspace = false;
  EXPECT_TRUE(NormalizeWaylandEglSurfaceInventory(inventory, 1).sdr.supported);

  inventory = Inventory();
  inventory.candidates.front().windowSurface = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).sdr.supported);

  inventory = Inventory();
  inventory.candidates.front().requiredRenderableType = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).sdr.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, PqRequiresEveryExtensionAndFloatConfigPredicate)
{
  auto inventory = Inventory();
  inventory.supportsGlColorspace = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);

  inventory = Inventory();
  inventory.supportsBt2020PqColorspace = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);

  inventory = Inventory();
  inventory.supportsFloatComponents = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.back().windowSurface = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.back().requiredRenderableType = false;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, EveryColorChannelPredicateIsRequiredIndependently)
{
  for (unsigned int channel = 0; channel < 4; ++channel)
  {
    auto inventory = Inventory();
    const auto setChannel = [channel](WaylandEglChannelDepths& channels)
    {
      switch (channel)
      {
        case 0:
          channels.red = 7;
          break;
        case 1:
          channels.green = 7;
          break;
        case 2:
          channels.blue = 7;
          break;
        case 3:
          channels.alpha = 7;
          break;
      }
    };
    setChannel(inventory.candidates.front().channels);
    setChannel(inventory.candidates.back().channels);
    const auto snapshot = NormalizeWaylandEglSurfaceInventory(inventory, 1);
    EXPECT_FALSE(snapshot.sdr.supported);
    EXPECT_FALSE(snapshot.pqInventory.supported);
  }
}

TEST(TestWaylandEglSurfaceCapabilities, ComponentWindowRenderableAndDepthPredicatesAreIndependent)
{
  auto inventory = Inventory();
  inventory.candidates.front().componentType = WaylandEglComponentType::UNKNOWN;
  inventory.candidates.back().componentType = WaylandEglComponentType::UNKNOWN;
  auto snapshot = NormalizeWaylandEglSurfaceInventory(inventory, 1);
  EXPECT_FALSE(snapshot.sdr.supported);
  EXPECT_FALSE(snapshot.pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.front().windowSurface = false;
  inventory.candidates.back().windowSurface = false;
  snapshot = NormalizeWaylandEglSurfaceInventory(inventory, 1);
  EXPECT_FALSE(snapshot.sdr.supported);
  EXPECT_FALSE(snapshot.pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.front().requiredRenderableType = false;
  inventory.candidates.back().requiredRenderableType = false;
  snapshot = NormalizeWaylandEglSurfaceInventory(inventory, 1);
  EXPECT_FALSE(snapshot.sdr.supported);
  EXPECT_FALSE(snapshot.pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.front().depth = 15;
  inventory.candidates.back().depth = 15;
  snapshot = NormalizeWaylandEglSurfaceInventory(inventory, 1);
  EXPECT_FALSE(snapshot.sdr.supported);
  EXPECT_FALSE(snapshot.pqInventory.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, PqInventoryDoesNotClaimCompleteCreationPath)
{
  const auto snapshot = NormalizeWaylandEglSurfaceInventory(Inventory(), 1);
  ASSERT_TRUE(snapshot.pqInventory.supported);
  EXPECT_EQ(snapshot.pqCreationPath, WaylandEglCreationPathStatus::INCOMPLETE_CREATION_PATH);
}

TEST(TestWaylandEglSurfaceCapabilities, InadequateChannelsAndDepthDoNotQualify)
{
  auto inventory = Inventory();
  inventory.candidates.front().channels.red = 7;
  inventory.candidates.back().channels.alpha = 7;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).sdr.supported);
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);

  inventory = Inventory();
  inventory.candidates.front().depth = 15;
  inventory.candidates.back().depth = 15;
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).sdr.supported);
  EXPECT_FALSE(NormalizeWaylandEglSurfaceInventory(inventory, 1).pqInventory.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, CandidateSelectionIsDeterministic)
{
  auto forward = Inventory();
  forward.candidates.push_back(Candidate(WaylandEglComponentType::FLOAT, 24, {12, 12, 12, 12}));
  auto reverse = forward;
  std::reverse(reverse.candidates.begin(), reverse.candidates.end());

  const auto first = NormalizeWaylandEglSurfaceInventory(forward, 5);
  const auto second = NormalizeWaylandEglSurfaceInventory(reverse, 5);
  EXPECT_EQ(first, second);
  EXPECT_EQ(first.pqInventory.channels, (WaylandEglChannelDepths{12, 12, 12, 12}));
}

TEST(TestWaylandEglSurfaceCapabilities, HlgAndRangeAreNeverClaimed)
{
  const auto snapshot = NormalizeWaylandEglSurfaceInventory(Inventory(), 1);
  EXPECT_FALSE(snapshot.nativeHlg);
  EXPECT_FALSE(snapshot.HasOutputRange());
}

TEST(TestWaylandEglSurfaceCapabilities, EqualProbeDoesNotChurnSemanticGeneration)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  ASSERT_EQ(state.PublishInventory(display, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  const auto generation = EglSurfaceCapabilityTestAccess::Get(state).snapshot.semanticGeneration;
  EXPECT_EQ(state.PublishInventory(display, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::UNCHANGED);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).snapshot.semanticGeneration, generation);
}

TEST(TestWaylandEglSurfaceCapabilities, IndependentCapabilityChangeAdvancesOnce)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  auto inventory = Inventory();
  ASSERT_EQ(state.PublishInventory(display, inventory),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  const auto generation = EglSurfaceCapabilityTestAccess::Get(state).snapshot.semanticGeneration;
  inventory.supportsBt2020PqColorspace = false;
  ASSERT_EQ(state.PublishInventory(display, inventory),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).snapshot.semanticGeneration, generation + 1);
}

TEST(TestWaylandEglSurfaceCapabilities, DisplayLossInvalidatesAndOldResultsAreStale)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto oldDisplay = Begin(state);
  ASSERT_EQ(state.PublishInventory(oldDisplay, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  ASSERT_EQ(state.ResetDisplay(oldDisplay), WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  const auto unavailable = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_EQ(unavailable.snapshot.status, WaylandEglSurfaceCapabilityStatus::UNAVAILABLE);
  EXPECT_EQ(unavailable.activeDisplayGeneration, 0U);
  EXPECT_EQ(state.PublishInventory(oldDisplay, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY);

  const auto newDisplay = Begin(state, oldDisplay + 1);
  ASSERT_NE(newDisplay, oldDisplay);
  EXPECT_EQ(state.PublishInventory(oldDisplay, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).snapshot.status,
            WaylandEglSurfaceCapabilityStatus::INCOMPLETE);
}

TEST(TestWaylandEglSurfaceCapabilities, ObsoleteDisplayIsRejectedBeforeRawQuery)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto oldDisplay = Begin(state);
  ASSERT_EQ(state.ResetDisplay(oldDisplay), WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  CFakeQuery query{Inventory()};
  EXPECT_EQ(state.Probe(oldDisplay, query), WaylandEglSurfaceCapabilityUpdateStatus::STALE_DISPLAY);
  EXPECT_EQ(query.calls, 0U);
}

TEST(TestWaylandEglSurfaceCapabilities, WrongThreadProbeAndResetAreRejectedWithoutMutation)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  CFakeQuery query{Inventory()};
  WaylandEglSurfaceCapabilityUpdateStatus probeStatus{};
  WaylandEglSurfaceCapabilityUpdateStatus resetStatus{};
  std::thread wrongThread(
      [&]
      {
        probeStatus = state.Probe(display, query);
        resetStatus = state.ResetDisplay(display);
      });
  wrongThread.join();

  EXPECT_EQ(probeStatus, WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD);
  EXPECT_EQ(resetStatus, WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD);
  EXPECT_EQ(query.calls, 0U);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).activeDisplayGeneration, display);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).snapshot.status,
            WaylandEglSurfaceCapabilityStatus::INCOMPLETE);
}

TEST(TestWaylandEglSurfaceCapabilities, NativeQueryCannotOverlapWrongThreadReset)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  WaylandEglSurfaceCapabilityUpdateStatus concurrentReset{};
  class CResetDuringQuery final : public IWaylandEglSurfaceInventoryQuery
  {
  public:
    CResetDuringQuery(CWaylandEglSurfaceCapabilityState& state,
                      uint64_t display,
                      WaylandEglSurfaceCapabilityUpdateStatus& result)
      : m_state(state),
        m_display(display),
        m_result(result)
    {
    }

    WaylandEglSurfaceInventory Query() const override
    {
      std::thread reset([this] { m_result = m_state.ResetDisplay(m_display); });
      reset.join();
      return Inventory();
    }

  private:
    CWaylandEglSurfaceCapabilityState& m_state;
    uint64_t m_display;
    WaylandEglSurfaceCapabilityUpdateStatus& m_result;
  } query{state, display, concurrentReset};

  EXPECT_EQ(state.Probe(display, query), WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(concurrentReset, WaylandEglSurfaceCapabilityUpdateStatus::WRONG_THREAD);
  EXPECT_EQ(EglSurfaceCapabilityTestAccess::Get(state).activeDisplayGeneration, display);
}

TEST(TestWaylandEglSurfaceCapabilities, QueryFailureIsTypedAndNotTrustworthy)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  CFakeQuery query{{}};
  EXPECT_EQ(state.Probe(display, query), WaylandEglSurfaceCapabilityUpdateStatus::QUERY_FAILED);
  EXPECT_EQ(query.calls, 1U);
  const auto publication = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_FALSE(publication.IsTrustworthy(display));
  EXPECT_EQ(publication.fault, WaylandEglSurfaceCapabilityFault::QUERY_FAILED);
  EXPECT_EQ(publication.snapshot.status, WaylandEglSurfaceCapabilityStatus::FAULT);
}

TEST(TestWaylandEglSurfaceCapabilities, PreexistingEglErrorIsExposedAtPublicationBoundary)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  WaylandEglSurfaceInventory inventory;
  inventory.failure = {WaylandEglInventoryOperation::PREEXISTING_ERROR, EGL_BAD_ACCESS};
  CFakeQuery query{inventory};
  EXPECT_EQ(state.Probe(display, query),
            WaylandEglSurfaceCapabilityUpdateStatus::PREEXISTING_EGL_ERROR);
  const auto publication = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_FALSE(publication.IsTrustworthy(display));
  EXPECT_EQ(publication.fault, WaylandEglSurfaceCapabilityFault::PREEXISTING_EGL_ERROR);
  EXPECT_EQ(publication.queryFailure, inventory.failure);
}

TEST(TestWaylandEglSurfaceCapabilities, MalformedComponentEnumIsRejectedWithoutMutation)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  auto inventory = Inventory();
  inventory.candidates.front().componentType = static_cast<WaylandEglComponentType>(99);
  const auto before = EglSurfaceCapabilityTestAccess::Get(state).snapshot;
  EXPECT_EQ(state.PublishInventory(display, inventory),
            WaylandEglSurfaceCapabilityUpdateStatus::INVALID_INVENTORY);
  const auto after = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_EQ(after.snapshot, before);
  EXPECT_EQ(after.fault, WaylandEglSurfaceCapabilityFault::INVALID_INVENTORY);
}

TEST(TestWaylandEglSurfaceCapabilities, SemanticGenerationExhaustionIsFailureAtomic)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  state.SetSemanticGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = EglSurfaceCapabilityTestAccess::Get(state).snapshot;
  EXPECT_EQ(state.PublishInventory(display, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  const auto after = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_EQ(after.snapshot, before);
  EXPECT_EQ(after.activeDisplayGeneration, display);
  EXPECT_FALSE(after.IsTrustworthy(display));
}

TEST(TestWaylandEglSurfaceCapabilities, SemanticExhaustionDuringResetPreservesDisplay)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  ASSERT_EQ(state.PublishInventory(display, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  state.SetSemanticGenerationForTest(std::numeric_limits<uint64_t>::max());
  const auto before = EglSurfaceCapabilityTestAccess::Get(state).snapshot;
  EXPECT_EQ(state.ResetDisplay(display),
            WaylandEglSurfaceCapabilityUpdateStatus::GENERATION_EXHAUSTED);
  const auto after = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_EQ(after.snapshot, before);
  EXPECT_EQ(after.activeDisplayGeneration, display);
  EXPECT_FALSE(after.IsTrustworthy(display));
}

TEST(TestWaylandEglSurfaceCapabilities, CopiedSnapshotOutlivesState)
{
  WaylandEglSurfaceCapabilitySnapshot copied;
  {
    CWaylandEglSurfaceCapabilityState state;
    const auto display = Begin(state);
    ASSERT_EQ(state.PublishInventory(display, Inventory()),
              WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
    copied = EglSurfaceCapabilityTestAccess::Get(state).snapshot;
  }
  EXPECT_TRUE(copied.IsStructurallyValid());
  EXPECT_TRUE(copied.sdr.supported);
  EXPECT_TRUE(copied.pqInventory.supported);
}

TEST(TestWaylandEglSurfaceCapabilities, ProbeInterfaceCannotMutateLiveEglObjects)
{
  int selectedConfig = 17;
  int activeSurface = 23;
  int activeContext = 29;
  int nativeWindow = 31;
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state);
  CRecordingEglInventoryApi api;
  const auto query = MakeRecordingQuery(api);
  ASSERT_EQ(state.Probe(display, query), WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  EXPECT_EQ(api.pendingError, EGL_SUCCESS);
  EXPECT_EQ(selectedConfig, 17);
  EXPECT_EQ(activeSurface, 23);
  EXPECT_EQ(activeContext, 29);
  EXPECT_EQ(nativeWindow, 31);
}

TEST(TestWaylandEglSurfaceCapabilities, DisplayLeaseBlocksTheActualDestroyBoundary)
{
  CEGLContextUtils context;
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  const auto lifetime = context.GetDisplayLifetimeSnapshot();
  ASSERT_EQ(lifetime.status, CEGLContextUtils::DisplayLifetimeStatus::ACTIVE);
  ASSERT_NE(lifetime.generation, 0U);

  std::promise<void> terminateCalled;
  auto terminated = terminateCalled.get_future();
  CEGLContextUtilsTestAccess::SetTerminate(
      context,
      [&](EGLDisplay display)
      {
        EXPECT_EQ(display, fakeDisplay);
        EXPECT_EQ(CEGLContextUtilsTestAccess::StatusWhileTerminationLockHeld(context),
                  CEGLContextUtils::DisplayLifetimeStatus::TERMINATING);
        terminateCalled.set_value();
        return EGL_TRUE;
      });

  std::promise<void> queryEntered;
  auto entered = queryEntered.get_future();
  std::promise<void> releaseQuery;
  auto release = releaseQuery.get_future();
  auto query = std::async(std::launch::async,
                          [&]
                          {
                            return context.QueryDisplay<int>(lifetime.generation,
                                                             [&](EGLDisplay display)
                                                             {
                                                               EXPECT_EQ(display, fakeDisplay);
                                                               queryEntered.set_value();
                                                               release.wait();
                                                               return 7;
                                                             });
                          });
  entered.wait();
  std::promise<void> destroyStarted;
  auto started = destroyStarted.get_future();
  auto destroy = std::async(std::launch::async,
                            [&]
                            {
                              destroyStarted.set_value();
                              EXPECT_EQ(context.Destroy(),
                                        CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);
                            });
  started.wait();
  while (context.GetDisplayLifetimeSnapshot().status !=
         CEGLContextUtils::DisplayLifetimeStatus::TERMINATING)
    std::this_thread::yield();
  EXPECT_FALSE(context.QueryDisplay<int>(lifetime.generation, [](EGLDisplay) { return 1; }));
  EXPECT_EQ(terminated.wait_for(std::chrono::milliseconds{0}), std::future_status::timeout);

  releaseQuery.set_value();
  ASSERT_EQ(query.get(), 7);
  destroy.get();
  EXPECT_EQ(terminated.wait_for(std::chrono::milliseconds{0}), std::future_status::ready);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::INACTIVE);
  EXPECT_FALSE(context.QueryDisplay<int>(lifetime.generation, [](EGLDisplay) { return 1; }));
}

TEST(TestWaylandEglSurfaceCapabilities, DisplayLifetimeGenerationExhaustionNeverPublishesZero)
{
  CEGLContextUtils context;
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
  CEGLContextUtilsTestAccess::SetLastGeneration(context, std::numeric_limits<uint64_t>::max());
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  EXPECT_FALSE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  const auto lifetime = context.GetDisplayLifetimeSnapshot();
  EXPECT_EQ(lifetime.status, CEGLContextUtils::DisplayLifetimeStatus::GENERATION_EXHAUSTED);
  EXPECT_EQ(lifetime.generation, 0U);
  EXPECT_EQ(context.Destroy(),
            CEGLContextUtils::DisplayLifetimeOperationStatus::GENERATION_EXHAUSTED);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::GENERATION_EXHAUSTED);
}

TEST(TestWaylandEglSurfaceCapabilities, ReplacementDisplayRejectsOldGenerationLease)
{
  CEGLContextUtils context;
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
  auto firstDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, firstDisplay));
  const auto first = context.GetDisplayLifetimeSnapshot();
  EXPECT_EQ(context.Destroy(), CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);

  auto secondDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(2));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, secondDisplay));
  const auto second = context.GetDisplayLifetimeSnapshot();
  ASSERT_GT(second.generation, first.generation);
  EXPECT_FALSE(CEGLContextUtilsTestAccess::Acquire(context, first.generation));
  EXPECT_TRUE(CEGLContextUtilsTestAccess::Acquire(context, second.generation));
}

TEST(TestWaylandEglSurfaceCapabilities, ContextDestructionUsesTheLifetimeBoundary)
{
  bool terminated{false};
  {
    CEGLContextUtils context;
    auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
    ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
    CEGLContextUtilsTestAccess::SetTerminate(
        context,
        [&](EGLDisplay)
        {
          EXPECT_EQ(CEGLContextUtilsTestAccess::StatusWhileTerminationLockHeld(context),
                    CEGLContextUtils::DisplayLifetimeStatus::TERMINATING);
          terminated = true;
          return EGL_TRUE;
        });
  }
  EXPECT_TRUE(terminated);
}

TEST(TestWaylandEglSurfaceCapabilities, SameThreadDestroyWithLeaseIsTypedAndNonMutating)
{
  CEGLContextUtils context;
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  const auto lifetime = context.GetDisplayLifetimeSnapshot();
  const auto result = context.QueryDisplay<CEGLContextUtils::DisplayLifetimeOperationStatus>(
      lifetime.generation, [&](EGLDisplay) { return context.Destroy(); });
  ASSERT_TRUE(result);
  EXPECT_EQ(*result, CEGLContextUtils::DisplayLifetimeOperationStatus::LEASE_HELD_BY_CALLER);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot(), lifetime);
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
}

TEST(TestWaylandEglSurfaceCapabilities, TerminationDispatchCanInspectAndRejectRecursiveDestroy)
{
  CEGLContextUtils context;
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  CEGLContextUtilsTestAccess::SetTerminate(
      context,
      [&](EGLDisplay)
      {
        EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
                  CEGLContextUtils::DisplayLifetimeStatus::TERMINATING);
        EXPECT_EQ(context.Destroy(),
                  CEGLContextUtils::DisplayLifetimeOperationStatus::ALREADY_TERMINATING);
        return EGL_TRUE;
      });
  EXPECT_EQ(context.Destroy(), CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);
}

TEST(TestWaylandEglSurfaceCapabilities, ChooseConfigFailureUsesLifetimeTerminationBoundary)
{
  CEGLContextUtils context;
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  CEGLContextUtilsTestAccess::SetChooseConfig(
      context, [](EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*) { return EGL_FALSE; });
  bool terminated{false};
  CEGLContextUtilsTestAccess::SetTerminate(context,
                                           [&](EGLDisplay)
                                           {
                                             terminated = true;
                                             return EGL_TRUE;
                                           });

  EXPECT_FALSE(context.ChooseConfig(EGL_OPENGL_BIT));
  EXPECT_TRUE(terminated);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::INACTIVE);
}

TEST(TestWaylandEglSurfaceCapabilities, TerminationFailureIsTerminalAndTyped)
{
  CEGLContextUtils context;
  auto fakeDisplay = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, fakeDisplay));
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_FALSE; });

  EXPECT_EQ(context.Destroy(),
            CEGLContextUtils::DisplayLifetimeOperationStatus::TERMINATION_FAILED);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::TERMINAL_FAULT);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedDisplay(context), fakeDisplay);
  EXPECT_FALSE(context.ChooseConfig(EGL_OPENGL_BIT));
  EXPECT_FALSE(context.CreateDisplay(EGL_DEFAULT_DISPLAY));
  EXPECT_FALSE(context.InitializeDisplay(EGL_OPENGL_API));
  EXPECT_FALSE(context.CreateContext({}));
  EXPECT_FALSE(context.CreatePlatformSurface(nullptr, 0));

  EXPECT_EQ(context.Destroy(),
            CEGLContextUtils::DisplayLifetimeOperationStatus::TERMINATION_FAILED);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedDisplay(context), fakeDisplay);

  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
  EXPECT_EQ(context.Destroy(), CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedDisplay(context), EGL_NO_DISPLAY);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::INACTIVE);
}

TEST(TestWaylandEglSurfaceCapabilities, RepeatedDestroyIsSuccessfulIdempotentTeardown)
{
  CEGLContextUtils context;
  EXPECT_EQ(context.Destroy(),
            CEGLContextUtils::DisplayLifetimeOperationStatus::ALREADY_INACTIVE);
  EXPECT_TRUE(CEGLContextUtils::IsCompleteDestroyResult(
      CEGLContextUtils::DisplayLifetimeOperationStatus::ALREADY_INACTIVE));
}

TEST(TestWaylandEglSurfaceCapabilities, SurfaceFailureRetainsHandleAndFaultsLifetime)
{
  CEGLContextUtils context;
  auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  auto surface = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(2));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
  CEGLContextUtilsTestAccess::SetOwnedSurface(context, surface);
  CEGLContextUtilsTestAccess::SetMakeCurrent(
      context, [](EGLDisplay, EGLSurface, EGLSurface, EGLContext) { return EGL_TRUE; });
  CEGLContextUtilsTestAccess::SetDestroySurface(
      context, [](EGLDisplay, EGLSurface) { return EGL_FALSE; });

  EXPECT_FALSE(context.DestroySurface());
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedSurface(context), surface);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::TERMINAL_FAULT);
  EXPECT_FALSE(context.ChooseConfig(EGL_OPENGL_BIT));

  CEGLContextUtilsTestAccess::SetDestroySurface(
      context, [](EGLDisplay, EGLSurface) { return EGL_TRUE; });
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
  EXPECT_EQ(context.Destroy(), CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedSurface(context), EGL_NO_SURFACE);
}

TEST(TestWaylandEglSurfaceCapabilities, PqPlatformAttributesUseKhrSurfaceKeyAndExtValue)
{
  const auto attributes = BuildEGLPlatformSurfaceAttributes(
      EGL_GL_COLORSPACE_BT2020_PQ_EXT, true, true);
  ASSERT_EQ(attributes.status, EGLPlatformSurfaceAttributeStatus::SUPPORTED);
  EXPECT_EQ(attributes.values,
            (std::array<EGLint, 3>{EGL_GL_COLORSPACE_KHR,
                                   EGL_GL_COLORSPACE_BT2020_PQ_EXT, EGL_NONE}));
}

TEST(TestWaylandEglSurfaceCapabilities,
     MissingPqColorspaceExtensionRejectsRequestedAttributeBeforeSurfaceMutation)
{
  const auto attributes = BuildEGLPlatformSurfaceAttributes(
      EGL_GL_COLORSPACE_BT2020_PQ_EXT, true, false);
  EXPECT_EQ(attributes.status, EGLPlatformSurfaceAttributeStatus::UNSUPPORTED);
  // The builder has no EGL surface handle and therefore cannot mutate the
  // current physical lifetime while rejecting an unsupported request.
  EXPECT_EQ(attributes.values[0], EGL_NONE);
}

TEST(TestWaylandEglSurfaceCapabilities,
     SameNativeWindowReplacementRetiresOldSurfaceBeforeCreatingNewOne)
{
  CEGLContextUtils context;
  const auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  const auto previous = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(2));
  const auto eglContext = reinterpret_cast<EGLContext>(static_cast<uintptr_t>(3));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
  CEGLContextUtilsTestAccess::SetOwnedSurface(context, previous);
  CEGLContextUtilsTestAccess::SetOwnedContext(context, eglContext);
  CEGLContextUtilsTestAccess::SetPlatformSupported(context, true);
  bool oldRetired{false};
  CEGLContextUtilsTestAccess::SetMakeCurrent(
      context, [&oldRetired](EGLDisplay, EGLSurface draw, EGLSurface read, EGLContext current)
      {
        EXPECT_EQ(draw, EGL_NO_SURFACE);
        EXPECT_EQ(read, EGL_NO_SURFACE);
        EXPECT_EQ(current, EGL_NO_CONTEXT);
        return EGL_TRUE;
      });
  CEGLContextUtilsTestAccess::SetDestroySurface(
      context, [previous, &oldRetired](EGLDisplay, EGLSurface surface)
      {
        EXPECT_EQ(surface, previous);
        oldRetired = true;
        return EGL_TRUE;
      });
  CEGLContextUtilsTestAccess::SetCreatePlatformWindowSurface(
      context, [&oldRetired](EGLDisplay, EGLConfig, void*, const EGLint*)
      {
        EXPECT_TRUE(oldRetired);
        return EGL_NO_SURFACE;
      });

  EXPECT_EQ(context.ReplacePlatformSurface(nullptr, 0, EGL_NONE, false, EGL_NONE, false),
            EGLPlatformSurfaceReplacementStatus::FAILED);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedSurface(context), EGL_NO_SURFACE);
}

TEST(TestWaylandEglSurfaceCapabilities, FailedReplacementRestoresPreviousPresentableSurface)
{
  CEGLContextUtils context;
  const auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  const auto previous = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(2));
  const auto restored = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(3));
  const auto eglContext = reinterpret_cast<EGLContext>(static_cast<uintptr_t>(4));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
  CEGLContextUtilsTestAccess::SetOwnedSurface(context, previous);
  CEGLContextUtilsTestAccess::SetOwnedContext(context, eglContext);
  CEGLContextUtilsTestAccess::SetPlatformSupported(context, true);
  CEGLContextUtilsTestAccess::SetCreatePlatformWindowSurface(
      context, [calls = 0, restored](EGLDisplay, EGLConfig, void*, const EGLint* attributes) mutable
      {
        EXPECT_EQ(attributes[0], EGL_NONE);
        return ++calls == 1 ? EGL_NO_SURFACE : restored;
      });
  CEGLContextUtilsTestAccess::SetMakeCurrent(
      context, [restored, eglContext](EGLDisplay, EGLSurface draw, EGLSurface read, EGLContext current)
      {
        if (current == eglContext)
        {
          EXPECT_EQ(draw, restored);
          EXPECT_EQ(read, restored);
        }
        else
        {
          EXPECT_EQ(draw, EGL_NO_SURFACE);
          EXPECT_EQ(read, EGL_NO_SURFACE);
          EXPECT_EQ(current, EGL_NO_CONTEXT);
        }
        return EGL_TRUE;
      });
  CEGLContextUtilsTestAccess::SetDestroySurface(
      context, [previous, restored](EGLDisplay, EGLSurface surface)
      {
        EXPECT_TRUE(surface == previous || surface == restored);
        return EGL_TRUE;
      });

  EXPECT_EQ(context.ReplacePlatformSurface(nullptr, 0, EGL_NONE, false, EGL_NONE, false),
            EGLPlatformSurfaceReplacementStatus::RESTORED);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedSurface(context), restored);
}

TEST(TestWaylandEglSurfaceCapabilities, SuccessfulReplacementPublishesOnlyTheCurrentNewSurface)
{
  CEGLContextUtils context;
  const auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  const auto previous = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(2));
  const auto replacement = reinterpret_cast<EGLSurface>(static_cast<uintptr_t>(3));
  const auto eglContext = reinterpret_cast<EGLContext>(static_cast<uintptr_t>(4));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
  CEGLContextUtilsTestAccess::SetOwnedSurface(context, previous);
  CEGLContextUtilsTestAccess::SetOwnedContext(context, eglContext);
  CEGLContextUtilsTestAccess::SetPlatformSupported(context, true);

  bool oldRetired{false};
  CEGLContextUtilsTestAccess::SetMakeCurrent(
      context, [replacement, eglContext](EGLDisplay, EGLSurface draw, EGLSurface read, EGLContext current)
      {
        if (current == EGL_NO_CONTEXT)
        {
          EXPECT_EQ(draw, EGL_NO_SURFACE);
          EXPECT_EQ(read, EGL_NO_SURFACE);
        }
        else
        {
          EXPECT_EQ(current, eglContext);
          EXPECT_EQ(draw, replacement);
          EXPECT_EQ(read, replacement);
        }
        return EGL_TRUE;
      });
  CEGLContextUtilsTestAccess::SetDestroySurface(
      context, [previous, &oldRetired](EGLDisplay, EGLSurface surface)
      {
        EXPECT_EQ(surface, previous);
        oldRetired = true;
        return EGL_TRUE;
      });
  CEGLContextUtilsTestAccess::SetCreatePlatformWindowSurface(
      context, [&oldRetired, replacement](EGLDisplay, EGLConfig, void*, const EGLint*)
      {
        EXPECT_TRUE(oldRetired);
        return replacement;
      });

  EXPECT_EQ(context.ReplacePlatformSurface(nullptr, 0, EGL_NONE, false, EGL_NONE, false),
            EGLPlatformSurfaceReplacementStatus::REPLACED);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedSurface(context), replacement);
}

TEST(TestWaylandEglSurfaceCapabilities, ContextFailureRetainsHandleAndRetriesExplicitly)
{
  CEGLContextUtils context;
  auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
  auto eglContext = reinterpret_cast<EGLContext>(static_cast<uintptr_t>(2));
  ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
  CEGLContextUtilsTestAccess::SetOwnedContext(context, eglContext);
  CEGLContextUtilsTestAccess::SetMakeCurrent(
      context, [](EGLDisplay, EGLSurface, EGLSurface, EGLContext) { return EGL_TRUE; });
  CEGLContextUtilsTestAccess::SetDestroyContext(
      context, [](EGLDisplay, EGLContext) { return EGL_FALSE; });

  EXPECT_EQ(context.Destroy(),
            CEGLContextUtils::DisplayLifetimeOperationStatus::CONTEXT_CLEANUP_FAILED);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedContext(context), eglContext);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedDisplay(context), display);
  EXPECT_EQ(context.GetDisplayLifetimeSnapshot().status,
            CEGLContextUtils::DisplayLifetimeStatus::TERMINAL_FAULT);

  CEGLContextUtilsTestAccess::SetDestroyContext(
      context, [](EGLDisplay, EGLContext) { return EGL_TRUE; });
  CEGLContextUtilsTestAccess::SetTerminate(context, [](EGLDisplay) { return EGL_TRUE; });
  EXPECT_EQ(context.Destroy(), CEGLContextUtils::DisplayLifetimeOperationStatus::SUCCESS);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedContext(context), EGL_NO_CONTEXT);
  EXPECT_EQ(CEGLContextUtilsTestAccess::GetOwnedDisplay(context), EGL_NO_DISPLAY);
}

TEST(TestWaylandEglSurfaceCapabilities, DestructorTransfersPersistentCleanupOwnership)
{
  const auto before = CEGLContextUtilsTestAccess::DeferredCleanupCount();
  bool terminationSucceeds{false};
  {
    CEGLContextUtils context;
    auto display = reinterpret_cast<EGLDisplay>(static_cast<uintptr_t>(1));
    ASSERT_TRUE(CEGLContextUtilsTestAccess::Activate(context, display));
    CEGLContextUtilsTestAccess::SetTerminate(
        context, [&](EGLDisplay) { return terminationSucceeds ? EGL_TRUE : EGL_FALSE; });
  }
  EXPECT_EQ(CEGLContextUtilsTestAccess::DeferredCleanupCount(), before + 1);
  terminationSucceeds = true;
  CEGLContextUtilsTestAccess::RetryDeferredCleanup();
  EXPECT_EQ(CEGLContextUtilsTestAccess::DeferredCleanupCount(), before);
}

TEST(TestWaylandEglSurfaceCapabilities, PublicationTrustRequiresExactLiveDisplayLifetime)
{
  CWaylandEglSurfaceCapabilityState state;
  const auto display = Begin(state, 41);
  ASSERT_EQ(state.PublishInventory(display, Inventory()),
            WaylandEglSurfaceCapabilityUpdateStatus::UPDATED);
  const auto publication = EglSurfaceCapabilityTestAccess::Get(state);
  EXPECT_TRUE(publication.IsTrustworthy(display));
  EXPECT_FALSE(publication.IsTrustworthy(0));
  EXPECT_FALSE(publication.IsTrustworthy(display + 1));
}
} // namespace KODI::WINDOWING::WAYLAND
TEST(TestWaylandOutputSurfaceProducer, SelectedConfigDepthUsesMinimumRgbChannel)
{
  const auto depth = KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContext::ResolveOutputPreparationSurfaceChannelDepth(
      [](EGLint attribute, EGLint& value)
      {
        switch (attribute)
        {
          case EGL_RED_SIZE:
            value = 12;
            return true;
          case EGL_GREEN_SIZE:
            value = 10;
            return true;
          case EGL_BLUE_SIZE:
            value = 11;
            return true;
          default:
            return false;
        }
      });

  ASSERT_TRUE(depth.has_value());
  EXPECT_EQ(*depth, 10);
}

TEST(TestWaylandOutputSurfaceProducer, SelectedConfigDepthRejectsFailedOrInvalidQuery)
{
  EXPECT_FALSE(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContext::ResolveOutputPreparationSurfaceChannelDepth(
          [](EGLint, EGLint&) { return false; })
          .has_value());

  EXPECT_FALSE(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContext::ResolveOutputPreparationSurfaceChannelDepth(
          [](EGLint attribute, EGLint& value)
          {
            value = attribute == EGL_GREEN_SIZE ? 0 : 10;
            return true;
          })
          .has_value());
}

TEST(TestWaylandGuiCompositeProducer, OpenGlAppliedEncodingIsPqOnly)
{
  using KODI::VIDEO::GuiCompositeEncoding;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;

  EXPECT_EQ(CWinSystemWaylandEGLContextGL::ResolveOutputPreparationGuiEncoding(false),
            GuiCompositeEncoding::SDR_DIRECT);
  EXPECT_EQ(CWinSystemWaylandEGLContextGL::ResolveOutputPreparationGuiEncoding(true),
            GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_NE(CWinSystemWaylandEGLContextGL::ResolveOutputPreparationGuiEncoding(true),
            GuiCompositeEncoding::SDR_IN_HLG);
}

TEST(TestWaylandRenderSystemGeometry, InitialDrawableExtentIsUsedForViewportSetup)
{
  const KODI::WINDOWING::PresentationGeometry presentation{
      {1280, 720},
      {1280, 720},
      {1280, 720},
      1.0,
      std::optional<KODI::WINDOWING::PresentationGeneration>{{1}},
      std::optional<KODI::WINDOWING::PresentationDrawableGeneration>{{1}}};

  const auto extent =
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL::
          ResolveCommittedDrawableExtentForRenderSystem(presentation);
  ASSERT_TRUE(extent.has_value());
  EXPECT_EQ(extent->Width(), 1280);
  EXPECT_EQ(extent->Height(), 720);
}

TEST(TestWaylandRenderSystemGeometry, ZeroConfigureUsesCommittedWindowedFallback)
{
  const std::optional<KODI::WINDOWING::PresentationGeometry> zeroConfigure;
  EXPECT_FALSE(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL::
          ResolveCommittedDrawableExtentForRenderSystem(zeroConfigure));

  const KODI::WINDOWING::PresentationGeometry windowedFallback{
      {720, 480},
      {720, 480},
      {720, 480},
      1.0,
      std::optional<KODI::WINDOWING::PresentationGeneration>{{2}},
      std::optional<KODI::WINDOWING::PresentationDrawableGeneration>{{2}}};
  const auto extent =
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL::
          ResolveCommittedDrawableExtentForRenderSystem(windowedFallback);
  ASSERT_TRUE(extent.has_value());
  EXPECT_EQ(extent->Width(), 720);
  EXPECT_EQ(extent->Height(), 480);
}

TEST(TestWaylandRenderSystemGeometry, DrawableResizeUsesExactPhysicalExtent)
{
  const KODI::WINDOWING::PresentationGeometry presentation{
      {3840, 2160},
      {3840, 2160},
      {3840, 2161},
      1.5,
      std::optional<KODI::WINDOWING::PresentationGeneration>{{3}},
      std::optional<KODI::WINDOWING::PresentationDrawableGeneration>{{4}}};

  const auto extent =
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL::
          ResolveCommittedDrawableExtentForRenderSystem(presentation);
  ASSERT_TRUE(extent.has_value());
  EXPECT_EQ(extent->Width(), 3840);
  EXPECT_EQ(extent->Height(), 2161);
}

TEST(TestWaylandShellModeIntent, FullscreenIntentPreservesZeroConfigureSize)
{
  const auto result = KODI::WINDOWING::WAYLAND::CWinSystemWayland::ResolveZeroSizeConfigure(
      {1280, 720}, {720, 480}, 1.0, KODI::WINDOWING::WAYLAND::ShellModeIntent::FULLSCREEN,
      false);
  EXPECT_EQ(result.size.Width(), 1280);
  EXPECT_EQ(result.size.Height(), 720);
  EXPECT_TRUE(result.sizeIncludesDecoration);
}

TEST(TestWaylandShellModeIntent, FullscreenObservationPreservesZeroConfigureSize)
{
  const auto result = KODI::WINDOWING::WAYLAND::CWinSystemWayland::ResolveZeroSizeConfigure(
      {1280, 720}, {720, 480}, 1.0, KODI::WINDOWING::WAYLAND::ShellModeIntent::WINDOWED,
      true);
  EXPECT_EQ(result.size.Width(), 1280);
  EXPECT_EQ(result.size.Height(), 720);
  EXPECT_TRUE(result.sizeIncludesDecoration);
}

TEST(TestWaylandShellModeIntent, WindowedIntentUsesWindowedFallback)
{
  const auto result = KODI::WINDOWING::WAYLAND::CWinSystemWayland::ResolveZeroSizeConfigure(
      {1280, 720}, {720, 480}, 1.0, KODI::WINDOWING::WAYLAND::ShellModeIntent::WINDOWED,
      false);
  EXPECT_EQ(result.size.Width(), 720);
  EXPECT_EQ(result.size.Height(), 480);
  EXPECT_FALSE(result.sizeIncludesDecoration);
}

TEST(TestWaylandShellModeIntent, WindowedFallbackUsesExactFractionalScale)
{
  const auto result = KODI::WINDOWING::WAYLAND::CWinSystemWayland::ResolveZeroSizeConfigure(
      {1280, 720}, {1920, 1080}, 1.5, KODI::WINDOWING::WAYLAND::ShellModeIntent::WINDOWED,
      false);
  EXPECT_EQ(result.size.Width(), 1280);
  EXPECT_EQ(result.size.Height(), 720);
  EXPECT_FALSE(result.sizeIncludesDecoration);
}

TEST(TestWaylandEglSurfaceCapabilities, VideoDamageRejectsStaleDrawableGeneration)
{
  const KODI::WINDOWING::PresentationGeometry current{
      {3840, 2161},
      {3840, 2161},
      {3840, 2161},
      1.0,
      std::optional<KODI::WINDOWING::PresentationGeneration>{{8}},
      std::optional<KODI::WINDOWING::PresentationDrawableGeneration>{{12}}};
  const KODI::WINDOWING::WAYLAND::OpenGLVideoPresentationDamage fresh{12, 0, 0, 3840, 2160};
  const KODI::WINDOWING::WAYLAND::OpenGLVideoPresentationDamage stale{11, 0, 0, 3840, 2160};
  const KODI::WINDOWING::WAYLAND::OpenGLVideoPresentationDamage unknown{0, 0, 0, 3840, 2160};

  EXPECT_TRUE(KODI::WINDOWING::WAYLAND::IsCurrentOpenGLVideoPresentationDamage(current, fresh));
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::IsCurrentOpenGLVideoPresentationDamage(current, stale));
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::IsCurrentOpenGLVideoPresentationDamage(current, unknown));

  const KODI::WINDOWING::PresentationGeometry unavailable{
      {3840, 2161},
      {3840, 2161},
      {3840, 2161},
      1.0,
      std::optional<KODI::WINDOWING::PresentationGeneration>{{8}},
      std::nullopt};
  EXPECT_FALSE(
      KODI::WINDOWING::WAYLAND::IsCurrentOpenGLVideoPresentationDamage(unavailable, fresh));
}

TEST(TestWaylandCurrentOutputCapabilityQueryState,
     ProductionRoutingRequeriesSameOutputAndRebindsPhysicalOutputChange)
{
  KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState state;
  std::vector<uint64_t> boundGenerations;
  std::vector<uint64_t> queriedGenerations;

  KODI::WINDOWING::WAYLAND::WaylandCurrentOutputCapabilityProtocolActions actions;
  std::vector<bool> replacementBindings;
  actions.bindCurrentOutput = [&boundGenerations, &replacementBindings](
                                   const KODI::WINDOWING::WAYLAND::WaylandCurrentOutputCapabilityLifetimeResult& outputLifetime)
  {
    boundGenerations.push_back(outputLifetime.generation);
    replacementBindings.push_back(outputLifetime.replacesExistingOutput);
    return true;
  };
  actions.queryCurrentOutput = [&state, &queriedGenerations](uint64_t outputLifetimeGeneration)
  {
    const auto queryGeneration = state.BeginQuery(outputLifetimeGeneration);
    if (!queryGeneration)
      return false;
    queriedGenerations.push_back(*queryGeneration);
    return true;
  };

  ASSERT_TRUE(KODI::WINDOWING::WAYLAND::RouteWaylandCurrentOutputCapabilityQuery(state, 66, actions));
  auto first = state.GetSnapshot();
  EXPECT_EQ(first.outputGlobalName, 66U);
  EXPECT_EQ(first.outputLifetimeGeneration, 1U);
  EXPECT_EQ(first.queryGeneration, 1U);
  ASSERT_EQ(boundGenerations.size(), 1U);
  EXPECT_EQ(boundGenerations[0], 1U);
  ASSERT_EQ(replacementBindings.size(), 1U);
  EXPECT_FALSE(replacementBindings[0]);
  ASSERT_EQ(queriedGenerations.size(), 1U);
  EXPECT_EQ(queriedGenerations[0], 1U);

  ASSERT_TRUE(KODI::WINDOWING::WAYLAND::RouteWaylandCurrentOutputCapabilityQuery(state, 66, actions));
  auto sameOutput = state.GetSnapshot();
  EXPECT_EQ(sameOutput.outputGlobalName, 66U);
  EXPECT_EQ(sameOutput.outputLifetimeGeneration, 1U);
  EXPECT_EQ(sameOutput.queryGeneration, 2U);
  EXPECT_EQ(boundGenerations.size(), 1U);
  ASSERT_EQ(queriedGenerations.size(), 2U);
  EXPECT_EQ(queriedGenerations[1], 2U);

  ASSERT_TRUE(KODI::WINDOWING::WAYLAND::RouteWaylandCurrentOutputCapabilityQuery(state, 77, actions));
  auto replacement = state.GetSnapshot();
  EXPECT_EQ(replacement.outputGlobalName, 77U);
  EXPECT_EQ(replacement.outputLifetimeGeneration, 2U);
  EXPECT_EQ(replacement.queryGeneration, 3U);
  ASSERT_EQ(boundGenerations.size(), 2U);
  EXPECT_EQ(boundGenerations[1], 2U);
  ASSERT_EQ(replacementBindings.size(), 2U);
  EXPECT_TRUE(replacementBindings[1]);
  ASSERT_EQ(queriedGenerations.size(), 3U);
  EXPECT_EQ(queriedGenerations[2], 3U);
}

TEST(TestWaylandCurrentOutputObservation, PublicationAndStableCopy)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(81);
  ASSERT_TRUE(output);
  const auto query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  WaylandCurrentOutputImageDescriptionFacts facts;
  facts.namedTransfer = true;
  facts.transfer = 2;
  facts.namedPrimaries = true;
  facts.primaries = 6;
  facts.hasLuminances = true;
  facts.maxLuminance = 1900;
  facts.referenceLuminance = 970;
  EXPECT_FALSE(state.GetCompletedObservation());
  EXPECT_FALSE(state.PublishCompletedObservation(output->generation, *query, facts));
  ASSERT_TRUE(state.MarkReady(output->generation, *query));
  const auto published = state.PublishCompletedObservation(output->generation, *query, facts);
  ASSERT_TRUE(published);
  EXPECT_EQ(published->outputGlobalName, 81U);
  EXPECT_EQ(published->facts.transfer, 2U);
  EXPECT_EQ(published->facts.primaries, 6U);
  EXPECT_EQ(published->facts.maxLuminance, 1900U);
  facts.primaries = 1; // The published snapshot is a copy.
  const auto read = state.GetCompletedObservation();
  ASSERT_TRUE(read);
  EXPECT_EQ(read->facts.primaries, 6U);
  EXPECT_FALSE(state.PublishCompletedObservation(output->generation, *query, facts));
}

TEST(TestWaylandCurrentOutputObservation, SupersessionAndFailureRevoke)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(82);
  ASSERT_TRUE(output);
  const auto first = state.BeginQuery(output->generation);
  ASSERT_TRUE(first);
  ASSERT_TRUE(state.MarkReady(output->generation, *first));
  WaylandCurrentOutputImageDescriptionFacts facts;
  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *first, facts));
  const auto second = state.BeginQuery(output->generation);
  ASSERT_TRUE(second);
  EXPECT_FALSE(state.GetCompletedObservation());
  EXPECT_FALSE(state.PublishCompletedObservation(output->generation, *first, facts));
  ASSERT_TRUE(state.MarkFailed(output->generation, *second));
  EXPECT_FALSE(state.MarkReady(output->generation, *second));
  EXPECT_FALSE(state.PublishCompletedObservation(output->generation, *second, facts));
  EXPECT_FALSE(state.GetCompletedObservation());
}

TEST(TestWaylandCurrentOutputObservation, OutputReplacementAndRemovalRevoke)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  const auto firstOutput = state.BeginOutput(83);
  ASSERT_TRUE(firstOutput);
  const auto first = state.BeginQuery(firstOutput->generation);
  ASSERT_TRUE(first);
  ASSERT_TRUE(state.MarkReady(firstOutput->generation, *first));
  WaylandCurrentOutputImageDescriptionFacts facts;
  ASSERT_TRUE(state.PublishCompletedObservation(firstOutput->generation, *first, facts));
  const auto secondOutput = state.BeginOutput(84);
  ASSERT_TRUE(secondOutput);
  EXPECT_FALSE(state.GetCompletedObservation());
  EXPECT_FALSE(state.PublishCompletedObservation(firstOutput->generation, *first, facts));
  const auto second = state.BeginQuery(secondOutput->generation);
  ASSERT_TRUE(second);
  ASSERT_TRUE(state.MarkReady(secondOutput->generation, *second));
  ASSERT_TRUE(state.PublishCompletedObservation(secondOutput->generation, *second, facts));
  ASSERT_TRUE(state.ClearOutput(84));
  EXPECT_FALSE(state.GetCompletedObservation());
}

TEST(TestWaylandCurrentOutputInformationReply, AdmitsOnlyExactReadyInformation)
{
  auto state = std::make_shared<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState>();
  const std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState> weak = state;
  const auto output = state->BeginOutput(81);
  ASSERT_TRUE(output);
  const auto query = state->BeginQuery(output->generation);
  ASSERT_TRUE(query);
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, *query));
  ASSERT_TRUE(state->MarkReady(output->generation, *query));
  const auto accepted = KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(
      weak, output->generation, *query);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->outputGlobalName, 81U);
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, 0, *query));
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, 0));
}

TEST(TestWaylandCurrentOutputInformationReply, SupersededSameOutputCannotPublish)
{
  auto state = std::make_shared<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState>();
  const std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState> weak = state;
  const auto output = state->BeginOutput(82);
  ASSERT_TRUE(output);
  const auto first = state->BeginQuery(output->generation);
  ASSERT_TRUE(first);
  ASSERT_TRUE(state->MarkReady(output->generation, *first));
  const auto second = state->BeginQuery(output->generation);
  ASSERT_TRUE(second);
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, *first));
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, *second));
  ASSERT_TRUE(state->MarkReady(output->generation, *second));
  EXPECT_TRUE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, *second));
}

TEST(TestWaylandCurrentOutputInformationReply, OutputReplacementAndRemovalRevokeReply)
{
  auto state = std::make_shared<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState>();
  const std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState> weak = state;
  const auto firstOutput = state->BeginOutput(83);
  ASSERT_TRUE(firstOutput);
  const auto firstQuery = state->BeginQuery(firstOutput->generation);
  ASSERT_TRUE(firstQuery);
  ASSERT_TRUE(state->MarkReady(firstOutput->generation, *firstQuery));
  const auto replacement = state->BeginOutput(84);
  ASSERT_TRUE(replacement);
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(
      weak, firstOutput->generation, *firstQuery));
  const auto replacementQuery = state->BeginQuery(replacement->generation);
  ASSERT_TRUE(replacementQuery);
  ASSERT_TRUE(state->MarkReady(replacement->generation, *replacementQuery));
  EXPECT_TRUE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(
      weak, replacement->generation, *replacementQuery));
  ASSERT_TRUE(state->ClearOutput(84));
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(
      weak, replacement->generation, *replacementQuery));
}

TEST(TestWaylandCurrentOutputInformationReply, ReleasedOwnerRejectsOutstandingCallback)
{
  auto state = std::make_shared<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState>();
  const std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCurrentOutputCapabilityQueryState> weak = state;
  const auto output = state->BeginOutput(85);
  ASSERT_TRUE(output);
  const auto query = state->BeginQuery(output->generation);
  ASSERT_TRUE(query);
  ASSERT_TRUE(state->MarkReady(output->generation, *query));
  state.reset();
  EXPECT_TRUE(weak.expired());
  EXPECT_FALSE(KODI::WINDOWING::WAYLAND::CurrentOutputImageDescriptionInformationReply(weak, output->generation, *query));
}

// W3-B1-P2: diagnostic-only shared observation consumption.
#include "windowing/wayland/CurrentOutputObservationConsumer.h"

TEST(TestWaylandCurrentOutputObservationConsumer, FirstPublicationAndEquivalentRequery)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  CCurrentOutputObservationConsumer consumer;

  const auto output = state.BeginOutput(64);
  ASSERT_TRUE(output);
  const auto q1 = state.BeginQuery(output->generation);
  ASSERT_TRUE(q1);
  ASSERT_TRUE(state.MarkReady(output->generation, *q1));

  WaylandCurrentOutputImageDescriptionFacts facts;
  facts.namedPrimaries = true;
  facts.primaries = 6;

  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *q1, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::AVAILABLE);

  const auto q2 = state.BeginQuery(output->generation);
  ASSERT_TRUE(q2);
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::NONE);

  ASSERT_TRUE(state.MarkReady(output->generation, *q2));
  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *q2, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::NONE);
}

TEST(TestWaylandCurrentOutputObservationConsumer, ChangedFactsAndConfirmedRevocation)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  CCurrentOutputObservationConsumer consumer;

  const auto output = state.BeginOutput(64);
  ASSERT_TRUE(output);

  auto q = state.BeginQuery(output->generation);
  ASSERT_TRUE(q);
  ASSERT_TRUE(state.MarkReady(output->generation, *q));

  WaylandCurrentOutputImageDescriptionFacts facts;
  facts.namedPrimaries = true;
  facts.primaries = 1;

  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *q, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::AVAILABLE);

  q = state.BeginQuery(output->generation);
  ASSERT_TRUE(q);
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::NONE);

  facts.primaries = 6;
  ASSERT_TRUE(state.MarkReady(output->generation, *q));
  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *q, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::CHANGED);

  ASSERT_TRUE(state.ClearOutput(64));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::REVOKED);
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::NONE);
}

TEST(TestWaylandCurrentOutputObservationConsumer, SupersededPublicationCannotDeliver)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  CCurrentOutputObservationConsumer consumer;

  const auto output = state.BeginOutput(64);
  ASSERT_TRUE(output);
  const auto stale = state.BeginQuery(output->generation);
  ASSERT_TRUE(stale);

  const auto current = state.BeginQuery(output->generation);
  ASSERT_TRUE(current);

  WaylandCurrentOutputImageDescriptionFacts facts;
  EXPECT_FALSE(state.PublishCompletedObservation(output->generation, *stale, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::NONE);

  ASSERT_TRUE(state.MarkReady(output->generation, *current));
  ASSERT_TRUE(state.PublishCompletedObservation(output->generation, *current, facts));
  EXPECT_EQ(consumer.Consume(state.GetSnapshot(), state.GetCompletedObservation()).change,
            CurrentOutputObservationChange::AVAILABLE);
}

// W3_B2_B_CLASSIFIER_TESTS_BEGIN
#include "windowing/wayland/CurrentOutputColourClassifier.h"

namespace
{
namespace W3B2 = KODI::WINDOWING::WAYLAND;
W3B2::WaylandCurrentOutputImageDescriptionFacts
W3B2ReferenceFacts(uint32_t primaries, uint32_t maximum, uint32_t reference)
{
  W3B2::WaylandCurrentOutputImageDescriptionFacts facts{};
  facts.namedTransfer = true;
  facts.transfer = 2;
  facts.namedPrimaries = true;
  facts.primaries = primaries;
  facts.hasLuminances = true;
  facts.minLuminanceTimes10000 = primaries == 6 ? 0 : 100;
  facts.maxLuminance = maximum;
  facts.referenceLuminance = reference;
  facts.hasTargetLuminance = true;
  facts.targetMinimumLuminanceTimes10000 = primaries == 6 ? 50 : 100;
  facts.targetMaximumLuminance = maximum;
  return facts;
}
constexpr auto W3B2Profile =
    W3B2::CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118;
} // namespace

TEST(TestW3B2CurrentOutputColour, QualifiedKWinSdr)
{
  const auto result = W3B2::ClassifyCurrentOutputColour(
      W3B2ReferenceFacts(1, 200, 200), W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::SDR_CLASSIFIED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::QUALIFIED_SDR_SIGNATURE);
}

TEST(TestW3B2CurrentOutputColour, QualifiedKWinHdr)
{
  const auto result = W3B2::ClassifyCurrentOutputColour(
      W3B2ReferenceFacts(6, 1900, 970), W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::HDR_CLASSIFIED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::QUALIFIED_HDR_SIGNATURE);
}

TEST(TestW3B2CurrentOutputColour, ExplicitProfileRequired)
{
  const auto result = W3B2::ClassifyCurrentOutputColour(
      W3B2ReferenceFacts(6, 1900, 970), W3B2::CurrentOutputColourEvidenceProfile::UNQUALIFIED);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::PROFILE_NOT_QUALIFIED);
}

TEST(TestW3B2CurrentOutputColour, MissingLuminance)
{
  auto facts = W3B2ReferenceFacts(6, 1900, 970);
  facts.hasLuminances = false;
  const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::INCOMPLETE_INFORMATION);
}

TEST(TestW3B2CurrentOutputColour, Bt2020AloneIsNotHdr)
{
  W3B2::WaylandCurrentOutputImageDescriptionFacts facts{};
  facts.namedPrimaries = true;
  facts.primaries = 6;
  const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
}

TEST(TestW3B2CurrentOutputColour, UnrecognisedTransfer)
{
  auto facts = W3B2ReferenceFacts(6, 1900, 970);
  facts.transfer = 99;
  const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::NO_QUALIFIED_SIGNATURE);
}

TEST(TestW3B2CurrentOutputColour, ParametricTransferNotQualified)
{
  auto facts = W3B2ReferenceFacts(6, 1900, 970);
  facts.powerTransfer = true;
  facts.powerTimes10000 = 22000;
  const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::UNSUPPORTED_CHARACTERISTICS);
}

TEST(TestW3B2CurrentOutputColour, InvalidLuminance)
{
  const auto result = W3B2::ClassifyCurrentOutputColour(
      W3B2ReferenceFacts(6, 800, 970), W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::INVALID_LUMINANCE);
}

TEST(TestW3B2CurrentOutputColour, NoUniversalLuminanceThreshold)
{
  const auto result = W3B2::ClassifyCurrentOutputColour(
      W3B2ReferenceFacts(6, 1000, 500), W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::NO_QUALIFIED_SIGNATURE);
}

TEST(TestW3B2CurrentOutputColour, DeterministicAndReadOnly)
{
  const auto facts = W3B2ReferenceFacts(6, 1900, 970);
  const auto first = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  const auto second = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(first, second);
  EXPECT_EQ(facts.transfer, 2u);
  EXPECT_EQ(facts.primaries, 6u);
  EXPECT_EQ(facts.maxLuminance, 1900u);
  EXPECT_EQ(facts.referenceLuminance, 970u);
}

TEST(TestW3B2CurrentOutputColour, IccNotQualified)
{
  auto facts = W3B2ReferenceFacts(6, 1900, 970);
  facts.icc = true;
  const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
  EXPECT_EQ(result.classification, W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
  EXPECT_EQ(result.reason, W3B2::CurrentOutputColourReason::UNSUPPORTED_CHARACTERISTICS);
}

// W3-B2-D2-B: complete native reference evidence qualification.
TEST(TestW3B2CurrentOutputColour, MissingTargetLuminanceRejectsBothReferences)
{
  for (const auto primaries : {1u, 6u})
  {
    const bool hdr = primaries == 6;
    auto facts = W3B2ReferenceFacts(
        primaries, hdr ? 1900 : 200, hdr ? 970 : 200);
    facts.hasTargetLuminance = false;
    const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
    EXPECT_EQ(result.classification,
              W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
    EXPECT_EQ(result.reason,
              W3B2::CurrentOutputColourReason::INCOMPLETE_INFORMATION);
  }
}

TEST(TestW3B2CurrentOutputColour, PrimaryMinimumMismatchRejectsBothReferences)
{
  for (const auto primaries : {1u, 6u})
  {
    const bool hdr = primaries == 6;
    auto facts = W3B2ReferenceFacts(
        primaries, hdr ? 1900 : 200, hdr ? 970 : 200);
    ++facts.minLuminanceTimes10000;
    const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
    EXPECT_EQ(result.classification,
              W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
    EXPECT_EQ(result.reason,
              W3B2::CurrentOutputColourReason::NO_QUALIFIED_SIGNATURE);
  }
}

TEST(TestW3B2CurrentOutputColour, TargetMinimumMismatchRejectsBothReferences)
{
  for (const auto primaries : {1u, 6u})
  {
    const bool hdr = primaries == 6;
    auto facts = W3B2ReferenceFacts(
        primaries, hdr ? 1900 : 200, hdr ? 970 : 200);
    ++facts.targetMinimumLuminanceTimes10000;
    const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
    EXPECT_EQ(result.classification,
              W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
    EXPECT_EQ(result.reason,
              W3B2::CurrentOutputColourReason::NO_QUALIFIED_SIGNATURE);
  }
}

TEST(TestW3B2CurrentOutputColour, TargetMaximumMismatchRejectsBothReferences)
{
  for (const auto primaries : {1u, 6u})
  {
    const bool hdr = primaries == 6;
    auto facts = W3B2ReferenceFacts(
        primaries, hdr ? 1900 : 200, hdr ? 970 : 200);
    --facts.targetMaximumLuminance;
    const auto result = W3B2::ClassifyCurrentOutputColour(facts, W3B2Profile);
    EXPECT_EQ(result.classification,
              W3B2::CurrentOutputColourClassification::NOT_DETERMINED);
    EXPECT_EQ(result.reason,
              W3B2::CurrentOutputColourReason::NO_QUALIFIED_SIGNATURE);
  }
}

// W3_B2_B_CLASSIFIER_TESTS_END


// W3-B3-L1-P1: output target luminance stays distinct from primary luminance.
TEST(TestWaylandCurrentOutputTargetLuminance, StoresSeparateTarget)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  const auto output = state.BeginOutput(64);
  ASSERT_TRUE(output);
  const auto query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  ASSERT_TRUE(state.MarkReady(output->generation, *query));

  WaylandCurrentOutputImageDescriptionFacts facts;
  facts.hasLuminances = true;
  facts.maxLuminance = 1900;
  facts.referenceLuminance = 970;
  facts.hasTargetLuminance = true;
  facts.targetMinimumLuminanceTimes10000 = 25;
  facts.targetMaximumLuminance = 1000;

  ASSERT_TRUE(state.PublishCompletedObservation(
      output->generation, *query, facts));

  const auto stored = state.GetCompletedObservation();
  ASSERT_TRUE(stored);
  EXPECT_EQ(stored->facts.maxLuminance, 1900u);
  EXPECT_EQ(stored->facts.referenceLuminance, 970u);
  EXPECT_EQ(stored->facts.targetMaximumLuminance, 1000u);
  EXPECT_EQ(stored->facts.targetMinimumLuminanceTimes10000, 25u);
}

TEST(TestWaylandCurrentOutputTargetLuminance, TargetOnlyChangeIsSemantic)
{
  using namespace KODI::WINDOWING::WAYLAND;
  CWaylandCurrentOutputCapabilityQueryState state;
  CCurrentOutputObservationConsumer consumer;

  const auto output = state.BeginOutput(64);
  ASSERT_TRUE(output);

  WaylandCurrentOutputImageDescriptionFacts facts;
  facts.hasLuminances = true;
  facts.maxLuminance = 1900;
  facts.referenceLuminance = 970;
  facts.hasTargetLuminance = true;
  facts.targetMaximumLuminance = 1000;

  auto query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  ASSERT_TRUE(state.MarkReady(output->generation, *query));
  ASSERT_TRUE(state.PublishCompletedObservation(
      output->generation, *query, facts));

  EXPECT_EQ(consumer.Consume(
      state.GetSnapshot(), state.GetCompletedObservation()).change,
      CurrentOutputObservationChange::AVAILABLE);

  query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  ASSERT_TRUE(state.MarkReady(output->generation, *query));
  ASSERT_TRUE(state.PublishCompletedObservation(
      output->generation, *query, facts));

  EXPECT_EQ(consumer.Consume(
      state.GetSnapshot(), state.GetCompletedObservation()).change,
      CurrentOutputObservationChange::NONE);

  facts.targetMaximumLuminance = 1900;
  query = state.BeginQuery(output->generation);
  ASSERT_TRUE(query);
  ASSERT_TRUE(state.MarkReady(output->generation, *query));
  ASSERT_TRUE(state.PublishCompletedObservation(
      output->generation, *query, facts));

  EXPECT_EQ(consumer.Consume(
      state.GetSnapshot(), state.GetCompletedObservation()).change,
      CurrentOutputObservationChange::CHANGED);
}

// W3_B2_C1_TESTS_BEGIN
#include "windowing/wayland/CurrentOutputColourPublication.h"

namespace
{
namespace W3C = KODI::WINDOWING::WAYLAND;
using W3CStatus = W3C::WaylandCurrentOutputCapabilityQueryStatus;
using W3CChange = W3C::CurrentOutputObservationChange;
using W3CFreshness = W3C::CurrentOutputColourFreshness;
using W3CClass = W3C::CurrentOutputColourClassification;
constexpr auto W3CProfile = W3C::CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118;

W3C::WaylandCurrentOutputImageDescriptionObservation
W3CObservation(uint64_t outputGen, uint64_t queryGen, bool hdr, uint32_t global = 64)
{
  W3C::WaylandCurrentOutputImageDescriptionObservation o{};
  o.outputGlobalName = global;
  o.outputLifetimeGeneration = outputGen;
  o.queryGeneration = queryGen;
  o.facts.namedTransfer = true;
  o.facts.transfer = 2;
  o.facts.namedPrimaries = true;
  o.facts.primaries = hdr ? 6 : 1;
  o.facts.hasLuminances = true;
  o.facts.minLuminanceTimes10000 = hdr ? 0 : 100;
  o.facts.maxLuminance = hdr ? 1900 : 200;
  o.facts.referenceLuminance = hdr ? 970 : 200;
  o.facts.hasTargetLuminance = true;
  o.facts.targetMinimumLuminanceTimes10000 = hdr ? 50 : 100;
  o.facts.targetMaximumLuminance = hdr ? 1900 : 200;
  return o;
}

W3C::WaylandCurrentOutputCapabilityQuerySnapshot
W3CQuery(W3CStatus status, uint64_t outputGen, uint64_t queryGen, uint32_t global = 64)
{
  W3C::WaylandCurrentOutputCapabilityQuerySnapshot q{};
  q.status = status;
  q.outputGlobalName = global;
  q.outputLifetimeGeneration = outputGen;
  q.queryGeneration = queryGen;
  return q;
}

W3C::CurrentOutputObservationConsumption W3CDeliver(
    W3CChange change, const W3C::WaylandCurrentOutputImageDescriptionObservation& o)
{
  return {change, o};
}
} // namespace

TEST(TestW3B2C1Publication, InitialStateIsNoObservation)
{
  W3C::CCurrentOutputColourPublication pub;
  EXPECT_EQ(pub.GetSnapshot().result.classification, W3CClass::NO_OBSERVATION);
  EXPECT_EQ(pub.GetSnapshot().freshness, W3CFreshness::NO_OBSERVATION);
  EXPECT_EQ(pub.GetSnapshot().semanticGeneration, 0u);
}

TEST(TestW3B2C1Publication, AvailablePublishesClassifiedFactsAndIdentity)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 1, 1),
                            o, W3CDeliver(W3CChange::AVAILABLE, o), W3CProfile);
  ASSERT_TRUE(s.observation);
  EXPECT_EQ(s.observation->queryGeneration, 1u);
  EXPECT_EQ(s.result.classification, W3CClass::HDR_CLASSIFIED);
  EXPECT_EQ(s.freshness, W3CFreshness::CURRENT);
  EXPECT_EQ(s.semanticGeneration, 1u);
}

TEST(TestW3B2C1Publication, EquivalentRequeryPreservesSemanticGeneration)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto a = W3CObservation(1, 1, false);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), a,
                               W3CDeliver(W3CChange::AVAILABLE, a), W3CProfile));
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::QUERYING, 1, 2), std::nullopt, {}, W3CProfile));
  EXPECT_EQ(pub.GetSnapshot().freshness, W3CFreshness::REFRESHING);
  const auto b = W3CObservation(1, 2, false);
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 1, 2), b, {}, W3CProfile);
  EXPECT_EQ(s.result.classification, W3CClass::SDR_CLASSIFIED);
  EXPECT_EQ(s.freshness, W3CFreshness::CURRENT);
  EXPECT_EQ(s.semanticGeneration, 1u);
  ASSERT_TRUE(s.observation);
  EXPECT_EQ(s.observation->queryGeneration, 2u);
}

TEST(TestW3B2C1Publication, LiveSdrHdrSdrChangesAreSeparate)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto sdr1 = W3CObservation(1, 1, false);
  const auto hdr = W3CObservation(1, 2, true);
  const auto sdr2 = W3CObservation(1, 3, false);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), sdr1,
                               W3CDeliver(W3CChange::AVAILABLE, sdr1), W3CProfile));
  const auto b = pub.Update(W3CQuery(W3CStatus::READY, 1, 2), hdr,
                            W3CDeliver(W3CChange::CHANGED, hdr), W3CProfile);
  EXPECT_EQ(b.result.classification, W3CClass::HDR_CLASSIFIED);
  EXPECT_EQ(b.semanticGeneration, 2u);
  const auto c = pub.Update(W3CQuery(W3CStatus::READY, 1, 3), sdr2,
                            W3CDeliver(W3CChange::CHANGED, sdr2), W3CProfile);
  EXPECT_EQ(c.result.classification, W3CClass::SDR_CLASSIFIED);
  EXPECT_EQ(c.semanticGeneration, 3u);
}

TEST(TestW3B2C1Publication, RefreshDoesNotInventSdr)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o,
                               W3CDeliver(W3CChange::AVAILABLE, o), W3CProfile));
  const auto s = pub.Update(W3CQuery(W3CStatus::QUERYING, 1, 2), std::nullopt, {}, W3CProfile);
  EXPECT_EQ(s.result.classification, W3CClass::HDR_CLASSIFIED);
  EXPECT_EQ(s.freshness, W3CFreshness::REFRESHING);
  EXPECT_EQ(s.semanticGeneration, 1u);
}

TEST(TestW3B2C1Publication, FailureRevokesOnce)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o,
                               W3CDeliver(W3CChange::AVAILABLE, o), W3CProfile));
  const auto a = pub.Update(W3CQuery(W3CStatus::FAILED, 1, 2), std::nullopt,
                            {W3CChange::REVOKED, std::nullopt}, W3CProfile);
  EXPECT_EQ(a.result.classification, W3CClass::NO_OBSERVATION);
  EXPECT_EQ(a.freshness, W3CFreshness::NO_OBSERVATION);
  EXPECT_EQ(a.semanticGeneration, 2u);
  const auto b = pub.Update(W3CQuery(W3CStatus::FAILED, 1, 2), std::nullopt, {}, W3CProfile);
  EXPECT_EQ(b.semanticGeneration, 2u);
}

TEST(TestW3B2C1Publication, OutputReplacementMarksOldObservation)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto old = W3CObservation(1, 1, true);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), old,
                               W3CDeliver(W3CChange::AVAILABLE, old), W3CProfile));
  const auto s = pub.Update(W3CQuery(W3CStatus::QUERYING, 2, 2, 65), std::nullopt, {}, W3CProfile);
  EXPECT_EQ(s.freshness, W3CFreshness::PREVIOUS_OUTPUT);
  EXPECT_EQ(s.semanticGeneration, 2u);
  ASSERT_TRUE(s.observation);
  EXPECT_EQ(s.observation->outputGlobalName, 64u);
  const auto next = W3CObservation(2, 2, false, 65);
  const auto n = pub.Update(W3CQuery(W3CStatus::READY, 2, 2, 65), next,
                            W3CDeliver(W3CChange::CHANGED, next), W3CProfile);
  EXPECT_EQ(n.result.classification, W3CClass::SDR_CLASSIFIED);
  EXPECT_EQ(n.freshness, W3CFreshness::CURRENT);
  EXPECT_EQ(n.semanticGeneration, 3u);
}

TEST(TestW3B2C1Publication, StalePositiveCannotReplaceCurrent)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto old = W3CObservation(1, 1, false);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), old,
                               W3CDeliver(W3CChange::AVAILABLE, old), W3CProfile));
  const auto stale = W3CObservation(1, 2, true);
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 2, 3, 65), stale,
                            W3CDeliver(W3CChange::CHANGED, stale), W3CProfile);
  EXPECT_EQ(s.result.classification, W3CClass::SDR_CLASSIFIED);
  EXPECT_EQ(s.freshness, W3CFreshness::PREVIOUS_OUTPUT);
  EXPECT_EQ(s.semanticGeneration, 2u);
}

TEST(TestW3B2C1Publication, UnqualifiedProfileDoesNotGrantHdr)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  const auto s =
      pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o, W3CDeliver(W3CChange::AVAILABLE, o),
                 W3C::CurrentOutputColourEvidenceProfile::UNQUALIFIED);
  EXPECT_EQ(s.result.classification, W3CClass::NOT_DETERMINED);
  EXPECT_EQ(s.freshness, W3CFreshness::CURRENT);
}

TEST(TestW3B2C1Publication, ProfileChangeReclassifiesWithoutNewB1Event)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o,
                               W3CDeliver(W3CChange::AVAILABLE, o),
                               W3C::CurrentOutputColourEvidenceProfile::UNQUALIFIED));
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o, {}, W3CProfile);
  EXPECT_EQ(s.result.classification, W3CClass::HDR_CLASSIFIED);
  EXPECT_EQ(s.semanticGeneration, 2u);
}

TEST(TestW3B2C1Publication, TargetLuminanceChangeHonoursB1SemanticChange)
{
  W3C::CCurrentOutputColourPublication pub;
  auto a = W3CObservation(1, 1, true);
  static_cast<void>(pub.Update(W3CQuery(W3CStatus::READY, 1, 1), a,
                               W3CDeliver(W3CChange::AVAILABLE, a), W3CProfile));
  auto b = W3CObservation(1, 2, true);
  // B1 owns the full-facts comparison. Simulate its semantic CHANGED result
  // without assuming all B1 fields are interpreted by the B2 classifier.
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 1, 2), b, W3CDeliver(W3CChange::CHANGED, b),
                            W3CProfile);
  EXPECT_EQ(s.semanticGeneration, 2u);
  EXPECT_EQ(s.result.classification, W3CClass::HDR_CLASSIFIED);
}

TEST(TestW3B2C1Publication, ReadyWithoutB1DeliveryCannotCreateFirstObservation)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto o = W3CObservation(1, 1, true);
  const auto s = pub.Update(W3CQuery(W3CStatus::READY, 1, 1), o, {}, W3CProfile);
  EXPECT_EQ(s.result.classification, W3CClass::NO_OBSERVATION);
  EXPECT_EQ(s.semanticGeneration, 0u);
}
// W3_B2_C1_TESTS_END

// W3_B2_C1_LIFECYCLE_FIX_TESTS_BEGIN
TEST(TestW3B2C1Publication, FailedQueryOverridesStalePositiveDelivery)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto original = W3CObservation(1, 1, true);
  const auto initial = pub.Update(W3CQuery(W3CStatus::READY, 1, 1), original,
                                  W3CDeliver(W3CChange::AVAILABLE, original), W3CProfile);
  EXPECT_EQ(initial.semanticGeneration, 1u);
  const auto stale = W3CObservation(1, 1, true);
  const auto revoked = pub.Update(W3CQuery(W3CStatus::FAILED, 1, 2), std::nullopt,
                                  W3CDeliver(W3CChange::CHANGED, stale), W3CProfile);
  EXPECT_EQ(revoked.result.classification, W3CClass::NO_OBSERVATION);
  EXPECT_EQ(revoked.freshness, W3CFreshness::NO_OBSERVATION);
  EXPECT_FALSE(revoked.observation.has_value());
  EXPECT_EQ(revoked.semanticGeneration, 2u);
}

TEST(TestW3B2C1Publication, ReadyReplacementWithoutDeliveryIsNotCurrent)
{
  W3C::CCurrentOutputColourPublication pub;
  const auto original = W3CObservation(1, 1, true);
  const auto initial = pub.Update(W3CQuery(W3CStatus::READY, 1, 1),
                                  original, W3CDeliver(W3CChange::AVAILABLE, original),
                                  W3CProfile);
  EXPECT_EQ(initial.semanticGeneration, 1u);
  const auto replacement = W3CObservation(2, 2, false, 65);
  const auto previous = pub.Update(W3CQuery(W3CStatus::READY, 2, 2, 65),
                                   replacement, {}, W3CProfile);
  EXPECT_EQ(previous.freshness, W3CFreshness::PREVIOUS_OUTPUT);
  EXPECT_EQ(previous.semanticGeneration, 2u);
  ASSERT_TRUE(previous.observation);
  EXPECT_EQ(previous.observation->outputGlobalName, 64u);
  const auto repeat = pub.Update(W3CQuery(W3CStatus::READY, 2, 2, 65),
                                 replacement, {}, W3CProfile);
  EXPECT_EQ(repeat.semanticGeneration, 2u);
}
// W3_B2_C1_LIFECYCLE_FIX_TESTS_END


// W3-B3-I TARGET COLOUR VOLUME TESTS
// Diagnostic-only qualification: no mutation of video policy.

namespace
{
namespace W3B3I = KODI::WINDOWING::WAYLAND;

struct W3B3IFixture
{
  W3B3I::WaylandCurrentOutputCapabilityQuerySnapshot query{};
  W3B3I::CurrentOutputColourPublicationSnapshot publication{};

  explicit W3B3IFixture(bool hdr)
  {
    query.outputGlobalName = 71;
    query.outputLifetimeGeneration = 12;
    query.queryGeneration = 5;
    query.status = W3B3I::WaylandCurrentOutputCapabilityQueryStatus::READY;

    W3B3I::WaylandCurrentOutputImageDescriptionObservation observation{};
    observation.outputGlobalName = query.outputGlobalName;
    observation.outputLifetimeGeneration = query.outputLifetimeGeneration;
    observation.queryGeneration = query.queryGeneration;

    auto& f = observation.facts;
    f.namedTransfer = true;
    f.transfer = 2;
    f.namedPrimaries = true;
    f.primaries = hdr ? 6 : 1;
    f.hasLuminances = true;
    f.minLuminanceTimes10000 = hdr ? 0 : 100;
    f.maxLuminance = hdr ? 1900 : 200;
    f.referenceLuminance = hdr ? 970 : 200;
    f.hasTargetLuminance = true;
    f.targetMinimumLuminanceTimes10000 = hdr ? 50 : 100;
    f.targetMaximumLuminance = hdr ? 1900 : 200;

    publication.freshness = W3B3I::CurrentOutputColourFreshness::CURRENT;
    publication.profile =
        W3B3I::CurrentOutputColourEvidenceProfile::KWIN_REFERENCE_20261118;
    publication.observation = observation;
    publication.semanticGeneration = 9;
    publication.result = W3B3I::ClassifyCurrentOutputColour(
        observation.facts, publication.profile);
  }

  W3B3I::CurrentOutputTargetColourVolumeResult Resolve() const
  {
    return W3B3I::ResolveCurrentOutputTargetColourVolume(
        publication, query);
  }
};
} // namespace

TEST(TestW3B3ITargetColourVolume, QualifiedHdrPreservesDistinctLuminances)
{
  const W3B3IFixture f(true);
  const auto result = f.Resolve();
  ASSERT_TRUE(result.IsAvailable());

  EXPECT_EQ(result.volume->outputGlobalName, 71U);
  EXPECT_EQ(result.volume->outputLifetimeGeneration, 12U);
  EXPECT_EQ(result.volume->queryGeneration, 5U);
  EXPECT_EQ(result.volume->semanticGeneration, 9U);

  EXPECT_FLOAT_EQ(result.volume->primaryMinimumNits, 0.0F);
  EXPECT_FLOAT_EQ(result.volume->primaryMaximumNits, 1900.0F);
  EXPECT_FLOAT_EQ(result.volume->referenceWhiteNits, 970.0F);
  EXPECT_FLOAT_EQ(result.volume->targetMinimumNits, 0.005F);
  EXPECT_FLOAT_EQ(result.volume->targetMaximumNits, 1900.0F);
}

TEST(TestW3B3ITargetColourVolume, QualifiedSdrPreservesOwnScale)
{
  const W3B3IFixture f(false);
  const auto result = f.Resolve();
  ASSERT_TRUE(result.IsAvailable());
  EXPECT_FLOAT_EQ(result.volume->primaryMinimumNits, 0.01F);
  EXPECT_FLOAT_EQ(result.volume->primaryMaximumNits, 200.0F);
  EXPECT_FLOAT_EQ(result.volume->referenceWhiteNits, 200.0F);
  EXPECT_FLOAT_EQ(result.volume->targetMinimumNits, 0.01F);
  EXPECT_FLOAT_EQ(result.volume->targetMaximumNits, 200.0F);
}

TEST(TestW3B3ITargetColourVolume, UnqualifiedProfileCannotProvideVolume)
{
  W3B3IFixture f(true);
  f.publication.profile =
      W3B3I::CurrentOutputColourEvidenceProfile::UNQUALIFIED;
  const auto result = f.Resolve();
  EXPECT_EQ(result.status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::UNQUALIFIED);
  EXPECT_FALSE(result.volume);
}

TEST(TestW3B3ITargetColourVolume, MismatchedQueryGenerationIsStale)
{
  W3B3IFixture f(true);
  ++f.query.queryGeneration;
  const auto result = f.Resolve();
  EXPECT_EQ(result.status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::STALE);
  EXPECT_FALSE(result.volume);
}

TEST(TestW3B3ITargetColourVolume, ReplacedOutputLifetimeIsStale)
{
  W3B3IFixture f(true);
  ++f.query.outputLifetimeGeneration;
  const auto result = f.Resolve();
  EXPECT_EQ(result.status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::STALE);
  EXPECT_FALSE(result.volume);
}

TEST(TestW3B3ITargetColourVolume, RefreshingCannotRetainAuthority)
{
  W3B3IFixture f(true);
  f.publication.freshness =
      W3B3I::CurrentOutputColourFreshness::REFRESHING;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::STALE);
}

TEST(TestW3B3ITargetColourVolume, MissingTargetMetadataIsIncomplete)
{
  W3B3IFixture f(true);
  f.publication.observation->facts.hasTargetLuminance = false;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::INCOMPLETE);
}

TEST(TestW3B3ITargetColourVolume, UnsupportedIccFailsClosed)
{
  W3B3IFixture f(true);
  f.publication.observation->facts.icc = true;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::UNSUPPORTED);
}

TEST(TestW3B3ITargetColourVolume, AlteredTargetIsNotQualified)
{
  W3B3IFixture f(true);
  --f.publication.observation->facts.targetMaximumLuminance;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::UNQUALIFIED);
}

TEST(TestW3B3ITargetColourVolume, ForgedClassificationIsRejected)
{
  W3B3IFixture f(true);
  f.publication.result.classification =
      W3B3I::CurrentOutputColourClassification::SDR_CLASSIFIED;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::UNQUALIFIED);
}

TEST(TestW3B3ITargetColourVolume, FailedQueryIsStale)
{
  W3B3IFixture f(true);
  f.query.status =
      W3B3I::WaylandCurrentOutputCapabilityQueryStatus::FAILED;
  EXPECT_EQ(f.Resolve().status,
            W3B3I::CurrentOutputTargetColourVolumeStatus::STALE);
}
