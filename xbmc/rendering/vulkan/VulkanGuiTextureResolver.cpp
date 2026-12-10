#include "VulkanGuiTextureResolver.h"

#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <limits>
#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
template<typename T>
uint64_t HandleValue(T handle) noexcept
{
  if constexpr (std::is_pointer_v<T>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}
}

VulkanGuiTextureResolver::VulkanGuiTextureResolver(
    GraphicsExecutionContextIdentity identity, VkPhysicalDevice physicalDevice, VkDevice device,
    VulkanCommandPool& commandPool, VulkanCompletionAuthority& completion,
    VulkanGuiSamplerBank& samplers, VulkanGuiDescriptorPool& descriptors,
    VulkanGuiTextureUploadNativeApi uploadApi, VkDeviceSize residentImageBudget)
  : m_residentImageBudget(residentImageBudget),
    m_identity(identity),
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
  return ResolveInternal(source, false);
}

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::Resolve(
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source) noexcept
{
  if (!source)
    return {};
  const auto& snapshot = *source;
  return ResolveInternal(snapshot, false);
}

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::ResolveForDraw(
    const VulkanGuiTextureSourceSnapshot& source) noexcept
{
  return ResolveInternal(source, true);
}

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::ResolveForDraw(
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source) noexcept
{
  if (!source)
    return {};
  const auto& snapshot = *source;
  return ResolveInternal(snapshot, true);
}

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::ResolveRecovered(
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> source,
    std::shared_ptr<const uint8_t> pixels, size_t bytes) noexcept
{
  if (!source || !source->HasValidMetadata() || !pixels ||
      bytes != source->ExpectedPixelBytes() ||
      !source->MatchesRecoveredPixels({pixels.get(), bytes}))
    return {};
  const auto& snapshot = *source;
  return ResolveInternal(snapshot, false, std::move(pixels));
}

