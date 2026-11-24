/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererLibplacebo.h"
#include "ServiceBroker.h"
#include "rendering/GraphicsSessionAuthority.h"

#include <memory>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
class CFactoryRenderer final : public CBaseRenderer
{
public:
  explicit CFactoryRenderer(bool configureResult) : m_configureResult(configureResult) {}

  bool Configure(const VideoPicture&, float, unsigned int) override { return m_configureResult; }
  bool IsConfigured() override { return m_configureResult; }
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

private:
  bool m_configureResult;
};

std::vector<std::string> g_attempts;
bool g_defaultConstructs{true};
bool g_standaloneConstructs{true};
bool g_standaloneConfigures{true};
const VIDEOPLAYER::RendererCreationContext* g_seenContext{};

CBaseRenderer* CreateDefault(CVideoBuffer*)
{
  g_attempts.emplace_back("default");
  return g_defaultConstructs ? new CFactoryRenderer(true) : nullptr;
}

CBaseRenderer* CreateStandalone(CVideoBuffer*)
{
  g_attempts.emplace_back("standalone-libplacebo");
  return g_standaloneConstructs ? new CFactoryRenderer(g_standaloneConfigures) : nullptr;
}

CBaseRenderer* CreateThird(CVideoBuffer*)
{
  g_attempts.emplace_back("aaa-third-renderer");
  return nullptr;
}

class CFactoryBuffer final : public CVideoBuffer
{
public:
  CFactoryBuffer() : CVideoBuffer(0) {}
};

CBaseRenderer* CreateVaapiCompatible(CVideoBuffer* buffer)
{
  g_attempts.emplace_back("vaapi");
  return dynamic_cast<CFactoryBuffer*>(buffer) ? new CFactoryRenderer(true) : nullptr;
}

CBaseRenderer* CreateContextRenderer(CVideoBuffer*,
                                     const VIDEOPLAYER::RendererCreationContext& context)
{
  g_seenContext = &context;
  return new CFactoryRenderer(true);
}

CBaseRenderer* CreateNativeContextRenderer(
    CVideoBuffer*, const VIDEOPLAYER::RendererCreationContext& context)
{
  g_attempts.emplace_back("vulkan-native");
  g_seenContext = &context;
  return new CFactoryRenderer(true);
}

class RenderFactorySelectionTest : public testing::Test
{
protected:
  void SetUp() override
  {
    VIDEOPLAYER::CRendererFactory::ClearRenderer();
    g_attempts.clear();
    g_defaultConstructs = true;
    g_standaloneConstructs = true;
    g_standaloneConfigures = true;
    g_seenContext = nullptr;
  }

  void TearDown() override { VIDEOPLAYER::CRendererFactory::ClearRenderer(); }

  void RegisterAll()
  {
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("aaa-third-renderer", CreateThird);
  }
};
} // unnamed namespace

TEST(RendererFactoryContextTest, CarriesTheBorrowedDependencyWithoutChangingLegacyCallbacks)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  VIDEOPLAYER::CRendererFactory::RegisterRendererWithContext("context", CreateContextRenderer);

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* sentinel = reinterpret_cast<KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph*>(
      static_cast<uintptr_t>(1));
  VIDEOPLAYER::RendererCreationContext context{sentinel, token};
  std::unique_ptr<CBaseRenderer> renderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer("context", nullptr, context)};

  ASSERT_NE(renderer, nullptr);
  ASSERT_NE(g_seenContext, nullptr);
  EXPECT_EQ(g_seenContext->vulkanVideoGraph, sentinel);
  EXPECT_EQ(g_seenContext->vulkanVideoRuntimeValid, token);
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
}

TEST(RendererFactoryContextTest, NativeContextWinsExplicitStandaloneSelection)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  VIDEOPLAYER::CRendererFactory::RegisterRendererWithContext("vulkan-native",
                                                            CreateNativeContextRenderer);

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* sentinel = reinterpret_cast<KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph*>(
      static_cast<uintptr_t>(2));
  VIDEOPLAYER::RendererCreationContext context{sentinel, token};
  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(
      RENDER_METHOD_STANDALONE_LIBPLACEBO, false);

  std::string selectedRendererId;
  std::unique_ptr<CBaseRenderer> renderer{VIDEOPLAYER::CRendererFactory::CreateRenderer(
      selection, nullptr, context, &selectedRendererId)};

  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(selectedRendererId, "vulkan-native");
  ASSERT_NE(g_seenContext, nullptr);
  EXPECT_EQ(g_seenContext->vulkanVideoGraph, sentinel);
  EXPECT_EQ(g_seenContext->vulkanVideoRuntimeValid, token);
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
}

