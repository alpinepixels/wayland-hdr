#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanDevice.h"

#include <memory>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
class VulkanDeferredRetirementItem
{
public:
  virtual ~VulkanDeferredRetirementItem() = default;
  //! Called only after exact GPU completion or terminal device-idle proof.
  //! Owner-thread, nonblocking and retryable. Return true only when all host-side
  //! destruction prerequisites have been resolved. Do not submit new GPU work.
  //! A false result retains this item and all of its resource ownership.
  [[nodiscard]] virtual bool PrepareForDestruction() noexcept { return true; }
  //! The retirement authority has observed completion of this admitted marker
  //! (or established terminal device idle). It bounds earlier markers in the
  //! same timeline domain; it is not evidence for unmarked work.
  [[nodiscard]] virtual bool PrepareForDestructionAfterCompletion(
      const VulkanCompletionToken& /*completed*/) noexcept
  {
    return PrepareForDestruction();
  }
  virtual void AbandonForDeviceTeardown() noexcept = 0;
};

class VulkanDeferredRetirement final
{
public:
  explicit VulkanDeferredRetirement(VulkanCompletionAuthority& completion) noexcept
    : m_completion(&completion)
  {
  }
  ~VulkanDeferredRetirement();

  VulkanDeferredRetirement(const VulkanDeferredRetirement&) = delete;
  VulkanDeferredRetirement& operator=(const VulkanDeferredRetirement&) = delete;

  //! Transfer ownership only after admission succeeds. A present token must match
  //! this completion domain; nullopt explicitly requests terminal-only retention.
  //! On failure the caller still owns the item and must contain it safely.
  [[nodiscard]] bool TryAdmit(std::optional<VulkanCompletionToken> token,
                              std::unique_ptr<VulkanDeferredRetirementItem>& item) noexcept;
  //! Consuming interfaces for existing callers. Rejected items are disarmed
  //! for device teardown before their host owners are destroyed.
  [[nodiscard]] bool Retire(const VulkanCompletionToken& token,
                            std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept;
  [[nodiscard]] bool RetainWithoutCompletion(
      std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept;
  void Poll() noexcept;
  void AbandonForDeviceTeardown() noexcept;
  [[nodiscard]] std::size_t PendingCount() const noexcept { return m_items.size(); }

private:
  friend class VulkanGuiTargetPool;
  // Only the GUI pool can transfer an already-completed FREE native allocation.
  // No completion is inferred for tokenless uncertain work.
  [[nodiscard]] bool RetireAlreadyCompleted(
      std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept;
  friend class VulkanRuntimeFoundation;
  friend class VulkanLibplaceboBackendTestAccess;
  friend class VulkanGuiTextureResolverTestAccess;

  [[nodiscard]] bool CanDestroyAfterTerminalAuthority(
      const VulkanTerminalDeviceTeardownAuthority& authority) const noexcept;
  //! Resolve deferred native owners while their graph-owned parents are still alive.
  //! DEVICE_LOST cannot certify individual resource completion, so that path contains
  //! native handles instead of invoking resource destructors.
  [[nodiscard]] bool PrepareForTerminalTeardown(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  [[nodiscard]] bool DestroyAfterTerminalAuthority() noexcept;

  struct Entry
  {
    std::optional<VulkanCompletionToken> token;
    std::unique_ptr<VulkanDeferredRetirementItem> item;
    bool alreadyCompleted{};
  };

  VulkanCompletionAuthority* m_completion{};
  std::vector<Entry> m_items;
};
} // namespace KODI::RENDERING::VULKAN
