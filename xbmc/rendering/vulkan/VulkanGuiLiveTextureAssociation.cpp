#include "VulkanGuiLiveTextureAssociation.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "guilib/Texture.h"
#include "jobs/JobManager.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <cassert>
#include <utility>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
namespace KODI::RENDERING::VULKAN
{
VulkanGuiArtworkRecoveryBudget::Reservation::~Reservation()
{
  if (m_slot == MAX_SLOTS)
    return;
  std::lock_guard lock(m_state->mutex);
  assert(m_state->slots[m_slot].owner == m_owner.get());
  m_state->slots[m_slot] = {};
  m_state->releaseRevision.fetch_add(1, std::memory_order_release);
}

std::shared_ptr<VulkanGuiArtworkRecoveryBudget::Reservation>
VulkanGuiArtworkRecoveryBudget::TryReserve(std::shared_ptr<const void> owner, size_t bytes)
{
  if (!owner || bytes == 0 || bytes > MAX_BYTES)
    return {};
  auto reservation = std::shared_ptr<Reservation>(new Reservation(m_state, std::move(owner)));
  std::lock_guard lock(m_state->mutex);
  for (const auto& slot : m_state->slots)
    if (slot.owner == reservation->m_owner.get())
      return {};
  for (size_t index = 0; index < m_state->slots.size(); ++index)
  {
    if (m_state->slots[index].owner)
      continue;
    m_state->slots[index] = {reservation->m_owner.get(), bytes};
    reservation->m_slot = index;
    return reservation;
  }
  return {};
}

bool VulkanGuiArtworkRecoveryCompletion::IsPending() const noexcept
{
  return IsCurrent() && m_state.load(std::memory_order_acquire) == State::PENDING;
}

bool VulkanGuiArtworkRecoveryCompletion::IsTerminal() const noexcept
{
  const auto state = m_state.load(std::memory_order_acquire);
  return state == State::CONSUMED || state == State::REVOKED;
}

bool VulkanGuiArtworkRecoveryCompletion::Publish(std::shared_ptr<const uint8_t> pixels)
{
  if (!pixels)
    return false;
  std::lock_guard lock(m_mutex);
  if (!IsPending())
    return false;
  m_result = std::move(pixels);
  m_state.store(State::READY, std::memory_order_release);
  return true;
}

std::shared_ptr<const uint8_t> VulkanGuiArtworkRecoveryCompletion::Take()
{
  if (m_state.load(std::memory_order_acquire) != State::READY)
    return {};
  std::shared_ptr<const uint8_t> result;
  {
    std::lock_guard lock(m_mutex);
    if (m_state.load(std::memory_order_relaxed) != State::READY)
      return {};
    result = std::move(m_result);
    if (IsCurrent())
    {
      m_state.store(State::CONSUMED, std::memory_order_release);
      return result;
    }
    m_state.store(State::REVOKED, std::memory_order_release);
  }
  // Retire the rejected payload outside the mailbox lock.
  return {};
}

void VulkanGuiArtworkRecoveryCompletion::Revoke() noexcept
{
  std::shared_ptr<const uint8_t> rejected;
  {
    std::lock_guard lock(m_mutex);
    if (IsTerminal())
      return;
    rejected = std::move(m_result);
    m_state.store(State::REVOKED, std::memory_order_release);
  }
}


namespace
{
// Qualification only: ownership is handed to the association, then retired.
// Ordinary rendering still uses the original immutable snapshot.
VulkanGuiArtworkRecoveryBudget& RecoveryBudget()
{
  static VulkanGuiArtworkRecoveryBudget budget;
  return budget;
}
constexpr size_t MAX_DEFERRED_RECOVERY = 32;

struct ArtworkRecoveryLease
{
  std::shared_ptr<VulkanGuiArtworkRecoveryBudget::Reservation> reservation;
  uint64_t id{};
  size_t bytes{};