VulkanGuiTextureResolveResult VulkanGuiTextureResolver::ResolveInternal(
    const VulkanGuiTextureSourceSnapshot& source,
    bool allowPendingDependency,
    std::shared_ptr<const uint8_t> recoveredPixels) noexcept
{
  VulkanGuiTextureResolveResult result;
  const auto finish = [&](VulkanGuiTextureResolveStatus status) {
    result.status = status;
    return std::move(result);
  };
  const auto invalidSource = [&](const char* reason)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGINFO,
        "VULKAN-GUI-DRAW phase=RESOLVER_REJECT sourceIdentity={} extent={}x{} "
        "pixelBytes={} result=INVALID_SOURCE reason={}",
        source.Identity(), source.Extent().width, source.Extent().height, source.Pixels().size(),
        reason);
    return finish(VulkanGuiTextureResolveStatus::INVALID_SOURCE);
  };
  const auto pendingDependency = [&](uint64_t sourceIdentity, Entry& entry) {
    if (!allowPendingDependency)
      return finish(VulkanGuiTextureResolveStatus::PENDING);
    if (!entry.pendingBinding)
      static_cast<void>(TryCreatePendingBinding(sourceIdentity, entry));
    if (entry.pendingBinding && entry.pendingBinding->IsValid())
    {
      result.status = VulkanGuiTextureResolveStatus::PENDING_DEPENDENCY;
      result.dependencyLease = VulkanGuiTexturePendingDependencyLease(entry.pendingBinding);
    }
    else
      result.status = VulkanGuiTextureResolveStatus::PENDING;
    return std::move(result);
  };
  if (!source.HasValidMetadata())
    return invalidSource("snapshot_metadata_invalid");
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
      return pendingDependency(source.Identity(), entry);
    result.status = VulkanGuiTextureResolveStatus::READY;
    result.lease = VulkanGuiTextureBindingLease(entry.binding);
    entry.accessOrdinal = NextAccessOrdinal();
    return finish(VulkanGuiTextureResolveStatus::READY);
  }

  if (!m_commandPool || !m_completion || !m_samplers || !m_descriptors ||
      m_identity != m_completion->ExecutionContext() ||
      m_identity != m_samplers->ExecutionContext() || m_identity != m_descriptors->ExecutionContext())
    return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);

  // A metadata-only miss must not evict unrelated GPU resources or allocate
  // native staging. The association must supply an authorized payload first.
  if (!source.HasDecodedPixels() && !recoveredPixels &&
      std::none_of(m_residentImages.begin(), m_residentImages.end(),
                   [&](const auto& image) { return image.identity == source.Identity(); }))
    return finish(VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);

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
    uint64_t evictedIdentity{};
    const auto eviction = EvictLeaseFreeReadyEntry(source.Identity(), evictedIdentity);
    if (eviction == ReadyEvictionAttempt::NO_CANDIDATE)
      return finish(VulkanGuiTextureResolveStatus::PENDING);
    if (eviction == ReadyEvictionAttempt::FAILED)
      return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
  }

  Entry entry;
  try
  {
    entry.sourceIdentity = source.Identity();
    entry.samplingPolicy = source.SamplingPolicy();
    if (auto cached = TakeCachedImage(source.Identity()))
    {
      entry.completedResource = std::move(cached);
      entry.state = VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING;
      const auto [inserted, ok] = m_entries.emplace(source.Identity(), std::move(entry));
      if (!ok)
        return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
      const auto publication = TryPublishBinding(source.Identity(), inserted->second);
      if (publication == PublicationAttempt::READY)
      {
        result.lease = VulkanGuiTextureBindingLease(inserted->second.binding);
        return finish(VulkanGuiTextureResolveStatus::READY);
      }
      if (publication == PublicationAttempt::DEFERRED)
        return finish(VulkanGuiTextureResolveStatus::PENDING);
      m_entries.erase(inserted);
      return finish(VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE);
    }
    // Capacity eviction above may itself have displaced the cached image.
    // Never construct a native upload with a missing CPU payload.
    if (!source.HasDecodedPixels() && !recoveredPixels)
      return finish(VulkanGuiTextureResolveStatus::PIXELS_REQUIRED);
    const bool recovered = bool(recoveredPixels);
    VulkanGuiTextureUploadRequest request{m_identity, m_physicalDevice, m_device, source.Extent(),
                                          recovered ? recoveredPixels.get() : source.Pixels().data(),
                                          source.ExpectedPixelBytes(),
                                          static_cast<size_t>(source.Extent().width) * 4, 256,
                                          source.Format(), std::move(recoveredPixels)};
    entry.upload = std::make_shared<VulkanGuiTextureUpload>(request, *m_commandPool, *m_completion,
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
    entry.recoveredUpload = recovered && begin == VulkanGuiTextureUploadStatus::SUCCESS;
    entry.uploadRecordingIdentity = entry.upload->PendingRecordingIdentity();
    const auto identity = source.Identity();
    const auto state = entry.state;
    const auto [inserted, ok] = m_entries.emplace(identity, std::move(entry));
    if (ok)
    {
      RecordEntryLifecycle(identity, VulkanGuiTextureResolverEntryState::ABSENT, state,
                           static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::
                                                     ENTRY_CREATED),
                           static_cast<uint16_t>(begin), &inserted->second);
      if (recovered && begin == VulkanGuiTextureUploadStatus::SUCCESS)
      {
        try
        {
          CLog::Log(LOGINFO, "ARTWORK_RECOVERED_UPLOAD op=accepted id={} bytes={}",
                    identity, source.ExpectedPixelBytes());
        }
        catch (...) {}
      }
      return pendingDependency(identity, inserted->second);
    }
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
        RecordEntryLifecycle(it->first, entry.state,
                             VulkanGuiTextureResolverEntryState::ABSENT, 2, 1, &entry);
        it = m_entries.erase(it);
        continue;
      }
      const auto publication = TryPublishBinding(it->first, entry);
      if (publication == PublicationAttempt::READY)
      {
        RecordEntryLifecycle(it->first,
                             VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING,
                             VulkanGuiTextureResolverEntryState::READY, 3,
                             static_cast<uint16_t>(publication), &entry);
        result = VulkanGuiTextureResolverPollStatus::READY;
        ++it;
      }
      else if (publication == PublicationAttempt::DEFERRED)
      {
        RecordEntryLifecycle(it->first, entry.state, entry.state,
                             static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::
                                                       PUBLICATION_DEFERRED),
                             static_cast<uint16_t>(publication), &entry);
        result = VulkanGuiTextureResolverPollStatus::PENDING;
        ++it;
      }
      else
      {
        RecordEntryLifecycle(it->first, entry.state,
                             VulkanGuiTextureResolverEntryState::ABSENT, 4,
                             static_cast<uint16_t>(publication), &entry);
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
      RecordEntryLifecycle(it->first, entry.state,
                           VulkanGuiTextureResolverEntryState::ABSENT, 5, 0, &entry);
      it = m_entries.erase(it);
      result = VulkanGuiTextureResolverPollStatus::FAILED;
      continue;
    }
    const auto status = entry.upload->Poll();
    if (status == VulkanGuiTextureUploadStatus::PENDING)
    {
      RecordEntryLifecycle(it->first, entry.state, entry.state,
                           static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::
                                                     UPLOAD_RECONCILE_PENDING),
                           static_cast<uint16_t>(status), &entry);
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
        RecordEntryLifecycle(it->first, entry.state,
                             VulkanGuiTextureResolverEntryState::ABSENT, 6, 1, &entry);
        it = m_entries.erase(it);
        continue;
      }
      if (!resource || !resource->IsValid())
      {
        RecordEntryLifecycle(it->first, entry.state,
                             VulkanGuiTextureResolverEntryState::ABSENT, 7, 0, &entry);
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
        continue;
      }
      entry.completedResource = std::move(resource);
      entry.uploadCompleted = true;
      const auto previous = entry.state;
      entry.state = VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING;
      RecordEntryLifecycle(it->first, previous, entry.state, 8,
                           static_cast<uint16_t>(status), &entry);
      const auto publication = TryPublishBinding(it->first, entry);
      if (publication == PublicationAttempt::READY)
      {
        RecordEntryLifecycle(it->first,
                             VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING,
                             VulkanGuiTextureResolverEntryState::READY, 3,
                             static_cast<uint16_t>(publication), &entry);
        result = VulkanGuiTextureResolverPollStatus::READY;
      }
      else if (publication == PublicationAttempt::DEFERRED)
      {
        RecordEntryLifecycle(it->first, entry.state, entry.state,
                             static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::
                                                       PUBLICATION_DEFERRED),
                             static_cast<uint16_t>(publication), &entry);
        result = VulkanGuiTextureResolverPollStatus::PENDING;
      }
      else
      {
        RecordEntryLifecycle(it->first, entry.state,
                             VulkanGuiTextureResolverEntryState::ABSENT, 9,
                             static_cast<uint16_t>(publication), &entry);
        it = m_entries.erase(it);
        result = VulkanGuiTextureResolverPollStatus::FAILED;
        continue;
      }
      ++it;
      continue;
    }
    if (status == VulkanGuiTextureUploadStatus::CONTAINED)
    {
      const auto previous = entry.state;
      entry.state = VulkanGuiTextureResolverEntryState::CONTAINED;
      RecordEntryLifecycle(it->first, previous, entry.state, 10,
                           static_cast<uint16_t>(status), &entry);
      result = VulkanGuiTextureResolverPollStatus::CONTAINED;
      ++it;
      continue;
    }
    RecordEntryLifecycle(it->first, entry.state,
                         VulkanGuiTextureResolverEntryState::ABSENT, 11,
                         static_cast<uint16_t>(status), &entry);
    it = m_entries.erase(it);
    result = VulkanGuiTextureResolverPollStatus::FAILED;
  }
  return result;
}

