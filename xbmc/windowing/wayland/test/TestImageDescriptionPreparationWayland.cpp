/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/wayland/ImageDescriptionPreparationWayland.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/Connection.h"

#include <chrono>
#include <cstdlib>
#include <thread>
#include <memory>
#include <string_view>
#include <stdexcept>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
using KODI::VIDEO::OutputColorPrimaries;
using KODI::VIDEO::OutputColorRange;
using KODI::VIDEO::OutputColorTransfer;
using KODI::VIDEO::OutputImageDescriptionContract;
using KODI::VIDEO::OutputOwnerInstanceIdentity;
using KODI::VIDEO::OutputPolicyGenerationIdentity;
using KODI::VIDEO::OutputSurfaceEncoding;

WaylandCandidateImageDescriptionIdentity CandidateIdentity()
{
  return {OutputOwnerInstanceIdentity{100}, 2, OutputPolicyGenerationIdentity{3, 4}, 5, 6,
          7, 8, KODI::WINDOWING::PresentationSurfaceIdentity{9},
          KODI::WINDOWING::PresentationDrawableGeneration{10}};
}

WaylandImageDescriptionPreparationRequest Request()
{
  WaylandImageDescriptionPreparationRequest result;
  result.bindingGeneration = 11;
  result.surfaceLifetimeToken = 12;
  result.outputCommandMailboxGeneration = 13;
  result.transitionGeneration = 13;
  result.rendererGeneration = 14;
  result.displayGeneration = 15;
  result.settingsGeneration = 16;
  result.revocationGeneration = 17;
  result.parameters.encoding = OutputSurfaceEncoding::PQ;
  result.parameters.primaries = OutputColorPrimaries::BT2020;
  result.parameters.transfer = OutputColorTransfer::PQ;
  result.parameters.range = OutputColorRange::FULL;
  result.qualification = {18, 19};
  return result;
}

OutputImageDescriptionContract Contract(OutputSurfaceEncoding encoding,
                                        OutputColorPrimaries primaries,
                                        OutputColorTransfer transfer)
{
  OutputImageDescriptionContract result;
  result.encoding = encoding;
  result.primaries = primaries;
  result.transfer = transfer;
  result.range = OutputColorRange::FULL;
  return result;
}

class CFakeOwnerExecutor final : public IWaylandImageDescriptionOwnerExecutor
{
public:
  WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      WaylandImageDescriptionOwnerTask task) override
  {
    if (!task.execute || !task.reconcile)
      return WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
    if (m_result != WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
      return m_result;
    m_tasks.emplace_back(std::move(task));
    return WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  }

  void SetResult(WaylandImageDescriptionOwnerTaskEnqueueResult result)
  {
    m_result = result;
  }

  void Drain()
  {
    while (!m_tasks.empty())
    {
      auto task = std::move(m_tasks.front());
      m_tasks.erase(m_tasks.begin());
      try
      {
        task.execute();
      }
      catch (...)
      {
        task.reconcile();
      }
      if (task.ownerCompletionWake)
        task.ownerCompletionWake();
    }
  }

  [[nodiscard]] size_t Pending() const { return m_tasks.size(); }

private:
  WaylandImageDescriptionOwnerTaskEnqueueResult m_result{
      WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED};
  std::vector<WaylandImageDescriptionOwnerTask> m_tasks;
};

class CScopedProtocolExecutorDrain
{
public:
  explicit CScopedProtocolExecutorDrain(std::shared_ptr<CFakeOwnerExecutor> executor)
    : m_executor(std::move(executor))
  {
  }

  ~CScopedProtocolExecutorDrain()
  {
    m_executor->Drain();
    EXPECT_EQ(m_executor->Pending(), 0U);
  }

private:
  std::shared_ptr<CFakeOwnerExecutor> m_executor;
};

struct ProtocolFacts
{
  uint32_t createAndArmCount{0};
  uint32_t attachCount{0};
  uint32_t candidateAttachCount{0};
  uint32_t destroyCount{0};
  uint32_t releaseAfterTerminalFailureCount{0};
  bool throwOnCreateAndArm{false};
  std::function<void()> ready;
  std::function<void()> failed;
};

