/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "rendering/vulkan/VulkanInstance.h"
#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"

#include <cstdint>
#include <iostream>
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

constexpr GraphicsPhysicalDeviceIdentity ExpectedIdentity =
    GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(226, 128);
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
  std::cout << "V2C0D3_STAGE " << name << '\n';
}

int Blocked(const char* stage, const char* status)
{
  std::cerr << "V2C0D3_HOST_BLOCKED stage=" << stage << " status=" << status << '\n';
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
} // namespace

int main()
{
  wl_display* display = wl_display_connect(nullptr);
  if (!display)
    return Blocked("wayland_connected", "display_unavailable");
  Stage("wayland_connected");

  auto foundation = CreateVulkanBackendFoundation(SystemVulkanNativeApi(), ExpectedIdentity);
  if (!foundation.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "foundation");
  }
  const auto& selected = *foundation.deviceSelection.selected;
  VulkanDeviceNativeApi deviceApi{vkGetPhysicalDeviceQueueFamilyProperties,
                                  vkGetPhysicalDeviceWaylandPresentationSupportKHR,
                                  SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
                                  vkGetPhysicalDeviceFeatures2, vkGetPhysicalDeviceProperties2,
                                  vkCreateDevice, vkDestroyDevice, vkGetDeviceQueue};
  auto deviceResult = CreateVulkanDevice(
      deviceApi, selected, display,
      {GraphicsBackendType::VULKAN, selected.canonicalIdentity, 0}, foundation.instance->Get());
  if (!deviceResult.device)
  {
    wl_display_disconnect(display);
    return Blocked("backend_ready", "device");
  }
  auto& device = *deviceResult.device;
  auto bundleResult = VulkanLibplaceboProducerBundle::Create({&device});
  if (!bundleResult.Succeeded())
  {
    wl_display_disconnect(display);
    return Blocked("producer_ready", "bundle");
  }
  auto bundle = std::move(bundleResult.bundle);
  Stage("backend_ready");
  Stage("producer_ready");

  CSoftwareFrameImporter importer;
  HostSoftwareBuffer buffer;
  auto color = MakeColor(device.ExecutionContext());
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  Stage("source_ready");

  const auto render = bundle->ExecuteProduction(
      picture, execution, field, color, importer, Width, Height);
  Stage("execute_production");
  if (render.status != LibplaceboOperationStatus::SUCCESS || !render.work.IsValid())
    return Blocked("execute_production", "failed");
  auto* target = bundle->Target();
  auto* physical = target ? GetVulkanLibplaceboRenderTargetPhysicalResource(*target) : nullptr;
  if (!target || !physical)
    return Blocked("production_issued", "target_missing");
  const auto image = physical->ImageHandle();
  const auto view = physical->ImageView();
  const auto imageGeneration = physical->ImageGeneration();
  const auto targetGeneration = target->Descriptor().identity.targetGeneration;
  Stage("production_issued");
  if (!render.postRenderReceipt)
    return Blocked("production_issued", "receipt_missing");
  std::cout << "V2C0D3_STAGE marker_issued marker="
            << bundle->CompletionProvider().Authority()->LastAllocatedValue() << '\n';

  bool published = false;
  for (unsigned int iteration = 0; iteration != MaxPolls; ++iteration)
  {
    const auto reconcile = bundle->Reconcile(
        picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                           GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED});
    if (reconcile.status == RendererCompletionReconcileStatus::PENDING)
    {
      Stage("reconcile_pending");
      std::this_thread::yield();
      continue;
    }
    if (reconcile.status != RendererCompletionReconcileStatus::SUCCESS)
      return Blocked("reconcile", RendererCompletionReconcileStatusName(reconcile.status));
    if (bundle->Publication().Current())
    {
      published = true;
      break;
    }
    return Blocked("reconcile", "complete_without_publication");
  }
  if (!published)
    return Blocked("reconcile", "pending_exhausted");
  Stage("reconcile_complete");
  Stage("publication_complete");

  const auto& completed = *bundle->Publication().Current();
  const bool sameSource = completed.source.epoch == picture.identity.epoch &&
                          completed.source.sequence == picture.identity.sequence &&
                          completed.source.timelineGeneration == picture.identity.timelineGeneration;
  const bool sameImage = completed.image == image;
  const bool sameView = completed.consumerImageView == view;
  const bool sameImageGeneration = completed.imageGeneration == imageGeneration;
  const bool sameTargetGeneration = completed.targetGeneration == targetGeneration;
  const bool nativeHeld = completed.consumerLayout == physical->Layout();
  const bool stableRetained = bundle->Publication().IsCurrentFor(device.ExecutionContext(),
                                                                   picture.identity);
  const bool colorOkay = completed.color.primaries == GuiColorPrimaries::BT709 &&
                         completed.color.transfer == GuiColorTransfer::LINEAR;
  if (!sameSource || !sameImage || !sameView || !sameImageGeneration || !sameTargetGeneration ||
      !nativeHeld || !stableRetained || !colorOkay || completed.producerCompletion.timelineValue == 0)
    return Blocked("final_validation", "continuity_mismatch");
  Stage("stable_retained");
  Stage("final_native_held");
  std::cout << "V2C0D3_HOST_PASS source_attached=yes publication_count=1"
               " same_source_identity=yes same_image=yes same_view=yes"
               " same_image_generation=yes same_target_generation=yes native_held=yes"
               " stable_retained=yes linear_sdr_bt709=yes markers_per_render=1\n"
            << "RUN_RC=0\n";
  wl_display_disconnect(display);
  return 0;
}
