#define PL_LIBAV_IMPLEMENTATION 0
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"

#include <cmath>

#include <gtest/gtest.h>
#include <libplacebo/shaders.h>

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
  uint64_t completionCounter{};
  uint64_t submittedMarker{};
  bool invokeContainmentHooks{};
  int missingContainmentStage{-1};
  int failedContainmentStage{-1};
  VkResult counterResult{VK_SUCCESS};
  pl_fmt_t targetFormat{};
  pl_tex_t targetTexture{};
};

State* g_state{};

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
bool Render(pl_renderer, const pl_frame*, const pl_frame*, const pl_render_params* params)
{
  ++g_state->renderCalls;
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
        static_cast<void>(hook->hook(hook->priv, &hookParams));
      }
    }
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
  g_state->targetFormat.component_depth[0] = 16;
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
  *output = reinterpret_cast<VkImage>(0x101);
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
  *output = reinterpret_cast<VkDeviceMemory>(0x102);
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
  *output = reinterpret_cast<VkImageView>(0x103);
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

class SourceImporter final : public ILibplaceboFrameImporter
{
public:
  bool admit{true};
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
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++g_state->sourceRetireCalls;
    lastRetiredResource = imported.resource;
    lastRetiredImporterKind = imported.importer;
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }
  PresentationResourceLease lastRetiredResource;
  VideoPictureIdentity lastImportedPictureIdentity;
  LibplaceboFrameImporterKind lastRetiredImporterKind{LibplaceboFrameImporterKind::UNKNOWN};
  int releases{};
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
  display.hdrEnabled = true;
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
  request.targetPoolCapacity = 2;
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  ASSERT_TRUE(result.Succeeded());
  auto bundle = std::move(result.bundle);
  SourceImporter importer;
  const auto field = RendererFieldRealizationIdentity{RendererFieldSelection::FULL,
                                                      RendererFieldPass::FRAME};
  const auto colorDomain = GuiCompositionColorDomain{
      GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
      GuiColorDomainQualification::QUALIFIED};

  auto colorA = Request();
  VideoPicture pictureA;
  pictureA.identity = colorA.identity;
  pictureA.sourceColorState = colorA.source;
  const auto renderA = bundle->ExecuteProduction(
      pictureA, QualifiedVideoExecution::Process(colorA), field, colorA, importer, 320, 180);
  ASSERT_EQ(renderA.status, LibplaceboOperationStatus::SUCCESS);
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureA.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source, pictureA.identity);

  auto colorB = Request();
  colorB.identity = {1, 3, 3};
  colorB.handle = {1, 5};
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

  // A's source lifetime ends, but an exact pending presentation-use record
  // continues to own its target independently of B's completed target.
  auto* const targetA = bundle->TargetPool().Find(renderA.work);
  ASSERT_NE(targetA, nullptr);
  ASSERT_TRUE(targetA->CurrentContent());
  const RendererPresentationUseIdentity useA{
      pictureA.identity, renderA.work, targetA->CurrentContent()->identity,
      targetA->Descriptor().identity, Identity, 301};
  ASSERT_EQ(targetA->ReservePresentationUse(useA), LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(targetA->SubmitPresentationUse(useA, true), LibplaceboRenderTargetStatus::SUCCESS);
  bundle->TargetPool().MarkPresentationUse(renderA.work);
  const auto frameA = *renderA.work.resource.primaryHandle;
  ASSERT_EQ(bundle->RetireRendererFrame(frameA, RendererRetirementReason::PRESENTATION_SUPERSEDED),
            RendererRetirementNotificationStatus::ACCEPTED);
  ASSERT_EQ(bundle->ReleaseRendererFrame(frameA, importer, importer),
            RendererReleaseStatus::RELEASED);
  EXPECT_NE(bundle->TargetPool().Find(renderA.work), nullptr);

  // C passes exact graph/import admission, then receives bounded target
  // backpressure. No C GPU command is submitted and B remains published.
  auto colorC = Request();
  colorC.identity = {1, 4, 3};
  colorC.handle = {0, 6};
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
  EXPECT_EQ(state.submittedMarker, 2U);
  EXPECT_EQ(importer.releases, 2);

  // Only A's exact consumer completion allows target reclamation. Retry the
  // retained decoded C source with a fresh renderer-slot generation.
  ASSERT_EQ(targetA->ReconcilePresentationUse(
                {Identity, useA, RendererCompletionState::COMPLETE}),
            LibplaceboRenderTargetStatus::SUCCESS);
  auto retryColorC = colorC;
  retryColorC.handle = {0, 7};
  const auto retryC = bundle->ExecuteProduction(
      pictureC, QualifiedVideoExecution::Process(retryColorC), field, retryColorC, importer, 320,
      180);
  ASSERT_EQ(retryC.status, LibplaceboOperationStatus::SUCCESS);
  state.completionCounter = state.submittedMarker;
  ASSERT_EQ(ReconcileAtIdentityLifetime(*bundle, pictureC.identity, colorDomain).status,
            RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source, pictureC.identity);
  EXPECT_EQ(state.submittedMarker, 3U);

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
  bundle.reset();
  EXPECT_EQ(importer.releases, 4);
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
