#pragma once

#include "ServiceBroker.h"
#include "rendering/RenderSystem.h"
#include "settings/SettingsComponent.h"
#include "windowing/WinSystem.h"

#include <memory>

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanGuiTextureTestRenderSystem final : public CRenderSystemBase
{
public:
  VulkanGuiTextureTestRenderSystem() { m_maxTextureSize = 4096; }
  void SetSupportsNPOT(bool supports) { m_supportsNPOT = supports; }
  bool SupportsNPOT(bool) const override { return m_supportsNPOT; }
  bool InitRenderSystem() override { return true; }
  bool DestroyRenderSystem() override { return true; }
  bool ResetRenderSystem(int, int) override { return true; }
  bool BeginRender() override { return true; }
  bool EndRender() override { return true; }
  void PresentRender(bool, bool) override {}
  bool ClearBuffers(KODI::UTILS::COLOR::Color) override { return true; }
  bool IsExtSupported(const char*) const override { return false; }
  void SetViewPort(const CRect&) override {}
  void GetViewPort(CRect&) override {}
  void SetScissors(const CRect&) override {}
  void ResetScissors() override {}
  void CaptureStateBlock() override {}
  void ApplyStateBlock() override {}
  void SetCameraPosition(const CPoint&, int, int, float) override {}

private:
  bool m_supportsNPOT{true};
};

class VulkanGuiTextureTestWinSystem final : public CWinSystemBase
{
public:
  explicit VulkanGuiTextureTestWinSystem(CRenderSystemBase& renderSystem)
    : m_renderSystem(renderSystem)
  {
  }
  CRenderSystemBase* GetRenderSystem() override { return &m_renderSystem; }
  bool CreateNewWindow(const std::string&, bool, RESOLUTION_INFO&) override { return true; }
  bool ResizeWindow(int, int, int, int) override { return true; }
  bool SetFullScreen(bool, RESOLUTION_INFO&, bool) override { return true; }
  void Register(IDispResource*) override {}
  void Unregister(IDispResource*) override {}
  DisplayCapabilityQuery QueryDisplayCapabilities() const override { return {}; }

private:
  CRenderSystemBase& m_renderSystem;
};

class ScopedVulkanGuiTextureTestServices final
{
public:
  ScopedVulkanGuiTextureTestServices()
    : m_previousWinSystem(CServiceBroker::GetWinSystem()),
      m_previousSettings(CServiceBroker::GetSettingsComponent()),
      m_settings(std::make_shared<CSettingsComponent>())
  {
    CServiceBroker::RegisterSettingsComponent(m_settings);
    m_renderSystem = std::make_unique<VulkanGuiTextureTestRenderSystem>();
    m_winSystem = std::make_unique<VulkanGuiTextureTestWinSystem>(*m_renderSystem);
    CServiceBroker::RegisterWinSystem(m_winSystem.get());
  }

  ~ScopedVulkanGuiTextureTestServices()
  {
    CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    m_winSystem.reset();
    m_renderSystem.reset();
    CServiceBroker::RegisterSettingsComponent(m_previousSettings);
  }

  ScopedVulkanGuiTextureTestServices(const ScopedVulkanGuiTextureTestServices&) = delete;
  ScopedVulkanGuiTextureTestServices& operator=(const ScopedVulkanGuiTextureTestServices&) = delete;

private:
  CWinSystemBase* const m_previousWinSystem;
  const std::shared_ptr<CSettingsComponent> m_previousSettings;
  const std::shared_ptr<CSettingsComponent> m_settings;
  std::unique_ptr<VulkanGuiTextureTestRenderSystem> m_renderSystem;
  std::unique_ptr<VulkanGuiTextureTestWinSystem> m_winSystem;
};
} // namespace KODI::RENDERING::VULKAN::TEST