class CFakeProtocolObject final : public IWaylandImageDescriptionProtocolObject
{
public:
  CFakeProtocolObject(std::shared_ptr<ProtocolFacts> facts,
                      CWaylandImageDescriptionPreparationCallback callback)
    : m_facts(std::move(facts)),
      m_callback(std::move(callback))
  {
  }

  void CreateAndArmOnOwnerThread() override
  {
    ++m_facts->createAndArmCount;
    if (m_facts->throwOnCreateAndArm)
      throw std::runtime_error("expected protocol creation failure");

    const auto callback = m_callback;
    m_facts->ready = [callback] { static_cast<void>(callback.Ready()); };
    m_facts->failed = [callback]
    {
      static_cast<void>(
          callback.Failed(WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED));
    };
  }

  bool AttachOnOwnerThread() override
  {
    ++m_facts->attachCount;
    return false;
  }

  WaylandCandidateImageDescriptionAttachmentExecutionResult AttachCandidateOnOwnerThread()
      override
  {
    ++m_facts->candidateAttachCount;
    return WaylandCandidateImageDescriptionAttachmentExecutionResult::MARSHALLED;
  }

  bool RestoreOnOwnerThread() override
  {
    return false;
  }

  void DestroyOnOwnerThread() override
  {
    ++m_facts->destroyCount;
    m_facts->ready = {};
    m_facts->failed = {};
  }

  bool ReleaseAfterTerminalFailure() override
  {
    ++m_facts->releaseAfterTerminalFailureCount;
    return false;
  }

private:
  std::shared_ptr<ProtocolFacts> m_facts;
  CWaylandImageDescriptionPreparationCallback m_callback;
};

class CFakeProtocolFactory final : public IWaylandImageDescriptionProtocolObjectFactory
{
public:
  std::unique_ptr<IWaylandImageDescriptionProtocolObject> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) override
  {
    attempted.emplace_back(preparation);
    auto facts = std::make_shared<ProtocolFacts>();
    if (throwNext)
      facts->throwOnCreateAndArm = true;
    throwNext = false;
    resources.emplace_back(facts);
    return std::make_unique<CFakeProtocolObject>(facts, callback);
  }

  bool throwNext{false};
  std::vector<WaylandImageDescriptionPreparationSnapshot> attempted;
  std::vector<std::shared_ptr<ProtocolFacts>> resources;
};

std::shared_ptr<CWaylandImageDescriptionPreparation> Create(
    CWaylandImageDescriptionPreparationFactory& factory,
    CFakeOwnerExecutor& executor)
{
  const auto result = factory.Create(Request());
  EXPECT_EQ(result.status, WaylandImageDescriptionPreparationCreateStatus::CREATED);
  EXPECT_TRUE(result.IsCreated());
  executor.Drain();
  return result.preparation;
}
} // namespace

TEST(TestWaylandImageDescriptionPreparationProtocol, OwnerAdapterMapsAllAdmissionResults)
{
  WaylandOwnerTaskEnqueueResult next{WaylandOwnerTaskEnqueueResult::ACCEPTED};
  bool receivedExecute{false};
  bool receivedReconcile{false};

  CWaylandImageDescriptionOwnerExecutorAdapter adapter{
      [&](WaylandOwnerTask task)
      {
        receivedExecute = static_cast<bool>(task.execute);
        receivedReconcile = static_cast<bool>(task.reconcile);
        return next;
      }};

  const std::vector<std::pair<WaylandOwnerTaskEnqueueResult,
                              WaylandImageDescriptionOwnerTaskEnqueueResult>>
      cases{
          {WaylandOwnerTaskEnqueueResult::ACCEPTED,
           WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED},
          {WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED,
           WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED},
          {WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE,
           WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE},
          {WaylandOwnerTaskEnqueueResult::INVALID_TASK,
           WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK},
      };

  for (const auto& [input, expected] : cases)
  {
    next = input;
    receivedExecute = false;
    receivedReconcile = false;
    EXPECT_EQ(adapter.Enqueue({[] {}, [] {}}), expected);
    EXPECT_TRUE(receivedExecute);
    EXPECT_TRUE(receivedReconcile);
  }
}

