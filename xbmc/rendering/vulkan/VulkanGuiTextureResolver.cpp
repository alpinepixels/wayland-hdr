#include "VulkanGuiTextureResolver.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <limits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
}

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
  const auto finish = [&](VulkanGuiTextureResolveStatus status) {
    result.status = status;
    return std::move(result);
  };
  const auto invalidSource = [&](const char* reason) {
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
              "VULKAN-GUI-DRAW phase=RESOLVER_REJECT sourceIdentity={} extent={}x{} "
              "pixelBytes={} result=INVALID_SOURCE reason={}",
              source.Identity(), source.Extent().width, source.Extent().height,
              source.Pixels().size(), reason);
    return finish(VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  };
  if (!source.IsValid() || source.Identity() == 0)
    return invalidSource("snapshot_invalid_or_zero_identity");
  if (m_retiredSources.contains(source.Identity()))
    return invalidSource("source_identity_retired");
  if (source.Extent().width == 0 || source.Extent().height == 0)
    return invalidSource("zero_extent");

  auto found = m_entries.find(source.Identity());
  if (found != m_entries.end())
  {
    auto& entry = found->second;
    if (entry.retired)
      return invalidSource("resolver_entry_retired");
    if (entry.state == VulkanGuiTextureResolverEntryState::CONTAINED)
      return finish(VulkanGuiTextureResolveStatus::CONTAINED);
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
      return finish(VulkanGuiTextureResolveStatus::PENDING);
    result.status = VulkanGuiTextureResolveStatus::READY;
    result.lease = VulkanGuiTextureBindingLease(entry.binding);
    entry.accessOrdinal = NextAccessOrdinal();
    return finish(VulkanGuiTextureResolveStatus::READY);
  }

  if (!m_commandPool || !m_completion || !m_samplers || !m_descriptors ||
      m_identity != m_completion->ExecutionContext() ||
      m_identity != m_samplers->ExecutionContext() || m_identity != m_descriptors->ExecutionContext())
    return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);

  // Permit one in-progress/deferred publication beyond the bounded binding
  // capacity. This allows a completed upload to be retained under pressure,
  // while preventing an unbounded queue of distinct source resources.
  const std::size_t activeLimit = m_descriptors->Capacity() + 1;
  std::size_t activeEntries{};
  for (const auto& [identity, entry] : m_entries)
  {
    (void)identity;
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::READY)
      ++activeEntries;
  }
  if (activeEntries >= activeLimit)
  {
    const uint64_t candidateIdentity = SelectEvictionCandidate(source.Identity());
    if (candidateIdentity == 0)
    {
      return finish(VulkanGuiTextureResolveStatus::PENDING);
    }
    const auto candidate = m_entries.find(candidateIdentity);
    if (candidate == m_entries.end() || !candidate->second.binding ||
        candidate->second.binding.use_count() != 1)
      return finish(VulkanGuiTextureResolveStatus::PENDING);
    const auto outstandingBefore = m_descriptors->Outstanding();
    candidate->second.binding.reset();
    if (m_descriptors->Outstanding() >= outstandingBefore)
    {
      m_entries.erase(candidate);
      return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
    }
    m_entries.erase(candidate);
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
    entry.upload->SetCommandOrigin(m_commandOrigin);
    const auto initializeStatus = entry.upload->Initialize();
    if (initializeStatus != VulkanGuiTextureUploadStatus::SUCCESS)
      return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
    const auto begin = entry.upload->Begin();
    if (begin != VulkanGuiTextureUploadStatus::SUCCESS)
    {
      result.status = entry.upload->State() == VulkanGuiTextureUploadState::CONTAINED
                          ? VulkanGuiTextureResolveStatus::CONTAINED
                          : VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
      if (result.status == VulkanGuiTextureResolveStatus::CONTAINED)
        entry.state = VulkanGuiTextureResolverEntryState::CONTAINED;
      else
        return finish(result.status);
    }
    const auto identity = source.Identity();
    m_entries.emplace(identity, std::move(entry));
  }
  catch (...)
  {
    return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  }
  return finish(VulkanGuiTextureResolveStatus::PENDING);
}