bool VulkanGuiTextureResolver::HasReadyUploadWitness(uint64_t sourceIdentity) const noexcept
{
  const auto it = m_entries.find(sourceIdentity);
  return it != m_entries.end() && !it->second.retired && it->second.uploadCompleted &&
         it->second.state == VulkanGuiTextureResolverEntryState::READY &&
         it->second.binding && it->second.binding->IsValid();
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

void VulkanGuiTextureResolver::AbandonForDeviceTeardown() noexcept
{
  for (auto& resident : m_residentImages)
    resident.resource->AbandonForDeviceTeardown();
  m_residentImages.clear();
  m_residentImageBytes = 0;
  for (auto& [identity, entry] : m_entries)
  {
    static_cast<void>(identity);
    entry.uploadCompleted = false;
    if (entry.pendingBinding)
      entry.pendingBinding->AbandonForDeviceTeardown();
    if (entry.binding)
      entry.binding->AbandonForDeviceTeardown();
    if (entry.completedResource)
      entry.completedResource->AbandonForDeviceTeardown();
    // An accepted upload's destructor already contains its image and staging allocation when
    // work was issued; the resolver does not manufacture a completion witness here.
  }
}

void VulkanGuiTextureResolver::RecordOutstandingFlightEvents(
    uint64_t runtimeOwner,
    uint64_t runtimeGeneration,
    uint64_t presentationTargetGeneration) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  std::size_t uploadPending = 0;
  std::size_t publicationPending = 0;
  std::size_t pendingEntries = 0;
  std::size_t recorded = 0;
  constexpr std::size_t MAX_RECORDED_PENDING_ENTRIES = 16;
  for (const auto& [sourceIdentity, entry] : m_entries)
  {
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING)
      ++uploadPending;
    else if (entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
      ++publicationPending;
    else
      continue;
    ++pendingEntries;
    if (recorded >= MAX_RECORDED_PENDING_ENTRIES)
      continue;
    const auto uploadState = entry.upload ? static_cast<uint64_t>(entry.upload->State()) : 0;
    const bool uploadHasCommand = entry.upload &&
        entry.upload->State() == VulkanGuiTextureUploadState::UPLOAD_PENDING;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(entry.state), 254,
        {runtimeOwner, runtimeGeneration, presentationTargetGeneration, sourceIdentity,
         entry.accessOrdinal, entry.retired, uploadState, uploadHasCommand,
         entry.completedResource != nullptr, entry.binding != nullptr,
         m_identity.contextGeneration,
         entry.upload ? entry.upload->PendingRecordingIdentity() : 0});
    ++recorded;
  }
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(uploadPending + publicationPending != 0), 253,
      {runtimeOwner, runtimeGeneration, presentationTargetGeneration, m_identity.contextGeneration,
       uploadPending, publicationPending, m_entries.size(), recorded,
       recorded < pendingEntries,
       uploadPending + publicationPending, 0, 0});
}

