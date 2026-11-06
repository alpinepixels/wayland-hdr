#include "WaylandGraphicsDeviceFeedback.h"

#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <drm.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <xf86drm.h>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
std::optional<dev_t> ResolveRenderNode(dev_t device)
{
  drmDevicePtr drmDevice{};
  if (drmGetDeviceFromDevId(device, 0, &drmDevice) != 0 || !drmDevice)
    return std::nullopt;

  std::optional<dev_t> result;
  if ((drmDevice->available_nodes & (1U << DRM_NODE_RENDER)) &&
      drmDevice->nodes[DRM_NODE_RENDER])
  {
    struct stat node{};
    if (stat(drmDevice->nodes[DRM_NODE_RENDER], &node) == 0 && S_ISCHR(node.st_mode))
      result = node.st_rdev;
  }
  drmFreeDevice(&drmDevice);
  return result;
}

dev_t DecodeDevice(const std::vector<uint8_t>& bytes)
{
  dev_t device{};
  if (bytes.size() >= sizeof(device))
    std::memcpy(&device, bytes.data(), sizeof(device));
  return device;
}
} // namespace

std::string FormatGraphicsPhysicalDeviceIdentity(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity identity)
{
  if (!identity.IsValid())
    return "unknown";
  return std::to_string((identity.value >> 32U) - 1U) + ":" +
         std::to_string((identity.value & 0xffffffffU) - 1U);
}

std::optional<std::string> SelectExactRenderNodePath(
    KODI::RENDERING::GraphicsPhysicalDeviceIdentity expected,
    const std::vector<DrmRenderNodeCandidate>& candidates)
{
  if (!expected.IsValid())
    return std::nullopt;
  std::optional<std::string> selected;
  for (const auto& candidate : candidates)
  {
    if (candidate.path.empty() || candidate.identity != expected)
      continue;
    if (selected)
      return std::nullopt;
    selected = candidate.path;
  }
  return selected;
}

std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> NormalizeDrmDeviceIdentity(
    dev_t compositorDevice, const DrmRenderNodeResolver& resolveRenderNode)
{
  if (compositorDevice == 0 || !resolveRenderNode)
    return std::nullopt;
  const auto renderNode = resolveRenderNode(compositorDevice);
  if (!renderNode || *renderNode == 0)
    return std::nullopt;
  if (major(*renderNode) == 0)
    return std::nullopt;
  return KODI::RENDERING::GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(
      static_cast<uint64_t>(major(*renderNode)), static_cast<uint64_t>(minor(*renderNode)));
}

std::pair<std::optional<dev_t>, const char*> SelectPreferredDrmDevice(
    uint32_t protocolVersion,
    std::optional<dev_t> mainDevice,
    const std::vector<WaylandGraphicsDeviceTranche>& tranches)
{
  if (protocolVersion < 6)
    return {mainDevice, "main_device"};
  const auto it = std::find_if(tranches.begin(), tranches.end(), [](const auto& tranche) {
    return (tranche.flags & 2U) != 0 && tranche.device.has_value();
  });
  return it == tranches.end() ? std::pair{std::optional<dev_t>{}, "unavailable"}
                              : std::pair{it->device, "sampling_tranche"};
}

std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> NormalizeDrmDeviceIdentity(
    dev_t compositorDevice)
{
  return NormalizeDrmDeviceIdentity(compositorDevice, ResolveRenderNode);
}

bool CWaylandGraphicsDeviceFeedback::Start(wayland::surface_t& surface)
{
  if (!m_dmabuf || m_dmabuf.get_version() < 4)
    return false;
  m_protocolVersion = m_dmabuf.get_version();
  Stop();
  m_feedback = m_dmabuf.get_surface_feedback(surface);
  if (!m_feedback)
    return false;

  m_feedback.on_main_device() = [this](wayland::array_t device) {
    m_mainDevice = DecodeDevice(static_cast<std::vector<uint8_t>>(device));
  };
  m_feedback.on_tranche_target_device() = [this](wayland::array_t device) {
    if (!m_currentTranche)
      m_currentTranche = WaylandGraphicsDeviceTranche{};
    m_currentTranche->device = DecodeDevice(static_cast<std::vector<uint8_t>>(device));
  };
  m_feedback.on_tranche_flags() = [this](auto flags) {
    if (!m_currentTranche)
      m_currentTranche = WaylandGraphicsDeviceTranche{};
    m_currentTranche->flags = static_cast<uint32_t>(flags);
  };
  m_feedback.on_tranche_done() = [this]() {
    if (m_currentTranche)
    {
      m_tranches.emplace_back(*m_currentTranche);
      m_currentTranche.reset();
    }
  };
  m_feedback.on_done() = [this]() { Complete(); };
  return true;
}

void CWaylandGraphicsDeviceFeedback::Stop() noexcept
{
  m_feedback = wayland::zwp_linux_dmabuf_feedback_v1_t{};
  m_mainDevice.reset();
  m_currentTranche.reset();
  m_tranches.clear();
}

void CWaylandGraphicsDeviceFeedback::Complete()
{
  const auto [candidate, source] =
      SelectPreferredDrmDevice(m_protocolVersion, m_mainDevice, m_tranches);

  auto identity = candidate ? NormalizeDrmDeviceIdentity(*candidate) : std::nullopt;
  Publish(identity, source);
  CLog::Log(identity ? LOGINFO : LOGWARNING,
            "WAYLAND graphics-device feedback: protocol=v{} source={} identity={} generation={}",
            m_protocolVersion, source,
            identity ? FormatGraphicsPhysicalDeviceIdentity(*identity) : "unknown", m_generation);
  m_mainDevice.reset();
  m_tranches.clear();
}

void CWaylandGraphicsDeviceFeedback::Publish(
    std::optional<KODI::RENDERING::GraphicsPhysicalDeviceIdentity> identity, const char* source)
{
  if (identity == m_identity)
    return;
  m_identity = identity;
  m_source = source;
  ++m_generation;
}

} // namespace KODI::WINDOWING::WAYLAND
