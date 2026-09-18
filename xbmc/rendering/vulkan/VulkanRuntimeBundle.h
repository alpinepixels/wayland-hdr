#pragma once

#include <cstdint>
#include <string>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanRuntimeState
{
  UNINITIALIZED,
  PREPARING,
  READY,
  ACTIVE,
  RETIRING,
  TERMINAL,
};

struct VulkanRuntimeCapabilities
{
  std::string vendor;
  std::string renderer;
  std::string version;
  unsigned int versionMajor{};
  unsigned int versionMinor{};
  unsigned int maxTextureSize{2048};
};

//! Backend-neutral owner boundary for the single Vulkan execution bundle.
//! Native device, queue, completion, GUI, video, C1, O1B2 and WSI owners are
//! added by the admission/runtime slices without changing the render-system API.
class VulkanRuntimeBundle final
{
public:
  using BeginCallback = bool (*)(void*) noexcept;
  using EndCallback = bool (*)(void*) noexcept;
  using PresentCallback = void (*)(void*, bool, bool) noexcept;
  using ResetCallback = bool (*)(void*, int, int) noexcept;

  struct Callbacks
  {
    BeginCallback begin{};
    EndCallback end{};
    PresentCallback present{};
    ResetCallback reset{};
    void* context{};
  };

  VulkanRuntimeBundle() = default;
  explicit VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept;
  VulkanRuntimeBundle(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle& operator=(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle(VulkanRuntimeBundle&&) noexcept = default;
  VulkanRuntimeBundle& operator=(VulkanRuntimeBundle&&) noexcept = default;
  ~VulkanRuntimeBundle() = default;

  [[nodiscard]] VulkanRuntimeState State() const noexcept { return m_state; }
  [[nodiscard]] bool IsReady() const noexcept
  {
    return m_state == VulkanRuntimeState::READY || m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool IsActive() const noexcept { return m_state == VulkanRuntimeState::ACTIVE; }
  [[nodiscard]] const VulkanRuntimeCapabilities& Capabilities() const noexcept
  {
    return m_capabilities;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }

  void SetCallbacks(Callbacks callbacks) noexcept { m_callbacks = callbacks; }
  [[nodiscard]] bool MarkReady(VulkanRuntimeCapabilities capabilities) noexcept;
  [[nodiscard]] bool Activate() noexcept;
  [[nodiscard]] bool BeginFrame() noexcept;
  [[nodiscard]] bool EndFrame() noexcept;
  void Present(bool rendered, bool videoLayer) noexcept;
  [[nodiscard]] bool Reset(int width, int height) noexcept;
  [[nodiscard]] bool BeginRetire() noexcept;
  [[nodiscard]] bool FinishRetire() noexcept;

private:
  VulkanRuntimeState m_state{VulkanRuntimeState::UNINITIALIZED};
  VulkanRuntimeCapabilities m_capabilities;
  Callbacks m_callbacks;
  uint64_t m_generation{1};
};

} // namespace KODI::RENDERING::VULKAN
