#include "WinSystemWaylandVulkan.h"

#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputContractBuilder.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "rendering/vulkan/VulkanOutputTransformContract.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
const char* ToString(VulkanNativeRuntimeBuilderStatus status) noexcept
{
  switch (status)
  {
    case VulkanNativeRuntimeBuilderStatus::SUCCESS: return "success";
    case VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS: return "invalid_admission_facts";
    case VulkanNativeRuntimeBuilderStatus::FOUNDATION_FAILED: return "foundation_failed";
    case VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED: return "wayland_target_failed";
    case VulkanNativeRuntimeBuilderStatus::GUI_GRAPH_FAILED: return "gui_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::VIDEO_GRAPH_FAILED: return "video_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::COMPOSITION_GRAPH_FAILED: return "composition_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::OUTPUT_GRAPH_FAILED: return "output_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::PRESENTATION_GRAPH_FAILED: return "presentation_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED: return "bundle_failed";
  }
  return "unknown";
}

const char* ToString(VulkanOutputTransformResolveStatus status) noexcept
{
  switch (status)
  {
    case VulkanOutputTransformResolveStatus::VALID: return "VALID";
    case VulkanOutputTransformResolveStatus::INVALID_COMPOSITION_TARGET:
      return "INVALID_COMPOSITION_TARGET";
    case VulkanOutputTransformResolveStatus::INVALID_OUTPUT_CONTRACT:
      return "INVALID_OUTPUT_CONTRACT";
    case VulkanOutputTransformResolveStatus::INVALID_GENERATIONS: return "INVALID_GENERATIONS";
    case VulkanOutputTransformResolveStatus::EXECUTION_MISMATCH: return "EXECUTION_MISMATCH";
    case VulkanOutputTransformResolveStatus::EXTENT_MISMATCH: return "EXTENT_MISMATCH";
    case VulkanOutputTransformResolveStatus::WORKING_MODE_MISMATCH:
      return "WORKING_MODE_MISMATCH";
    case VulkanOutputTransformResolveStatus::REFERENCE_WHITE_UNQUALIFIED:
      return "REFERENCE_WHITE_UNQUALIFIED";
    case VulkanOutputTransformResolveStatus::UNSUPPORTED_OUTPUT_ENCODING:
      return "UNSUPPORTED_OUTPUT_ENCODING";
    case VulkanOutputTransformResolveStatus::UNSUPPORTED_TARGET_FORMAT:
      return "UNSUPPORTED_TARGET_FORMAT";
  }
  return "UNKNOWN";
}

const char* ToString(VulkanRuntimeSdrOutputGraphStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeSdrOutputGraphStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT: return "INVALID_INPUT";
    case VulkanRuntimeSdrOutputGraphStatus::PIPELINE_FAILED: return "PIPELINE_FAILED";
    case VulkanRuntimeSdrOutputGraphStatus::TARGET_FAILED: return "TARGET_FAILED";
  }
  return "UNKNOWN";
}

const char* ToString(VulkanRuntimePresentationGraphStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimePresentationGraphStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimePresentationGraphStatus::INVALID_INPUT: return "INVALID_INPUT";
  }
  return "UNKNOWN";
}

void LogOutputRealizationFailure(const VulkanRuntimeOutputRealizationResult& result)
{
  switch (result.status)
  {
    case VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED:
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN native output realization failed: stage=WAYLAND_TARGET status={}",
                VulkanRuntimeWaylandTargetStatusToString(result.waylandTargetStatus));
      break;
    case VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED:
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN native output realization failed: stage=OUTPUT_GRAPH status={}",
                ToString(result.outputGraphStatus));
      break;
    case VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED:
      CLog::Log(
          LOGERROR,
          "WAYLAND-VULKAN native output realization failed: stage=PRESENTATION_GRAPH status={}",
          ToString(result.presentationGraphStatus));
      break;
    default:
      CLog::Log(LOGERROR,
                "WAYLAND-VULKAN native output realization failed: stage=BUNDLE status={}",
                VulkanRuntimeOutputRealizationStatusToString(result.status));
      break;
  }
}

std::optional<VulkanNativeRuntimeAdmissionFacts> BuildNativeCoreAdmissionFacts(
    const WaylandNativeSurfaceSnapshot& snapshot,
    uint64_t guiTargetGeneration,
    uint64_t guiPoolGeneration,
    uint64_t compositionPoolGeneration)
{
  if (!snapshot.IsValid() || !snapshot.geometry.drawableGeneration)
    return std::nullopt;
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.instanceApi = SystemVulkanNativeApi();
  facts.foundation.deviceApi = SystemVulkanDeviceNativeApi();
  facts.foundation.expectedIdentity = snapshot.graphicsDeviceIdentity;
  facts.foundation.display = snapshot.display;
  facts.foundation.commandCapacity = 32;
  facts.surface = snapshot.surface;
  facts.surfaceIdentity = snapshot.surfaceIdentity;
  facts.drawableGeneration = *snapshot.geometry.drawableGeneration;
  facts.geometry = snapshot.geometry;
  facts.guiExtent = {static_cast<uint32_t>(snapshot.geometry.drawableExtent.Width()),
                     static_cast<uint32_t>(snapshot.geometry.drawableExtent.Height())};
  facts.guiTargetGeneration = guiTargetGeneration;
  facts.guiPoolGeneration = guiPoolGeneration;
  facts.compositionPoolGeneration = compositionPoolGeneration;
  return facts;
}
} // namespace

