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

  [[nodiscard]] bool Retire(const VulkanCompletionToken& token,
                            std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept;
  [[nodiscard]] bool RetainWithoutCompletion(
      std::unique_ptr<VulkanDeferredRetirementItem> item) noexcept;
  void Poll() noexcept;
  void AbandonForDeviceTeardown() noexcept;
  [[nodiscard]] std::size_t PendingCount() const noexcept { return m_items.size(); }

private:
  friend class VulkanRuntimeFoundation;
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
  };

  VulkanCompletionAuthority* m_completion{};
  std::vector<Entry> m_items;
};
} // namespace KODI::RENDERING::VULKAN