void VulkanGuiTextureResolver::AppendOutstandingDiagnosticKey(std::vector<uint64_t>& key) const
{
  std::vector<std::array<uint64_t, 4>> entries;
  entries.reserve(m_entries.size());
  for (const auto& [sourceIdentity, entry] : m_entries)
  {
    if (entry.state != VulkanGuiTextureResolverEntryState::UPLOAD_PENDING &&
        entry.state != VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
      continue;
    entries.push_back({sourceIdentity, static_cast<uint64_t>(entry.state), entry.accessOrdinal,
                       entry.retired});
  }
  std::sort(entries.begin(), entries.end());
  key.insert(key.end(), {m_identity.contextGeneration, entries.size()});
  for (const auto& entry : entries)
    key.insert(key.end(), entry.begin(), entry.end());
}

bool VulkanGuiTextureResolver::RetireSource(uint64_t sourceIdentity) noexcept
{
  return RetireSourceInternal(sourceIdentity, true);
}

bool VulkanGuiTextureResolver::RetireDestroyedSource(uint64_t sourceIdentity) noexcept
{
  return RetireSourceInternal(sourceIdentity, false);
}

bool VulkanGuiTextureResolver::RetireSourceInternal(uint64_t sourceIdentity, bool revoke) noexcept
{
  if (sourceIdentity == 0)
    return false;
  m_retiredSources[sourceIdentity] = true;
  static_cast<void>(TakeCachedImage(sourceIdentity, true));
  const auto it = m_entries.find(sourceIdentity);
  if (it == m_entries.end())
    return true;
  const auto state = it->second.state;
  it->second.retired = true;
  // CPU-source destruction closes admission, but cannot invalidate an immutable
  // upload/draw dependency already issued to a consumer. Its shared binding
  // retains the image and descriptor until the exact consumer completes.
  if (revoke && it->second.pendingBinding)
    it->second.pendingBinding->Revoke();
  RecordEntryLifecycle(sourceIdentity, state, state, 12, 1, &it->second);
  if (it->second.state == VulkanGuiTextureResolverEntryState::READY ||
      it->second.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
  {
    RecordEntryLifecycle(sourceIdentity, it->second.state,
                         VulkanGuiTextureResolverEntryState::ABSENT, 13, 1, &it->second);
    m_entries.erase(it);
  }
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
  // A dependency binding is immutable and may still be referenced by submitted
  // GUI work. Do not replace its descriptor/image owner until all exact draw
  // leases have retired. Once only this resolver entry owns it, a READY binding
  // can be installed using the host-completed resource.
  if (entry.pendingBinding)
  {
    if (entry.pendingBinding.use_count() != 1)
      return PublicationAttempt::DEFERRED;
    entry.pendingBinding.reset();
  }
  if (!entry.completedResource || !entry.completedResource->IsValid() || !m_samplers || !m_descriptors)
  {
    return PublicationAttempt::FAILED;
  }

  for (;;)
  {
    std::unique_ptr<VulkanGuiTextureBinding> binding;
    const auto status = CreateVulkanGuiTextureBinding(entry.completedResource, *m_samplers,
                                                       *m_descriptors,
                                                       entry.samplingPolicy, binding);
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

    uint64_t evictedIdentity{};
    const auto eviction = EvictLeaseFreeReadyEntry(sourceIdentity, evictedIdentity);
    if (eviction == ReadyEvictionAttempt::NO_CANDIDATE)
    {
      entry.state = VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING;
      return PublicationAttempt::DEFERRED;
    }
    if (eviction == ReadyEvictionAttempt::FAILED)
      return PublicationAttempt::FAILED;
  }
}

bool VulkanGuiTextureResolver::TryCreatePendingBinding(uint64_t sourceIdentity,
                                                       Entry& entry) noexcept
{
  if (entry.pendingBinding)
  {
    const bool valid = entry.pendingBinding->IsValid();
    RecordPendingBindingAdmission(
        sourceIdentity, entry,
        valid ? VulkanGuiTexturePendingBindingAdmission::ALREADY_VALID
              : VulkanGuiTexturePendingBindingAdmission::EXISTING_BINDING_INVALID);
    return valid;
  }
  if (!entry.upload)
  {
    RecordPendingBindingAdmission(sourceIdentity, entry,
                                  VulkanGuiTexturePendingBindingAdmission::UPLOAD_ABSENT);
    return false;
  }
  if (entry.upload->State() != VulkanGuiTextureUploadState::UPLOAD_PENDING)
  {
    RecordPendingBindingAdmission(sourceIdentity, entry,
                                  VulkanGuiTexturePendingBindingAdmission::UPLOAD_NOT_SUBMITTED);
    return false;
  }
  if (entry.sourceIdentity == 0 || entry.sourceIdentity != sourceIdentity)
  {
    RecordPendingBindingAdmission(
        sourceIdentity, entry,
        VulkanGuiTexturePendingBindingAdmission::SOURCE_IDENTITY_MISMATCH);
    return false;
  }
  if (!m_samplers || !m_descriptors)
  {
    RecordPendingBindingAdmission(sourceIdentity, entry,
                                  VulkanGuiTexturePendingBindingAdmission::REQUIRED_OWNER_MISSING);
    return false;
  }
  const auto& dependency = entry.upload->SubmittedDependency();
  if (!entry.upload->PendingImage())
  {
    RecordPendingBindingAdmission(sourceIdentity, entry,
                                  VulkanGuiTexturePendingBindingAdmission::PENDING_IMAGE_ABSENT);
    return false;
  }
  if (!dependency.IsValid())
  {
    RecordPendingBindingAdmission(
        sourceIdentity, entry,
        VulkanGuiTexturePendingBindingAdmission::SUBMISSION_DEPENDENCY_INVALID);
    return false;
  }
  VulkanGuiTexturePendingBindingCreateFailure createFailure{};
  VkResult nativeResult{VK_SUCCESS};
  for (unsigned attempt = 0; attempt != 2; ++attempt)
  {
    auto image = entry.upload->PendingImage();
    if (!image)
      break;
    entry.pendingBinding = CreateVulkanGuiTexturePendingBinding(
        std::move(image), m_identity, sourceIdentity, entry.upload->GuiResourceGeneration(),
        dependency, *m_samplers, *m_descriptors, entry.samplingPolicy, &createFailure,
        &nativeResult);
    if (entry.pendingBinding ||
        createFailure != VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_POOL_EXHAUSTED ||
        attempt != 0)
      break;

    // Pending upload bindings and READY bindings share the bounded descriptor pool. Reclaim
    // only an unleased READY entry, using the same exact sole-owner test as publication; never
    // evict a pending binding or a descriptor referenced by a recorded/accepted draw.
    uint64_t evictedIdentity{};
    if (EvictLeaseFreeReadyEntry(sourceIdentity, evictedIdentity) !=
        ReadyEvictionAttempt::EVICTED)
      break;
  }
  const auto reason = entry.pendingBinding
                          ? VulkanGuiTexturePendingBindingAdmission::CREATED_VALID
                          : static_cast<VulkanGuiTexturePendingBindingAdmission>(
                                static_cast<uint16_t>(
                                    VulkanGuiTexturePendingBindingAdmission::CREATE_FAILURE_BASE) +
                                static_cast<uint16_t>(createFailure));
  RecordPendingBindingAdmission(sourceIdentity, entry, reason, nativeResult);
  return static_cast<bool>(entry.pendingBinding);
}

void VulkanGuiTextureResolver::RecordPendingBindingAdmission(
    uint64_t sourceIdentity,
    const Entry& entry,
    VulkanGuiTexturePendingBindingAdmission reason,
    VkResult nativeResult) const noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;

  const auto uploadState = entry.upload ? static_cast<uint64_t>(entry.upload->State())
                                        : std::numeric_limits<uint64_t>::max();
  const auto recordingIdentity = entry.upload ? entry.upload->PendingRecordingIdentity() : 0;
  const auto guiGeneration = entry.upload ? entry.upload->GuiResourceGeneration() : 0;
  const auto image = entry.upload ? entry.upload->PendingImage() : nullptr;
  const auto imageGeneration = image ? image->Generation() : 0;
  const auto* dependency = entry.upload ? &entry.upload->SubmittedDependency() : nullptr;
  const auto token = dependency ? dependency->Token() : VulkanCompletionToken{};
  const uint64_t queue = (static_cast<uint64_t>(token.queue.family) << 32) |
                         static_cast<uint64_t>(token.queue.index);
  const uint64_t state = (static_cast<uint64_t>(entry.state) & 0xffff) |
                         ((uploadState & 0xffff) << 16);
  const uint64_t descriptor =
      (static_cast<uint64_t>(m_descriptors ? m_descriptors->Capacity() : 0) & 0xffff) |
      ((static_cast<uint64_t>(m_descriptors ? m_descriptors->Outstanding() : 0) & 0xffff)
       << 16) |
      (static_cast<uint64_t>(static_cast<uint32_t>(nativeResult)) << 32);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(reason), 263,
      {m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
       m_identity.contextGeneration, sourceIdentity, state, recordingIdentity, guiGeneration,
       imageGeneration, HandleValue(token.semaphore), token.timelineValue, queue, descriptor});
}

