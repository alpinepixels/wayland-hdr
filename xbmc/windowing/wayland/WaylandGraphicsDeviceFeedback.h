#pragma once

#include "rendering/GraphicsPhysicalDeviceIdentity.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <sys/types.h>
#include <utility>
#include <vector>

#include <wayland-extra-protocols.hpp>

struct wl_surface;

namespace KODI::WINDOWING::WAYLAND
{

using DrmRenderNodeResolver = std::function<std::optional<dev_t>(dev_t)>;

[[nodiscard]] std::string FormatGraphicsPhysicalDeviceIdentity(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity);

struct WaylandGraphicsDeviceTranche
{
  std::optional<dev_t> device;
  uint32_t flags{};
};

struct DrmRenderNodeCandidate
{
  std::string path;
  KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity;
};

//! Resolve only one exact canonical render-node identity; enumeration order is never authority.
[[nodiscard]] std::optional<std::string> SelectExactRenderNodePath(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity expected,
    const std::vector<DrmRenderNodeCandidate>& candidates);

[[nodiscard]] std::pair<std::optional<dev_t>, const char*> SelectPreferredDrmDevice(
    uint32_t protocolVersion,
    std::optional<dev_t> mainDevice,
    const std::vector<WaylandGraphicsDeviceTranche>& tranches);

[[nodiscard]] std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity>
NormalizeDrmDeviceIdentity(dev_t compositorDevice, const DrmRenderNodeResolver& resolveRenderNode);

[[nodiscard]] std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity>
NormalizeDrmDeviceIdentity(dev_t compositorDevice);

class CWaylandGraphicsDeviceFeedback final
{
public:
  CWaylandGraphicsDeviceFeedback() = default;

  CWaylandGraphicsDeviceFeedback(const CWaylandGraphicsDeviceFeedback&) = delete;
  CWaylandGraphicsDeviceFeedback& operator=(const CWaylandGraphicsDeviceFeedback&) = delete;
  ~CWaylandGraphicsDeviceFeedback() noexcept = default;

  [[nodiscard]] bool Start(wayland::surface_t& surface);
  void Stop() noexcept;
  [[nodiscard]] wayland::zwp_linux_dmabuf_v1_t& Protocol() noexcept { return m_dmabuf; }
  [[nodiscard]] std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> Identity() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] uint32_t ProtocolVersion() const noexcept { return m_protocolVersion; }
  [[nodiscard]] const char* Source() const noexcept { return m_source.c_str(); }

private:
  void Complete();
  void Publish(std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> identity,
               const char* source);

  wayland::zwp_linux_dmabuf_v1_t m_dmabuf;
  wayland::zwp_linux_dmabuf_feedback_v1_t m_feedback;
  std::optional<dev_t> m_mainDevice;
  std::optional<WaylandGraphicsDeviceTranche> m_currentTranche;
  std::vector<WaylandGraphicsDeviceTranche> m_tranches;
  std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> m_identity;
  std::string m_source;
  uint64_t m_generation{};
  uint32_t m_protocolVersion{};
};

} // namespace KODI::WINDOWING::WAYLAND
