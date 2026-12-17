#define PL_LIBAV_IMPLEMENTATION 0
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/QualifiedLayeredSourceInputs.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"
#include "rendering/vulkan/decode/VulkanDecodedPicture.h"

#include <cmath>
#include <limits>
#include <optional>
#include <string>

#include <gtest/gtest.h>
#include <libplacebo/shaders.h>

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
}

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
const VkInstance Instance = reinterpret_cast<VkInstance>(0x11);
const VkPhysicalDevice Physical = reinterpret_cast<VkPhysicalDevice>(0x22);
const VkDevice Device = reinterpret_cast<VkDevice>(0x33);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x44);
constexpr GraphicsExecutionContextIdentity Identity{GraphicsBackendType::VULKAN,
                                                    GraphicsPhysicalDeviceIdentity{7}, 17};

struct State
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  VkSemaphore semaphore{reinterpret_cast<VkSemaphore>(0x55)};
  int importCalls{};
  int destroyCalls{};
  int importAdmissionCalls{};
  int sourceImportCalls{};
  int sourceRetireCalls{};
  int vulkanUnmapCalls{};
  int renderCalls{};
  int rendererCreateCalls{};
  int rendererDestroyCalls{};
  int rendererFlushCalls{};
  bool renderSawDolbyVision{};
  bool renderSawEnhancementLayer{};
  pl_dovi_metadata renderedDolbyVision{};
  pl_color_system renderedSourceSystem{PL_COLOR_SYSTEM_UNKNOWN};
  pl_color_transfer renderedSourceTransfer{PL_COLOR_TRC_UNKNOWN};
  uint64_t completionCounter{};
  uint64_t submittedMarker{};
  bool invokeContainmentHooks{};
  int missingContainmentStage{-1};
  int failedContainmentStage{-1};
  std::string outputHookShaderSource;
  VkResult counterResult{VK_SUCCESS};
  pl_fmt_t targetFormat{};
  pl_tex_t targetTexture{};
  uintptr_t targetImageCount{};
  uintptr_t targetMemoryCount{};
  uintptr_t targetViewCount{};
};

State* g_state{};

void FreeTestVulkanFramesContext(void*, uint8_t* data)
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(data);
  av_freep(&frames->hwctx);
  av_free(data);
}

std::shared_ptr<KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture>
MakeVulkanDecodedNv12Picture()
{
  auto* frames = static_cast<AVHWFramesContext*>(av_mallocz(sizeof(AVHWFramesContext)));
  if (!frames)
    return {};
  auto* vkFrames = static_cast<AVVulkanFramesContext*>(av_mallocz(sizeof(AVVulkanFramesContext)));
  if (!vkFrames)
  {
    av_free(frames);
    return {};
  }
  frames->hwctx = vkFrames;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 16;
  frames->height = 8;
  vkFrames->format[0] = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  AVBufferRef* framesRef = av_buffer_create(reinterpret_cast<uint8_t*>(frames), sizeof(*frames),
                                            FreeTestVulkanFramesContext, nullptr, 0);
  if (!framesRef)
  {
    FreeTestVulkanFramesContext(nullptr, reinterpret_cast<uint8_t*>(frames));
    return {};
  }

  AVFrame* frame = av_frame_alloc();
  if (!frame)
  {
    av_buffer_unref(&framesRef);
    return {};
  }
  frame->format = AV_PIX_FMT_VULKAN;
  frame->width = 16;
  frame->height = 8;
  frame->hw_frames_ctx = framesRef;
  frame->buf[0] = av_buffer_allocz(sizeof(AVVkFrame));
  if (!frame->buf[0])
  {
    av_frame_free(&frame);
    return {};
  }
  frame->data[0] = frame->buf[0]->data;
  auto* vkFrame = reinterpret_cast<AVVkFrame*>(frame->data[0]);
  vkFrame->img[0] = reinterpret_cast<VkImage>(uintptr_t{0x901});
  vkFrame->sem[0] = reinterpret_cast<VkSemaphore>(uintptr_t{0x902});
  auto picture = KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture::Retain(frame);
  av_frame_free(&frame);
  return picture;
}

pl_log CreateLog(int, const pl_log_params*) { return &g_state->log; }
void DestroyLog(pl_log*) {}
pl_vulkan Import(pl_log, const pl_vulkan_import_params* params)
{
  EXPECT_EQ(params->instance, Instance);
  EXPECT_EQ(params->phys_device, Physical);
  EXPECT_EQ(params->device, Device);
  EXPECT_EQ(params->queue_graphics.index, 3U);
  EXPECT_EQ(params->queue_graphics.count, 1U);
  EXPECT_EQ(params->queue_compute.index, 0U);
  EXPECT_EQ(params->queue_transfer.index, 0U);
  ++g_state->importCalls;
  g_state->vulkan.gpu = &g_state->gpu;
  return &g_state->vulkan;
}
void DestroyVulkan(pl_vulkan*) { ++g_state->destroyCalls; }
pl_renderer CreateRenderer(pl_log, pl_gpu)
{
  ++g_state->rendererCreateCalls;
  return reinterpret_cast<pl_renderer>(0x77);
}
void DestroyRenderer(pl_renderer*) { ++g_state->rendererDestroyCalls; }
void FlushRendererCache(pl_renderer) { ++g_state->rendererFlushCalls; }
bool Render(pl_renderer, const pl_frame* source, const pl_frame* target,
            const pl_render_params* params)
{
  ++g_state->renderCalls;
  if (source)
  {
    g_state->renderedSourceSystem = source->repr.sys;
    g_state->renderedSourceTransfer = source->color.transfer;
    if (source->repr.dovi)
    {
      g_state->renderSawDolbyVision = true;
      g_state->renderedDolbyVision = *source->repr.dovi;
    }
    g_state->renderSawEnhancementLayer = source->enhancement_layer != nullptr;
  }
  if (g_state->invokeContainmentHooks && params && params->num_hooks > 0 && params->hooks)
  {
    pl_shader_params shaderParameters{};
    shaderParameters.glsl.version = 450;
    pl_shader shader = pl_shader_alloc(nullptr, &shaderParameters);
    if (!shader)
      return false;
    for (int index = 0; index < params->num_hooks; ++index)
    {
      const pl_hook* hook = params->hooks[index];
      if (!hook || !hook->hook)
        continue;
      if (hook->reset)
        hook->reset(hook->priv);
      for (const int stage : {PL_HOOK_RGB, PL_HOOK_OUTPUT})
      {
        if (!(hook->stages & stage) || stage == g_state->missingContainmentStage)
          continue;
        pl_hook_params hookParams{};
        hookParams.stage = static_cast<pl_hook_stage>(stage);
        hookParams.sh = stage == g_state->failedContainmentStage ? nullptr : shader;
        if (target)
        {
          hookParams.repr = target->repr;
          hookParams.color = target->color;
          hookParams.components = target->repr.sys == PL_COLOR_SYSTEM_RGB ? 3 : 0;
        }
        static_cast<void>(hook->hook(hook->priv, &hookParams));
      }
    }
    if (const auto* const finalized = pl_shader_finalize(shader); finalized && finalized->glsl)
      g_state->outputHookShaderSource = finalized->glsl;
    pl_shader_free(&shader);
  }
  return true;
}
VkSemaphore CreateSemaphore(pl_gpu, const pl_vulkan_sem_params*) { return g_state->semaphore; }
void DestroySemaphore(pl_gpu, VkSemaphore*) {}
void Flush(pl_gpu) {}
void DestroyTexture(pl_gpu, pl_tex*) {}
pl_tex Wrap(pl_gpu, const pl_vulkan_wrap_params* params)
{
  g_state->targetFormat.num_components = 4;
  g_state->targetFormat.num_planes = 0;
  g_state->targetFormat.type = PL_FMT_FLOAT;
  std::fill(std::begin(g_state->targetFormat.component_depth),
            std::end(g_state->targetFormat.component_depth), 16);
  const std::array<int, 4> sampleOrder{0, 1, 2, 3};
  std::copy(sampleOrder.begin(), sampleOrder.end(),
            std::begin(g_state->targetFormat.sample_order));
  g_state->targetFormat.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  g_state->targetTexture.params.w = params->width;
  g_state->targetTexture.params.h = params->height;
  g_state->targetTexture.params.format = &g_state->targetFormat;
  g_state->targetTexture.params.renderable = true;
  g_state->targetTexture.params.sampleable = true;
  return &g_state->targetTexture;
}
void Release(pl_gpu, const pl_vulkan_release_params*) {}
bool Hold(pl_gpu, const pl_vulkan_hold_params* params)
{
  *params->out_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  return true;
}