  ~ArtworkRecoveryLease() noexcept
  {
    if (!reservation)
      return;
    reservation.reset();
    try
    {
      CLog::Log(LOGINFO, "ARTWORK_ASYNC_RECOVERY op=release id={} bytes={}", id, bytes);
    }
    catch (...) {}
  }
};

// The order matters: destroy pixels before returning the output reservation.
// An alias to this object carries the reservation through every payload copy.
struct RecoveredArtworkPixels
{
  std::shared_ptr<ArtworkRecoveryLease> lease;
  std::shared_ptr<const uint8_t> pixels;
};

class ArtworkRecoveryProbeJob final : public CJob
{
public:
  ArtworkRecoveryProbeJob(const VulkanGuiArtworkRecoveryRequest& request,
                          std::shared_ptr<ArtworkRecoveryLease> lease)
    : m_owner(request.owner),
      m_snapshot(request.decodeSource ? request.decodeSource : request.snapshot),
      m_completion(request.completion),
      m_lease(std::move(lease)),
      m_demand(request.demand)
  {
  }

  ~ArtworkRecoveryProbeJob() override
  {
    // Job manager may delete a queued job without running DoWork(). Do not
    // notify the application from this destructor: cancellation can hold the
    // job manager lock. The reservation follows the job or its published bytes.
    if (m_lease)
    {
      if (auto completion = m_completion.lock())
        completion->Revoke();
      try
      {
        CLog::Log(LOGINFO, "ARTWORK_RECOVERY_COMPLETION op=cancel id={}", m_lease->id);
      }
      catch (...) {}
      m_snapshot.reset();
      m_owner.reset();
      m_lease.reset();
    }
  }

  const char* GetType() const override { return "artwork-recovery-probe"; }