void CWinSystemWaylandVulkan::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland-vulkan");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandVulkan::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandVulkan>();
}

CWinSystemWaylandVulkan::~CWinSystemWaylandVulkan() noexcept
{
  if (m_runtime)
  {
    DetachRuntimeBundle();
    m_runtime.reset();
  }
}

bool CWinSystemWaylandVulkan::InitWindowSystem()
{
  return CWinSystemWayland::InitWindowSystem();
}

bool CWinSystemWaylandVulkan::InitRenderSystem()
{
  if (!m_runtime)
  {
    const auto snapshot = GetVulkanNativeSurfaceSnapshot();
    if (!snapshot)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: surface snapshot invalid");
      return false;
    }
    CLog::Log(LOGINFO, "WAYLAND-VULKAN core admission begin");
    if (snapshot->graphicsDeviceIdentity)
    {
      CLog::Log(LOGINFO, "WAYLAND-VULKAN expected physical identity: {} generation={}",
                FormatGraphicsPhysicalDeviceIdentity(*snapshot->graphicsDeviceIdentity),
                snapshot->graphicsDeviceGeneration);
    }
    else
    {
      CLog::Log(LOGINFO,
                "WAYLAND graphics-device feedback unavailable; Vulkan admission has no expected physical identity");
    }
    const auto facts = BuildNativeCoreAdmissionFacts(*snapshot, m_guiTargetGeneration,
                                                      m_guiPoolGeneration,
                                                      m_compositionPoolGeneration);
    if (!facts)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: invalid core facts");
      return false;
    }
    if (!AdmitNativeCore(*facts))
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed");
      return false;
    }
    CLog::Log(LOGINFO, "WAYLAND-VULKAN core admitted");

    const auto preparation = m_runtime->CompositionGraph()
                                 ? m_runtime->CompositionGraph()->ObserveTargetPreparation()
                                 : std::nullopt;
    const auto snapshots = GetVideoColorPolicyAuthority().GetPublished();
    const auto presentation = GetPresentationTargetAuthority().Snapshot();
    if (!preparation || !snapshots || !snapshots->HasValidGenerations() ||
        !snapshots->hasOutputEnvironment ||
        !snapshots->outputEnvironment.HasAuthoritativeGuiFacts() ||
        (!presentation.preparing && !presentation.active))
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN output preparation authority unavailable");
      return false;
    }

    const auto& environment = snapshots->outputEnvironment;
    if (!environment.range)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN output preparation has no authoritative range");
      return false;
    }

    using namespace KODI::VIDEO;
    const auto preparationPublication =
        VideoRenderTargetPreparationPublication{
            1,
            OutputPreparationAvailability::AVAILABLE,
            {},
            RenderFrameHandle::ReservedPresentation(),
            snapshots->renderer.generation,
            preparation->executionContext.contextGeneration,
            OutputEncoding::SDR_BT709,
            *environment.range,
            preparation->extent.width,
            preparation->extent.height,
            VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
            OutputPreparationSupport::UNSUPPORTED,
            true};
    const auto published = GetVideoOutputPreparationAuthority().PublishRenderTarget(
        preparationPublication);
    if (published.status != OutputPreparationPublicationStatus::PUBLISHED &&
        published.status != OutputPreparationPublicationStatus::UNCHANGED)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN C1 target preparation publication failed: {}",
                static_cast<int>(published.status));
      return false;
    }

    VideoOutputColorState desired;
    desired.encoding = OutputEncoding::SDR_BT709;
    desired.mode = VideoOutputMode::SDR;
    const OutputPresentationAuthorization authorization{
        OutputAuthorizationOwner::SYSTEM_NEUTRAL,
        {},
        RenderFrameHandle::ReservedPresentation(),
        snapshots->renderer.generation,
        snapshots->display.generation,
        snapshots->settings.generation,
        std::nullopt};
    const VideoOutputPolicyContract policy{
        desired,
        snapshots->renderer.generation,
        snapshots->display.generation,
        snapshots->settings.generation,
        snapshots->outputEnvironment,
        ColorExecutionDisposition::REJECT,
        SafeFallbackExecution::NONE};
    const auto prepared = GetVideoOutputPreparationAuthority().Prepare(
        authorization, desired, preparation->executionContext.contextGeneration,
        snapshots->outputEnvironment);
    if (!prepared.IsValid())
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN video output contract preparation failed: {}",
                static_cast<int>(prepared.status));
      return false;
    }
    const auto contracts = BuildVideoOutputContracts(policy, prepared.preparation);
    if (!contracts.IsValid())
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN video output contracts failed: {}",
                static_cast<int>(contracts.status));
      return false;
    }

    VulkanOutputTransformInput transformInput{
        preparation->target,
        preparation->executionContext,
        preparation->extent,
        preparation->format,
        preparation->view.layout,
        preparation->mode,
        true,
        true};
    const auto transform = ResolveVulkanOutputTransformContract(transformInput, contracts);
    if (!transform.IsValid())
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN output transform contract failed: {} ({})",
                ToString(transform.status), static_cast<int>(transform.status));
      return false;
    }
    const auto presentationGeneration = presentation.preparing
                                            ? presentation.preparing->generation.value
                                            : presentation.active->generation.value;
    VulkanRuntimeBundle::OutputRealizationInput outputInput;
    outputInput.contract = *transform.contract;
    outputInput.presentationGeneration = presentationGeneration;
    outputInput.presentationTargetIdentity = presentation.preparing
                                                ? presentation.preparing->identity
                                                : presentation.active->identity;
    const auto realization = RealizeNativeOutput(outputInput);
    if (!realization.Succeeded())
    {
      LogOutputRealizationFailure(realization);
      return false;
    }
    CLog::Log(LOGINFO, "WAYLAND-VULKAN output realized: READY");
    if (!AttachRuntimeBundle(*m_runtime))
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN runtime attachment failed");
      return false;
    }
  }
  if (!CRenderSystemVulkan::InitRenderSystem())
  {
    CLog::Log(LOGERROR, "WAYLAND-VULKAN render-system activation failed");
    return false;
  }
  CLog::Log(LOGINFO, "WAYLAND-VULKAN render-system active");
  return true;
}

