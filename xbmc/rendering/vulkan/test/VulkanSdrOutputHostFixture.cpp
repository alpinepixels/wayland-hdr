#include "VulkanSdrOutputHostFixture.h"

#include "rendering/vulkan/VulkanOffscreenTarget.h"
#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "rendering/vulkan/VulkanOwnedImage.h"
#include "rendering/vulkan/VulkanSdrOutputExecutor.h"

#include <thread>
#include <vector>

using namespace KODI::VIDEO;

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr unsigned MaxPolls = 2000;

bool Transition(VulkanOffscreenTarget& target, VkImageLayout layout)
{
  VulkanOffscreenTransaction transaction;
  if (target.BeginTransition(layout, transaction) != VulkanOffscreenTransitionStatus::SUCCESS)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = target.Poll(transaction);
    if (status == VulkanOffscreenPollStatus::COMPLETE)
      return true;
    if (status != VulkanOffscreenPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

std::unique_ptr<VulkanOffscreenTarget> MakeTarget(const VulkanDevice& device,
                                                  VulkanCommandPool& commandPool,
                                                  VulkanCompletionAuthority& completion,
                                                  VkExtent2D extent,
                                                  VkFormat format,
                                                  VkImageUsageFlags usage,
                                                  VkImageLayout initial)
{
  auto image = CreateVulkanOwnedImage(
      {}, device.PhysicalDevice(), device.Get(), {device.ExecutionContext(), format, extent, usage});
  if (!image.image)
    return {};
  auto target = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), commandPool,
                                                        completion, device.ExecutionContext());
  if (initial != VK_IMAGE_LAYOUT_UNDEFINED &&
      !Transition(*target, initial))
    return {};
  return target;
}

