#include "VulkanGuiLiveTextureAssociation.h"

#include "guilib/Texture.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <utility>
namespace KODI::RENDERING::VULKAN
{
namespace
{
const char* SnapshotStatusName(VulkanGuiTextureSourceSnapshotStatus status) noexcept
{
  switch (status)
  {
    case VulkanGuiTextureSourceSnapshotStatus::SUCCESS: return "SUCCESS";
    case VulkanGuiTextureSourceSnapshotStatus::INVALID_SOURCE: return "INVALID_SOURCE";
    case VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE: return "SOURCE_UNAVAILABLE";
    case VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_FORMAT: return "UNSUPPORTED_FORMAT";
    case VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SWIZZLE: return "UNSUPPORTED_SWIZZLE";
    case VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_SCALING: return "UNSUPPORTED_SCALING";
    case VulkanGuiTextureSourceSnapshotStatus::MIPMAPPING_UNSUPPORTED: return "MIPMAPPING_UNSUPPORTED";
    case VulkanGuiTextureSourceSnapshotStatus::UNSUPPORTED_COLOR_DOMAIN: return "UNSUPPORTED_COLOR_DOMAIN";
    case VulkanGuiTextureSourceSnapshotStatus::ALLOCATION_FAILED: return "ALLOCATION_FAILED";
  }
  return "UNKNOWN";
}

const char* ResolveStatusName(VulkanGuiTextureResolveStatus status) noexcept
{
  switch (status)
  {
    case VulkanGuiTextureResolveStatus::READY: return "READY";
    case VulkanGuiTextureResolveStatus::PENDING: return "PENDING";
    case VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY: return "PENDING_DEPENDENCY";
    case VulkanGuiTextureResolveStatus::INVALID_SOURCE: return "INVALID_SOURCE";
    case VulkanGuiTextureResolveStatus::UNSUPPORTED: return "UNSUPPORTED";
    case VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE: return "FAILED_PRE_ISSUE";
    case VulkanGuiTextureResolveStatus::CONTAINED: return "CONTAINED";
  }
  return "UNKNOWN";
}
} // namespace

VulkanGuiTextureResolveResult VulkanGuiLiveTextureAssociation::Resolve(const CTexture& texture) noexcept
{
  return ResolveInternal(texture, false);
}

VulkanGuiTextureResolveResult VulkanGuiLiveTextureAssociation::ResolveForDraw(
    const CTexture& texture) noexcept
{
  return ResolveInternal(texture, true);
}

VulkanGuiTextureResolverPollStatus VulkanGuiLiveTextureAssociation::Poll() noexcept
{
  for (auto it = m_sources.begin(); it != m_sources.end();)
  {
    if (!it->second.sourceLifetime.expired())
    {
      ++it;
      continue;
    }
    if (m_resolver && it->second.snapshot)
      static_cast<void>(m_resolver->RetireDestroyedSource(it->second.snapshot->Identity()));
    it = m_sources.erase(it);
  }
  return m_resolver ? m_resolver->Poll() : VulkanGuiTextureResolverPollStatus::FAILED;
}

VulkanGuiTextureResolveResult VulkanGuiLiveTextureAssociation::ResolveInternal(
    const CTexture& texture, bool allowPendingDependency) noexcept
{
  const auto identity = texture.SourceIdentity();
  if (!identity.IsValid() || !m_resolver)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-DRAW phase=SOURCE_ASSOCIATION sourceInstance={} generation={} "
        "identityValid={} resolverAvailable={} result=INVALID_SOURCE reason={}",
        identity.instance.value, identity.generation.value, identity.IsValid(),
        m_resolver != nullptr, !identity.IsValid() ? "invalid_source_identity" : "resolver_absent");
    return {};
  }

  if (const auto found = m_sources.find(identity); found != m_sources.end())
  {
    auto result = allowPendingDependency ? m_resolver->ResolveForDraw(found->second.snapshot)
                                         : m_resolver->Resolve(found->second.snapshot);
    if (result.status == VulkanGuiTextureResolveStatus::INVALID_SOURCE)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGINFO,
          "VULKAN-GUI-DRAW phase=SOURCE_RESOLVE sourceInstance={} generation={} "
          "snapshotIdentity={} result={} reason=resolver_rejected_associated_snapshot",
          identity.instance.value, identity.generation.value, found->second.snapshot->Identity(),
          ResolveStatusName(result.status));
    }
    return result;
  }

  auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture);
  if (captured.status != VulkanGuiTextureSourceSnapshotStatus::SUCCESS)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-DRAW phase=SOURCE_SNAPSHOT sourceInstance={} generation={} "
        "snapshotStatus={} pixels={} textureExtent={}x{} imageExtent={}x{} pitch={} "
        "format={} swizzle={} scaling={} mipmapped={} reason=snapshot_capture_rejected",
        identity.instance.value, identity.generation.value, SnapshotStatusName(captured.status),
        texture.GetPixels() ? "non-null" : "null", texture.GetTextureWidth(),
        texture.GetTextureHeight(), texture.GetWidth(), texture.GetHeight(), texture.GetPitch(),
        static_cast<int>(texture.GetFormat()), static_cast<int>(texture.GetSwizzle()),
        static_cast<int>(texture.GetScalingMethod()), texture.IsMipmapped());
    VulkanGuiTextureResolveResult result;
    result.status = captured.status == VulkanGuiTextureSourceSnapshotStatus::SOURCE_UNAVAILABLE
                        ? VulkanGuiTextureResolveStatus::INVALID_SOURCE
                        : VulkanGuiTextureResolveStatus::UNSUPPORTED;
    return result;
  }

  std::shared_ptr<const VulkanGuiTextureSourceSnapshot> replacement;
  std::weak_ptr<const char> sourceLifetime;
  try
  {
    sourceLifetime = texture.SourceLifetimeToken();
    replacement = std::make_shared<const VulkanGuiTextureSourceSnapshot>(
        std::move(captured.snapshot));
  }
  catch (...)
  {
    VulkanGuiTextureResolveResult result;
    result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
    return result;
  }

  for (auto it = m_sources.begin(); it != m_sources.end();)
  {
    if (it->first.instance == identity.instance)
    {
      (void)m_resolver->RetireSource(it->second.snapshot->Identity());
      it = m_sources.erase(it);
    }
    else
      ++it;
  }

  m_sources.emplace(identity, Entry{replacement, std::move(sourceLifetime)});
  auto result = allowPendingDependency ? m_resolver->ResolveForDraw(replacement)
                                       : m_resolver->Resolve(replacement);
  if (result.status == VulkanGuiTextureResolveStatus::INVALID_SOURCE)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-DRAW phase=SOURCE_RESOLVE sourceInstance={} generation={} "
        "snapshotIdentity={} result={} reason=resolver_rejected_new_snapshot",
        identity.instance.value, identity.generation.value, replacement->Identity(),
        ResolveStatusName(result.status));
  }
  return result;
}

uint64_t VulkanGuiLiveTextureAssociation::SnapshotIdentity(GUITextureSourceIdentity identity) const noexcept
{
  const auto found = m_sources.find(identity);
  return found == m_sources.end() ? 0 : found->second.snapshot->Identity();
}

std::shared_ptr<const VulkanGuiTextureSourceSnapshot> VulkanGuiLiveTextureAssociation::Snapshot(
    GUITextureSourceIdentity identity) const noexcept
{
  const auto found = m_sources.find(identity);
  return found == m_sources.end() ? nullptr : found->second.snapshot;
}
} // namespace KODI::RENDERING::VULKAN