TEST(TestWaylandImageDescriptionPreparationProtocol, MapsSdrPqAndHlgContracts)
{
  const auto sdr = BuildWaylandImageDescriptionProtocolParameters(
      Contract(OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
               OutputColorTransfer::SDR));
  ASSERT_TRUE(sdr);
  EXPECT_EQ(sdr->transfer, wayland::color_manager_v1_transfer_function::bt1886);
  EXPECT_EQ(sdr->primaries, wayland::color_manager_v1_primaries::srgb);

  const auto pq = BuildWaylandImageDescriptionProtocolParameters(
      Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
               OutputColorTransfer::PQ));
  ASSERT_TRUE(pq);
  EXPECT_EQ(pq->transfer, wayland::color_manager_v1_transfer_function::st2084_pq);
  EXPECT_EQ(pq->primaries, wayland::color_manager_v1_primaries::bt2020);

  const auto hlg = BuildWaylandImageDescriptionProtocolParameters(
      Contract(OutputSurfaceEncoding::HLG, OutputColorPrimaries::BT2020,
               OutputColorTransfer::HLG));
  ASSERT_TRUE(hlg);
  EXPECT_EQ(hlg->transfer, wayland::color_manager_v1_transfer_function::hlg);
  EXPECT_EQ(hlg->primaries, wayland::color_manager_v1_primaries::bt2020);

  EXPECT_FALSE(BuildWaylandImageDescriptionProtocolParameters(
      Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT709,
               OutputColorTransfer::PQ)));
}

TEST(TestWaylandImageDescriptionPreparationProtocol, LinearSdrRequiresExactDescription)
{
  auto linear = Contract(OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                         OutputColorTransfer::SDR);
  linear.linearSdrReferenceWhiteNits = 100;
  const auto protocol = BuildWaylandImageDescriptionProtocolParameters(linear);
  ASSERT_TRUE(protocol);
  EXPECT_EQ(protocol->transfer, wayland::color_manager_v1_transfer_function::ext_linear);
  EXPECT_EQ(protocol->primaries, wayland::color_manager_v1_primaries::srgb);
  EXPECT_EQ(protocol->linearSdrReferenceWhiteNits, 100U);
  EXPECT_FALSE(protocol->masteringLuminance);
  auto differentWhite = linear;
  differentWhite.linearSdrReferenceWhiteNits = 203;
  EXPECT_FALSE(KODI::VIDEO::HasSameOutputImageDescriptionContract(linear, differentWhite));
  auto nonlinear = linear;
  nonlinear.linearSdrReferenceWhiteNits.reset();
  EXPECT_FALSE(KODI::VIDEO::HasSameOutputImageDescriptionContract(linear, nonlinear));
  auto request = Request();
  request.parameters = linear;
  EXPECT_FALSE(request.IsValid()); // Not an active legacy output command.
  request = {};
  request.parameters = linear;
  request.candidateIdentity = CandidateIdentity();
  EXPECT_TRUE(request.IsValid());
  request.parameters.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(request.IsValid());
  EXPECT_FALSE(BuildWaylandImageDescriptionProtocolParameters(request.parameters));
  request.parameters = linear;
  request.parameters.linearSdrReferenceWhiteNits = 0;
  EXPECT_FALSE(request.IsValid());
  EXPECT_FALSE(BuildWaylandImageDescriptionProtocolParameters(request.parameters));
  request.parameters = linear;
  request.parameters.encoding = OutputSurfaceEncoding::PQ;
  request.parameters.primaries = OutputColorPrimaries::BT2020;
  request.parameters.transfer = OutputColorTransfer::PQ;
  EXPECT_FALSE(request.IsValid());
  EXPECT_FALSE(BuildWaylandImageDescriptionProtocolParameters(request.parameters));
}