void VulkanGuiTextureResolver::RecordEntryLifecycle(
    uint64_t sourceIdentity,
    VulkanGuiTextureResolverEntryState before,
    VulkanGuiTextureResolverEntryState after,
    uint16_t operation,
    uint16_t result,
    const Entry* entry) const noexcept
{
  // The recovered-upload admission log is not a GPU completion witness.
  // Emit transitions at the existing authoritative lifecycle boundary, even
  // with the full flight recorder disabled. Do not log recurring polls.
  if (entry && entry->recoveredUpload && operation != 17 && operation != 16)
  {
    try
    {
      CLog::Log(LOGINFO,
                "ARTWORK_RECOVERED_GPU id={} recording={} owner={} runtime={} context={} "
                "operation={} result={} completed={} retired={} before={} after={}",
                sourceIdentity, entry->uploadRecordingIdentity, m_commandOrigin.ownerIdentity,
                m_commandOrigin.runtimeGeneration, m_identity.contextGeneration, operation, result,
                entry->uploadCompleted, entry->retired, static_cast<unsigned>(before),
                static_cast<unsigned>(after));
    }
    catch (...) {}
  }
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  const auto uploadState = entry && entry->upload
                               ? static_cast<uint64_t>(entry->upload->State())
                               : uint64_t{0};
  const auto lifecycle = static_cast<uint64_t>(before) |
                         (static_cast<uint64_t>(after) << 8);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(operation | (result << 8)),
      static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipReason::RESOLVER_LIFECYCLE),
      {m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
       m_identity.contextGeneration, sourceIdentity, lifecycle,
       entry ? entry->accessOrdinal : uint64_t{0},
       entry && entry->retired ? uint64_t{1} : uint64_t{0}, uploadState,
       entry && entry->upload && uploadState == static_cast<uint64_t>(
           VulkanGuiTextureUploadState::UPLOAD_PENDING),
       entry && entry->completedResource != nullptr, entry && entry->binding != nullptr,
       entry && entry->upload ? entry->upload->PendingRecordingIdentity() : 0});
  // Upload submission/completion identities are emitted by the authoritative command-pool
  // recorder. This event links that exact source entry and owner to those command events.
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