  bool DoWork() override
  {
    const auto id = m_lease->id;
    const auto bytes = m_lease->bytes;
    const auto start = std::chrono::steady_clock::now();
    const char* outcome = "revoked";
    bool published = false;
    try
    {
      const auto pending = [this] {
        const auto completion = m_completion.lock();
        return completion && completion->IsPending();
      };
      if (pending())
      {
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
        // Opt-in qualification: inject one terminal demand failure per process.
        static std::atomic_bool injected{false};
        const char* inject = std::getenv("KODI_ARTWORK_RECOVERY_FAIL_ONCE");
        const bool fail = m_demand && inject && std::strcmp(inject, "1") == 0 &&
                          !injected.exchange(true, std::memory_order_relaxed);
        if (fail)
          CLog::Log(LOGINFO, "ARTWORK_RELOAD op=injected_failure id={}", id);
#else
        constexpr bool fail = false;
#endif
        auto recovered = fail ? nullptr : CTexture::RecoverEncodedArtwork(m_owner);
        const auto pixels = m_snapshot->Pixels();
        const auto extent = m_snapshot->Extent();
        if (!recovered)
          outcome = "decode_failed";
        else if (!pending())
          outcome = "revoked";
        else if (recovered->GetPixelsReadOnly() &&
                 m_snapshot->Format() == VK_FORMAT_B8G8R8A8_UNORM &&
                 recovered->GetFormat() == XB_FMT_A8R8G8B8 &&
                 recovered->GetTextureWidth() == extent.width &&
                 recovered->GetTextureHeight() == extent.height &&
                 recovered->GetPitch() == static_cast<size_t>(extent.width) * 4 &&
                 recovered->GetRows() == extent.height &&
                 recovered->GetSwizzle() == KD_TEX_SWIZ_RGBA &&
                 recovered->GetColorspace() == KD_TEX_COL_REC709 &&
                 recovered->GetTransfer() == KD_TEX_TRANSFER_SRGB &&
                 m_snapshot->HasValidMetadata() &&
                 m_snapshot->ExpectedPixelBytes() == bytes &&
                 ((pixels.empty() && m_snapshot->HasEncodedRecovery()) ||
                  (pixels.size() == bytes &&
                   std::memcmp(recovered->GetPixelsReadOnly(), pixels.data(), bytes) == 0)))
        {
          if (recovered->PublishImmutablePixels())
          {
            auto storage = recovered->SharedImmutablePixels(bytes);
            if (storage)
            {
              auto payload = std::make_shared<RecoveredArtworkPixels>(
                  RecoveredArtworkPixels{m_lease, std::move(storage)});
              const auto* data = payload->pixels.get();
              auto result = std::shared_ptr<const uint8_t>(std::move(payload), data);
              recovered.reset();
              if (auto completion = m_completion.lock())
                published = completion->Publish(std::move(result));
              outcome = published ? (pixels.empty() ? "metadata_exact" : "exact") : "revoked";
            }
            else
              outcome = "allocation_failed";
          }
          else
            outcome = "allocation_failed";
        }
        else
          outcome = "mismatch";
      }
    }
    catch (...) { outcome = "exception"; }

    if (!published)
      if (auto completion = m_completion.lock())
        completion->Revoke();

    // Do not leave a job reference charging the result after it is consumed.
    // Failed/obsolete decodes return their charge before the owner is woken.
    m_snapshot.reset();
    m_owner.reset();
    m_lease.reset();
    try
    {
      const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - start).count();
      CLog::Log(LOGINFO, "ARTWORK_ASYNC_RECOVERY op=complete id={} outcome={} bytes={} us={}",
                id, outcome, bytes, us);
      CLog::Log(LOGINFO, "ARTWORK_RECOVERY_COMPLETION op={} id={} bytes={}",
                published ? "ready" : "rejected", id, bytes);
    }
    catch (...) {}
    try
    {
      // Same worker-to-owner notification used by ordinary large artwork loads.
      // Never notify while holding either the mailbox or budget mutex.
      if (auto port = CServiceBroker::GetAppPort())
        port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    }
    catch (...) {}
    return published;
  }

private:
  std::shared_ptr<const EncodedArtworkRecovery> m_owner;
  std::shared_ptr<const VulkanGuiTextureSourceSnapshot> m_snapshot;
  std::weak_ptr<VulkanGuiArtworkRecoveryCompletion> m_completion;
  std::shared_ptr<ArtworkRecoveryLease> m_lease;
  const bool m_demand;
};

enum class RecoveryAdmission { SUBMITTED, DEFERRED, TERMINAL };

RecoveryAdmission SubmitArtworkRecoveryProbe(VulkanGuiArtworkRecoveryRequest& request)
{
  if (!request.completion->IsPending())
    return RecoveryAdmission::TERMINAL;
  auto manager = CServiceBroker::GetJobManager();
  if (!manager)
    return RecoveryAdmission::TERMINAL;
  const auto bytes = request.snapshot->ExpectedPixelBytes();
  auto reservation = RecoveryBudget().TryReserve(request.owner, bytes);
  if (!reservation)
    return RecoveryAdmission::DEFERRED;
  auto lease = std::make_shared<ArtworkRecoveryLease>();
  lease->reservation = std::move(reservation);
  lease->id = request.snapshot->Identity();
  lease->bytes = bytes;
  auto job = std::make_unique<ArtworkRecoveryProbeJob>(request, std::move(lease));
  CLog::Log(LOGINFO, "ARTWORK_ASYNC_RECOVERY op=admit id={} bytes={}",
            request.snapshot->Identity(), bytes);
  if (manager->AddJob(job.release(), nullptr, CJob::PRIORITY_LOW) == 0)
    return RecoveryAdmission::TERMINAL;
  request.submitted = true;
  return RecoveryAdmission::SUBMITTED;
}

std::shared_ptr<VulkanGuiArtworkRecoveryRequest> PrepareArtworkRecoveryProbe(
    const CTexture& texture, const std::shared_ptr<const VulkanGuiTextureSourceSnapshot>& snapshot)
{
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
  const char* enabled = std::getenv("KODI_ARTWORK_ASYNC_RECOVERY_PROBE");
  if (!enabled || std::strcmp(enabled, "1") != 0 || !snapshot->HasEncodedRecovery())
    return {};
  auto owner = texture.AcquireEncodedArtworkRecovery();
  if (!owner || !snapshot->HasValidMetadata() ||
      snapshot->ExpectedPixelBytes() > VulkanGuiArtworkRecoveryBudget::MAX_BYTES)
    return {};
  auto observation = texture.RecoveryObservationToken();
  if (observation.expired())
    return {};
  auto completion = std::make_shared<VulkanGuiArtworkRecoveryCompletion>(std::move(observation));
  auto request = std::make_shared<VulkanGuiArtworkRecoveryRequest>(
      VulkanGuiArtworkRecoveryRequest{std::move(owner), snapshot, std::move(completion)});
  const char* encodedOnly = std::getenv("KODI_ARTWORK_ENCODED_ONLY_RECAPTURE_PROBE");
  if (encodedOnly && std::strcmp(encodedOnly, "1") == 0)
  {
    auto captured = CaptureVulkanGuiTextureSourceSnapshot(texture, true);
    const auto& recaptured = captured.snapshot;
    if (captured.status != VulkanGuiTextureSourceSnapshotStatus::SUCCESS ||
        recaptured.HasDecodedPixels() || !recaptured.HasEncodedRecovery() ||
        !recaptured.HasValidMetadata() ||
        recaptured.ExpectedPixelBytes() != snapshot->ExpectedPixelBytes() ||
        recaptured.Format() != snapshot->Format() ||
        recaptured.Extent().width != snapshot->Extent().width ||
        recaptured.Extent().height != snapshot->Extent().height ||
        recaptured.SamplingPolicy() != snapshot->SamplingPolicy() ||
        !(recaptured.SourceColorDomain() == snapshot->SourceColorDomain()))
    {
      CLog::Log(LOGINFO, "ARTWORK_ENCODED_ONLY_RECAPTURE op=rejected id={}",
                snapshot->Identity());
      return {};
    }
    // Preserve the original resolver identity, not the temporary recapture identity.
    auto authenticated = snapshot->AuthenticatedMetadata();
    if (!authenticated)
      return {};
    request->decodeSource = std::make_shared<const VulkanGuiTextureSourceSnapshot>(
        std::move(*authenticated));
    CLog::Log(LOGINFO, "ARTWORK_ENCODED_ONLY_RECAPTURE op=capture id={} recapture={} bytes={}",
              snapshot->Identity(), request->decodeSource->Identity(),
              request->decodeSource->ExpectedPixelBytes());
  }
  return request;
#else
  static_cast<void>(texture);
  static_cast<void>(snapshot);
  return {};
#endif
}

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
    case VulkanGuiTextureResolveStatus::PIXELS_REQUIRED: return "PIXELS_REQUIRED";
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

VulkanGuiLiveTextureAssociation::~VulkanGuiLiveTextureAssociation()
{
  RevokeArtworkRecovery();
}

void VulkanGuiLiveTextureAssociation::RevokeArtworkRecovery() noexcept
{
  m_recoveryAdmissionOpen = false;
  for (auto& [identity, entry] : m_sources)
    RevokeRecovery(entry);
}

void VulkanGuiLiveTextureAssociation::SetResolver(VulkanGuiTextureResolver& resolver) noexcept
{
  if (m_resolver != &resolver)
  {
    // A completion from a previous resolver must not cross the new authority.
    RevokeArtworkRecovery();
    m_recoveryAdmissionOpen = true;
  }
  m_resolver = &resolver;
}

void VulkanGuiLiveTextureAssociation::DeferRecovery(
    Entry& entry, std::shared_ptr<VulkanGuiArtworkRecoveryRequest> request,
    uint64_t before) noexcept
{
  assert(request && !request->submitted && !entry.recovery);
  if (!m_deferredRecoveryCount)
    m_recoveryReleaseRevision = before;
  entry.recovery = std::move(request);
  ++m_deferredRecoveryCount;
}

void VulkanGuiLiveTextureAssociation::RevokeRecovery(Entry& entry) noexcept
{
  if (!entry.recovery)
    return;
  auto request = std::move(entry.recovery);
  if (!request->submitted)
  {
    assert(m_deferredRecoveryCount != 0);
    --m_deferredRecoveryCount;
  }
  request->completion->Revoke();
  try
  {
    CLog::Log(LOGINFO, "ARTWORK_RECOVERY_COMPLETION op=revoke id={}",
              request->snapshot->Identity());
  }
  catch (...) {}
}

void VulkanGuiLiveTextureAssociation::DrainRecovery(Entry& entry) noexcept
{
  if (!entry.recovery)
    return;
  auto& request = *entry.recovery;
  if (!request.completion->IsCurrent())
  {
    if (request.demand)
      entry.demandRecovery = false;
    RevokeRecovery(entry);
    return;
  }
  if (!request.submitted)
    return;
  // This mailbox is bound to the exact observed texture generation and to
  // this association. No worker ever receives a resolver or native handle.
  auto pixels = request.completion->Take();
  if (pixels)
  {
    try
    {
      CLog::Log(LOGINFO, "ARTWORK_RECOVERY_COMPLETION op=consume id={} bytes={}",
                request.snapshot->Identity(), request.snapshot->ExpectedPixelBytes());
    }
    catch (...) {}
    if (request.decodeSource)
    {
      // Authenticate against the immutable digest, independently of original storage.
      const auto bytes = request.decodeSource->ExpectedPixelBytes();
      const bool exact = request.decodeSource->MatchesRecoveredPixels({pixels.get(), bytes});
      try
      {
        CLog::Log(LOGINFO, "ARTWORK_ENCODED_ONLY_RECAPTURE op=compare id={} outcome={} bytes={}",
                  request.snapshot->Identity(), exact ? "digest_exact" : "mismatch", bytes);
      }
      catch (...) {}
      if (!exact)
      {
        if (request.demand)
          entry.demandRecovery = false;
        pixels.reset();
        entry.recovery.reset();
        return;
      }
    }
    if (request.uploadProbe && m_recoveryAdmissionOpen && m_resolver)
    {
      const auto result = m_resolver->ResolveRecovered(
          request.decodeSource ? request.decodeSource : request.snapshot,
          std::move(pixels), request.snapshot->ExpectedPixelBytes());
      if (request.demand)
      {
        const auto state = m_resolver->State(request.snapshot->Identity());
        // PENDING by itself is not admission: the resolver may have declined
        // the upload under descriptor pressure without creating an entry.
        if (result.status != VulkanGuiTextureResolveStatus::READY &&
            state != VulkanGuiTextureResolverEntryState::UPLOAD_PENDING &&
            state != VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
          // Bare PENDING is capacity pressure, not a terminal decode failure.
          // A retired source can re-enter admission when capacity permits.
          entry.demandRecovery = entry.retiredStorage &&
                                 result.status == VulkanGuiTextureResolveStatus::PENDING;
        try
        {
          CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=upload id={} status={}",
                    request.snapshot->Identity(), ResolveStatusName(result.status));
        }
        catch (...) {}
      }
      try
      {
        CLog::Log(LOGINFO, "ARTWORK_RECOVERED_UPLOAD op=resolve id={} status={}",
                  request.snapshot->Identity(), ResolveStatusName(result.status));
      }
      catch (...) {}
    }
    // Keep original pixels authoritative: a rejected or capacity-deferred upload
    // can use the ordinary resolver path at the next draw.
    pixels.reset();
    entry.recovery.reset();
  }
  else if (request.completion->IsTerminal())
  {
    if (request.demand)
      entry.demandRecovery = false;
    entry.recovery.reset();
  }
}

void VulkanGuiLiveTextureAssociation::RetryDeferredRecovery() noexcept
{
  if (!m_recoveryAdmissionOpen || !m_deferredRecoveryCount)
    return;
  // Only a change to the capacity-release revision can admit a deferred job.
  // Ordinary owner passes do not continuously resubmit failed reservations.
  const auto revision = RecoveryBudget().ReleaseRevision();
  if (revision == m_recoveryReleaseRevision)
    return;
  m_recoveryReleaseRevision = revision;
  for (auto& [identity, entry] : m_sources)
  {
    if (!entry.recovery || entry.recovery->submitted)
      continue;
    try
    {
      const auto admission = SubmitArtworkRecoveryProbe(*entry.recovery);
      if (admission == RecoveryAdmission::SUBMITTED)
      {
        --m_deferredRecoveryCount;
        if (entry.recovery->demand)
        {
          try
          {
            CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=resume id={}",
                      entry.snapshot->Identity());
          }
          catch (...) {}
        }
      }
      else if (admission == RecoveryAdmission::TERMINAL)
      {
        if (entry.recovery->demand)
          entry.demandRecovery = false;
        RevokeRecovery(entry);
      }
    }
    catch (...)
    {
      if (entry.recovery && entry.recovery->demand)
        entry.demandRecovery = false;
      RevokeRecovery(entry);
    }
  }
}

