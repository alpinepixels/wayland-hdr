/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "rendering/vulkan/VulkanGuiWorkingTargetContract.h"
#include "rendering/vulkan/VulkanGuiPresentationDemand.h"
#include "rendering/vulkan/VulkanFusedOutputExecutor.h"
#include "rendering/vulkan/VulkanFusedOutputPipeline.h"
#include "rendering/vulkan/VulkanCompositionPipeline.h"
#include "rendering/vulkan/VulkanRuntimeSdrOutputGraph.h"
#include "rendering/vulkan/VulkanRuntimePqOutputGraph.h"
#include "rendering/vulkan/VulkanRuntimePqPresentationGraph.h"
#include "rendering/vulkan/VulkanPqPresentationRpuFeedbackJoin.h"
#include "rendering/vulkan/VulkanRuntimePqOutputContract.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanLibplaceboBackend.h"
#include "rendering/vulkan/VulkanLibplaceboProducerBundle.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "rendering/vulkan/VulkanLibplaceboRenderTargetProvider.h"
#include "rendering/vulkan/VulkanRuntimeFoundation.h"
#include "rendering/vulkan/VulkanRuntimeGuiGraph.h"
#include "rendering/vulkan/VulkanWaylandSwapchain.h"
#include "rendering/vulkan/VulkanWaylandPresentationExecutor.h"
#include "rendering/vulkan/VulkanSdrWaylandPresentationCoordinator.h"
#include "windowing/wayland/ImageDescriptionPreparationWayland.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/Connection.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderCore.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboHdr10PlusCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/test/VideoColorPolicyTestSources.h"
#include "rendering/vulkan/VulkanColorOperations.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <vulkan/vulkan_wayland.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

extern "C"
{
#include <libavutil/frame.h>
}

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
constexpr uint32_t Width = 320;
constexpr uint32_t Height = 200;
constexpr uint32_t ReaderCount = 4;

struct WrappedGuiTextures
{
  std::mutex mutex;
  // The backend uses these callbacks for GUI and output allocations alike.
  // Classify live wrapper lifetimes by the actual native format, not by host
  // pointer uniqueness across destroyed and newly created wrappers.
  std::unordered_map<pl_tex, VkFormat> liveFormats;
  uint32_t guiDestroyed{};
  uint32_t outputWrapped{};
  uint32_t outputReadyPolls{};
  uint32_t outputDestroyed{};
  std::set<pl_tex> handles;
  std::unordered_map<pl_tex, uint32_t> zeroTimeoutPollsByTexture;
  uint32_t zeroTimeoutPolls{};
  bool unexpectedTexture{};
  bool nonzeroTimeout{};
};

WrappedGuiTextures* g_wrappedGuiTextures{};
std::mutex g_wrappedGuiTexturesMutex;

class ScopedWrappedGuiTextures final
{
public:
  explicit ScopedWrappedGuiTextures(WrappedGuiTextures& textures) : m_textures(&textures)
  {
    std::lock_guard lock(g_wrappedGuiTexturesMutex);
    g_wrappedGuiTextures = m_textures;
  }

  ~ScopedWrappedGuiTextures()
  {
    std::lock_guard lock(g_wrappedGuiTexturesMutex);
    if (g_wrappedGuiTextures == m_textures)
      g_wrappedGuiTextures = nullptr;
  }

  ScopedWrappedGuiTextures(const ScopedWrappedGuiTextures&) = delete;
  ScopedWrappedGuiTextures& operator=(const ScopedWrappedGuiTextures&) = delete;

private:
  WrappedGuiTextures* m_textures{};
};

pl_tex WrapGuiTexture(pl_gpu gpu, const pl_vulkan_wrap_params* params)
{
  pl_tex texture = pl_vulkan_wrap(gpu, params);
  std::lock_guard callbackLock(g_wrappedGuiTexturesMutex);
  auto* const registry = g_wrappedGuiTextures;
  if (texture && registry)
  {
    std::lock_guard registryLock(registry->mutex);
    if (!registry->liveFormats.emplace(texture, params->format).second)
      registry->unexpectedTexture = true;
    if (params->format == VK_FORMAT_R16G16B16A16_SFLOAT)
      registry->handles.insert(texture);
    else if (params->format == VK_FORMAT_R8G8B8A8_UNORM ||
             params->format == VK_FORMAT_B8G8R8A8_UNORM ||
             params->format == VK_FORMAT_A2B10G10R10_UNORM_PACK32)
      ++registry->outputWrapped;
    else
      registry->unexpectedTexture = true;
  }
  return texture;
}

bool PollExactGuiTexture(pl_gpu gpu, pl_tex texture, uint64_t timeout)
{
  bool gui = false;
  {
    std::lock_guard callbackLock(g_wrappedGuiTexturesMutex);
    auto* const registry = g_wrappedGuiTextures;
    if (!registry)
      return true;
    std::lock_guard registryLock(registry->mutex);
    const auto entry = registry->liveFormats.find(texture);
    if (entry == registry->liveFormats.end())
    {
      registry->unexpectedTexture = true;
      return true;
    }
    gui = entry->second == VK_FORMAT_R16G16B16A16_SFLOAT;
    if (timeout != 0)
      registry->nonzeroTimeout = true;
    else if (gui)
      ++registry->zeroTimeoutPollsByTexture[texture];
    if (gui)
      ++registry->zeroTimeoutPolls;
  }
  const bool busy = pl_tex_poll(gpu, texture, timeout);
  if (!gui && !busy && timeout == 0)
  {
    std::lock_guard callbackLock(g_wrappedGuiTexturesMutex);
    if (auto* const registry = g_wrappedGuiTextures)
    {
      std::lock_guard registryLock(registry->mutex);
      ++registry->outputReadyPolls;
    }
  }
  return busy;
}

void DestroyTrackedTexture(pl_gpu gpu, pl_tex* texture)
{
  const auto original = *texture;
  pl_tex_destroy(gpu, texture);
  if (!original || *texture)
    return;
  std::lock_guard callbackLock(g_wrappedGuiTexturesMutex);
  if (auto* const registry = g_wrappedGuiTextures)
  {
    std::lock_guard registryLock(registry->mutex);
    const auto entry = registry->liveFormats.find(original);
    if (entry == registry->liveFormats.end())
    {
      registry->unexpectedTexture = true;
      return;
    }
    if (entry->second == VK_FORMAT_R16G16B16A16_SFLOAT)
      ++registry->guiDestroyed;
    else
      ++registry->outputDestroyed;
    registry->liveFormats.erase(entry);
  }
}

/* Keep the Wayland display paired with a disconnect on every early assertion. */
using WaylandDisplay = std::unique_ptr<wl_display, decltype(&wl_display_disconnect)>;

std::optional<GraphicsPhysicalDeviceIdentity> ExpectedPhysicalDevice()
{
  const char* value = std::getenv("KODI_VULKAN_EXPECTED_DRM_ID");
  if (!value)
    return std::nullopt;
  const std::string_view text{value};
  const auto separator = text.find(':');
  if (separator == std::string_view::npos)
    return std::nullopt;
  uint32_t major{};
  uint32_t minor{};
  const auto first = std::from_chars(text.data(), text.data() + separator, major);
  const auto second = std::from_chars(text.data() + separator + 1,
                                      text.data() + text.size(), minor);
  if (first.ec != std::errc{} || first.ptr != text.data() + separator ||
      second.ec != std::errc{} || second.ptr != text.data() + text.size())
    return std::nullopt;
  const auto identity = GraphicsPhysicalDeviceIdentity::FromDrmDeviceNumbers(major, minor);
  return identity.IsValid() ? std::optional{identity} : std::nullopt;
}

VulkanDeviceNativeApi NativeDeviceApi()
{
  return {vkGetPhysicalDeviceQueueFamilyProperties,
          vkGetPhysicalDeviceWaylandPresentationSupportKHR,
          SystemVulkanNativeApi().enumerateDeviceExtensionProperties,
          vkGetPhysicalDeviceFeatures2,
          vkGetPhysicalDeviceProperties2,
          vkCreateDevice,
          vkDestroyDevice,
          vkGetDeviceQueue};
}

VideoColorRenderRequest PqRequest(uint32_t sourceWidth = Width, uint32_t sourceHeight = Height)
{
  VideoColorRenderRequest request;
  request.identity = {1, 1, 1};
  request.handle = {0, 1};
  request.rendererGeneration = 1;
  request.rendererExecutionGeneration = 1;
  request.displayGeneration = 1;
  request.settingsGeneration = 1;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.scanMode = SourceScanMode::PROGRESSIVE;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.colorMap.mode = VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  const VideoSourceColorEncoding encoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                           VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source = BuildUnknownVideoSourceColorState(sourceWidth, sourceHeight, sourceWidth, sourceHeight,
                                                      AV_PIX_FMT_YUV420P, encoding);
  request.source.classification = VideoSourceClassification::SDR;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.desiredOutput.outputSignal.decision = OutputStaticMetadataDecision::OMIT;

  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 146.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = request.displayGeneration;
  environment.settingsGeneration = request.settingsGeneration;
  request.outputEnvironment = environment;
  VideoOutputProcessingIntent intent;
  intent.applicationRequest = {41, KODI::WINDOWING::RuntimeOutputDomain::HDR,
                               KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  intent.sourceRequirement = {KODI::WINDOWING::RuntimeContentRequirement::SDR,
                              42,
                              request.identity.epoch,
                              request.identity.sequence,
                              request.identity.timelineGeneration,
                              43,
                              request.rendererExecutionGeneration,
                              request.rendererGeneration,
                              request.displayGeneration,
                              request.settingsGeneration};
  intent.outputEnvironment = request.outputEnvironment->Identity();
  intent.outputRange = *request.outputEnvironment->range;
  intent.guiReferenceWhiteNits = *request.outputEnvironment->guiReferenceWhiteNits;
  intent.guiReferenceWhiteProvenance = request.outputEnvironment->guiReferenceWhiteProvenance;
  intent.preparationIntentGeneration = 44;
  request.outputProcessingIntent = intent;
  return request;
}

VideoColorRenderRequest SdrRequest(uint32_t sourceWidth = Width, uint32_t sourceHeight = Height)
{
  auto request = PqRequest(sourceWidth, sourceHeight);
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.peakLuminanceNits.reset();
  request.desiredOutput.renderTarget.minimumLuminanceNits.reset();
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::NONE;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.outputProcessingIntent.reset();
  return request;
}

// The HDR source classes the one joined producer serves. HDR10 keeps its F13 R3 fixture; every
// other class is resolved through the production colour policy and the Vulkan executor's own
// operation admission, so the producer runs exactly the contract playback would request.
enum class JoinedHdrClass
{
  HDR10,
  HLG,
  DV_P5,
  DV_P81,
  DV_P7_MEL,
  DV_P7_FEL,
};

constexpr bool IsDolbyVisionJoinedClass(JoinedHdrClass value)
{
  return value == JoinedHdrClass::DV_P5 || value == JoinedHdrClass::DV_P81 ||
         value == JoinedHdrClass::DV_P7_MEL || value == JoinedHdrClass::DV_P7_FEL;
}

const char* JoinedHdrClassName(JoinedHdrClass value)
{
  switch (value)
  {
    case JoinedHdrClass::HDR10:
      return "HDR10";
    case JoinedHdrClass::HLG:
      return "HLG";
    case JoinedHdrClass::DV_P5:
      return "DV_P5";
    case JoinedHdrClass::DV_P81:
      return "DV_P8.1";
    case JoinedHdrClass::DV_P7_MEL:
      return "DV_P7_MEL";
    case JoinedHdrClass::DV_P7_FEL:
      return "DV_P7_FEL";
  }
  return "UNKNOWN";
}

// The structurally valid source facts of each class (the shared policy-test sources), carried on
// this fixture's software layout, then resolved by ResolveVideoColorPolicy against the actual
// Vulkan graph capability description. Nothing about the processing request is hand-populated.
void ResolveJoinedHdrSource(VideoColorRenderRequest& color,
                            JoinedHdrClass value,
                            uint32_t sourceWidth,
                            uint32_t sourceHeight,
                            float rpuMaximumPqY = 0.75F)
{
  using namespace KODI::VIDEO::TEST;
  VideoSourceColorState facts;
  switch (value)
  {
    case JoinedHdrClass::HDR10:
      facts = Source(VideoSourceClassification::HDR10);
      break;
    case JoinedHdrClass::HLG:
      facts = Source(VideoSourceClassification::HLG);
      break;
    case JoinedHdrClass::DV_P5:
      facts = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_5);
      break;
    case JoinedHdrClass::DV_P81:
      facts = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
      break;
    case JoinedHdrClass::DV_P7_MEL:
      facts = Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7);
      facts.dolbyVision->enhancementLayerPresent = true;
      facts.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::NONE;
      facts.dolbyVisionReshape.residualDisabled = true;
      break;
    case JoinedHdrClass::DV_P7_FEL:
      facts = WithRequiredProfile7FelNlq(Source(VideoSourceClassification::DOLBY_VISION_PROFILE_7));
      facts.dolbyVision->enhancementLayerPresent = true;
      break;
  }
  if (IsDolbyVisionJoinedClass(value))
    facts.dolbyVisionLuminance.maximumPqY = rpuMaximumPqY;
  auto source = BuildUnknownVideoSourceColorState(sourceWidth, sourceHeight, sourceWidth,
                                                  sourceHeight, AV_PIX_FMT_YUV420P10LE,
                                                  facts.encoding);
  source.classification = facts.classification;
  source.dynamicMetadata = facts.dynamicMetadata;
  source.dolbyVision = facts.dolbyVision;
  source.dolbyVisionReshape = facts.dolbyVisionReshape;
  source.dolbyVisionLuminance = facts.dolbyVisionLuminance;
  ASSERT_TRUE(source.IsStructurallyValid()) << JoinedHdrClassName(value);

  RendererColorCapabilities renderer;
  renderer.generation = color.rendererGeneration;
  renderer.sourceImport = SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  renderer.renderTargetMode = VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  renderer.hlg = HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  renderer.pqToneMapping = true;
  const VulkanColorOperationFacts operationFacts{
      true, DolbyVisionProcessingCapability::RESIDUAL_FEL,
      KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability(), false};
  ApplyVulkanColorOperationCapabilities(renderer, operationFacts);
  renderer.hdr10SignalContainment = operationFacts.hdr10SignalContainment;
  renderer.dolbyVision = operationFacts.dolbyVision;
  renderer.hdr10Plus = operationFacts.hdr10Plus;

  DisplayColorCapabilities display;
  display.generation = color.displayGeneration;
  display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  display.hdrOutputRouteEnabled = true;
  display.pqBt2020 = true;
  display.minimumLuminanceNits = 1e-6F;
  display.peakLuminanceNits = 1000.0F;
  display.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  VideoColorPolicySettings settings;
  settings.generation = color.settingsGeneration;

  const auto policy =
      ResolveVideoColorPolicy({source, SourceScanMode::PROGRESSIVE}, renderer, display, settings);
  color.source = source;
  color.disposition = policy.disposition;
  color.execution = policy.execution;
  color.safeFallbackExecution = policy.safeFallbackExecution;
  color.reason = policy.reason;
  color.processing = policy.processing;
  color.desiredOutput = policy.desiredOutput;
  color.desiredOutput.renderTarget.minimumLuminanceNits = 1e-6F;
  color.outputEnvironment->guiReferenceWhiteNits = 219.7096F;
  color.outputProcessingIntent.reset();
  ASSERT_TRUE(color.IsGenerationQualified()) << JoinedHdrClassName(value);
  ASSERT_EQ(AdmitVulkanColorOperation(color, operationFacts),
            VulkanColorOperationAdmission::ADMITTED)
      << JoinedHdrClassName(value);
  ASSERT_TRUE(IsJoinedNativePqProcessingAdmitted(color)) << JoinedHdrClassName(value);
  ASSERT_EQ(IsS084DolbyVisionFelProcessingAdmitted(color), value == JoinedHdrClass::DV_P7_FEL)
      << JoinedHdrClassName(value);
}

pl_frame YuvFrame(const std::array<pl_tex, 3>& planes)
{
  pl_frame frame{};
  frame.num_planes = static_cast<int>(planes.size());
  constexpr int channels[]{PL_CHANNEL_Y, PL_CHANNEL_CB, PL_CHANNEL_CR};
  for (size_t i = 0; i < planes.size(); ++i)
  {
    frame.planes[i].texture = planes[i];
    frame.planes[i].components = 1;
    frame.planes[i].component_mapping[0] = channels[i];
  }
  frame.repr = pl_color_repr_hdtv;
  frame.repr.alpha = PL_ALPHA_NONE;
  frame.repr.bits.sample_depth = 8;
  frame.repr.bits.color_depth = 8;
  frame.color = pl_color_space_bt709;
  frame.crop = {0.0F, 0.0F, static_cast<float>(Width), static_cast<float>(Height)};
  return frame;
}

pl_frame LinearTarget(pl_tex texture, const VideoColorRenderRequest& request)
{
  pl_frame frame{};
  frame.num_planes = 1;
  frame.planes[0].texture = texture;
  frame.planes[0].components = 4;
  for (int i = 0; i < 4; ++i)
    frame.planes[0].component_mapping[i] = i;
  frame.repr = pl_color_repr_rgb;
  frame.repr.alpha = PL_ALPHA_INDEPENDENT;
  frame.repr.bits.sample_depth = texture->params.format->component_depth[0];
  frame.repr.bits.color_depth = frame.repr.bits.sample_depth;
  frame.color = {};
  frame.color.primaries = request.desiredOutput.encoding == OutputEncoding::PQ_BT2020
                              ? PL_COLOR_PRIM_BT_2020
                              : PL_COLOR_PRIM_BT_709;
  frame.color.transfer = PL_COLOR_TRC_LINEAR;
  if (request.desiredOutput.encoding == OutputEncoding::PQ_BT2020)
  {
    frame.color.hdr.min_luma = request.desiredOutput.renderTarget.minimumLuminanceNits &&
                                       *request.desiredOutput.renderTarget.minimumLuminanceNits >
                                           0.0F
                                   ? *request.desiredOutput.renderTarget.minimumLuminanceNits
                                   : PL_COLOR_HDR_BLACK;
    frame.color.hdr.max_luma = *request.desiredOutput.renderTarget.peakLuminanceNits;
  }
  else
  {
    frame.color.hdr.max_luma = PL_COLOR_SDR_WHITE;
    frame.color.hdr.min_luma = PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST;
  }
  frame.crop = {0.0F, 0.0F, static_cast<float>(Width), static_cast<float>(Height)};
  return frame;
}

class ProducerHostBufferPool final : public IVideoBufferPool
{
public:
  CVideoBuffer* Get() override { return nullptr; }
  void Return(int) override {}
};

class ProducerHostBuffer final : public CVideoBuffer
{
public:
  ProducerHostBuffer(uint32_t width = Width, uint32_t height = Height, bool tenBit = false)
    : CVideoBuffer(12), m_width(width), m_bytesPerSample(tenBit ? 2 : 1),
      m_y(width * height * m_bytesPerSample, 96),
      m_u(width * height * m_bytesPerSample / 4, 128),
      m_v(width * height * m_bytesPerSample / 4, 128)
  {
    Acquire(std::make_shared<ProducerHostBufferPool>());
    m_pixFormat = tenBit ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    if (tenBit)
    {
      const auto fill = [](auto& plane, uint16_t code) {
        for (size_t i = 0; i < plane.size(); i += 2)
        {
          plane[i] = static_cast<uint8_t>(code & 255);
          plane[i + 1] = static_cast<uint8_t>(code >> 8);
        }
      };
      fill(m_y, 384);
      fill(m_u, 512);
      fill(m_v, 512);
    }
  }
  ~ProducerHostBuffer() override { Release(); }
  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override
  {
    ++m_planeReads;
    std::fill(std::begin(planes), std::end(planes), nullptr);
    planes[0] = m_y.data();
    planes[1] = m_u.data();
    planes[2] = m_v.data();
  }
  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override
  {
    std::fill(std::begin(strides), std::end(strides), 0);
    strides[0] = m_width * m_bytesPerSample;
    strides[1] = strides[2] = m_width * m_bytesPerSample / 2;
  }
  unsigned PlaneReads() const { return m_planeReads; }
private:
  uint32_t m_width;
  uint32_t m_bytesPerSample;
  unsigned m_planeReads{};
  std::vector<uint8_t> m_y, m_u, m_v;
};

uint32_t g_processedAllocationAttempts{};
VKAPI_ATTR VkResult VKAPI_CALL RejectProcessedAllocation(
    VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage*)
{
  ++g_processedAllocationAttempts;
  return VK_ERROR_INITIALIZATION_FAILED;
}

VideoPresentationWorkTicket ProducerTicket(const VideoColorRenderRequest& color,
                                            const GraphicsExecutionContextIdentity& context)
{
  const bool pq = color.desiredOutput.encoding == OutputEncoding::PQ_BT2020;
  VideoPresentationWorkTicket ticket;
  ticket.identity = {1, 1};
  ticket.source = color.identity;
  ticket.handle = color.handle;
  ticket.timelineGeneration = color.identity.timelineGeneration;
  ticket.schedulerLifecycleGeneration = 1;
  ticket.rendererLifecycleGeneration = 1;
  ticket.rendererExecutionGeneration = color.rendererExecutionGeneration;
  ticket.runtimeOwnerIdentity = 1;
  ticket.runtimeGeneration = 1;
  ticket.executionContextGeneration = context.contextGeneration;
  ticket.presentationTargetGeneration = 1;
  ticket.presentationTargetIdentity = {
      {1}, {1},
      {pq ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR,
       pq ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709,
       pq ? OutputColorTransfer::PQ : OutputColorTransfer::SDR,
       OutputColorRange::FULL, color.desiredOutput.encoding},
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN}};
  ticket.outputPolicyAuthorityIdentity = 1;
  ticket.outputPolicyGeneration = 1;
  ticket.rendererPolicyGeneration = 1;
  ticket.displayPolicyGeneration = color.displayGeneration;
  ticket.settingsPolicyGeneration = color.settingsGeneration;
  return ticket;
}


// Fixture-only owner dispatch: use the actual protocol factory and candidate owner,
// but execute their accepted tasks on this isolated connection's owning test thread.
class LinearDescriptionFixtureExecutor final
    : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionOwnerExecutor
{
public:
  KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTask task) override
  {
    using Result = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult;
    if (!task.execute || !task.reconcile)
      return Result::INVALID_TASK;
    m_tasks.emplace_back(std::move(task));
    return Result::ACCEPTED;
  }

  void Drain()
  {
    while (!m_tasks.empty())
    {
      auto task = std::move(m_tasks.front());
      m_tasks.erase(m_tasks.begin());
      try
      {
        task.execute();
      }
      catch (...)
      {
        task.reconcile();
      }
      if (task.ownerCompletionWake)
        task.ownerCompletionWake();
    }
  }

private:
  std::vector<KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTask> m_tasks;
};