bool ClearSource(const VulkanDevice& device,
                 VulkanCommandPool& commandPool,
                 VulkanCompletionAuthority& completion,
                 VulkanOffscreenTarget& target)
{
  VulkanCommandRecording recording;
  if (commandPool.Begin(recording, device.ExecutionContext()) != VulkanCommandBeginStatus::SUCCESS)
    return false;
  const VkClearColorValue clear{{0.5F, 0.5F, 0.5F, 1.0F}};
  const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(recording.commandBuffer, target.Image()->Image(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
  if (commandPool.End(recording, device.ExecutionContext()) != VulkanCommandEndStatus::SUCCESS ||
      commandPool.Submit(recording, device.ExecutionContext(), completion) !=
          VulkanCommandSubmitStatus::SUCCESS)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = commandPool.Poll(recording, device.ExecutionContext());
    if (status == VulkanCommandPollStatus::COMPLETE)
      return true;
    if (status != VulkanCommandPollStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

bool Poll(VulkanSdrOutputExecutor& executor)
{
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    const auto status = executor.Reconcile();
    if (status == VulkanSdrOutputExecutorStatus::COMPLETE)
      return true;
    if (status != VulkanSdrOutputExecutorStatus::PENDING)
      return false;
    std::this_thread::yield();
  }
  return false;
}

VulkanOutputTransformContract Contract(const VulkanCompositionTargetView& source,
                                       uint64_t executionGeneration)
{
  VulkanOutputTransformContract result;
  result.inputTarget = source.identity;
  result.inputExecutionContext = source.identity.executionContext;
  result.inputExtent = source.extent;
  result.inputFormat = source.format;
  result.inputLayout = source.layout;
  result.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  result.inputReferenceWhiteIsSdr = true;
  result.inputPremultipliedAlpha = true;
  result.surfaceEncoding = OutputSurfaceEncoding::SDR;
  result.primaries = OutputColorPrimaries::BT709;
  result.transfer = OutputColorTransfer::SDR;
  result.range = OutputColorRange::FULL;
  result.channelDepth = 8;
  result.encoding = OutputEncoding::SDR_BT709;
  result.outputWidth = source.extent.width;
  result.outputHeight = source.extent.height;
  result.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  result.sdrReferenceWhiteNits = 203.0F;
  result.videoProvenance = KODI::VIDEO::VideoOutputContractGenerations{
      1, 1, 1, 1, 1, 1, 1, executionGeneration, 1, 1};
  return result;
}

} // namespace

std::unique_ptr<VulkanSdrOutputHostFixture> VulkanSdrOutputHostFixture::Create(
    const VulkanDevice& device,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VkExtent2D extent,
    uint64_t realizationGeneration,
    VkFormat outputFormat)
{
  if (extent.width == 0 || extent.height == 0 ||
      (outputFormat != VK_FORMAT_B8G8R8A8_UNORM &&
       outputFormat != VK_FORMAT_R8G8B8A8_UNORM))
    return {};
  auto fixture = std::unique_ptr<VulkanSdrOutputHostFixture>(
      new VulkanSdrOutputHostFixture(device, commandPool, completion, extent, outputFormat));
  return fixture->Build(realizationGeneration) ? std::move(fixture) : nullptr;
}

VulkanSdrOutputHostFixture::VulkanSdrOutputHostFixture(
    const VulkanDevice& device,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VkExtent2D extent,
    VkFormat outputFormat) noexcept
  : m_device(&device), m_commandPool(&commandPool), m_completion(&completion), m_extent(extent),
    m_outputFormat(outputFormat), m_nativeDevice(device.Get())
{
}

VulkanSdrOutputHostFixture::~VulkanSdrOutputHostFixture()
{
  if (m_publication.Current())
    static_cast<void>(m_publication.Retire());
  if (m_sampler)
    vkDestroySampler(m_nativeDevice, m_sampler, nullptr);
  if (m_descriptorPool)
    vkDestroyDescriptorPool(m_nativeDevice, m_descriptorPool, nullptr);
}

bool VulkanSdrOutputHostFixture::Build(uint64_t realizationGeneration)
{
  auto sourceTarget = MakeTarget(
      *m_device, *m_commandPool, *m_completion, m_extent, VulkanGuiWorkingTargetContract::FORMAT,
      VulkanGuiWorkingTargetContract::USAGE | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (!sourceTarget || !ClearSource(*m_device, *m_commandPool, *m_completion, *sourceTarget) ||
      !Transition(*sourceTarget, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      !Transition(*sourceTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
    return false;
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> sourceTargets;
  sourceTargets.emplace_back(std::move(sourceTarget));
  m_sourcePool = std::make_unique<VulkanCompositionTargetPool>(
      std::move(sourceTargets), *m_completion, m_device->ExecutionContext(), m_extent,
      VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  VulkanCompositionTargetLease sourceLease;
  if (m_sourcePool->Acquire(sourceLease) != VulkanCompositionTargetPoolStatus::ACQUIRED)
    return false;
  VulkanCompletionToken sourceToken;
  if (m_completion->IssueMarker(sourceToken) != VulkanCompletionIssueStatus::SUCCESS ||
      sourceLease.MarkPending(sourceToken) != VulkanCompositionTargetPoolStatus::PENDING)
    return false;
  for (unsigned i = 0; i != MaxPolls; ++i)
  {
    if (m_sourcePool->Poll() == VulkanCompositionTargetPoolStatus::COMPLETE)
      break;
    if (i + 1 == MaxPolls)
      return false;
    std::this_thread::yield();
  }
  const auto sourceView = sourceLease.View();

  auto outputTarget = MakeTarget(
      *m_device, *m_commandPool, *m_completion, m_extent, m_outputFormat,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      VK_IMAGE_LAYOUT_UNDEFINED);
  if (!outputTarget)
    return false;
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::move(outputTarget));
  m_outputPool = std::make_unique<VulkanOutputTargetPool>(
      std::move(outputTargets), *m_completion, m_device->ExecutionContext(), m_extent,
      m_outputFormat, 1);
  if (!m_outputPool->IsValid())
    return false;
  auto pipeline = CreateVulkanSdrOutputPipeline(*m_device, m_outputFormat);
  if (!pipeline.pipeline)
    return false;
  m_pipeline = std::move(pipeline.pipeline);

  VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
  VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      1, 1, &size};
  if (vkCreateDescriptorPool(m_nativeDevice, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS)
    return false;
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                       m_descriptorPool, 1, &pipeline.descriptorLayout};
  if (vkAllocateDescriptorSets(m_nativeDevice, &allocate, &m_descriptorSet) != VK_SUCCESS)
    return false;
  VkSamplerCreateInfo samplerInfo{};
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_NEAREST;
  samplerInfo.minFilter = VK_FILTER_NEAREST;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (vkCreateSampler(m_nativeDevice, &samplerInfo, nullptr, &m_sampler) != VK_SUCCESS)
    return false;
  VkDescriptorImageInfo image{m_sampler, sourceView.imageView,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_descriptorSet, 0,
                             0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image, nullptr,
                             nullptr};
  vkUpdateDescriptorSets(m_nativeDevice, 1, &write, 0, nullptr);

  m_transform = Contract(sourceView, m_device->ExecutionContext().contextGeneration);
  const auto oracle = EvaluateVulkanSdrOutputReference(m_transform, 0.5, 0, 0);
  if (!oracle.IsValid())
    return false;
  VulkanSdrOutputExecutor executor(*m_sourcePool, *m_outputPool, *m_commandPool, *m_completion,
                                   *m_pipeline, m_device->ExecutionContext());
  VulkanSdrOutputRequest request{
      std::move(sourceLease), sourceView,
      VulkanGuiWorkingTargetContract::SignalEnvelope(sourceView.identity.targetGeneration),
      m_transform, 1, realizationGeneration, m_descriptorSet, {}};
  if (executor.Execute(std::move(request)) != VulkanSdrOutputExecutorStatus::SUCCESS ||
      !Poll(executor))
    return false;
  auto completed = executor.TakeCompleted();
  if (!completed || !completed->IsValid() || completed->view.extent.width != m_extent.width ||
      completed->view.extent.height != m_extent.height ||
      !m_publication.Publish(std::move(*completed)))
    return false;
  m_valid = true;
  return true;
}
} // namespace KODI::RENDERING::VULKAN