TEST(TestWaylandImageDescriptionPreparationProtocol, GuiOnlyHdrPeakPreservesEncodingScale)
{
  for (bool linear : {false, true})
  {
    auto gui = Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                        OutputColorTransfer::PQ);
    gui.linearHdrBt2020 = linear;
    ASSERT_TRUE(ApplyGuiOnlyHdrContentPeak(gui, 219.7096F));
    ASSERT_TRUE(gui.staticMetadata.contentLight);
    EXPECT_EQ(gui.staticMetadata.contentLight->maxCll, 223U);
    EXPECT_EQ(gui.staticMetadata.contentLight->maxFall, 0U);
    EXPECT_FALSE(gui.staticMetadata.masteringDisplay);
    const auto protocol = BuildWaylandImageDescriptionProtocolParameters(gui);
    ASSERT_TRUE(protocol);
    EXPECT_EQ(protocol->maxCll, 223U);
    EXPECT_EQ(protocol->linearHdrBt2020, linear);
    EXPECT_EQ(protocol->transfer, linear ? wayland::color_manager_v1_transfer_function::ext_linear
                                        : wayland::color_manager_v1_transfer_function::st2084_pq);
    EXPECT_FALSE(protocol->linearSdrReferenceWhiteNits);
    EXPECT_FALSE(ApplyGuiOnlyHdrContentPeak(gui, 300.0F));
    EXPECT_EQ(gui.staticMetadata.contentLight->maxCll, 223U);
  }
  auto gui = Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                      OutputColorTransfer::PQ);
  EXPECT_FALSE(ApplyGuiOnlyHdrContentPeak(gui, 0.0F));
  EXPECT_FALSE(ApplyGuiOnlyHdrContentPeak(gui, 10001.0F));
  EXPECT_FALSE(gui.staticMetadata.contentLight);
  gui.range = OutputColorRange::LIMITED;
  EXPECT_FALSE(ApplyGuiOnlyHdrContentPeak(gui, 220.0F));
  EXPECT_FALSE(gui.staticMetadata.contentLight);
}

TEST(TestWaylandImageDescriptionPreparationProtocol, LinearHdrContractKeepsLogicalPqSeparate)
{
  using KODI::VIDEO::HdrLinearOutputScale;
  const auto pq = Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                           OutputColorTransfer::PQ);
  auto linear = pq;
  linear.linearHdrBt2020 = true;
  EXPECT_TRUE(linear.IsLinearHdrDescription());
  EXPECT_FALSE(linear.IsLinearSdrDescription());
  EXPECT_FALSE(KODI::VIDEO::HasSameOutputImageDescriptionContract(pq, linear));
  // The physical linear description stores exactly the logical PQ contract.
  EXPECT_TRUE(KODI::VIDEO::HasSameOutputImageDescriptionContract(
      KODI::VIDEO::LogicalOutputImageDescriptionContract(linear), pq));
  const auto protocol = BuildWaylandImageDescriptionProtocolParameters(linear);
  ASSERT_TRUE(protocol);
  EXPECT_EQ(protocol->transfer, wayland::color_manager_v1_transfer_function::ext_linear);
  EXPECT_EQ(protocol->primaries, wayland::color_manager_v1_primaries::bt2020);
  EXPECT_TRUE(protocol->linearHdrBt2020);
  EXPECT_FALSE(protocol->linearSdrReferenceWhiteNits);
  EXPECT_EQ(HdrLinearOutputScale::MAXIMUM_NITS, 10000U);
  EXPECT_EQ(HdrLinearOutputScale::REFERENCE_WHITE_NITS, 203U);
  auto request = Request();
  request.parameters = linear;
  EXPECT_FALSE(request.IsValid()); // Physical representation is candidate-only.
  request = {};
  request.parameters = linear;
  request.candidateIdentity = CandidateIdentity();
  EXPECT_TRUE(request.IsValid());
  const auto reject = [&request](const OutputImageDescriptionContract& invalid)
  {
    request.parameters = invalid;
    EXPECT_FALSE(request.IsValid());
    EXPECT_FALSE(BuildWaylandImageDescriptionProtocolParameters(invalid));
  };
  auto invalid = linear;
  invalid.range = OutputColorRange::LIMITED;
  reject(invalid);
  invalid = linear;
  invalid.primaries = OutputColorPrimaries::BT709;
  reject(invalid);
  invalid = linear;
  invalid.transfer = OutputColorTransfer::SDR;
  reject(invalid);
  invalid = linear;
  invalid.linearSdrReferenceWhiteNits = 203;
  reject(invalid);
}

