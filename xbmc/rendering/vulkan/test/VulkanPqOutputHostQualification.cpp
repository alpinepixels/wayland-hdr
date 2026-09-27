#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanCompositionTargetPool.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanImageLayout.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanOutputNumericalPolicy.h"
#include "rendering/vulkan/VulkanRuntimePqOutputGraph.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include <wayland-client-core.h>
#include <vulkan/vulkan_wayland.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;

namespace
{
constexpr auto ExpectedDevice = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr VkExtent2D EXTENT{8, 4};
constexpr unsigned MAX_POLLS = 2000;

int Blocked(const char* stage, const char* reason)
{
  std::cerr << "VULKAN_PQ_INTERNAL_BLOCKED stage=" << stage << " reason=" << reason << '\n';
  return 1;
}

const char* TransitionStatusName(VulkanOffscreenTransitionStatus status)
{
  switch (status)
  {
    case VulkanOffscreenTransitionStatus::SUCCESS: return "SUCCESS";
    case VulkanOffscreenTransitionStatus::INVALID_TARGET: return "INVALID_TARGET";
    case VulkanOffscreenTransitionStatus::INVALID_EXECUTION_DOMAIN: return "INVALID_EXECUTION_DOMAIN";
    case VulkanOffscreenTransitionStatus::TRANSITION_NOT_SUPPORTED: return "TRANSITION_NOT_SUPPORTED";
    case VulkanOffscreenTransitionStatus::COMMAND_BEGIN_FAILED: return "COMMAND_BEGIN_FAILED";
    case VulkanOffscreenTransitionStatus::BARRIER_RECORDING_FAILED: return "BARRIER_RECORDING_FAILED";
    case VulkanOffscreenTransitionStatus::COMMAND_END_FAILED: return "COMMAND_END_FAILED";
    case VulkanOffscreenTransitionStatus::SUBMISSION_FAILED: return "SUBMISSION_FAILED";
  }
  return "UNKNOWN";
}

const char* OffscreenPollStatusName(VulkanOffscreenPollStatus status)
{
  switch (status)
  {
    case VulkanOffscreenPollStatus::PENDING: return "PENDING";
    case VulkanOffscreenPollStatus::COMPLETE: return "COMPLETE";
    case VulkanOffscreenPollStatus::INVALID_TRANSACTION: return "INVALID_TRANSACTION";
    case VulkanOffscreenPollStatus::WRONG_EXECUTION_DOMAIN: return "WRONG_EXECUTION_DOMAIN";
    case VulkanOffscreenPollStatus::CONTAINED: return "CONTAINED";
  }
  return "UNKNOWN";
}

VulkanOffscreenPollStatus PollTransition(VulkanOffscreenTarget& target,
                                         const VulkanOffscreenTransaction& transaction,
                                         unsigned& polls)
{
  for (unsigned i = 0; i != MAX_POLLS; ++i)
  {
    const auto status = target.Poll(transaction);
    ++polls;
    if (status == VulkanOffscreenPollStatus::COMPLETE)
      return status;
    if (status != VulkanOffscreenPollStatus::PENDING)
      return status;
    std::this_thread::yield();
  }
  return VulkanOffscreenPollStatus::PENDING;
}

const char* CommandBeginStatusName(VulkanCommandBeginStatus status)
{
  switch (status)
  {
    case VulkanCommandBeginStatus::SUCCESS: return "SUCCESS";
    case VulkanCommandBeginStatus::INVALID_EXECUTION_DOMAIN: return "INVALID_EXECUTION_DOMAIN";
    case VulkanCommandBeginStatus::NOT_INITIALIZED: return "NOT_INITIALIZED";
    case VulkanCommandBeginStatus::CAPACITY_EXHAUSTED: return "CAPACITY_EXHAUSTED";
    case VulkanCommandBeginStatus::RESET_FAILED: return "RESET_FAILED";
    case VulkanCommandBeginStatus::BEGIN_FAILED: return "BEGIN_FAILED";
  }
  return "UNKNOWN";
}

const char* CommandEndStatusName(VulkanCommandEndStatus status)
{
  switch (status)
  {
    case VulkanCommandEndStatus::SUCCESS: return "SUCCESS";
    case VulkanCommandEndStatus::INVALID_RECORDING: return "INVALID_RECORDING";
    case VulkanCommandEndStatus::END_FAILED: return "END_FAILED";
  }
  return "UNKNOWN";
}

const char* CommandSubmitStatusName(VulkanCommandSubmitStatus status)
{
  switch (status)
  {
    case VulkanCommandSubmitStatus::SUCCESS: return "SUCCESS";
    case VulkanCommandSubmitStatus::INVALID_EXECUTION_DOMAIN: return "INVALID_EXECUTION_DOMAIN";
    case VulkanCommandSubmitStatus::INVALID_COMMAND: return "INVALID_COMMAND";
    case VulkanCommandSubmitStatus::QUEUE_NOT_REGISTERED: return "QUEUE_NOT_REGISTERED";
    case VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED: return "QUEUE_SUBMIT_FAILED";
    case VulkanCommandSubmitStatus::DEVICE_LOST: return "DEVICE_LOST";
    case VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED: return "COMPLETION_MARKER_FAILED";
  }
  return "UNKNOWN";
}

const char* CommandPollStatusName(VulkanCommandPollStatus status)
{
  switch (status)
  {
    case VulkanCommandPollStatus::PENDING: return "PENDING";
    case VulkanCommandPollStatus::COMPLETE: return "COMPLETE";
    case VulkanCommandPollStatus::INVALID_COMMAND: return "INVALID_COMMAND";
    case VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE: return "COMPLETION_EVIDENCE_UNAVAILABLE";
    case VulkanCommandPollStatus::DEVICE_LOST: return "DEVICE_LOST";
    case VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN: return "WRONG_EXECUTION_DOMAIN";
    case VulkanCommandPollStatus::QUERY_FAILED: return "QUERY_FAILED";
    case VulkanCommandPollStatus::WAIT_FAILED: return "WAIT_FAILED";
  }
  return "UNKNOWN";
}

VulkanCommandPollStatus PollCommand(VulkanCommandPool& commands,
                                    VulkanCommandRecording& recording,
                                    const GraphicsExecutionContextIdentity& identity,
                                    unsigned& polls)
{
  for (unsigned i = 0; i != MAX_POLLS; ++i)
  {
    const auto status = commands.Poll(recording, identity);
    ++polls;
    if (status == VulkanCommandPollStatus::COMPLETE)
      return status;
    if (status != VulkanCommandPollStatus::PENDING)
      return status;
    std::this_thread::yield();
  }
  return VulkanCommandPollStatus::PENDING;
}

const char* ClearSource(VulkanDevice& device,
                        VulkanCommandPool& commands,
                        VulkanCompletionAuthority& completion,
                        VulkanOffscreenTarget& target,
                        const VkClearColorValue& value)
{
  VulkanOffscreenTransaction transaction;
  VulkanImageLayoutBarrierIntent intent{};
  const bool initialIntent = GetVulkanImageLayoutBarrierIntent(
      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, intent);
  std::cerr << "VULKAN_PQ_WORKING_TARGET barrier=initial defined=" << initialIntent
            << " oldLayout=UNDEFINED newLayout=TRANSFER_DST_OPTIMAL srcStage=" << intent.srcStage
            << " dstStage=" << intent.dstStage << " srcAccess=" << intent.srcAccess
            << " dstAccess=" << intent.dstAccess << " aspect=COLOR srcQueueFamily=IGNORED"
               " dstQueueFamily=IGNORED\n";
  auto transition = target.BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, transaction);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=initial_transition result="
            << TransitionStatusName(transition) << " oldLayout=" << VK_IMAGE_LAYOUT_UNDEFINED
            << " newLayout=" << VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL << '\n';
  if (transition != VulkanOffscreenTransitionStatus::SUCCESS)
    return "working_target_initial_transition";
  unsigned polls{};
  auto poll = PollTransition(target, transaction, polls);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=initial_transition_completion result="
            << OffscreenPollStatusName(poll) << " polls=" << polls << '\n';
  if (poll != VulkanOffscreenPollStatus::COMPLETE)
    return "working_target_initial_transition_completion";

