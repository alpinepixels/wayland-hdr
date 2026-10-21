#include "VulkanRuntimeGuiGraph.h"

#include "VulkanGuiPipelineSet.h"
#include "VulkanGuiWorkingTargetContract.h"
#include "utils/log.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
std::unique_ptr<VulkanOffscreenTarget> MakeTarget(const VulkanRuntimeGuiGraphInput& input,
                                                  VulkanCommandPool& commands,
                                                  VulkanCompletionAuthority& completion)
{
  const auto usage = VulkanGuiPixelProbeEnabled()
                         ? VulkanGuiWorkingTargetContract::PIXEL_PROBE_USAGE
                         : VulkanGuiWorkingTargetContract::USAGE;
  auto image = CreateVulkanOwnedImage(
      input.imageApi, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
      {input.foundation.Device().ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
       input.extent, usage});
  if (!image.image)
  {
    if (VulkanGuiPixelProbeEnabled())
      CLog::Log(LOGERROR,
                "VULKAN-GUI-PIXEL-PROBE phase=TARGET_CREATE status={} nativeResult={} "
                "extent={}x{} usage={}",
                static_cast<int>(image.status), static_cast<int>(image.nativeResult),
                input.extent.width, input.extent.height, static_cast<uint32_t>(usage));
    return nullptr;
  }
  return std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, input.foundation.Device().ExecutionContext(),
      input.offscreenApi);
}
} // namespace

VulkanRuntimeGuiGraph::VulkanRuntimeGuiGraph(
    VulkanRuntimeFoundation& foundation, std::unique_ptr<VulkanGuiSamplerBank> samplers,
    std::unique_ptr<VulkanGuiDescriptorPool> descriptors,
    std::unique_ptr<VulkanGuiTextureResolver> resolver,
    std::unique_ptr<VulkanGuiConsumer> consumer, std::unique_ptr<VulkanGuiTargetPool> targets,
    GraphicsExecutionContextIdentity identity) noexcept
  : m_foundation(&foundation),
    m_samplers(std::move(samplers)),
    m_descriptors(std::move(descriptors)),
    m_resolver(std::move(resolver)),
    m_consumer(std::move(consumer)),
    m_targets(std::move(targets)),
    m_frame(*m_consumer, *m_targets),
    m_identity(identity)
{
}

std::pair<VulkanRuntimeGuiGraphStatus, std::unique_ptr<VulkanRuntimeGuiGraph>>
VulkanRuntimeGuiGraph::Create(const VulkanRuntimeGuiGraphInput& input)
{
  if (input.extent.width == 0 || input.extent.height == 0 || input.targetGeneration == 0 ||
      input.poolGeneration == 0 || input.descriptorCapacity == 0 ||
      input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeGuiGraphStatus::INVALID_INPUT, nullptr};

  const auto identity = input.foundation.Device().ExecutionContext();
  auto samplers = std::make_unique<VulkanGuiSamplerBank>(input.foundation.Device().Get(), identity,
                                                          input.samplerApi);
  if (samplers->Initialize() != VulkanGuiSamplerBankStatus::SUCCESS)
    return {VulkanRuntimeGuiGraphStatus::SAMPLER_FAILED, nullptr};
  auto descriptors = std::make_unique<VulkanGuiDescriptorPool>(
      input.foundation.Device().Get(), identity, input.descriptorCapacity, input.descriptorApi);
  if (descriptors->Initialize() != VulkanGuiDescriptorPoolStatus::SUCCESS)
    return {VulkanRuntimeGuiGraphStatus::DESCRIPTOR_FAILED, nullptr};
  std::unique_ptr<VulkanGuiPipelineSet> pipelines;
  if (CreateProductionVulkanGuiPipelineSet(input.foundation.Device(), descriptors->Layout(),
                                            input.pipelineApi, pipelines) !=
      VulkanGuiPipelineSetStatus::SUCCESS)
    return {VulkanRuntimeGuiGraphStatus::PIPELINE_FAILED, nullptr};
  auto poolTarget = MakeTarget(input, input.foundation.Commands(), input.foundation.Completion());
  auto successorTarget = MakeTarget(input, input.foundation.Commands(), input.foundation.Completion());
  if (!poolTarget || !successorTarget)
    return {VulkanRuntimeGuiGraphStatus::TARGET_FAILED, nullptr};
  auto resolver = std::make_unique<VulkanGuiTextureResolver>(
      identity, input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
      input.foundation.Commands(), input.foundation.Completion(), *samplers, *descriptors,
      input.textureUploadApi);
  auto consumer = std::make_unique<VulkanGuiConsumer>(
      *resolver, nullptr, std::move(pipelines),
      input.foundation.Device().PhysicalDevice(), input.foundation.Device().Get(),
      input.foundation.Commands(), input.foundation.Completion(), identity,
      input.geometryApi, input.drawApi, &input.foundation.Retirement());
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
  targets.reserve(2);
  targets.emplace_back(std::move(poolTarget));
  targets.emplace_back(std::move(successorTarget));
  auto targetPool = std::make_unique<VulkanGuiTargetPool>(
      std::move(targets), input.foundation.Completion(), identity, input.extent,
      input.poolGeneration, &input.foundation.Retirement());
  return {VulkanRuntimeGuiGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeGuiGraph>(new VulkanRuntimeGuiGraph(
              input.foundation, std::move(samplers), std::move(descriptors), std::move(resolver),
              std::move(consumer), std::move(targetPool), identity))};
}

void VulkanRuntimeGuiGraph::PrepareForTerminalTeardown(
    VulkanTerminalDeviceTeardownDisposition disposition) noexcept
{
  if (disposition == VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN && m_resolver)
    m_resolver->AbandonForDeviceTeardown();
  m_frame.PrepareForTerminalTeardown();
  // These destructors can enqueue exact target/upload retirements. Keep the descriptor and sampler
  // owners alive until Foundation has resolved that deferred list under terminal authority.
  m_targets.reset();
  m_consumer.reset();
  m_resolver.reset();
}
} // namespace KODI::RENDERING::VULKAN