namespace
{
void QualifyLinearPhysicalDescriptionAndAttachment(bool hdr)
{
  const auto* enabled = std::getenv(hdr ? "KODI_G3_LINEAR_HDR_DESCRIPTION_HOST"
                                      : "KODI_G3_LINEAR_DESCRIPTION_HOST");
  if (!enabled || std::string_view{enabled} != "1")
    GTEST_SKIP() << "Requires explicit Wayland host qualification";
  CConnection connection;
  ASSERT_TRUE(connection.HasDisplay());
  auto& display = connection.GetDisplay();
  auto registry = display.get_registry();
  wayland::color_manager_v1_t manager;
  wayland::compositor_t compositor;
  auto state = std::make_shared<CWaylandColorCapabilityCallbackState>();
  registry.on_global() = [&](uint32_t name, const std::string& interface, uint32_t version)
  {
    if (interface == "wl_compositor" && version >= 1 && !compositor)
      registry.bind(name, compositor, 1);
    if (interface == "wp_color_manager_v1" && version >= 1 && !manager)
    {
      const auto binding = state->BeginDiscovery(name).bindingGeneration;
      registry.bind(name, manager, 1);
      auto callbacks = CreateColorManagerCallbackBundle(
          state, binding,
          static_cast<uint32_t>(wayland::color_manager_v1_render_intent::perceptual));
      manager.on_supported_intent() = std::move(callbacks.supportedIntent);
      manager.on_supported_feature() = std::move(callbacks.supportedFeature);
      manager.on_supported_tf_named() = std::move(callbacks.supportedTransfer);
      manager.on_supported_primaries_named() = std::move(callbacks.supportedPrimaries);
      manager.on_done() = std::move(callbacks.done);
    }
  };
  display.roundtrip();
  display.roundtrip();
  ASSERT_TRUE(manager);
  ASSERT_TRUE(compositor);
  const auto publication = state->GetPublication();
  ASSERT_TRUE(hdr ? publication.SupportsLinearHdrImageDescription()
                  : publication.SupportsLinearSdrImageDescription());
  auto surface = compositor.create_surface();
  auto colorSurface = manager.get_surface(surface);
  auto identity = CandidateIdentity();
  identity.capabilityGlobalName = publication.activeGlobalName;
  identity.capabilityBindingGeneration = publication.activeBindingGeneration;
  identity.capabilityGeneration = publication.snapshot.generation;
  auto linear = hdr ? Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                               OutputColorTransfer::PQ)
                    : Contract(OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709,
                               OutputColorTransfer::SDR);
  if (hdr)
    linear.linearHdrBt2020 = true;
  else
    linear.linearSdrReferenceWhiteNits = 100;
  const auto valid = [state, identity](const WaylandImageDescriptionPreparationRequest& req)
  {
    const auto current = state->GetPublication();
    return req.IsValid() && req.candidateIdentity && *req.candidateIdentity == identity &&
           SupportsWaylandImageDescriptionContract(current, req.parameters) &&
           current.activeGlobalName == identity.capabilityGlobalName &&
           current.activeBindingGeneration == identity.capabilityBindingGeneration &&
           current.snapshot.generation == identity.capabilityGeneration;
  };
  WaylandCandidateImageDescriptionSurfaceGate gate;
  gate.BindSurface(identity.surface, identity.drawable);
  unsigned marshals = 0;
  auto protocol = CreateWaylandImageDescriptionProtocolObjectFactory(
      manager, state, valid, {}, {},
      [&](const WaylandImageDescriptionPreparationSnapshot& prep,
          WaylandImageDescriptionNativeAttachment attach)
      {
        using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
        if (!valid(prep.request) || !gate.CanMutateCandidate(identity) || !attach(colorSurface,
               wayland::color_manager_v1_render_intent::perceptual))
          return Result::REJECTED_BEFORE_MARSHAL;
        ++marshals;
        return Result::MARSHALLED;
      });
  ASSERT_TRUE(protocol);
  CWaylandImageDescriptionPreparationBackend backend(protocol);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(identity, linear, factory);
  ASSERT_TRUE(owner);
  executor->Drain();
  // The compositor may complete creation asynchronously. This bounded wait is
  // fixture-only, not a production owner wait or new scheduling mechanism.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (owner->GetSnapshot().state == WaylandCandidateImageDescriptionState::PENDING &&
         std::chrono::steady_clock::now() < deadline)
  {
    display.roundtrip();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  EXPECT_TRUE(owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                               identity.outputPolicy, identity.surface, identity.drawable,
                               {publication, identity.colorManagerOwnerIdentity}));
  auto missing = publication;
  missing.snapshot.supportsSetLuminances = false;
  EXPECT_FALSE(owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                                identity.outputPolicy, identity.surface, identity.drawable,
                                {missing, identity.colorManagerOwnerIdentity}));
  if (hdr)
  {
    missing = publication;
    missing.snapshot.supportsBt2020Primaries = false;
    EXPECT_FALSE(owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
                                  identity.outputPolicy, identity.surface, identity.drawable,
                                  {missing, identity.colorManagerOwnerIdentity}));
    missing = publication;
    missing.snapshot.supportsLinearTransfer = false;
    EXPECT_FALSE(SupportsWaylandImageDescriptionContract(missing, linear));
  }
  EXPECT_EQ(marshals, 0U);
  ASSERT_TRUE(gate.SetCandidateAuthority(identity));
  EXPECT_FALSE(gate.CanMutateUnscoped());
  ASSERT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  ASSERT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
  EXPECT_EQ(marshals, 1U);
  // This is an unmapped test surface. Commit only the colour description, no buffer.
  surface.commit();
  display.roundtrip();
  ASSERT_TRUE(gate.ClearCandidateAuthority(identity));
  ASSERT_TRUE(gate.CanMutateUnscoped());
  colorSurface.unset_image_description();
  surface.commit();
  display.roundtrip();
  auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  ASSERT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  display.roundtrip();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  const std::string prefix = hdr ? "g3_linear_hdr_description_" : "g3_linear_description_";
  ::testing::Test::RecordProperty(prefix + "ready", 1);
  ::testing::Test::RecordProperty(prefix + "marshals", static_cast<int>(marshals));
  ::testing::Test::RecordProperty(prefix + "retirements", 1);
}
} // namespace

