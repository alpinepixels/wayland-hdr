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

  [[nodiscard]] bool CanDestroyAfterTerminalAuthority(
      const VulkanTerminalDeviceTeardownAuthority& authority) const noexcept;
  void DestroyAfterTerminalAuthority() noexcept;

  struct Entry
  {
    std::optional<VulkanCompletionToken> token;
    std::unique_ptr<VulkanDeferredRetirementItem> item;
  };

  VulkanCompletionAuthority* m_completion{};
  std::vector<Entry> m_items;
};
} // namespace KODI::RENDERING::VULKAN