TEST(RendererFactorySessionAuthority, OpenGLSessionUsesOnlyStandaloneLibplacebo)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  g_attempts.clear();
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("aaa-third-renderer", CreateThird);

  auto authority = std::make_shared<KODI::RENDERING::CGraphicsSessionAuthority>();
  ASSERT_EQ(authority->Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  ASSERT_TRUE(CServiceBroker::RegisterGraphicsSessionAuthority(authority));

  const auto legacySelection = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  std::string selected;
  std::unique_ptr<CBaseRenderer> renderer{VIDEOPLAYER::CRendererFactory::CreateRenderer(
      legacySelection, nullptr, VIDEOPLAYER::RendererCreationContext{}, &selected)};
  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(selected, "standalone-libplacebo");
  EXPECT_EQ(g_attempts, std::vector<std::string>{"standalone-libplacebo"});
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::CreateRenderer("default", nullptr), nullptr);

  CServiceBroker::UnregisterGraphicsSessionAuthority(authority.get());
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
}

TEST(RendererFactorySessionAuthority, OpenGLSessionDoesNotFallBackToLegacyDefault)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  g_attempts.clear();
  g_standaloneConstructs = false;
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);

  auto authority = std::make_shared<KODI::RENDERING::CGraphicsSessionAuthority>();
  ASSERT_EQ(authority->Commit(RenderBackend::OPENGL, "wayland"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  ASSERT_TRUE(CServiceBroker::RegisterGraphicsSessionAuthority(authority));

  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  std::string selected;
  std::unique_ptr<CBaseRenderer> renderer{VIDEOPLAYER::CRendererFactory::CreateRenderer(
      selection, nullptr, VIDEOPLAYER::RendererCreationContext{}, &selected)};
  EXPECT_EQ(renderer, nullptr);
  EXPECT_TRUE(selected.empty());
  EXPECT_EQ(g_attempts, std::vector<std::string>{"standalone-libplacebo"});

  CServiceBroker::UnregisterGraphicsSessionAuthority(authority.get());
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
}

TEST(RendererFactorySessionAuthority, VulkanSessionHasNoLegacyOrOpenGLFallback)
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  g_attempts.clear();
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
  VIDEOPLAYER::CRendererFactory::RegisterRendererWithContext("vulkan-native",
                                                            CreateNativeContextRenderer);

  auto authority = std::make_shared<KODI::RENDERING::CGraphicsSessionAuthority>();
  ASSERT_EQ(authority->Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  ASSERT_TRUE(CServiceBroker::RegisterGraphicsSessionAuthority(authority));

  auto token = std::make_shared<std::atomic_bool>(true);
  auto* sentinel = reinterpret_cast<KODI::RENDERING::VULKAN::VulkanRuntimeVideoGraph*>(
      static_cast<uintptr_t>(3));
  VIDEOPLAYER::RendererCreationContext context{sentinel, token};
  const auto explicitOpenGl = VIDEOPLAYER::ResolveRendererFactorySelection(
      RENDER_METHOD_STANDALONE_LIBPLACEBO, false);
  std::string selected;
  std::unique_ptr<CBaseRenderer> renderer{VIDEOPLAYER::CRendererFactory::CreateRenderer(
      explicitOpenGl, nullptr, context, &selected)};
  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(selected, "vulkan-native");
  EXPECT_EQ(g_seenContext->vulkanVideoGraph, sentinel);
  EXPECT_EQ(g_attempts, std::vector<std::string>{"vulkan-native"});

  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  g_attempts.clear();
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::CreateRenderer(explicitOpenGl, nullptr, context),
            nullptr);
  EXPECT_TRUE(g_attempts.empty());

  CServiceBroker::UnregisterGraphicsSessionAuthority(authority.get());
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
}