TEST(TestWaylandImageDescriptionPreparationProtocol, LinearSdrPhysicalDescriptionAndAttachment)
{
  QualifyLinearPhysicalDescriptionAndAttachment(false);
}

TEST(TestWaylandImageDescriptionPreparationProtocol, LinearHdrPhysicalDescriptionAndAttachment)
{
  QualifyLinearPhysicalDescriptionAndAttachment(true);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     BackendDefersProtocolCreationUntilAcceptedOwnerTaskExecutes)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedProtocolExecutorDrain executorDrain(executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);

  const auto result = factory.Create(Request());
  ASSERT_TRUE(result.IsCreated());
  ASSERT_EQ(protocolFactory->resources.size(), 1U);
  EXPECT_EQ(protocolFactory->resources[0]->createAndArmCount, 0U);
  EXPECT_EQ(executor->Pending(), 1U);

  executor->Drain();
  EXPECT_EQ(protocolFactory->resources[0]->createAndArmCount, 1U);
  EXPECT_EQ(result.preparation->GetSnapshot().state,
            WaylandImageDescriptionPreparationState::PREPARING);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     ReadyResourceIsRetainedUntilExactOwnerThreadRetirement)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();

  ASSERT_TRUE(protocolFactory->resources[0]->ready);
  protocolFactory->resources[0]->ready();
  EXPECT_EQ(preparation->GetSnapshot().state,
            WaylandImageDescriptionPreparationState::READY);
  EXPECT_EQ(protocolFactory->resources[0]->destroyCount, 0U);

  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  EXPECT_EQ(executor->Pending(), 1U);
  executor->Drain();

  EXPECT_EQ(protocolFactory->resources[0]->destroyCount, 1U);
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     CandidateAttachmentUsesTypedOwnerMarshalPath)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedProtocolExecutorDrain executorDrain(executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      CandidateIdentity(), Contract(OutputSurfaceEncoding::PQ, OutputColorPrimaries::BT2020,
                                   OutputColorTransfer::PQ),
      factory);
  ASSERT_TRUE(owner);
  executor->Drain();
  ASSERT_EQ(protocolFactory->resources.size(), 1U);
  ASSERT_TRUE(protocolFactory->resources.front()->ready);
  protocolFactory->resources.front()->ready();
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  EXPECT_EQ(protocolFactory->resources.front()->attachCount, 0U);

  EXPECT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  EXPECT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::QUEUED);
  EXPECT_EQ(protocolFactory->resources.front()->candidateAttachCount, 0U);
  executor->Drain();

  EXPECT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
  EXPECT_EQ(protocolFactory->resources.front()->candidateAttachCount, 1U);
  EXPECT_EQ(protocolFactory->resources.front()->attachCount, 0U);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     FailedProtocolCallbackPreservesCleanupObligation)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);
  const auto preparation = Create(factory, *executor);
  const auto completion = preparation->GetPhysicalCompletionRecord();

  ASSERT_TRUE(protocolFactory->resources[0]->failed);
  protocolFactory->resources[0]->failed();
  EXPECT_EQ(preparation->GetSnapshot().state,
            WaylandImageDescriptionPreparationState::FAILED);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(protocolFactory->resources[0]->destroyCount, 0U);

  ASSERT_EQ(preparation->Retire(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(protocolFactory->resources[0]->destroyCount, 1U);
  EXPECT_TRUE(completion->GetSnapshot().complete);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     ProtocolCreationExceptionReconcilesToFailedWithoutFalseCompletion)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  protocolFactory->throwNext = true;
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);

  const auto result = factory.Create(Request());
  ASSERT_TRUE(result.IsCreated());
  const auto completion = result.preparation->GetPhysicalCompletionRecord();
  executor->Drain();

  EXPECT_EQ(result.preparation->GetSnapshot().state,
            WaylandImageDescriptionPreparationState::FAILED);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(protocolFactory->resources[0]->createAndArmCount, 1U);

  ASSERT_EQ(result.preparation->Retire(),
            WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  EXPECT_EQ(protocolFactory->resources[0]->destroyCount, 1U);
  EXPECT_TRUE(completion->GetSnapshot().complete);
}