VulkanGuiTextureResolverPollStatus VulkanGuiLiveTextureAssociation::Poll() noexcept
{
  for (auto it = m_sources.begin(); it != m_sources.end();)
  {
    if (!it->second.sourceLifetime.expired())
    {
      DrainRecovery(it->second);
      ++it;
      continue;
    }
    RevokeRecovery(it->second);
    if (m_resolver && it->second.snapshot)
      static_cast<void>(m_resolver->RetireDestroyedSource(it->second.snapshot->Identity()));
    it = m_sources.erase(it);
  }
  RetryDeferredRecovery();
  return m_resolver ? m_resolver->Poll() : VulkanGuiTextureResolverPollStatus::FAILED;
}

// Demand recovery retains only encoded authority after exact ready publication.
// Actual decoded retirement is separately opt-in during qualification.
VulkanGuiTextureResolveResult VulkanGuiLiveTextureAssociation::ResolveDemand(
    const CTexture& texture, Entry& entry, bool allowPendingDependency) noexcept
{
  DrainRecovery(entry);
  // Qualification-only forced misses exercise owner/worker/upload recovery after an exact GPU
  // eviction. Normal builds cannot activate this path through the environment.
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
  // Do not revoke the source, evict other entries, or break a live draw lease.
  // One forced miss per source and at most twelve per association lifetime.
  static const bool forceMiss = [] {
    const char* value = std::getenv("KODI_ARTWORK_DEMAND_FORCE_MISS");
    return value && std::strcmp(value, "1") == 0;
  }();
  if (forceMiss && m_recoveryAdmissionOpen && entry.demandRecovery &&
      !entry.snapshot->HasDecodedPixels() && !entry.recovery &&
      !entry.qualificationMissIssued && m_qualificationMisses < 12 &&
      m_resolver->EvictForRecoveryQualification(entry.snapshot->Identity()))
  {
    entry.qualificationMissIssued = true;
    ++m_qualificationMisses;
    try
    {
      CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=forced_miss id={} ordinal={}",
                entry.snapshot->Identity(), m_qualificationMisses);
    }
    catch (...) {}
  }
