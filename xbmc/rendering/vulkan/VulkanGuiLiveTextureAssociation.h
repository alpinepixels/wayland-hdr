#pragma once

#include "VulkanGuiTextureResolver.h"
#include "guilib/TextureSourceIdentity.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

class CTexture;

namespace KODI::RENDERING::VULKAN
{
// A global bounded output budget may be shared by several native runtimes. A
// reservation stays charged until its last payload/job lease disappears.
class VulkanGuiArtworkRecoveryBudget
{
  struct Slot
  {
    const void* owner{};
    size_t bytes{};
  };
  struct State
  {
    std::mutex mutex;
    std::array<Slot, 2> slots{};
    std::atomic<uint64_t> releaseRevision{0};
  };

public:
  static constexpr size_t MAX_BYTES = 32 * 1024 * 1024;
  static constexpr size_t MAX_SLOTS = 2;

  class Reservation
  {
  public:
    ~Reservation();
    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;

  private:
    friend class VulkanGuiArtworkRecoveryBudget;
    Reservation(std::shared_ptr<State> state, std::shared_ptr<const void> owner)
      : m_state(std::move(state)), m_owner(std::move(owner))
    {
    }
    std::shared_ptr<State> m_state;
    std::shared_ptr<const void> m_owner;
    size_t m_slot{MAX_SLOTS};
  };

  [[nodiscard]] std::shared_ptr<Reservation> TryReserve(std::shared_ptr<const void> owner,
                                                        size_t bytes);
  [[nodiscard]] uint64_t ReleaseRevision() const noexcept
  {
    return m_state->releaseRevision.load(std::memory_order_acquire);
  }

private:
  std::shared_ptr<State> m_state{std::make_shared<State>()};
};

// Single-use completion mailbox belonging to one exact association. Neither
// the job nor the payload holds the association, resolver, or texture alive.
class VulkanGuiArtworkRecoveryCompletion
{
public:
  explicit VulkanGuiArtworkRecoveryCompletion(std::weak_ptr<const char> observation)
    : m_observation(std::move(observation))
  {
  }
  [[nodiscard]] bool IsCurrent() const noexcept { return !m_observation.expired(); }
  [[nodiscard]] bool IsPending() const noexcept;
  [[nodiscard]] bool IsTerminal() const noexcept;
  [[nodiscard]] bool Publish(std::shared_ptr<const uint8_t> pixels);
  [[nodiscard]] std::shared_ptr<const uint8_t> Take();
  void Revoke() noexcept;

private:
  enum class State { PENDING, READY, CONSUMED, REVOKED };
  const std::weak_ptr<const char> m_observation;
  std::atomic<State> m_state{State::PENDING};
  std::mutex m_mutex;
  std::shared_ptr<const uint8_t> m_result;
};

struct VulkanGuiArtworkRecoveryRequest
{
  std::shared_ptr<const EncodedArtworkRecovery> owner;
  std::shared_ptr<const VulkanGuiTextureSourceSnapshot> snapshot;
  std::shared_ptr<VulkanGuiArtworkRecoveryCompletion> completion;
  std::shared_ptr<const VulkanGuiTextureSourceSnapshot> decodeSource{};
  bool submitted{false}; // association owner only
  bool uploadProbe{false}; // publish recovered bytes rather than shadow only
  bool demand{false}; // a real resolver miss, not a shadow probe
};

class VulkanGuiLiveTextureAssociation
{
public:
  explicit VulkanGuiLiveTextureAssociation(VulkanGuiTextureResolver& resolver) noexcept
    : m_resolver(&resolver)
  {
  }

  ~VulkanGuiLiveTextureAssociation();
  VulkanGuiLiveTextureAssociation(const VulkanGuiLiveTextureAssociation&) = delete;
  VulkanGuiLiveTextureAssociation& operator=(const VulkanGuiLiveTextureAssociation&) = delete;

  [[nodiscard]] VulkanGuiTextureResolveResult Resolve(const CTexture& texture) noexcept;
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveForDraw(const CTexture& texture) noexcept;
  [[nodiscard]] VulkanGuiTextureResolverPollStatus Poll() noexcept;
  void SetResolver(VulkanGuiTextureResolver& resolver) noexcept;
  void RevokeArtworkRecovery() noexcept;
  [[nodiscard]] std::size_t AssociationCount() const noexcept { return m_sources.size(); }
  [[nodiscard]] uint64_t SnapshotIdentity(GUITextureSourceIdentity identity) const noexcept;
  [[nodiscard]] std::shared_ptr<const VulkanGuiTextureSourceSnapshot> Snapshot(
      GUITextureSourceIdentity identity) const noexcept;

private:
  friend struct VulkanGuiLiveTextureAssociationTestAccess;
  [[nodiscard]] VulkanGuiTextureResolveResult ResolveInternal(const CTexture& texture,
                                                              bool allowPendingDependency) noexcept;
  struct Entry
  {
    std::shared_ptr<const VulkanGuiTextureSourceSnapshot> snapshot;
    std::weak_ptr<const char> sourceLifetime;
    std::shared_ptr<VulkanGuiArtworkRecoveryRequest> recovery;
    bool demandRecovery{false};
    bool qualificationMissIssued{false};
    bool retiredStorage{false};
    bool retirementFailureReported{false};
  };

  [[nodiscard]] VulkanGuiTextureResolveResult ResolveDemand(
      const CTexture& texture, Entry& entry, bool allowPendingDependency) noexcept;
  void DeferRecovery(Entry& entry, std::shared_ptr<VulkanGuiArtworkRecoveryRequest> request,
                     uint64_t before) noexcept;
  void RevokeRecovery(Entry& entry) noexcept;
  void DrainRecovery(Entry& entry) noexcept;
  void RetryDeferredRecovery() noexcept;

  // Bounded qualification pressure, never active in ordinary demand mode.
  size_t m_qualificationMisses{};
  bool m_recoveryAdmissionOpen{true};
  size_t m_deferredRecoveryCount{};
  uint64_t m_recoveryReleaseRevision{};
  VulkanGuiTextureResolver* m_resolver{};
  std::unordered_map<GUITextureSourceIdentity, Entry> m_sources;
};
} // namespace KODI::RENDERING::VULKAN