VulkanGuiTextureResolver::ReadyEvictionAttempt
VulkanGuiTextureResolver::EvictLeaseFreeReadyEntry(uint64_t protectedSourceIdentity,
                                                    uint64_t& evictedIdentity) noexcept
{
  return EvictExactReadyEntry(SelectEvictionCandidate(protectedSourceIdentity),
                              evictedIdentity, true);
}

bool VulkanGuiTextureResolver::CanAdmitRecovery(uint64_t sourceIdentity) const noexcept
{
  if (!m_descriptors || m_retiredSources.contains(sourceIdentity))
    return false;
  size_t active{};
  for (const auto& [identity, entry] : m_entries)
  {
    (void)identity;
    if (entry.state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING ||
        entry.state == VulkanGuiTextureResolverEntryState::READY)
      ++active;
  }
  return active < m_descriptors->Capacity() + 1 || SelectEvictionCandidate(sourceIdentity) != 0;
}

bool VulkanGuiTextureResolver::EvictForRecoveryQualification(uint64_t sourceIdentity) noexcept
{
  if (!sourceIdentity || m_retiredSources.contains(sourceIdentity))
    return false;
  if (m_entries.contains(sourceIdentity))
  {
    uint64_t evictedIdentity{};
    if (EvictExactReadyEntry(sourceIdentity, evictedIdentity, false) !=
        ReadyEvictionAttempt::EVICTED)
      return false;
    // Normally a live entry and a resident image are mutually exclusive.
    static_cast<void>(TakeCachedImage(sourceIdentity));
    return true;
  }
  return static_cast<bool>(TakeCachedImage(sourceIdentity));
}