VkResult CreateCompletionSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                   const VkAllocationCallbacks*, VkSemaphore* output)
{
  *output = g_state->semaphore;
  return VK_SUCCESS;
}
void DestroyCompletionSemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*) {}
VkResult QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo* submit, VkFence)
{
  const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(submit->pNext);
  if (timeline != nullptr && timeline->signalSemaphoreValueCount != 0)
    g_state->submittedMarker = timeline->pSignalSemaphoreValues[0];
  return VK_SUCCESS;
}
VkResult GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  if (g_state->counterResult != VK_SUCCESS)
    return g_state->counterResult;
  *value = g_state->completionCounter;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GetFormat(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling,
                                         VkImageUsageFlags, VkImageCreateFlags,
                                         VkImageFormatProperties* output)
{
  *output = {{4096, 4096, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, 0};
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetMemory(VkPhysicalDevice,
                                      VkPhysicalDeviceMemoryProperties* output)
{
  output->memoryTypeCount = 1;
  output->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo*,
                                            const VkAllocationCallbacks*, VkImage* output)
{
  *output = reinterpret_cast<VkImage>(uintptr_t{0x101} + g_state->targetImageCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL GetRequirements(VkDevice, VkImage, VkMemoryRequirements* output)
{
  *output = {4096, 256, 1};
}
VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice, const VkMemoryAllocateInfo*,
                                        const VkAllocationCallbacks*, VkDeviceMemory* output)
{
  *output = reinterpret_cast<VkDeviceMemory>(uintptr_t{0x102} + g_state->targetMemoryCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL Free(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL Bind(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize)
{
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice, const VkImageViewCreateInfo*,
                                          const VkAllocationCallbacks*, VkImageView* output)
{
  *output = reinterpret_cast<VkImageView>(uintptr_t{0x103} + g_state->targetViewCount++);
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}

VulkanOwnedImageNativeApi ImageApi()
{
  return {GetFormat, GetMemory, CreateImage, DestroyImage, GetRequirements, Allocate, Free,
          Bind, CreateView, DestroyView};
}

struct SourceLifetime final : IImportedSourceLifetime
{
  explicit SourceLifetime(int& releases) : releases(releases) {}
  ~SourceLifetime() override { ++releases; }
  int& releases;
};

class ContributorLifetime final : public IImportedSourceLifetime
{
public:
  explicit ContributorLifetime(
      std::shared_ptr<const SecondaryVideoContributorFrame> owner)
    : contributor(std::move(owner))
  {
  }

private:
  std::shared_ptr<const SecondaryVideoContributorFrame> contributor;
};

class TestVideoPool final : public IVideoBufferPool
{
public:
  CVideoBuffer* Get() override { return nullptr; }
  void Return(int) override {}
};

class TestVideoBuffer final : public CVideoBuffer
{
public:
  explicit TestVideoBuffer(std::shared_ptr<IVideoBufferPool> pool) : CVideoBuffer(1)
  {
    Acquire(std::move(pool));
  }
};

class SourceImporter final : public ILibplaceboFrameImporter
{
public:
  bool admit{true};
  bool secondaryAdmit{true};
  uint32_t overrideImportedHeight{};
  bool qualifyOverriddenHeight{false};
  LibplaceboFrameImporterKind kind{LibplaceboFrameImporterKind::SOFTWARE};
  LibplaceboFrameImporterKind Kind() const override { return kind; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    ++g_state->importAdmissionCalls;
    return admit ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest& request) override
  {
    ++g_state->sourceImportCalls;
    lastImportedPictureIdentity = request.picture->identity;
    const auto decoded = DescribeDecodedImage(request.picture->sourceColorState.layout);
    LibplaceboImportedResourceLayout layout;
    if (decoded)
    {
      const auto described = DescribeLibplaceboImportedResourceLayout(*decoded);
      if (!described)
        return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
      // This fake importer realizes the canonical decoded layout exactly,
      // including logical sample depth distinct from physical storage depth.
      layout = *described;
    }
    else
    {
      // Preserve the simple legacy fixture used by unrelated tests whose
      // synthetic requests do not carry canonical pixel structure.
      const bool yuv420 =
          request.picture->sourceColorState.layout.pixelFormat == AV_PIX_FMT_YUV420P;
      layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
      layout.decodedWidth = 16;
      layout.decodedHeight = 8;
      layout.sampleDepth = 8;
      layout.storageDepth = 8;
      layout.planes = {{0, 16, 8, 1, {PL_CHANNEL_Y}}};
      if (yuv420)
      {
        layout.planes.push_back({1, 8, 4, 1, {PL_CHANNEL_CB}});
        layout.planes.push_back({2, 8, 4, 1, {PL_CHANNEL_CR}});
      }
    }
    if (overrideImportedHeight != 0)
    {
      layout.decodedHeight = overrideImportedHeight;
      if (qualifyOverriddenHeight)
      {
        const uint32_t sourceHeight = request.picture->sourceColorState.layout.decodedHeight;
        for (auto& plane : layout.planes)
        {
          uint8_t shift{};
          while (shift < 2 && plane.height != ((sourceHeight + (1U << shift) - 1U) >> shift))
            ++shift;
          plane.height = (layout.decodedHeight + (1U << shift) - 1U) >> shift;
        }
      }
    }
    std::vector<LibplaceboImportedImageDescriptor> images;
    for (const auto& planeLayout : layout.planes)
      images.push_back({planeLayout.planeIndex, planeLayout.width, planeLayout.height});
    LibplaceboImportedResourceBundle imported{
        request.resource, request.expectedExecutionContext, Kind(), std::move(images),
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(layout), std::nullopt, std::make_unique<SourceLifetime>(releases)};
    for (std::size_t index = 0; index < imported.images.size(); ++index)
    {
      auto& plane = imported.planes.emplace_back();
      plane.descriptor = imported.images[index];
      plane.texture = reinterpret_cast<pl_tex>(0x104 + index);
      plane.plane.texture = plane.texture;
      plane.plane.components = imported.layout.planes[index].componentCount;
      std::copy(imported.layout.planes[index].componentMapping.begin(),
                imported.layout.planes[index].componentMapping.end(),
                std::begin(plane.plane.component_mapping));
    }
    if (Kind() == LibplaceboFrameImporterKind::VULKAN_FRAME)
    {
      // Vulkan importers expose planes through the mapped frame contract;
      // the source-frame builder intentionally rejects a Vulkan-kind bundle
      // that only carries generic software-style plane entries.
      imported.mappedFrame = std::make_unique<pl_frame>();
      imported.mappedFrame->num_planes = static_cast<int>(imported.planes.size());
      for (std::size_t index = 0; index < imported.planes.size(); ++index)
        imported.mappedFrame->planes[index] = imported.planes[index].plane;
    }
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }
  LibplaceboFrameImportAdmission CanImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) const override
  {
    ++secondaryImportAdmissionCalls;
    return request.IsStructurallyValid() && request.contributor->IsValid() && secondaryAdmit
               ? LibplaceboFrameImportAdmission::ACCEPTED
               : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult ImportSecondary(
      const LibplaceboSecondaryContributorImportRequest& request) override
  {
    ++secondaryImportCalls;
    if (CanImportSecondary(request) != LibplaceboFrameImportAdmission::ACCEPTED)
      return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};

    const auto& colorState = request.contributor->GetColorState();
    if (!colorState)
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
    const auto decoded = DescribeDecodedImage(colorState->layout);
    const auto layout = decoded ? DescribeLibplaceboImportedResourceLayout(*decoded) : std::nullopt;
    if (!layout)
      return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};

    std::vector<LibplaceboImportedImageDescriptor> images;
    for (const auto& planeLayout : layout->planes)
      images.push_back({planeLayout.planeIndex, planeLayout.width, planeLayout.height});
    LibplaceboImportedResourceBundle imported{
        request.resource,
        request.expectedExecutionContext,
        Kind(),
        std::move(images),
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        *layout,
        std::nullopt,
        std::make_unique<ContributorLifetime>(request.contributor)};
    for (std::size_t index = 0; index < imported.images.size(); ++index)
    {
      auto& plane = imported.planes.emplace_back();
      plane.descriptor = imported.images[index];
      plane.texture = reinterpret_cast<pl_tex>(0x204 + index);
      plane.plane.texture = plane.texture;
      plane.plane.components = imported.layout.planes[index].componentCount;
      std::copy(imported.layout.planes[index].componentMapping.begin(),
                imported.layout.planes[index].componentMapping.end(),
                std::begin(plane.plane.component_mapping));
    }
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++g_state->sourceRetireCalls;
    lastRetiredResource = imported.resource.presentation;
    lastRetiredImporterKind = imported.importer;
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }
  PresentationResourceLease lastRetiredResource;
  VideoPictureIdentity lastImportedPictureIdentity;
  LibplaceboFrameImporterKind lastRetiredImporterKind{LibplaceboFrameImporterKind::UNKNOWN};
  int releases{};
  mutable int secondaryImportAdmissionCalls{};
  int secondaryImportCalls{};
};

class DispatchCountingImporter final : public ILibplaceboFrameImporter
{
public:
  explicit DispatchCountingImporter(LibplaceboFrameImporterKind kind) : kind(kind) {}
  LibplaceboFrameImporterKind Kind() const override { return kind; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++retireCalls;
    imported.planes.clear();
    imported.images.clear();
    imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
    return LibplaceboOperationStatus::SUCCESS;
  }

  LibplaceboFrameImporterKind kind;
  int retireCalls{};
};

class VaapiExternalImageImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::VAAPI;
  }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::ACCEPTED;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot& backend) override
  {
    ++retireCalls;
    lastInnerRealizerKind = imported.importer;
    lastExecutionContext = backend.executionContext;
    imported.planes.clear();
    imported.images.clear();
    imported.retirement = LibplaceboImportedResourceRetirementObligation::NONE;
    return backend.IsReady() && imported.importer == LibplaceboFrameImporterKind::EXTERNAL_IMAGE
               ? LibplaceboOperationStatus::SUCCESS
               : LibplaceboOperationStatus::BACKEND_ERROR;
  }

  int retireCalls{};
  LibplaceboFrameImporterKind lastInnerRealizerKind{LibplaceboFrameImporterKind::UNKNOWN};
  GraphicsExecutionContextIdentity lastExecutionContext;
};

void UnmapVulkanFrame(pl_gpu, pl_frame*)
{
  ++g_state->vulkanUnmapCalls;
}

LibplaceboImportedResourceBundle VulkanImported(const PresentationResourceLease& resource,
                                                pl_tex texture)
{
  LibplaceboImportedResourceLayout layout{
      VideoSourceLayoutKind::HARDWARE_PLANES,
      16,
      16,
      8,
      8,
      0,
      {{0, 16, 16, 1, {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}}};
  LibplaceboImportedResourceBundle imported{
      resource,
      Identity,
      LibplaceboFrameImporterKind::VULKAN_FRAME,
      {{0, 16, 16}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(layout)};
  imported.mappedFrame = std::make_unique<pl_frame>();
  *imported.mappedFrame = {};
  imported.mappedFrame->num_planes = 1;
  imported.mappedFrame->planes[0].texture = texture;
  imported.mappedFrame->planes[0].components = 1;
  pl_plane plane{};
  plane.texture = texture;
  plane.components = 1;
  plane.component_mapping[0] = PL_CHANNEL_Y;
  imported.planes.push_back({{0, 16, 16}, plane, texture});
  return imported;
}

LibplaceboImportedResourceBundle VaapiExternalImageImported(
    const PresentationResourceLease& resource,
    GraphicsExecutionContextIdentity context,
    pl_tex texture,
    int& sourceReleases)
{
  LibplaceboImportedResourceLayout layout{
      VideoSourceLayoutKind::HARDWARE_PLANES,
      16,
      16,
      8,
      8,
      0,
      {{0, 16, 16, 1, {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}}};
  LibplaceboImportedResourceBundle imported{
      resource,
      context,
      LibplaceboFrameImporterKind::EXTERNAL_IMAGE,
      {{0, 16, 16}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(layout),
      std::nullopt,
      std::make_unique<SourceLifetime>(sourceReleases)};
  LibplaceboImportedPlane plane{imported.images.front(), {}, texture};
  plane.plane.texture = texture;
  plane.plane.components = 1;
  plane.plane.component_mapping[0] = PL_CHANNEL_Y;
  imported.planes.push_back(std::move(plane));
  return imported;
}

VideoColorRenderRequest Request()
{
  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 4};
  request.rendererGeneration = 5;
  // Renderer-instance lifetime and Vulkan-device execution lifetime are
  // independent domains. Their numeric generations must not be conflated.
  request.rendererExecutionGeneration = 5;
  request.displayGeneration = 7;
  request.settingsGeneration = 8;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.safeFallbackExecution = SafeFallbackExecution::NONE;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.source.classification = VideoSourceClassification::SDR;
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 16;
  request.source.layout.decodedHeight = 8;
  request.source.layout.visibleWidth = 16;
  request.source.layout.visibleHeight = 8;
  request.source.layout.codedWidth = 16;
  request.source.layout.codedHeight = 8;
  request.source.layout.pixelFormat = AV_PIX_FMT_GRAY8;
  request.source.layout.planeCount = 1;
  request.source.layout.sampleDepth = 8;
  request.source.layout.storageDepth = 8;
  request.source.layout.packing = {8, 8, 0, VideoSamplePacking::LSB_ALIGNED};
  request.importedLayout.importedTextureCount = 1;
  request.importedLayout.libplaceboPlaneCount = 1;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.packing = request.source.layout.packing;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  return request;
}

VideoColorRenderRequest YuvDirectRequest()
{
  auto request = Request();
  request.execution = ColorExecutionDisposition::DIRECT;
  request.processing.path = ProcessingPath::DIRECT;
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source = BuildUnknownVideoSourceColorState(
      16, 8, 16, 8, AV_PIX_FMT_YUV420P10LE, encoding);
  request.source.classification = VideoSourceClassification::SDR;
  request.source.layout.cropLeft = 0;
  request.source.layout.cropTop = 0;
  request.source.layout.cropRight = 0;
  request.source.layout.cropBottom = 0;
  request.source.layout.visibleWidth = request.source.layout.decodedWidth;
  request.source.layout.visibleHeight = request.source.layout.decodedHeight;
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 203.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::POLICY_FALLBACK;
  environment.displayGeneration = request.displayGeneration;
  environment.settingsGeneration = request.settingsGeneration;
  request.outputEnvironment = environment;
  request.importedLayout.importedTextureCount = 3;
  request.importedLayout.libplaceboPlaneCount = 3;
  request.importedLayout.planes = {{{1, 0, 0}, {1, 1, 1}, {1, 1, 1}}};
  request.importedLayout.packing = request.source.layout.packing;
  return request;
}

VideoColorRenderRequest HardwareNv12DirectRequest()
{
  auto request = YuvDirectRequest();
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source = BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_NV12, encoding);
  request.source.classification = VideoSourceClassification::SDR;
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.visibleCrop = {};
  request.importedLayout = {};
  request.importedLayout.packing = request.source.layout.packing;
  request.importedLayout.importedTextureCount = 2;
  request.importedLayout.libplaceboPlaneCount = 2;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {2, 1, 1};
  request.outputEnvironment->displayGeneration = request.displayGeneration;
  request.outputEnvironment->settingsGeneration = request.settingsGeneration;
  return request;
}

VideoColorRenderRequest Hdr10ContainedPqRequest(RendererColorCapabilities& renderer,
                                                DisplayColorCapabilities& display,
                                                VideoColorPolicySettings& settings)
{
  auto request = YuvDirectRequest();
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  request.source =
      BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_YUV420P10LE, encoding);
  request.source.classification = VideoSourceClassification::HDR10;

  renderer.generation = request.rendererGeneration;
  renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  renderer.renderTargetMode = VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  renderer.hdr10SignalContainment = true;
  renderer.pqToneMapping = false;
  renderer.peakDetection = false;

  display.generation = request.displayGeneration;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  display.hdrOutputRouteEnabled = true;
  display.pqBt2020 = true;
  display.peakLuminanceNits = 1000.0F;
  display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  settings.generation = request.settingsGeneration;

  const auto policy = ResolveVideoColorPolicy({request.source, SourceScanMode::PROGRESSIVE},
                                              renderer, display, settings);
  request.disposition = policy.disposition;
  request.execution = policy.execution;
  request.safeFallbackExecution = policy.safeFallbackExecution;
  request.reason = policy.reason;
  request.processing = policy.processing;
  request.desiredOutput = policy.desiredOutput;
  return request;
}

VideoColorRenderRequest Profile81RpuPqRequest()
{
  RendererColorCapabilities renderer;
  DisplayColorCapabilities display;
  VideoColorPolicySettings settings;
  auto request = Hdr10ContainedPqRequest(renderer, display, settings);
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  request.source.dolbyVision = {8, 9, 1, true, false,
                                DolbyVisionResidualRequirement::NONE,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  request.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {0x19, 0x81, 0x03}};
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  reshape.residualDisabled = true;
  for (std::size_t component = 0; component < reshape.components.size(); ++component)
  {
    auto& curve = reshape.components[component];
    curve.pivots = {0.0, 1.0};
    DolbyVisionReshapePiece piece;
    piece.polynomial.order = 1;
    piece.polynomial.coefficients = {0.0, 1.0, 0.0};
    curve.pieces.emplace_back(piece);
  }
  request.source.dolbyVisionLuminance = {true, 7, 3079, 0.75F, 0.25F};

  const auto policy = ResolveVideoColorPolicy({request.source, SourceScanMode::PROGRESSIVE},
                                              renderer, display, settings);
  request.disposition = policy.disposition;
  request.execution = policy.execution;
  request.safeFallbackExecution = policy.safeFallbackExecution;
  request.reason = policy.reason;
  request.processing = policy.processing;
  request.desiredOutput = policy.desiredOutput;
  request.rendererGeneration = policy.rendererGeneration;
  request.displayGeneration = policy.displayGeneration;
  request.settingsGeneration = policy.settingsGeneration;
  return request;
}

// HDR10 on an SDR display: the policy's explicit tone map into the linear BT.709 composition.
VideoColorRenderRequest Hdr10SdrToneMappedRequest(bool peakDetection)
{
  auto request = YuvDirectRequest();
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                          AVCHROMA_LOC_LEFT};
  request.source =
      BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_YUV420P10LE, encoding);
  request.source.classification = VideoSourceClassification::HDR10;

  RendererColorCapabilities renderer;
  renderer.generation = request.rendererGeneration;
  renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  renderer.renderTargetMode = VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  renderer.pqToneMapping = true;
  renderer.peakDetection = peakDetection;
  renderer.toneMapMethods = VideoToneMapMethodCapability::BT2390;
  DisplayColorCapabilities display;
  display.generation = request.displayGeneration;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  VideoColorPolicySettings settings;
  settings.generation = request.settingsGeneration;
  settings.toneMapMethod = VideoToneMapMethod::BT2390;
  settings.toneMapParameter = 1.0F;
  settings.peakDetectionPreference =
      peakDetection ? VideoPeakDetectionPreference::ON : VideoPeakDetectionPreference::OFF;

  const auto policy = ResolveVideoColorPolicy({request.source, SourceScanMode::PROGRESSIVE},
                                              renderer, display, settings);
  request.disposition = policy.disposition;
  request.execution = policy.execution;
  request.safeFallbackExecution = policy.safeFallbackExecution;
  request.reason = policy.reason;
  request.processing = policy.processing;
  request.desiredOutput = policy.desiredOutput;
  return request;
}

QualifiedVideoExecution DirectExecution(const VideoColorRenderRequest& request)
{
  DirectVideoExecutionAuthorization direct;
  direct.identity = request.identity;
  direct.handle = request.handle;
  direct.source = request.source;
  direct.processing = request.processing;
  direct.desiredOutput = request.desiredOutput;
  direct.disposition = request.disposition;
  direct.execution = request.execution;
  direct.safeFallbackExecution = request.safeFallbackExecution;
  direct.reason = request.reason;
  direct.rendererGeneration = request.rendererGeneration;
  direct.rendererExecutionGeneration = request.rendererExecutionGeneration;
  direct.displayGeneration = request.displayGeneration;
  direct.settingsGeneration = request.settingsGeneration;
  direct.scanMode = request.scanMode;
  direct.visibleCrop = request.visibleCrop;
  direct.displayPeakLuminanceNits = request.displayPeakLuminanceNits;
  direct.outputEnvironment = request.outputEnvironment;
  return QualifiedVideoExecution::Direct(std::move(direct));
}

VulkanDevice MakeDevice()
{
  return VulkanDevice{Instance, Physical, Device, nullptr, 3, 4, Queue, Queue, Identity,
                      {VK_KHR_SWAPCHAIN_EXTENSION_NAME}};
}

VulkanLibplaceboProducerBundleRequest MakeRequest(VulkanDevice& device)
{
  VulkanLibplaceboProducerBundleRequest request;
  request.device = &device;
  request.backendApi = {CreateLog, DestroyLog, Import, DestroyVulkan};
  request.completionApi = {CreateCompletionSemaphore, DestroyCompletionSemaphore, QueueSubmit,
                           GetCounter};
  request.targetApi = {ImageApi(), Wrap, DestroyTexture, Release, Hold};
  request.executionApi = {Flush, CreateSemaphore, DestroySemaphore};
  request.rendererApi = {CreateRenderer, DestroyRenderer, Render, FlushRendererCache};
  return request;
}

RendererCompletionReconcileResult ReconcileAtIdentityLifetime(
    VulkanLibplaceboProducerBundle& bundle,
    const VideoPictureIdentity& presentationSource,
    const GuiCompositionColorDomain& color)
{
  return bundle.Reconcile(presentationSource,
                          VideoSourceLifetimeIdentity::FromPicture(presentationSource), color);
}
} // namespace