VulkanGuiTextureResolverPollStatus VulkanGuiTextureResolver::Poll() noexcept
{
  VulkanGuiTextureResolverPollStatus result = VulkanGuiTextureResolverPollStatus::IDLE;
  for (auto it = m_entries.begin(); it != m_entries.end();)
  {
    auto& entry = it->second;
    if (entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
    {
      if (entry.retired)
      {
        it = m_entries.erase(it);
        continue;
      }
      const auto publication = TryPublishBinding(it->first, entry);
      if (publication == PublicationAttempt::READY)
      {
        result = VulkanGuiTextureResolverPollStatus::READY;
        ++it;
      }
      else if (publication == PublicationAttempt::DEFERRED)
      {
        result = VulkanGuiTextureResolverPollStatus::PENDING;
        ++it;
      }
      else
      {
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
      }
      continue;
    }
    if (entry.state != VulkanGuiTextureResolverEntryState::UPLOAD_PENDING)
    {
      if (entry.state == VulkanGuiTextureResolverEntryState::CONTAINED)
        result = VulkanGuiTextureResolverPollStatus::CONTAINED;
      ++it;
      continue;
    }
    if (!entry.upload)
    {
      it = m_entries.erase(it);
      result = VulkanGuiTextureResolverPollStatus::FAILED;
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
      entry.upload.reset();
      if (entry.retired)
      {
        it = m_entries.erase(it);
        continue;
      }
      if (!resource || !resource->IsValid())
      {
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
        continue;
      }
      entry.completedResource = std::move(resource);
      entry.state = VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING;
      const auto publication = TryPublishBinding(it->first, entry);
      if (publication == PublicationAttempt::READY)
        result = VulkanGuiTextureResolverPollStatus::READY;
      else if (publication == PublicationAttempt::DEFERRED)
        result = VulkanGuiTextureResolverPollStatus::PENDING;
      else
      {
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
        continue;
      }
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

bool VulkanGuiTextureResolver::HasOutstandingWork() const noexcept
{
  for (const auto& [identity, entry] : m_entries)
  {
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
      return true;
  }
  return false;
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
  if (it->second.state == VulkanGuiTextureResolverEntryState::READY ||
      it->second.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
    m_entries.erase(it);
  return true;
}

VulkanGuiTextureResolverEntryState VulkanGuiTextureResolver::State(uint64_t sourceIdentity) const noexcept
{
  const auto it = m_entries.find(sourceIdentity);
  return it == m_entries.end() ? VulkanGuiTextureResolverEntryState::CONTAINED : it->second.state;
}

VulkanGuiTextureResolver::PublicationAttempt VulkanGuiTextureResolver::TryPublishBinding(
    uint64_t sourceIdentity, Entry& entry) noexcept
{
  if (!entry.completedResource || !entry.completedResource->IsValid() || !m_samplers || !m_descriptors)
  {
    return PublicationAttempt::FAILED;
  }

  for (;;)
  {
    std::unique_ptr<VulkanGuiTextureBinding> binding;
    const auto status = CreateVulkanGuiTextureBinding(entry.completedResource, *m_samplers,
                                                       *m_descriptors,
                                                       entry.source->SamplingPolicy(), binding);
    if (status == VulkanGuiTextureBindingStatus::SUCCESS)
    {
      try
      {
        entry.binding = std::shared_ptr<const VulkanGuiTextureBinding>(std::move(binding));
      }
      catch (...)
      {
        return PublicationAttempt::FAILED;
      }
      entry.state = VulkanGuiTextureResolverEntryState::READY;
      entry.accessOrdinal = NextAccessOrdinal();
      return PublicationAttempt::READY;
    }
    if (status != VulkanGuiTextureBindingStatus::DESCRIPTOR_POOL_EXHAUSTED)
      return PublicationAttempt::FAILED;

    const uint64_t candidateIdentity = SelectEvictionCandidate(sourceIdentity);
    if (candidateIdentity == 0)
    {
      entry.state = VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING;
      return PublicationAttempt::DEFERRED;
    }

    const auto candidate = m_entries.find(candidateIdentity);
    if (candidate == m_entries.end() || !candidate->second.binding ||
        candidate->second.binding.use_count() != 1 ||
        candidate->second.state != VulkanGuiTextureResolverEntryState::READY)
      continue;

    const auto outstandingBefore = m_descriptors->Outstanding();
    candidate->second.binding.reset();
    if (m_descriptors->Outstanding() >= outstandingBefore)
    {
      m_entries.erase(candidate);
      return PublicationAttempt::FAILED;
    }
    m_entries.erase(candidate);
  }
}

uint64_t VulkanGuiTextureResolver::NextAccessOrdinal() noexcept
{
  if (m_accessOrdinal != std::numeric_limits<uint64_t>::max())
    ++m_accessOrdinal;
  return m_accessOrdinal;
}

uint64_t VulkanGuiTextureResolver::SelectEvictionCandidate(uint64_t protectedSourceIdentity) const noexcept
{
  uint64_t selectedIdentity{};
  uint64_t selectedOrdinal = std::numeric_limits<uint64_t>::max();
  for (const auto& [identity, entry] : m_entries)
  {
    if (identity == protectedSourceIdentity || entry.retired ||
        entry.state != VulkanGuiTextureResolverEntryState::READY || !entry.binding ||
        !entry.binding->IsValid() || entry.binding.use_count() != 1)
      continue;
    if (selectedIdentity == 0 || entry.accessOrdinal < selectedOrdinal ||
        (entry.accessOrdinal == selectedOrdinal && identity < selectedIdentity))
    {
      selectedIdentity = identity;
      selectedOrdinal = entry.accessOrdinal;
    }
  }
  return selectedIdentity;
}
} // namespace KODI::RENDERING::VULKAN
