#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"

#include <gtest/gtest.h>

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
  int renderCalls{};
  uint64_t completionCounter{};
  uint64_t submittedMarker{};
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
pl_renderer CreateRenderer(pl_log, pl_gpu) { return reinterpret_cast<pl_renderer>(0x77); }
void DestroyRenderer(pl_renderer*) {}
bool Render(pl_renderer, const pl_frame*, const pl_frame*, const pl_render_params*)
{
  ++g_state->renderCalls;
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
  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::SOFTWARE; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    ++g_state->importAdmissionCalls;
    return admit ? LibplaceboFrameImportAdmission::ACCEPTED
                 : LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest& request) override
  {
    ++g_state->sourceImportCalls;
    LibplaceboImportedResourceLayout layout;
    layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    layout.decodedWidth = 16;
    layout.decodedHeight = 8;
    layout.sampleDepth = 8;
    layout.storageDepth = 8;
    layout.planes = {{0, 16, 8, 1, {PL_CHANNEL_Y}}};
    LibplaceboImportedResourceBundle imported{
        request.resource, request.expectedExecutionContext, Kind(), {{0, 16, 8}},
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(layout), std::nullopt, std::make_unique<SourceLifetime>(releases)};
    auto& plane = imported.planes.emplace_back();
    plane.descriptor = imported.images.front();
    plane.texture = reinterpret_cast<pl_tex>(0x104);
    plane.plane.texture = plane.texture;
    plane.plane.components = 1;
    plane.plane.component_mapping[0] = PL_CHANNEL_Y;
    return {LibplaceboOperationStatus::SUCCESS, std::move(imported)};
  }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }
  int releases{};
};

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
  request.rendererApi = {CreateRenderer, DestroyRenderer, Render};
  return request;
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
  const auto pending = bundle->Reconcile(
      picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                         GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(pending.status, RendererCompletionReconcileStatus::PENDING);
  EXPECT_TRUE(bundle->HasActiveTransaction());
  ASSERT_FALSE(bundle->Publication().Current());

  const auto blocked = bundle->ExecuteProduction(
      picture, execution, field, color, importer, 320, 180);
  EXPECT_EQ(blocked.status, LibplaceboOperationStatus::INVALID_REQUEST);

  state.completionCounter = 1;
  const auto complete = bundle->Reconcile(
      picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                         GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::SUCCESS);
  EXPECT_FALSE(bundle->HasActiveTransaction());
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
  const auto duplicate = bundle->Reconcile(
      picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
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
  ASSERT_NE(bundle->Target(), nullptr);
  const auto targetGenerationB = bundle->Target()->Descriptor().identity.targetGeneration;
  EXPECT_NE(targetGenerationB, targetGeneration);
  const auto markerB = state.submittedMarker;
  state.completionCounter = markerB;
  const auto completeB = bundle->Reconcile(
      pictureB.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                          GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(completeB.status, RendererCompletionReconcileStatus::SUCCESS);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, pictureB.identity.sequence);
  EXPECT_EQ(bundle->Publication().Current()->targetGeneration, targetGenerationB);
  bundle.reset();
  EXPECT_EQ(importer.releases, 2);
  g_state = nullptr;
}

TEST(VulkanLibplaceboProducerBundleTest, StaleSourceCompletionDoesNotPublish)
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
  const auto pending = bundle->Reconcile(
      nextSource, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                   GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(pending.status, RendererCompletionReconcileStatus::PENDING);
  state.completionCounter = state.submittedMarker;
  const auto complete = bundle->Reconcile(
      nextSource, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                   GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(complete.status, RendererCompletionReconcileStatus::INVALID_RESULT);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_TRUE(bundle->TargetPool().HasUnresolved());
  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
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
    const auto complete = bundle->Reconcile(picture.identity, colorDomain);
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
  ASSERT_EQ(bundle->Reconcile(pictureC.identity, colorDomain).status,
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

TEST(VulkanLibplaceboProducerBundleTest, TargetReservationFailureRollsBackImportedResource)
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
  ASSERT_EQ(bundle->Reconcile(pictureA.identity, colorDomain).status,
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
  const auto failed =
      bundle->ExecuteProduction(pictureB, executionB, field, colorB, importer, 320, 180);
  EXPECT_EQ(failed.status, LibplaceboOperationStatus::STALE_TARGET);
  EXPECT_EQ(state.sourceImportCalls, 2);
  EXPECT_EQ(importer.releases, 2);
  EXPECT_EQ(state.submittedMarker, 1U);
  ASSERT_TRUE(bundle->Publication().Current());
  EXPECT_EQ(bundle->Publication().Current()->source.sequence, pictureA.identity.sequence);
  EXPECT_FALSE(bundle->Target());
  bundle.reset();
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
  const auto rejected = bundle->Reconcile(picture.identity, GuiCompositionColorDomain::Unknown());
  EXPECT_EQ(rejected.status, RendererCompletionReconcileStatus::INVALID_RESULT);
  EXPECT_FALSE(bundle->Publication().Current());
  EXPECT_NE(bundle->Target(), nullptr);

  const auto repeat = bundle->Reconcile(picture.identity, GuiCompositionColorDomain::Unknown());
  EXPECT_EQ(repeat.status, RendererCompletionReconcileStatus::INVALID_RESULT);
  EXPECT_NE(bundle->Target(), nullptr);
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
  const auto contained = bundle->Reconcile(
      picture.identity, {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
                         GuiColorDomainQualification::QUALIFIED});
  EXPECT_EQ(contained.status, RendererCompletionReconcileStatus::CONTAINED);
  EXPECT_NE(state.submittedMarker, 0U);
  EXPECT_FALSE(bundle->Publication().Current());
  bundle.reset();
  EXPECT_EQ(importer.releases, 1);
  g_state = nullptr;
}
