#include "VulkanGuiTexturePendingDependencyLease.h"

#include "VulkanGuiTextureResource.h"

#include <new>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
VulkanGuiTexturePendingBinding::VulkanGuiTexturePendingBinding(
    std::shared_ptr<VulkanOwnedImage> image,
    GraphicsExecutionContextIdentity executionContext, uint64_t sourceIdentity,
    uint64_t uploadGeneration, VulkanGpuCompletionDependency dependency,
    VulkanGuiDescriptorPool& pool, VkDescriptorSet set, VulkanGuiSamplingPolicy policy) noexcept
  : m_image(std::move(image)), m_executionContext(executionContext),
    m_sourceIdentity(sourceIdentity), m_uploadGeneration(uploadGeneration),
    m_dependency(std::move(dependency)), m_pool(&pool), m_set(set), m_policy(policy)
{
}

VulkanGuiTexturePendingBinding::~VulkanGuiTexturePendingBinding()
{
  if (m_pool && m_set != VK_NULL_HANDLE)
    static_cast<void>(m_pool->Free(m_set));
}

void VulkanGuiTexturePendingBinding::AbandonForDeviceTeardown() const noexcept
{
  if (m_image)
    m_image->AbandonForDeviceTeardown();
  m_pool = nullptr;
  m_set = VK_NULL_HANDLE;
}

bool VulkanGuiTexturePendingBinding::IsValid() const noexcept
{
  if (m_revoked.load(std::memory_order_acquire))
    return false;
  const auto& token = m_dependency.Token();
  return m_image && m_image->IsValid() && m_executionContext.IsValid() &&
         m_image->ExecutionContext() == m_executionContext &&
         IsVulkanGuiTextureFormat(m_image->Format()) &&
         (m_image->Usage() & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 && m_sourceIdentity != 0 &&
         m_uploadGeneration != 0 && m_dependency.IsValid() &&
         token.executionContext == m_executionContext && m_set != VK_NULL_HANDLE && m_pool &&
         m_pool->IsValid() && m_pool->ExecutionContext() == m_executionContext;
}

std::shared_ptr<const VulkanGuiTexturePendingBinding> CreateVulkanGuiTexturePendingBinding(
    std::shared_ptr<VulkanOwnedImage> image,
    const GraphicsExecutionContextIdentity& executionContext, uint64_t sourceIdentity,
    uint64_t uploadGeneration, const VulkanGpuCompletionDependency& dependency,
    VulkanGuiSamplerBank& samplers, VulkanGuiDescriptorPool& pool,
    VulkanGuiSamplingPolicy policy, VulkanGuiTexturePendingBindingCreateFailure* failure,
    VkResult* nativeResult) noexcept
{
  const auto reject = [failure](VulkanGuiTexturePendingBindingCreateFailure reason) {
    if (failure)
      *failure = reason;
    return std::shared_ptr<const VulkanGuiTexturePendingBinding>{};
  };
  if (failure)
    *failure = VulkanGuiTexturePendingBindingCreateFailure::NONE;
  if (nativeResult)
    *nativeResult = VK_SUCCESS;
  if (!image || !image->IsValid() || !IsVulkanGuiTextureFormat(image->Format()) ||
      (image->Usage() & VK_IMAGE_USAGE_SAMPLED_BIT) == 0)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::IMAGE_INVALID);
  if (image->ExecutionContext() != executionContext)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::EXECUTION_CONTEXT_INVALID);
  if (!executionContext.IsValid())
    return reject(VulkanGuiTexturePendingBindingCreateFailure::EXECUTION_CONTEXT_INVALID);
  if (sourceIdentity == 0)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::SOURCE_IDENTITY_INVALID);
  if (uploadGeneration == 0)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::UPLOAD_GENERATION_INVALID);
  if (!dependency.IsValid())
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DEPENDENCY_INVALID);
  if (dependency.Token().executionContext != executionContext)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DEPENDENCY_CONTEXT_MISMATCH);
  if (samplers.ExecutionContext() != executionContext)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::SAMPLER_CONTEXT_MISMATCH);
  if (!samplers.IsValid())
    return reject(VulkanGuiTexturePendingBindingCreateFailure::SAMPLER_BANK_INVALID);
  if (pool.ExecutionContext() != executionContext)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_CONTEXT_MISMATCH);
  if (!pool.IsValid())
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_POOL_INVALID);

  const VkSampler sampler = samplers.Sampler(policy);
  if (sampler == VK_NULL_HANDLE)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::SAMPLER_UNAVAILABLE);

  VkDescriptorSet set{};
  const auto allocation = pool.Allocate(set);
  if (nativeResult)
    *nativeResult = allocation.nativeResult;
  if (allocation.status == VulkanGuiDescriptorAllocateStatus::EXHAUSTED)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_POOL_EXHAUSTED);
  if (allocation.status != VulkanGuiDescriptorAllocateStatus::SUCCESS)
    return reject(VulkanGuiTexturePendingBindingCreateFailure::DESCRIPTOR_ALLOCATION_FAILED);
  VkDescriptorImageInfo imageInfo{};
  imageInfo.sampler = sampler;
  imageInfo.imageView = image->View();
  // This records the layout required at shader execution. The upload command's
  // exact dependency orders its UNDEFINED->TRANSFER_DST->SHADER_READ transition
  // before the draw; this lease does not claim host-observed completion.
  imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  VkWriteDescriptorSet write{};
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = set;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &imageInfo;
  pool.Update(write);
  VulkanGuiTexturePendingBinding* rawBinding{};
  try
  {
    rawBinding = new VulkanGuiTexturePendingBinding(std::move(image), executionContext,
                                                    sourceIdentity, uploadGeneration,
                                                    dependency, pool, set, policy);
  }
  catch (...)
  {
    static_cast<void>(pool.Free(set));
    return reject(VulkanGuiTexturePendingBindingCreateFailure::BINDING_ALLOCATION_FAILED);
  }

  // shared_ptr(raw) deletes rawBinding if allocating its control block throws;
  // that destructor owns the descriptor, so do not free it again in the catch.
  try
  {
    std::shared_ptr<VulkanGuiTexturePendingBinding> binding(rawBinding);
    if (!binding->IsValid())
      return reject(VulkanGuiTexturePendingBindingCreateFailure::BINDING_INVALID);
    return binding;
  }
  catch (...)
  {
    if (failure)
      *failure = VulkanGuiTexturePendingBindingCreateFailure::BINDING_ALLOCATION_FAILED;
    return {};
  }
}
} // namespace KODI::RENDERING::VULKAN
