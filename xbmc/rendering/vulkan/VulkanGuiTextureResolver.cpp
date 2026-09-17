#include "VulkanGuiTextureResolver.h"

#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiTextureResolver::VulkanGuiTextureResolver(
    GraphicsExecutionContextIdentity identity, VkPhysicalDevice physicalDevice, VkDevice device,
    VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
    VulkanGuiSamplerBank& samplers, VulkanGuiDescriptorPool& descriptors,
    VulkanGuiTextureUploadNativeApi uploadApi)
  : m_identity(identity),
    m_physicalDevice(physicalDevice),
    m_device(device),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_samplers(&samplers),
    m_descriptors(&descriptors),
    m_uploadApi(uploadApi)
{
}

VulkanGuiTextureResolver::~VulkanGuiTextureResolver() = default;

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::Resolve(
    const VulkanGuiTextureSourceSnapshot& source) noexcept
{
  VulkanGuiTextureResolveResult result;
  if (!source.IsValid() || source.Identity() == 0)
  {
    result.status = VulkanGuiTextureResolveStatus::INVALID_SOURCE;
    return result;
  }
  if (m_retiredSources.contains(source.Identity()))
  {
    result.status = VulkanGuiTextureResolveStatus::INVALID_SOURCE;
    return result;
  }
  if (source.Extent().width == 0 || source.Extent().height == 0)
  {
    result.status = VulkanGuiTextureResolveStatus::INVALID_SOURCE;
    return result;
  }

  auto found = m_entries.find(source.Identity());
  if (found != m_entries.end())
  {
    auto& entry = found->second;
    if (entry.retired)
    {
      result.status = VulkanGuiTextureResolveStatus::INVALID_SOURCE;
      return result;
    }
    if (entry.state == VulkanGuiTextureResolverEntryState::CONTAINED)
    {
      result.status = VulkanGuiTextureResolveStatus::CONTAINED;
      return result;
    }
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING)
    {
      result.status = VulkanGuiTextureResolveStatus::PENDING;
      return result;
    }
    result.status = VulkanGuiTextureResolveStatus::READY;
    result.lease = VulkanGuiTextureBindingLease(entry.binding);
    return result;
  }

  if (!m_commandPool || !m_completion || !m_samplers || !m_descriptors ||
      m_identity != m_completion->ExecutionContext() ||
      m_identity != m_samplers->ExecutionContext() || m_identity != m_descriptors->ExecutionContext())
  {
    result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
    return result;
  }

  Entry entry;
  try
  {
    entry.source = std::make_shared<VulkanGuiTextureSourceSnapshot>(source);
    VulkanGuiTextureUploadRequest request{m_identity, m_physicalDevice, m_device, source.Extent(),
                                          source.Pixels().data(), source.Pixels().size(),
                                          static_cast<size_t>(source.Extent().width) * 4, 256};
    entry.upload = std::make_unique<VulkanGuiTextureUpload>(request, *m_commandPool, *m_completion,
                                                            m_uploadApi);
    if (entry.upload->Initialize() != VulkanGuiTextureUploadStatus::SUCCESS)
    {
      result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
      return result;
    }
    const auto begin = entry.upload->Begin();
    if (begin != VulkanGuiTextureUploadStatus::SUCCESS)
    {
      result.status = entry.upload->State() == VulkanGuiTextureUploadState::CONTAINED
                          ? VulkanGuiTextureResolveStatus::CONTAINED
                          : VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
      if (result.status == VulkanGuiTextureResolveStatus::CONTAINED)
        entry.state = VulkanGuiTextureResolverEntryState::CONTAINED;
      else
        return result;
    }
    const auto identity = source.Identity();
    m_entries.emplace(identity, std::move(entry));
  }
  catch (...)
  {
    result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
    return result;
  }
  result.status = VulkanGuiTextureResolveStatus::PENDING;
  return result;
}

VulkanGuiTextureResolverPollStatus VulkanGuiTextureResolver::Poll() noexcept
{
  VulkanGuiTextureResolverPollStatus result = VulkanGuiTextureResolverPollStatus::IDLE;
  for (auto it = m_entries.begin(); it != m_entries.end();)
  {
    auto& entry = it->second;
    if (entry.state != VulkanGuiTextureResolverEntryState::UPLOAD_PENDING)
    {
      if (entry.state == VulkanGuiTextureResolverEntryState::CONTAINED)
        result = VulkanGuiTextureResolverPollStatus::CONTAINED;
      ++it;
      continue;
    }
    const auto status = entry.upload->Poll();
    if (status == VulkanGuiTextureUploadStatus::PENDING)
    {
      result = VulkanGuiTextureResolverPollStatus::PENDING;
      ++it;
      continue;
    }
    if (status == VulkanGuiTextureUploadStatus::COMPLETE)
    {
      auto resource = entry.upload->TakePublishedResource();
      if (entry.retired)
      {
        it = m_entries.erase(it);
        continue;
      }
      std::unique_ptr<VulkanGuiTextureBinding> binding;
      if (!resource || CreateVulkanGuiTextureBinding(resource, *m_samplers, *m_descriptors,
                                                     entry.source->SamplingPolicy(), binding) !=
                           VulkanGuiTextureBindingStatus::SUCCESS)
      {
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
        continue;
      }
      entry.binding = std::shared_ptr<const VulkanGuiTextureBinding>(std::move(binding));
      entry.upload.reset();
      entry.state = VulkanGuiTextureResolverEntryState::READY;
      result = VulkanGuiTextureResolverPollStatus::READY;
      ++it;
      continue;
    }
    if (status == VulkanGuiTextureUploadStatus::CONTAINED)
    {
      entry.state = VulkanGuiTextureResolverEntryState::CONTAINED;
      result = VulkanGuiTextureResolverPollStatus::CONTAINED;
      ++it;
      continue;
    }
    it = m_entries.erase(it);
    result = VulkanGuiTextureResolverPollStatus::FAILED;
  }
  return result;
}

bool VulkanGuiTextureResolver::RetireSource(uint64_t sourceIdentity) noexcept
{
  if (sourceIdentity == 0)
    return false;
  m_retiredSources[sourceIdentity] = true;
  const auto it = m_entries.find(sourceIdentity);
  if (it == m_entries.end())
    return true;
  it->second.retired = true;
  if (it->second.state == VulkanGuiTextureResolverEntryState::READY)
    m_entries.erase(it);
  return true;
}

VulkanGuiTextureResolverEntryState VulkanGuiTextureResolver::State(uint64_t sourceIdentity) const noexcept
{
  const auto it = m_entries.find(sourceIdentity);
  return it == m_entries.end() ? VulkanGuiTextureResolverEntryState::CONTAINED : it->second.state;
}
} // namespace KODI::RENDERING::VULKAN
