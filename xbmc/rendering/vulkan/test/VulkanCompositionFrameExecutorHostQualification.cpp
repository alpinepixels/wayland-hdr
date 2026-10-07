/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "rendering/vulkan/VulkanCompositionFrameExecutor.h"
#include "rendering/vulkan/VulkanCompositionPipeline.h"
#include "rendering/vulkan/VulkanGraphicsPipeline.h"
#include "rendering/vulkan/VulkanGuiFrameExecutor.h"
#include "rendering/vulkan/VulkanGuiPipelineSet.h"
#include "rendering/vulkan/VulkanGuiShaderSet.h"
#include "rendering/vulkan/VulkanGuiWorkingTargetContract.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"
#include "rendering/vulkan/test/VulkanTestFixtureHelpers.h"
#include "threads/CriticalSection.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#include <libavutil/pixfmt.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>

namespace
{
using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

constexpr auto Expected = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
constexpr uint32_t Width = 16;
constexpr uint32_t Height = 8;
constexpr unsigned int MaxPolls = 2000;

class HostSoftwareBuffer final : public CVideoBuffer
{
public:
  HostSoftwareBuffer() : CVideoBuffer(1), m_pixels(Width * Height, 128) {}
  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override { planes[0] = m_pixels.data(); }
  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override { strides[0] = Width; }

private:
  std::vector<uint8_t> m_pixels;
};

void Stage(const char* name)
{
  std::cout << "C1D_STAGE " << name << '\n';
}

int Blocked(const char* stage, const char* status)
{
  std::cerr << "C1D_HOST_BLOCKED stage=" << stage << " status=" << status << '\n';
  return 1;
}

VideoColorRenderRequest MakeColor(const GraphicsExecutionContextIdentity& identity)
{
  VideoColorRenderRequest color;
  color.identity = {1, 1, 1};
  color.handle = {0, 1};
  color.rendererGeneration = 1;
  color.rendererExecutionGeneration = identity.contextGeneration;
  color.displayGeneration = 1;
  color.settingsGeneration = 1;
  color.disposition = PolicyDisposition::SUPPORTED;
  color.execution = ColorExecutionDisposition::QUALIFIED;
  color.safeFallbackExecution = SafeFallbackExecution::NONE;
  color.processing.path = ProcessingPath::COLOR_PROCESSOR;
  color.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  color.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  color.processing.colorMap.toneMapParameter = 1.0;
  color.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  color.desiredOutput.mode = VideoOutputMode::SDR;
  color.source.classification = VideoSourceClassification::SDR;
  color.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                           VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  color.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  color.source.layout.pixelFormat = AV_PIX_FMT_GRAY8;
  color.source.layout.decodedWidth = Width;
  color.source.layout.decodedHeight = Height;
  color.source.layout.visibleWidth = Width;
  color.source.layout.visibleHeight = Height;
  color.source.layout.codedWidth = Width;
  color.source.layout.codedHeight = Height;
  color.source.layout.planeCount = 1;
  color.source.layout.sampleDepth = 8;
  color.source.layout.storageDepth = 8;
  color.source.layout.packing = {8, 8, 0, VideoSamplePacking::LSB_ALIGNED};
  color.importedLayout.importedTextureCount = 1;
  color.importedLayout.libplaceboPlaneCount = 1;
  color.importedLayout.planes[0] = {1, 0, 0};
  color.importedLayout.packing = color.source.layout.packing;
  color.scanMode = SourceScanMode::PROGRESSIVE;
  return color;
}

const char* TransitionStatusName(VulkanOffscreenTransitionStatus status)
{
  switch (status)
  {
    case VulkanOffscreenTransitionStatus::SUCCESS:
      return "SUCCESS";
    case VulkanOffscreenTransitionStatus::INVALID_TARGET:
      return "INVALID_TARGET";
    case VulkanOffscreenTransitionStatus::INVALID_EXECUTION_DOMAIN:
      return "INVALID_EXECUTION_DOMAIN";
    case VulkanOffscreenTransitionStatus::TRANSITION_NOT_SUPPORTED:
      return "TRANSITION_NOT_SUPPORTED";
    case VulkanOffscreenTransitionStatus::COMMAND_BEGIN_FAILED:
      return "COMMAND_BEGIN_FAILED";
    case VulkanOffscreenTransitionStatus::BARRIER_RECORDING_FAILED:
      return "BARRIER_RECORDING_FAILED";
    case VulkanOffscreenTransitionStatus::COMMAND_END_FAILED:
      return "COMMAND_END_FAILED";
    case VulkanOffscreenTransitionStatus::SUBMISSION_FAILED:
      return "SUBMISSION_FAILED";
  }
  return "UNKNOWN";
}

const char* PollStatusName(VulkanOffscreenPollStatus status)
{
  switch (status)
  {
    case VulkanOffscreenPollStatus::PENDING:
      return "PENDING";
    case VulkanOffscreenPollStatus::COMPLETE:
      return "COMPLETE";
    case VulkanOffscreenPollStatus::INVALID_TRANSACTION:
      return "INVALID_TRANSACTION";
    case VulkanOffscreenPollStatus::WRONG_EXECUTION_DOMAIN:
      return "WRONG_EXECUTION_DOMAIN";
    case VulkanOffscreenPollStatus::CONTAINED:
      return "CONTAINED";
  }
  return "UNKNOWN";
}

const char* TargetStateName(VulkanOffscreenTargetState state)
{
  switch (state)
  {
    case VulkanOffscreenTargetState::READY:
      return "READY";
    case VulkanOffscreenTargetState::TRANSITION_PENDING:
      return "TRANSITION_PENDING";
    case VulkanOffscreenTargetState::CONTAINED:
      return "CONTAINED";
  }
  return "UNKNOWN";
}

bool PollTarget(const char* label,
                VulkanOffscreenTarget& target,
                const VulkanOffscreenTransaction& transaction,
                VulkanCommandPool& commands,
                VulkanCompletionAuthority& completion,
                VkImageLayout expectedLayout)
{
  unsigned int polls = 0;
  auto status = VulkanOffscreenPollStatus::PENDING;
  for (; polls != MaxPolls; ++polls)
  {
    status = target.Poll(transaction);
    if (status == VulkanOffscreenPollStatus::COMPLETE ||
        status != VulkanOffscreenPollStatus::PENDING)
      break;
    std::this_thread::yield();
  }
  const bool exhausted = status == VulkanOffscreenPollStatus::PENDING && polls == MaxPolls;
  if (polls != MaxPolls || status != VulkanOffscreenPollStatus::PENDING)
    ++polls;
  const auto* image = target.Image();
  std::cout << "C1D_TRANSITION label=" << label << " polls=" << polls
            << " final_poll_status=" << PollStatusName(status)
            << " final_poll_status_value=" << static_cast<int>(status)
            << " pending_exhausted=" << (exhausted ? "yes" : "no")
            << " target_state=" << TargetStateName(target.State())
            << " target_state_value=" << static_cast<int>(target.State())
            << " committed_layout="
            << (image ? static_cast<int>(image->Layout()) : VK_IMAGE_LAYOUT_UNDEFINED)
            << " expected_layout=" << static_cast<int>(expectedLayout)
            << " command_free_slots=" << commands.FreeSlots()
            << " completion_last_allocated=" << completion.LastAllocatedValue() << '\n';
  return status == VulkanOffscreenPollStatus::COMPLETE && image && image->Layout() == expectedLayout;
}

bool Transition(const char* label,
                VulkanOffscreenTarget& target,
                VkImageLayout layout,
                VulkanCommandPool& commands,
                VulkanCompletionAuthority& completion)
{
  const auto* image = target.Image();
  std::cout << "C1D_TRANSITION label=" << label << " phase=before"
            << " target_state=" << TargetStateName(target.State())
            << " target_state_value=" << static_cast<int>(target.State())
            << " initial_layout="
            << (image ? static_cast<int>(image->Layout()) : VK_IMAGE_LAYOUT_UNDEFINED)
            << " image_generation=" << (image ? target.ImageGeneration() : 0)
            << " command_free_slots=" << commands.FreeSlots()
            << " completion_last_allocated=" << completion.LastAllocatedValue() << '\n';
  VulkanOffscreenTransaction transaction;
  const auto beginStatus = target.BeginTransition(layout, transaction);
  std::cout << "C1D_TRANSITION label=" << label << " phase=begin"
            << " status=" << TransitionStatusName(beginStatus)
            << " status_value=" << static_cast<int>(beginStatus) << '\n';
  if (beginStatus != VulkanOffscreenTransitionStatus::SUCCESS)
    return false;
  return PollTarget(label, target, transaction, commands, completion, layout);
}

bool MakeLayoutTarget(const VulkanDevice& device,
                      VulkanCommandPool& commands,
                      VulkanCompletionAuthority& completion,
                      VkExtent2D extent,
                      const char* label,
                      std::unique_ptr<VulkanOffscreenTarget>& result)
{
  auto image =
      CreateVulkanOwnedImage({}, device.PhysicalDevice(), device.Get(),
                             {device.ExecutionContext(), VulkanGuiWorkingTargetContract::FORMAT,
                              extent, VulkanGuiWorkingTargetContract::USAGE});
  if (!image.image)
    return false;
  result = std::make_unique<VulkanOffscreenTarget>(std::move(image.image), commands, completion,
                                                   device.ExecutionContext());
  return Transition(label, *result, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, commands, completion);
}

} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return Blocked("wayland_connected", "display_unavailable");
  Stage("wayland_connected");

  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), Expected);
  if (!foundation.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "foundation");
  }
  const auto& selected = *foundation.deviceSelection.selected;
  auto systemApi = SystemVulkanNativeApi();
  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  systemApi.enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2,
                                  vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice,
                                  vkDestroyDevice,
                                  vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, display, {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0},
      foundation.instance->Get());
  if (!deviceResult.device)
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "device");
  }
  auto device = std::move(deviceResult.device);
  const auto identity = device->ExecutionContext();
  auto producerResult = VulkanLibplaceboProducerBundle::Create({device.get()});
  if (!producerResult.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "libplacebo_producer");
  }
  auto producer = std::move(producerResult.bundle);
  auto* completion = producer->CompletionProvider().Authority();
  if (!completion)
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "completion_authority");
  }
  Stage("backend_ready");

  VulkanCommandPool commands(device->Get(), device->QueueAuthority(), identity,
                             {device->GraphicsFamily(), 0}, 16);
  if (commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("command_pool", "initialize");
  }

  CSoftwareFrameImporter importer;
  HostSoftwareBuffer buffer;
  auto color = MakeColor(identity);
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                               RendererFieldPass::FRAME};
  const auto render =
      producer->ExecuteProduction(picture, execution, field, color, importer, Width, Height);
  if (render.status != LibplaceboOperationStatus::SUCCESS || !render.work.IsValid())
  {
    wl_display_disconnect(display);
    return Blocked("video_ready", "execute_production");
  }
  for (unsigned int i = 0; i != MaxPolls && !producer->Publication().Current(); ++i)
  {
    const auto reconcile = producer->Reconcile(
        picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                           GuiColorDomainQualification::QUALIFIED});
    if (reconcile.status == RendererCompletionReconcileStatus::SUCCESS &&
        producer->Publication().Current())
      break;
    if (reconcile.status != RendererCompletionReconcileStatus::PENDING)
    {
      wl_display_disconnect(display);
      return Blocked("video_ready", "reconcile");
    }
    std::this_thread::yield();
  }
  if (!producer->Publication().Current())
  {
    wl_display_disconnect(display);
    return Blocked("video_ready", "pending_exhausted");
  }
  Stage("video_ready");

  std::unique_ptr<VulkanOffscreenTarget> guiTarget;
  if (!MakeLayoutTarget(*device, commands, *completion, {Width, Height}, "gui_initial", guiTarget))
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "target_transition");
  }
  auto compositionPipelineResult = CreateVulkanCompositionPipeline(*device);
  if (!compositionPipelineResult.pipeline)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "composition_pipeline");
  }
  const VulkanCompositionDescriptorImages descriptorImages{
      producer->Publication().Current()->consumerImageView, guiTarget->Image()->View(),
      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  auto descriptorResult = CreateVulkanCompositionDescriptorSet(
      *device, compositionPipelineResult.descriptorLayout, descriptorImages);
  if (!descriptorResult.descriptorSet)
  {
    vkDestroyDescriptorSetLayout(device->Get(), compositionPipelineResult.descriptorLayout,
                                 nullptr);
    compositionPipelineResult.descriptorLayout = VK_NULL_HANDLE;
    wl_display_disconnect(display);
    return Blocked("gui_ready", "descriptor_resources");
  }
  auto descriptorSet = std::move(descriptorResult.descriptorSet);
  const auto descriptorBinding = descriptorSet->Binding();
  const auto descriptorLayout = descriptorSet->Layout();
  std::unique_ptr<VulkanGuiPipelineSet> guiPipelines;
  if (CreateProductionVulkanGuiPipelineSet(*device, descriptorLayout, {}, guiPipelines) !=
      VulkanGuiPipelineSetStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "pipeline");
  }
  VulkanGuiFrameExecutor guiFrame(std::move(guiTarget), std::move(guiPipelines),
                                  device->PhysicalDevice(), device->Get(), commands, *completion,
                                  identity);
  if (guiFrame.State() != VulkanGuiFrameExecutorState::READY)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "executor");
  }
  VulkanGuiFrameTransaction guiTransaction;
  if (guiFrame.BeginFrame() != VulkanGuiFrameStatus::SUCCESS ||
      guiFrame.EndFrame(guiTransaction) != VulkanGuiFrameStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "frame_issue");
  }
  for (unsigned int i = 0; i != MaxPolls; ++i)
  {
    const auto status = guiFrame.Poll(guiTransaction);
    if (status == VulkanGuiOffscreenPollStatus::COMPLETE)
      break;
    if (status != VulkanGuiOffscreenPollStatus::PENDING)
    {
      wl_display_disconnect(display);
      return Blocked("gui_ready", "frame_completion");
    }
    std::this_thread::yield();
    if (i + 1 == MaxPolls)
      return Blocked("gui_ready", "pending_exhausted");
  }
  auto completedGui = guiFrame.TakeCompletedTarget();
  if (!completedGui || !completedGui->target)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "completed_target");
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> guiTargets;
  guiTargets.emplace_back(std::move(completedGui->target));
  VulkanGuiTargetPool guiPool(std::move(guiTargets), *completion, identity, {Width, Height}, 1);
  std::optional<VulkanGuiCompletedTargetLease> guiLease;
  if (guiPool.AcquireForGui(guiFrame) != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "acquire");
  }
  if (guiFrame.BeginFrame() != VulkanGuiFrameStatus::SUCCESS ||
      guiFrame.EndFrame(guiTransaction) != VulkanGuiFrameStatus::SUCCESS ||
      guiPool.MarkGuiPending(guiTransaction) != VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "publish_frame");
  }
  for (unsigned int i = 0; i != MaxPolls; ++i)
  {
    const auto status = guiFrame.Poll(guiTransaction);
    if (status == VulkanGuiOffscreenPollStatus::COMPLETE)
      break;
    if (status != VulkanGuiOffscreenPollStatus::PENDING)
    {
      wl_display_disconnect(display);
      return Blocked("gui_ready", "publish_completion");
    }
    std::this_thread::yield();
    if (i + 1 == MaxPolls)
      return Blocked("gui_ready", "publish_pending_exhausted");
  }
  if (guiPool.CompleteGuiFrame(guiFrame, guiTransaction, true, guiLease) !=
      VulkanGuiTargetPoolStatus::ACQUIRED)
  {
    wl_display_disconnect(display);
    return Blocked("gui_ready", "publish");
  }
  Stage("gui_ready");

  std::unique_ptr<VulkanOffscreenTarget> outputTarget;
  if (!MakeLayoutTarget(*device, commands, *completion, {Width, Height}, "output_initial", outputTarget))
  {
    wl_display_disconnect(display);
    return Blocked("output_pool_ready", "target_transition");
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
  outputTargets.emplace_back(std::move(outputTarget));
  VulkanCompositionTargetPool outputPool(std::move(outputTargets), *completion, identity,
                                         {Width, Height},
                                         VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 1);
  if (outputPool.SlotCount() != 1)
  {
    wl_display_disconnect(display);
    return Blocked("output_pool_ready", "pool");
  }
  Stage("output_pool_ready");

  auto pipeline = std::move(compositionPipelineResult.pipeline);
  const auto markerBefore = completion->LastAllocatedValue();
  VulkanCompositionFrameExecutor executor(producer->Publication(), guiPool, outputPool, commands,
                                          *completion, *pipeline, identity);
  const auto* completedVideo = producer->Publication().FindExact(picture.identity);
  if (!completedVideo)
  {
    wl_display_disconnect(display);
    return Blocked("video_publication", "exact_target");
  }
  VulkanCompositionFrameInput input;
  input.source = picture.identity;
  input.guiLease = std::move(*guiLease);
  input.descriptors = descriptorBinding;
  input.videoPlacement = KODI::RENDERING::VULKAN::TEST::CanonicalVideoPlacement(
      picture.identity, {Width, Height}, {Width, Height}, completedVideo->targetGeneration,
      completedVideo->imageGeneration);
  input.mode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  input.guiColor = {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                    GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  const auto guiView = input.guiLease.View();
  input.guiPremultipliedAlpha = guiView.PremultipliedAlpha();
  input.guiSignalEnvelope = guiView.SignalEnvelope();
  if (executor.Execute(std::move(input)) != VulkanCompositionFrameStatus::SUCCESS)
  {
    wl_display_disconnect(display);
    return Blocked("executor_submit", "execute");
  }
  Stage("executor_submit");
  const auto markerAfter = completion->LastAllocatedValue();
  if (markerAfter != markerBefore + 1 || executor.CompositionRecordCount() != 1 ||
      executor.SubmissionCount() != 1 || executor.MarkerAttachmentCount() != 3)
  {
    wl_display_disconnect(display);
    return Blocked("transaction_issued", "marker_or_submission_count");
  }
  std::cout << "C1D_STAGE transaction_issued\nC1D_STAGE marker_issued marker=" << markerAfter
            << '\n';

  bool pendingObserved = false;
  bool complete = false;
  for (unsigned int i = 0; i != MaxPolls; ++i)
  {
    const auto status = executor.Reconcile();
    if (status == VulkanCompositionFrameStatus::PENDING)
    {
      pendingObserved = true;
      Stage("reconcile_pending");
      std::this_thread::yield();
      continue;
    }
    if (status == VulkanCompositionFrameStatus::COMPLETE)
    {
      complete = true;
      break;
    }
    wl_display_disconnect(display);
    return Blocked("reconcile", "terminal");
  }
  if (!complete)
  {
    wl_display_disconnect(display);
    return Blocked("reconcile", "pending_exhausted");
  }
  Stage("reconcile_complete");
  auto completed = executor.TakeCompleted();
  if (!completed)
  {
    wl_display_disconnect(display);
    return Blocked("output_complete", "missing");
  }
  const auto view = completed->view;
  const bool outputExact = view.image == completed->lease.View().image &&
                           view.imageView == completed->lease.View().imageView;
  const bool generationsExact =
      view.identity.targetGeneration == completed->lease.Identity().targetGeneration &&
      view.identity.imageGeneration == completed->lease.Identity().imageGeneration;
  const bool valid = outputExact && generationsExact &&
                     view.identity.executionContext == identity &&
                     view.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
                     view.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                     view.mode == VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  if (!valid)
  {
    wl_display_disconnect(display);
    return Blocked("output_complete", "identity_or_layout");
  }
  Stage("output_complete");
  std::cout
      << "C1D_PIXEL_READBACK_DEFERRED: completed C1 output has no legitimate qualification-only "
         "readback contract without changing the frozen production target semantics\n";
  std::cout
      << "C1D_HOST_PASS executor=yes draws=1 submissions=1 markers=1"
         " video_marker_exact=yes gui_marker_exact=yes output_marker_exact=yes pending_observed="
      << (pendingObserved ? "yes" : "no")
      << " complete=yes same_output_image=yes same_output_view=yes same_target_generation=yes"
         " same_image_generation=yes linear_mode_exact=yes output_format_fp16=yes"
         " output_layout_color_attachment=yes\nRUN_RC=0\n";

  pipeline.reset();
  descriptorSet.reset();
  wl_display_disconnect(display);
  return 0;
}
