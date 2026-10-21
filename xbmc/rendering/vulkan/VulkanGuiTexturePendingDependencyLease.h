#pragma once

#include "VulkanCompletionAuthority.h"
#include "VulkanGuiDescriptorPool.h"
#include "VulkanGuiSamplerBank.h"
#include "VulkanOwnedImage.h"

#include <memory>
#include <atomic>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanGuiTexturePendingBindingCreateFailure : uint16_t
{
  NONE,
  IMAGE_INVALID,
  EXECUTION_CONTEXT_INVALID,
  SOURCE_IDENTITY_INVALID,
  UPLOAD_GENERATION_INVALID,
  DEPENDENCY_INVALID,
  DEPENDENCY_CONTEXT_MISMATCH,
  SAMPLER_CONTEXT_MISMATCH,
  SAMPLER_BANK_INVALID,
  SAMPLER_UNAVAILABLE,
  DESCRIPTOR_CONTEXT_MISMATCH,
  DESCRIPTOR_POOL_INVALID,
  DESCRIPTOR_POOL_EXHAUSTED,
  DESCRIPTOR_ALLOCATION_FAILED,
  BINDING_ALLOCATION_FAILED,
  BINDING_INVALID,
};

//! Immutable GPU-side dependency binding for a definitively submitted GUI upload.
//! This is intentionally distinct from VulkanGuiTextureBindingLease: it proves
//! submission and queue ordering, not host-observed upload completion/READY.
class VulkanGuiTexturePendingBinding final
{
public:
  VulkanGuiTexturePendingBinding(const VulkanGuiTexturePendingBinding&) = delete;
  VulkanGuiTexturePendingBinding& operator=(const VulkanGuiTexturePendingBinding&) = delete;
  ~VulkanGuiTexturePendingBinding();

  [[nodiscard]] bool IsValid() const noexcept;
  //! Revocation blocks future submission/publication; existing GPU work keeps
  //! the lease alive until its exact completion token is reconciled.
  void Revoke() const noexcept { m_revoked.store(true, std::memory_order_release); }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_executionContext;
  }
  [[nodiscard]] uint64_t SourceIdentity() const noexcept { return m_sourceIdentity; }
  [[nodiscard]] uint64_t UploadGeneration() const noexcept { return m_uploadGeneration; }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept
  {
    return m_image ? m_image->Generation() : 0;
  }
  [[nodiscard]] VkFormat Format() const noexcept { return m_image ? m_image->Format() : VK_FORMAT_UNDEFINED; }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_image ? m_image->Extent() : VkExtent2D{}; }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_image ? m_image->View() : VK_NULL_HANDLE; }
  //! Descriptor-declared layout at execution time; not a host READY assertion.
  [[nodiscard]] VkImageLayout ExpectedSampleLayout() const noexcept
  {
    return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept { return m_policy; }
  [[nodiscard]] VkDescriptorSet DescriptorSet() const noexcept { return m_set; }
  [[nodiscard]] const VulkanGpuCompletionDependency& Dependency() const noexcept
  {
    return m_dependency;
  }
  void AbandonForDeviceTeardown() const noexcept;

private:
  friend std::shared_ptr<const VulkanGuiTexturePendingBinding> CreateVulkanGuiTexturePendingBinding(
      std::shared_ptr<VulkanOwnedImage>, const GraphicsExecutionContextIdentity&, uint64_t, uint64_t,
      const VulkanGpuCompletionDependency&, VulkanGuiSamplerBank&, VulkanGuiDescriptorPool&,
      VulkanGuiSamplingPolicy, VulkanGuiTexturePendingBindingCreateFailure*, VkResult*) noexcept;
  VulkanGuiTexturePendingBinding(std::shared_ptr<VulkanOwnedImage> image,
                                GraphicsExecutionContextIdentity executionContext,
                                uint64_t sourceIdentity, uint64_t uploadGeneration,
                                VulkanGpuCompletionDependency dependency,
                                VulkanGuiDescriptorPool& pool, VkDescriptorSet set,
                                VulkanGuiSamplingPolicy policy) noexcept;

  std::shared_ptr<VulkanOwnedImage> m_image;
  GraphicsExecutionContextIdentity m_executionContext;
  uint64_t m_sourceIdentity{};
  uint64_t m_uploadGeneration{};
  VulkanGpuCompletionDependency m_dependency;
  mutable VulkanGuiDescriptorPool* m_pool{};
  mutable VkDescriptorSet m_set{};
  mutable std::atomic_bool m_revoked{false};
  VulkanGuiSamplingPolicy m_policy{VulkanGuiSamplingPolicy::LINEAR_CLAMP};
};

class VulkanGuiTexturePendingDependencyLease final
{
public:
  VulkanGuiTexturePendingDependencyLease() = default;
  explicit VulkanGuiTexturePendingDependencyLease(
      std::shared_ptr<const VulkanGuiTexturePendingBinding> binding) noexcept
    : m_binding(std::move(binding))
  {
  }
  [[nodiscard]] bool IsValid() const noexcept { return m_binding && m_binding->IsValid(); }
  [[nodiscard]] VulkanGuiTexturePendingDependencyLease Clone() const noexcept
  {
    return VulkanGuiTexturePendingDependencyLease(m_binding);
  }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_binding->ExecutionContext();
  }
  [[nodiscard]] uint64_t SourceIdentity() const noexcept { return m_binding->SourceIdentity(); }
  [[nodiscard]] uint64_t UploadGeneration() const noexcept { return m_binding->UploadGeneration(); }
  [[nodiscard]] uint64_t ImageGeneration() const noexcept { return m_binding->ImageGeneration(); }
  [[nodiscard]] VkFormat Format() const noexcept { return m_binding->Format(); }
  [[nodiscard]] VkExtent2D Extent() const noexcept { return m_binding->Extent(); }
  [[nodiscard]] VkDescriptorSet DescriptorSet() const noexcept { return m_binding->DescriptorSet(); }
  [[nodiscard]] VkImageView ImageView() const noexcept { return m_binding->ImageView(); }
  [[nodiscard]] VkImageLayout ImageLayout() const noexcept
  {
    return m_binding->ExpectedSampleLayout();
  }
  [[nodiscard]] VulkanGuiSamplingPolicy SamplingPolicy() const noexcept
  {
    return m_binding->SamplingPolicy();
  }
  [[nodiscard]] const VulkanGpuCompletionDependency& Dependency() const noexcept
  {
    return m_binding->Dependency();
  }
  void AbandonForDeviceTeardown() const noexcept
  {
    if (m_binding)
      m_binding->AbandonForDeviceTeardown();
  }

private:
  std::shared_ptr<const VulkanGuiTexturePendingBinding> m_binding;
};

[[nodiscard]] std::shared_ptr<const VulkanGuiTexturePendingBinding>
CreateVulkanGuiTexturePendingBinding(std::shared_ptr<VulkanOwnedImage> image,
                                     const GraphicsExecutionContextIdentity& executionContext,
                                     uint64_t sourceIdentity, uint64_t uploadGeneration,
                                     const VulkanGpuCompletionDependency& dependency,
                                     VulkanGuiSamplerBank& samplers,
                                     VulkanGuiDescriptorPool& pool,
                                     VulkanGuiSamplingPolicy policy,
                                     VulkanGuiTexturePendingBindingCreateFailure* failure = nullptr,
                                     VkResult* nativeResult = nullptr) noexcept;
} // namespace KODI::RENDERING::VULKAN
