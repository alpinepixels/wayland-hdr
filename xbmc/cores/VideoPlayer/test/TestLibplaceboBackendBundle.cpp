/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboBackendBundle.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.h"

#include <gtest/gtest.h>

#include <memory>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
constexpr GraphicsPhysicalDeviceIdentity DEVICE_A{17};
constexpr GraphicsPhysicalDeviceIdentity DEVICE_B{23};

GraphicsExecutionContextIdentity Context(GraphicsPhysicalDeviceIdentity device, uint64_t generation)
{
  return {GraphicsBackendType::OPENGL, device, generation};
}

LibplaceboExecutionDomain Domain(uint64_t generation)
{
  return {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation};
}

struct DestructionCounters
{
  int backend{};
  int context{};
  int target{};
  int completion{};
  int presenter{};
  int software{};
  int vaapi{};
  int external{};
};

class FakeBackend final : public ILibplaceboBackend
{
public:
  FakeBackend(GraphicsExecutionContextIdentity identity, LibplaceboExecutionDomain domain,
              int& destructions)
    : m_identity(identity), m_domain(domain), m_destructions(destructions)
  {
  }
  ~FakeBackend() override { ++m_destructions; }

  LibplaceboBackendSnapshot Snapshot() const override
  {
    return {reinterpret_cast<pl_log>(uintptr_t{1}), reinterpret_cast<pl_gpu>(uintptr_t{2}),
            m_identity, {}, true, m_domain};
  }
  void Shutdown() override {}

private:
  GraphicsExecutionContextIdentity m_identity;
  LibplaceboExecutionDomain m_domain;
  int& m_destructions;
};

class FakeContextObserver final : public IGraphicsExecutionContextObserver
{
public:
  FakeContextObserver(GraphicsExecutionContextIdentity identity, int& destructions)
    : m_observation{identity, true}, m_destructions(destructions)
  {
  }
  ~FakeContextObserver() override { ++m_destructions; }

  GraphicsExecutionContextObservation Observe() const override { return m_observation; }
  void Replace(GraphicsExecutionContextIdentity identity) { m_observation = {identity, true}; }
  void Lose() { m_observation = {{}, false}; }

private:
  GraphicsExecutionContextObservation m_observation;
  int& m_destructions;
};

class FakeTargetRealizer final : public IBackendRenderTargetRealizer
{
public:
  explicit FakeTargetRealizer(int& destructions) : m_destructions(destructions) {}
  ~FakeTargetRealizer() override { ++m_destructions; }

  LibplaceboRenderTargetAdmission CanProvide(const LibplaceboBackendSnapshot&,
                                             const LibplaceboRenderTargetRequest&) const override
  {
    return LibplaceboRenderTargetAdmission::UNAVAILABLE;
  }
  LibplaceboRenderTargetResult Create(const LibplaceboBackendSnapshot&,
                                      const LibplaceboRenderTargetRequest&) override
  {
    return {};
  }
  LibplaceboRenderTargetStatus Retire(LibplaceboRenderTargetResource&,
                                      const LibplaceboBackendSnapshot&) const override
  {
    return LibplaceboRenderTargetStatus::SUCCESS;
  }

private:
  int& m_destructions;
};

class FakeCompletionProvider final : public IRendererCompletionProvider
{
public:
  explicit FakeCompletionProvider(int& destructions) : m_destructions(destructions) {}
  ~FakeCompletionProvider() override { ++m_destructions; }

  RendererCompletionReservationResult Reserve(const RendererCompletionKey&,
                                              const GraphicsExecutionContextIdentity&,
                                              const LibplaceboExecutionDomain&) override
  {
    return {};
  }
  RendererCompletionProviderStatus CancelPreIssue(const RendererCompletionReservation&) override
  {
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  }
  RendererCompletionProviderStatus AttachAfterIssue(const RendererCompletionReservation&) override
  {
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  }
  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity&,
                                   const LibplaceboExecutionDomain&) override
  {
    return {};
  }
  RendererCompletionProviderStatus RemoveTerminal(const RendererCompletionReservation&) override
  {
    return RendererCompletionProviderStatus::INVALID_RESERVATION;
  }
  RendererCompletionRegistrySnapshot Snapshot() const override { return {}; }