#endif
  const auto resolve = [&]() {
    return allowPendingDependency ? m_resolver->ResolveForDraw(entry.snapshot)
                                  : m_resolver->Resolve(entry.snapshot);
  };
  auto result = resolve();
  if (result.status != VulkanGuiTextureResolveStatus::PIXELS_REQUIRED)
  {
    // An existing GPU resource always wins over an outstanding decode.
    if (entry.recovery && entry.recovery->demand)
    {
      const auto state = m_resolver->State(entry.snapshot->Identity());
      // Bare PENDING can mean descriptor pressure with no admitted resource.
      // Keep the demand in that case; only actual GPU authority or a terminal
      // resolver outcome can supersede it.
      if (result.status != VulkanGuiTextureResolveStatus::PENDING ||
          state == VulkanGuiTextureResolverEntryState::UPLOAD_PENDING ||
          state == VulkanGuiTextureResolverEntryState::PUBLICATION_PENDING)
        RevokeRecovery(entry);
    }
    if (entry.demandRecovery && entry.snapshot->HasDecodedPixels() &&
        m_resolver->HasReadyUploadWitness(entry.snapshot->Identity()))
    {
      try
      {
        auto metadata = entry.snapshot->AuthenticatedMetadata();
        if (metadata)
        {
          auto metadataOwner = std::make_shared<const VulkanGuiTextureSourceSnapshot>(
              std::move(*metadata));
          static const bool retire = [] {
            const char* value = std::getenv("KODI_ARTWORK_RETIRE_DECODED");
            return !value || std::strcmp(value, "1") == 0;
          }();
          if (retire && entry.snapshot->HasEncodedRecovery())
          {
            const auto bytes = entry.snapshot->ExpectedPixelBytes();
            const auto* original = entry.snapshot->Pixels().data();
            // Do not release the texture while another snapshot observer or
            // pixel lease still owns the allocation.
            if (entry.snapshot.use_count() != 1)
              return result;
            std::weak_ptr<const uint8_t> allocation = texture.SharedImmutablePixels(bytes);
            if (allocation.expired() || !texture.RetireDecodedArtwork(original, bytes))
              return result;
            entry.snapshot = std::move(metadataOwner);
            entry.retiredStorage = true;
            CLog::Log(LOGINFO, "ARTWORK_DECODED_RETIRE op=retire id={} instance={} bytes={} freed={}",
                      entry.snapshot->Identity(), texture.SourceInstanceIdentity().value,
                      bytes, allocation.expired());
          }
          else
            entry.snapshot = std::move(metadataOwner);
          CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=metadata id={} bytes={}",
                    entry.snapshot->Identity(), entry.snapshot->ExpectedPixelBytes());
        }
        else
          entry.demandRecovery = false;
      }
      catch (...) { entry.demandRecovery = false; }
    }
    return result;
  }

  // No ready, pending or resident resource could satisfy this exact identity.
  if (entry.recovery && entry.recovery->demand)
  {
    result.status = VulkanGuiTextureResolveStatus::PENDING;
    return result;
  }
  if (entry.demandRecovery && m_recoveryAdmissionOpen && !texture.NeedsArtworkReload())
  {
    if (entry.retiredStorage && !m_resolver->CanAdmitRecovery(entry.snapshot->Identity()))
    {
      result.status = VulkanGuiTextureResolveStatus::PENDING;
      return result;
    }
    try
    {
      auto owner = texture.AcquireEncodedArtworkRecovery();
      auto observation = texture.RecoveryObservationToken();
      if (owner && !observation.expired())
      {
        auto completion = std::make_shared<VulkanGuiArtworkRecoveryCompletion>(
            std::move(observation));
        auto request = std::make_shared<VulkanGuiArtworkRecoveryRequest>(
            VulkanGuiArtworkRecoveryRequest{std::move(owner), entry.snapshot,
                                            std::move(completion)});
        request->demand = true;
        request->uploadProbe = true;
        // A real miss cannot depend on the original decoded allocation being
        // available when both output reservations are busy. Preserve one
        // deferred demand per live association, with no decoded allocation.
        // The encoded owner budget and source lifetime bound these requests;
        // the optional shadow-probe cap does not apply to genuine demand.
        const auto before = RecoveryBudget().ReleaseRevision();
        const auto admission = SubmitArtworkRecoveryProbe(*request);
        if (admission == RecoveryAdmission::DEFERRED)
        {
          DeferRecovery(entry, std::move(request), before);
          result.status = VulkanGuiTextureResolveStatus::PENDING;
          try
          {
            CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=deferred id={}",
                      entry.snapshot->Identity());
          }
          catch (...) {}
          return result;
        }
        if (admission == RecoveryAdmission::SUBMITTED)
        {
          entry.recovery = std::move(request);
          result.status = VulkanGuiTextureResolveStatus::PENDING;
          try
          {
            CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=miss id={}",
                      entry.snapshot->Identity());
          }
          catch (...) {}
          return result;
        }
      }
    }
    catch (...) {}
  }

  // Terminal admission, cancellation or failed recovery: restore the exact
  // original immutable lease without decoding or inventing a new source ID.
  // Disable further demand experiments for this generation after fallback.
  entry.demandRecovery = false;
  if (texture.HasRetiredArtwork())
  {
    // The original bytes no longer exist. Request a fresh loader publication,
    // never an unauthenticated upload or a synchronous decode on the draw owner.
    if (m_recoveryAdmissionOpen && texture.RequestArtworkReload())
    {
      try
      {
        CLog::Log(LOGERROR, "ARTWORK_RELOAD op=request id={} instance={}",
                  entry.snapshot->Identity(), texture.SourceInstanceIdentity().value);
        if (auto port = CServiceBroker::GetAppPort())
          port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
      }
      catch (...) {}
    }
    if (!entry.retirementFailureReported)
    {
      entry.retirementFailureReported = true;
      try
      {
        CLog::Log(LOGERROR, "ARTWORK_DECODED_RETIRE op=recovery_failed id={}",
                  entry.snapshot->Identity());
      }
      catch (...) {}
    }
    result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
    return result;
  }
  try
  {
    const auto bytes = entry.snapshot->ExpectedPixelBytes();
    auto restored = entry.snapshot->WithAuthenticatedPixels(
        texture.SharedImmutablePixels(bytes), bytes);
    if (restored)
    {
      entry.snapshot = std::make_shared<const VulkanGuiTextureSourceSnapshot>(
          std::move(*restored));
      try
      {
        CLog::Log(LOGINFO, "ARTWORK_DEMAND_RECOVERY op=fallback id={} bytes={}",
                  entry.snapshot->Identity(), bytes);
      }
      catch (...) {}
      return resolve();
    }
  }
  catch (...) {}
  result.status = VulkanGuiTextureResolveStatus::FAILED_PRE_ISSUE;
  return result;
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
    if (found->second.demandRecovery || !found->second.snapshot->HasDecodedPixels())
      return ResolveDemand(texture, found->second, allowPendingDependency);
    DrainRecovery(found->second);
    if (found->second.recovery && found->second.recovery->uploadProbe)
    {
      VulkanGuiTextureResolveResult pending;
      pending.status = VulkanGuiTextureResolveStatus::PENDING;
      return pending;
    }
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
        texture.GetPixelsReadOnly() ? "non-null" : "null", texture.GetTextureWidth(),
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
      RevokeRecovery(it->second);
      (void)m_resolver->RetireSource(it->second.snapshot->Identity());
      it = m_sources.erase(it);
    }
    else
      ++it;
  }

  auto& entry = m_sources.emplace(identity, Entry{replacement, sourceLifetime, {}}).first->second;
  const char* demand = std::getenv("KODI_ARTWORK_DEMAND_RECOVERY");
  if (texture.HasRetiredArtwork() || !demand || std::strcmp(demand, "1") == 0)
  {
    entry.retiredStorage = texture.HasRetiredArtwork();
    entry.demandRecovery = replacement->HasEncodedRecovery() &&
                           replacement->Format() == VK_FORMAT_B8G8R8A8_UNORM &&
                           replacement->ExpectedPixelBytes() <= VulkanGuiArtworkRecoveryBudget::MAX_BYTES;
    // This mode never starts an initial shadow decode, including for excluded sources.
    return ResolveDemand(texture, entry, allowPendingDependency);
  }
  try
  {
    auto request = m_recoveryAdmissionOpen ? PrepareArtworkRecoveryProbe(texture, replacement)
                                           : nullptr;
    if (request)
    {
      // Capture the epoch before trying admission, so a concurrent release
      // cannot disappear between a failed attempt and deferred registration.
      const auto before = RecoveryBudget().ReleaseRevision();
      const auto admission = SubmitArtworkRecoveryProbe(*request);
      if (admission == RecoveryAdmission::SUBMITTED)
      {
#if defined(KODI_VULKAN_QUALIFICATION_BUILD)
        const char* uploadProbe = std::getenv("KODI_ARTWORK_RECOVERED_UPLOAD_PROBE");
        request->uploadProbe = uploadProbe && std::strcmp(uploadProbe, "1") == 0;
#else
        request->uploadProbe = false;
#endif
        entry.recovery = std::move(request);
      }
      else if (admission == RecoveryAdmission::DEFERRED &&
               m_deferredRecoveryCount < MAX_DEFERRED_RECOVERY)
      {
        DeferRecovery(entry, std::move(request), before);
        CLog::Log(LOGINFO, "ARTWORK_ASYNC_RECOVERY op=deferred id={}", replacement->Identity());
      }
      else if (admission == RecoveryAdmission::DEFERRED)
        CLog::Log(LOGINFO, "ARTWORK_ASYNC_RECOVERY op=deferred_limit id={}", replacement->Identity());
    }
  }
  catch (...)
  {
    // Qualification must never change ordinary rendering.
  }
  if (entry.recovery && entry.recovery->uploadProbe)
  {
    VulkanGuiTextureResolveResult pending;
    pending.status = VulkanGuiTextureResolveStatus::PENDING;
    return pending;
  }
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