TEST(VulkanLibplaceboProducerBundleTest, ConstructsWithOneExactExecutionDomainAndAuthority)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();

  VulkanLibplaceboProducerBundleRequest request;
  request.device = &device;
  request.backendApi = {CreateLog, DestroyLog, Import, DestroyVulkan};
  request.completionApi = {CreateCompletionSemaphore, DestroyCompletionSemaphore, QueueSubmit,
                           GetCounter};
  request.targetApi = {{}, Wrap, DestroyTexture, Release, Hold};
  request.executionApi = {Flush, CreateSemaphore, DestroySemaphore};

  {
    auto result = VulkanLibplaceboProducerBundle::Create(request);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_NE(result.bundle, nullptr);
    EXPECT_EQ(state.importCalls, 1);
    EXPECT_EQ(result.bundle->Backend().ExecutionContext(), device.ExecutionContext());
    EXPECT_EQ(result.bundle->Backend().Snapshot().executionContext, device.ExecutionContext());
    EXPECT_EQ(result.bundle->ExecutionDomain().generation,
              device.ExecutionContext().contextGeneration);
    ASSERT_NE(result.bundle->CompletionProvider().Authority(), nullptr);
    EXPECT_EQ(result.bundle->CompletionProvider().Authority()->ExecutionContext(),
              device.ExecutionContext());
    EXPECT_EQ(result.bundle->ColorMode(),
              VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT);
  }
  EXPECT_EQ(state.destroyCalls, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     ReleaseRendererFrameDispatchesVulkanOnceAfterBorrowAndWorkComplete)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_EQ(created.status, VulkanLibplaceboProducerBundleStatus::SUCCESS);
  auto bundle = std::move(created.bundle);
  const auto backend = bundle->Backend().Snapshot();

  auto color = Request();
  const auto execution = QualifiedVideoExecution::Process(color);
  ASSERT_TRUE(execution.Handle());
  const auto resources =
      PresentationResourceSet::SinglePrimary(color.identity, *execution.Handle());
  const auto reservation =
      bundle->Slots().ReserveCurrentExecution(resources, backend.executionContext);
  ASSERT_TRUE(reservation.IsAccepted());

  CVulkanLibplaceboFrameImporter vulkanImporter(
      backend.gpu, backend.executionContext,
      VulkanLibplaceboFrameImportApi{nullptr, UnmapVulkanFrame, nullptr});
  DispatchCountingImporter softwareImporter{LibplaceboFrameImporterKind::SOFTWARE};
  DispatchCountingImporter vaapiImporter{LibplaceboFrameImporterKind::VAAPI};
  auto imported = VulkanImported(resources.primary, reinterpret_cast<pl_tex>(0x901));
  ASSERT_EQ(bundle->Slots().AttachImportedResource(reservation.handle, resources.primary,
                                                   backend.executionContext, imported,
                                                   vulkanImporter, backend),
            RendererSlotImportStatus::ACCEPTED);

  const RendererWorkIdentity work{reservation.handle, resources.primary, 1, {}};
  ASSERT_EQ(bundle->Slots().RegisterWorkForStructuralOwnership(work, backend.executionContext),
            RendererWorkTransitionStatus::ACCEPTED);
  auto borrow = bundle->Slots().AcquireImportedResourceBorrow(
      reservation.handle, resources.presentationIdentity, resources.primary,
      backend.executionContext);
  ASSERT_EQ(borrow.status, RendererSlotBorrowStatus::ACCEPTED);
  ASSERT_TRUE(borrow.borrow);

  ASSERT_EQ(bundle->RetireRendererFrame(*execution.Handle(), RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(*execution.Handle(), softwareImporter, vaapiImporter,
                                         &vulkanImporter),
            RendererReleaseStatus::PENDING);
  EXPECT_EQ(state.vulkanUnmapCalls, 0);
  EXPECT_EQ(softwareImporter.retireCalls, 0);
  EXPECT_EQ(vaapiImporter.retireCalls, 0);

  borrow.borrow->Reset();
  EXPECT_EQ(bundle->ReleaseRendererFrame(*execution.Handle(), softwareImporter, vaapiImporter,
                                         &vulkanImporter),
            RendererReleaseStatus::PENDING);
  EXPECT_EQ(state.vulkanUnmapCalls, 0);

  const auto slot =
      bundle->Slots().FindSlotForPresentation(*execution.Handle(), backend.executionContext);
  ASSERT_TRUE(slot);
  const auto snapshot = bundle->Slots().Snapshot(*slot);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->resourceStates.size(), 1U);
  ASSERT_EQ(snapshot->resourceStates[0].outstandingWork.size(), 1U);
  auto completion = snapshot->resourceStates[0].outstandingWork[0];
  completion.state = RendererCompletionState::COMPLETE;
  ASSERT_EQ(bundle->Slots().ReconcileWorkCompletion(completion),
            RendererWorkTransitionStatus::ACCEPTED);

  EXPECT_EQ(bundle->ReleaseRendererFrame(*execution.Handle(), softwareImporter, vaapiImporter,
                                         &vulkanImporter),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(state.vulkanUnmapCalls, 1);
  EXPECT_EQ(softwareImporter.retireCalls, 0);
  EXPECT_EQ(vaapiImporter.retireCalls, 0);
  EXPECT_FALSE(bundle->Slots().Snapshot(*slot));
  EXPECT_EQ(bundle->ReleaseRendererFrame(*execution.Handle(), softwareImporter, vaapiImporter,
                                         &vulkanImporter),
            RendererReleaseStatus::STALE_HANDLE);
  EXPECT_EQ(state.vulkanUnmapCalls, 1);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     VaapiExternalImageRetiresThroughItsOwnerAfterExactCompletion)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_EQ(created.status, VulkanLibplaceboProducerBundleStatus::SUCCESS);
  auto bundle = std::move(created.bundle);
  const auto backend = bundle->Backend().Snapshot();
  DispatchCountingImporter softwareImporter{LibplaceboFrameImporterKind::SOFTWARE};
  VaapiExternalImageImporter vaapiImporter;
  int sourceReleases{};

  struct Frame
  {
    QualifiedVideoExecution execution;
    PresentationResourceSet resources;
    RendererSlotHandle slot;
    RendererWorkIdentity work;
  };
  std::vector<Frame> frames;
  for (const auto [sequence, renderSlot, texture] :
       {std::tuple<uint64_t, int, uintptr_t>{19, 1, 0x901}, {20, 2, 0x902}})
  {
    auto color = Request();
    color.identity = {2, sequence, 3};
    color.handle = {renderSlot, sequence};
    color.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
    color.source.layout.pixelFormat = AV_PIX_FMT_NV12;
    color.source.layout.planeCount = 2;
    color.source.layout.sampleDepth = 8;
    color.source.layout.storageDepth = 8;
    const auto execution = QualifiedVideoExecution::Process(color);
    ASSERT_TRUE(execution.Handle());
    auto resources = PresentationResourceSet::SinglePrimary(color.identity, *execution.Handle());
    const auto reservation =
        bundle->Slots().ReserveCurrentExecution(resources, backend.executionContext);
    ASSERT_TRUE(reservation.IsAccepted());
    auto imported = VaapiExternalImageImported(
        resources.primary, backend.executionContext, reinterpret_cast<pl_tex>(texture),
        sourceReleases);
    ASSERT_EQ(bundle->Slots().AttachImportedResource(
                  reservation.handle, resources.primary, backend.executionContext, imported,
                  vaapiImporter, backend),
              RendererSlotImportStatus::ACCEPTED);
    EXPECT_EQ(imported.importer, LibplaceboFrameImporterKind::EXTERNAL_IMAGE);

    RendererWorkIdentity work{reservation.handle, resources.primary, sequence, {}};
    ASSERT_EQ(bundle->Slots().RegisterWorkForStructuralOwnership(work, backend.executionContext),
              RendererWorkTransitionStatus::ACCEPTED);
    ASSERT_EQ(bundle->RetireRendererFrame(*execution.Handle(),
                                          RendererRetirementReason::PRESENTATION_SUPERSEDED),
              RendererRetirementNotificationStatus::ACCEPTED);
    EXPECT_EQ(bundle->ReleaseRendererFrame(*execution.Handle(), softwareImporter, vaapiImporter),
              RendererReleaseStatus::PENDING);
    frames.push_back({execution, std::move(resources), reservation.handle, work});
  }

  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(vaapiImporter.retireCalls, 0);
  EXPECT_EQ(sourceReleases, 0);

  const auto completeWork = [&](const Frame& frame)
  {
    const auto snapshot = bundle->Slots().Snapshot(frame.slot);
    EXPECT_TRUE(snapshot);
    ASSERT_EQ(snapshot->resourceStates.size(), 1U);
    ASSERT_EQ(snapshot->resourceStates.front().outstandingWork.size(), 1U);
    EXPECT_EQ(snapshot->resourceStates.front().importerKind,
              LibplaceboFrameImporterKind::EXTERNAL_IMAGE);
    EXPECT_EQ(snapshot->resourceStates.front().retirementImporterKind,
              LibplaceboFrameImporterKind::VAAPI);
    auto completed = snapshot->resourceStates.front().outstandingWork.front();
    EXPECT_EQ(completed.state, RendererCompletionState::PENDING);
    completed.state = RendererCompletionState::COMPLETE;
    EXPECT_EQ(bundle->Slots().ReconcileWorkCompletion(completed),
              RendererWorkTransitionStatus::ACCEPTED);
  };

  completeWork(frames.front());
  EXPECT_EQ(bundle->ReleaseRendererFrame(*frames.front().execution.Handle(), softwareImporter,
                                         vaapiImporter),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(vaapiImporter.retireCalls, 1);
  EXPECT_EQ(vaapiImporter.lastInnerRealizerKind, LibplaceboFrameImporterKind::EXTERNAL_IMAGE);
  EXPECT_EQ(vaapiImporter.lastExecutionContext, backend.executionContext);
  EXPECT_EQ(sourceReleases, 1);

  EXPECT_EQ(bundle->ReleaseRendererFrame(*frames.back().execution.Handle(), softwareImporter,
                                         vaapiImporter),
            RendererReleaseStatus::PENDING);
  EXPECT_EQ(vaapiImporter.retireCalls, 1);
  completeWork(frames.back());
  EXPECT_EQ(bundle->ReleaseRendererFrame(*frames.back().execution.Handle(), softwareImporter,
                                         vaapiImporter),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(vaapiImporter.retireCalls, 2);
  EXPECT_EQ(sourceReleases, 2);
  EXPECT_FALSE(bundle->Slots().Snapshot(frames.front().slot));
  EXPECT_FALSE(bundle->Slots().Snapshot(frames.back().slot));
  EXPECT_EQ(bundle->ReleaseRendererFrame(*frames.front().execution.Handle(), softwareImporter,
                                         vaapiImporter),
            RendererReleaseStatus::STALE_HANDLE);

  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, ExecuteProductionUsesTheAssembledEntryPoint)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);

  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = Request();
  EXPECT_NE(color.rendererExecutionGeneration, Identity.contextGeneration);
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};

  const auto render = bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(render.work.IsValid());
  EXPECT_EQ(state.rendererCreateCalls, 1);
  EXPECT_EQ(state.rendererDestroyCalls, 0);
  ASSERT_NE(bundle->Target(), nullptr);
  EXPECT_EQ(bundle->Target()->Descriptor().format,
            LibplaceboRenderTargetFormat::FLOAT_RGBA_16);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
  const auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*bundle->Target());
  ASSERT_NE(physical, nullptr);
  const auto expectedImage = physical->ImageHandle();
  const auto expectedView = physical->ImageView();
  const auto expectedImageGeneration = physical->ImageGeneration();
  EXPECT_EQ(state.importAdmissionCalls, 1);
  EXPECT_EQ(state.sourceImportCalls, 1);
  EXPECT_EQ(state.renderCalls, 1);
  EXPECT_NE(state.submittedMarker, 0U);
  EXPECT_EQ(state.completionCounter, 0U);
  const auto pending = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                  GuiColorTransfer::LINEAR,
                                  GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(pending.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_TRUE(bundle->HasActiveTransaction());
  ASSERT_FALSE(bundle->Publication().Current());

  const auto blocked = bundle->ExecuteProduction(
      picture, execution, field, color, importer, 320, 180);
  EXPECT_EQ(blocked.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(blocked.rejectionPredicate, "EXECUTION_ALREADY_ACTIVE");
  EXPECT_EQ(blocked.rejectionBoundary,
            static_cast<uint16_t>(
                KODI::UTILS::FlightVideoInvalidRequestBoundary::PRODUCER_INITIAL_GUARD));

  state.completionCounter = 1;
  const auto complete = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                  GuiColorTransfer::LINEAR,
                                  GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_FALSE(bundle->HasActiveTransaction());
  EXPECT_EQ(state.rendererCreateCalls, 1);
  EXPECT_EQ(state.rendererDestroyCalls, 0)
      << "completed work may release its transaction adapter but retain the exact-domain renderer";
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.epoch, picture.identity.epoch);
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, picture.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->source.timelineGeneration,
            picture.identity.timelineGeneration);
  EXPECT_EQ(bundle->Publication().Current()->color.primaries, GuiColorPrimaries::BT709);
  EXPECT_EQ(bundle->Publication().Current()->color.transfer, GuiColorTransfer::LINEAR);
  EXPECT_TRUE(bundle->Publication().Current()->referenceWhiteIsSdr);
  EXPECT_TRUE(bundle->Publication().Current()->alphaOpaque);
  EXPECT_EQ(bundle->Publication().Current()->image, expectedImage);
  EXPECT_EQ(bundle->Publication().Current()->consumerImageView, expectedView);
  EXPECT_EQ(bundle->Publication().Current()->targetGeneration, targetGeneration);
  EXPECT_EQ(bundle->Publication().Current()->imageGeneration, expectedImageGeneration);
  const auto duplicate = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                  GuiColorTransfer::LINEAR,
                                  GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(duplicate.status, RendererCompletionReconcileStatus::STALE_CONTEXT);
  EXPECT_EQ(bundle->Publication().Current()->image, expectedImage);

  auto colorB = Request();
  colorB.identity = {1, 2, 4};
  VideoPicture pictureB;
  pictureB.identity = colorB.identity;
  pictureB.sourceColorState = colorB.source;
  const auto executionB = QualifiedVideoExecution::Process(colorB);
  const auto renderB = bundle->ExecuteProduction(
      pictureB, executionB, field, colorB, importer, 320, 180);
  ASSERT_EQ(renderB.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(state.rendererCreateCalls, 1)
      << "the second operation in the same runtime/device lifetime must reuse the renderer";
  EXPECT_EQ(state.rendererDestroyCalls, 0);
  EXPECT_EQ(state.rendererFlushCalls, 1)
      << "the renderer's temporal cache must reset on the source timeline change";
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGenerationB = bundle->Target()->Descriptor().identity.targetGeneration;
  EXPECT_NE(targetGenerationB, targetGeneration);
  const auto markerB = state.submittedMarker;
  state.completionCounter = markerB;
  const auto completeB = ReconcileAtIdentityLifetime(
      *bundle, pictureB.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                   GuiColorTransfer::LINEAR,
                                   GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(completeB.status, RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, pictureB.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->targetGeneration, targetGenerationB);
  bundle.reset();
  EXPECT_EQ(state.rendererDestroyCalls, 1)
      << "the renderer is destroyed once when its owning producer bundle ends";
  EXPECT_EQ(importer.releases, 2);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     ExecuteProductionCarriesExactBobOutputOperationIntoRendererWork)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;

  auto color = Request();
  color.scanMode = SourceScanMode::INTERLACED;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  color.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, color.identity, 2'000'000);
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;

  const RendererFieldRealizationIdentity field{RendererFieldSelection::TOP,
                                                RendererFieldPass::FIELD0};
  const auto rendered = bundle->ExecuteProduction(
      picture, QualifiedVideoExecution::Process(color), field, color, importer, 320, 180, 47);
  ASSERT_EQ(rendered.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(rendered.work.fieldRealization.outputOperation);
  const auto expected = MakeVideoFieldOutputOperationIdentity(
      color.fieldRequirement, picture.identity, color.rendererExecutionGeneration, 47, 0);
  ASSERT_TRUE(expected);
  EXPECT_EQ(rendered.work.fieldRealization.outputOperation, expected);
  EXPECT_EQ(rendered.work.fieldRealization.pass, RendererFieldPass::FIELD0);
  EXPECT_EQ(rendered.work.fieldRealization.field, RendererFieldSelection::TOP);
  EXPECT_EQ(rendered.work.resource.primaryHandle, color.handle);
  EXPECT_EQ(state.renderCalls, 1U);

  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     ExecuteProductionRejectsFieldOutputWhoseParityDisagreesWithQualifiedSample)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;

  auto color = Request();
  color.scanMode = SourceScanMode::INTERLACED;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  color.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, color.identity, 2'000'000);
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;

  const RendererFieldRealizationIdentity mismatched{RendererFieldSelection::BOTTOM,
                                                     RendererFieldPass::FIELD0};
  const auto rejected = bundle->ExecuteProduction(
      picture, QualifiedVideoExecution::Process(color), mismatched, color, importer, 320, 180, 47);
  EXPECT_EQ(rejected.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(rejected.rejectionPredicate, "FIELD_OUTPUT_OPERATION_NOT_QUALIFIED");
  EXPECT_EQ(state.renderCalls, 0U);

  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     ExecutesAndPublishesBothBobOperationsBeforeRetiringTheirSharedSource)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  request.targetPoolCapacity = 2;
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;

  auto color = Request();
  color.scanMode = SourceScanMode::INTERLACED;
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  color.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(25, 1, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, color.identity, 2'000'000);
  ASSERT_TRUE(color.fieldRequirement.HasCompleteRequiredFieldFacts());
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;

  const auto field0Operation = MakeVideoFieldOutputOperationIdentity(
      color.fieldRequirement, picture.identity, color.rendererExecutionGeneration,
      47, 0);
  const auto field1Operation = MakeVideoFieldOutputOperationIdentity(
      color.fieldRequirement, picture.identity, color.rendererExecutionGeneration,
      47, 1);
  ASSERT_TRUE(field0Operation);
  ASSERT_TRUE(field1Operation);
  EXPECT_TRUE(field0Operation->sample.IsTopField());
  EXPECT_FALSE(field1Operation->sample.IsTopField());
  EXPECT_EQ(field0Operation->sample.timestamp, color.fieldRequirement.fieldTimestamps->fields[0]);
  EXPECT_EQ(field1Operation->sample.timestamp, color.fieldRequirement.fieldTimestamps->fields[1]);
  EXPECT_LT(field0Operation->sample.timestamp.ticks, field1Operation->sample.timestamp.ticks);

  const auto execution = QualifiedVideoExecution::Process(color);
  const GuiCompositionColorDomain outputColor{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                               GuiColorTransfer::LINEAR,
                                               GuiColorDomainQualification::QUALIFIED};
  const RendererFieldRealizationIdentity field0{RendererFieldSelection::TOP,
                                                 RendererFieldPass::FIELD0,
                                                 field0Operation};
  const auto first = bundle->ExecuteProduction(picture, execution, field0, color, importer,
                                                320, 180, 47);
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(first.work.fieldRealization.outputOperation, field0Operation);
  const auto firstMarker = state.submittedMarker;
  ASSERT_NE(firstMarker, 0U);
  state.completionCounter = firstMarker;
  const auto firstCompletion = ReconcileAtIdentityLifetime(*bundle, picture.identity, outputColor);
  ASSERT_EQ(firstCompletion.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_EQ(importer.releases, 0)
      << "FIELD0 completion does not retire the decoded source while FIELD1 still needs it";
  EXPECT_EQ(bundle->Slots().FindSlotsForPresentation(color.handle, device.ExecutionContext()).size(),
            1U);
  const auto* firstTarget = bundle->Publication().FindExact(picture.identity, *field0Operation);
  ASSERT_NE(firstTarget, nullptr);
  const auto firstTargetGeneration = firstTarget->targetGeneration;
  const auto firstImageGeneration = firstTarget->imageGeneration;
  const auto firstImage = firstTarget->image;

  const RendererFieldRealizationIdentity field1{RendererFieldSelection::BOTTOM,
                                                 RendererFieldPass::FIELD1,
                                                 field1Operation};
  const auto second = bundle->ExecuteProduction(picture, execution, field1, color, importer,
                                                 320, 180, 47);
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(second.work.fieldRealization.outputOperation, field1Operation);
  EXPECT_EQ(second.work.slot, first.work.slot)
      << "FIELD1 deliberately borrows FIELD0's retained exact source slot";
  EXPECT_NE(second.work.workGeneration, first.work.workGeneration);
  const auto secondMarker = state.submittedMarker;
  ASSERT_GT(secondMarker, firstMarker);
  state.completionCounter = secondMarker;
  const auto secondCompletion = ReconcileAtIdentityLifetime(*bundle, picture.identity, outputColor);
  ASSERT_EQ(secondCompletion.status, RendererCompletionReconcileStatus::SUCCESS);

  const auto* publishedField0 = bundle->Publication().FindExact(picture.identity, *field0Operation);
  const auto* publishedField1 = bundle->Publication().FindExact(picture.identity, *field1Operation);
  ASSERT_NE(publishedField0, nullptr);
  ASSERT_NE(publishedField1, nullptr);
  EXPECT_EQ(publishedField0->source, picture.identity);
  EXPECT_EQ(publishedField1->source, picture.identity);
  EXPECT_EQ(publishedField0->fieldOutputOperation, field0Operation);
  EXPECT_EQ(publishedField1->fieldOutputOperation, field1Operation);
  EXPECT_NE(publishedField0->targetGeneration, publishedField1->targetGeneration);
  EXPECT_NE(publishedField0->imageGeneration, publishedField1->imageGeneration);
  EXPECT_NE(publishedField0->image, publishedField1->image);
  EXPECT_EQ(publishedField0->targetGeneration, firstTargetGeneration);
  EXPECT_EQ(publishedField0->imageGeneration, firstImageGeneration);
  EXPECT_EQ(publishedField0->image, firstImage);
  EXPECT_EQ(publishedField0->workTicket, publishedField1->workTicket);
  EXPECT_EQ(bundle->Publication().FindExact(picture.identity), nullptr)
      << "source-only lookup cannot choose a field output";
  EXPECT_EQ(state.sourceImportCalls, 1)
      << "both Bob passes consume the same imported decoded picture";
  EXPECT_EQ(importer.releases, 0)
      << "the original source stays imported while both field work records are live";
  ASSERT_EQ(bundle->Slots().FindSlotsForPresentation(color.handle, device.ExecutionContext()).size(),
            1U);

  ASSERT_EQ(bundle->RetireRendererFrame(color.handle, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->Publication().FindExact(picture.identity, *field0Operation), nullptr);
  EXPECT_EQ(bundle->Publication().FindExact(picture.identity, *field1Operation), nullptr);
  EXPECT_EQ(bundle->ReleaseRendererFrame(color.handle, importer, importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(importer.releases, 1)
      << "the shared import is released once, after both exact field operations are terminal";
  EXPECT_TRUE(bundle->Slots().FindSlotsForPresentation(color.handle, device.ExecutionContext()).empty());

  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     Profile81OptionalApplyReachesLibplaceboForItsExactDecodedPicture)
{
  State state;
  state.invokeContainmentHooks = true;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  SourceImporter importer;
  auto color = Profile81RpuPqRequest();
  ASSERT_TRUE(color.outputEnvironment);
  ++color.settingsGeneration;
  ASSERT_NE(color.settingsGeneration,
            color.outputEnvironment->settingsGeneration);
  ASSERT_TRUE(color.source.IsStructurallyValid());
  ASSERT_EQ(color.source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  ASSERT_EQ(color.source.dynamicMetadata.dolbyVisionRpu.status, DynamicMetadataStatus::VALID);
  ASSERT_EQ(color.processing.path, ProcessingPath::COLOR_PROCESSOR);
  ASSERT_EQ(color.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_APPLY);
  ASSERT_EQ(color.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  ASSERT_EQ(color.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  ASSERT_EQ(color.desiredOutput.mode, VideoOutputMode::HDR_PQ);
  ASSERT_TRUE(color.IsGenerationQualified());

  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};

  auto staleColor = color;
  ++staleColor.identity.sequence;
  const auto stale = bundle->ExecuteProduction(
      picture, QualifiedVideoExecution::Process(staleColor), field, staleColor, importer, 320, 180);
  EXPECT_EQ(stale.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(state.renderCalls, 0);
  EXPECT_EQ(state.sourceImportCalls, 0);
  EXPECT_FALSE(bundle->HasActiveTransaction());

  const auto render = bundle->ExecuteProduction(
      picture, QualifiedVideoExecution::Process(color), field, color, importer, 320, 180);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(render.work.IsValid());
  ASSERT_TRUE(render.completion.has_value());
  ASSERT_TRUE(render.outputDomainContainmentConfigured);
  ASSERT_TRUE(render.outputDomainContainment.IsOutputDomainQualified());
  EXPECT_NE(state.outputHookShaderSource.find("any(isnan(color.rgb))"), std::string::npos);
  EXPECT_NE(state.outputHookShaderSource.find("any(isinf(color.rgb))"), std::string::npos);
  EXPECT_NE(state.outputHookShaderSource.find("vec3(kodiPqMax, 0.0, kodiPqMax)"),
            std::string::npos);
  EXPECT_NE(state.outputHookShaderSource.find("clamp(color.rgb, vec3(0.0), vec3(kodiPqMax))"),
            std::string::npos);
  EXPECT_FALSE(render.outputDomainContainment.preTransferContainmentApplied);
  EXPECT_TRUE(render.outputDomainContainment.linearTargetContainmentApplied);
  EXPECT_EQ(render.outputDomainContainment.execution.presentation, color.identity);
  ASSERT_NE(bundle->Target(), nullptr);
  const uint64_t targetGeneration =
      bundle->Target()->Descriptor().identity.targetGeneration;
  EXPECT_EQ(render.outputDomainContainment.execution.targetGeneration, targetGeneration);
  EXPECT_EQ(render.outputDomainContainment.execution.operationGeneration,
            render.work.workGeneration);
  const auto envelope = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      render.outputDomainContainment);
  ASSERT_TRUE(envelope.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(envelope.diagnostics.failure);
  EXPECT_EQ(envelope.identity.kind,
            LinearSignalEnvelopePolicyKind::LIBPLACEBO_PQ_OUTPUT_DOMAIN_CONTAINED);
  EXPECT_FALSE(bundle->Publication().Current());

  const auto missingHookEvidence = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration);
  EXPECT_FALSE(missingHookEvidence.IsQualified());
  EXPECT_EQ(missingHookEvidence.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

  auto staleOutputEvidence = render.outputDomainContainment;
  ++staleOutputEvidence.execution.targetGeneration;
  const auto staleOutput = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      staleOutputEvidence);
  EXPECT_FALSE(staleOutput.IsQualified());
  EXPECT_FALSE(staleOutput.diagnostics.outputDomainContainmentIdentityMatches);

  auto staleWorkEvidence = render.outputDomainContainment;
  ++staleWorkEvidence.execution.operationGeneration;
  const auto staleWork = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      staleWorkEvidence);
  EXPECT_FALSE(staleWork.IsQualified());
  EXPECT_FALSE(staleWork.diagnostics.outputDomainContainmentIdentityMatches);

  auto outOfDomainEvidence = render.outputDomainContainment;
  outOfDomainEvidence.linearTargetMinimum = -0.001;
  const auto outOfDomain = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      outOfDomainEvidence);
  EXPECT_FALSE(outOfDomain.IsQualified());
  EXPECT_FALSE(outOfDomain.diagnostics.outputDomainContainmentRangeValid);

  outOfDomainEvidence = render.outputDomainContainment;
  outOfDomainEvidence.linearTargetMaximum = std::numeric_limits<double>::infinity();
  const auto nonFiniteDomain = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      outOfDomainEvidence);
  EXPECT_FALSE(nonFiniteDomain.IsQualified());
  EXPECT_FALSE(nonFiniteDomain.diagnostics.outputDomainContainmentRangeValid);

  auto unsupportedReshape = color;
  unsupportedReshape.source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
  const auto reshapeRejected = ResolveVideoSignalEnvelopePolicy(
      unsupportedReshape.source, unsupportedReshape, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      render.outputDomainContainment);
  EXPECT_FALSE(reshapeRejected.IsQualified());
  EXPECT_FALSE(reshapeRejected.diagnostics.routeRequiredReshapeValid);

  auto missingRpuSource = picture.sourceColorState;
  missingRpuSource.dynamicMetadata.dolbyVisionRpu = {};
  auto missingRpuRequest = color;
  missingRpuRequest.source = missingRpuSource;
  const auto missingRpu = ResolveVideoSignalEnvelopePolicy(
      missingRpuSource, missingRpuRequest, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      render.outputDomainContainment);
  EXPECT_FALSE(missingRpu.IsQualified());
  EXPECT_FALSE(missingRpu.diagnostics.routeRequiredDynamicMetadataValid);

  auto fallbackRequest = color;
  fallbackRequest.disposition = PolicyDisposition::SAFE_FALLBACK;
  fallbackRequest.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  fallbackRequest.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  const auto fallback = ResolveVideoSignalEnvelopePolicy(
      fallbackRequest.source, fallbackRequest, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      render.outputDomainContainment);
  EXPECT_FALSE(fallback.IsQualified());
  EXPECT_FALSE(fallback.diagnostics.routeAuthorizedProcessingOperation);

  auto mandatoryFel = color;
  mandatoryFel.source.dolbyVision->enhancementLayerPresent = true;
  mandatoryFel.source.dolbyVision->residualRequirement =
      DolbyVisionResidualRequirement::REQUIRED;
  mandatoryFel.source.dolbyVisionReshape.residualDisabled = false;
  const auto fel = ResolveVideoSignalEnvelopePolicy(
      mandatoryFel.source, mandatoryFel, render.reconstructionGain, 320, 180, true,
      targetGeneration, render.hdr10Containment, render.work.workGeneration,
      render.outputDomainContainment);
  EXPECT_FALSE(fel.IsQualified());
  EXPECT_FALSE(fel.diagnostics.routeNoMandatoryResidual);

  EXPECT_EQ(state.renderCalls, 1);
  EXPECT_TRUE(state.renderSawDolbyVision);
  EXPECT_EQ(state.renderedSourceSystem, PL_COLOR_SYSTEM_DOLBYVISION);
  EXPECT_EQ(state.renderedSourceTransfer, PL_COLOR_TRC_PQ);
  EXPECT_FLOAT_EQ(state.renderedDolbyVision.comp[0].pivots[0], 0.0F);
  EXPECT_FLOAT_EQ(state.renderedDolbyVision.comp[0].pivots[1], 1023.0F / 1024.0F);
  EXPECT_FLOAT_EQ(state.renderedDolbyVision.comp[0].poly_coeffs[0][1], 1.0F);
  EXPECT_EQ(state.renderedDolbyVision.nlq_active, false);
  EXPECT_EQ(state.renderedDolbyVision.nonlinear_offset[0], 0.0F);

  state.completionCounter = state.submittedMarker;
  const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, color.identity, hdrDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  const auto published = bundle->Publication().Current();
  ASSERT_TRUE(published);
  EXPECT_EQ(published->source.epoch, color.identity.epoch);
  EXPECT_EQ(published->source.sequence, color.identity.sequence);
  EXPECT_EQ(published->source.timelineGeneration, color.identity.timelineGeneration);
  EXPECT_TRUE(published->signalEnvelope.IsKnown());
  EXPECT_TRUE(published->signalEnvelope.IsAssociatedWith(targetGeneration));

  ASSERT_EQ(bundle->RetireRendererFrame(*render.work.resource.primaryHandle,
                                        RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(*render.work.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(importer.releases, 1);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     UnsupportedDolbyVisionParsedMappingPublishesQualifiedPqEnvelope)
{
  State state;
  state.invokeContainmentHooks = true;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  SourceImporter importer;
  auto color = Profile81RpuPqRequest();
  color.source.classification = VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
  color.source.dolbyVision->profile = 10;
  color.source.dynamicMetadata.dolbyVisionRpu.status = DynamicMetadataStatus::UNSUPPORTED;
  ASSERT_TRUE(color.source.IsStructurallyValid());
  ASSERT_FALSE(color.source.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());
  ASSERT_TRUE(color.source.dolbyVisionReshape.IsComplete());

  RendererColorCapabilities renderer;
  DisplayColorCapabilities display;
  VideoColorPolicySettings settings;
  static_cast<void>(Hdr10ContainedPqRequest(renderer, display, settings));
  renderer.dolbyVision = DolbyVisionProcessingCapability::RESIDUAL_FEL;
  const auto policy = ResolveVideoColorPolicy({color.source, SourceScanMode::PROGRESSIVE},
                                              renderer, display, settings);
  ASSERT_EQ(policy.disposition, PolicyDisposition::SUPPORTED);
  ASSERT_EQ(policy.execution, ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(policy.safeFallbackExecution, SafeFallbackExecution::NONE);
  ASSERT_EQ(policy.processing.path, ProcessingPath::COLOR_PROCESSOR);
  ASSERT_EQ(policy.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  ASSERT_EQ(policy.processing.dynamicMetadata, DynamicMetadataMode::PROCESS);
  ASSERT_EQ(policy.desiredOutput.encoding, OutputEncoding::PQ_BT2020);
  color.disposition = policy.disposition;
  color.execution = policy.execution;
  color.safeFallbackExecution = policy.safeFallbackExecution;
  color.reason = policy.reason;
  color.processing = policy.processing;
  color.desiredOutput = policy.desiredOutput;
  ASSERT_TRUE(color.IsGenerationQualified());

  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto render = bundle->ExecuteProduction(
      picture, QualifiedVideoExecution::Process(color), field, color, importer, 320, 180);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS) << render.rejectionPredicate;
  ASSERT_TRUE(render.completion);
  ASSERT_TRUE(state.renderSawDolbyVision);
  ASSERT_TRUE(render.outputDomainContainment.IsOutputDomainQualified());
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
  const auto resolve = [&](const VideoColorRenderRequest& candidate,
                           const VideoSignalContainmentQualification& evidence) {
    return ResolveVideoSignalEnvelopePolicy(
        candidate.source, candidate, render.reconstructionGain, 320, 180, true,
        targetGeneration, render.hdr10Containment, render.work.workGeneration, evidence);
  };
  const auto envelope = resolve(color, render.outputDomainContainment);
  ASSERT_TRUE(envelope.IsQualified())
      << "PARSED_MAPPING_ENVELOPE_REJECTED "
      << VideoSignalEnvelopeQualificationFailureName(envelope.diagnostics.failure);
  EXPECT_EQ(envelope.identity.kind,
            LinearSignalEnvelopePolicyKind::LIBPLACEBO_PQ_OUTPUT_DOMAIN_CONTAINED);
  EXPECT_TRUE(envelope.envelope.IsAssociatedWith(targetGeneration));
  EXPECT_FALSE(resolve(color, {}).IsQualified());
  auto stale = render.outputDomainContainment;
  ++stale.execution.operationGeneration;
  EXPECT_FALSE(resolve(color, stale).IsQualified());
  auto missingMapping = color;
  missingMapping.source.dolbyVisionReshape.status = DolbyVisionReshapeStatus::INVALID;
  EXPECT_FALSE(resolve(missingMapping, render.outputDomainContainment).IsQualified());
  auto missingLuminance = color;
  missingLuminance.source.dolbyVisionLuminance = {};
  EXPECT_FALSE(resolve(missingLuminance, render.outputDomainContainment).IsQualified());

  state.completionCounter = state.submittedMarker;
  const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, color.identity, hdrDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  const auto published = bundle->Publication().Current();
  ASSERT_TRUE(published);
  EXPECT_EQ(published->source, color.identity);
  EXPECT_TRUE(published->signalEnvelope.IsKnown());
  EXPECT_TRUE(published->signalEnvelope.IsAssociatedWith(targetGeneration));
  ASSERT_EQ(bundle->RetireRendererFrame(*render.work.resource.primaryHandle,
                                        RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(*render.work.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     Profile7FelImportsExactEnhancementAndRendersOneLayeredPqFrame)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  State state;
  state.invokeContainmentHooks = true;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  SourceImporter importer;

  RendererColorCapabilities rendererCapabilities;
  DisplayColorCapabilities displayCapabilities;
  VideoColorPolicySettings settings;
  auto color = Profile81RpuPqRequest();
  color.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  color.source.dolbyVision = {7, 9, 1, true, true,
                              DolbyVisionResidualRequirement::REQUIRED,
                              DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  color.source.dolbyVisionReshape.residualDisabled = false;
  color.source.dolbyVisionReshape.hasNlq = true;
  color.source.dolbyVisionReshape.horizontalPartitions = 1;
  color.source.dolbyVisionReshape.verticalPartitions = 1;
  color.source.dolbyVisionReshape.nlqPivots = {1, 2};
  for (auto& component : color.source.dolbyVisionReshape.nlq)
    component = {4, 2, 8, 6};
  color.processing.path = ProcessingPath::COLOR_PROCESSOR;
  color.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  color.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  color.disposition = PolicyDisposition::SUPPORTED;
  color.execution = ColorExecutionDisposition::QUALIFIED;
  color.safeFallbackExecution = SafeFallbackExecution::NONE;
  color.reason = PolicyReason::DV_RESIDUAL_REQUIRED;
  ASSERT_TRUE(color.IsGenerationQualified());
  ASSERT_TRUE(color.source.IsStructurallyValid());
  ASSERT_TRUE(IsS084DolbyVisionFelProcessingAdmitted(color));

  auto pool = std::make_shared<TestVideoPool>();
  TestVideoBuffer primaryBuffer{pool};
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceContributorIdentity = {color.identity.sequence,
                                       color.identity.timelineGeneration};
  picture.videoBuffer = &primaryBuffer;
  picture.sourceColorState = color.source;

  OwnedSecondaryVideoContributorFrame decodedEnhancement{av_frame_alloc()};
  ASSERT_NE(decodedEnhancement, nullptr);
  decodedEnhancement->format = AV_PIX_FMT_YUV420P10LE;
  decodedEnhancement->width = static_cast<int>(color.source.layout.decodedWidth);
  decodedEnhancement->height = static_cast<int>(color.source.layout.decodedHeight);
  ASSERT_EQ(av_frame_get_buffer(decodedEnhancement.get(), 32), 0);
  auto enhancement = SecondaryVideoContributorFrame::Create(
      picture.sourceContributorIdentity, std::move(decodedEnhancement), {}, color.source, 3);
  ASSERT_TRUE(enhancement.IsCreated());
  picture.enhancementContributor =
      std::make_shared<SecondaryVideoContributorFrame>(std::move(*enhancement.contributor));

  QualifiedVideoExecutionContributors contributors;
  contributors.primary = picture.sourceContributorIdentity;
  contributors.enhancement = EnhancedVideoContributorExecutionFacts{
      picture.enhancementContributor->GetIdentity(),
      picture.enhancementContributor->GetFacts().decoderEpoch,
      0.0,
      0.0,
      picture.enhancementContributor->GetColorState()};
  const auto execution = QualifiedVideoExecution::Process(color, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_EQ(execution.resources.auxiliary.requirement,
            QualifiedVideoResourceRequirement::REQUIRED);

  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  importer.secondaryAdmit = false;
  const auto missingEnhancement = bundle->ExecuteProduction(
      picture, execution, field, color, importer, 16, 8, 0, &importer);
  EXPECT_EQ(missingEnhancement.status, LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  EXPECT_EQ(missingEnhancement.rejectionPredicate, "FEL_SECONDARY_IMPORT_NOT_ADMITTED");
  EXPECT_EQ(state.renderCalls, 0);
  EXPECT_EQ(state.sourceRetireCalls, 1)
      << "the primary import is retired when the exact mandatory EL is rejected";
  importer.secondaryAdmit = true;

  const auto rendered = bundle->ExecuteProduction(picture, execution, field, color, importer, 16, 8,
                                                   0, &importer);
  ASSERT_EQ(rendered.status, LibplaceboOperationStatus::SUCCESS)
      << rendered.rejectionPredicate;
  ASSERT_TRUE(rendered.work.IsValid());
  ASSERT_TRUE(rendered.completion);
  EXPECT_EQ(state.sourceImportCalls, 2)
      << "one failed import attempt and one successful exact retry are expected";
  EXPECT_EQ(importer.secondaryImportCalls, 1);
  EXPECT_EQ(state.renderCalls, 1);
  EXPECT_TRUE(state.renderSawDolbyVision);
  EXPECT_TRUE(state.renderSawEnhancementLayer);

  state.completionCounter = state.submittedMarker;
  const auto* target = bundle->Target();
  const auto targetGeneration = target ? target->Descriptor().identity.targetGeneration : 0;
  const auto envelope = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, rendered.reconstructionGain, 16, 8, true,
      targetGeneration, rendered.hdr10Containment, rendered.work.workGeneration,
      rendered.outputDomainContainment);
  EXPECT_TRUE(envelope.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(envelope.diagnostics.failure)
      << " routeEvaluated=" << envelope.diagnostics.routeEligibilityEvaluated
      << " routeAuth=" << envelope.diagnostics.routeAuthorizedProcessingOperation
      << " metadata=" << envelope.diagnostics.routeRequiredDynamicMetadataValid
      << " reshape=" << envelope.diagnostics.routeRequiredReshapeValid
      << " noResidual=" << envelope.diagnostics.routeNoMandatoryResidual
      << " s084=" << envelope.diagnostics.routeMandatoryResidualFelQualified
      << " process=" << envelope.diagnostics.routeProcessingPathColorProcessor
      << " map=" << static_cast<int>(color.processing.colorMap.mode)
      << " targetMode=" << static_cast<int>(color.desiredOutput.renderTarget.mode);
  EXPECT_TRUE(envelope.diagnostics.routeMandatoryResidualFelQualified);
  auto invalidFel = color;
  invalidFel.source.dynamicMetadata.dolbyVisionRpu = {};
  const auto rejectedFelEnvelope = ResolveVideoSignalEnvelopePolicy(
      invalidFel.source, invalidFel, rendered.reconstructionGain, 16, 8, true,
      targetGeneration, rendered.hdr10Containment, rendered.work.workGeneration,
      rendered.outputDomainContainment);
  EXPECT_FALSE(rejectedFelEnvelope.IsQualified());
  EXPECT_FALSE(rejectedFelEnvelope.diagnostics.routeMandatoryResidualFelQualified);
  EXPECT_EQ(rejectedFelEnvelope.diagnostics.failure,
            VideoSignalEnvelopeQualificationFailure::ROUTE_UNSUPPORTED);
  const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  const auto completed = ReconcileAtIdentityLifetime(*bundle, picture.identity, hdrDomain);
  const auto publication = bundle->Publication().Current();
  EXPECT_NE(targetGeneration, 0U);
  ASSERT_EQ(bundle->RetireRendererFrame(*rendered.work.resource.primaryHandle,
                                        RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(*rendered.work.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);
  bundle.reset();
  g_state = nullptr;
  EXPECT_EQ(completed.status, RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(publication);
  EXPECT_EQ(publication->source, picture.identity);
  EXPECT_TRUE(publication->signalEnvelope.IsKnown());
  EXPECT_TRUE(publication->signalEnvelope.IsAssociatedWith(targetGeneration));
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(VulkanLibplaceboProducerBundleTest,
     Hdr10ContainmentEvidenceIsProducedOnlyAfterBothCurrentOperationHooks)
{
  State state;
  state.invokeContainmentHooks = true;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  auto created = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);

  RendererColorCapabilities rendererCapabilities;
  DisplayColorCapabilities displayCapabilities;
  VideoColorPolicySettings settings;
  auto color = Hdr10ContainedPqRequest(rendererCapabilities, displayCapabilities, settings);
  ASSERT_EQ(color.execution, ColorExecutionDisposition::QUALIFIED);
  ASSERT_EQ(color.processing.path, ProcessingPath::COLOR_PROCESSOR);
  EXPECT_FALSE(rendererCapabilities.peakDetection);
  EXPECT_FALSE(rendererCapabilities.pqToneMapping);
  EXPECT_TRUE(rendererCapabilities.hdr10SignalContainment);
  ASSERT_TRUE(color.IsGenerationQualified());

  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  SourceImporter importer;
  const auto field =
      RendererFieldRealizationIdentity{RendererFieldSelection::FULL, RendererFieldPass::FRAME};
  const auto render = bundle->ExecuteProduction(picture, QualifiedVideoExecution::Process(color),
                                                field, color, importer, 16, 8);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(render.work.IsValid());
  ASSERT_TRUE(render.completion.has_value());
  ASSERT_TRUE(render.hdr10Containment.IsValid());
  EXPECT_EQ(render.hdr10Containment.execution.presentation.sequence, color.identity.sequence);
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
  EXPECT_EQ(render.hdr10Containment.execution.targetGeneration, targetGeneration);
  EXPECT_EQ(render.hdr10Containment.execution.operationGeneration, render.work.workGeneration);

  const auto envelope = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 16, 8, true, targetGeneration,
      render.hdr10Containment, render.work.workGeneration);
  ASSERT_TRUE(envelope.IsQualified());
  EXPECT_TRUE(envelope.diagnostics.routeEligible);
  EXPECT_TRUE(envelope.diagnostics.containmentExecutionIdentityMatches);
  EXPECT_FALSE(bundle->Publication().Current());

  state.completionCounter = state.submittedMarker;
  const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, color.identity, hdrDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  const auto published = bundle->Publication().Current();
  ASSERT_TRUE(published);
  EXPECT_TRUE(published->signalEnvelope.IsKnown());
  EXPECT_TRUE(published->signalEnvelope.IsAssociatedWith(targetGeneration));
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, VaapiP010Hdr10ImportProducesKnownContainedSignalEnvelope)
{
  State state;
  state.invokeContainmentHooks = true;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);

  RendererColorCapabilities rendererCapabilities;
  DisplayColorCapabilities displayCapabilities;
  VideoColorPolicySettings settings;
  auto color = Hdr10ContainedPqRequest(rendererCapabilities, displayCapabilities, settings);
  color.source =
      BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_P010LE, color.source.encoding);
  color.source.classification = VideoSourceClassification::HDR10;
  color.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  ASSERT_TRUE(color.source.IsStructurallyValid());
  ASSERT_EQ(color.source.layout.sampleDepth, 10);
  ASSERT_EQ(color.source.layout.storageDepth, 16);
  ASSERT_EQ(color.source.layout.packing.bitShift, 6);
  ASSERT_EQ(color.source.layout.packing.alignment, VideoSamplePacking::MSB_ALIGNED);
  ASSERT_EQ(color.source.layout.pixelStructure.planeCount, 2);
  ASSERT_EQ(color.source.layout.pixelStructure.planes[0].componentCount, 1);
  ASSERT_EQ(color.source.layout.pixelStructure.planes[1].componentCount, 2);
  const auto decoded = DescribeDecodedImage(color.source.layout);
  ASSERT_TRUE(decoded);
  const auto importedDescription = DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(importedDescription);
  const auto qualifiedImport = ToQualifiedImportedLayout(*importedDescription);
  ASSERT_TRUE(qualifiedImport);
  ASSERT_TRUE(IsExactHardwareTenInSixteenP010Import(color.source, *qualifiedImport))
      << "layoutKind=" << static_cast<int>(qualifiedImport->importedTextureCount)
      << " planes=" << static_cast<int>(qualifiedImport->libplaceboPlaneCount)
      << " packing=" << static_cast<int>(qualifiedImport->packing.sampleDepth) << ':'
      << static_cast<int>(qualifiedImport->packing.storageDepth) << ':'
      << static_cast<int>(qualifiedImport->packing.bitShift) << ':'
      << static_cast<int>(qualifiedImport->packing.alignment)
      << " p0=" << static_cast<int>(qualifiedImport->planes[0].componentCount) << ':'
      << static_cast<int>(qualifiedImport->planes[0].widthShift) << ':'
      << static_cast<int>(qualifiedImport->planes[0].heightShift)
      << " p1=" << static_cast<int>(qualifiedImport->planes[1].componentCount) << ':'
      << static_cast<int>(qualifiedImport->planes[1].widthShift) << ':'
      << static_cast<int>(qualifiedImport->planes[1].heightShift);

  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  SourceImporter importer;
  importer.kind = LibplaceboFrameImporterKind::VAAPI;
  const auto field =
      RendererFieldRealizationIdentity{RendererFieldSelection::FULL, RendererFieldPass::FRAME};
  const auto render = bundle->ExecuteProduction(picture, QualifiedVideoExecution::Process(color),
                                                field, color, importer, 16, 8);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(render.work.IsValid());
  ASSERT_TRUE(render.reconstructionGain.IsValid());
  ASSERT_TRUE(render.hdr10Containment.IsValid());
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;

  state.completionCounter = state.submittedMarker;
  const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                            GuiColorTransfer::LINEAR,
                                            GuiColorDomainQualification::QUALIFIED};
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, color.identity, hdrDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  const auto published = bundle->Publication().Current();
  ASSERT_TRUE(published);
  EXPECT_TRUE(published->signalEnvelope.IsKnown());
  EXPECT_TRUE(published->signalEnvelope.IsAssociatedWith(targetGeneration));
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, Hdr10HookOmissionOrFailureNeverQualifiesEnvelope)
{
  for (const auto [missingStage, failedStage] :
       {std::pair{static_cast<int>(PL_HOOK_RGB), -1},
        std::pair{static_cast<int>(PL_HOOK_OUTPUT), -1},
        std::pair{-1, static_cast<int>(PL_HOOK_RGB)},
        std::pair{-1, static_cast<int>(PL_HOOK_OUTPUT)}, std::pair{-1, -1}})
  {
    State state;
    state.invokeContainmentHooks = missingStage != -1 || failedStage != -1;
    state.missingContainmentStage = missingStage;
    state.failedContainmentStage = failedStage;
    g_state = &state;
    auto device = MakeDevice();
    auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
    ASSERT_TRUE(created.Succeeded());
    auto bundle = std::move(created.bundle);
    RendererColorCapabilities rendererCapabilities;
    DisplayColorCapabilities displayCapabilities;
    VideoColorPolicySettings settings;
    auto color = Hdr10ContainedPqRequest(rendererCapabilities, displayCapabilities, settings);
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    SourceImporter importer;
    const auto field =
        RendererFieldRealizationIdentity{RendererFieldSelection::FULL, RendererFieldPass::FRAME};

    const auto render = bundle->ExecuteProduction(picture, QualifiedVideoExecution::Process(color),
                                                  field, color, importer, 16, 8);
    EXPECT_EQ(render.status, LibplaceboOperationStatus::BACKEND_ERROR);
    EXPECT_TRUE(render.completion.has_value());
    EXPECT_FALSE(render.hdr10Containment.IsValid());
    ASSERT_NE(bundle->Target(), nullptr);
    const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
    const auto decision = ResolveVideoSignalEnvelopePolicy(
        picture.sourceColorState, color, render.reconstructionGain, 16, 8, true, targetGeneration,
        render.hdr10Containment, render.work.workGeneration);
    EXPECT_FALSE(decision.IsQualified());
    EXPECT_FALSE(decision.envelope.IsKnown());
    EXPECT_EQ(decision.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

    state.completionCounter = state.submittedMarker;
    const GuiCompositionColorDomain hdrDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                              GuiColorTransfer::LINEAR,
                                              GuiColorDomainQualification::QUALIFIED};
    static_cast<void>(ReconcileAtIdentityLifetime(*bundle, color.identity, hdrDomain));
    const auto publication = bundle->Publication().Current();
    EXPECT_FALSE(publication && publication->signalEnvelope.IsKnown());
    bundle.reset();
    g_state = nullptr;
  }
}

TEST(VulkanLibplaceboProducerBundleTest,
     DirectOneToOneYuvRoutePublishesTheGeneratedLibplaceboFamilyEnvelope)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);

  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = YuvDirectRequest();
  RendererColorCapabilities rendererCapabilities;
  rendererCapabilities.generation = color.rendererGeneration;
  rendererCapabilities.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  rendererCapabilities.renderTargetMode = bundle->ColorMode();
  DisplayColorCapabilities displayCapabilities;
  displayCapabilities.generation = color.displayGeneration;
  displayCapabilities.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  VideoColorPolicySettings policySettings;
  policySettings.generation = color.settingsGeneration;
  const auto policy = ResolveVideoColorPolicy(
      {color.source, SourceScanMode::PROGRESSIVE}, rendererCapabilities, displayCapabilities,
      policySettings);
  ASSERT_EQ(policy.execution, ColorExecutionDisposition::DIRECT);
  color.processing = policy.processing;
  color.desiredOutput = policy.desiredOutput;
  color.disposition = policy.disposition;
  color.execution = policy.execution;
  color.safeFallbackExecution = policy.safeFallbackExecution;
  color.reason = policy.reason;
  EXPECT_EQ(color.desiredOutput.renderTarget.mode, bundle->ColorMode());
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = DirectExecution(color);
  ASSERT_TRUE(color.IsGenerationQualified());
  ASSERT_TRUE(execution.IsGenerationQualified());
  EXPECT_EQ(color.source.layout.sampleDepth, 10);
  EXPECT_EQ(color.source.layout.storageDepth, 16);
  EXPECT_EQ(color.source.layout.packing.sampleDepth, 10);
  EXPECT_EQ(color.source.layout.packing.storageDepth, 16);
  EXPECT_EQ(color.source.layout.packing.bitShift, 0);
  EXPECT_EQ(color.source.layout.packing.alignment, VideoSamplePacking::LSB_ALIGNED);
  EXPECT_EQ(color.source.layout.pixelStructure.organization, VideoSourcePixelOrganization::YUV);
  EXPECT_EQ(color.source.layout.pixelStructure.alpha.presence,
            VideoSourceAlphaPresence::ABSENT);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};

  const auto render = bundle->ExecuteProduction(picture, execution, field, color, importer, 16, 8);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(render.work.IsValid());
  ASSERT_TRUE(render.reconstructionGain.IsValid());
  EXPECT_NE(render.reconstructionGain.qualificationIdentity, 0U);

  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
  const auto envelopeDecision = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 16, 8, true,
      targetGeneration);
  ASSERT_TRUE(envelopeDecision.IsQualified());
  EXPECT_TRUE(envelopeDecision.diagnostics.targetOutputContractEvaluated);
  EXPECT_TRUE(envelopeDecision.diagnostics.targetOutputContractValid);
  EXPECT_TRUE(envelopeDecision.diagnostics.targetRenderTargetLinearComposition);
  EXPECT_TRUE(envelopeDecision.diagnostics.targetEnvironmentPresenceEvaluated);
  EXPECT_TRUE(envelopeDecision.diagnostics.sourceComponentGateEvaluated);
  EXPECT_TRUE(envelopeDecision.diagnostics.sourceComponentIntervalValid);
  EXPECT_TRUE(envelopeDecision.diagnostics.matrixRangeIntervalValid);
  EXPECT_TRUE(envelopeDecision.diagnostics.transferIntervalValid);
  EXPECT_TRUE(envelopeDecision.diagnostics.finalIntervalValid);

  state.completionCounter = state.submittedMarker;
  const auto complete = ReconcileAtIdentityLifetime(
      *bundle, picture.identity,
      {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
       GuiColorDomainQualification::QUALIFIED});
  ASSERT_EQ(complete.status, RendererCompletionReconcileStatus::SUCCESS);
  const auto published = bundle->Publication().Current();
  ASSERT_TRUE(published);
  ASSERT_TRUE(published->signalEnvelope.IsKnown());
  EXPECT_TRUE(published->signalEnvelope.IsAssociatedWith(published->targetGeneration));
  EXPECT_EQ(published->signalEnvelope.provenance,
            LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT);
  EXPECT_FLOAT_EQ(published->signalEnvelope.minimumLinearComponent, 0.0F);
  EXPECT_GT(published->signalEnvelope.maximumLinearComponent, 1.0F);
  EXPECT_TRUE(std::isfinite(published->signalEnvelope.maximumLinearComponent));
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     HardwareNv12DirectProducerPublishesKnownSourceEnvelopeAfterCompletion)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  auto color = HardwareNv12DirectRequest();
  RendererColorCapabilities rendererCapabilities;
  rendererCapabilities.generation = color.rendererGeneration;
  rendererCapabilities.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  rendererCapabilities.renderTargetMode = bundle->ColorMode();
  DisplayColorCapabilities displayCapabilities;
  displayCapabilities.generation = color.displayGeneration;
  displayCapabilities.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  VideoColorPolicySettings policySettings;
  policySettings.generation = color.settingsGeneration;
  const auto policy = ResolveVideoColorPolicy(
      {color.source, SourceScanMode::PROGRESSIVE}, rendererCapabilities, displayCapabilities,
      policySettings);
  ASSERT_EQ(policy.execution, ColorExecutionDisposition::DIRECT);
  color.processing = policy.processing;
  color.desiredOutput = policy.desiredOutput;
  color.disposition = policy.disposition;
  color.execution = policy.execution;
  color.safeFallbackExecution = policy.safeFallbackExecution;
  color.reason = policy.reason;
  SourceImporter importer;
  importer.kind = LibplaceboFrameImporterKind::VULKAN_FRAME;
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  picture.vulkanDecodedPicture = MakeVulkanDecodedNv12Picture();
  ASSERT_NE(picture.vulkanDecodedPicture, nullptr);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};

  ASSERT_TRUE(color.IsGenerationQualified());
  ASSERT_TRUE(DirectExecution(color).IsGenerationQualified());
  ASSERT_TRUE(IsExactHardwareEightInEightNV12Representation(color.source,
                                                             color.importedLayout));
  const auto render = bundle->ExecuteProduction(picture, DirectExecution(color), field, color,
                                                importer, 16, 8);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS)
      << "status=" << static_cast<int>(render.status)
      << " rejection=" << render.rejectionPredicate
      << " boundary=" << render.rejectionBoundary;
  ASSERT_TRUE(render.work.IsValid());
  ASSERT_TRUE(render.reconstructionGain.IsValid());
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;
  const auto envelope = ResolveVideoSignalEnvelopePolicy(
      picture.sourceColorState, color, render.reconstructionGain, 16, 8, true,
      targetGeneration, {}, render.work.workGeneration);
  ASSERT_TRUE(envelope.IsQualified())
      << VideoSignalEnvelopeQualificationFailureName(envelope.diagnostics.failure);
  ASSERT_TRUE(envelope.envelope.IsKnown());

  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(
                *bundle, picture.identity,
                {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                 GuiColorDomainQualification::QUALIFIED})
                .status,
            RendererCompletionReconcileStatus::SUCCESS);
  const auto publication = bundle->Publication().Current();
  ASSERT_TRUE(publication);
  EXPECT_EQ(publication->source, picture.identity);
  EXPECT_TRUE(publication->signalEnvelope.IsKnown());
  EXPECT_TRUE(publication->signalEnvelope.IsAssociatedWith(publication->targetGeneration));
  EXPECT_EQ(publication->signalEnvelope.provenance,
            LinearSignalEnvelopeProvenance::PROVEN_BY_PRODUCER_CONTRACT);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, SeekTimelineRevocationContainsStaleCompletion)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = Request();
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);

  auto nextSource = picture.identity;
  ++nextSource.sequence;
  ++nextSource.timelineGeneration;
  const auto pending = ReconcileAtIdentityLifetime(
      *bundle, nextSource, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                            GuiColorTransfer::LINEAR,
                            GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(pending.status, RendererCompletionReconcileStatus::PENDING);
  state.completionCounter = state.submittedMarker;
  const auto complete = ReconcileAtIdentityLifetime(
      *bundle, nextSource, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                            GuiColorTransfer::LINEAR,
                            GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_FALSE(bundle->HasActiveTransaction());
  EXPECT_FALSE(bundle->TargetPool().HasUnresolved());
  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     CompletionPublishesWhenReplacementGraphUsesUnchangedCanonicalLifetime)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;

  auto color = Request();
  color.identity = {3, 35, 3};
  color.handle = {0, 35};
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);

  // A newly published graph must start with the manager's already-current
  // lifetime. Completion of a frame from that unchanged epoch/timeline is
  // current and may publish normally.
  state.completionCounter = state.submittedMarker;
  const GuiCompositionColorDomain colorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  const auto completed = ReconcileAtIdentityLifetime(*bundle, {3, 34, 3}, colorDomain);
  EXPECT_EQ(completed.status, RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.epoch, picture.identity.epoch);
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, picture.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->source.timelineGeneration,
            picture.identity.timelineGeneration);
  EXPECT_FALSE(bundle->HasActiveTransaction());

  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     CompletedSuccessorPublishesWhilePresentationLagsWithinTheSameSourceLifetime)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = Request();
  color.identity = {1, 401, 23};
  color.handle = {0, 401};
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);

  // The presentation is still showing N while the producer finishes N+1.
  // Both identities belong to the same decoded epoch and seek timeline.
  auto presentedN = picture.identity;
  --presentedN.sequence;
  const GuiCompositionColorDomain colorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, presentedN, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_TRUE(bundle->TargetPool().HasUnresolved());

  state.completionCounter = state.submittedMarker;
  const auto complete = ReconcileAtIdentityLifetime(*bundle, presentedN, colorDomain);
  EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  // The publication names the exact rendered source N+1, not the older
  // currently presented source N used only as lifetime evidence.
  EXPECT_EQ(bundle->Publication().Current()->source.epoch, picture.identity.epoch);
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, picture.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->source.timelineGeneration,
            picture.identity.timelineGeneration);
  EXPECT_FALSE(bundle->HasActiveTransaction());

  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     CompletedSuccessorPublishesWithMultipleFramePresentationLag)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = Request();
  color.identity = {1, 420, 24};
  color.handle = {0, 420};
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);

  auto presentedN = picture.identity;
  presentedN.sequence -= 2;
  const GuiCompositionColorDomain colorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};
  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, presentedN, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  state.completionCounter = state.submittedMarker;
  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, presentedN, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, picture.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->source.timelineGeneration,
            picture.identity.timelineGeneration);
  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     StalePresentationCannotAuthorizeCompletionAfterCanonicalSeekTimelineAdvance)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  auto color = Request();
  color.identity = {3, 33, 3};
  color.handle = {0, 33};
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto render =
      bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180);
  ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
  auto* const target = bundle->Target();
  ASSERT_NE(target, nullptr);
  const GuiCompositionColorDomain colorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};

  // Seek timeline invalidation and decoder epoch advancement are delivered
  // before any new picture is submitted. Presentation remains absent/stale.
  const VideoPictureIdentity stalePresentation{3, 32, 3};
  const VideoSourceLifetimeIdentity timelineInvalidatedLifetime{3, 4};
  const VideoSourceLifetimeIdentity decoderInvalidatedLifetime{4, 4};
  EXPECT_EQ(bundle->Reconcile(stalePresentation, timelineInvalidatedLifetime, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(bundle->TargetPool().Find(render.work), target);
  EXPECT_FALSE(bundle->Publication().Current());

  EXPECT_EQ(bundle->Reconcile(stalePresentation, decoderInvalidatedLifetime, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(bundle->TargetPool().Find(render.work), target);
  EXPECT_FALSE(bundle->Publication().Current());

  state.completionCounter = state.submittedMarker;
  const auto completed =
      bundle->Reconcile(stalePresentation, decoderInvalidatedLifetime, colorDomain);

  // Completion after both invalidations must be contained and reclaim exactly
  // the old target even though presentation still names 3:32:3.
  EXPECT_EQ(completed.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_FALSE(bundle->HasActiveTransaction());
  EXPECT_FALSE(bundle->TargetPool().HasUnresolved());
  EXPECT_EQ(bundle->TargetPool().Find(render.work), nullptr);
  EXPECT_EQ(bundle->Reconcile(stalePresentation, decoderInvalidatedLifetime, colorDomain).status,
            RendererCompletionReconcileStatus::STALE_CONTEXT);

  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     RevokedPendingTimelineCompletionIsContainedAndReclaimsExactTargetOnce)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  request.targetPoolCapacity = 2;
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const GuiCompositionColorDomain colorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};

  auto colorN = Request();
  colorN.identity = {1, 218, 7};
  colorN.handle = {0, 218};
  VideoPicture pictureN;
  pictureN.identity = colorN.identity;
  pictureN.sourceColorState = colorN.source;
  const auto executionN = QualifiedVideoExecution::Process(colorN);
  const auto renderN =
      bundle->ExecuteProduction(pictureN, executionN, field, colorN, importer, 320, 180);
  ASSERT_EQ(renderN.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(bundle->HasActiveTransaction());
  auto* const oldTarget = bundle->Target();
  ASSERT_NE(oldTarget, nullptr);
  const auto oldWork = renderN.work;
  const auto oldTargetIdentity = oldTarget->Descriptor().identity;

  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, colorN.identity, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_TRUE(bundle->TargetPool().HasUnresolved());
  EXPECT_EQ(bundle->TargetPool().Find(oldWork), oldTarget);

  // Two invalidations before completion must both revoke publication authority
  // without reclaiming the still-used target early.
  const VideoPictureIdentity timelineN1{1, 235, 8};
  const VideoPictureIdentity timelineN2{1, 236, 9};
  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, timelineN1, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, timelineN2, colorDomain).status,
            RendererCompletionReconcileStatus::PENDING);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_EQ(bundle->TargetPool().Find(oldWork), oldTarget);

  state.completionCounter = state.submittedMarker;
  const auto revoked = ReconcileAtIdentityLifetime(*bundle, timelineN2, colorDomain);
  EXPECT_EQ(revoked.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_EQ(revoked.completed, 1U);
  EXPECT_EQ(revoked.contained, 1U);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_FALSE(bundle->HasActiveTransaction());
  EXPECT_FALSE(bundle->TargetPool().HasUnresolved());
  EXPECT_EQ(bundle->TargetPool().Find(oldWork), nullptr);
  EXPECT_FALSE(bundle->TargetPool().RequestRelease(oldWork));

  // Reconciliation after terminalization must not re-release or republish the
  // revoked work.
  const auto afterTerminal = ReconcileAtIdentityLifetime(*bundle, timelineN2, colorDomain);
  EXPECT_EQ(afterTerminal.status, RendererCompletionReconcileStatus::STALE_CONTEXT);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_FALSE(bundle->TargetPool().HasUnresolved());

  // Target A is already reclaimed, but the renderer's source-frame slot has
  // its own retirement lifetime. Release that exact old slot before testing
  // the producer's remaining bounded capacity with post-seek frames.
  ASSERT_TRUE(oldWork.resource.primaryHandle);
  EXPECT_EQ(bundle->RetireRendererFrame(*oldWork.resource.primaryHandle,
                                         RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(*oldWork.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);

  auto submitAndComplete = [&](uint64_t sequence, uint64_t timeline, uint64_t handleGeneration) {
    auto color = Request();
    color.identity = {1, sequence, timeline};
    color.handle = {0, handleGeneration};
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    const auto execution = QualifiedVideoExecution::Process(color);
    const auto render =
        bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180);
    EXPECT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
    if (render.status != LibplaceboOperationStatus::SUCCESS)
      return std::pair<RendererWorkIdentity, LibplaceboRenderTargetIdentity>{};
    auto* const target = bundle->Target();
    EXPECT_NE(target, nullptr);
    if (!target)
      return std::pair<RendererWorkIdentity, LibplaceboRenderTargetIdentity>{};
    const auto targetIdentity = target->Descriptor().identity;
    auto presented = picture.identity;
    --presented.sequence;
    state.completionCounter = state.submittedMarker;
    EXPECT_EQ(ReconcileAtIdentityLifetime(*bundle, presented, colorDomain).status,
              RendererCompletionReconcileStatus::SUCCESS);
    EXPECT_TRUE(bundle->Publication().Current());
    EXPECT_EQ(bundle->Publication().Current()->source.sequence, picture.identity.sequence);
    EXPECT_EQ(bundle->Publication().Current()->source.timelineGeneration, timeline);
    EXPECT_EQ(bundle->TargetPool().Find(render.work), target);
    return std::pair<RendererWorkIdentity, LibplaceboRenderTargetIdentity>{render.work,
                                                                          targetIdentity};
  };

  const auto frameN1 = submitAndComplete(237, 9, 237);
  ASSERT_TRUE(frameN1.first.IsValid());
  EXPECT_EQ(frameN1.second, oldTargetIdentity);
  const auto frameN1b = submitAndComplete(238, 9, 238);
  ASSERT_TRUE(frameN1b.first.IsValid());
  EXPECT_NE(frameN1b.second, frameN1.second);

  for (const auto& work : {frameN1.first, frameN1b.first})
  {
    ASSERT_TRUE(work.resource.primaryHandle);
    EXPECT_EQ(bundle->RetireRendererFrame(*work.resource.primaryHandle,
                                           RendererRetirementReason::SHUTDOWN),
              RendererRetirementNotificationStatus::ACCEPTED);
    EXPECT_EQ(bundle->ReleaseRendererFrame(*work.resource.primaryHandle, importer, importer),
              RendererReleaseStatus::RELEASED);
  }
  bundle.reset();
  EXPECT_EQ(importer.releases, 3);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, RetiredRendererSlotsRecycleForThirdProductionFrame)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto colorDomain =
      GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};

  auto executeAndComplete = [&](uint64_t sequence, uint64_t handleGeneration) {
    auto color = Request();
    color.identity.sequence = sequence;
    color.handle = {0, handleGeneration};
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    const auto execution = QualifiedVideoExecution::Process(color);
    const auto render =
        bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180);
    EXPECT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
    if (render.status != LibplaceboOperationStatus::SUCCESS)
      return RenderFrameHandle{};
    state.completionCounter = state.submittedMarker;
    const auto complete = ReconcileAtIdentityLifetime(*bundle, picture.identity, colorDomain);
    EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::SUCCESS);
    EXPECT_TRUE(bundle->Publication().Current());
    return *render.work.resource.primaryHandle;
  };

  const auto handleA = executeAndComplete(2, 4);
  const auto handleB = executeAndComplete(3, 5);
  ASSERT_TRUE(handleA.HasGeneration());
  ASSERT_TRUE(handleB.HasGeneration());
  EXPECT_NE(handleA, handleB);

  EXPECT_EQ(bundle->RetireRendererFrame(handleA, RendererRetirementReason::PRESENTATION_SUPERSEDED),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(handleA, importer, importer),
            RendererReleaseStatus::RELEASED);

  auto colorC = Request();
  colorC.identity.sequence = 4;
  colorC.handle = {0, 6};
  VideoPicture pictureC;
  pictureC.identity = colorC.identity;
  pictureC.sourceColorState = colorC.source;
  const auto executionC = QualifiedVideoExecution::Process(colorC);
  const auto renderC =
      bundle->ExecuteProduction(pictureC, executionC, field, colorC, importer, 320, 180);
  ASSERT_EQ(renderC.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_NE(*renderC.work.resource.primaryHandle, handleA);

  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureC.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);

  EXPECT_EQ(bundle->RetireRendererFrame(handleB, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(handleB, importer, importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(bundle->RetireRendererFrame(*renderC.work.resource.primaryHandle,
                                         RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(*renderC.work.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);
  bundle.reset();
  EXPECT_EQ(importer.releases, 3);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, RetiredPublicationTargetRecyclesAtCapacityOne)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  request.targetPoolCapacity = 1;
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto colorDomain =
      GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};

  auto colorA = Request();
  VideoPicture pictureA;
  pictureA.identity = colorA.identity;
  pictureA.sourceColorState = colorA.source;
  const auto executionA = QualifiedVideoExecution::Process(colorA);
  const auto renderA =
      bundle->ExecuteProduction(pictureA, executionA, field, colorA, importer, 320, 180);
  ASSERT_EQ(renderA.status, LibplaceboOperationStatus::SUCCESS);
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureA.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());

  const auto frameA = *renderA.work.resource.primaryHandle;
  EXPECT_EQ(bundle->RetireRendererFrame(frameA, RendererRetirementReason::PRESENTATION_SUPERSEDED),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(frameA, importer, importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(importer.releases, 1);

  auto colorB = Request();
  colorB.identity.sequence = 3;
  colorB.handle = {0, 5};
  VideoPicture pictureB;
  pictureB.identity = colorB.identity;
  pictureB.sourceColorState = colorB.source;
  const auto executionB = QualifiedVideoExecution::Process(colorB);
  const auto renderB =
      bundle->ExecuteProduction(pictureB, executionB, field, colorB, importer, 320, 180);
  ASSERT_EQ(renderB.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(state.sourceImportCalls, 2);
  EXPECT_EQ(importer.releases, 1);
  EXPECT_EQ(state.submittedMarker, 2U);
  EXPECT_FALSE(bundle->Publication().Current());
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureB.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, pictureB.identity.sequence);
  EXPECT_EQ(bundle->RetireRendererFrame(*renderB.work.resource.primaryHandle,
                                         RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  EXPECT_EQ(bundle->ReleaseRendererFrame(*renderB.work.resource.primaryHandle, importer, importer),
            RendererReleaseStatus::RELEASED);
  bundle.reset();
  EXPECT_EQ(importer.releases, 2);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     TargetCapacityBackpressureRetainsDecodedSourceForRetryAndSuccessor)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto request = MakeRequest(device);
  request.targetPoolCapacity = 2; // Two renderer frames; four targets allow two Bob outputs each.
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  ASSERT_EQ(bundle->TargetPool().Capacity(), 4U);
  SourceImporter importer;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto colorDomain = GuiCompositionColorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};

  struct HeldTargetUse
  {
    LibplaceboRenderTargetResource* target{};
    LibplaceboRenderTargetIdentity targetIdentity;
    RendererWorkIdentity work;
    RendererPresentationUseIdentity use;
  };
  const auto holdUseAndReleaseSource = [&](const auto& rendered,
                                           const VideoPictureIdentity& source,
                                           uint64_t useValue) -> std::optional<HeldTargetUse> {
    auto* const target = bundle->TargetPool().Find(rendered.work);
    if (!target || !target->CurrentContent())
      return std::nullopt;
    const RendererPresentationUseIdentity use{
        source, rendered.work, target->CurrentContent()->identity,
        target->Descriptor().identity, Identity, useValue};
    if (target->ReservePresentationUse(use) != LibplaceboRenderTargetStatus::SUCCESS ||
        target->SubmitPresentationUse(use, true) != LibplaceboRenderTargetStatus::SUCCESS)
      return std::nullopt;
    bundle->TargetPool().MarkPresentationUse(rendered.work);
    const auto frame = rendered.work.resource.primaryHandle;
    if (!frame ||
        bundle->RetireRendererFrame(*frame, RendererRetirementReason::PRESENTATION_SUPERSEDED) !=
            RendererRetirementNotificationStatus::ACCEPTED ||
        bundle->ReleaseRendererFrame(*frame, importer, importer) != RendererReleaseStatus::RELEASED)
      return std::nullopt;
    return HeldTargetUse{target, target->Descriptor().identity, rendered.work, use};
  };
  const auto produceHeldSource = [&](uint64_t sequence, int handleIndex, uint64_t handleGeneration,
                                     uint64_t useValue) -> std::optional<HeldTargetUse> {
    auto color = Request();
    color.identity = {1, sequence, 3};
    color.handle = {handleIndex, handleGeneration};
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    const auto rendered = bundle->ExecuteProduction(
        picture, QualifiedVideoExecution::Process(color), field, color, importer, 320, 180);
    if (rendered.status != LibplaceboOperationStatus::SUCCESS)
      return std::nullopt;
    state.completionCounter = state.submittedMarker;
    if (ReconcileAtIdentityLifetime(*bundle, picture.identity, colorDomain).status !=
        RendererCompletionReconcileStatus::SUCCESS)
      return std::nullopt;
    return holdUseAndReleaseSource(rendered, picture.identity, useValue);
  };

  // Fill three of the four physical targets with distinct exact presentation uses.
  // Releasing each decoded source frees its renderer slot but cannot free its target.
  const auto heldA = produceHeldSource(2, 0, 4, 301);
  ASSERT_TRUE(heldA);
  const auto heldX = produceHeldSource(3, 1, 5, 302);
  ASSERT_TRUE(heldX);
  const auto heldY = produceHeldSource(4, 0, 6, 303);
  ASSERT_TRUE(heldY);

  // B occupies the fourth target and remains the current completed publication.
  auto colorB = Request();
  colorB.identity = {1, 5, 3};
  colorB.handle = {1, 7};
  VideoPicture pictureB;
  pictureB.identity = colorB.identity;
  pictureB.sourceColorState = colorB.source;
  const auto renderB = bundle->ExecuteProduction(
      pictureB, QualifiedVideoExecution::Process(colorB), field, colorB, importer, 320, 180);
  ASSERT_EQ(renderB.status, LibplaceboOperationStatus::SUCCESS);
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureB.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source, pictureB.identity);
  auto* const targetB = bundle->TargetPool().Find(renderB.work);
  ASSERT_NE(targetB, nullptr);
  EXPECT_NE(heldA->targetIdentity, targetB->Descriptor().identity);
  EXPECT_NE(heldX->targetIdentity, targetB->Descriptor().identity);
  EXPECT_NE(heldY->targetIdentity, targetB->Descriptor().identity);

  // C passes exact graph/import admission, then receives bounded target
  // backpressure. All four exact target uses remain live and B stays published.
  auto colorC = Request();
  colorC.identity = {1, 6, 3};
  colorC.handle = {0, 8};
  VideoPicture pictureC;
  pictureC.identity = colorC.identity;
  pictureC.sourceColorState = colorC.source;
  const auto importsBeforeC = state.sourceImportCalls;
  const auto blockedC = bundle->ExecuteProduction(
      pictureC, QualifiedVideoExecution::Process(colorC), field, colorC, importer, 320, 180);
  EXPECT_EQ(blockedC.status, LibplaceboOperationStatus::RETRY_LATER);
  EXPECT_FALSE(bundle->HasActiveTransaction());
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source, pictureB.identity);
  EXPECT_EQ(state.sourceImportCalls, importsBeforeC + 1);
  EXPECT_EQ(state.submittedMarker, 4U);
  EXPECT_EQ(importer.releases, 4);
  EXPECT_EQ(targetB->Descriptor().identity.targetGeneration,
            bundle->Publication().Current()->targetGeneration);
  const auto* const targetBPhysical = GetVulkanLibplaceboRenderTargetPhysicalResource(*targetB);
  ASSERT_NE(targetBPhysical, nullptr);
  EXPECT_EQ(targetBPhysical->ImageGeneration(),
            bundle->Publication().Current()->imageGeneration);
  EXPECT_EQ(heldA->target->CurrentContent()->identity.renderedWork, heldA->work);
  EXPECT_EQ(heldX->target->CurrentContent()->identity.renderedWork, heldX->work);
  EXPECT_EQ(heldY->target->CurrentContent()->identity.renderedWork, heldY->work);

  // Only A's exact consumer completion allows target reclamation. Retry the
  // retained decoded C source with a fresh renderer-slot generation.
  ASSERT_EQ(heldA->target->ReconcilePresentationUse(
                {Identity, heldA->use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto retryColorC = colorC;
  retryColorC.handle = {0, 9};
  const auto retryC = bundle->ExecuteProduction(
      pictureC, QualifiedVideoExecution::Process(retryColorC), field, retryColorC, importer, 320,
      180);
  ASSERT_EQ(retryC.status, LibplaceboOperationStatus::SUCCESS);
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureC.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source, pictureC.identity);
  EXPECT_EQ(state.submittedMarker, 5U);

  ASSERT_EQ(heldX->target->ReconcilePresentationUse(
                {Identity, heldX->use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(heldY->target->ReconcilePresentationUse(
                {Identity, heldY->use, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  const auto frameB = *renderB.work.resource.primaryHandle;
  ASSERT_EQ(bundle->RetireRendererFrame(frameB, RendererRetirementReason::PRESENTATION_SUPERSEDED),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(frameB, importer, importer),
            RendererReleaseStatus::RELEASED);
  const auto frameC = *retryC.work.resource.primaryHandle;
  ASSERT_EQ(bundle->RetireRendererFrame(frameC, RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(frameC, importer, importer),
            RendererReleaseStatus::RELEASED);
  bundle->TargetPool().Reclaim(device.ExecutionContext());
  bundle.reset();
  EXPECT_EQ(importer.releases, 6);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, PublicationFailureDoesNotReleaseActiveTransaction)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto color = Request();
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);

  state.completionCounter = state.submittedMarker;
  const auto rejected = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, GuiCompositionColorDomain::Unknown());
  EXPECT_EQ(rejected.status, RendererCompletionReconcileStatus::INVALID_RESULT);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_NE(bundle->Target(), nullptr);

  const auto repeat = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, GuiCompositionColorDomain::Unknown());
  EXPECT_EQ(repeat.status, RendererCompletionReconcileStatus::INVALID_RESULT);
  EXPECT_NE(bundle->Target(), nullptr);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     PreIssueSourceLayoutFailureRetiresImportAndReusesProducerSlot)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  SourceImporter importer;
  importer.overrideImportedHeight = 7; // The source request says 8: exact mismatch.
  const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                                RendererFieldPass::FRAME};
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    auto color = Request();
    color.identity.sequence += attempt;
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    const auto execution = QualifiedVideoExecution::Process(color);
    const auto result = bundle->ExecuteProduction(picture, execution, field, color, importer,
                                                   320, 180);
    EXPECT_EQ(result.status, LibplaceboOperationStatus::INVALID_REQUEST);
    EXPECT_FALSE(result.work.IsValid());
    EXPECT_TRUE(bundle->Slots().Snapshots().empty())
        << "failed pre-issue render must not consume a producer slot";
    EXPECT_EQ(importer.releases, attempt + 1)
        << "failed pre-issue render must release exactly its imported source";
  }
  EXPECT_EQ(state.renderCalls, 0);
  EXPECT_EQ(state.submittedMarker, 0U);

  importer.overrideImportedHeight = 0;
  auto color = Request();
  color.identity.sequence = 20;
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto recovered = bundle->ExecuteProduction(picture, execution, field, color, importer,
                                                    320, 180);
  EXPECT_EQ(recovered.status, LibplaceboOperationStatus::SUCCESS)
      << "capacity must still be usable after three rejected sources";
  EXPECT_EQ(state.renderCalls, 1);
  bundle.reset();
  EXPECT_EQ(importer.releases, 4);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest,
     VaapiImportExecutePrimaryRejectionRetiresExactResourceAndReusesSlot)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(created.Succeeded());
  auto bundle = std::move(created.bundle);
  SourceImporter importer;
  importer.kind = LibplaceboFrameImporterKind::VAAPI;
  importer.overrideImportedHeight = 7;
  importer.qualifyOverriddenHeight = true;

  const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                                RendererFieldPass::FRAME};
  auto color = Request();
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                          VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  color.source = BuildUnknownVideoSourceColorState(16, 8, 16, 8, AV_PIX_FMT_NV12, encoding);
  color.source.classification = VideoSourceClassification::SDR;
  color.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  auto picture = VideoPicture{};
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  auto failed = bundle->ExecuteProduction(picture, QualifiedVideoExecution::Process(color), field,
                                          color, importer, 320, 180);

  ASSERT_EQ(state.sourceImportCalls, 1);
  EXPECT_EQ(state.sourceRetireCalls, 1)
      << "successful VAAPI import must be retired after exact source-layout rejection in "
         "ExecutePrimary";
  EXPECT_EQ(importer.lastRetiredImporterKind, LibplaceboFrameImporterKind::VAAPI);
  ASSERT_TRUE(importer.lastRetiredResource.primaryHandle);
  EXPECT_EQ(*importer.lastRetiredResource.primaryHandle, color.handle);
  EXPECT_EQ(importer.lastImportedPictureIdentity, color.identity);
  EXPECT_EQ(importer.releases, 1);
  EXPECT_FALSE(failed.work.IsValid());
  EXPECT_EQ(failed.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_TRUE(bundle->Slots().Snapshots().empty());
  EXPECT_EQ(state.submittedMarker, 0U);
  EXPECT_FALSE(bundle->HasActiveTransaction());

  importer.overrideImportedHeight = 0;
  importer.qualifyOverriddenHeight = false;
  auto successor = color;
  successor.identity.sequence = color.identity.sequence + 1;
  successor.handle = {color.handle.index, color.handle.generation + 1};
  VideoPicture successorPicture;
  successorPicture.identity = successor.identity;
  successorPicture.sourceColorState = successor.source;
  const auto recovered = bundle->ExecuteProduction(
      successorPicture, QualifiedVideoExecution::Process(successor), field, successor, importer,
      320, 180);
  ASSERT_EQ(recovered.status, LibplaceboOperationStatus::SUCCESS)
      << "status=" << static_cast<int>(recovered.status)
      << " imports=" << state.sourceImportCalls << " retires=" << state.sourceRetireCalls
      << " sourceKind=" << static_cast<int>(successor.source.layout.kind)
      << " importerKind=" << static_cast<int>(importer.Kind())
      << " handle=" << successor.handle.ToString();
  ASSERT_TRUE(recovered.work.IsValid());
  EXPECT_EQ(state.sourceImportCalls, 2);
  EXPECT_EQ(state.sourceRetireCalls, 1);
  EXPECT_EQ(importer.releases, 1);
  EXPECT_EQ(state.submittedMarker, 1U)
      << "the rejected imported source must not allocate a GPU submission signal";
  ASSERT_TRUE(recovered.work.resource.primaryHandle);
  EXPECT_EQ(recovered.work.resource.primaryHandle->index, color.handle.index);
  EXPECT_GT(recovered.work.resource.primaryHandle->generation,
            importer.lastRetiredResource.primaryHandle->generation);

  const GuiCompositionColorDomain colorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                              GuiColorTransfer::LINEAR,
                                              GuiColorDomainQualification::QUALIFIED};
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, successor.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_EQ(bundle->RetireRendererFrame(*recovered.work.resource.primaryHandle,
                                         RendererRetirementReason::SHUTDOWN),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(*recovered.work.resource.primaryHandle, importer,
                                          importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_EQ(state.sourceRetireCalls, 2);
  EXPECT_EQ(importer.releases, 2);
  bundle.reset();
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, PreIssueImportFailureDoesNotIssueOrCommit)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  importer.admit = false;
  const auto color = Request();
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto failed = bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180);
  EXPECT_EQ(failed.status, LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  EXPECT_EQ(state.submittedMarker, 0U);
  EXPECT_EQ(state.renderCalls, 0);
  EXPECT_FALSE(bundle->Publication().Current());
  bundle.reset();
  EXPECT_EQ(importer.releases, 0);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, CompletionEvidenceFailureContainsIssuedWork)
{
  State state;
  g_state = &state;
  auto device = MakeDevice();
  auto result = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto color = Request();
  VideoPicture picture;
  picture.identity = color.identity;
  picture.sourceColorState = color.source;
  const auto execution = QualifiedVideoExecution::Process(color);
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  ASSERT_EQ(bundle->ExecuteProduction(picture, execution, field, color, importer, 320, 180).status,
            LibplaceboOperationStatus::SUCCESS);
  state.counterResult = VK_ERROR_DEVICE_LOST;
  const auto contained = ReconcileAtIdentityLifetime(
      *bundle, picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                  GuiColorTransfer::LINEAR,
                                  GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(contained.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_NE(state.submittedMarker, 0U);
  EXPECT_FALSE(bundle->Publication().Current());
  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, Hdr10SdrToneMapIsContainedToSdrWhiteAndQualified)
{
  for (const bool peakDetection : {false, true})
  {
    SCOPED_TRACE(peakDetection ? "peak detection" : "no peak detection");
    State state;
    state.invokeContainmentHooks = true;
    g_state = &state;
    auto device = MakeDevice();
    auto created = VulkanLibplaceboProducerBundle::Create(MakeRequest(device));
    ASSERT_TRUE(created.Succeeded());
    auto bundle = std::move(created.bundle);
    SourceImporter importer;
    auto color = Hdr10SdrToneMappedRequest(peakDetection);
    ASSERT_TRUE(color.outputEnvironment);
    ++color.settingsGeneration;
    ASSERT_NE(color.settingsGeneration,
              color.outputEnvironment->settingsGeneration);
    ASSERT_EQ(color.execution, ColorExecutionDisposition::QUALIFIED);
    ASSERT_EQ(color.processing.toneMap, ToneMapMode::HDR_TO_SDR);
    ASSERT_EQ(color.processing.colorMap.mode, VideoColorMapMode::EXPLICIT_TONE_MAP);
    ASSERT_EQ(color.processing.colorMap.peakDetection,
              peakDetection ? VideoPeakDetectionMode::ENABLED : VideoPeakDetectionMode::DISABLED);
    ASSERT_EQ(color.desiredOutput.encoding, OutputEncoding::SDR_BT709);
    ASSERT_EQ(color.desiredOutput.renderTarget.mode,
              VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT);
    ASSERT_TRUE(color.IsGenerationQualified());

    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                        RendererFieldPass::FRAME};
    const auto render = bundle->ExecuteProduction(
        picture, QualifiedVideoExecution::Process(color), field, color, importer, 320, 180);
    ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(render.completion.has_value());
    ASSERT_TRUE(render.outputDomainContainmentConfigured);
    ASSERT_TRUE(render.outputDomainContainment.IsOutputDomainQualified());
    EXPECT_EQ(render.outputDomainContainment.linearTargetMinimum, 0.0);
    EXPECT_EQ(render.outputDomainContainment.linearTargetMaximum,
              SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM);
    EXPECT_NE(state.outputHookShaderSource.find("vec3(1.0, 0.0, 1.0)"), std::string::npos)
        << "non-finite output gets the fault sentinel";
    EXPECT_NE(state.outputHookShaderSource.find("clamp(color.rgb, vec3(0.0), vec3(1.0))"),
              std::string::npos);
    ASSERT_NE(bundle->Target(), nullptr);
    const uint64_t targetGeneration = bundle->Target()->Descriptor().identity.targetGeneration;

    const auto envelope = ResolveVideoSignalEnvelopePolicy(
        picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
        targetGeneration, render.hdr10Containment, render.work.workGeneration,
        render.outputDomainContainment);
    ASSERT_TRUE(envelope.IsQualified())
        << VideoSignalEnvelopeQualificationFailureName(envelope.diagnostics.failure);
    EXPECT_EQ(envelope.identity.kind,
              LinearSignalEnvelopePolicyKind::LIBPLACEBO_SDR_OUTPUT_DOMAIN_CONTAINED);
    EXPECT_EQ(envelope.envelope.minimumLinearComponent, 0.0F);
    EXPECT_EQ(envelope.envelope.maximumLinearComponent, 1.0F);

    const auto missingHookEvidence = ResolveVideoSignalEnvelopePolicy(
        picture.sourceColorState, color, render.reconstructionGain, 320, 180, true,
        targetGeneration, render.hdr10Containment, render.work.workGeneration);
    EXPECT_EQ(missingHookEvidence.diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

    // PQ-domain evidence never qualifies the SDR route.
    auto pqDomainEvidence = render.outputDomainContainment;
    pqDomainEvidence.linearTargetMaximum = 10000.0 / 203.0;
    EXPECT_EQ(ResolveVideoSignalEnvelopePolicy(picture.sourceColorState, color,
                                               render.reconstructionGain, 320, 180, true,
                                               targetGeneration, render.hdr10Containment,
                                               render.work.workGeneration, pqDomainEvidence)
                  .diagnostics.failure,
              VideoSignalEnvelopeQualificationFailure::CONTAINMENT_UNQUALIFIED);

    auto staleEvidence = render.outputDomainContainment;
    ++staleEvidence.execution.targetGeneration;
    EXPECT_FALSE(ResolveVideoSignalEnvelopePolicy(picture.sourceColorState, color,
                                                  render.reconstructionGain, 320, 180, true,
                                                  targetGeneration, render.hdr10Containment,
                                                  render.work.workGeneration, staleEvidence)
                     .IsQualified());
    // The bundle is destroyed at the end of this iteration, while its fake libplacebo state is
    // still current.
  }
  g_state = nullptr;
}