private:
  int& m_destructions;
};

class FakePresenter final : public ILibplaceboPresenter
{
public:
  explicit FakePresenter(int& destructions) : m_destructions(destructions) {}
  ~FakePresenter() override { ++m_destructions; }
  LibplaceboPresentationResult Present(const LibplaceboPresentationRequest& request) override
  {
    return {request.work, LibplaceboOperationStatus::UNSUPPORTED};
  }

private:
  int& m_destructions;
};

class FakeExternalImageRealizer final : public IExternalImageRealizer
{
public:
  explicit FakeExternalImageRealizer(int& destructions) : m_destructions(destructions) {}
  ~FakeExternalImageRealizer() override { ++m_destructions; }

  LibplaceboOperationStatus CanImport(const LibplaceboDmaBufImportRequest&) const override
  {
    return LibplaceboOperationStatus::EXTERNAL_IMPORT_UNAVAILABLE;
  }
  LibplaceboDmaBufImportResult Import(const LibplaceboDmaBufImportRequest&) const override
  {
    return {};
  }
  LibplaceboPreparedImportIssueResult IssueStagingCopies(
      LibplaceboImportedResourceBundle&, const LibplaceboBackendSnapshot&) const override
  {
    return {LibplaceboOperationStatus::EXTERNAL_IMPORT_UNAVAILABLE, false};
  }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle&,
                                   const LibplaceboBackendSnapshot&) const override
  {
    return LibplaceboOperationStatus::SUCCESS;
  }

private:
  int& m_destructions;
};

class FakeFrameImporter final : public ILibplaceboFrameImporter
{
public:
  FakeFrameImporter(std::unique_ptr<IExternalImageRealizer> realizer, int& destructions)
    : m_realizer(std::move(realizer)), m_destructions(destructions)
  {
  }
  ~FakeFrameImporter() override { ++m_destructions; }

  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::VAAPI; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle&,
                                    const LibplaceboBackendSnapshot&) override
  {
    return LibplaceboOperationStatus::SUCCESS;
  }

private:
  std::unique_ptr<IExternalImageRealizer> m_realizer;
  int& m_destructions;
};

LibplaceboBackendBundle MakeBundle(DestructionCounters& counters,
                                    GraphicsExecutionContextIdentity identity,
                                    uint64_t domainGeneration = 100)
{
  LibplaceboBackendBundle bundle;
  bundle.backend = std::make_unique<FakeBackend>(identity, Domain(domainGeneration), counters.backend);
  bundle.contextObserver = std::make_unique<FakeContextObserver>(identity, counters.context);
  bundle.targetRealizer = std::make_unique<FakeTargetRealizer>(counters.target);
  bundle.completionProvider = std::make_unique<FakeCompletionProvider>(counters.completion);
  bundle.presenter = std::make_unique<FakePresenter>(counters.presenter);
  bundle.softwareImporter = std::make_unique<FakeFrameImporter>(
      std::make_unique<FakeExternalImageRealizer>(counters.external), counters.software);
  bundle.vaapiImporter = std::make_unique<FakeFrameImporter>(
      std::make_unique<FakeExternalImageRealizer>(counters.external), counters.vaapi);
  bundle.executionContext = identity;
  bundle.executionDomain = Domain(domainGeneration);
  bundle.capabilitySnapshot.backend = GraphicsBackendType::OPENGL;
  bundle.capabilitySnapshot.executionContext = identity;
  return bundle;
}
} // namespace

TEST(TestLibplaceboBackendBundle, RequiresEveryNeutralComponent)
{
  LibplaceboBackendBundle bundle;
  EXPECT_FALSE(bundle.IsComplete());

  DestructionCounters counters;
  bundle = MakeBundle(counters, Context(DEVICE_A, 7));
  EXPECT_TRUE(bundle.IsComplete());
}