  VulkanCommandRecording recording;
  const auto identity = device.ExecutionContext();
  const auto begin = commands.Begin(recording, identity);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=clear_command_begin result="
            << CommandBeginStatusName(begin) << '\n';
  if (begin != VulkanCommandBeginStatus::SUCCESS)
    return "working_target_clear_command_begin";
  const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdClearColorImage(recording.commandBuffer, target.Image()->Image(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=clear_recorded api=vkCmdClearColorImage "
               "result=void layout="
            << VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL << " format=" << target.Image()->Format()
            << " usage=" << target.Image()->Usage() << " extent=" << target.Image()->Extent().width
            << 'x' << target.Image()->Extent().height << " rgba=" << value.float32[0] << ','
            << value.float32[1] << ',' << value.float32[2] << ',' << value.float32[3] << '\n';
  const auto end = commands.End(recording, identity);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=clear_command_end result="
            << CommandEndStatusName(end) << '\n';
  if (end != VulkanCommandEndStatus::SUCCESS)
    return "working_target_clear_command_end";
  const auto submit = commands.Submit(recording, identity, completion);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=clear_submission result="
            << CommandSubmitStatusName(submit) << " vkResult=" << commands.LastSubmitResult() << '\n';
  if (submit != VulkanCommandSubmitStatus::SUCCESS)
    return "working_target_clear_submission";
  polls = 0;
  const auto commandPoll = PollCommand(commands, recording, identity, polls);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=clear_completion result="
            << CommandPollStatusName(commandPoll) << " polls=" << polls << '\n';
  if (commandPoll != VulkanCommandPollStatus::COMPLETE)
    return "working_target_clear_completion";

  intent = {};
  const bool consumerIntent = GetVulkanImageLayoutBarrierIntent(
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, intent);
  std::cerr << "VULKAN_PQ_WORKING_TARGET barrier=consumer_layout defined=" << consumerIntent
            << " oldLayout=TRANSFER_DST_OPTIMAL newLayout=COLOR_ATTACHMENT_OPTIMAL"
               " srcStage="
            << intent.srcStage << " dstStage=" << intent.dstStage << " srcAccess="
            << intent.srcAccess << " dstAccess=" << intent.dstAccess
            << " aspect=COLOR srcQueueFamily=IGNORED dstQueueFamily=IGNORED\n";
  transition = target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transaction);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=consumer_layout_transition result="
            << TransitionStatusName(transition)
            << " oldLayout=" << VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
            << " newLayout=" << VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL << '\n';
  if (transition != VulkanOffscreenTransitionStatus::SUCCESS)
    return "working_target_consumer_layout_transition";
  polls = 0;
  poll = PollTransition(target, transaction, polls);
  std::cerr << "VULKAN_PQ_WORKING_TARGET step=consumer_layout_completion result="
            << OffscreenPollStatusName(poll) << " polls=" << polls << '\n';
  if (poll != VulkanOffscreenPollStatus::COMPLETE)
    return "working_target_consumer_layout_completion";
  return nullptr;
}

bool ReadPackedTarget(VulkanDevice& device,
                      VulkanCommandPool& commands,
                      VulkanCompletionAuthority& completion,
                      const VulkanOutputTargetView& view,
                      uint32_t& word)
{
  VkBuffer buffer{};
  VkDeviceMemory memory{};
  const VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0,
                                     sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
  if (vkCreateBuffer(device.Get(), &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements{};
  vkGetBufferMemoryRequirements(device.Get(), buffer, &requirements);
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  vkGetPhysicalDeviceMemoryProperties(device.PhysicalDevice(), &memoryProperties);
  uint32_t memoryType = UINT32_MAX;
  for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
  {
    if ((requirements.memoryTypeBits & (1U << i)) != 0 &&
        (memoryProperties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0)
    {
      memoryType = i;
      break;
    }
  }
  if (memoryType == UINT32_MAX)
  {
    vkDestroyBuffer(device.Get(), buffer, nullptr);
    return false;
  }
  const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                                        requirements.size, memoryType};
  if (vkAllocateMemory(device.Get(), &allocation, nullptr, &memory) != VK_SUCCESS ||
      vkBindBufferMemory(device.Get(), buffer, memory, 0) != VK_SUCCESS)
  {
    if (memory != VK_NULL_HANDLE)
      vkFreeMemory(device.Get(), memory, nullptr);
    vkDestroyBuffer(device.Get(), buffer, nullptr);
    return false;
  }

  const auto identity = device.ExecutionContext();
  VulkanCommandRecording recording;
  bool ok = commands.Begin(recording, identity) == VulkanCommandBeginStatus::SUCCESS;
  if (ok)
  {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = view.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
                                 {1, 1, 1}};
    vkCmdCopyImageToBuffer(recording.commandBuffer, view.image,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
    ok = commands.End(recording, identity) == VulkanCommandEndStatus::SUCCESS;
  }
  if (ok)
    ok = commands.Submit(recording, identity, completion) ==
         VulkanCommandSubmitStatus::SUCCESS;
  if (ok)
  {
    unsigned polls{};
    ok = PollCommand(commands, recording, identity, polls) == VulkanCommandPollStatus::COMPLETE;
  }
  void* mapped{};
  if (ok)
    ok = vkMapMemory(device.Get(), memory, 0, allocation.allocationSize, 0, &mapped) == VK_SUCCESS;
  if (ok && (memoryProperties.memoryTypes[memoryType].propertyFlags &
             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
  {
    const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0,
                                    VK_WHOLE_SIZE};
    ok = vkInvalidateMappedMemoryRanges(device.Get(), 1, &range) == VK_SUCCESS;
  }
  if (ok)
    word = *static_cast<const uint32_t*>(mapped);
  if (mapped)
    vkUnmapMemory(device.Get(), memory);
  vkFreeMemory(device.Get(), memory, nullptr);
  vkDestroyBuffer(device.Get(), buffer, nullptr);
  return ok;
}

VulkanOutputTransformContract Contract(const VulkanCompositionTargetView& source)
{
  VulkanOutputTransformContract result;
  result.inputTarget = source.identity;
  result.inputExecutionContext = source.identity.executionContext;
  result.inputExtent = source.extent;
  result.inputFormat = source.format;
  result.inputLayout = source.layout;
  result.inputMode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
  result.inputReferenceWhiteIsSdr = true;
  result.inputPremultipliedAlpha = true;
  result.surfaceEncoding = OutputSurfaceEncoding::PQ;
  result.primaries = OutputColorPrimaries::BT2020;
  result.transfer = OutputColorTransfer::PQ;
  result.range = OutputColorRange::FULL;
  result.channelDepth = 10;
  result.encoding = OutputEncoding::PQ_BT2020;
  result.outputWidth = source.extent.width;
  result.outputHeight = source.extent.height;
  result.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  result.sdrReferenceWhiteNits = 203.0F;
  return result;
}
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return Blocked("wayland_device_domain", "display_unavailable");
  const auto api = SystemVulkanNativeApi();
  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  api.enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2,
                                  vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice,
                                  vkDestroyDevice,
                                  vkGetDeviceQueue};
  auto backend = CreateVulkanBackendFoundation(api, ExpectedDevice);
  if (!backend.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("backend", "canonical_device");
  }
  const auto& selected = *backend.deviceSelection.selected;
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, display,
      {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, backend.instance->Get());
  if (!deviceResult.device)
  {
    wl_display_disconnect(display);
    return Blocked("backend", "device_creation");
  }
  auto device = std::move(deviceResult.device);
  const auto identity = device->ExecutionContext();
  VulkanCompletionAuthority completion(device->Get(), device->QueueAuthority(), identity,
                                       {device->GraphicsFamily(), 0},
                                       device->TimelineSemaphoreMaxValueDifference());
  VulkanCommandPool commands(device->Get(), device->QueueAuthority(), identity,
                             {device->GraphicsFamily(), 0}, 16);
  if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS ||
      commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("backend", "submission_objects");
  }

  auto image = CreateVulkanOwnedImage(
      {}, device->PhysicalDevice(), device->Get(),
      {identity, VulkanGuiWorkingTargetContract::FORMAT, EXTENT,
       VulkanGuiWorkingTargetContract::USAGE | VK_IMAGE_USAGE_TRANSFER_DST_BIT});
  if (!image.image)
  {
    wl_display_disconnect(display);
    return Blocked("working_target", "image_creation");
  }
  VkFormatProperties formatProperties{};
  vkGetPhysicalDeviceFormatProperties(device->PhysicalDevice(), VulkanGuiWorkingTargetContract::FORMAT,
                                      &formatProperties);
  uint32_t queueFamilyCount{};
  vkGetPhysicalDeviceQueueFamilyProperties(device->PhysicalDevice(), &queueFamilyCount, nullptr);
  std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
  vkGetPhysicalDeviceQueueFamilyProperties(device->PhysicalDevice(), &queueFamilyCount,
                                           queueFamilies.data());
  const auto graphicsFamily = device->GraphicsFamily();
  const auto presentFamily = device->PresentFamily();
  const VkQueueFlags graphicsQueueFlags = graphicsFamily < queueFamilies.size()
                                              ? queueFamilies[graphicsFamily].queueFlags
                                              : 0;
  std::cerr << "VULKAN_PQ_WORKING_TARGET image_created format="
            << static_cast<int>(image.image->Format()) << " extent=" << image.image->Extent().width
            << 'x' << image.image->Extent().height << " usage=" << image.image->Usage()
            << " imageType=2D tiling=OPTIMAL samples=1 sharing=EXCLUSIVE initialLayout=UNDEFINED"
            << " formatFeatures=" << formatProperties.optimalTilingFeatures
            << " requiredFeatures=" << VulkanGuiWorkingTargetContract::REQUIRED_FORMAT_FEATURES
            << " sampledFeature="
            << ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0)
            << " colorAttachmentFeature="
            << ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0)
            << " colorBlendFeature="
            << ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0)
            << " transferDstFeature="
            << ((formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT) != 0)
            << " queueFamily=" << graphicsFamily << " queueFlags=" << graphicsQueueFlags
            << " presentFamily=" << presentFamily
            << " sameGraphicsPresentFamily=" << (graphicsFamily == presentFamily)
            << " workingQueue=graphics pqExecutionQueue=graphics\n";
  auto sourceTarget = std::make_unique<VulkanOffscreenTarget>(
      std::move(image.image), commands, completion, identity);
  const VkClearColorValue sourceColor{{1.0F, 1000.0F / 203.0F, 4000.0F / 203.0F, 1.0F}};
  if (const char* failure = ClearSource(*device, commands, completion, *sourceTarget, sourceColor))
  {
    wl_display_disconnect(display);
    return Blocked(failure, "see_working_target_step_diagnostic");
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> sourceTargets;
  sourceTargets.emplace_back(std::move(sourceTarget));
  VulkanCompositionTargetPool sourcePool(std::move(sourceTargets), completion, identity,
                                         EXTENT, VulkanCompositionWorkingMode::HDR_LINEAR_BT2020,
                                         101);
  VulkanCompositionTargetLease sourceLease;
  if (sourcePool.Acquire(sourceLease) != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    wl_display_disconnect(display);
    return Blocked("working_target", "lease_acquisition");
  }
  VulkanCompletionToken sourceToken;
  if (completion.IssueMarker(sourceToken) != VulkanCompletionIssueStatus::SUCCESS ||
      sourceLease.MarkPending(sourceToken) != VulkanCompositionTargetPoolStatus::PENDING)
  {
    wl_display_disconnect(display);
    return Blocked("working_target", "completion_marker");
  }
  bool sourceReady = false;
  for (unsigned i = 0; i != MAX_POLLS; ++i)
  {
    const auto status = sourcePool.Poll();
    if (status == VulkanCompositionTargetPoolStatus::COMPLETE)
    {
      sourceReady = true;
      break;
    }
    if (status != VulkanCompositionTargetPoolStatus::PENDING)
      break;
    std::this_thread::yield();
  }
  if (!sourceReady)
  {
    wl_display_disconnect(display);
    return Blocked("working_target", "completion_not_observed");
  }
  const auto sourceView = sourceLease.View();

  const auto candidate = KODI::VIDEO::AllocateOutputOwnerInstanceIdentity();
  if (!candidate)
  {
    wl_display_disconnect(display);
    return Blocked("pq_graph", "candidate_identity_exhausted");
  }
  VulkanRuntimePqOutputGraphInput graphInput{
      *device, commands, completion, sourcePool, *candidate, 1, EXTENT,
      VK_FORMAT_A2B10G10R10_UNORM_PACK32, 202};
  auto [graphStatus, graph] = VulkanRuntimePqOutputGraph::Create(graphInput);
  if (graphStatus != VulkanRuntimePqOutputGraphStatus::SUCCESS || !graph)
  {
    wl_display_disconnect(display);
    return Blocked("pq_graph", "pipeline_or_packed_target");
  }
  auto descriptor = graph->CreateDescriptor(sourceView);
  if (!descriptor)
  {
    wl_display_disconnect(display);
    return Blocked("pq_graph", "source_descriptor");
  }

  constexpr GuiCompositionColorDomain domain{
      GuiColorModel::RGB, GuiColorPrimaries::BT2020, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto envelope = LinearSignalEnvelope::Proven(
      domain, 0.0F, 4000.0F / 203.0F, 203.0F,
      LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION, sourceView.identity.targetGeneration);
  VulkanPqOutputRequest request{std::move(sourceLease), sourceView, envelope, Contract(sourceView),
                                303, descriptor->Binding()};
  const auto execute = graph->Executor().Execute(std::move(request));
  if (execute != VulkanPqOutputExecutorStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("pq_execute", "executor_rejected");
  }
  VulkanPqOutputExecutorStatus reconcile = VulkanPqOutputExecutorStatus::PENDING;
  for (unsigned i = 0; i != MAX_POLLS; ++i)
  {
    reconcile = graph->Executor().Reconcile();
    if (reconcile != VulkanPqOutputExecutorStatus::PENDING)
      break;
    std::this_thread::yield();
  }
  if (reconcile != VulkanPqOutputExecutorStatus::COMPLETE)
  {
    wl_display_disconnect(display);
    return Blocked("pq_completion", "executor_not_complete");
  }
  auto completed = graph->Executor().TakeCompleted();
  if (!completed || !completed->IsValid())
  {
    wl_display_disconnect(display);
    return Blocked("pq_output", "completed_type_invalid");
  }
  uint32_t packed{};
  const bool readback = ReadPackedTarget(*device, commands, completion, completed->view, packed);
  const uint32_t r = packed & 0x3ffU;
  const uint32_t g = (packed >> 10U) & 0x3ffU;
  const uint32_t b = (packed >> 20U) & 0x3ffU;
  const uint32_t a = (packed >> 30U) & 0x3U;
  const auto expected = EvaluateVulkanOutputRgbTransferReference(
      Contract(sourceView), {1.0F, 1000.0F / 203.0F, 4000.0F / 203.0F});
  const auto quantize = [](float value) { return static_cast<uint32_t>(std::lround(value * 1023.0F)); };
  const bool pixelsMatch = readback && expected.IsValid() && a == 3U &&
                           std::abs(static_cast<int>(r) - static_cast<int>(quantize(expected.rgb[0]))) <= 1 &&
                           std::abs(static_cast<int>(g) - static_cast<int>(quantize(expected.rgb[1]))) <= 1 &&
                           std::abs(static_cast<int>(b) - static_cast<int>(quantize(expected.rgb[2]))) <= 1;
  const auto view = completed->view;
  const bool retired = completed->lease.RetireComplete() == VulkanOutputTargetPoolStatus::RETIRED;
  std::cout << "VULKAN_PQ_INTERNAL_" << (pixelsMatch && retired ? "PASS" : "FAIL")
            << " source=HDR_LINEAR_BT2020 workingUnitNits=203 output=PQ_BT2020"
               " format=A2B10G10R10_UNORM_PACK32 alpha=OPAQUE dither=NONE"
               " swapchain=NO presentation=NO readback="
            << (readback ? "yes" : "no") << " r=" << r << " g=" << g << " b=" << b
            << " a=" << a << " retired=" << (retired ? "yes" : "no") << '\n';
  static_cast<void>(view);
  completed.reset();
  descriptor.reset();
  graph.reset();
  sourceLease = {};
  static_cast<void>(sourcePool);
  wl_display_disconnect(display);
  return pixelsMatch && retired ? 0 : 1;
}