TEST(RendererFactorySelectionContract, OptInResolutionIsTypedAndIndependentOfRenderMethod)
{
  const auto defaultSelection = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  EXPECT_EQ(defaultSelection.selection, VIDEOPLAYER::RendererFactorySelection::DEFAULT_REFERENCE);
  EXPECT_EQ(defaultSelection.origin, VIDEOPLAYER::RendererFactorySelectionOrigin::DEFAULT);

  const auto standaloneSelection = VIDEOPLAYER::ResolveRendererFactorySelection(true);
  EXPECT_EQ(standaloneSelection.selection,
            VIDEOPLAYER::RendererFactorySelection::STANDALONE_LIBPLACEBO);
  EXPECT_EQ(standaloneSelection.origin,
            VIDEOPLAYER::RendererFactorySelectionOrigin::ADVANCED_SETTING);
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::RendererId(defaultSelection.selection), "default");
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::RendererId(standaloneSelection.selection),
            "standalone-libplacebo");

  // RENDER_METHOD_LIBPLACEBO remains a render-method/color-policy enum. It
  // cannot enter the typed renderer-instance selection resolver.
  const int legacyRenderMethod = RENDER_METHOD_LIBPLACEBO;
  EXPECT_EQ(legacyRenderMethod, RENDER_METHOD_LIBPLACEBO);
  EXPECT_EQ(VIDEOPLAYER::ResolveRendererFactorySelection(false).selection,
            VIDEOPLAYER::RendererFactorySelection::DEFAULT_REFERENCE);
}

TEST_F(RenderFactorySelectionTest, DefaultReferenceProbesCompatibleFactoriesThenDefault)
{
  RegisterAll();

  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  std::string selectedRendererId;
  std::unique_ptr<CBaseRenderer> renderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, nullptr, &selectedRendererId)};

  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(selectedRendererId, "default");
  EXPECT_EQ(g_attempts, (std::vector<std::string>{"aaa-third-renderer", "default"}));
}

TEST_F(RenderFactorySelectionTest, DefaultReferenceSelectsBufferQualifiedVaapiShapedFactory)
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("vaapi", CreateVaapiCompatible);

  CFactoryBuffer buffer;
  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  std::string selectedRendererId;
  std::unique_ptr<CBaseRenderer> renderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, &buffer, &selectedRendererId)};

  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(selectedRendererId, "vaapi");
  EXPECT_EQ(g_attempts, std::vector<std::string>{"vaapi"});
}

TEST_F(RenderFactorySelectionTest, ExplicitStandaloneUsesOnlyStandaloneFactoryWithoutFallback)
{
  RegisterAll();
  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(true);

  std::unique_ptr<CBaseRenderer> renderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, nullptr)};
  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(g_attempts, std::vector<std::string>{"standalone-libplacebo"});

  g_attempts.clear();
  g_standaloneConstructs = false;
  renderer.reset(VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, nullptr));
  EXPECT_EQ(renderer, nullptr);
  EXPECT_EQ(g_attempts, std::vector<std::string>{"standalone-libplacebo"});
}

TEST_F(RenderFactorySelectionTest, MissingSelectedFactoryFailsDeterministically)
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);

  const auto standalone = VIDEOPLAYER::ResolveRendererFactorySelection(true);
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::CreateRenderer(standalone, nullptr), nullptr);
  EXPECT_TRUE(g_attempts.empty());

  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CreateStandalone);
  const auto reference = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  EXPECT_EQ(VIDEOPLAYER::CRendererFactory::CreateRenderer(reference, nullptr), nullptr);
  EXPECT_TRUE(g_attempts.empty());
}

TEST_F(RenderFactorySelectionTest, ConfigureFailureCannotCauseFactoryFallback)
{
  RegisterAll();
  g_standaloneConfigures = false;

  const auto selection = VIDEOPLAYER::ResolveRendererFactorySelection(true);
  std::unique_ptr<CBaseRenderer> renderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(selection, nullptr)};
  ASSERT_NE(renderer, nullptr);
  EXPECT_FALSE(renderer->Configure({}, 0.0F, 0));
  EXPECT_EQ(g_attempts, std::vector<std::string>{"standalone-libplacebo"});
}

TEST_F(RenderFactorySelectionTest, RegisteredStandaloneShellCannotChangeDefaultSelection)
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateDefault);
  ASSERT_TRUE(CRendererLibplacebo::Register());

  const auto reference = VIDEOPLAYER::ResolveRendererFactorySelection(false);
  std::unique_ptr<CBaseRenderer> defaultRenderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(reference, nullptr)};
  ASSERT_NE(defaultRenderer, nullptr);
  EXPECT_EQ(g_attempts, std::vector<std::string>{"default"});

  const auto standalone = VIDEOPLAYER::ResolveRendererFactorySelection(true);
  std::unique_ptr<CBaseRenderer> standaloneRenderer{
      VIDEOPLAYER::CRendererFactory::CreateRenderer(standalone, nullptr)};
  ASSERT_NE(standaloneRenderer, nullptr);
  EXPECT_NE(dynamic_cast<CRendererLibplacebo*>(standaloneRenderer.get()), nullptr);
  EXPECT_EQ(standaloneRenderer->GetSubmissionCapacity(), RendererSubmissionCapacity::BLOCKED);
}