// Present the actual completed joined producer allocation, not a clear/test
// image or a separately generated substitute. This is a mapped test window,
// not ordinary Kodi playback or scheduler/activation qualification.
// Physical transport fixture only: render a synthetic RGB input directly into the
// exact acquired WSI image. This does not claim a joined video product or a retained
// output-pool publication. The production WSI lifecycle owns acquire/handoff/present.
void PresentDirectWriteFixture(VulkanRuntimeFoundation& foundation,
                               VulkanWaylandPresentationTarget& target,
                               wayland::display_t& display,
                               wayland::surface_t& surface,
                               wayland::presentation_t& presentation,
                               VulkanLibplaceboBackend& originalBackend,
                               VulkanSdrWaylandPresentationCoordinator& presenter,
                               VulkanSdrWaylandPresentationRequest nativeRequest,
                               bool importPicture = false,
                               bool revokeBeforePresent = false,
                               bool retireBeforeReconcile = false,
                               bool* reusedWrapper = nullptr,
                               std::optional<TargetPixelBounds> videoRectangle = std::nullopt,
                               VulkanRuntimeWaylandTarget* hdrRuntimeTarget = nullptr)
{
  ASSERT_TRUE(!videoRectangle || (importPicture && !revokeBeforePresent));
  ASSERT_TRUE(!revokeBeforePresent || importPicture);
  ASSERT_TRUE(!retireBeforeReconcile || revokeBeforePresent);
  const auto signal = target.Swapchain()->PresentationContract().signal;
  const bool packedHdr = signal == VulkanWaylandPresentationSignal::PQ;
  const bool hdr = packedHdr || signal == VulkanWaylandPresentationSignal::HDR_LINEAR;
  const auto hdrTransfer = packedHdr ? VulkanHdrPixelTransfer::PQ : VulkanHdrPixelTransfer::LINEAR;
  const auto nativeFormat = target.Swapchain()->Format();
  ASSERT_TRUE(!hdr || (importPicture && (revokeBeforePresent || nativeRequest.linearDescription)));
  ProducerHostBuffer buffer(Width, Height, hdr);
  CSoftwareFrameImporter importer;
  std::unique_ptr<VulkanLibplaceboProducerBundle> importedProducer;
  // A held direct recovery renders into an ordinary output target, never a second WSI write.
  std::unique_ptr<VulkanOutputTargetPool> heldDirectPool;
  if (importPicture)
  {
    VulkanLibplaceboProducerBundleRequest request;
    request.device = &foundation.Device();
    request.completion = &foundation.Completion();
    request.targetApi.imageApi.createImage = RejectProcessedAllocation;
    auto created = VulkanLibplaceboProducerBundle::Create(request);
    ASSERT_TRUE(created.Succeeded()) << created.diagnostic;
    importedProducer = std::move(created.bundle);
  }
  auto& backend = importedProducer ? importedProducer->Backend() : originalBackend;
  const auto gpu = backend.Gpu();
  const auto snapshot = backend.Snapshot();
  ASSERT_TRUE(snapshot.IsReady());
  const auto domain = snapshot.executionDomain;
  auto& swapchain = *target.Swapchain();
  auto& lifecycle = *target.Lifecycle();
  const auto context = foundation.Device().ExecutionContext();
  ASSERT_GT(swapchain.ImageCount(), 1U);
  ASSERT_EQ(swapchain.PresentationContract().requiredImageUsage,
            VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
  ASSERT_EQ(swapchain.Extent().width, Width);
  ASSERT_EQ(swapchain.Extent().height, Height);
  VulkanRuntimeGuiGraphInput guiInput{foundation, swapchain.Extent(), 1, 1};
  auto [guiStatus, gui] = VulkanRuntimeGuiGraph::Create(guiInput);
  ASSERT_EQ(guiStatus, VulkanRuntimeGuiGraphStatus::SUCCESS);
  ASSERT_TRUE(gui);
  // Keep all native and libplacebo resources alive through the exact handoff marker.
  // A failed physical fixture drains only during terminal test cleanup, not in the path.
  struct Resources
  {
    pl_gpu gpu{};
    VkDevice device{};
    std::array<pl_tex, 3> input{};
    pl_tex destination{};
    bool markerObserved{};
    ~Resources()
    {
      if (!markerObserved)
      {
        pl_gpu_finish(gpu);
        static_cast<void>(vkDeviceWaitIdle(device));
      }
      for (auto& plane : input)
        if (plane)
          pl_tex_destroy(gpu, &plane);
      // Destination is a borrowed, generation-owned WSI wrapper.
    }
  } resources{gpu, foundation.Device().Get()};
  if (!importPicture)
  {
    const auto format = pl_find_fmt(gpu, PL_FMT_UNORM, 1, 8, 8, PL_FMT_CAP_SAMPLEABLE);
    ASSERT_NE(format, nullptr);
    std::vector<uint8_t> yData(Width * Height, 96);
    std::vector<uint8_t> cData((Width / 2) * (Height / 2), 128);
    const auto makePlane = [&](uint32_t w, uint32_t h, const void* data)
    {
      pl_tex_params params{};
      params.w = static_cast<int>(w);
      params.h = static_cast<int>(h);
      params.format = format;
      params.sampleable = true;
      params.initial_data = data;
      return pl_tex_create(gpu, &params);
    };
    resources.input = {makePlane(Width, Height, yData.data()),
                       makePlane(Width / 2, Height / 2, cData.data()),
                       makePlane(Width / 2, Height / 2, cData.data())};
    for (auto plane : resources.input)
      ASSERT_NE(plane, nullptr);
  }
  ASSERT_EQ(gui->Frame().MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);
  const auto guiDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!gui->Frame().HasCurrentContent() && std::chrono::steady_clock::now() < guiDeadline)
  {
    static_cast<void>(gui->Frame().Poll());
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(gui->Frame().HasCurrentContent());
  auto guiLease = gui->Frame().AcquireCurrentLease();
  if (!guiLease)
    guiLease = gui->Frame().TakeCompletedLease();
  ASSERT_TRUE(guiLease);
  CLibplaceboRenderCore core;
  if (!importPicture)
  {
    ASSERT_TRUE(core.Initialize(snapshot));
  }
  VulkanLibplaceboCompletionProvider completions{gpu, foundation.Completion(), context, domain, 2};
  VulkanWaylandAcquiredImage acquired;
  const auto acquireDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  // The preceding copy fixture used slot zero; use an independent acquire semaphore.
  const uint32_t acquireSlot = importPicture ? 2 : 1;
  ASSERT_GT(swapchain.ImageCount(), acquireSlot);
  auto status = lifecycle.Acquire(swapchain, acquireSlot, 0, acquired);
  while ((status == VulkanWaylandFrameStatus::NOT_READY || status == VulkanWaylandFrameStatus::TIMEOUT ||
          status == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
          status == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING) &&
         std::chrono::steady_clock::now() < acquireDeadline)
  {
    display.roundtrip();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    status = lifecycle.Acquire(swapchain, acquireSlot, 0, acquired);
  }
  ASSERT_TRUE(status == VulkanWaylandFrameStatus::SUCCESS || status == VulkanWaylandFrameStatus::SUBOPTIMAL)
      << static_cast<int>(status);
  ASSERT_NE(acquired.acquireSerial, 0U);
  // Native graphics and libplacebo can borrow the same generation-owned image,
  // but not concurrently. The view alone does not claim or issue GPU work.
  const auto nativeAttachment = lifecycle.ResolveNativeColorAttachment(swapchain, acquired);
  ASSERT_NE(nativeAttachment, VK_NULL_HANDLE);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, acquired), nativeAttachment);
  auto staleAttachmentAcquire = acquired;
  ++staleAttachmentAcquire.acquireSerial;
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, staleAttachmentAcquire), VK_NULL_HANDLE);
  ::testing::Test::RecordProperty("f15_gui_native_attachment", 1);
  // Registration is part of the actual WSI owner, not fixture-owned wrapping.
  VulkanWaylandDirectWriteTarget write;
  ASSERT_EQ(lifecycle.ClaimDirectWrite(swapchain, acquired, foundation.Completion(), write),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle.ResolveNativeColorAttachment(swapchain, acquired), VK_NULL_HANDLE);
  const auto cached = backend.DirectImageTexture(swapchain, write);
  resources.destination = backend.RegisterDirectImage(swapchain, lifecycle, write, foundation.Completion());
  ASSERT_NE(resources.destination, nullptr);
  ASSERT_TRUE(IsLibplaceboRenderTargetTextureCompatible(
      packedHdr ? LibplaceboRenderTargetFormat::UNORM_A2B10G10R10
                : LibplaceboRenderTargetFormat::FLOAT_RGBA_16, resources.destination));
  if (cached)
  {
    ASSERT_EQ(resources.destination, cached);
    if (reusedWrapper)
      *reusedWrapper = true;
  }
  auto staleWrite = write;
  ++staleWrite.acquired.acquireSerial;
  EXPECT_EQ(backend.RegisterDirectImage(swapchain, lifecycle, staleWrite, foundation.Completion()), nullptr);
  const auto returnWait = write.ownershipReturn;
  ASSERT_NE(returnWait.semaphore, VK_NULL_HANDLE);
  ASSERT_EQ(returnWait.value, acquired.acquireSerial);
  uint64_t beforeWrite{};
  ASSERT_EQ(vkGetSemaphoreCounterValue(resources.device, returnWait.semaphore, &beforeWrite),
            VK_SUCCESS);
  ASSERT_LT(beforeWrite, returnWait.value);
  ASSERT_EQ(write.image, swapchain.Image(acquired.index));
  ASSERT_EQ(write.acquired, acquired);
  ASSERT_EQ(write.executionContext, context);
  // Exercise the actual joined execution adapter and its two-owner completion
  // receipt, rather than a hand-written libplacebo render or synthetic marker.
  VulkanGpuCompletionDependency writerCompletion;
  std::optional<RendererCompletionReservation> syntheticReservation;
  std::optional<VideoPresentationWorkTicket> importedTicket;
  std::optional<VulkanJoinedProducerCompletion> importedReceipt;
  if (!importPicture)
  {
    auto read = gui->Targets().BeginLibplaceboRead(std::move(*guiLease), backend);
    ASSERT_TRUE(read);
    CVulkanLibplaceboOutputRenderExecution execution(backend, foundation.Completion(), lifecycle,
        swapchain, write, *read, resources.destination);
    auto color = SdrRequest();
    const LibplaceboLinearCompositionRequest composition{
        gpu, read->Texture(), resources.destination, LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
        {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
         GuiColorDomainQualification::QUALIFIED}, GuiCompositeAlphaSemantics::Canonical(),
        LibplaceboGuiRowOrder::MATCH_DESTINATION, PL_COLOR_TRC_LINEAR};
    CLibplaceboRenderParamsBuilder builder;
    auto params = builder.BuildWithLinearComposition(color, {}, false, composition);
    ASSERT_TRUE(params.IsSuccess() && params.prepared);
    const auto source = YuvFrame(resources.input);
    const auto destination = LinearTarget(resources.destination, color);
    const auto resource = PresentationResourceLease::Primary(RenderFrameHandle{0, 1});
    const RendererWorkIdentity work{{0, 1}, resource, 1};
    const LibplaceboRenderTargetIdentity targetIdentity{context, acquired.imageGeneration};
    const RenderTargetContentIdentity content{targetIdentity, work, work.workGeneration};
    LibplaceboImportedResourceLayout importedLayout;
    importedLayout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    importedLayout.decodedWidth = Width;
    importedLayout.decodedHeight = Height;
    importedLayout.sampleDepth = importedLayout.storageDepth = 8;
    importedLayout.planes = {{0, Width, Height, 1, {PL_CHANNEL_Y, -1, -1, -1}},
                             {1, Width / 2, Height / 2, 1, {PL_CHANNEL_CB, -1, -1, -1}},
                             {2, Width / 2, Height / 2, 1, {PL_CHANNEL_CR, -1, -1, -1}}};
    LibplaceboImportedResourceBundle imported{
        LibplaceboResourceIdentity{resource}, context, LibplaceboFrameImporterKind::SOFTWARE,
        {{0, Width, Height}, {1, Width / 2, Height / 2}, {2, Width / 2, Height / 2}},
        LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(importedLayout)};
    const auto backendLease = backend.AcquireExecutionLease(context, domain);
    ASSERT_TRUE(backendLease.IsAccepted());
    const auto reservation = completions.Reserve(RendererCompletionKey::Render(work), context, domain);
    ASSERT_TRUE(reservation.IsAccepted());
    const LibplaceboRenderRequest authority{{1, 1, 1}, work, {&imported}, targetIdentity,
                                           content, domain, &color};
    LibplaceboRenderExecutionRequest request{authority, &source, &destination,
        &params.prepared->Params(), backendLease, nullptr, &*params.prepared};
    core.SetExecutionApi(execution.Api());
    const auto render = core.ExecuteRenderRequest(request);
    core.SetExecutionApi({});
    ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_EQ(render.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
    ASSERT_EQ(params.prepared->LinearCompositionHookStatus(), LibplaceboCompositionHookStatus::APPLIED);
    ASSERT_TRUE(render.completion && render.postRenderReceipt);
    const auto guiWait = read->ReturnedOwnershipWait(foundation.Completion());
    ASSERT_TRUE(guiWait);
    ASSERT_NE(guiWait->semaphore, returnWait.semaphore);
    const auto beforeMarker = foundation.Completion().LastAllocatedValue();
    ASSERT_EQ(completions.AttachAfterIssue(reservation.reservation, *render.postRenderReceipt),
              RendererCompletionProviderStatus::SUCCESS);
    ASSERT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker + 1);
    const auto writerProof = completions.AcceptedCompletionDependency(reservation.reservation);
    ASSERT_TRUE(writerProof);
    writerCompletion = *writerProof;
    syntheticReservation = reservation.reservation;
    ASSERT_TRUE(writerCompletion.WaitsFor(returnWait));
    ASSERT_TRUE(writerCompletion.WaitsFor(*guiWait));
    ASSERT_EQ(lifecycle.Record(acquired.index)->directProducerCompletion, writerCompletion.Token());
  }
  else
  {
    auto& producer = *importedProducer;
    auto color = hdr ? PqRequest() : SdrRequest();
    if (hdr)
    {
      // Match the already qualified F13/F14 native HDR10 processing request.
      const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
      color.source = BuildUnknownVideoSourceColorState(Width, Height, Width, Height,
          AV_PIX_FMT_YUV420P10LE, encoding);
      color.source.classification = VideoSourceClassification::HDR10;
      color.desiredOutput.renderTarget.minimumLuminanceNits = 1e-6F;
      color.outputEnvironment->guiReferenceWhiteNits = 219.7096F;
      color.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
      color.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
      color.processing.colorMap.toneMapParameter = 1.0;
      color.outputProcessingIntent.reset();
    }
    const auto ticket = ProducerTicket(color, context);
    ASSERT_TRUE(ticket.IsValid());
    importedTicket = ticket;
    QualifiedVideoExecutionContributors contributors;
    contributors.presentationWorkTicket = ticket;
    const auto qualified = QualifiedVideoExecution::Process(color, contributors);
    ASSERT_TRUE(qualified.IsGenerationQualified());
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    picture.pixelFormat = hdr ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    picture.iWidth = Width;
    picture.iHeight = Height;
    picture.videoBuffer = &buffer;
    // Use the existing logical transform contract, including native PQ policy for HDR.
    VulkanOutputTransformContract transform;
    transform.inputExecutionContext = context;
    transform.inputExtent = {Width, Height};
    transform.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
    transform.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    transform.inputReferenceWhiteIsSdr = true;
    transform.inputPremultipliedAlpha = true;
    transform.logicalComposition = VulkanLogicalCompositionContract{
        context, {Width, Height}, transform.inputFormat, transform.inputMode, true, true};
    transform.surfaceEncoding = OutputSurfaceEncoding::SDR;
    transform.primaries = OutputColorPrimaries::BT709;
    transform.transfer = OutputColorTransfer::SDR;
    transform.range = OutputColorRange::FULL;
    transform.channelDepth = 16;
    transform.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    transform.encoding = color.desiredOutput.encoding;
    transform.outputWidth = Width;
    transform.outputHeight = Height;
    transform.minimumLuminanceNits = color.desiredOutput.renderTarget.minimumLuminanceNits;
    transform.peakLuminanceNits = color.desiredOutput.renderTarget.peakLuminanceNits;
    transform.luminanceSource = color.desiredOutput.renderTarget.luminanceSource;
    transform.sdrReferenceWhiteNits = *color.outputEnvironment->guiReferenceWhiteNits;
    transform.videoProvenance = VideoOutputContractGenerations{
        ticket.rendererPolicyGeneration, ticket.displayPolicyGeneration,
        ticket.settingsPolicyGeneration, 1, 1, 0, 1, context.contextGeneration, 1, 0};
    if (hdr)
    {
      const OutputPolicyGenerationIdentity policy{ticket.outputPolicyAuthorityIdentity,
                                                   ticket.outputPolicyGeneration};
      const VulkanRuntimePqOutputContract nativeContract{
          {policy, OutputColorTransfer::PQ, OutputColorPrimaries::BT2020, std::nullopt},
          {ticket.runtimeOwnerIdentity},
          {context, {Width, Height}, {VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, policy}, 1},
          nativeFormat, OutputColorRange::FULL, VulkanHdrOutputChannelDepth(hdrTransfer),
          HdrLinearWorkingScale::NITS_PER_UNIT, 19, hdrTransfer};
      const auto resolved = ResolveVulkanGuiOnlyPqOutputTransformContract(
          nativeContract, *color.outputEnvironment);
      ASSERT_TRUE(resolved.IsValid());
      transform = *resolved.contract;
    }
    ASSERT_TRUE(transform.IsValid());
    const auto content = gui->Targets().CurrentContentIdentity();
    ASSERT_TRUE(content);
    const auto guiSlot = guiLease->Identity();
    const auto guiReader = guiLease->ConsumerLeaseIdentity();
    VulkanJoinedProducerDirectDestination direct{target, lifecycle, swapchain, write};
    VulkanJoinedProducerDestination destination{gui->Targets(), *guiLease, nullptr, ticket,
        *content, {}, LibplaceboGuiRowOrder::MATCH_DESTINATION,
        {transform, 19, target.Identity().swapchainGeneration}};
    destination.direct = &direct;
    destination.videoRectangle = videoRectangle;
    if (hdr)
      destination.activeTarget = PresentationTargetUseCorrelation{
          {ticket.presentationTargetGeneration}, ticket.presentationTargetIdentity};
    const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL, RendererFieldPass::FRAME};
    const auto allocationsBefore = g_processedAllocationAttempts;
    const auto beforeMarker = foundation.Completion().LastAllocatedValue();
    const auto readsBefore = buffer.PlaneReads();
    // A stale acquisition cannot even import the source or transfer GUI ownership.
    ++direct.target.acquired.acquireSerial;
    const auto rejected = producer.ExecuteProduction(picture, qualified, field, color, importer,
        Width, Height, 1, nullptr, nullptr, &destination);
    EXPECT_EQ(rejected.status, LibplaceboOperationStatus::UNSUPPORTED);
    EXPECT_EQ(buffer.PlaneReads(), readsBefore);
    EXPECT_TRUE(guiLease->IsValid());
    EXPECT_FALSE(lifecycle.Record(acquired.index)->directProducerStarted);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker);
    direct.target = write;
    if (hdr)
    {
      // HDR requires the exact active target/policy in addition to the native
      // acquisition. Rejection must not consume either source or GUI owner.
      const auto exact = destination.activeTarget;
      destination.activeTarget.reset();
      const auto missingTarget = producer.ExecuteProduction(picture, qualified, field, color,
          importer, Width, Height, 1, nullptr, nullptr, &destination);
      EXPECT_EQ(missingTarget.status, LibplaceboOperationStatus::UNSUPPORTED);
      EXPECT_EQ(buffer.PlaneReads(), readsBefore);
      EXPECT_TRUE(guiLease->IsValid());
      EXPECT_FALSE(lifecycle.Record(acquired.index)->directProducerStarted);
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker);
      destination.activeTarget = exact;
      ++destination.binding.transform.nativePqPolicy->generation;
      const auto wrongPolicy = producer.ExecuteProduction(picture, qualified, field, color,
          importer, Width, Height, 1, nullptr, nullptr, &destination);
      EXPECT_EQ(wrongPolicy.status, LibplaceboOperationStatus::UNSUPPORTED);
      EXPECT_EQ(buffer.PlaneReads(), readsBefore);
      EXPECT_TRUE(guiLease->IsValid());
      EXPECT_FALSE(lifecycle.Record(acquired.index)->directProducerStarted);
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker);
      destination.binding.transform = transform;
    }
    if (videoRectangle)
    {
      destination.videoRectangle = TargetPixelBounds{0, 0, Width + 1, Height};
      const auto invalidGeometry = producer.ExecuteProduction(picture, qualified, field, color,
          importer, Width, Height, 1, nullptr, nullptr, &destination);
      EXPECT_EQ(invalidGeometry.status, LibplaceboOperationStatus::UNSUPPORTED);
      EXPECT_EQ(buffer.PlaneReads(), readsBefore);
      EXPECT_TRUE(guiLease->IsValid());
      EXPECT_FALSE(lifecycle.Record(acquired.index)->directProducerStarted);
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker);
      destination.videoRectangle = videoRectangle;
      ::testing::Test::RecordProperty("f15_direct_invalid_rectangle_rejected", 1);
    }
    const auto rendered = producer.ExecuteProduction(picture, qualified, field, color, importer,
        Width, Height, 1, nullptr, nullptr, &destination);
    picture.videoBuffer = nullptr;
    ASSERT_EQ(rendered.status, LibplaceboOperationStatus::SUCCESS) << rendered.rejectionPredicate;
    ASSERT_EQ(rendered.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
    EXPECT_EQ(rendered.joinedPqDomainBounded, hdr);
    ASSERT_TRUE(rendered.work.IsValid() && rendered.completion);
    EXPECT_GT(buffer.PlaneReads(), readsBefore);
    EXPECT_EQ(g_processedAllocationAttempts, allocationsBefore);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeMarker + 1);
    EXPECT_FALSE(producer.Publication().Current());
    EXPECT_EQ(producer.Target(), nullptr);
    const auto token = lifecycle.Record(acquired.index)->directProducerCompletion;
    ASSERT_TRUE(token.IsValid());
    EXPECT_TRUE(gui->Targets().HasPendingConsumerUse(guiSlot, guiReader, token));
    const VideoPresentationDirectOutputIdentity identity{swapchain.SurfaceGeneration(),
        acquired.swapchainGeneration, acquired.index, acquired.imageGeneration, acquired.acquireSerial};
    EXPECT_FALSE(producer.TakeDirectJoinedCompletion(ticket, identity));
    const GuiCompositionColorDomain guiDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
        GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
    if (retireBeforeReconcile)
    {
      ASSERT_EQ(producer.RetireRendererFrame(ticket.handle, RendererRetirementReason::SHUTDOWN),
                RendererRetirementNotificationStatus::ACCEPTED);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto completion = producer.Reconcile(picture.identity,
        VideoSourceLifetimeIdentity::FromPicture(picture.identity), guiDomain);
    while (completion.status == RendererCompletionReconcileStatus::PENDING &&
           std::chrono::steady_clock::now() < deadline)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      completion = producer.Reconcile(picture.identity,
          VideoSourceLifetimeIdentity::FromPicture(picture.identity), guiDomain);
    }
    ASSERT_EQ(completion.status, RendererCompletionReconcileStatus::SUCCESS);
    if (revokeBeforePresent && !retireBeforeReconcile)
    {
      ASSERT_EQ(producer.RetireRendererFrame(ticket.handle, RendererRetirementReason::SHUTDOWN),
                RendererRetirementNotificationStatus::ACCEPTED);
    }
    auto foreign = identity;
    ++foreign.acquireSerial;
    EXPECT_FALSE(producer.TakeDirectJoinedCompletion(ticket, foreign));
    auto foreignTicket = ticket;
    ++foreignTicket.identity.value;
    EXPECT_FALSE(producer.TakeDirectJoinedCompletion(foreignTicket, identity));
    EXPECT_FALSE(producer.TakeJoinedCompletion(ticket, VulkanOutputTargetHandle{}));
    importedReceipt = producer.TakeDirectJoinedCompletion(ticket, identity);
    ASSERT_TRUE(importedReceipt);
    ASSERT_EQ(importedReceipt->directOutput, std::optional{identity});
    EXPECT_EQ(importedReceipt->directReleaseOnly, revokeBeforePresent);
    EXPECT_FALSE(importedReceipt->outputHandle.IsValid());
    EXPECT_EQ(importedReceipt->work, rendered.work);
    EXPECT_EQ(importedReceipt->guiContent, *content);
    EXPECT_EQ(importedReceipt->binding.outputTransformGeneration, 19U);
    EXPECT_EQ(importedReceipt->completion, token);
    EXPECT_EQ(importedReceipt->encoding, color.desiredOutput.encoding);
    EXPECT_EQ(importedReceipt->format, nativeFormat);
    if (hdr)
    {
      ASSERT_TRUE(QualifyVulkanPqInputEnvelope(transform, importedReceipt->signalEnvelope,
          acquired.imageGeneration, acquired.imageGeneration).IsValid());
      EXPECT_EQ(importedReceipt->signalEnvelope.provenance,
                LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED);
    }
    ASSERT_TRUE(importedReceipt->directDependency);
    writerCompletion = *importedReceipt->directDependency;
    ASSERT_EQ(writerCompletion.Token(), token);
    ASSERT_TRUE(writerCompletion.WaitsFor(returnWait));
    EXPECT_FALSE(producer.TakeDirectJoinedCompletion(ticket, identity));
    EXPECT_FALSE(producer.Publication().Current());
    if (!revokeBeforePresent && !hdr && !videoRectangle)
    {
      // Paused GUI refresh of a picture last written directly (M3): the exact ticket may be
      // re-rendered once into a pool output target from the retained source, only after the
      // direct receipt has its owner, and never by a second direct write.
      auto native = CreateVulkanOwnedImage({}, foundation.Device().PhysicalDevice(),
          foundation.Device().Get(), {context, nativeFormat, {Width, Height},
          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
      ASSERT_TRUE(native.image);
      std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
      targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
          std::move(native.image), foundation.Commands(), foundation.Completion(), context));
      heldDirectPool = std::make_unique<VulkanOutputTargetPool>(std::move(targets),
          foundation.Completion(), context, VkExtent2D{Width, Height}, nativeFormat, 1);
      static_cast<void>(gui->Targets().Poll());
      auto heldGui = gui->Frame().AcquireCurrentLease();
      ASSERT_TRUE(heldGui);
      const auto heldContent = gui->Targets().CurrentContentIdentity();
      ASSERT_TRUE(heldContent);
      VulkanOutputTargetLease heldOutput;
      ASSERT_EQ(heldDirectPool->Acquire(heldOutput), VulkanOutputTargetPoolStatus::ACQUIRED);
      VulkanJoinedProducerDestination held{gui->Targets(), *heldGui, &heldOutput, ticket,
          *heldContent, heldOutput.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          {transform, 19, target.Identity().swapchainGeneration}};
      const auto marker = foundation.Completion().LastAllocatedValue();
      const auto planeReads = buffer.PlaneReads();
      const auto expectRefused = [&](const char* predicate,
                                     LibplaceboOperationStatus status =
                                         LibplaceboOperationStatus::STALE_RESOURCE) {
        SCOPED_TRACE(predicate);
        picture.videoBuffer = &buffer;
        const auto refused = producer.ExecuteProduction(picture, qualified, field, color,
            importer, Width, Height, 1, nullptr, nullptr, &held);
        picture.videoBuffer = nullptr;
        EXPECT_EQ(refused.status, status) << refused.rejectionPredicate;
        EXPECT_EQ(refused.rejectionPredicate, predicate);
        EXPECT_EQ(foundation.Completion().LastAllocatedValue(), marker);
        EXPECT_EQ(buffer.PlaneReads(), planeReads);
        EXPECT_TRUE(heldGui->IsValid());
        EXPECT_TRUE(heldOutput.IsValid());
      };
      // An unqualified second issue of the same ticket stays refused.
      expectRefused("JOINED_RECOVERY_REQUIRES_EXACT_RETIRED_OUTPUT");
      // A direct product has no retired pool output: naming one as well is ambiguous.
      held.heldDirectRecovery = true;
      held.retiredOutput = heldOutput.Handle();
      expectRefused("JOINED_RECOVERY_KIND_AMBIGUOUS");
      held.retiredOutput.reset();
      // A held direct recovery never issues another WSI write: the already written acquisition
      // is refused as a destination before recovery admission is reached.
      held.direct = &direct;
      expectRefused("JOINED_PRODUCER_DESTINATION_NOT_QUALIFIED",
                    LibplaceboOperationStatus::UNSUPPORTED);
      held.direct = nullptr;
      picture.videoBuffer = &buffer;
      const auto rerendered = producer.ExecuteProduction(picture, qualified, field, color,
          importer, Width, Height, 1, nullptr, nullptr, &held);
      picture.videoBuffer = nullptr;
      ASSERT_EQ(rerendered.status, LibplaceboOperationStatus::SUCCESS)
          << rerendered.rejectionPredicate;
      ASSERT_EQ(rerendered.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
      EXPECT_EQ(rerendered.work.slot, rendered.work.slot);
      EXPECT_NE(rerendered.work.workGeneration, rendered.work.workGeneration);
      // The retained source is reused; nothing is imported again.
      EXPECT_EQ(buffer.PlaneReads(), planeReads);
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), marker + 1);
      EXPECT_EQ(lifecycle.Record(acquired.index)->directProducerCompletion, token);
      auto heldDone = producer.Reconcile(picture.identity,
          VideoSourceLifetimeIdentity::FromPicture(picture.identity), guiDomain);
      const auto heldDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (heldDone.status == RendererCompletionReconcileStatus::PENDING &&
             std::chrono::steady_clock::now() < heldDeadline)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        heldDone = producer.Reconcile(picture.identity,
            VideoSourceLifetimeIdentity::FromPicture(picture.identity), guiDomain);
      }
      ASSERT_EQ(heldDone.status, RendererCompletionReconcileStatus::SUCCESS);
      EXPECT_FALSE(producer.TakeDirectJoinedCompletion(ticket, identity));
      const auto heldReceipt = producer.TakeJoinedCompletion(ticket, heldOutput.Handle());
      ASSERT_TRUE(heldReceipt);
      EXPECT_EQ(heldReceipt->work, rerendered.work);
      EXPECT_FALSE(heldReceipt->directOutput);
      ASSERT_EQ(heldOutput.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
      EXPECT_TRUE(heldOutput.HasCompletedLibplaceboWrite(heldReceipt->completion));
      // The pool product now supersedes the direct one: a further held direct recovery of the
      // ticket is refused; later refreshes follow the ordinary retired-output recovery.
      static_cast<void>(gui->Targets().Poll());
      auto againGui = gui->Frame().AcquireCurrentLease();
      ASSERT_TRUE(againGui);
      VulkanOutputTargetLease againOutput;
      ASSERT_EQ(heldOutput.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      ASSERT_EQ(heldDirectPool->Acquire(againOutput), VulkanOutputTargetPoolStatus::ACQUIRED);
      VulkanJoinedProducerDestination again{gui->Targets(), *againGui, &againOutput, ticket,
          *gui->Targets().CurrentContentIdentity(), againOutput.Handle(),
          LibplaceboGuiRowOrder::MATCH_DESTINATION,
          {transform, 19, target.Identity().swapchainGeneration}};
      again.heldDirectRecovery = true;
      const auto againMarker = foundation.Completion().LastAllocatedValue();
      picture.videoBuffer = &buffer;
      const auto second = producer.ExecuteProduction(picture, qualified, field, color,
          importer, Width, Height, 1, nullptr, nullptr, &again);
      picture.videoBuffer = nullptr;
      EXPECT_EQ(second.status, LibplaceboOperationStatus::STALE_RESOURCE);
      EXPECT_EQ(second.rejectionPredicate, "HELD_DIRECT_RECOVERY_NOT_EXACT");
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), againMarker);
      ASSERT_EQ(againOutput.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
      ASSERT_EQ(gui->Targets().ReleaseUnconsumed(*againGui), VulkanGuiTargetPoolStatus::ACQUIRED);
      ::testing::Test::RecordProperty("m3_held_direct_pool_recovery", 1);
    }
    if (!revokeBeforePresent)
    {
      ::testing::Test::RecordProperty("f15_imported_picture_direct_write", 1);
      ::testing::Test::RecordProperty("f15_imported_picture_exact_receipt", 1);
    }
  }
  if (revokeBeforePresent)
  {
    ASSERT_TRUE(importedTicket && importedProducer && importedReceipt);
    ASSERT_FALSE(lifecycle.Record(acquired.index)->presentOperation);
    const auto ownerMarker = lifecycle.Record(acquired.index)->directProducerCompletion;
    ASSERT_TRUE(ownerMarker.IsValid());
    ASSERT_EQ(ownerMarker, writerCompletion.Token());
    // Release must not depend on forwarding producer-owned presentation evidence.
    importedReceipt.reset();
    writerCompletion = {};
    const auto beforeRelease = foundation.Completion().LastAllocatedValue();
    // Held textures cannot legally be polled; the accepted owner marker proves
    // the GPU return, while the backend retains its host wrapper references.
    ASSERT_TRUE(swapchain.HasActiveDirectWrappers());
    EXPECT_FALSE(swapchain.RetireDirectWrappers());
    ASSERT_EQ(foundation.Completion().Poll(ownerMarker), VulkanCompletionPollStatus::COMPLETE);
    uint64_t returnedValue{};
    ASSERT_EQ(vkGetSemaphoreCounterValue(resources.device, returnWait.semaphore, &returnedValue),
              VK_SUCCESS);
    ASSERT_EQ(returnedValue, returnWait.value);
    ::testing::Test::RecordProperty("f15_owner_return_timeline", 1);
    ASSERT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, write, foundation.Completion()),
              VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_FALSE(swapchain.HasActiveDirectWrappers());
    // Native release invalidates the acquisition, not the cached wrapper.
    // Access must be denied until a new exact acquisition is claimed.
    ASSERT_EQ(backend.DirectImageTexture(swapchain, write), nullptr);
    ASSERT_EQ(backend.RegisterDirectImage(swapchain, lifecycle, write,
                                          foundation.Completion()), nullptr);
    ::testing::Test::RecordProperty("f15_released_acquisition_rejected", 1);
    EXPECT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::FREE);
    EXPECT_FALSE(lifecycle.Record(acquired.index)->directWriteClaimed);
    EXPECT_FALSE(lifecycle.Record(acquired.index)->presentOperation);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), beforeRelease);
    EXPECT_EQ(lifecycle.ReleaseCompletedDirectWrite(swapchain, write, foundation.Completion()),
              VulkanWaylandFrameStatus::INVALID_STATE);
    resources.markerObserved = true;
    ASSERT_EQ(importedProducer->ReleaseRendererFrame(importedTicket->handle, importer, importer),
              RendererReleaseStatus::RELEASED);
    static_cast<void>(gui->Targets().Poll());
    gui.reset();
    const auto retirementDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (foundation.Retirement().PendingCount() &&
           std::chrono::steady_clock::now() < retirementDeadline)
    {
      foundation.Retirement().Poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(foundation.Retirement().PendingCount(), 0U);
    EXPECT_TRUE(importedProducer->CanShutdownBackend());
    EXPECT_FALSE(pl_gpu_is_failed(gpu));
    ::testing::Test::RecordProperty(retireBeforeReconcile ?
        "f15_revoked_direct_retired_before_reconcile" :
        "f15_revoked_direct_retired_before_transfer", 1);
    ::testing::Test::RecordProperty("f15_revoked_direct_release", 1);
    ::testing::Test::RecordProperty("f15_revoked_direct_owner_marker_only", 1);
    ::testing::Test::RecordProperty("f15_revoked_direct_no_extra_submission", 1);
    ::testing::Test::RecordProperty("f15_revoked_direct_acquire_serial", std::to_string(acquired.acquireSerial));
    if (hdr)
    {
      ::testing::Test::RecordProperty("f15_hdr_joined_wsi_write", 1);
      ::testing::Test::RecordProperty("f15_hdr_joined_wsi_revoked_release", 1);
    }
    return;
  }
  ASSERT_FALSE(presenter.IsPending());
  const auto copyRequest = nativeRequest;
  nativeRequest.publication = nullptr;
  ASSERT_TRUE(nativeRequest.linearDescription);
  wayland::presentation_feedback_t feedback;
  unsigned presented = 0, discarded = 0, issued = 0, finished = 0;
  std::optional<VulkanWaylandPresentOperationIdentity> issuedIdentity;
  VulkanWaylandNativeFeedbackOwner feedbackOwner;
  feedbackOwner.beginIssue = [&](const VulkanWaylandPresentOperationIdentity& identity,
                                 bool& created)
  {
    if (issued || identity.executionContext != context ||
        identity.swapchainGeneration != acquired.swapchainGeneration ||
        identity.imageGeneration != acquired.imageGeneration ||
        identity.surfaceGeneration != swapchain.SurfaceGeneration())
      return false;
    feedback = presentation.feedback(surface);
    feedback.on_presented() = [&](uint32_t, uint32_t, uint32_t, uint32_t,
                                  uint32_t, uint32_t, const wayland::presentation_feedback_kind&)
    { ++presented; };
    feedback.on_discarded() = [&]() { ++discarded; };
    issuedIdentity = identity;
    created = true;
    ++issued;
    return true;
  };
  feedbackOwner.finishIssue = [&](const VulkanWaylandPresentOperationIdentity& identity,
                                   const VulkanWaylandPresentOperation& operation)
  {
    EXPECT_EQ(issuedIdentity, std::optional{identity});
    EXPECT_EQ(operation.identity, identity);
    EXPECT_EQ(operation.enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
    ++finished;
  };
  nativeRequest.feedbackOwner = feedbackOwner;
  const auto attachmentCurrent = [&](const VulkanWaylandPresentOperationIdentity& identity)
  {
    return issuedIdentity == std::optional{identity};
  };
  struct FixturePermitState
  {
    VideoPresentationPermit permit;
    unsigned reserved{}, begun{}, finished{}, cancelled{};
  } permits{};
  const auto nativeTicket = importedTicket.value_or(ProducerTicket(SdrRequest(), context));
  const uint64_t transformGeneration =
      importedReceipt ? importedReceipt->binding.outputTransformGeneration : 19;
  {
    const auto& ticket = nativeTicket;
    auto& permit = permits.permit;
    permit.identity = {1, 1};
    permit.workTicket = ticket;
    permit.workTicketIdentity = ticket.identity;
    permit.source = ticket.source;
    permit.handle = ticket.handle;
    permit.timelineGeneration = ticket.timelineGeneration;
    permit.schedulerLifecycleGeneration = ticket.schedulerLifecycleGeneration;
    permit.workTicketAuthorityGeneration = ticket.identity.authorityGeneration;
    permit.rendererLifecycleGeneration = ticket.rendererLifecycleGeneration;
    permit.rendererExecutionGeneration = ticket.rendererExecutionGeneration;
    permit.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
    permit.runtimeGeneration = ticket.runtimeGeneration;
    permit.executionContextGeneration = ticket.executionContextGeneration;
    permit.presentationTargetGeneration = ticket.presentationTargetGeneration;
    permit.presentationTargetIdentity = ticket.presentationTargetIdentity;
    permit.feedbackId = 1;
    auto& output = permit.output;
    output.workTicketIdentity = ticket.identity;
    output.source = ticket.source;
    output.targetGeneration = ticket.presentationTargetGeneration;
    output.imageGeneration = acquired.imageGeneration;
    output.executionContextGeneration = ticket.executionContextGeneration;
    output.runtimeOwnerIdentity = ticket.runtimeOwnerIdentity;
    output.runtimeGeneration = ticket.runtimeGeneration;
    output.completionTimelineValue = writerCompletion.Token().timelineValue;
    output.outputTransformGeneration = transformGeneration;
    output.directOutput = VideoPresentationDirectOutputIdentity{swapchain.SurfaceGeneration(),
        acquired.swapchainGeneration, acquired.index, acquired.imageGeneration, acquired.acquireSerial};
    if (importedReceipt)
    {
      ASSERT_EQ(output.directOutput, importedReceipt->directOutput);
    }
    ASSERT_TRUE(permit.IsValid());
    VideoPresentationPermitCallbacks callbacks{};
    callbacks.context = &permits;
    callbacks.reserveIssue = [](void* context, const VideoPresentationWorkTicket& ticket,
        const VideoPresentationOutputIdentity& output, uint64_t feedback)
        -> std::optional<VideoPresentationPermit>
    {
      auto& p = *static_cast<FixturePermitState*>(context);
      if (p.reserved || p.permit.workTicket != ticket || p.permit.output != output ||
          p.permit.feedbackId != feedback)
        return std::nullopt;
      ++p.reserved;
      return p.permit;
    };
    callbacks.beginIssue = [](void* context, const VideoPresentationPermit& permit) noexcept
    {
      auto& p = *static_cast<FixturePermitState*>(context);
      if (p.reserved != 1 || p.begun || p.permit != permit)
        return false;
      ++p.begun;
      return true;
    };
    callbacks.finishIssue = [](void* context, const VideoPresentationPermit& permit,
        VideoPresentationIssueResult result, const VideoPresentationNativeAttemptIdentity& attempt) noexcept
    {
      auto& p = *static_cast<FixturePermitState*>(context);
      EXPECT_EQ(p.permit, permit);
      EXPECT_EQ(result, VideoPresentationIssueResult::ACCEPTED);
      EXPECT_TRUE(attempt.IsValid());
      EXPECT_EQ(attempt.imageGeneration, permit.output.imageGeneration);
      EXPECT_EQ(attempt.swapchainGeneration, permit.output.directOutput->swapchainGeneration);
      ++p.finished;
    };
    callbacks.cancelIssue = [](void* context, const VideoPresentationPermit&) noexcept
    { ++static_cast<FixturePermitState*>(context)->cancelled; };
    nativeRequest.presentationFeedbackId = permit.feedbackId;
    nativeRequest.videoPermitOutput = output;
    nativeRequest.videoPermitCallbacks = callbacks;
  }
  const auto ownerIssue = nativeRequest.beforeNativePresent;
  nativeRequest.beforeNativePresent = attachmentCurrent;
  VulkanPqPresentationRpuFeedbackJoin rpuFeedback;
  if (hdr)
  {
    ASSERT_TRUE(ownerIssue);
    const auto issue = [&](const VulkanWaylandPresentOperationIdentity& identity) {
      return attachmentCurrent(identity) && ownerIssue(identity);
    };
    const auto createExecutor = [&]() {
      auto e = std::make_unique<VulkanWaylandPresentationExecutor>(swapchain, lifecycle,
          foundation.Commands(), foundation.Completion(), foundation.Device().QueueAuthority(),
          VulkanQueueCoordinate{foundation.Device().PresentFamily(), 0}, context);
      e->SetPresentationFeedbackIdentity(nativeRequest.presentationFeedbackId);
      e->SetNativeFeedbackOwner(feedbackOwner);
      e->SetVideoPresentationAuthority(nativeRequest.videoPermitOutput, nativeRequest.videoPermitCallbacks);
      return e;
    };
    std::optional<VulkanWaylandPresentOperation> operation;
    const auto before = foundation.Completion().LastAllocatedValue();
    {
      auto rejected = createExecutor();
      EXPECT_EQ(rejected->ExecuteDirect(acquired, writerCompletion, nativeTicket,
          transformGeneration, issue, &operation), VulkanWaylandPresentationStatus::INVALID_INPUT);
      EXPECT_FALSE(operation);
    }
    {
      auto foreign = nativeTicket;
      ++foreign.outputPolicyGeneration;
      auto rejected = createExecutor();
      EXPECT_EQ(rejected->ExecuteDirect(acquired, writerCompletion, foreign,
          transformGeneration, issue, &operation, nativeRequest.linearDescription),
          VulkanWaylandPresentationStatus::INVALID_INPUT);
      EXPECT_FALSE(operation);
    }
    EXPECT_EQ(permits.reserved, 0U);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), before);
    EXPECT_FALSE(lifecycle.Record(acquired.index)->directHandoffAttempted);
    ::testing::Test::RecordProperty("f15_hdr_direct_invalid_authority_rejected", 1);
    ASSERT_NE(hdrRuntimeTarget, nullptr);
    ASSERT_EQ(&hdrRuntimeTarget->Target(), &target);
    const OutputPolicyGenerationIdentity policy{nativeTicket.outputPolicyAuthorityIdentity,
                                                 nativeTicket.outputPolicyGeneration};
    VulkanRuntimeCompositionGraphInput compositionInput{foundation, gui.get(), {Width, Height}, 2,
        {}, {VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, policy}};
    auto [compositionStatus, composition] = VulkanRuntimeCompositionGraph::Create(compositionInput);
    ASSERT_EQ(compositionStatus, VulkanRuntimeCompositionGraphStatus::SUCCESS);
    ASSERT_TRUE(composition);
    VulkanRuntimePqOutputGraphInput outputInput{foundation.Device(), foundation.Commands(),
        foundation.Completion(), *composition, {nativeTicket.runtimeOwnerIdentity},
        nativeTicket.runtimeGeneration, {Width, Height}, nativeFormat, 3};
    outputInput.guiPool = &gui->Targets();
    auto [outputStatus, outputGraph] = VulkanRuntimePqOutputGraph::Create(outputInput);
    ASSERT_EQ(outputStatus, VulkanRuntimePqOutputGraphStatus::SUCCESS);
    ASSERT_TRUE(outputGraph);
    using GraphStatus = VulkanRuntimePqPresentationGraphStatus;
    auto [graphStatus, graph] = VulkanRuntimePqPresentationGraph::Create(
        {foundation, *hdrRuntimeTarget, *outputGraph});
    ASSERT_EQ(graphStatus, GraphStatus::SUCCESS);
    ASSERT_TRUE(graph);
    ASSERT_TRUE(graph->CanAcceptDirect());
    ASSERT_FALSE(graph->HasOutstandingOwnership());
    const auto issueDirect = [&](const VideoPresentationWorkTicket& work,
        const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>& description) {
      return graph->PresentDirect(acquired, writerCompletion, work, transformGeneration,
          description, nativeRequest.videoPermitCallbacks, nativeRequest.presentationFeedbackId,
          feedbackOwner, issue, &operation, importedReceipt->qualifiedRpuRenderInputAttached);
    };
    ASSERT_TRUE(importedReceipt);
    auto foreignOwner = nativeTicket;
    ++foreignOwner.runtimeGeneration;
    EXPECT_EQ(issueDirect(foreignOwner, nativeRequest.linearDescription), GraphStatus::INVALID_INPUT);
    EXPECT_EQ(issueDirect(nativeTicket, {}), GraphStatus::INVALID_INPUT);
    EXPECT_FALSE(operation);
    EXPECT_FALSE(graph->HasOutstandingOwnership());
    EXPECT_FALSE(graph->SubmittedRpuEvidence());
    EXPECT_EQ(permits.reserved, 0U);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), before);
    ASSERT_EQ(issueDirect(nativeTicket, nativeRequest.linearDescription), GraphStatus::SUBMITTED);
    ASSERT_TRUE(operation && operation->releaseFenceRequired);
    ASSERT_EQ(operation->enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
    ASSERT_TRUE(graph->IsPending());
    ASSERT_TRUE(graph->HasSubmittedPresentationWork());
    ASSERT_TRUE(graph->HasOutstandingOwnership());
    EXPECT_FALSE(graph->HasPendingAcquire());
    EXPECT_FALSE(graph->CanAcceptDirect());
    auto successor = nativeTicket;
    ++successor.identity.value;
    ++successor.source.sequence;
    ++successor.handle.generation;
    ASSERT_TRUE(successor.IsValid());
    EXPECT_EQ(graph->SubmittedPredecessorForDirectPreparation(successor),
              std::optional{nativeTicket});
    EXPECT_FALSE(graph->SubmittedPredecessorForDirectPreparation(nativeTicket));
    auto foreignSuccessor = successor;
    ++foreignSuccessor.runtimeGeneration;
    EXPECT_FALSE(graph->SubmittedPredecessorForDirectPreparation(foreignSuccessor));
    foreignSuccessor = successor;
    ++foreignSuccessor.source.epoch;
    EXPECT_FALSE(graph->SubmittedPredecessorForDirectPreparation(foreignSuccessor));
    foreignSuccessor = successor;
    ++foreignSuccessor.settingsPolicyGeneration;
    EXPECT_FALSE(graph->SubmittedPredecessorForDirectPreparation(foreignSuccessor));
    EXPECT_FALSE(graph->ReadyOutput());
    EXPECT_FALSE(graph->SubmittedOutput());
    const auto evidence = graph->SubmittedRpuEvidence();
    ASSERT_TRUE(evidence);
    EXPECT_TRUE(evidence->IsValid());
    EXPECT_EQ(evidence->directOutput, std::optional{permits.permit.output});
    EXPECT_EQ(evidence->workTicket, importedReceipt->ticket);
    EXPECT_EQ(evidence->qualifiedRpuRenderInputAttached,
              importedReceipt->qualifiedRpuRenderInputAttached);
    EXPECT_FALSE(evidence->outputHandle.IsValid());
    EXPECT_EQ(evidence->outputPublicationGeneration, 0U);
    ASSERT_TRUE(rpuFeedback.RecordSubmitted(*evidence, swapchain.SurfaceGeneration()));
    EXPECT_FALSE(graph->PendingCopyCompletionToken());
    EXPECT_FALSE(outputGraph->HasOutstandingOwnership());
    EXPECT_EQ(graph->CancelPendingAcquire(), GraphStatus::FAILED);
    EXPECT_EQ(graph->PresentCompletedOutput(), GraphStatus::PENDING);
    EXPECT_EQ(issueDirect(nativeTicket, nativeRequest.linearDescription), GraphStatus::PENDING);
    EXPECT_FALSE(operation);
    ASSERT_EQ(finished, 1U);
    ASSERT_EQ(issued, 1U);
    EXPECT_EQ(foundation.Completion().LastAllocatedValue(), before + 1);
    ASSERT_TRUE(lifecycle.Record(acquired.index)->completion.IsValid());
    EXPECT_GT(lifecycle.Record(acquired.index)->completion.timelineValue,
              writerCompletion.Token().timelineValue);
    // The direct route has no copy token; its exact submitted handoff is what the
    // GPU-completion wake settles.
    const auto* const handoff = graph->SubmittedDirectHandoffCompletionToken();
    ASSERT_NE(handoff, nullptr);
    EXPECT_EQ(*handoff, lifecycle.Record(acquired.index)->completion);
    EXPECT_TRUE(swapchain.HasActiveDirectWrappers());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto settled = graph->Reconcile();
    while (settled == GraphStatus::PENDING && std::chrono::steady_clock::now() < deadline)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      settled = graph->Reconcile();
    }
    ASSERT_EQ(settled, GraphStatus::COMPLETE);
    EXPECT_FALSE(graph->IsPending());
    EXPECT_FALSE(graph->HasOutstandingOwnership());
    EXPECT_TRUE(graph->CanAcceptDirect());
    EXPECT_FALSE(graph->SubmittedPredecessorForDirectPreparation(successor));
    EXPECT_FALSE(graph->SubmittedRpuEvidence());
    EXPECT_FALSE(swapchain.HasActiveDirectWrappers());
    EXPECT_EQ(graph->SubmittedDirectHandoffCompletionToken(), nullptr);
    ASSERT_FALSE(lifecycle.Record(acquired.index)->completion.IsValid());
    EXPECT_FALSE(outputGraph->HasOutstandingOwnership());
    ::testing::Test::RecordProperty("f15_hdr_direct_pq_graph_exclusive", 1);
    ::testing::Test::RecordProperty("f15_hdr_direct_native_handoff", 1);
  }
  else
  {
    auto invalidTicket = nativeTicket;
    invalidTicket.identity = {};
    auto invalid = presenter.PresentDirect(nativeRequest, acquired, writerCompletion, invalidTicket,
                                            transformGeneration);
    EXPECT_EQ(invalid.result, VulkanSdrWaylandPresentationResult::INVALID_REQUEST);
    EXPECT_FALSE(invalid.nativePresentOperation);
    auto wrongDescription = nativeRequest;
    wrongDescription.realization.sdrReferenceWhiteNits += 1.0F;
    invalid = presenter.PresentDirect(wrongDescription, acquired, writerCompletion, nativeTicket,
                                      transformGeneration);
    EXPECT_EQ(invalid.diagnosticBlocker, VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);
    EXPECT_FALSE(invalid.nativePresentOperation);
    EXPECT_FALSE(presenter.IsPending());
    EXPECT_EQ(permits.reserved, 0U);
    EXPECT_FALSE(lifecycle.Record(acquired.index)->directHandoffAttempted);
    const auto receipt = presenter.PresentDirect(nativeRequest, acquired, writerCompletion,
                                                 nativeTicket, transformGeneration);
    ASSERT_TRUE(receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
                receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
        << static_cast<int>(receipt.result) << " blocker=" << static_cast<int>(receipt.diagnosticBlocker);
    const auto& operation = receipt.nativePresentOperation;
    ASSERT_TRUE(operation);
    ASSERT_EQ(operation->enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
    ASSERT_TRUE(operation->releaseFenceRequired);
    ASSERT_EQ(finished, 1U);
    ASSERT_TRUE(presenter.IsPending());
    ASSERT_FALSE(presenter.HasSourceReadLease());
    EXPECT_TRUE(swapchain.HasActiveDirectWrappers());
    EXPECT_FALSE(swapchain.RetireDirectWrappers());
    EXPECT_FALSE(backend.CanShutdown());
    auto staleAcquire = acquired;
    ++staleAcquire.acquireSerial;
    EXPECT_FALSE(lifecycle.ObserveDirectWrapperCompletion(swapchain, staleAcquire,
                                                          foundation.Completion()));
    EXPECT_TRUE(swapchain.HasActiveDirectWrappers());
    const auto marker = receipt.applicationCompletion;
    EXPECT_FALSE(presenter.ObserveSubmittedCopyCompletion());
    EXPECT_EQ(presenter.Present(copyRequest).result,
              VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);
    ASSERT_TRUE(marker.IsValid());
    ASSERT_GT(marker.timelineValue, writerCompletion.Token().timelineValue);
    ASSERT_EQ(marker.semaphore, writerCompletion.Token().semaphore);
    ASSERT_EQ(lifecycle.State(acquired.index), VulkanWaylandImageState::PRESENT_QUEUED);
    ASSERT_EQ(lifecycle.Record(acquired.index)->completion.timelineValue, marker.timelineValue);
    // Repeating the call while the exact command is pending cannot issue another present.
    EXPECT_EQ(presenter.PresentDirect(nativeRequest, acquired, writerCompletion, nativeTicket,
                                       transformGeneration).result,
              VulkanSdrWaylandPresentationResult::COMPLETION_PENDING);
    EXPECT_EQ(issued, 1U);
    const auto commandDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto settled = presenter.Reconcile();
    while (settled.result == VulkanSdrWaylandPresentationResult::COMPLETION_PENDING &&
           std::chrono::steady_clock::now() < commandDeadline)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      settled = presenter.Reconcile();
    }
    ASSERT_EQ(settled.result, VulkanSdrWaylandPresentationResult::PRESENTED);
    ASSERT_FALSE(presenter.IsPending());
    ASSERT_FALSE(swapchain.HasActiveDirectWrappers());
    // The production executor must settle its own handoff; do not repair the
    // record from the fixture before exercising a later acquisition/revocation.
    ASSERT_FALSE(lifecycle.Record(acquired.index)->completion.IsValid());
    ::testing::Test::RecordProperty("f15_direct_handoff_retired_by_executor", 1);
    EXPECT_EQ(presenter.PresentDirect(nativeRequest, acquired, writerCompletion, nativeTicket,
                                       transformGeneration).result,
              VulkanSdrWaylandPresentationResult::INVALID_REQUEST);
    EXPECT_EQ(issued, 1U);
    EXPECT_EQ(finished, 1U);
    ::testing::Test::RecordProperty("f15_direct_sdr_coordinator", 1);
    ::testing::Test::RecordProperty("f15_direct_native_executor", 1);
    ::testing::Test::RecordProperty("f15_direct_required_ticket", 1);
  }
  EXPECT_EQ(permits.reserved, 1U);
  EXPECT_EQ(permits.begun, 1U);
  EXPECT_EQ(permits.finished, 1U);
  EXPECT_EQ(permits.cancelled, 0U);
  if (syntheticReservation)
  {
    const auto batch = completions.Poll(context, domain);
    ASSERT_EQ(batch.results.size(), 1U);
    ASSERT_EQ(batch.results[0].reservation, *syntheticReservation);
    ASSERT_EQ(batch.results[0].disposition, RendererCompletionPollDisposition::COMPLETE);
    ASSERT_EQ(completions.RemoveTerminal(*syntheticReservation),
              RendererCompletionProviderStatus::SUCCESS);
  }
  else
  {
    ASSERT_TRUE(importedTicket && importedProducer);
    ASSERT_EQ(importedProducer->RetireRendererFrame(importedTicket->handle, RendererRetirementReason::SHUTDOWN),
              RendererRetirementNotificationStatus::ACCEPTED);
    ASSERT_EQ(importedProducer->ReleaseRendererFrame(importedTicket->handle, importer, importer),
              RendererReleaseStatus::RELEASED);
    ::testing::Test::RecordProperty("f15_imported_picture_native_issue", 1);
    if (heldDirectPool)
    {
      bool retired = heldDirectPool->PrepareForLibplaceboRetirement();
      const auto poolDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!retired && std::chrono::steady_clock::now() < poolDeadline)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        retired = heldDirectPool->PrepareForLibplaceboRetirement();
      }
      ASSERT_TRUE(retired);
      heldDirectPool.reset();
    }
  }
  static_cast<void>(gui->Targets().Poll());
  // Software source planes remain libplacebo-owned and may be polled.
  // The native-held destination remains cached until generation retirement.
  const auto wrapperDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  const auto sourceBusy = [&]()
  {
    return std::any_of(resources.input.begin(), resources.input.end(),
                       [&](pl_tex plane) { return plane && pl_tex_poll(gpu, plane, 0); });
  };
  while (sourceBusy() && std::chrono::steady_clock::now() < wrapperDeadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  ASSERT_FALSE(sourceBusy());
  resources.markerObserved = true;
  EXPECT_EQ(backend.DirectImageTexture(swapchain, write), resources.destination);
  ASSERT_FALSE(pl_gpu_is_failed(gpu));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!presented && !discarded && std::chrono::steady_clock::now() < deadline)
  {
    display.roundtrip();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(issued, 1U);
  ASSERT_EQ(presented, 1U);
  ASSERT_EQ(discarded, 0U);
  if (hdr)
  {
    const auto witness = rpuFeedback.Consume(nativeRequest.presentationFeedbackId,
        swapchain.SurfaceGeneration(), permits.finished == 1U, presented == 1U);
    ASSERT_TRUE(witness);
    EXPECT_EQ(witness->evidence.directOutput, std::optional{permits.permit.output});
    EXPECT_EQ(witness->evidence.qualifiedRpuRenderInputAttached,
              importedReceipt->qualifiedRpuRenderInputAttached);
    EXPECT_EQ(rpuFeedback.PendingCount(), 0U);
    ::testing::Test::RecordProperty("f15_hdr_direct_pq_rpu_evidence", 1);
    ::testing::Test::RecordProperty("f15_hdr_direct_presented", 1);
  }
  // Drop the GUI graph only after the exact consumer marker has been observed.
  gui.reset();
  const auto retirementDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (foundation.Retirement().PendingCount() &&
         std::chrono::steady_clock::now() < retirementDeadline)
  {
    foundation.Retirement().Poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(foundation.Retirement().PendingCount(), 0U);
  ::testing::Test::RecordProperty("f15_joined_wsi_core_write", 1);
  ::testing::Test::RecordProperty("f15_joined_wsi_two_owner_completion", 1);
  ::testing::Test::RecordProperty("f15_direct_write_presented", 1);
  ::testing::Test::RecordProperty("f15_direct_write_marker_observed", 1);
  ::testing::Test::RecordProperty("f15_direct_producer_dependency", 1);
  if (importPicture)
  {
    EXPECT_TRUE(importedProducer->CanShutdownBackend());
    ::testing::Test::RecordProperty("f15_imported_picture_acquire_serial", std::to_string(acquired.acquireSerial));
    ::testing::Test::RecordProperty("f15_imported_picture_presented", 1);
    if (videoRectangle)
    {
      const bool letterbox = videoRectangle->left == 0 && videoRectangle->right == Width;
      ::testing::Test::RecordProperty(letterbox ? "f15_direct_letterbox_presented" :
                                                  "f15_direct_pillarbox_presented", 1);
    }
  }
  else
    ::testing::Test::RecordProperty("f15_direct_write_acquire_serial", std::to_string(acquired.acquireSerial));
}

void PresentLinearJoinedFixture(VulkanRuntimeFoundation& foundation,
                               VulkanRuntimeSdrOutputGraph& graph,
                               VulkanLibplaceboBackend& backend)
{
  const auto gpu = backend.Gpu();
  using namespace KODI::WINDOWING;
  using namespace KODI::WINDOWING::WAYLAND;
  auto& publication = graph.Publication();
  ASSERT_TRUE(publication.Current());
  const auto& output = *publication.Current();
  ASSERT_TRUE(output.IsValid());
  ASSERT_TRUE(output.joinedProducer);
  ASSERT_TRUE(output.workTicket);
  ASSERT_EQ(output.sdrPixelTransfer, VulkanSdrPixelTransfer::LINEAR);
  ASSERT_TRUE(graph.Realization().IsLinearSdrStorage());
  const auto ticket = *output.workTicket;
  const auto handle = output.view.handle;
  const auto context = foundation.Device().ExecutionContext();
  const auto white = output.linearReferenceWhiteNits;
  ASSERT_TRUE(std::isfinite(white));
  ASSERT_GT(white, 0.0F);
  ASSERT_LT(static_cast<double>(white),
            static_cast<double>(std::numeric_limits<uint32_t>::max()));
  ASSERT_EQ(std::floor(white), white);

  CConnection connection;
  ASSERT_TRUE(connection.HasDisplay());
  auto& display = connection.GetDisplay();
  auto registry = display.get_registry();
  wayland::compositor_t compositor;
  wayland::xdg_wm_base_t shell;
  wayland::color_manager_v1_t manager;
  wayland::presentation_t presentation;
  auto capabilities = std::make_shared<CWaylandColorCapabilityCallbackState>();
  registry.on_global() = [&](uint32_t name, const std::string& interface, uint32_t version)
  {
    if (version < 1)
      return;
    if (interface == "wl_compositor" && !compositor)
      registry.bind(name, compositor, 1);
    if (interface == "xdg_wm_base" && !shell)
      registry.bind(name, shell, 1);
    if (interface == "wp_presentation" && !presentation)
      registry.bind(name, presentation, 1);
    if (interface == "wp_color_manager_v1" && !manager)
    {
      const auto binding = capabilities->BeginDiscovery(name).bindingGeneration;
      registry.bind(name, manager, 1);
      auto callbacks = CreateColorManagerCallbackBundle(
          capabilities, binding,
          static_cast<uint32_t>(wayland::color_manager_v1_render_intent::perceptual));
      manager.on_supported_intent() = std::move(callbacks.supportedIntent);
      manager.on_supported_feature() = std::move(callbacks.supportedFeature);
      manager.on_supported_tf_named() = std::move(callbacks.supportedTransfer);
      manager.on_supported_primaries_named() = std::move(callbacks.supportedPrimaries);
      manager.on_done() = std::move(callbacks.done);
    }
  };
  display.roundtrip();
  display.roundtrip();
  ASSERT_TRUE(compositor);
  ASSERT_TRUE(shell);
  ASSERT_TRUE(manager);
  ASSERT_TRUE(presentation);
  const auto caps = capabilities->GetPublication();
  ASSERT_TRUE(caps.SupportsLinearSdrImageDescription());
  shell.on_ping() = [&](uint32_t serial) { shell.pong(serial); };
  auto surface = compositor.create_surface();
  auto xdgSurface = shell.get_xdg_surface(surface);
  auto toplevel = xdgSurface.get_toplevel();
  bool configured = false;
  xdgSurface.on_configure() = [&](uint32_t serial)
  {
    xdgSurface.ack_configure(serial);
    configured = true;
  };
  toplevel.set_title("Kodi G3 linear FP16 first presentation qualification");
  toplevel.set_app_id("org.xbmc.kodi.g3-qualification");
  toplevel.set_min_size(static_cast<int32_t>(output.view.extent.width),
                        static_cast<int32_t>(output.view.extent.height));
  toplevel.set_max_size(static_cast<int32_t>(output.view.extent.width),
                        static_cast<int32_t>(output.view.extent.height));
  auto colorSurface = manager.get_surface(surface);
  surface.commit(); // XDG initial empty role commit, before any description is attached.
  const auto configureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!configured && std::chrono::steady_clock::now() < configureDeadline)
    display.roundtrip();
  ASSERT_TRUE(configured);

  auto nativeSurface = std::make_shared<VulkanWaylandSurfaceOwner>();
  ASSERT_EQ(nativeSurface->Create({foundation.Instance().Get(),
      reinterpret_cast<wl_display*>(display.c_ptr()),
      reinterpret_cast<wl_surface*>(surface.c_ptr()), context,
      ticket.presentationTargetIdentity.surface}), VulkanWaylandSurfaceStatus::SUCCESS);
  VulkanWaylandSwapchainRequest swapchainRequest;
  swapchainRequest.device = foundation.Device().Get();
  swapchainRequest.surface = nativeSurface->Surface();
  swapchainRequest.executionContext = context;
  swapchainRequest.swapchainGeneration = output.realizationGeneration;
  swapchainRequest.surfaceGeneration = nativeSurface->SurfaceGeneration();
  swapchainRequest.format = graph.Realization().format;
  swapchainRequest.colorSpace = graph.Realization().colorSpace;
  swapchainRequest.extent = output.view.extent;
  swapchainRequest.graphicsFamily = foundation.Device().GraphicsFamily();
  swapchainRequest.presentFamily = foundation.Device().PresentFamily();
  swapchainRequest.presentationContract =
      MakeVulkanWaylandPresentationFormatContract(graph.Realization());
  ASSERT_EQ(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(foundation.Device().PhysicalDevice(),
      nativeSurface->Surface(), &swapchainRequest.capabilities), VK_SUCCESS);
  VkBool32 supported = VK_FALSE;
  ASSERT_EQ(vkGetPhysicalDeviceSurfaceSupportKHR(foundation.Device().PhysicalDevice(),
      swapchainRequest.presentFamily, nativeSurface->Surface(), &supported), VK_SUCCESS);
  ASSERT_EQ(supported, VK_TRUE);
  // Require exact release evidence; do not equate compositor presentation with WSI release.
  ASSERT_TRUE(foundation.Device().Capabilities().SwapchainPresentFenceEnabled());
  swapchainRequest.presentFenceEnabled = true;
  const char* renderable = std::getenv("KODI_VULKAN_F15_RENDERABLE");
  swapchainRequest.preferRenderableLinearSdr = renderable && std::string_view{renderable} == "1";
  swapchainRequest.physicalDevice = foundation.Device().PhysicalDevice();
  VulkanWaylandSwapchainNativeApi swapchainApi{};
  if (swapchainRequest.preferRenderableLinearSdr)
  {
    ASSERT_TRUE(foundation.Device().Capabilities().SwapchainImageReleaseEnabled());
    swapchainApi.releaseSwapchainImages = reinterpret_cast<PFN_vkReleaseSwapchainImagesKHR>(
        vkGetDeviceProcAddr(foundation.Device().Get(), "vkReleaseSwapchainImagesKHR"));
    ASSERT_NE(swapchainApi.releaseSwapchainImages, nullptr);
    swapchainRequest.acquiredImageReleaseEnabled = true;
    swapchainRequest.hostObservableAcquire = true;
  }
  if (swapchainRequest.preferRenderableLinearSdr)
  {
    // Same physical FP16/pass-through pair, distinct logical HDR representation.
    // Isolate the HDR role and its attached colour description from the SDR window.
    const char* packedRequested = std::getenv("KODI_VULKAN_F15_TEST_PACKED_PQ");
    const bool packedHdr = packedRequested && std::string_view{packedRequested} == "1";
    const auto hdrTransfer = packedHdr ? VulkanHdrPixelTransfer::PQ : VulkanHdrPixelTransfer::LINEAR;
    ASSERT_TRUE(packedHdr ? caps.SupportsPqImageDescription() : caps.SupportsLinearHdrImageDescription());
    auto hdrSurface = compositor.create_surface();
    auto hdrXdg = shell.get_xdg_surface(hdrSurface);
    auto hdrToplevel = hdrXdg.get_toplevel();
    bool hdrConfigured = false;
    hdrXdg.on_configure() = [&](uint32_t serial) {
      hdrXdg.ack_configure(serial);
      hdrConfigured = true;
    };
    hdrToplevel.set_title(packedHdr ? "Kodi F15 direct packed PQ qualification" :
                                       "Kodi F15 direct linear HDR qualification");
    hdrToplevel.set_app_id("org.xbmc.kodi.f15-hdr-qualification");
    hdrToplevel.set_min_size(Width, Height);
    hdrToplevel.set_max_size(Width, Height);
    auto hdrColorSurface = manager.get_surface(hdrSurface);
    hdrSurface.commit();
    const auto configureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!hdrConfigured && std::chrono::steady_clock::now() < configureDeadline)
      display.roundtrip();
    ASSERT_TRUE(hdrConfigured);
    auto hdrNativeSurface = std::make_shared<VulkanWaylandSurfaceOwner>();
    ASSERT_EQ(hdrNativeSurface->Create({foundation.Instance().Get(),
        reinterpret_cast<wl_display*>(display.c_ptr()),
        reinterpret_cast<wl_surface*>(hdrSurface.c_ptr()), context,
        ticket.presentationTargetIdentity.surface}), VulkanWaylandSurfaceStatus::SUCCESS);
    const auto hdrTicket = ProducerTicket(PqRequest(), context);
    const int hdrWidth = static_cast<int>(Width);
    const int hdrHeight = static_cast<int>(Height);
    const PresentationGeometry hdrGeometry{{hdrWidth, hdrHeight}, {hdrWidth, hdrHeight},
        {hdrWidth, hdrHeight}, 1.0,
        PresentationGeneration{1}, hdrTicket.presentationTargetIdentity.drawable};
    VulkanRuntimeWaylandTargetInput targetInput{foundation,
        reinterpret_cast<wl_display*>(display.c_ptr()),
        reinterpret_cast<wl_surface*>(hdrSurface.c_ptr()), hdrTicket.presentationTargetIdentity.surface,
        hdrTicket.presentationTargetIdentity.drawable, hdrGeometry, {},
        hdrTicket.presentationTargetGeneration, {}, {}, swapchainApi};
    auto [targetStatus, hdrRuntimeTarget] = VulkanRuntimeWaylandTarget::CreateCore(
        targetInput, hdrNativeSurface);
    ASSERT_EQ(targetStatus, VulkanRuntimeWaylandTargetStatus::SUCCESS);
    ASSERT_TRUE(hdrRuntimeTarget);
    ASSERT_EQ(hdrRuntimeTarget->PreparePqPresentation(OutputColorRange::FULL, VulkanHdrOutputChannelDepth(hdrTransfer),
        hdrTicket.presentationTargetGeneration, hdrTransfer),
        VulkanRuntimeWaylandTargetStatus::SUCCESS);
    ASSERT_EQ(hdrRuntimeTarget->CommitPresentation(swapchainRequest.swapchainGeneration + 1),
        VulkanRuntimeWaylandTargetStatus::SUCCESS);
    auto& hdrTarget = hdrRuntimeTarget->Target();
    auto& hdrSwapchain = *hdrTarget.Swapchain();
    ASSERT_EQ(hdrSwapchain.Format(), VulkanHdrOutputFormat(hdrTransfer));
    ::testing::Test::RecordProperty("f15_hdr_native_format", static_cast<int>(hdrSwapchain.Format()));
    ASSERT_TRUE(hdrSwapchain.PresentationRepresentation());
    ASSERT_TRUE(hdrSwapchain.PresentationRepresentation()->IsValid());
    ASSERT_EQ(hdrSwapchain.PresentationContract().requiredImageUsage,
              VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
    ASSERT_EQ(hdrSwapchain.PresentationRepresentation()->signal, hdrSwapchain.PresentationContract());
    ASSERT_EQ(hdrSwapchain.PresentationRepresentation()->imageUsage,
              VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE);
    unsigned int hdrWrapped = 0;
    for (uint32_t i = 0; i < hdrSwapchain.ImageCount(); ++i)
    {
      pl_vulkan_wrap_params params{};
      params.image = hdrSwapchain.Image(i);
      params.width = static_cast<int>(hdrSwapchain.Extent().width);
      params.height = static_cast<int>(hdrSwapchain.Extent().height);
      params.format = hdrSwapchain.Format();
      params.usage = hdrSwapchain.PresentationContract().requiredImageUsage;
      pl_tex texture = pl_vulkan_wrap(gpu, &params);
      ASSERT_NE(texture, nullptr);
      const bool compatible = IsLibplaceboRenderTargetTextureCompatible(
          packedHdr ? LibplaceboRenderTargetFormat::UNORM_A2B10G10R10
                    : LibplaceboRenderTargetFormat::FLOAT_RGBA_16, texture);
      pl_tex_destroy(gpu, &texture);
      ASSERT_TRUE(compatible);
      ++hdrWrapped;
    }
    ASSERT_GT(hdrWrapped, 0U);
    ::testing::Test::RecordProperty("f15_hdr_renderable_wrappers", static_cast<int>(hdrWrapped));
    ::testing::Test::RecordProperty("f15_hdr_renderable_usage", static_cast<int>(hdrSwapchain.PresentationContract().requiredImageUsage));
    // Preserve the release-only case before creating the actual HDR description.
    // The SDR coordinator is not used to issue an HDR image.
    VulkanSdrWaylandPresentationCoordinator unusedPresenter(hdrTarget,
        foundation.Commands(), foundation.Completion(), foundation.Device().QueueAuthority(),
        {foundation.Device().PresentFamily(), 0}, context);
    PresentDirectWriteFixture(foundation, hdrTarget, display, hdrSurface, presentation, backend,
                              unusedPresenter, {}, true, true);
    ASSERT_FALSE(::testing::Test::HasFailure());
    ASSERT_TRUE(hdrTarget.Swapchain()->RetireDirectWrappers());
    const WaylandCandidateImageDescriptionIdentity hdrIdentity{
        {hdrTicket.runtimeOwnerIdentity}, hdrTicket.runtimeGeneration,
        {hdrTicket.outputPolicyAuthorityIdentity, hdrTicket.outputPolicyGeneration},
        1, caps.activeGlobalName, caps.activeBindingGeneration, caps.snapshot.generation,
        hdrTicket.presentationTargetIdentity.surface, hdrTicket.presentationTargetIdentity.drawable};
    ASSERT_TRUE(hdrIdentity.IsValid());
    OutputImageDescriptionContract hdrDescription;
    hdrDescription.encoding = OutputSurfaceEncoding::PQ;
    hdrDescription.primaries = OutputColorPrimaries::BT2020;
    hdrDescription.transfer = OutputColorTransfer::PQ;
    hdrDescription.linearHdrBt2020 = !packedHdr;
    ASSERT_EQ(hdrDescription.IsLinearHdrDescription(), !packedHdr);
    const auto valid = [capabilities, hdrIdentity](const WaylandImageDescriptionPreparationRequest& req) {
      const auto current = capabilities->GetPublication();
      return req.IsValid() && req.candidateIdentity && *req.candidateIdentity == hdrIdentity &&
          SupportsWaylandImageDescriptionContract(current, req.parameters) &&
          current.activeGlobalName == hdrIdentity.capabilityGlobalName &&
          current.activeBindingGeneration == hdrIdentity.capabilityBindingGeneration &&
          current.snapshot.generation == hdrIdentity.capabilityGeneration;
    };
    WaylandCandidateImageDescriptionSurfaceGate gate;
    gate.BindSurface(hdrIdentity.surface, hdrIdentity.drawable);
    auto protocol = CreateWaylandImageDescriptionProtocolObjectFactory(manager, capabilities, valid, {}, {},
        [&](const WaylandImageDescriptionPreparationSnapshot& prep,
            WaylandImageDescriptionNativeAttachment attach) {
          using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
          return valid(prep.request) && gate.CanMutateCandidate(hdrIdentity) &&
                 attach(hdrColorSurface, wayland::color_manager_v1_render_intent::perceptual)
                     ? Result::MARSHALLED : Result::REJECTED_BEFORE_MARSHAL;
        });
    ASSERT_TRUE(protocol);
    CWaylandImageDescriptionPreparationBackend descriptionBackend(protocol);
    auto executor = std::make_shared<LinearDescriptionFixtureExecutor>();
    CWaylandImageDescriptionPreparationFactory factory(descriptionBackend, executor);
    auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(hdrIdentity, hdrDescription, factory);
    ASSERT_TRUE(owner);
    executor->Drain();
    const auto descriptionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (owner->GetSnapshot().state == WaylandCandidateImageDescriptionState::PENDING &&
           std::chrono::steady_clock::now() < descriptionDeadline)
      display.roundtrip();
    ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
    ASSERT_TRUE(gate.SetCandidateAuthority(hdrIdentity));
    ASSERT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
    executor->Drain();
    ASSERT_EQ(owner->GetSnapshot().attachmentState,
              WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
    VulkanSdrWaylandPresentationRequest hdrRequest;
    hdrRequest.linearDescription = owner;
    hdrRequest.beforeNativePresent = [&](const VulkanWaylandPresentOperationIdentity& operation) {
      return operation.IsValid() && operation.executionContext == context &&
          operation.surfaceGeneration == hdrIdentity.surface.generation &&
          operation.swapchainGeneration == hdrTarget.Swapchain()->Generation() &&
          gate.CanMutateCandidate(hdrIdentity) && owner->IsCurrent(hdrIdentity.runtimeCandidate,
              hdrIdentity.runtimeGeneration, hdrIdentity.outputPolicy, hdrIdentity.surface,
              hdrIdentity.drawable, {capabilities->GetPublication(), hdrIdentity.colorManagerOwnerIdentity});
    };
    PresentDirectWriteFixture(foundation, hdrTarget, display, hdrSurface, presentation, backend,
                              unusedPresenter, hdrRequest, true, false, false, nullptr,
                              std::nullopt, hdrRuntimeTarget.get());
    ASSERT_FALSE(::testing::Test::HasFailure());
    {
      auto& nativeSwapchain = *hdrTarget.Swapchain();
      auto& nativeLifecycle = *hdrTarget.Lifecycle();
      ASSERT_TRUE(nativeSwapchain.RetireDirectWrappers());
      VulkanRuntimeGuiGraphInput guiInput{foundation, nativeSwapchain.Extent(), 1, 1};
      auto [guiStatus, gui] = VulkanRuntimeGuiGraph::Create(guiInput);
      ASSERT_EQ(guiStatus, VulkanRuntimeGuiGraphStatus::SUCCESS);
      ASSERT_TRUE(gui);
      ASSERT_EQ(gui->Frame().BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
      ASSERT_EQ(gui->Frame().RecordClear(0xff4a769c, true), VulkanGuiFrameStatus::SUCCESS);
      ASSERT_EQ(gui->Frame().EndFrame(), VulkanGuiFrameStatus::SUCCESS);
      const auto guiDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!gui->Frame().HasCurrentContent() && std::chrono::steady_clock::now() < guiDeadline)
      {
        static_cast<void>(gui->Frame().Poll());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      ASSERT_TRUE(gui->Frame().HasCurrentContent());
      auto lease = gui->Frame().AcquireCurrentLease();
      if (!lease)
        lease = gui->Frame().TakeCompletedLease();
      ASSERT_TRUE(lease);
      const auto content = gui->Targets().CurrentContentIdentity();
      ASSERT_TRUE(content);
      const auto view = lease->View();
      ASSERT_EQ(lease->Identity(), content->target);
      ASSERT_EQ(view.ContentGeneration(), content->contentGeneration);
      ASSERT_EQ(view.ImageGeneration(), content->imageGeneration);
      ASSERT_TRUE(gui->Targets().HasQualifiedGuiOnlyContent());
      VulkanRuntimeCompositionGraphInput compositionInput{foundation, gui.get(), {Width, Height}, 2,
          {}, {VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, hdrIdentity.outputPolicy}};
      auto [compositionStatus, composition] = VulkanRuntimeCompositionGraph::Create(compositionInput);
      ASSERT_EQ(compositionStatus, VulkanRuntimeCompositionGraphStatus::SUCCESS);
      ASSERT_TRUE(composition);
      VulkanRuntimePqOutputGraphInput outputInput{foundation.Device(), foundation.Commands(),
          foundation.Completion(), *composition, hdrIdentity.runtimeCandidate,
          hdrIdentity.runtimeGeneration, {Width, Height}, nativeSwapchain.Format(), 3};
      outputInput.guiPool = &gui->Targets();
      auto [outputStatus, hdrGuiOutput] = VulkanRuntimePqOutputGraph::Create(outputInput);
      ASSERT_EQ(outputStatus, VulkanRuntimePqOutputGraphStatus::SUCCESS);
      ASSERT_TRUE(hdrGuiOutput);
      using GraphStatus = VulkanRuntimePqPresentationGraphStatus;
      auto [graphStatus, hdrGuiGraph] = VulkanRuntimePqPresentationGraph::Create(
          {foundation, *hdrRuntimeTarget, *hdrGuiOutput});
      ASSERT_EQ(graphStatus, GraphStatus::SUCCESS);
      ASSERT_TRUE(hdrGuiGraph);
      ASSERT_TRUE(hdrGuiGraph->CanAcceptDirect());
      const auto& pipeline = hdrGuiOutput->GuiOnlyFusedPipeline();
      VulkanCompositionDescriptorImages images;
      images.mode = VulkanCompositionMode::GUI_ONLY;
      images.guiImageView = view.ImageView();
      images.guiLayout = view.Layout();
      auto descriptor = CreateVulkanCompositionDescriptorSet(foundation.Device(),
          pipeline.descriptorLayout, images);
      ASSERT_TRUE(descriptor.descriptorSet);
      VulkanFusedOutputRecordRequest draw;
      draw.compositionMode = VulkanCompositionMode::GUI_ONLY;
      draw.workingMode = VulkanCompositionWorkingMode::HDR_LINEAR_BT2020;
      draw.gui = {view.Image(), view.ImageView(), view.Format(), view.Extent(), view.Layout(),
          view.Usage(), view.Identity().targetGeneration, view.ImageGeneration(),
          {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
           GuiColorDomainQualification::QUALIFIED}, true, view.PremultipliedAlpha(), context,
          view.SignalEnvelope()};
      draw.descriptors = descriptor.descriptorSet->Binding();
      auto& transform = draw.transform;
      transform.inputExecutionContext = context;
      transform.inputExtent = nativeSwapchain.Extent();
      transform.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
      transform.inputMode = draw.workingMode;
      transform.inputReferenceWhiteIsSdr = true;
      transform.inputPremultipliedAlpha = true;
      transform.logicalComposition = VulkanLogicalCompositionContract{
          context, transform.inputExtent, transform.inputFormat, transform.inputMode, true, true};
      transform.encoding = OutputEncoding::PQ_BT2020;
      transform.surfaceEncoding = OutputSurfaceEncoding::PQ;
      transform.primaries = OutputColorPrimaries::BT2020;
      transform.transfer = OutputColorTransfer::PQ;
      transform.channelDepth = VulkanHdrOutputChannelDepth(hdrTransfer);
      transform.hdrPixelTransfer = hdrTransfer;
      transform.outputWidth = transform.inputExtent.width;
      transform.outputHeight = transform.inputExtent.height;
      transform.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
      transform.sdrReferenceWhiteNits = 203.0F;
      draw.guiReferenceWhiteNits = transform.sdrReferenceWhiteNits;
      transform.nativePqPolicy = hdrIdentity.outputPolicy;
      ASSERT_TRUE(transform.IsValid());
      VulkanWaylandAcquiredImage acquired;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      auto status = nativeLifecycle.AcquireForDirectPreparation(nativeSwapchain, acquired);
      while ((status == VulkanWaylandFrameStatus::NOT_READY ||
              status == VulkanWaylandFrameStatus::TIMEOUT ||
              status == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
              status == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING) &&
             std::chrono::steady_clock::now() < deadline)
      {
        display.roundtrip();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        status = nativeLifecycle.AcquireForDirectPreparation(nativeSwapchain, acquired);
      }
      ASSERT_TRUE(status == VulkanWaylandFrameStatus::SUCCESS ||
                  status == VulkanWaylandFrameStatus::SUBOPTIMAL);
      // The existing test description covers the logical PQ signal. This fixture tests
      // GUI transport and ownership, not the separately qualified content-peak metadata.
      struct GuiIssueCleanup
      {
        VkDevice device;
        bool complete{};
        ~GuiIssueCleanup() { if (!complete) static_cast<void>(vkDeviceWaitIdle(device)); }
      } cleanup{foundation.Device().Get()};
      wayland::presentation_feedback_t guiFeedback;
      unsigned guiPresented = 0;
      unsigned guiDiscarded = 0;
      const auto authorizeGui = [&](const VulkanWaylandPresentOperationIdentity& op) {
        return hdrRequest.beforeNativePresent(op) && op.imageGeneration == acquired.imageGeneration &&
               gui->Targets().CurrentContentIdentity() == content;
      };
      VulkanGuiPresentationDemand nativeDemand;
      const VulkanGuiPresentationDemandIdentity demand{*content, hdrTarget.Identity(), 1,
          hdrTarget.Identity().swapchainGeneration};
      ASSERT_TRUE(nativeDemand.Accept(demand, *transform.logicalComposition));
      VulkanWaylandNativeFeedbackOwner prior;
      prior.beginIssue = [&](const VulkanWaylandPresentOperationIdentity& op, bool& created) {
        if (!authorizeGui(op))
          return false;
        guiFeedback = presentation.feedback(hdrSurface);
        guiFeedback.on_presented() = [&](uint32_t, uint32_t, uint32_t, uint32_t,
            uint32_t, uint32_t, const wayland::presentation_feedback_kind&) { ++guiPresented; };
        guiFeedback.on_discarded() = [&]() { ++guiDiscarded; };
        created = true;
        return true;
      };
      constexpr uint64_t feedbackId = 774;
      const auto feedbackOwner = nativeDemand.BindNativeFeedbackOwner(prior, demand,
          *transform.logicalComposition, acquired, feedbackId);
      std::optional<VulkanWaylandPresentOperation> operation;
      const auto present = [&](const VulkanWaylandAcquiredImage& image,
          const VulkanGuiCurrentContentIdentity& current, VulkanFusedOutputRecordRequest record,
          const std::shared_ptr<CWaylandCandidateImageDescriptionOwner>& description) {
        return hdrGuiGraph->PresentNativeGui(image, gui->Targets(), *lease, current, pipeline,
            descriptor.descriptorSet, record, description, feedbackId, feedbackOwner,
            authorizeGui, &operation);
      };
      const auto before = foundation.Completion().LastAllocatedValue();
      EXPECT_EQ(present(acquired, *content, draw, {}), GraphStatus::INVALID_INPUT);
      auto wrong = draw;
      ++wrong.transform.nativePqPolicy->generation;
      EXPECT_EQ(present(acquired, *content, wrong, owner), GraphStatus::INVALID_INPUT);
      wrong = draw;
      wrong.guiReferenceWhiteNits = 204.0F;
      EXPECT_EQ(present(acquired, *content, wrong, owner), GraphStatus::INVALID_INPUT);
      auto stale = acquired;
      ++stale.acquireSerial;
      EXPECT_EQ(present(stale, *content, draw, owner), GraphStatus::INVALID_INPUT);
      auto staleContent = *content;
      ++staleContent.contentGeneration;
      EXPECT_EQ(present(acquired, staleContent, draw, owner), GraphStatus::INVALID_INPUT);
      EXPECT_EQ(foundation.Completion().LastAllocatedValue(), before);
      EXPECT_FALSE(operation);
      EXPECT_FALSE(hdrGuiGraph->HasOutstandingOwnership());
      EXPECT_FALSE(hdrGuiGraph->OwnsNativeGuiSubmission());
      ASSERT_TRUE(lease->IsValid());
      ASSERT_TRUE(descriptor.descriptorSet);
      ASSERT_EQ(present(acquired, *content, draw, owner), GraphStatus::SUBMITTED);
      ASSERT_TRUE(operation);
      ASSERT_EQ(operation->enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
      ASSERT_FALSE(lease->IsValid());
      ASSERT_FALSE(descriptor.descriptorSet);
      ASSERT_TRUE(hdrGuiGraph->IsPending());
      ASSERT_TRUE(hdrGuiGraph->OwnsNativeGuiSubmission());
      EXPECT_TRUE(hdrGuiGraph->HasOutstandingOwnership());
      EXPECT_FALSE(hdrGuiGraph->CanAcceptDirect());
      EXPECT_FALSE(hdrGuiGraph->ActivePermit());
      EXPECT_FALSE(hdrGuiGraph->SubmittedRpuEvidence());
      EXPECT_FALSE(hdrGuiOutput->Publication().HasCurrent());
      EXPECT_EQ(hdrGuiGraph->PresentCompletedOutput(), GraphStatus::PENDING);
      EXPECT_EQ(present(acquired, *content, draw, owner), GraphStatus::PENDING);
      EXPECT_FALSE(operation);
      const auto guiCompleteDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while ((hdrGuiGraph->IsPending() || (!guiPresented && !guiDiscarded)) &&
             std::chrono::steady_clock::now() < guiCompleteDeadline)
      {
        display.roundtrip();
        if (hdrGuiGraph->IsPending())
        {
          const auto completion = hdrGuiGraph->Reconcile();
          EXPECT_TRUE(completion == GraphStatus::PENDING || completion == GraphStatus::COMPLETE);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      ASSERT_FALSE(hdrGuiGraph->IsPending());
      ASSERT_FALSE(hdrGuiGraph->HasOutstandingOwnership());
      EXPECT_FALSE(hdrGuiGraph->OwnsNativeGuiSubmission());
      EXPECT_TRUE(hdrGuiGraph->CanAcceptDirect());
      cleanup.complete = true;
      ASSERT_FALSE(nativeLifecycle.Record(acquired.index)->completion.IsValid());
      ASSERT_EQ(guiPresented, 1U);
      ASSERT_EQ(guiDiscarded, 0U);
      ASSERT_EQ(nativeDemand.CurrentState(), VulkanGuiPresentationDemand::State::AWAITING_FEEDBACK);
      EXPECT_FALSE(nativeDemand.ObserveFeedback(feedbackId + 1, hdrTarget.Identity().surface, true));
      ASSERT_TRUE(nativeDemand.ObserveFeedback(feedbackId, hdrTarget.Identity().surface, true));
      EXPECT_TRUE(nativeDemand.IsSettled(demand));
      EXPECT_FALSE(nativeDemand.Accept(demand, *transform.logicalComposition));
      ::testing::Test::RecordProperty("f15_gui_native_hdr_pq_graph_settled", 1);
      ::testing::Test::RecordProperty("f15_gui_native_hdr_exclusive_owner", 1);
      ::testing::Test::RecordProperty("f15_gui_native_hdr_presented", 1);
    }
    ASSERT_TRUE(gate.ClearCandidateAuthority(hdrIdentity));
    hdrColorSurface.unset_image_description();
    hdrSurface.attach(wayland::buffer_t{}, 0, 0);
    hdrSurface.commit();
    display.roundtrip();
    const auto releaseDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto release = hdrTarget.Lifecycle()->ProgressPresentedReleases(*hdrTarget.Swapchain());
    while (release == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING &&
           std::chrono::steady_clock::now() < releaseDeadline)
    {
      display.roundtrip();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      release = hdrTarget.Lifecycle()->ProgressPresentedReleases(*hdrTarget.Swapchain());
    }
    ASSERT_EQ(release, VulkanWaylandFrameStatus::SUCCESS);
    auto completion = owner->GetPhysicalCompletionRecord();
    ASSERT_TRUE(completion);
    ASSERT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
    executor->Drain();
    display.roundtrip();
    ASSERT_TRUE(completion->GetSnapshot().complete);
    ASSERT_EQ(completion->GetSnapshot().completionCount, 1U);
    ::testing::Test::RecordProperty("f15_hdr_direct_native_release", 1);
    ASSERT_TRUE(hdrTarget.CanDestroy());
    ASSERT_TRUE(hdrTarget.DestroyForDestructiveActivation());
  }
  VulkanWaylandSwapchain swapchain;
  ASSERT_EQ(swapchain.Create(swapchainRequest, swapchainApi), VulkanWaylandSwapchainStatus::SUCCESS);
  const auto usage = swapchain.PresentationContract().requiredImageUsage;
  int wrapped = 0;
  if (usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE)
  {
    ASSERT_TRUE(swapchainRequest.preferRenderableLinearSdr);
    // Qualify the actual WSI format/usage with stock libplacebo. A newly wrapped
    // image is held; it is never released to libplacebo, sampled or rendered here.
    // Destroy the unused wrapper before the existing native copy acquires the image.
    for (uint32_t i = 0; i < swapchain.ImageCount(); ++i)
    {
      pl_vulkan_wrap_params params{};
      params.image = swapchain.Image(i);
      params.width = static_cast<int>(swapchain.Extent().width);
      params.height = static_cast<int>(swapchain.Extent().height);
      params.format = swapchain.Format();
      params.usage = usage;
      pl_tex texture = pl_vulkan_wrap(gpu, &params);
      ASSERT_NE(texture, nullptr);
      const bool compatible = IsLibplaceboRenderTargetTextureCompatible(
          LibplaceboRenderTargetFormat::FLOAT_RGBA_16, texture);
      pl_tex_destroy(gpu, &texture);
      ASSERT_EQ(texture, nullptr);
      ASSERT_TRUE(compatible);
      ++wrapped;
    }
  }
  else
    ASSERT_EQ(usage, VULKAN_WAYLAND_COPY_IMAGE_USAGE);
  ::testing::Test::RecordProperty("f15_native_image_usage", static_cast<int>(usage));
  ::testing::Test::RecordProperty("f15_native_wrappers_qualified", wrapped);
  VulkanWaylandFrameLifecycle lifecycle(swapchain);
  const WaylandCandidateImageDescriptionIdentity identity{
      {ticket.runtimeOwnerIdentity}, ticket.runtimeGeneration,
      {ticket.outputPolicyAuthorityIdentity, ticket.outputPolicyGeneration},
      1, caps.activeGlobalName, caps.activeBindingGeneration, caps.snapshot.generation,
      ticket.presentationTargetIdentity.surface, ticket.presentationTargetIdentity.drawable};
  ASSERT_TRUE(identity.IsValid());
  OutputImageDescriptionContract description;
  description.linearSdrReferenceWhiteNits = static_cast<uint32_t>(white);
  ASSERT_TRUE(description.IsLinearSdrDescription());
  const auto valid = [capabilities, identity](const WaylandImageDescriptionPreparationRequest& req)
  {
    const auto current = capabilities->GetPublication();
    return req.IsValid() && req.candidateIdentity && *req.candidateIdentity == identity &&
           SupportsWaylandImageDescriptionContract(current, req.parameters) &&
           current.activeGlobalName == identity.capabilityGlobalName &&
           current.activeBindingGeneration == identity.capabilityBindingGeneration &&
           current.snapshot.generation == identity.capabilityGeneration;
  };
  WaylandCandidateImageDescriptionSurfaceGate gate;
  gate.BindSurface(identity.surface, identity.drawable);
  unsigned marshals = 0;
  auto protocol = CreateWaylandImageDescriptionProtocolObjectFactory(
      manager, capabilities, valid, {}, {},
      [&](const WaylandImageDescriptionPreparationSnapshot& prep,
          WaylandImageDescriptionNativeAttachment attach)
      {
        using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
        if (!valid(prep.request) || !gate.CanMutateCandidate(identity) ||
            !attach(colorSurface, wayland::color_manager_v1_render_intent::perceptual))
          return Result::REJECTED_BEFORE_MARSHAL;
        ++marshals;
        return Result::MARSHALLED;
      });
  ASSERT_TRUE(protocol);
  CWaylandImageDescriptionPreparationBackend descriptionBackend(protocol);
  auto executor = std::make_shared<LinearDescriptionFixtureExecutor>();
  CWaylandImageDescriptionPreparationFactory factory(descriptionBackend, executor);
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(identity, description, factory);
  ASSERT_TRUE(owner);
  executor->Drain();
  const auto descriptionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (owner->GetSnapshot().state == WaylandCandidateImageDescriptionState::PENDING &&
         std::chrono::steady_clock::now() < descriptionDeadline)
    display.roundtrip();
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  const auto resourceGeneration = owner->GetSnapshot().preparedResourceGeneration;
  ASSERT_NE(resourceGeneration, 0U);
  // A ready but not attached description is still insufficient for linear WSI.
  EXPECT_FALSE(MatchesVulkanLinearSdrPresentationDescription(
      graph.Realization(), output.view.format, swapchainRequest.format, white,
      ticket.presentationTargetIdentity, std::optional{ticket}, owner->GetSnapshot()));
  ASSERT_TRUE(gate.SetCandidateAuthority(identity));
  ASSERT_EQ(owner->RequestAttachment(), WaylandImageDescriptionAttachmentResult::ACCEPTED);
  executor->Drain();
  ASSERT_EQ(owner->GetSnapshot().attachmentState,
            WaylandCandidateImageDescriptionAttachmentState::MARSHALLED);
  ASSERT_EQ(marshals, 1U);
  const auto exactDescription = owner->GetSnapshot();
  const auto matches = [&](const WaylandCandidateImageDescriptionSnapshot& snapshot)
  {
    return MatchesVulkanLinearSdrPresentationDescription(
        graph.Realization(), output.view.format, swapchainRequest.format, white,
        ticket.presentationTargetIdentity, std::optional{ticket}, snapshot);
  };
  ASSERT_TRUE(matches(exactDescription));
  auto wrongDescription = exactDescription;
  ++wrongDescription.identity.runtimeGeneration;
  EXPECT_FALSE(matches(wrongDescription));
  wrongDescription = exactDescription;
  ++wrongDescription.identity.outputPolicy.generation;
  EXPECT_FALSE(matches(wrongDescription));
  wrongDescription = exactDescription;
  ++wrongDescription.identity.drawable.value;
  EXPECT_FALSE(matches(wrongDescription));
  wrongDescription = exactDescription;
  wrongDescription.state = WaylandCandidateImageDescriptionState::STALE;
  EXPECT_FALSE(matches(wrongDescription));
  wrongDescription = exactDescription;
  ++wrongDescription.physicalCompletionCount;
  EXPECT_FALSE(matches(wrongDescription));
  // Bind the actual production presentation target and go through the SDR
  // coordinator instead of bypassing its representation and identity checks.
  const auto width = static_cast<int>(output.view.extent.width);
  const auto height = static_cast<int>(output.view.extent.height);
  const PresentationGeometry geometry{{width, height}, {width, height}, {width, height}, 1.0,
      PresentationGeneration{1}, ticket.presentationTargetIdentity.drawable};
  VulkanWaylandPresentationTarget nativeTarget;
  ASSERT_EQ(nativeTarget.Bind(nativeSurface, std::move(swapchain), std::move(lifecycle), geometry,
      {identity.surface, identity.drawable, ticket.presentationTargetGeneration,
       output.realizationGeneration, context}), VulkanWaylandPresentationTargetStatus::READY);
  VulkanSdrWaylandPresentationCoordinator presenter(nativeTarget,
      foundation.Commands(), foundation.Completion(), foundation.Device().QueueAuthority(),
      {foundation.Device().PresentFamily(), 0}, context);
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &publication;
  request.targetIdentity = ticket.presentationTargetIdentity;
  request.targetGeneration = {ticket.presentationTargetGeneration};
  request.geometry = geometry;
  request.surfaceIdentity = identity.surface;
  request.drawableGeneration = identity.drawable;
  request.realization = graph.Realization();
  request.executionContext = context;
  request.realizationGeneration = output.realizationGeneration;
  // No surface commit between attachment and the actual WSI issue below.
  wayland::presentation_feedback_t feedback;
  unsigned presented = 0;
  unsigned discarded = 0;
  unsigned issued = 0;
  std::optional<VulkanWaylandPresentOperationIdentity> issuedIdentity;
  const auto authorize = [&](const VulkanWaylandPresentOperationIdentity& operation)
  {
    const auto state = owner->GetSnapshot();
    const auto current = capabilities->GetPublication();
    if (issued || !operation.IsValid() || operation.executionContext != context ||
        operation.surfaceGeneration != identity.surface.generation ||
        operation.swapchainGeneration != nativeTarget.Swapchain()->Generation() ||
        !publication.Current() || publication.Current()->view.handle != handle ||
        publication.Current()->workTicket != std::optional{ticket} ||
        state.identity != identity || state.state != WaylandCandidateImageDescriptionState::READY ||
        state.preparedResourceGeneration != resourceGeneration ||
        state.attachmentState != WaylandCandidateImageDescriptionAttachmentState::MARSHALLED ||
        !state.parameters || state.parameters->linearSdrReferenceWhiteNits !=
            description.linearSdrReferenceWhiteNits || !gate.CanMutateCandidate(identity) ||
        !owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
            identity.outputPolicy, identity.surface, identity.drawable,
            {current, identity.colorManagerOwnerIdentity}))
      return false;
    feedback = presentation.feedback(surface);
    feedback.on_presented() = [&](uint32_t, uint32_t, uint32_t, uint32_t,
                                  uint32_t, uint32_t, const wayland::presentation_feedback_kind&)
    { ++presented; };
    feedback.on_discarded() = [&]() { ++discarded; };
    issuedIdentity = operation;
    ++issued;
    return true;
  };
  request.beforeNativePresent = authorize;
  auto rejected = presenter.Present(request);
  EXPECT_EQ(rejected.diagnosticBlocker, VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);
  EXPECT_FALSE(presenter.IsPending());
  request.linearDescription = owner;
  request.beforeNativePresent = {};
  rejected = presenter.Present(request);
  EXPECT_EQ(rejected.diagnosticBlocker, VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);
  EXPECT_FALSE(presenter.IsPending());
  request.beforeNativePresent = authorize;
  request.realization.sdrReferenceWhiteNits += 1.0F;
  rejected = presenter.Present(request);
  EXPECT_EQ(rejected.diagnosticBlocker, VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);
  EXPECT_FALSE(presenter.IsPending());
  request.realization = graph.Realization();
  ASSERT_EQ(issued, 0U);
  ASSERT_TRUE(publication.Current());
  ASSERT_EQ(publication.Current()->view.handle, handle);
  // Model an owner-side direct admission rejected before either external owner
  // is released. The production copy executor must resume this exact acquire,
  // not release it, consume its semaphore twice or acquire a replacement image.
  VulkanWaylandAcquiredImage withdrawnAcquire;
  if (usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE)
  {
    auto& nativeSwapchain = *nativeTarget.Swapchain();
    auto& nativeLifecycle = *nativeTarget.Lifecycle();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto status = nativeLifecycle.Acquire(nativeSwapchain, request.semaphoreIndex, 0,
                                          withdrawnAcquire);
    while ((status == VulkanWaylandFrameStatus::NOT_READY ||
            status == VulkanWaylandFrameStatus::TIMEOUT ||
            status == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
            status == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING) &&
           std::chrono::steady_clock::now() < deadline)
    {
      display.roundtrip();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      status = nativeLifecycle.Acquire(nativeSwapchain, request.semaphoreIndex, 0,
                                       withdrawnAcquire);
    }
    ASSERT_TRUE(status == VulkanWaylandFrameStatus::SUCCESS ||
                status == VulkanWaylandFrameStatus::SUBOPTIMAL);
    ASSERT_TRUE(withdrawnAcquire.IsValid());
    // The owner allocates a return identity even for a CPU-only claim. Withdrawal
    // does not signal it; the next acquisition receives a larger value.
    VulkanWaylandDirectWriteTarget write;
    ASSERT_EQ(nativeLifecycle.ClaimDirectWrite(nativeSwapchain, withdrawnAcquire,
              foundation.Completion(), write), VulkanWaylandFrameStatus::SUCCESS);
    ASSERT_NE(backend.RegisterDirectImage(nativeSwapchain, nativeLifecycle, write,
                                          foundation.Completion()), nullptr);
    const auto wait = write.ownershipReturn;
    ASSERT_TRUE(nativeLifecycle.WithdrawUnissuedDirectWrite(nativeSwapchain, write,
                                                            foundation.Completion(), wait));
    EXPECT_EQ(backend.RegisterDirectImage(nativeSwapchain, nativeLifecycle, write,
                                          foundation.Completion()), nullptr);
    ASSERT_FALSE(nativeSwapchain.HasActiveDirectWrappers());
    ASSERT_TRUE(nativeLifecycle.CanCancelExactUnsubmittedAcquire(withdrawnAcquire));
  }
  const auto issueDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  auto receipt = presenter.Present(request);
  while (!receipt.nativePresentOperation &&
         receipt.result == VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE &&
         std::chrono::steady_clock::now() < issueDeadline)
  {
    display.roundtrip();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    receipt = presenter.IsPending() ? presenter.Reconcile(0, authorize)
                                    : presenter.Present(request);
  }
  const auto operation = receipt.nativePresentOperation;
  ASSERT_TRUE(operation) << static_cast<int>(receipt.result)
                         << " blocker=" << static_cast<int>(receipt.diagnosticBlocker);
  EXPECT_EQ(operation->enqueue, VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
  ASSERT_TRUE(issuedIdentity);
  EXPECT_EQ(operation->identity, *issuedIdentity);
  EXPECT_TRUE(operation->releaseFenceRequired);
  EXPECT_EQ(issued, 1U);
  const auto completeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((presenter.IsPending() || (!presented && !discarded)) &&
         std::chrono::steady_clock::now() < completeDeadline)
  {
    display.roundtrip();
    if (presenter.IsPending())
    {
      const auto completion = presenter.Reconcile();
      EXPECT_TRUE(completion.result == VulkanSdrWaylandPresentationResult::COMPLETION_PENDING ||
                  completion.result == VulkanSdrWaylandPresentationResult::PRESENTED);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_FALSE(presenter.IsPending());
  EXPECT_FALSE(presenter.HasSourceReadLease());
  EXPECT_EQ(presented, 1U);
  EXPECT_EQ(discarded, 0U);
  if (withdrawnAcquire.IsValid())
  {
    const auto* record = nativeTarget.Lifecycle()->Record(withdrawnAcquire.index);
    ASSERT_NE(record, nullptr);
    EXPECT_EQ(operation->identity.imageGeneration, withdrawnAcquire.imageGeneration);
    EXPECT_EQ(operation->identity.swapchainGeneration, withdrawnAcquire.swapchainGeneration);
    EXPECT_EQ(record->acquireSerial, withdrawnAcquire.acquireSerial);
    EXPECT_TRUE(record->directWriteWithdrawn);
    EXPECT_FALSE(record->directProducerStarted);
    EXPECT_FALSE(record->directWriteClaimed);
    ASSERT_EQ(presented, 1U);
    ASSERT_EQ(discarded, 0U);
    ::testing::Test::RecordProperty("f15_withdrawn_copy_presented", 1);
  }
  // Qualify the native GUI shader using the same WSI owner and a real retained
  // GUI reader. This is not a video publication and requires no video ticket.
  if (usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE)
  {
    auto& nativeSwapchain = *nativeTarget.Swapchain();
    auto& nativeLifecycle = *nativeTarget.Lifecycle();
    ASSERT_TRUE(nativeSwapchain.RetireDirectWrappers());
    VulkanRuntimeGuiGraphInput guiInput{foundation, nativeSwapchain.Extent(), 1, 1};
    auto [guiStatus, gui] = VulkanRuntimeGuiGraph::Create(guiInput);
    ASSERT_EQ(guiStatus, VulkanRuntimeGuiGraphStatus::SUCCESS);
    ASSERT_TRUE(gui);
    ASSERT_EQ(gui->Frame().BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
    ASSERT_EQ(gui->Frame().RecordClear(0xff4a769c, true), VulkanGuiFrameStatus::SUCCESS);
    ASSERT_EQ(gui->Frame().EndFrame(), VulkanGuiFrameStatus::SUCCESS);
    const auto guiDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!gui->Frame().HasCurrentContent() && std::chrono::steady_clock::now() < guiDeadline)
    {
      static_cast<void>(gui->Frame().Poll());
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(gui->Frame().HasCurrentContent());
    auto lease = gui->Frame().AcquireCurrentLease();
    if (!lease)
      lease = gui->Frame().TakeCompletedLease();
    ASSERT_TRUE(lease);
    const auto content = gui->Targets().CurrentContentIdentity();
    ASSERT_TRUE(content);
    const auto view = lease->View();
    ASSERT_EQ(lease->Identity(), content->target);
    ASSERT_EQ(view.ContentGeneration(), content->contentGeneration);
    ASSERT_EQ(view.ImageGeneration(), content->imageGeneration);
    ASSERT_TRUE(gui->Targets().HasQualifiedGuiOnlyContent());
    VulkanFusedOutputPipelineSet pipelines;
    ASSERT_TRUE(CreateVulkanFusedOutputPipelineSet(foundation.Device(), nativeSwapchain.Format(),
        VulkanFusedOutputEncoding::SDR_LINEAR, pipelines));
    struct PipelineCleanup
    {
      const VulkanDevice& device;
      VulkanFusedOutputPipelineSet& pipelines;
      ~PipelineCleanup() { DestroyVulkanFusedOutputPipelineSet(device, pipelines, {}); }
    } pipelineCleanup{foundation.Device(), pipelines};
    const auto& pipeline = pipelines[static_cast<size_t>(VulkanCompositionMode::GUI_ONLY)];
    VulkanCompositionDescriptorImages images;
    images.mode = VulkanCompositionMode::GUI_ONLY;
    images.guiImageView = view.ImageView();
    images.guiLayout = view.Layout();
    auto descriptor = CreateVulkanCompositionDescriptorSet(foundation.Device(),
        pipeline.descriptorLayout, images);
    ASSERT_TRUE(descriptor.descriptorSet);
    VulkanFusedOutputRecordRequest draw;
    draw.compositionMode = VulkanCompositionMode::GUI_ONLY;
    draw.workingMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    draw.gui = {view.Image(), view.ImageView(), view.Format(), view.Extent(), view.Layout(),
        view.Usage(), view.Identity().targetGeneration, view.ImageGeneration(),
        {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
         GuiColorDomainQualification::QUALIFIED}, true, view.PremultipliedAlpha(), context,
        view.SignalEnvelope()};
    draw.descriptors = descriptor.descriptorSet->Binding();
    auto& transform = draw.transform;
    transform.inputExecutionContext = context;
    transform.inputExtent = nativeSwapchain.Extent();
    transform.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
    transform.inputMode = draw.workingMode;
    transform.inputReferenceWhiteIsSdr = true;
    transform.inputPremultipliedAlpha = true;
    transform.logicalComposition = VulkanLogicalCompositionContract{
        context, transform.inputExtent, transform.inputFormat, transform.inputMode, true, true};
    transform.encoding = OutputEncoding::SDR_BT709;
    transform.channelDepth = 16;
    transform.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    transform.outputWidth = transform.inputExtent.width;
    transform.outputHeight = transform.inputExtent.height;
    transform.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
    transform.sdrReferenceWhiteNits = white;
    transform.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
        1, KODI::WINDOWING::RuntimeOutputDomain::SDR,
        KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
    ASSERT_TRUE(transform.IsValid());
    VulkanWaylandAcquiredImage acquired;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto status = nativeLifecycle.Acquire(nativeSwapchain, 1, 0, acquired);
    while ((status == VulkanWaylandFrameStatus::NOT_READY ||
            status == VulkanWaylandFrameStatus::TIMEOUT ||
            status == VulkanWaylandFrameStatus::ACQUIRE_PENDING ||
            status == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING) &&
           std::chrono::steady_clock::now() < deadline)
    {
      display.roundtrip();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      status = nativeLifecycle.Acquire(nativeSwapchain, 1, 0, acquired);
    }
    ASSERT_TRUE(status == VulkanWaylandFrameStatus::SUCCESS ||
                status == VulkanWaylandFrameStatus::SUBOPTIMAL);
    auto guiRequest = request;
    guiRequest.publication = nullptr;
    // A failed assertion after issue must not destroy the fixture's descriptor/pipeline early.
    struct GuiIssueCleanup
    {
      VkDevice device;
      bool complete{};
      ~GuiIssueCleanup() { if (!complete) static_cast<void>(vkDeviceWaitIdle(device)); }
    } cleanup{foundation.Device().Get()};
    wayland::presentation_feedback_t guiFeedback;
    unsigned guiPresented = 0;
    unsigned guiDiscarded = 0;
    const auto authorizeGui = [&](const VulkanWaylandPresentOperationIdentity& op)
    {
      const auto state = owner->GetSnapshot();
      const auto current = capabilities->GetPublication();
      if (!op.IsValid() || op.executionContext != context ||
          op.swapchainGeneration != acquired.swapchainGeneration ||
          op.imageGeneration != acquired.imageGeneration ||
          gui->Targets().CurrentContentIdentity() != content ||
          state.identity != identity || state.preparedResourceGeneration != resourceGeneration ||
          state.attachmentState != WaylandCandidateImageDescriptionAttachmentState::MARSHALLED ||
          !state.parameters || state.parameters->linearSdrReferenceWhiteNits !=
              description.linearSdrReferenceWhiteNits || !gate.CanMutateCandidate(identity) ||
          !owner->IsCurrent(identity.runtimeCandidate, identity.runtimeGeneration,
              identity.outputPolicy, identity.surface, identity.drawable,
              {current, identity.colorManagerOwnerIdentity}))
        return false;
      return true;
    };
    guiRequest.beforeNativePresent = authorizeGui;
    VulkanGuiPresentationDemand nativeDemand;
    const VulkanGuiPresentationDemandIdentity demand{*content, nativeTarget.Identity(),
        1, guiRequest.realizationGeneration};
    ASSERT_TRUE(nativeDemand.Accept(demand, *transform.logicalComposition));
    VulkanWaylandNativeFeedbackOwner prior;
    prior.beginIssue = [&](const VulkanWaylandPresentOperationIdentity& op, bool& created) {
      if (!authorizeGui(op))
        return false;
      guiFeedback = presentation.feedback(surface);
      guiFeedback.on_presented() = [&](uint32_t, uint32_t, uint32_t, uint32_t,
          uint32_t, uint32_t, const wayland::presentation_feedback_kind&) { ++guiPresented; };
      guiFeedback.on_discarded() = [&]() { ++guiDiscarded; };
      created = true;
      return true;
    };
    guiRequest.presentationFeedbackId = 773;
    guiRequest.feedbackOwner = nativeDemand.BindNativeFeedbackOwner(prior, demand,
        *transform.logicalComposition, acquired, guiRequest.presentationFeedbackId);
    auto wrongRequest = guiRequest;
    wrongRequest.realization.sdrReferenceWhiteNits += 1.0F;
    EXPECT_EQ(presenter.PresentNativeGui(wrongRequest, acquired, gui->Targets(), *lease,
        *content, pipeline, descriptor.descriptorSet, draw).diagnosticBlocker,
        VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);
    auto stale = acquired;
    ++stale.acquireSerial;
    EXPECT_EQ(presenter.PresentNativeGui(guiRequest, stale, gui->Targets(), *lease, *content,
        pipeline, descriptor.descriptorSet, draw).executorStatus,
        VulkanWaylandPresentationStatus::INVALID_INPUT);
    auto staleContent = *content;
    ++staleContent.contentGeneration;
    EXPECT_EQ(presenter.PresentNativeGui(guiRequest, acquired, gui->Targets(), *lease, staleContent,
        pipeline, descriptor.descriptorSet, draw).executorStatus,
        VulkanWaylandPresentationStatus::INVALID_INPUT);
    ASSERT_TRUE(lease->IsValid());
    ASSERT_TRUE(descriptor.descriptorSet);
    ASSERT_FALSE(presenter.IsPending());
    const auto execution = presenter.PresentNativeGui(guiRequest, acquired, gui->Targets(), *lease,
        *content, pipeline, descriptor.descriptorSet, draw);
    ASSERT_TRUE(execution.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
                execution.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL);
    ASSERT_TRUE(execution.nativePresentOperation);
    ASSERT_EQ(execution.nativePresentOperation->enqueue,
              VulkanWaylandPresentEnqueueDisposition::ENQUEUED);
    ASSERT_FALSE(lease->IsValid());
    ASSERT_FALSE(descriptor.descriptorSet);
    ASSERT_TRUE(presenter.IsPending());
    EXPECT_EQ(presenter.PresentNativeGui(guiRequest, acquired, gui->Targets(), *lease, *content,
        pipeline, descriptor.descriptorSet, draw).diagnosticBlocker,
        VulkanSdrPresentationBlocker::EXECUTOR_PENDING);
    const auto guiCompleteDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((presenter.IsPending() || (!guiPresented && !guiDiscarded)) &&
           std::chrono::steady_clock::now() < guiCompleteDeadline)
    {
      display.roundtrip();
      if (presenter.IsPending())
      {
        const auto completion = presenter.Reconcile();
        EXPECT_TRUE(completion.result == VulkanSdrWaylandPresentationResult::COMPLETION_PENDING ||
                    completion.result == VulkanSdrWaylandPresentationResult::PRESENTED);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_FALSE(presenter.IsPending());
    cleanup.complete = true;
    ASSERT_FALSE(nativeLifecycle.Record(acquired.index)->completion.IsValid());
    ASSERT_EQ(guiPresented, 1U);
    ASSERT_EQ(guiDiscarded, 0U);
    ASSERT_EQ(nativeDemand.CurrentState(), VulkanGuiPresentationDemand::State::AWAITING_FEEDBACK);
    EXPECT_FALSE(nativeDemand.ObserveFeedback(774, nativeTarget.Identity().surface, true));
    ASSERT_TRUE(nativeDemand.ObserveFeedback(773, nativeTarget.Identity().surface, true));
    EXPECT_TRUE(nativeDemand.IsSettled(demand));
    EXPECT_FALSE(nativeDemand.Accept(demand, *transform.logicalComposition));
    ::testing::Test::RecordProperty("f15_gui_native_demand_settled", 1);
    ::testing::Test::RecordProperty("f15_gui_native_executor_settled", 1);
    ::testing::Test::RecordProperty("f15_gui_native_coordinator_settled", 1);
    ::testing::Test::RecordProperty("f15_gui_native_sdr_presented", 1);
  }
  // Exercise the joined core directly into a new acquired WSI image; the prior
  // copied fixture and its feedback remain independently tested.
  if (usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE)
  {
    // More acquisitions than native images guarantees reuse of at least one
    // exact wrapper in the same backend, with fresh acquire/return identities.
    bool reusedWrapper = false;
    for (size_t i = 0; i <= nativeTarget.Swapchain()->ImageCount(); ++i)
    {
      PresentDirectWriteFixture(foundation, nativeTarget, display, surface, presentation, backend, presenter, request,
                                false, false, false, &reusedWrapper);
      ASSERT_FALSE(::testing::Test::HasFailure());
    }
    ASSERT_TRUE(reusedWrapper);
    ::testing::Test::RecordProperty("f15_persistent_wrapper_reused", 1);
    // The following imported-picture cases use separate backend instances.
    // Detach the idle original wrappers first, without destroying WSI images.
    ASSERT_TRUE(nativeTarget.Swapchain()->RetireDirectWrappers());
    ASSERT_FALSE(nativeTarget.Swapchain()->HasActiveDirectWrappers());
    ::testing::Test::RecordProperty("f15_direct_write_wrapper_destroyed", 1);
    PresentDirectWriteFixture(foundation, nativeTarget, display, surface, presentation, backend, presenter, request, true, true);
    ASSERT_FALSE(::testing::Test::HasFailure());
    PresentDirectWriteFixture(foundation, nativeTarget, display, surface, presentation, backend, presenter, request, true, true, true);
    ASSERT_FALSE(::testing::Test::HasFailure());
    PresentDirectWriteFixture(foundation, nativeTarget, display, surface, presentation, backend, presenter, request, true);
    ASSERT_FALSE(::testing::Test::HasFailure());
    // The same producer must write the complete video + GUI canvas, including bars,
    // into WSI. Preserve all existing full-canvas and revoked-write coverage.
    for (const auto rectangle : {TargetPixelBounds{0, 30, Width, Height - 30},
                                 TargetPixelBounds{40, 0, Width - 40, Height}})
    {
      PresentDirectWriteFixture(foundation, nativeTarget, display, surface, presentation, backend,
                                presenter, request, true, false, false, nullptr, rectangle);
      ASSERT_FALSE(::testing::Test::HasFailure());
    }
  }
  // Release the mapped surface and independently observe exact WSI release.
  ASSERT_TRUE(gate.ClearCandidateAuthority(identity));
  colorSurface.unset_image_description();
  surface.attach(wayland::buffer_t{}, 0, 0);
  surface.commit();
  display.roundtrip();
  const auto releaseDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  auto release = nativeTarget.Lifecycle()->ProgressPresentedReleases(*nativeTarget.Swapchain());
  while (release == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING &&
         std::chrono::steady_clock::now() < releaseDeadline)
  {
    display.roundtrip();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    release = nativeTarget.Lifecycle()->ProgressPresentedReleases(*nativeTarget.Swapchain());
  }
  EXPECT_EQ(release, VulkanWaylandFrameStatus::SUCCESS);
  auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  ASSERT_EQ(owner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  executor->Drain();
  display.roundtrip();
  EXPECT_TRUE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  if (!::testing::Test::HasFailure())
  {
    ::testing::Test::RecordProperty("g3_linear_coordinator_presented", 1);
    ::testing::Test::RecordProperty("g3_linear_coordinator_rejections", 3);
    ::testing::Test::RecordProperty("g3_linear_coordinator_description_rejections", 6);
    ::testing::Test::RecordProperty("g3_linear_joined_native_presented", 1);
    ::testing::Test::RecordProperty("g3_linear_joined_native_release", 1);
    if (usage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE)
      ::testing::Test::RecordProperty("f15_direct_write_wsi_release", 1);
    ::testing::Test::RecordProperty("g3_linear_joined_description_retirement", 1);
  }
}

struct SubmittedRead
{
  // Destroy execution and its target borrow before destroying the target.
  std::unique_ptr<LibplaceboRenderTargetResource> target;
  std::optional<LibplaceboRenderTargetBorrow> targetBorrow;
  std::unique_ptr<CVulkanLibplaceboRenderExecution> execution;
  RendererCompletionReservation reservation;
  RendererWorkIdentity work;
  RenderTargetContentIdentity content;
  bool terminal{};
};
} // namespace

TEST(VulkanLibplaceboCompositionHost,
     FourExactGuiReadersComposeAndRetireThroughProductionOwners)
{
  if (std::getenv("KODI_VULKAN_HOST_QUALIFICATION") == nullptr ||
      std::string_view{std::getenv("KODI_VULKAN_HOST_QUALIFICATION")} != "1")
    GTEST_SKIP() << "Set KODI_VULKAN_HOST_QUALIFICATION=1 on the qualified Wayland/Vulkan host";

  const auto expectedIdentity = ExpectedPhysicalDevice();
  ASSERT_TRUE(expectedIdentity.has_value())
      << "KODI_VULKAN_EXPECTED_DRM_ID must name the exact expected device as major:minor";
  WaylandDisplay display{wl_display_connect(nullptr), wl_display_disconnect};
  ASSERT_NE(display, nullptr) << "This qualification requires the operator's Wayland session";

  int failuresBeforeNativeIssue = 0;
  int failuresAfterNativeIssue = 0;
  WrappedGuiTextures wrappedGuiTextures;
  ScopedWrappedGuiTextures wrappedGuiTexturesScope{wrappedGuiTextures};

  auto deviceApi = NativeDeviceApi();
  VulkanRuntimeFoundationInput foundationInput{};
  foundationInput.instanceApi = SystemVulkanNativeApi();
  foundationInput.deviceApi = deviceApi;
  foundationInput.expectedIdentity = expectedIdentity;
  foundationInput.placement = VulkanDevicePlacement::FOLLOW_COMPOSITOR;
  foundationInput.display = display.get();
  foundationInput.commandCapacity = 128;
  auto [foundationStatus, foundation] = VulkanRuntimeFoundation::Create(foundationInput);
  if (foundationStatus != VulkanRuntimeFoundationStatus::SUCCESS || !foundation)
  {
    FAIL() << "Exact Wayland Vulkan foundation creation failed: "
           << static_cast<int>(foundationStatus);
  }

  auto backendApi = VulkanLibplaceboApi{};
  backendApi.wrapGuiImage = WrapGuiTexture;
  backendApi.pollGuiTexture = PollExactGuiTexture;
  backendApi.destroyGuiTexture = DestroyTrackedTexture;
  auto backendResult = CreateVulkanLibplaceboBackend(foundation->Device(), backendApi);
  if (!backendResult.Succeeded())
  {
    FAIL() << "Production Vulkan/libplacebo backend import failed: "
           << static_cast<int>(backendResult.status) << " " << backendResult.diagnostic;
  }
  auto& backend = *backendResult.backend;
  const auto context = foundation->Device().ExecutionContext();
  const LibplaceboExecutionDomain domain{LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE,
                                          context.contextGeneration};
  ASSERT_TRUE(backend.BindExecutionDomain(domain));
  const auto snapshot = backend.Snapshot();
  ASSERT_TRUE(snapshot.IsReady());
  ASSERT_EQ(snapshot.executionContext, context);
  ASSERT_EQ(snapshot.executionDomain, domain);

  VulkanRuntimeGuiGraphInput guiInput{*foundation, {Width, Height}, 1, 1};
  auto [guiStatus, guiGraph] = VulkanRuntimeGuiGraph::Create(guiInput);
  ASSERT_EQ(guiStatus, VulkanRuntimeGuiGraphStatus::SUCCESS);
  ASSERT_NE(guiGraph, nullptr);
  std::optional<VulkanWaylandOutputRealization> linearRealization;
  // Exercise the actual production format resolver, native swapchain allocation and
  // runtime SDR graph on the same device. This temporary, unmapped Wayland surface
  // is never committed or presented: it has no qualified linear colour description.
  {
    wl_compositor* discoveredCompositor = nullptr;
    std::unique_ptr<wl_registry, decltype(&wl_registry_destroy)> registry{
        wl_display_get_registry(display.get()), wl_registry_destroy};
    ASSERT_TRUE(registry);
    const wl_registry_listener listener{
        [](void* data, wl_registry* source, uint32_t name, const char* interface, uint32_t)
        {
          auto& compositor = *static_cast<wl_compositor**>(data);
          if (!compositor && std::string_view{interface} == wl_compositor_interface.name)
            compositor = static_cast<wl_compositor*>(
                wl_registry_bind(source, name, &wl_compositor_interface, 1));
        },
        [](void*, wl_registry*, uint32_t) {}};
    ASSERT_EQ(wl_registry_add_listener(registry.get(), &listener, &discoveredCompositor), 0);
    const int registryResult = wl_display_roundtrip(display.get());
    std::unique_ptr<wl_compositor, decltype(&wl_compositor_destroy)> compositor{
        discoveredCompositor, wl_compositor_destroy};
    ASSERT_GE(registryResult, 0);
    ASSERT_TRUE(compositor);
    std::unique_ptr<wl_surface, decltype(&wl_surface_destroy)> surface{
        wl_compositor_create_surface(compositor.get()), wl_surface_destroy};
    ASSERT_TRUE(surface);
    VulkanWaylandSurfaceOwner nativeSurface;
    ASSERT_EQ(nativeSurface.Create({foundation->Instance().Get(), display.get(), surface.get(),
                                    context, {1}}), VulkanWaylandSurfaceStatus::SUCCESS);
    VulkanWaylandSurfaceSnapshot facts;
    facts.generation = 1;
    facts.colorSpaceExtension = foundation->Instance().SwapchainColorSpaceEnabled()
                                    ? VulkanSwapchainColorSpaceExtension::ENABLED
                                    : VulkanSwapchainColorSpaceExtension::ABSENT;
    const auto physical = foundation->Device().PhysicalDevice();
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, nativeSurface.Surface(),
                                                       &facts.capabilities), VK_SUCCESS);
    VkBool32 supported = VK_FALSE;
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceSupportKHR(physical, foundation->Device().PresentFamily(),
                                                 nativeSurface.Surface(), &supported), VK_SUCCESS);
    ASSERT_EQ(supported, VK_TRUE);
    uint32_t formatCount = 0;
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, nativeSurface.Surface(),
                                                  &formatCount, nullptr), VK_SUCCESS);
    ASSERT_GT(formatCount, 0U);
    facts.formats.resize(formatCount);
    ASSERT_EQ(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, nativeSurface.Surface(),
                                                  &formatCount, facts.formats.data()), VK_SUCCESS);
    facts.formats.resize(formatCount);
    VkExtent2D nativeExtent{Width, Height};
    if (IsFixedVulkanSurfaceExtent(facts.capabilities))
      nativeExtent = facts.capabilities.currentExtent;
    else
    {
      nativeExtent.width = std::clamp(nativeExtent.width, facts.capabilities.minImageExtent.width,
                                      facts.capabilities.maxImageExtent.width);
      nativeExtent.height = std::clamp(nativeExtent.height, facts.capabilities.minImageExtent.height,
                                       facts.capabilities.maxImageExtent.height);
    }
    ASSERT_GT(nativeExtent.width, 0U);
    ASSERT_GT(nativeExtent.height, 0U);
    VulkanOutputTransformContract linear;
    linear.inputExecutionContext = context;
    linear.inputExtent = nativeExtent;
    linear.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
    linear.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    linear.inputReferenceWhiteIsSdr = true;
    linear.inputPremultipliedAlpha = true;
    linear.logicalComposition = VulkanLogicalCompositionContract{
        context, nativeExtent, linear.inputFormat, linear.inputMode, true, true};
    linear.encoding = OutputEncoding::SDR_BT709;
    linear.channelDepth = 16;
    linear.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    linear.outputWidth = nativeExtent.width;
    linear.outputHeight = nativeExtent.height;
    linear.targetFormat = VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
    linear.sdrReferenceWhiteNits = *SdrRequest().outputEnvironment->guiReferenceWhiteNits;
    linear.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
        1, KODI::WINDOWING::RuntimeOutputDomain::SDR,
        KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
    ASSERT_TRUE(linear.IsValid());
    const auto selected = ResolveVulkanWaylandOutputRealization(linear, facts);
    ASSERT_TRUE(selected.IsValid()) << static_cast<int>(selected.status);
    ASSERT_TRUE(selected.realization->IsLinearSdrStorage());
    linearRealization = *selected.realization;
    VulkanWaylandSwapchainRequest swapchainRequest;
    swapchainRequest.device = foundation->Device().Get();
    swapchainRequest.surface = nativeSurface.Surface();
    swapchainRequest.executionContext = context;
    swapchainRequest.swapchainGeneration = 1;
    swapchainRequest.surfaceGeneration = nativeSurface.SurfaceGeneration();
    swapchainRequest.format = selected.realization->format;
    swapchainRequest.colorSpace = selected.realization->colorSpace;
    swapchainRequest.extent = nativeExtent;
    swapchainRequest.capabilities = facts.capabilities;
    swapchainRequest.graphicsFamily = foundation->Device().GraphicsFamily();
    swapchainRequest.presentFamily = foundation->Device().PresentFamily();
    swapchainRequest.presentationContract =
        MakeVulkanWaylandPresentationFormatContract(*selected.realization);
    VulkanWaylandSwapchain swapchain;
    ASSERT_EQ(swapchain.Create(swapchainRequest), VulkanWaylandSwapchainStatus::SUCCESS);
    EXPECT_EQ(swapchain.Format(), VK_FORMAT_R16G16B16A16_SFLOAT);
    EXPECT_EQ(swapchain.ColorSpace(), VK_COLOR_SPACE_PASS_THROUGH_EXT);
    EXPECT_GT(swapchain.ImageCount(), 0U);
    RecordProperty("g3_linear_native_swapchain_images", static_cast<int>(swapchain.ImageCount()));
    // Build the actual runtime graph with its existing GUI owner. No output is issued or
    // published. Graph extent is the fixture's GUI extent, not a fabricated swapchain size.
    VulkanRuntimeCompositionGraphInput compositionInput{
        *foundation, guiGraph.get(), {Width, Height}, 2, {},
        {VulkanCompositionWorkingMode::SDR_LINEAR_BT709, {1, 1}}};
    auto [compositionStatus, composition] = VulkanRuntimeCompositionGraph::Create(compositionInput);
    ASSERT_EQ(compositionStatus, VulkanRuntimeCompositionGraphStatus::SUCCESS);
    ASSERT_TRUE(composition);
    VulkanRuntimeSdrOutputGraphInput outputInput{
        *foundation, *composition, *selected.realization, {Width, Height}, 3};
    auto [outputStatus, output] = VulkanRuntimeSdrOutputGraph::Create(outputInput);
    ASSERT_EQ(outputStatus, VulkanRuntimeSdrOutputGraphStatus::SUCCESS);
    ASSERT_TRUE(output);
    EXPECT_EQ(output->Targets().Format(), VK_FORMAT_R16G16B16A16_SFLOAT);
    EXPECT_TRUE(output->Realization().IsLinearSdrStorage());
    EXPECT_FALSE(output->HasOutstandingOwnership());
    RecordProperty("g3_linear_native_output_graph_created", 1);
  }
  ASSERT_EQ(guiGraph->Frame().MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);

  constexpr uint32_t maxPolls = 5000;
  bool guiReady = false;
  for (uint32_t poll = 0; poll < maxPolls; ++poll)
  {
    static_cast<void>(guiGraph->Frame().Poll());
    if (guiGraph->Frame().HasCurrentContent())
    {
      guiReady = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_TRUE(guiReady) << "The real Vulkan GUI producer did not publish completed content";

  std::vector<VulkanGuiCompletedTargetLease> leases;
  leases.reserve(ReaderCount);
  auto firstLease = guiGraph->Frame().TakeCompletedLease();
  if (!firstLease)
    firstLease = guiGraph->Frame().AcquireCurrentLease();
  ASSERT_TRUE(firstLease.has_value());
  leases.emplace_back(std::move(*firstLease));
  for (uint32_t i = 1; i < ReaderCount; ++i)
  {
    auto lease = guiGraph->Frame().AcquireCurrentLease();
    ASSERT_TRUE(lease.has_value()) << "Exact current GUI content lease " << i << " unavailable";
    leases.emplace_back(std::move(*lease));
  }
  EXPECT_FALSE(guiGraph->Frame().AcquireCurrentLease().has_value())
      << "The production pool must deny a fifth simultaneous content reader";

  CVulkanLibplaceboRenderTargetProvider outputTargets{foundation->Device()};
  VulkanLibplaceboCompletionProvider completions{backend.Gpu(), foundation->Completion(), context,
                                                  domain, ReaderCount + 2};
  CLibplaceboRenderParamsBuilder paramsBuilder;
  CLibplaceboRenderCore renderCore;
  ASSERT_TRUE(renderCore.Initialize(snapshot));

  pl_fmt yuv8 = pl_find_fmt(backend.Gpu(), PL_FMT_UNORM, 1, 8, 8,
                            static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE));
  ASSERT_NE(yuv8, nullptr) << "The selected libplacebo device lacks sampleable 8-bit planes";
  std::vector<uint8_t> yData(Width * Height, 96);
  std::vector<uint8_t> cData((Width / 2) * (Height / 2), 128);
  const auto makePlane = [gpu = backend.Gpu(), yuv8](uint32_t width, uint32_t height,
                                                      const void* data) {
    pl_tex_params params{};
    params.w = static_cast<int>(width);
    params.h = static_cast<int>(height);
    params.format = yuv8;
    params.sampleable = true;
    params.initial_data = data;
    return pl_tex_create(gpu, &params);
  };
  std::array<pl_tex, 3> sourcePlanes{
      makePlane(Width, Height, yData.data()),
      makePlane(Width / 2, Height / 2, cData.data()),
      makePlane(Width / 2, Height / 2, cData.data())};
  if (std::any_of(sourcePlanes.begin(), sourcePlanes.end(), [](pl_tex texture) {
        return texture == nullptr;
      }))
  {
    for (auto& texture : sourcePlanes)
    {
      if (texture)
        pl_tex_destroy(backend.Gpu(), &texture);
    }
    ADD_FAILURE() << "Could not create the deterministic SDR YUV source textures";
    ++failuresBeforeNativeIssue;
  }

  if (failuresBeforeNativeIssue == 0)
  {
    const auto sourceFrame = YuvFrame(sourcePlanes);
    std::vector<SubmittedRead> submitted;
    submitted.reserve(ReaderCount);

    struct DestinationCase
    {
      LibplaceboRenderTargetFormat format;
      bool pq;
    };
    constexpr std::array<DestinationCase, ReaderCount> destinations{{
        {LibplaceboRenderTargetFormat::FLOAT_RGBA_16, true},
        {LibplaceboRenderTargetFormat::UNORM_RGBA_16, true},
        {LibplaceboRenderTargetFormat::UNORM_A2B10G10R10, true},
        {LibplaceboRenderTargetFormat::UNORM_RGBA_8, false},
    }};

    for (uint32_t i = 0; i < ReaderCount; ++i)
    {
      const auto destination = destinations[i];
      auto colorRequest = destination.pq ? PqRequest() : SdrRequest();
      auto output = outputTargets.Create(snapshot,
                                         {context, Width, Height, destination.format});
      ASSERT_EQ(output.status, LibplaceboRenderTargetStatus::SUCCESS);
      ASSERT_NE(output.target, nullptr);
      auto* physical = GetVulkanLibplaceboRenderTargetPhysicalResource(*output.target);
      ASSERT_NE(physical, nullptr);
      auto targetBorrow = output.target->Borrow();
      ASSERT_TRUE(targetBorrow.has_value());

      const RenderFrameHandle frameHandle{0, 1};
      const auto resource = PresentationResourceLease::Primary(frameHandle);
      const RendererWorkIdentity work{{0, 1}, resource, i + 1};
      const VideoPictureIdentity presentation{1, 1, 1};
      const auto targetIdentity = output.target->Descriptor().identity;
      const RenderTargetContentIdentity content{targetIdentity, work, i + 1};
      ASSERT_EQ(output.target->RegisterWork(work, content, presentation, context),
                LibplaceboRenderTargetStatus::SUCCESS);
      ASSERT_EQ(output.target->ReserveContent(content, presentation, context),
                LibplaceboRenderTargetStatus::SUCCESS);
      ASSERT_EQ(output.target->CommitContent(content, context), LibplaceboRenderTargetStatus::SUCCESS);

      auto completionReservation = completions.Reserve(
          RendererCompletionKey::Render(work), context, domain);
      ASSERT_TRUE(completionReservation.IsAccepted());

      auto read = guiGraph->Targets().BeginLibplaceboRead(std::move(leases[i]), backend);
      if (!read)
      {
        static_cast<void>(completions.CancelPreIssue(completionReservation.reservation));
        static_cast<void>(output.target->CancelCommittedContentPreIssue(content, context));
        static_cast<void>(output.target->CancelWork(work, context));
        ADD_FAILURE() << "The exact GUI lease could not acquire a real libplacebo read";
        ++failuresBeforeNativeIssue;
        break;
      }
      ASSERT_TRUE(read->IsValid());
      ASSERT_NE(read->Texture(), nullptr);

      LibplaceboLinearCompositionRequest composition{
          backend.Gpu(), read->Texture(), targetBorrow->View().texture,
          targetBorrow->View().descriptor.format,
          {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
           GuiColorDomainQualification::QUALIFIED},
          GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          destination.format == LibplaceboRenderTargetFormat::FLOAT_RGBA_16
              ? PL_COLOR_TRC_LINEAR
              : (destination.pq ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_BT_1886)};
      auto params = paramsBuilder.BuildWithLinearComposition(
          colorRequest, {}, false, composition);
      if (!params.IsSuccess() || !params.prepared)
      {
        read->ContainWithoutCompletion();
        static_cast<void>(completions.CancelPreIssue(completionReservation.reservation));
        ADD_FAILURE() << "Qualified PQ linear composition parameters were rejected: "
                      << static_cast<int>(params.status);
        ++failuresBeforeNativeIssue;
        break;
      }

      auto targetFrame = LinearTarget(targetBorrow->View().texture, colorRequest);
      LibplaceboImportedResourceLayout importedLayout;
      importedLayout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
      importedLayout.decodedWidth = Width;
      importedLayout.decodedHeight = Height;
      importedLayout.sampleDepth = 8;
      importedLayout.storageDepth = 8;
      importedLayout.planes = {{0, Width, Height, 1, {PL_CHANNEL_Y, -1, -1, -1}},
                               {1, Width / 2, Height / 2, 1,
                                {PL_CHANNEL_CB, -1, -1, -1}},
                               {2, Width / 2, Height / 2, 1,
                                {PL_CHANNEL_CR, -1, -1, -1}}};
      LibplaceboImportedResourceBundle imported{
          LibplaceboResourceIdentity{resource}, context, LibplaceboFrameImporterKind::SOFTWARE,
          {{0, Width, Height}, {1, Width / 2, Height / 2},
           {2, Width / 2, Height / 2}},
          LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
          std::move(importedLayout)};
      const auto executionLease = backend.AcquireExecutionLease(context, domain);
      ASSERT_TRUE(executionLease.IsAccepted());
      LibplaceboRenderRequest authority{presentation, work, {&imported}, targetIdentity,
                                        content, domain, &colorRequest};
      LibplaceboRenderExecutionRequest executionRequest{
          authority, &sourceFrame, &targetFrame, &params.prepared->Params(), executionLease,
          nullptr, &*params.prepared};

      auto execution = std::make_unique<CVulkanLibplaceboRenderExecution>(
          backend.Gpu(), *physical, foundation->Completion(), foundation->Device().QueueAuthority(),
          VulkanQueueCoordinate{foundation->Device().GraphicsFamily(), 0}, context,
          targetIdentity.targetGeneration);
      if (!execution->Initialize() || !execution->SetGuiReadAccess(&*read))
      {
        read->ContainWithoutCompletion();
        static_cast<void>(completions.CancelPreIssue(completionReservation.reservation));
        ADD_FAILURE() << "Production Vulkan composition execution could not acquire its exact GUI reader";
        ++failuresBeforeNativeIssue;
        break;
      }
      renderCore.SetExecutionApi(execution->Api());
      const auto render = renderCore.ExecuteRenderRequest(executionRequest);
      if (!render.completion || !render.postRenderReceipt || !render.postRenderReceipt->IsValid())
      {
        ADD_FAILURE() << "libplacebo did not return the submitted-work receipt required by Vulkan";
        ++failuresAfterNativeIssue;
        // Keep every object that may still be referenced by GPU work alive until process exit.
        static_cast<void>(output.target.release());
        static_cast<void>(execution.release());
        continue;
      }

      const auto attached = completions.AttachAfterIssue(
          completionReservation.reservation, *render.postRenderReceipt);
      const bool submittedSuccessfully = render.status == LibplaceboOperationStatus::SUCCESS &&
          render.renderedProduct == LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED;
      EXPECT_EQ(render.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
      const auto marked = output.target->MarkContentSubmission(content, submittedSuccessfully,
                                                               context);
      EXPECT_EQ(attached, RendererCompletionProviderStatus::SUCCESS);
      EXPECT_EQ(marked, LibplaceboRenderTargetStatus::SUCCESS);
      EXPECT_EQ(params.prepared->LinearCompositionHookStatus(),
                LibplaceboCompositionHookStatus::APPLIED);
      if (attached != RendererCompletionProviderStatus::SUCCESS ||
          marked != LibplaceboRenderTargetStatus::SUCCESS || !submittedSuccessfully)
        ++failuresAfterNativeIssue;

      submitted.push_back({std::move(output.target), std::move(targetBorrow), std::move(execution),
                           completionReservation.reservation, work, content, false});
    }

    // Retire the exact GUI publication while its four completion obligations are still
    // represented in the pool. This selects the existing per-image retirement route rather
    // than dropping a wrapper that is still native-held or owned by libplacebo.
    guiGraph.reset();

    const auto completionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < completionDeadline)
    {
      const auto batch = completions.Poll(context, domain);
      for (const auto& result : batch.results)
      {
        if (result.disposition != RendererCompletionPollDisposition::COMPLETE)
        {
          if (result.disposition != RendererCompletionPollDisposition::PENDING)
            ++failuresAfterNativeIssue;
          continue;
        }
        auto item = std::find_if(submitted.begin(), submitted.end(), [&](const auto& candidate) {
          return candidate.reservation == result.reservation && !candidate.terminal;
        });
        if (item == submitted.end())
          continue;
        const RendererCompletionToken complete{context, item->work,
                                               RendererCompletionState::COMPLETE};
        if (item->target->ReconcileWork(complete) != LibplaceboRenderTargetStatus::SUCCESS ||
            item->target->RetireContent(item->content, context) !=
                LibplaceboRenderTargetStatus::SUCCESS)
          ++failuresAfterNativeIssue;
        item->execution.reset();
        item->targetBorrow.reset();
        if (outputTargets.Retire(*item->target, snapshot) !=
            LibplaceboRenderTargetStatus::SUCCESS)
          ++failuresAfterNativeIssue;
        if (completions.RemoveTerminal(item->reservation) !=
            RendererCompletionProviderStatus::SUCCESS)
          ++failuresAfterNativeIssue;
        item->terminal = true;
      }

      foundation->Retirement().Poll();
      if (std::all_of(submitted.begin(), submitted.end(),
                      [](const auto& item) { return item.terminal; }) &&
          foundation->Retirement().PendingCount() == 0 && backend.CanShutdown())
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    {
      std::lock_guard registryLock(wrappedGuiTextures.mutex);
      ASSERT_EQ(wrappedGuiTextures.handles.size(), 1U);
      ASSERT_EQ(wrappedGuiTextures.zeroTimeoutPollsByTexture.size(), 1U);
      EXPECT_GT(wrappedGuiTextures.zeroTimeoutPollsByTexture.at(
                    *wrappedGuiTextures.handles.begin()), 0U);
      EXPECT_FALSE(wrappedGuiTextures.unexpectedTexture);
      EXPECT_FALSE(wrappedGuiTextures.nonzeroTimeout);
      EXPECT_EQ(wrappedGuiTextures.guiDestroyed, 1U);
      EXPECT_TRUE(wrappedGuiTextures.liveFormats.empty());
      EXPECT_EQ(wrappedGuiTextures.outputWrapped, 0U);
      RecordProperty("g3_pending_gui_wrappers_retired", 1);
      // The next allocation may reuse the same host pointer. Measure the next
      // wrapper lifetime independently instead of using pointer equality.
      wrappedGuiTextures.handles.clear();
      wrappedGuiTextures.zeroTimeoutPollsByTexture.clear();
      wrappedGuiTextures.zeroTimeoutPolls = 0;
    }
    ASSERT_EQ(foundation->Retirement().PendingCount(), 0U);

    // Join the real GUI lease, existing output allocation, composition hook and the
    // existing completion provider. No processed-video target is created in this block.
    int directWrites = 0;
    int retiredOutputWrappers = 0;
    int joinedMarkers = 0;
    auto [joinedGuiStatus, joinedGui] = VulkanRuntimeGuiGraph::Create(guiInput);
    ASSERT_EQ(joinedGuiStatus, VulkanRuntimeGuiGraphStatus::SUCCESS);
    ASSERT_TRUE(joinedGui);
    ASSERT_EQ(joinedGui->Frame().MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);
    for (uint32_t poll = 0; poll < maxPolls && !joinedGui->Frame().HasCurrentContent(); ++poll)
    {
      static_cast<void>(joinedGui->Frame().Poll());
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(joinedGui->Frame().HasCurrentContent());
    CLibplaceboRenderCore joinedCore;
    ASSERT_TRUE(joinedCore.Initialize(snapshot));
    for (const auto format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32})
    {
      constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      auto native = CreateVulkanOwnedImage({}, foundation->Device().PhysicalDevice(),
                                           foundation->Device().Get(),
                                           {context, format, {Width, Height}, usage});
      ASSERT_TRUE(native.image);
      const auto expectedImage = native.image->Image();
      const auto expectedView = native.image->View();
      const auto expectedGeneration = native.image->Generation();
      std::vector<std::unique_ptr<VulkanOffscreenTarget>> poolTargets;
      poolTargets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
          std::move(native.image), foundation->Commands(), foundation->Completion(), context));
      VulkanOutputTargetPool pool(std::move(poolTargets), foundation->Completion(), context,
                                  {Width, Height}, format, 1);
      ASSERT_TRUE(pool.IsValid());
      pl_tex firstTexture{};
      for (int iteration = 0; iteration < 2; ++iteration)
      {
        VulkanOutputTargetLease lease;
        ASSERT_EQ(pool.Acquire(lease), VulkanOutputTargetPoolStatus::ACQUIRED);
        EXPECT_EQ(lease.View().image, expectedImage);
        EXPECT_EQ(lease.View().imageView, expectedView);
        EXPECT_EQ(lease.Handle().imageGeneration, expectedGeneration);
        const auto texture = lease.BeginLibplaceboWrite(backend);
        ASSERT_NE(texture, nullptr);
        if (iteration == 0)
          firstTexture = texture;
        EXPECT_EQ(texture, firstTexture);
        VkFormat actualFormat{};
        VkImageUsageFlags actualUsage{};
        EXPECT_EQ(pl_vulkan_unwrap(backend.Gpu(), texture, &actualFormat, &actualUsage), expectedImage);
        EXPECT_EQ(actualFormat, format);
        EXPECT_EQ(actualUsage & usage, usage);
        const bool pq = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        auto colorRequest = pq ? PqRequest() : SdrRequest();
        auto guiLease = joinedGui->Frame().AcquireCurrentLease();
        if (!guiLease)
          guiLease = joinedGui->Frame().TakeCompletedLease();
        ASSERT_TRUE(guiLease.has_value());
        auto read = joinedGui->Targets().BeginLibplaceboRead(std::move(*guiLease), backend);
        ASSERT_TRUE(read.has_value());
        CVulkanLibplaceboOutputRenderExecution execution(backend, foundation->Completion(),
                                                        lease, *read, texture);
        const auto storage = pq ? LibplaceboRenderTargetFormat::UNORM_A2B10G10R10
                                : LibplaceboRenderTargetFormat::UNORM_RGBA_8;
        LibplaceboLinearCompositionRequest composition{
            backend.Gpu(), read->Texture(), texture, storage,
            {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
             GuiColorDomainQualification::QUALIFIED},
            GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
            pq ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_BT_1886};
        auto params = paramsBuilder.BuildWithLinearComposition(colorRequest, {}, false, composition);
        ASSERT_TRUE(params.IsSuccess() && params.prepared);
        auto frame = LinearTarget(texture, colorRequest);
        const RenderFrameHandle frameHandle{0, 1};
        const auto resource = PresentationResourceLease::Primary(frameHandle);
        const RendererWorkIdentity work{{0, 1}, resource,
                                        static_cast<uint64_t>(ReaderCount + directWrites + 1)};
        const VideoPictureIdentity presentation{1, 1, 1};
        const LibplaceboRenderTargetIdentity targetIdentity{context, lease.Handle().targetGeneration};
        const RenderTargetContentIdentity content{targetIdentity, work, work.workGeneration};
        LibplaceboImportedResourceLayout importedLayout;
        importedLayout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
        importedLayout.decodedWidth = Width;
        importedLayout.decodedHeight = Height;
        importedLayout.sampleDepth = 8;
        importedLayout.storageDepth = 8;
        importedLayout.planes = {{0, Width, Height, 1, {PL_CHANNEL_Y, -1, -1, -1}},
                                 {1, Width / 2, Height / 2, 1, {PL_CHANNEL_CB, -1, -1, -1}},
                                 {2, Width / 2, Height / 2, 1, {PL_CHANNEL_CR, -1, -1, -1}}};
        LibplaceboImportedResourceBundle imported{
            LibplaceboResourceIdentity{resource}, context, LibplaceboFrameImporterKind::SOFTWARE,
            {{0, Width, Height}, {1, Width / 2, Height / 2}, {2, Width / 2, Height / 2}},
            LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
            std::move(importedLayout)};
        const auto backendLease = backend.AcquireExecutionLease(context, domain);
        ASSERT_TRUE(backendLease.IsAccepted());
        const auto reservation = completions.Reserve(RendererCompletionKey::Render(work),
                                                     context, domain);
        ASSERT_TRUE(reservation.IsAccepted());
        LibplaceboRenderRequest authority{presentation, work, {&imported}, targetIdentity,
                                          content, domain, &colorRequest};
        LibplaceboRenderExecutionRequest request{authority, &sourceFrame, &frame,
            &params.prepared->Params(), backendLease, nullptr, &*params.prepared};
        joinedCore.SetExecutionApi(execution.Api());
        const auto render = joinedCore.ExecuteRenderRequest(request);
        joinedCore.SetExecutionApi({});
        ASSERT_TRUE(render.completion && render.postRenderReceipt);
        const auto beforeMarker = foundation->Completion().LastAllocatedValue();
        ASSERT_EQ(completions.AttachAfterIssue(reservation.reservation, *render.postRenderReceipt),
                  RendererCompletionProviderStatus::SUCCESS);
        EXPECT_EQ(foundation->Completion().LastAllocatedValue(), beforeMarker + 1);
        ++joinedMarkers;
        const bool rendered = render.status == LibplaceboOperationStatus::SUCCESS &&
            render.renderedProduct == LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED;
        EXPECT_TRUE(rendered);
        EXPECT_EQ(params.prepared->LinearCompositionHookStatus(),
                  LibplaceboCompositionHookStatus::APPLIED);
        EXPECT_FALSE(backend.CanShutdown());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        auto status = lease.Poll();
        while (status == VulkanOutputTargetPoolStatus::PENDING &&
               std::chrono::steady_clock::now() < deadline)
        {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          status = lease.Poll();
        }
        ASSERT_EQ(status, VulkanOutputTargetPoolStatus::COMPLETE);
        EXPECT_EQ(lease.View().layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        EXPECT_EQ(lease.View().image, expectedImage);
        const auto batch = completions.Poll(context, domain);
        ASSERT_EQ(batch.results.size(), 1U);
        EXPECT_EQ(batch.results[0].reservation, reservation.reservation);
        ASSERT_EQ(batch.results[0].disposition, RendererCompletionPollDisposition::COMPLETE);
        static_cast<void>(joinedGui->Targets().Poll());
        ASSERT_EQ(completions.RemoveTerminal(reservation.reservation),
                  RendererCompletionProviderStatus::SUCCESS);
        ASSERT_EQ(lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
        if (rendered)
          ++directWrites;
      }
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      bool retired = pool.PrepareForLibplaceboRetirement();
      while (!retired && std::chrono::steady_clock::now() < deadline)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        retired = pool.PrepareForLibplaceboRetirement();
      }
      ASSERT_TRUE(retired);
      EXPECT_FALSE(pool.HasFreeTarget());
      ++retiredOutputWrappers;
    }
    joinedCore.Shutdown();
    EXPECT_FALSE(joinedGui->Targets().HasOutstandingOwnership());
    ASSERT_EQ(foundation->Retirement().PendingCount(), 0U);
    const auto beforeFreeRetirementMarker = foundation->Completion().LastAllocatedValue();
    joinedGui.reset();
    EXPECT_EQ(foundation->Retirement().PendingCount(), 1U);
    const auto joinedRetirementDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (foundation->Retirement().PendingCount() != 0 &&
           std::chrono::steady_clock::now() < joinedRetirementDeadline)
    {
      foundation->Retirement().Poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(foundation->Completion().LastAllocatedValue(), beforeFreeRetirementMarker);
    EXPECT_EQ(joinedMarkers, 4);
    RecordProperty("g3_joined_output_markers", joinedMarkers);
    RecordProperty("g3_joined_output_writes", directWrites);
    EXPECT_EQ(directWrites, 4);
    EXPECT_EQ(retiredOutputWrappers, 2);
    RecordProperty("g3_output_pool_direct_writes", directWrites);
    RecordProperty("g3_output_pool_wrappers", retiredOutputWrappers);

    EXPECT_EQ(submitted.size(), ReaderCount);
    EXPECT_TRUE(std::all_of(submitted.begin(), submitted.end(),
                            [](const auto& item) { return item.terminal; }));
    EXPECT_EQ(completions.Snapshot().activeReservations, 0U);
    EXPECT_EQ(foundation->Retirement().PendingCount(), 0U);
    EXPECT_TRUE(backend.CanShutdown())
        << "All wrappers must be returned before backend replacement teardown";
    {
      std::lock_guard registryLock(wrappedGuiTextures.mutex);
      EXPECT_EQ(wrappedGuiTextures.handles.size(), 1U);
      EXPECT_EQ(wrappedGuiTextures.guiDestroyed, 2U);
      EXPECT_EQ(wrappedGuiTextures.outputWrapped, 2U);
      EXPECT_EQ(wrappedGuiTextures.outputReadyPolls, 2U);
      EXPECT_EQ(wrappedGuiTextures.outputDestroyed, 2U);
      EXPECT_TRUE(wrappedGuiTextures.liveFormats.empty());
      RecordProperty("g3_tracked_gui_destroyed", static_cast<int>(wrappedGuiTextures.guiDestroyed));
      RecordProperty("g3_tracked_output_destroyed", static_cast<int>(wrappedGuiTextures.outputDestroyed));
      EXPECT_GT(wrappedGuiTextures.zeroTimeoutPolls, 0U);
      RecordProperty("g3_free_gui_wrappers_polled",
                     static_cast<int>(wrappedGuiTextures.zeroTimeoutPollsByTexture.size()));
      EXPECT_EQ(wrappedGuiTextures.zeroTimeoutPollsByTexture.size(),
                wrappedGuiTextures.handles.size());
      for (const auto texture : wrappedGuiTextures.handles)
      {
        const auto polls = wrappedGuiTextures.zeroTimeoutPollsByTexture.find(texture);
        EXPECT_NE(polls, wrappedGuiTextures.zeroTimeoutPollsByTexture.end());
        if (polls != wrappedGuiTextures.zeroTimeoutPollsByTexture.end())
        {
          EXPECT_GT(polls->second, 0U);
        }
      }
      EXPECT_FALSE(wrappedGuiTextures.unexpectedTexture);
      EXPECT_FALSE(wrappedGuiTextures.nonzeroTimeout);
    }
    EXPECT_EQ(failuresBeforeNativeIssue, 0);
    EXPECT_EQ(failuresAfterNativeIssue, 0);

    renderCore.Shutdown();
    for (auto& texture : sourcePlanes)
    {
      if (texture)
        pl_tex_destroy(backend.Gpu(), &texture);
    }
    EXPECT_TRUE(backend.TryShutdown());
    EXPECT_TRUE(foundation->IsQuiescent());
  }

  backendResult.backend.reset();

  // Exercise the actual decoded-picture producer, not only the joined core. The
  // ordinary target realizer is deliberately forbidden from allocating a processed image.
  ASSERT_FALSE(HasFailure());
  VulkanFusedOutputPipelineSet linearPipelines;
  ASSERT_TRUE(CreateVulkanFusedOutputPipelineSet(foundation->Device(),
      VK_FORMAT_R16G16B16A16_SFLOAT, VulkanFusedOutputEncoding::SDR_LINEAR, linearPipelines));
  DestroyVulkanFusedOutputPipelineSet(foundation->Device(), linearPipelines, {});
  RecordProperty("g3_linear_fallback_pipeline_variants", 3);
  int producerWrites = 0;
  int linearWrites = 0;
  int linearDirectWrites = 0;
  int linearRecoveries = 0;
  int linearPublicationRejections = 0;
  int linearPublications = 0;
  int linearMismatchedRealizationsRejected = 0;
  ASSERT_TRUE(linearRealization);
  const auto publishLinear = [&](VulkanRuntimeSdrOutputGraph& graph,
                                 VulkanCompletedFusedOutput& product,
                                 VulkanLibplaceboBackend& backend,
                                 bool nativePresentation = false)
  {
    // Wrong reference white and wrong execution context must reject before moving the lease.
    auto wrong = *linearRealization;
    wrong.sdrReferenceWhiteNits += 1.0F;
    EXPECT_FALSE(VulkanRuntimeSdrOutputGraph::WrapFusedOutput(std::move(product), context, &wrong));
    ASSERT_TRUE(product.IsValid());
    ++linearMismatchedRealizationsRejected;
    wrong = *linearRealization;
    ++wrong.executionContext.contextGeneration;
    EXPECT_FALSE(VulkanRuntimeSdrOutputGraph::WrapFusedOutput(std::move(product), context, &wrong));
    ASSERT_TRUE(product.IsValid());
    ++linearMismatchedRealizationsRejected;
    const auto original = product.view;
    auto wrapped = graph.WrapFusedOutput(std::move(product));
    ASSERT_TRUE(wrapped);
    ASSERT_TRUE(wrapped->IsValid());
    EXPECT_EQ(wrapped->sdrPixelTransfer, VulkanSdrPixelTransfer::LINEAR);
    EXPECT_EQ(wrapped->linearReferenceWhiteNits, linearRealization->sdrReferenceWhiteNits);
    wrapped->linearReferenceWhiteNits += 1.0F;
    EXPECT_FALSE(wrapped->IsValid());
    wrapped->linearReferenceWhiteNits = linearRealization->sdrReferenceWhiteNits;
    wrapped->sdrPixelTransfer = VulkanSdrPixelTransfer::BT1886;
    EXPECT_FALSE(wrapped->IsValid());
    wrapped->sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    auto& publication = graph.Publication();
    ASSERT_EQ(publication.TryPublish(*wrapped),
              VulkanCompletedSdrOutputPublication::PublishResult::PUBLISHED);
    VulkanCompletedSdrOutputReadLease read;
    ASSERT_TRUE(publication.AcquireRead(read));
    EXPECT_EQ(read.View().image, original.image);
    EXPECT_EQ(read.Handle(), original.handle);
    read.Release();
    if (nativePresentation)
    {
      ASSERT_NE(backend.Gpu(), nullptr);
      PresentLinearJoinedFixture(*foundation, graph, backend);
      ASSERT_FALSE(HasFailure());
    }
    EXPECT_TRUE(publication.Retire());
    ++linearPublications;
  };
  int directProducerWrites = 0;
  int directRecoveries = 0;
  int publishedProducts = 0;
  int unqualifiedPqProducts = 0;
  int sameTicketRecoveries = 0;
  int sameTicketImportReuses = 0;
  g_processedAllocationAttempts = 0;
  struct ProducerCase
  {
    VkFormat format;
    bool directRoute;
    bool scaled;
    bool partial{};
    bool hdr10{};
    JoinedHdrClass hdrClass{JoinedHdrClass::HDR10};
  };
  // F14: every further qualified HDR class through the same joined producer, into both native
  // HDR storages, at native size and scaled into a letterboxed/pillarboxed partial canvas.
  int dynamicHdrWrites = 0;
  int dynamicLinearHdrWrites = 0;
  int dynamicPackedPqWrites = 0;
  int dynamicPartialWrites = 0;
  int dynamicHdrPublications = 0;
  int dynamicHdrRecoveries = 0;
  int dynamicMetadataRecoveryRejections = 0;
  int felJoinedWrites = 0;
  int felJoinedRecoveries = 0;
  int felForeignEnhancementRejections = 0;
  std::set<JoinedHdrClass> dynamicClassesWritten;
  int hdr10Writes = 0;
  int hdr10Publications = 0;
  int pqRecoveries = 0;
  int linearHdrWrites = 0;
  int linearHdrPublications = 0;
  int linearHdrRecoveries = 0;
  int scaledWrites = 0;
  int scaledRecoveries = 0;
  int partialWrites = 0;
  int partialRecoveries = 0;
  for (const auto& [format, directRoute, scaled, partial, hdr10, hdrClass] :
       {ProducerCase{VK_FORMAT_R8G8B8A8_UNORM, false, false},
        ProducerCase{VK_FORMAT_B8G8R8A8_UNORM, false, false},
        ProducerCase{VK_FORMAT_B8G8R8A8_UNORM, true, false},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, false},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, true, false},
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, false},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, true, true},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, true, false, true},
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, false, false, true},
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, true, true, true},
        // Native linear FP16 storage of the same joined HDR10 product, full and letterboxed.
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, false, false, true},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, true, true, true},
        // HLG converted to PQ, packed and linear, letterboxed.
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, false, false, true,
                     JoinedHdrClass::HLG},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, true, true, true, JoinedHdrClass::HLG},
        // Dolby Vision profile 5 (IPT reconstruction), profile 8.1 and profile 7 MEL.
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, false, false, true,
                     JoinedHdrClass::DV_P5},
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, true, true, true,
                     JoinedHdrClass::DV_P5},
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, false, false, true,
                     JoinedHdrClass::DV_P81},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, true, true, true,
                     JoinedHdrClass::DV_P81},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, false, false, true,
                     JoinedHdrClass::DV_P7_MEL},
        // Dolby Vision profile 7 FEL with both contributors: BL primary and mandatory EL.
        ProducerCase{VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, false, false, true,
                     JoinedHdrClass::DV_P7_FEL},
        ProducerCase{VK_FORMAT_R16G16B16A16_SFLOAT, false, true, true, true,
                     JoinedHdrClass::DV_P7_FEL}})
  {
    SCOPED_TRACE(testing::Message() << "format=" << format << " hdr=" << hdr10
                                    << " class=" << JoinedHdrClassName(hdrClass)
                                    << " scaled=" << scaled << " partial=" << partial);
    const bool dynamicHdr = hdr10 && hdrClass != JoinedHdrClass::HDR10;
    const bool fel = hdr10 && hdrClass == JoinedHdrClass::DV_P7_FEL;
    const uint32_t sourceWidth = (scaled || partial) ? Width / 2 : Width;
    const uint32_t sourceHeight = (scaled || partial) ? Height / 2 : Height;
    ProducerHostBuffer buffer(sourceWidth, sourceHeight, hdr10);
    CSoftwareFrameImporter importer;
    VulkanLibplaceboProducerBundleRequest producerRequest;
    producerRequest.device = &foundation->Device();
    producerRequest.completion = &foundation->Completion();
    producerRequest.targetApi.imageApi.createImage = RejectProcessedAllocation;
    auto producerResult = VulkanLibplaceboProducerBundle::Create(producerRequest);
    ASSERT_TRUE(producerResult.Succeeded()) << producerResult.diagnostic;
    auto& producer = *producerResult.bundle;
    auto [status, gui] = VulkanRuntimeGuiGraph::Create(guiInput);
    ASSERT_EQ(status, VulkanRuntimeGuiGraphStatus::SUCCESS);
    ASSERT_TRUE(gui);
    ASSERT_EQ(gui->Frame().MaterializeInitialContent(), VulkanGuiFrameStatus::SUCCESS);
    for (uint32_t poll = 0; poll < maxPolls && !gui->Frame().HasCurrentContent(); ++poll)
    {
      static_cast<void>(gui->Frame().Poll());
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(gui->Frame().HasCurrentContent());
    auto guiLease = gui->Frame().TakeCompletedLease();
    if (!guiLease)
      guiLease = gui->Frame().AcquireCurrentLease();
    ASSERT_TRUE(guiLease);
    const auto content = gui->Targets().CurrentContentIdentity();
    ASSERT_TRUE(content);
    constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const bool linearHdr = hdr10 && format == VK_FORMAT_R16G16B16A16_SFLOAT;
    const bool linear = format == VK_FORMAT_R16G16B16A16_SFLOAT && !linearHdr;
    std::unique_ptr<VulkanRuntimeCompositionGraph> linearComposition;
    std::unique_ptr<VulkanRuntimeSdrOutputGraph> linearGraph;
    std::unique_ptr<VulkanOutputTargetPool> ordinaryPool;
    if (linear)
    {
      VulkanRuntimeCompositionGraphInput compositionInput{
          *foundation, gui.get(), {Width, Height}, 2, {},
          {VulkanCompositionWorkingMode::SDR_LINEAR_BT709, {1, 1}}};
      auto [compositionStatus, composition] = VulkanRuntimeCompositionGraph::Create(compositionInput);
      ASSERT_EQ(compositionStatus, VulkanRuntimeCompositionGraphStatus::SUCCESS);
      ASSERT_TRUE(composition);
      linearComposition = std::move(composition);
      VulkanRuntimeSdrOutputGraphInput outputInput{
          *foundation, *linearComposition, *linearRealization, {Width, Height}, 1};
      outputInput.targetCount = 2;
      auto [outputStatus, outputGraph] = VulkanRuntimeSdrOutputGraph::Create(outputInput);
      ASSERT_EQ(outputStatus, VulkanRuntimeSdrOutputGraphStatus::SUCCESS);
      ASSERT_TRUE(outputGraph);
      linearGraph = std::move(outputGraph);
    }
    else
    {
      auto native = CreateVulkanOwnedImage({}, foundation->Device().PhysicalDevice(),
                                           foundation->Device().Get(),
                                           {context, format, {Width, Height}, usage});
      ASSERT_TRUE(native.image);
      std::vector<std::unique_ptr<VulkanOffscreenTarget>> targets;
      targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
          std::move(native.image), foundation->Commands(), foundation->Completion(), context));
      {
        auto spare = CreateVulkanOwnedImage({}, foundation->Device().PhysicalDevice(),
                                            foundation->Device().Get(),
                                            {context, format, {Width, Height}, usage});
        ASSERT_TRUE(spare.image);
        targets.emplace_back(std::make_unique<VulkanOffscreenTarget>(
            std::move(spare.image), foundation->Commands(), foundation->Completion(), context));
      }
      ordinaryPool = std::make_unique<VulkanOutputTargetPool>(
          std::move(targets), foundation->Completion(), context, VkExtent2D{Width, Height}, format, 1);
    }
    auto& pool = linear ? linearGraph->Targets() : *ordinaryPool;
    VulkanOutputTargetLease output;
    ASSERT_EQ(pool.Acquire(output), VulkanOutputTargetPoolStatus::ACQUIRED);
    const auto image = output.View().image;
    auto color = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || linearHdr
                     ? PqRequest(sourceWidth, sourceHeight) : SdrRequest(sourceWidth, sourceHeight);
    if (dynamicHdr)
    {
      ResolveJoinedHdrSource(color, hdrClass, sourceWidth, sourceHeight);
      ASSERT_FALSE(HasFailure());
    }
    else if (hdr10)
    {
      const VideoSourceColorEncoding encoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
          AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
      color.source = BuildUnknownVideoSourceColorState(sourceWidth, sourceHeight, sourceWidth,
          sourceHeight, AV_PIX_FMT_YUV420P10LE, encoding);
      color.source.classification = VideoSourceClassification::HDR10;
      color.desiredOutput.renderTarget.minimumLuminanceNits = 1e-6F;
      color.outputEnvironment->guiReferenceWhiteNits = 219.7096F;
      color.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
      color.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
      color.processing.colorMap.toneMapParameter = 1.0;
      color.outputProcessingIntent.reset();
    }
    if (directRoute)
    {
      color.execution = ColorExecutionDisposition::DIRECT;
      color.processing.path = ProcessingPath::DIRECT;
    }
    VideoPicture picture;
    picture.identity = color.identity;
    picture.sourceColorState = color.source;
    picture.pixelFormat = hdr10 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    picture.iWidth = sourceWidth;
    picture.iHeight = sourceHeight;
    const auto ticket = ProducerTicket(color, context);
    ASSERT_TRUE(ticket.IsValid());
    QualifiedVideoExecutionContributors contributors;
    contributors.presentationWorkTicket = ticket;
    // FEL: the decoded EL is the picture's own exact enhancement contributor, imported by the
    // same software importer's secondary contributor path playback uses.
    ILibplaceboFrameImporter* const secondaryImporter = fel ? &importer : nullptr;
    if (fel)
    {
      picture.sourceContributorIdentity = {color.identity.sequence,
                                           color.identity.timelineGeneration};
      OwnedSecondaryVideoContributorFrame decodedEnhancement{av_frame_alloc()};
      ASSERT_NE(decodedEnhancement, nullptr);
      decodedEnhancement->format = AV_PIX_FMT_YUV420P10LE;
      decodedEnhancement->width = static_cast<int>(sourceWidth);
      decodedEnhancement->height = static_cast<int>(sourceHeight);
      ASSERT_EQ(av_frame_get_buffer(decodedEnhancement.get(), 32), 0);
      for (int plane = 0; plane < 3; ++plane)
      {
        const int rows = plane == 0 ? static_cast<int>(sourceHeight)
                                    : static_cast<int>(sourceHeight) / 2;
        for (int row = 0; row < rows; ++row)
        {
          auto* const line = reinterpret_cast<uint16_t*>(decodedEnhancement->data[plane] +
                                                         row * decodedEnhancement->linesize[plane]);
          std::fill(line, line + decodedEnhancement->linesize[plane] / 2, uint16_t{512});
        }
      }
      auto enhancement = SecondaryVideoContributorFrame::Create(
          picture.sourceContributorIdentity, std::move(decodedEnhancement), {}, color.source, 3);
      ASSERT_TRUE(enhancement.IsCreated());
      picture.enhancementContributor =
          std::make_shared<SecondaryVideoContributorFrame>(std::move(*enhancement.contributor));
      contributors.primary = picture.sourceContributorIdentity;
      contributors.enhancement = EnhancedVideoContributorExecutionFacts{
          picture.enhancementContributor->GetIdentity(),
          picture.enhancementContributor->GetFacts().decoderEpoch, 0.0, 0.0,
          picture.enhancementContributor->GetColorState()};
    }
    DirectVideoExecutionAuthorization direct;
    if (directRoute)
    {
      direct.identity = color.identity;
      direct.handle = color.handle;
      direct.source = color.source;
      direct.processing = color.processing;
      direct.desiredOutput = color.desiredOutput;
      direct.disposition = color.disposition;
      direct.execution = color.execution;
      direct.safeFallbackExecution = color.safeFallbackExecution;
      direct.reason = color.reason;
      direct.rendererGeneration = color.rendererGeneration;
      direct.rendererExecutionGeneration = color.rendererExecutionGeneration;
      direct.displayGeneration = color.displayGeneration;
      direct.settingsGeneration = color.settingsGeneration;
      direct.scanMode = color.scanMode;
      direct.visibleCrop = color.visibleCrop;
      direct.displayPeakLuminanceNits = color.displayPeakLuminanceNits;
      direct.outputEnvironment = color.outputEnvironment;
      direct.fieldRequirement = color.fieldRequirement;
    }
    const auto execution = directRoute ? QualifiedVideoExecution::Direct(direct, contributors)
                                       : QualifiedVideoExecution::Process(color, contributors);
    ASSERT_TRUE(execution.IsGenerationQualified());
    ASSERT_EQ(execution.DirectAuthorization() != nullptr, directRoute);
    ASSERT_EQ(execution.resources.auxiliary.requirement == QualifiedVideoResourceRequirement::REQUIRED,
              fel);
    const RendererFieldRealizationIdentity field{RendererFieldSelection::FULL,
                                                  RendererFieldPass::FRAME};
    const bool pq = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || linearHdr;
    VulkanOutputTransformContract transform;
    transform.inputExecutionContext = context;
    transform.inputExtent = {Width, Height};
    transform.inputFormat = VulkanGuiWorkingTargetContract::FORMAT;
    transform.inputMode = pq ? VulkanCompositionWorkingMode::HDR_LINEAR_BT2020
                             : VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
    transform.inputReferenceWhiteIsSdr = true;
    transform.inputPremultipliedAlpha = true;
    transform.logicalComposition = VulkanLogicalCompositionContract{
        context, {Width, Height}, transform.inputFormat, transform.inputMode, true, true};
    transform.surfaceEncoding = pq ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR;
    transform.primaries = pq ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709;
    transform.transfer = pq ? OutputColorTransfer::PQ : OutputColorTransfer::SDR;
    transform.range = OutputColorRange::FULL;
    transform.channelDepth = pq ? 10 : linear ? 16 : 8;
    if (linear)
      transform.sdrPixelTransfer = VulkanSdrPixelTransfer::LINEAR;
    transform.encoding = color.desiredOutput.encoding;
    transform.outputWidth = Width;
    transform.outputHeight = Height;
    transform.minimumLuminanceNits = color.desiredOutput.renderTarget.minimumLuminanceNits;
    transform.peakLuminanceNits = color.desiredOutput.renderTarget.peakLuminanceNits;
    transform.luminanceSource = color.desiredOutput.renderTarget.luminanceSource;
    transform.sdrReferenceWhiteNits = *color.outputEnvironment->guiReferenceWhiteNits;
    transform.videoProvenance = VideoOutputContractGenerations{
        ticket.rendererPolicyGeneration, ticket.displayPolicyGeneration,
        ticket.settingsPolicyGeneration, 1, 1, 0, 1, context.contextGeneration, 1, 0};
    if (hdr10)
    {
      // Reproduce the native runtime's actual source-independent PQ transform,
      // not a hand-built transform with synthetic per-video provenance.
      const OutputPolicyGenerationIdentity policy{ticket.outputPolicyAuthorityIdentity,
                                                   ticket.outputPolicyGeneration};
      const VulkanRuntimePqOutputContract nativeContract{
          {policy, OutputColorTransfer::PQ, OutputColorPrimaries::BT2020, std::nullopt},
          {ticket.runtimeOwnerIdentity},
          {context, {Width, Height}, {VulkanCompositionWorkingMode::HDR_LINEAR_BT2020, policy}, 1},
          format, OutputColorRange::FULL, linearHdr ? uint8_t{16} : uint8_t{10},
          HdrLinearWorkingScale::NITS_PER_UNIT, 19,
          linearHdr ? VulkanHdrPixelTransfer::LINEAR : VulkanHdrPixelTransfer::PQ};
      const auto resolved = ResolveVulkanGuiOnlyPqOutputTransformContract(
          nativeContract, *color.outputEnvironment);
      ASSERT_TRUE(resolved.IsValid());
      transform = *resolved.contract;
      EXPECT_EQ(transform.nativePqPolicy, std::optional{policy});
      EXPECT_FALSE(transform.videoProvenance);
      EXPECT_FALSE(transform.minimumLuminanceNits);
      EXPECT_FALSE(transform.peakLuminanceNits);
      EXPECT_EQ(transform.IsLinearHdr(), linearHdr);
      EXPECT_TRUE(transform.MatchesHdrOutputFormat(format));
    }
    ASSERT_TRUE(transform.IsValid());
    constexpr uint64_t transformGeneration = 19;
    constexpr uint64_t realizationGeneration = 23;
    VulkanJoinedProducerDestination destination{gui->Targets(), *guiLease, &output, ticket,
        *content, output.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
        {transform, transformGeneration, realizationGeneration}};
    const auto markerBefore = foundation->Completion().LastAllocatedValue();
    picture.videoBuffer = &buffer;
    if (hdr10)
    {
      const PresentationTargetUseCorrelation exactTarget{
          {ticket.presentationTargetGeneration}, ticket.presentationTargetIdentity};
      const auto rejectBeforeIssue = [&]() {
        const auto rejected = producer.ExecuteProduction(picture, execution, field, color, importer,
            sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
        EXPECT_EQ(rejected.status, LibplaceboOperationStatus::UNSUPPORTED);
        EXPECT_TRUE(output.IsValid());
        EXPECT_TRUE(guiLease->IsValid());
        EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore);
      };
      rejectBeforeIssue(); // no active target witness
      destination.activeTarget = exactTarget;
      ++destination.activeTarget->targetGeneration.value;
      rejectBeforeIssue();
      destination.activeTarget = exactTarget;
      ++destination.binding.transform.nativePqPolicy->generation;
      rejectBeforeIssue();
      destination.binding.transform = transform;
    }
    if (partial)
    {
      destination.videoRectangle = TargetPixelBounds{16, 30, Width + 1, Height - 30};
      const auto bad = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
      EXPECT_EQ(bad.status, LibplaceboOperationStatus::UNSUPPORTED);
      EXPECT_TRUE(guiLease->IsValid());
      EXPECT_TRUE(output.IsValid());
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore);
      destination.videoRectangle = TargetPixelBounds{16, 30, Width - 16, Height - 30};
    }
    ++destination.ticket.identity.value;
    const auto rejected = producer.ExecuteProduction(picture, execution, field, color, importer,
        sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
    EXPECT_EQ(rejected.status, LibplaceboOperationStatus::UNSUPPORTED);
    EXPECT_TRUE(guiLease->IsValid());
    EXPECT_TRUE(output.IsValid());
    EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore);
    destination.ticket = ticket;
    ++destination.binding.transform.outputWidth;
    const auto wrongTransform = producer.ExecuteProduction(picture, execution, field, color,
        importer, sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
    EXPECT_EQ(wrongTransform.status, LibplaceboOperationStatus::UNSUPPORTED);
    EXPECT_TRUE(guiLease->IsValid());
    EXPECT_TRUE(output.IsValid());
    EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore);
    destination.binding.transform = transform;
    if (linear)
    {
      destination.binding.transform.sdrPixelTransfer = VulkanSdrPixelTransfer::BT1886;
      destination.binding.transform.channelDepth = 8;
      const auto beforeReads = buffer.PlaneReads();
      const auto wrongTransfer = producer.ExecuteProduction(picture, execution, field, color,
          importer, sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
      EXPECT_EQ(wrongTransfer.status, LibplaceboOperationStatus::UNSUPPORTED);
      EXPECT_EQ(buffer.PlaneReads(), beforeReads);
      EXPECT_TRUE(guiLease->IsValid());
      EXPECT_TRUE(output.IsValid());
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore);
      destination.binding.transform = transform;
    }
    const auto rendered = producer.ExecuteProduction(picture, execution, field, color, importer,
        sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &destination);
    // The importer retains its own source ownership if accepted; remove the fixture's alias.
    picture.videoBuffer = nullptr;
    ASSERT_EQ(rendered.status, LibplaceboOperationStatus::SUCCESS)
        << (rendered.rejectionPredicate.empty() ? std::string_view{"no predicate"} : rendered.rejectionPredicate);
    ASSERT_EQ(rendered.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
    ASSERT_TRUE(rendered.work.IsValid());
    ASSERT_TRUE(rendered.completion);
    EXPECT_EQ(g_processedAllocationAttempts, 0U);
    EXPECT_EQ(rendered.joinedPqDomainBounded, pq);
    if (dynamicHdr)
    {
      ++dynamicHdrWrites;
      if (linearHdr)
        ++dynamicLinearHdrWrites;
      else
        ++dynamicPackedPqWrites;
      if (partial)
        ++dynamicPartialWrites;
      if (fel)
        ++felJoinedWrites;
      dynamicClassesWritten.insert(hdrClass);
    }
    else if (linearHdr)
      ++linearHdrWrites;
    else if (hdr10)
      ++hdr10Writes;
    if (partial && !pq)
      ++partialWrites;
    if (scaled)
    {
      EXPECT_FALSE(rendered.reconstructionGain.IsValid());
      if (!pq)
        ++scaledWrites;
    }
    EXPECT_EQ(foundation->Completion().LastAllocatedValue(), markerBefore + 1);
    EXPECT_EQ(producer.Target(), nullptr);
    EXPECT_FALSE(producer.Publication().Current());
    EXPECT_FALSE(producer.TakeJoinedCompletion(ticket, output.Handle()));
    const GuiCompositionColorDomain domain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
        GuiColorTransfer::LINEAR, GuiColorDomainQualification::QUALIFIED};
    auto completion = producer.Reconcile(picture.identity,
        VideoSourceLifetimeIdentity::FromPicture(picture.identity), domain);
    for (uint32_t poll = 0; poll < maxPolls &&
         completion.status == RendererCompletionReconcileStatus::PENDING; ++poll)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      completion = producer.Reconcile(picture.identity,
          VideoSourceLifetimeIdentity::FromPicture(picture.identity), domain);
    }
    ASSERT_EQ(completion.status, RendererCompletionReconcileStatus::SUCCESS);
    auto stale = ticket;
    ++stale.identity.value;
    EXPECT_FALSE(producer.TakeJoinedCompletion(stale, output.Handle()));
    auto receipt = producer.TakeJoinedCompletion(ticket, output.Handle());
    ASSERT_TRUE(receipt);
    EXPECT_EQ(receipt->work, rendered.work);
    EXPECT_EQ(receipt->guiContent, *content);
    EXPECT_EQ(receipt->outputHandle, output.Handle());
    EXPECT_TRUE(receipt->completion.IsValid());
    EXPECT_FALSE(producer.TakeJoinedCompletion(ticket, output.Handle()));
    EXPECT_FALSE(producer.Publication().Current());
    ASSERT_EQ(output.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
    EXPECT_FALSE(producer.ObserveRetiredJoinedOutput(ticket, pool));
    EXPECT_EQ(output.View().image, image);
    EXPECT_TRUE(output.HasCompletedLibplaceboWrite(receipt->completion));
    auto wrongCompletion = receipt->completion;
    ++wrongCompletion.timelineValue;
    EXPECT_FALSE(output.HasCompletedLibplaceboWrite(wrongCompletion));
    EXPECT_EQ(receipt->format, format);
    EXPECT_EQ(receipt->encoding, color.desiredOutput.encoding);
    EXPECT_TRUE(receipt->signalEnvelope.IsAssociatedWith(output.Handle().targetGeneration));
    EXPECT_EQ(receipt->binding.outputTransformGeneration, transformGeneration);
    EXPECT_EQ(receipt->binding.realizationGeneration, realizationGeneration);
    EXPECT_TRUE(SameOutputTransform(receipt->binding.transform, transform));
    EXPECT_FALSE(MakeCompletedJoinedOutput(*receipt, output, transform,
                                           transformGeneration + 1, realizationGeneration));
    EXPECT_FALSE(MakeCompletedJoinedOutput(*receipt, output, transform,
                                           transformGeneration, realizationGeneration + 1));
    auto changed = transform;
    changed.sdrReferenceWhiteNits += 1.0F;
    EXPECT_FALSE(MakeCompletedJoinedOutput(*receipt, output, changed,
                                           transformGeneration, realizationGeneration));
    auto badReceipt = *receipt;
    badReceipt.completion = wrongCompletion;
    EXPECT_FALSE(MakeCompletedJoinedOutput(badReceipt, output, transform,
                                           transformGeneration, realizationGeneration));
    EXPECT_TRUE(output.IsValid());
    if (pq)
    {
      auto unknown = *receipt;
      unknown.signalEnvelope = LinearSignalEnvelope::Unknown(
          receipt->signalEnvelope.domain, output.Handle().targetGeneration);
      EXPECT_FALSE(MakeCompletedJoinedOutput(unknown, output, transform,
                                             transformGeneration, realizationGeneration));
      EXPECT_TRUE(output.IsValid());
    }
    // A PQ product must now carry explicit post-blend bounds. Merely rendering
    // or allocating packed storage is not an accepted qualification outcome.
    const auto pqQualification = QualifyVulkanPqInputEnvelope(transform,
        receipt->signalEnvelope, output.Handle().targetGeneration,
        output.Handle().targetGeneration);
    const bool pqQualified = !pq || pqQualification.IsValid();
    ASSERT_TRUE(pqQualified) << "format=" << format << " linearHdr=" << linearHdr
                             << " status=" << static_cast<int>(pqQualification.status);
    if (pq)
    {
      EXPECT_EQ(receipt->signalEnvelope.provenance, LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED);
    }

    {
      static_cast<void>(gui->Targets().Poll());
      auto nextGui = gui->Frame().AcquireCurrentLease();
      ASSERT_TRUE(nextGui);
      const auto nextContent = gui->Targets().CurrentContentIdentity();
      ASSERT_TRUE(nextContent);
      VulkanOutputTargetLease spare;
      ASSERT_EQ(pool.Acquire(spare), VulkanOutputTargetPoolStatus::ACQUIRED);
      VulkanJoinedProducerDestination premature{gui->Targets(), *nextGui, &spare, ticket,
          *nextContent, spare.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          {transform, transformGeneration, realizationGeneration}, receipt->outputHandle};
      premature.videoRectangle = destination.videoRectangle;
      premature.activeTarget = destination.activeTarget;
      const auto before = foundation->Completion().LastAllocatedValue();
      picture.videoBuffer = &buffer;
      const auto refused = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &premature);
      picture.videoBuffer = nullptr;
      EXPECT_EQ(refused.status, LibplaceboOperationStatus::STALE_RESOURCE);
      EXPECT_EQ(refused.rejectionPredicate, "JOINED_RECOVERY_RETIREMENT_NOT_EXACT");
      EXPECT_TRUE(nextGui->IsValid());
      EXPECT_TRUE(spare.IsValid());
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), before);
      ASSERT_EQ(spare.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
      // Rejected before issue: explicitly return the unused GUI read lease.
      // Abandoning a live lease would contain the entire current GUI slot.
      ASSERT_EQ(gui->Targets().ReleaseUnconsumed(*nextGui), VulkanGuiTargetPoolStatus::ACQUIRED);
      EXPECT_FALSE(nextGui->IsValid());
      EXPECT_EQ(gui->Targets().CurrentContentIdentity(), nextContent);
    }
    auto completed = MakeCompletedJoinedOutput(*receipt, output, transform,
                                               transformGeneration, realizationGeneration);
    if (linear)
    {
      ASSERT_TRUE(completed);
      EXPECT_TRUE(completed->IsValid());
      EXPECT_EQ(completed->view.format, VK_FORMAT_R16G16B16A16_SFLOAT);
      EXPECT_EQ(completed->view.image, image);
      EXPECT_FALSE(output.IsValid());
      // The legacy conversion cannot authorize linear storage. An exact linear
      // realization can publish the product, but no WSI permission is granted.
      EXPECT_FALSE(VulkanRuntimeSdrOutputGraph::WrapFusedOutput(std::move(*completed), context));
      ASSERT_TRUE(completed->IsValid());
      ++linearPublicationRejections;
      publishLinear(*linearGraph, *completed, producer.Backend(),
                    directRoute && !scaled && !partial);
      ASSERT_FALSE(HasFailure());
    }
    else if (pqQualified)
    {
      ASSERT_TRUE(completed);
      EXPECT_FALSE(output.IsValid());
      EXPECT_TRUE(completed->IsValid());
      EXPECT_FALSE(completed->videoPublicationKey);
      EXPECT_TRUE(completed->joinedProducer);
      EXPECT_EQ(completed->view.image, image);
      ++completed->outputTransformGeneration;
      EXPECT_FALSE(completed->IsValid());
      --completed->outputTransformGeneration;
      EXPECT_TRUE(completed->IsValid());
      if (pq)
      {
        const OutputOwnerInstanceIdentity candidate{ticket.runtimeOwnerIdentity};
        EXPECT_FALSE(VulkanRuntimePqOutputGraph::WrapFusedOutput(
            std::move(*completed), context, {candidate.value + 1}, ticket.runtimeGeneration));
        EXPECT_TRUE(completed->IsValid());
        auto wrapped = VulkanRuntimePqOutputGraph::WrapFusedOutput(
            std::move(*completed), context, candidate, ticket.runtimeGeneration);
        ASSERT_TRUE(wrapped);
        EXPECT_TRUE(wrapped->joinedProducer);
        EXPECT_FALSE(wrapped->videoPublicationKey);
        VulkanCompletedPqOutputPublication publication;
        ASSERT_EQ(publication.TryPublish(*wrapped),
                  VulkanCompletedPqOutputPublication::PublishResult::PUBLISHED);
        auto published = publication.Take();
        ASSERT_TRUE(published);
        EXPECT_TRUE(published->ExactPresentationOutputIdentity());
        EXPECT_EQ(published->view.image, image);
        if (linearHdr)
        {
          EXPECT_EQ(published->view.format, VK_FORMAT_R16G16B16A16_SFLOAT);
        }
        if (dynamicHdr)
          ++dynamicHdrPublications;
        else if (linearHdr)
          ++linearHdrPublications;
        else if (hdr10)
          ++hdr10Publications;
        ASSERT_EQ(published->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      }
      else
      {
        auto wrapped = VulkanRuntimeSdrOutputGraph::WrapFusedOutput(std::move(*completed), context);
        ASSERT_TRUE(wrapped);
        EXPECT_TRUE(wrapped->joinedProducer);
        VulkanCompletedSdrOutputPublication publication;
        ASSERT_EQ(publication.TryPublish(*wrapped),
                  VulkanCompletedSdrOutputPublication::PublishResult::PUBLISHED);
        VulkanCompletedSdrOutputReadLease read;
        ASSERT_TRUE(publication.AcquireRead(read));
        EXPECT_EQ(read.View().image, image);
        read.Release();
        EXPECT_TRUE(publication.Retire());
      }
      ++publishedProducts;
    }
    else
    {
      EXPECT_FALSE(completed);
      EXPECT_TRUE(output.IsValid());
      ASSERT_EQ(output.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      ++unqualifiedPqProducts;
    }
    {
      EXPECT_EQ(producer.ObserveRetiredJoinedOutput(ticket, pool),
                std::optional{receipt->outputHandle});
      EXPECT_FALSE(producer.ObserveRetiredJoinedOutput(stale, pool));
      static_cast<void>(gui->Targets().Poll());
      auto recoveryGui = gui->Frame().AcquireCurrentLease();
      ASSERT_TRUE(recoveryGui);
      const auto recoveryContent = gui->Targets().CurrentContentIdentity();
      ASSERT_TRUE(recoveryContent);
      VulkanOutputTargetLease recovered;
      ASSERT_EQ(pool.Acquire(recovered), VulkanOutputTargetPoolStatus::ACQUIRED);
      ASSERT_EQ(recovered.View().image, image);
      ASSERT_NE(recovered.Handle(), receipt->outputHandle);
      VulkanJoinedProducerDestination recovery{gui->Targets(), *recoveryGui, &recovered, ticket,
          *recoveryContent, recovered.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          {transform, transformGeneration, realizationGeneration}};
      recovery.videoRectangle = destination.videoRectangle;
      recovery.activeTarget = destination.activeTarget;
      const auto marker = foundation->Completion().LastAllocatedValue();
      const auto planeReads = buffer.PlaneReads();
      ASSERT_GT(planeReads, 0U);
      picture.videoBuffer = &buffer;
      auto duplicate = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &recovery);
      EXPECT_EQ(duplicate.status, LibplaceboOperationStatus::STALE_RESOURCE);
      EXPECT_EQ(duplicate.rejectionPredicate, "JOINED_RECOVERY_REQUIRES_EXACT_RETIRED_OUTPUT");
      recovery.retiredOutput = receipt->outputHandle;
      ++recovery.retiredOutput->targetGeneration;
      auto wrong = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &recovery);
      EXPECT_EQ(wrong.status, LibplaceboOperationStatus::STALE_RESOURCE);
      EXPECT_EQ(wrong.rejectionPredicate, "JOINED_RECOVERY_RETIREMENT_NOT_EXACT");
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), marker);
      EXPECT_TRUE(recoveryGui->IsValid());
      EXPECT_TRUE(recovered.IsValid());
      recovery.retiredOutput = receipt->outputHandle;
      if (dynamicHdr && IsDolbyVisionJoinedClass(hdrClass))
      {
        // A different frame's RPU (here a changed per-frame maximum PQ and payload) can never be
        // rendered under this picture's retained ticket and slot.
        auto foreignMetadata = color;
        foreignMetadata.source.dolbyVisionLuminance.maximumPqY = 0.5F;
        foreignMetadata.source.dynamicMetadata.dolbyVisionRpu.payload.push_back(0x5a);
        const auto foreignExecution = QualifiedVideoExecution::Process(foreignMetadata, contributors);
        ASSERT_TRUE(foreignExecution.IsGenerationQualified());
        const auto metadataRejected = producer.ExecuteProduction(picture, foreignExecution, field,
            foreignMetadata, importer, sourceWidth, sourceHeight, 1, secondaryImporter, nullptr,
            &recovery);
        EXPECT_NE(metadataRejected.status, LibplaceboOperationStatus::SUCCESS)
            << metadataRejected.rejectionPredicate;
        EXPECT_EQ(foundation->Completion().LastAllocatedValue(), marker);
        EXPECT_EQ(buffer.PlaneReads(), planeReads);
        EXPECT_TRUE(recoveryGui->IsValid());
        EXPECT_TRUE(recovered.IsValid());
        ++dynamicMetadataRecoveryRejections;
      }
      if (fel)
      {
        // A foreign (re-decoded, other-epoch) EL is not the retained enhancement contributor.
        auto foreign = contributors;
        ++foreign.enhancement->decoderEpoch;
        const auto foreignExecution = QualifiedVideoExecution::Process(color, foreign);
        ASSERT_TRUE(foreignExecution.IsGenerationQualified());
        {
          const auto enhancementRejected = producer.ExecuteProduction(picture, foreignExecution,
              field, color, importer, sourceWidth, sourceHeight, 1, secondaryImporter, nullptr,
              &recovery);
          EXPECT_NE(enhancementRejected.status, LibplaceboOperationStatus::SUCCESS)
              << enhancementRejected.rejectionPredicate;
          EXPECT_EQ(foundation->Completion().LastAllocatedValue(), marker);
          EXPECT_TRUE(recoveryGui->IsValid());
          EXPECT_TRUE(recovered.IsValid());
        }
        ++felForeignEnhancementRejections;
      }
      const auto rerendered = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &recovery);
      picture.videoBuffer = nullptr;
      ASSERT_EQ(rerendered.status, LibplaceboOperationStatus::SUCCESS) << rerendered.rejectionPredicate;
      ASSERT_EQ(rerendered.renderedProduct, LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED);
      EXPECT_EQ(rerendered.joinedPqDomainBounded, pq);
      if (dynamicHdr)
      {
        ++dynamicHdrRecoveries;
        if (fel)
          ++felJoinedRecoveries;
      }
      else if (linearHdr)
        ++linearHdrRecoveries;
      else if (pq)
        ++pqRecoveries;
      if (partial && !pq)
        ++partialRecoveries;
      if (scaled)
      {
        EXPECT_FALSE(rerendered.reconstructionGain.IsValid());
        if (!pq)
          ++scaledRecoveries;
      }
      EXPECT_EQ(rerendered.work.slot, rendered.work.slot);
      EXPECT_EQ(rerendered.work.resource, rendered.work.resource);
      EXPECT_NE(rerendered.work.workGeneration, rendered.work.workGeneration);
      EXPECT_EQ(buffer.PlaneReads(), planeReads);
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), marker + 1);
      EXPECT_EQ(producer.Target(), nullptr);
      EXPECT_FALSE(producer.Publication().Current());
      auto done = producer.Reconcile(picture.identity,
          VideoSourceLifetimeIdentity::FromPicture(picture.identity), domain);
      for (uint32_t poll = 0; poll < maxPolls &&
           done.status == RendererCompletionReconcileStatus::PENDING; ++poll)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        done = producer.Reconcile(picture.identity,
            VideoSourceLifetimeIdentity::FromPicture(picture.identity), domain);
      }
      ASSERT_EQ(done.status, RendererCompletionReconcileStatus::SUCCESS);
      auto newReceipt = producer.TakeJoinedCompletion(ticket, recovered.Handle());
      ASSERT_TRUE(newReceipt);
      EXPECT_EQ(newReceipt->work, rerendered.work);
      ASSERT_EQ(recovered.Poll(), VulkanOutputTargetPoolStatus::COMPLETE);
      EXPECT_TRUE(recovered.HasCompletedLibplaceboWrite(newReceipt->completion));
      auto product = MakeCompletedJoinedOutput(*newReceipt, recovered, transform,
                                                transformGeneration, realizationGeneration);
      ASSERT_TRUE(product);
      EXPECT_TRUE(product->IsValid());
      EXPECT_EQ(product->view.image, image);
      if (linear)
      {
        EXPECT_FALSE(VulkanRuntimeSdrOutputGraph::WrapFusedOutput(std::move(*product), context));
        ASSERT_TRUE(product->IsValid());
        ++linearPublicationRejections;
        ++linearRecoveries;
        publishLinear(*linearGraph, *product, producer.Backend());
        ASSERT_FALSE(HasFailure());
      }
      else
        ASSERT_EQ(product->lease.RetireComplete(), VulkanOutputTargetPoolStatus::RETIRED);
      // The earlier retired handle is no longer the latest exact producer receipt.
      static_cast<void>(gui->Targets().Poll());
      auto replayGui = gui->Frame().AcquireCurrentLease();
      ASSERT_TRUE(replayGui);
      const auto replayContent = gui->Targets().CurrentContentIdentity();
      ASSERT_TRUE(replayContent);
      VulkanOutputTargetLease replayOutput;
      ASSERT_EQ(pool.Acquire(replayOutput), VulkanOutputTargetPoolStatus::ACQUIRED);
      VulkanJoinedProducerDestination replay{gui->Targets(), *replayGui, &replayOutput, ticket,
          *replayContent, replayOutput.Handle(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          {transform, transformGeneration, realizationGeneration}, receipt->outputHandle};
      replay.videoRectangle = destination.videoRectangle;
      replay.activeTarget = destination.activeTarget;
      picture.videoBuffer = &buffer;
      const auto staleRecovery = producer.ExecuteProduction(picture, execution, field, color, importer,
          sourceWidth, sourceHeight, 1, secondaryImporter, nullptr, &replay);
      picture.videoBuffer = nullptr;
      EXPECT_EQ(staleRecovery.status, LibplaceboOperationStatus::STALE_RESOURCE);
      EXPECT_EQ(staleRecovery.rejectionPredicate, "JOINED_RECOVERY_RETIREMENT_NOT_EXACT");
      EXPECT_EQ(foundation->Completion().LastAllocatedValue(), marker + 1);
      EXPECT_EQ(buffer.PlaneReads(), planeReads);
      ASSERT_EQ(replayOutput.ReleaseAcquired(), VulkanOutputTargetPoolStatus::RETIRED);
      ASSERT_EQ(gui->Targets().ReleaseUnconsumed(*replayGui), VulkanGuiTargetPoolStatus::ACQUIRED);
      EXPECT_FALSE(replayGui->IsValid());
      EXPECT_EQ(gui->Targets().CurrentContentIdentity(), replayContent);
      ASSERT_FALSE(HasFailure());
      ++sameTicketRecoveries;
      ++sameTicketImportReuses;
      if (directRoute)
        ++directRecoveries;
    }
    static_cast<void>(gui->Targets().Poll());
    ASSERT_EQ(producer.RetireRendererFrame(color.handle, RendererRetirementReason::SHUTDOWN),
              RendererRetirementNotificationStatus::ACCEPTED);
    ASSERT_EQ(producer.ReleaseRendererFrame(color.handle, importer, importer),
              RendererReleaseStatus::RELEASED);
    bool retired = pool.PrepareForLibplaceboRetirement();
    for (uint32_t poll = 0; poll < maxPolls && !retired; ++poll)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      retired = pool.PrepareForLibplaceboRetirement();
    }
    ASSERT_TRUE(retired);
    if (linearGraph)
    {
      EXPECT_FALSE(linearGraph->HasOutstandingOwnership());
    }
    linearGraph.reset();
    linearComposition.reset();
    gui.reset();
    for (uint32_t poll = 0; poll < maxPolls && foundation->Retirement().PendingCount(); ++poll)
    {
      foundation->Retirement().Poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(foundation->Retirement().PendingCount(), 0U);
    EXPECT_TRUE(producer.CanShutdownBackend());
    EXPECT_TRUE(foundation->IsQuiescent());
    ++producerWrites;
    if (linear)
    {
      ++linearWrites;
      if (directRoute)
        ++linearDirectWrites;
    }
    if (directRoute)
      ++directProducerWrites;
  }
  EXPECT_EQ(partialWrites, 1);
  EXPECT_EQ(partialRecoveries, 1);
  RecordProperty("g3_partial_fp16_producer_writes", partialWrites);
  RecordProperty("g3_partial_fp16_same_ticket_recoveries", partialRecoveries);
  EXPECT_EQ(scaledWrites, 1);
  EXPECT_EQ(scaledRecoveries, 1);
  RecordProperty("g3_scaled_fp16_producer_writes", scaledWrites);
  RecordProperty("g3_scaled_fp16_same_ticket_recoveries", scaledRecoveries);
  EXPECT_EQ(hdr10Writes, 2);
  EXPECT_EQ(hdr10Publications, 2);
  EXPECT_EQ(pqRecoveries, 3);
  RecordProperty("g3_hdr10_joined_writes", hdr10Writes);
  RecordProperty("g3_hdr10_joined_publications", hdr10Publications);
  RecordProperty("g3_pq_same_ticket_recoveries", pqRecoveries);
  EXPECT_EQ(linearHdrWrites, 2);
  EXPECT_EQ(linearHdrPublications, 2);
  EXPECT_EQ(linearHdrRecoveries, 2);
  RecordProperty("g3_linear_hdr_joined_writes", linearHdrWrites);
  RecordProperty("g3_linear_hdr_joined_publications", linearHdrPublications);
  RecordProperty("g3_linear_hdr_same_ticket_recoveries", linearHdrRecoveries);
  // F14 joined HDR coverage: HLG, DV P5, P8.1, P7 MEL and P7 FEL (both contributors), into
  // packed PQ and native linear FP16, full canvas and scaled partial canvas.
  EXPECT_EQ(dynamicHdrWrites, 9);
  EXPECT_EQ(dynamicLinearHdrWrites, 5);
  EXPECT_EQ(dynamicPackedPqWrites, 4);
  EXPECT_EQ(dynamicPartialWrites, 4);
  EXPECT_EQ(dynamicHdrPublications, 9);
  EXPECT_EQ(dynamicHdrRecoveries, 9);
  EXPECT_EQ(dynamicMetadataRecoveryRejections, 7);
  EXPECT_EQ(felJoinedWrites, 2);
  EXPECT_EQ(felJoinedRecoveries, 2);
  EXPECT_EQ(felForeignEnhancementRejections, 2);
  EXPECT_EQ(dynamicClassesWritten.size(), 5U);
  RecordProperty("f14_joined_dynamic_hdr_writes", dynamicHdrWrites);
  RecordProperty("f14_joined_dynamic_linear_fp16_writes", dynamicLinearHdrWrites);
  RecordProperty("f14_joined_dynamic_packed_pq_writes", dynamicPackedPqWrites);
  RecordProperty("f14_joined_dynamic_partial_writes", dynamicPartialWrites);
  RecordProperty("f14_joined_dynamic_publications", dynamicHdrPublications);
  RecordProperty("f14_joined_dynamic_same_ticket_recoveries", dynamicHdrRecoveries);
  RecordProperty("f14_joined_metadata_recovery_rejections", dynamicMetadataRecoveryRejections);
  RecordProperty("f14_joined_fel_writes", felJoinedWrites);
  RecordProperty("f14_joined_fel_recoveries", felJoinedRecoveries);
  RecordProperty("f14_joined_fel_foreign_enhancement_rejections", felForeignEnhancementRejections);
  EXPECT_EQ(producerWrites, 21);
  EXPECT_EQ(directProducerWrites, 4);
  EXPECT_EQ(directRecoveries, 4);
  EXPECT_EQ(linearWrites, 4);
  EXPECT_EQ(linearDirectWrites, 3);
  EXPECT_EQ(linearRecoveries, 4);
  EXPECT_EQ(linearPublicationRejections, 8);
  RecordProperty("g3_linear_producer_writes", linearWrites);
  RecordProperty("g3_linear_direct_writes", linearDirectWrites);
  RecordProperty("g3_linear_recoveries", linearRecoveries);
  RecordProperty("g3_linear_legacy_publication_rejections", linearPublicationRejections);
  EXPECT_EQ(linearPublications, 8);
  EXPECT_EQ(linearMismatchedRealizationsRejected, 16);
  RecordProperty("g3_linear_exact_publications", linearPublications);
  RecordProperty("g3_linear_mismatched_realizations_rejected", linearMismatchedRealizationsRejected);
  RecordProperty("g3_joined_direct_producer_writes", directProducerWrites);
  RecordProperty("g3_joined_direct_recoveries", directRecoveries);
  EXPECT_EQ(sameTicketRecoveries, 21);
  EXPECT_EQ(sameTicketImportReuses, 21);
  EXPECT_EQ(g_processedAllocationAttempts, 0U);
  EXPECT_EQ(publishedProducts, 17);
  EXPECT_EQ(unqualifiedPqProducts, 0);
  RecordProperty("g3_joined_product_publications", publishedProducts);
  RecordProperty("g3_joined_pq_interval_rejections", unqualifiedPqProducts);
  RecordProperty("g3_joined_producer_writes", producerWrites);
  RecordProperty("g3_joined_same_ticket_recoveries", sameTicketRecoveries);
  RecordProperty("g3_joined_same_ticket_import_reuses", sameTicketImportReuses);
  RecordProperty("g3_joined_producer_processed_allocations", static_cast<int>(g_processedAllocationAttempts));
  foundation.reset();
}