VulkanGuiTextureResolver::ReadyEvictionAttempt
VulkanGuiTextureResolver::EvictExactReadyEntry(uint64_t candidateIdentity,
                                              uint64_t& evictedIdentity,
                                              bool retainImage) noexcept
{
  evictedIdentity = 0;
  if (candidateIdentity == 0)
    return ReadyEvictionAttempt::NO_CANDIDATE;

  const auto candidate = m_entries.find(candidateIdentity);
  if (candidate == m_entries.end() || candidate->second.retired ||
      candidate->second.state != VulkanGuiTextureResolverEntryState::READY ||
      !candidate->second.binding || !candidate->second.binding->IsValid() ||
      candidate->second.binding.use_count() != 1)
    return ReadyEvictionAttempt::FAILED;

  std::unique_ptr<VulkanGuiTextureResource> resident;
  if (retainImage && m_residentImageBudget != 0)
  {
    try
    {
      resident = candidate->second.binding->RetainCompletedResource();
    }
    catch (...)
    {
      // Optional retention must not prevent ordinary descriptor retirement.
    }
  }
  const auto outstandingBefore = m_descriptors->Outstanding();
  candidate->second.binding.reset();
  if (m_descriptors->Outstanding() >= outstandingBefore)
  {
    RecordEntryLifecycle(candidateIdentity, candidate->second.state,
                         VulkanGuiTextureResolverEntryState::ABSENT,
                         static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::EVICTION_FAILED),
                         0, &candidate->second);
    m_entries.erase(candidate);
    return ReadyEvictionAttempt::FAILED;
  }

  RecordEntryLifecycle(candidateIdentity, candidate->second.state,
                       VulkanGuiTextureResolverEntryState::ABSENT,
                       static_cast<uint16_t>(KODI::UTILS::FlightGuiResolverOperation::READY_ENTRY_EVICTED),
                       1, &candidate->second);
  CacheImage(candidateIdentity, std::move(resident));
  m_entries.erase(candidate);
  evictedIdentity = candidateIdentity;
  return ReadyEvictionAttempt::EVICTED;
}
// Residency events use a separate reason so existing upload lifecycle consumers
// never mistake a descriptor-only rebind for a newly submitted upload.
void VulkanGuiTextureResolver::RecordResidency(
    uint64_t identity, uint16_t operation, const VulkanGuiTextureResource& resource) const noexcept
{
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::RUNTIME, KODI::UTILS::FlightEvent::STATE, operation,
        static_cast<uint16_t>(KODI::UTILS::FlightGuiOwnershipReason::RESIDENT_IMAGE),
        {m_commandOrigin.ownerIdentity, m_commandOrigin.runtimeGeneration,
         m_identity.contextGeneration, identity, resource.ImageGeneration(),
         resource.AllocationBytes(), m_residentImageBytes, m_residentImageBudget});
}