TEST(TestWaylandImageDescriptionPreparationProtocol,
     RejectedOwnerAdmissionNeverCreatesProtocolOrConsumesGeneration)
{
  auto protocolFactory = std::make_shared<CFakeProtocolFactory>();
  CWaylandImageDescriptionPreparationBackend backend(protocolFactory);
  auto executor = std::make_shared<CFakeOwnerExecutor>();
  CScopedProtocolExecutorDrain executorDrain(executor);
  CWaylandImageDescriptionPreparationFactory factory(backend, executor);

  executor->SetResult(
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  const auto rejected = factory.Create(Request());
  EXPECT_EQ(rejected.status,
            WaylandImageDescriptionPreparationCreateStatus::OWNER_ADMISSION_CLOSED);
  EXPECT_FALSE(rejected.IsCreated());
  ASSERT_EQ(protocolFactory->resources.size(), 1U);
  EXPECT_EQ(protocolFactory->resources[0]->createAndArmCount, 0U);

  executor->SetResult(WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED);
  const auto accepted = Create(factory, *executor);
  EXPECT_EQ(accepted->GetSnapshot().preparedResourceGeneration, 1U);
  ASSERT_EQ(protocolFactory->resources.size(), 2U);
  EXPECT_EQ(protocolFactory->resources[1]->createAndArmCount, 1U);
}

} // namespace KODI::WINDOWING::WAYLAND