bool CWinSystemWaylandVulkan::DestroyWindowSystem()
{
  if (m_runtime && !CRenderSystemVulkan::DestroyRenderSystem())
    return false;
  DetachRuntimeBundle();
  m_runtime.reset();
  return CWinSystemWayland::DestroyWindowSystem();
}

bool CWinSystemWaylandVulkan::AdmitNativeRuntime(
    const VulkanNativeRuntimeAdmissionFacts& facts, CRenderManager& renderManager) noexcept
{
  if (m_runtime || !GetVulkanNativeSurfaceSnapshot())
    return false;

  auto result = VulkanNativeRuntimeBuilder::Create(facts);
  if (!result.Succeeded() || !result.bundle)
  {
    if (result.status == VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED)
      CLog::Log(LOGERROR, "WAYLAND-VULKAN wayland target failed: {}",
                VulkanRuntimeWaylandTargetStatusToString(result.waylandTargetStatus));
    else
      CLog::Log(LOGERROR, "WAYLAND-VULKAN full admission failed: {}", ToString(result.status));
    return false;
  }

  auto runtime = std::move(result.bundle);
  if (!AttachRuntimeBundle(*runtime, renderManager))
    return false;

  m_runtime = std::move(runtime);
  return true;
}

bool CWinSystemWaylandVulkan::AdmitNativeCore(
    const VulkanNativeRuntimeAdmissionFacts& facts) noexcept
{
  if (m_runtime || !GetVulkanNativeSurfaceSnapshot())
    return false;
  auto result = VulkanNativeRuntimeBuilder::CreateCore(facts);
  if (!result.Succeeded() || !result.bundle)
  {
    if (result.status == VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED)
      CLog::Log(LOGERROR, "WAYLAND-VULKAN wayland target failed: {}",
                VulkanRuntimeWaylandTargetStatusToString(result.waylandTargetStatus));
    else
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: {}", ToString(result.status));
    return false;
  }
  auto runtime = std::move(result.bundle);
  m_runtime = std::move(runtime);
  return true;
}

VulkanRuntimeOutputRealizationResult CWinSystemWaylandVulkan::RealizeNativeOutput(
    const VulkanRuntimeBundle::OutputRealizationInput& input) noexcept
{
  if (!m_runtime)
    return {VulkanRuntimeOutputRealizationStatus::INVALID_STATE};
  return m_runtime->RealizeOutput(input);
}

bool CWinSystemWaylandVulkan::AdmitNativeVideo(
    const VulkanLibplaceboProducerBundleRequest& request, CRenderManager& renderManager) noexcept
{
  if (!m_runtime || !m_runtime->AttachVideoGraph(request))
    return false;
  m_runtime->PublishRendererContext(renderManager);
  return true;
}
} // namespace KODI::WINDOWING::WAYLAND