void VulkanGuiTextureResolver::CacheImage(
    uint64_t identity, std::unique_ptr<VulkanGuiTextureResource> resource) noexcept
{
  if (!resource || !resource->IsValid())
    return;
  const auto bytes = resource->AllocationBytes();
  if (!bytes || bytes > m_residentImageBudget)
    return;
  // The list is ordered by last descriptor eviction, with a secondary entry
  // bound to limit CPU bookkeeping even for very small native allocations.
  while (!m_residentImages.empty() &&
         (m_residentImageBytes > m_residentImageBudget - bytes || m_residentImages.size() >= 256))
  {
    const auto& oldest = m_residentImages.front();
    m_residentImageBytes -= oldest.resource->AllocationBytes();
    RecordResidency(oldest.identity, 2, *oldest.resource);
    m_residentImages.pop_front();
  }
  try
  {
    m_residentImages.push_back({identity, std::move(resource)});
    m_residentImageBytes += bytes;
    RecordResidency(identity, 1, *m_residentImages.back().resource);
  }
  catch (...)
  {
    // Cache allocation failure is not a rendering failure.
  }
}

std::unique_ptr<VulkanGuiTextureResource> VulkanGuiTextureResolver::TakeCachedImage(
    uint64_t identity, bool retiring) noexcept
{
  for (auto it = m_residentImages.begin(); it != m_residentImages.end(); ++it)
  {
    if (it->identity != identity)
      continue;
    m_residentImageBytes -= it->resource->AllocationBytes();
    auto resource = std::move(it->resource);
    m_residentImages.erase(it);
    RecordResidency(identity, retiring ? 4 : 3, *resource);
    return resource;
  }
  return {};
}
} // namespace KODI::RENDERING::VULKAN