TEST(TestLibplaceboBackendBundle, FakeBundleConstructsAndDestroysActualStandaloneGraph)
{
  DestructionCounters counters;
  EXPECT_TRUE(ProveStandaloneGraphConstruction(MakeBundle(counters, Context(DEVICE_A, 7))));
  EXPECT_EQ(counters.backend, 1);
  EXPECT_EQ(counters.context, 1);
  EXPECT_EQ(counters.target, 1);
  EXPECT_EQ(counters.completion, 1);
  EXPECT_EQ(counters.presenter, 1);
  EXPECT_EQ(counters.software, 1);
  EXPECT_EQ(counters.vaapi, 1);
  EXPECT_EQ(counters.external, 2);
}

TEST(TestLibplaceboBackendBundle, ObservationReplacementMakesPriorGenerationStale)
{
  int destructions{};
  FakeContextObserver observer(Context(DEVICE_A, 7), destructions);
  const auto old = observer.Observe();
  observer.Replace(Context(DEVICE_A, 8));
  const auto current = observer.Observe();

  EXPECT_TRUE(old.IsCurrentFor(Context(DEVICE_A, 7)));
  EXPECT_FALSE(current.IsCurrentFor(Context(DEVICE_A, 7)));
  EXPECT_TRUE(current.IsCurrentFor(Context(DEVICE_A, 8)));
  EXPECT_NE(old.identity, current.identity);
}

TEST(TestLibplaceboBackendBundle, PhysicalDeviceAndContextGenerationRemainIndependent)
{
  const auto sameDeviceRecreated = Context(DEVICE_A, 8);
  const auto differentDevice = Context(DEVICE_B, 7);
  EXPECT_EQ(Context(DEVICE_A, 7).physicalDevice, sameDeviceRecreated.physicalDevice);
  EXPECT_NE(Context(DEVICE_A, 7).contextGeneration, sameDeviceRecreated.contextGeneration);
  EXPECT_NE(Context(DEVICE_A, 7).physicalDevice, differentDevice.physicalDevice);
}

TEST(TestLibplaceboBackendBundle, ExecutionDomainIsIndependentFromContextGeneration)
{
  const auto context = Context(DEVICE_A, 7);
  const auto first = Domain(101);
  const auto second = Domain(102);

  EXPECT_EQ(context.physicalDevice, Context(DEVICE_A, 8).physicalDevice);
  EXPECT_NE(first, second);
  EXPECT_NE(first.generation, context.contextGeneration);
  EXPECT_NE(second.generation, context.contextGeneration);
}

TEST(TestLibplaceboBackendBundle, SameContextCanOwnDistinctBundleDomains)
{
  DestructionCounters firstCounters;
  DestructionCounters secondCounters;
  const auto context = Context(DEVICE_A, 7);
  auto first = MakeBundle(firstCounters, context, 101);
  auto second = MakeBundle(secondCounters, context, 102);

  ASSERT_TRUE(first.IsComplete());
  ASSERT_TRUE(second.IsComplete());
  EXPECT_EQ(first.executionContext, second.executionContext);
  EXPECT_NE(first.executionDomain, second.executionDomain);
  EXPECT_EQ(first.executionContext.physicalDevice, DEVICE_A);
}

TEST(TestLibplaceboBackendBundle, MismatchedBundleAuthorityFailsClosed)
{
  DestructionCounters counters;
  auto bundle = MakeBundle(counters, Context(DEVICE_A, 7), 101);
  ASSERT_TRUE(bundle.IsComplete());

  bundle.executionDomain = Domain(102);
  EXPECT_FALSE(bundle.IsComplete());

  bundle.executionDomain = Domain(101);
  bundle.capabilitySnapshot.executionContext = Context(DEVICE_B, 7);
  EXPECT_FALSE(bundle.IsComplete());
}

TEST(TestLibplaceboBackendBundle, UnavailableObservationIsExplicit)
{
  DestructionCounters counters;
  FakeContextObserver observer(Context(DEVICE_A, 7), counters.context);
  observer.Lose();
  EXPECT_FALSE(observer.Observe().IsAvailable());
}
} // namespace KODI::VIDEO::LIBPLACEBO
