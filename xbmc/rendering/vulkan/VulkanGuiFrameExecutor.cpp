#include "VulkanGuiFrameExecutor.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanGuiResourceRetirement.h"
#include "utils/log.h"

#include <limits>
#include <new>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr VkDeviceSize INITIAL_GEOMETRY_ARENA_CAPACITY = 1024 * 1024;
constexpr VkDeviceSize MAX_GEOMETRY_ARENA_CAPACITY = 16 * 1024 * 1024;
}

VulkanGuiFrameExecutor::VulkanGuiFrameExecutor(
    std::unique_ptr<VulkanOffscreenTarget> target, std::unique_ptr<VulkanGuiPipelineSet> pipelines,
    VkPhysicalDevice physicalDevice, VkDevice device, VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion, GraphicsExecutionContextIdentity identity,
    VulkanGuiGeometryNativeApi geometryApi, VulkanGuiOffscreenDrawNativeApi api,
    VulkanDeferredRetirement* retirement)
  : m_target(std::move(target)), m_pipelines(std::move(pipelines)), m_physicalDevice(physicalDevice),
    m_device(device), m_commandPool(&commandPool), m_completion(&completion), m_identity(identity),
    m_geometryApi(geometryApi), m_api(api), m_retirement(retirement)
{
  if (m_target && m_pipelines && m_pipelines->IsValid() && m_physicalDevice && m_device &&
      m_target->State() == VulkanOffscreenTargetState::READY &&
      m_target->ExecutionContext() == m_identity && m_pipelines->ExecutionContext() == m_identity &&
      m_completion->ExecutionContext() == m_identity && m_target->Image() &&
      (m_target->Image()->Layout() == VK_IMAGE_LAYOUT_UNDEFINED ||
       m_target->Image()->Layout() == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
       m_target->Image()->Layout() == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) &&
      VulkanGuiWorkingTargetContract::Matches(*m_target))
    m_state = VulkanGuiFrameExecutorState::READY;
}

VulkanGuiFrameExecutor::~VulkanGuiFrameExecutor()
{
  if (m_state != VulkanGuiFrameExecutorState::READY && m_state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
    Contain();
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::BeginFrame() noexcept
{
  return BeginFrame(false);
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::BeginInitialMaterializationFrame() noexcept
{
  return BeginFrame(true);
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::BeginFrame(bool allowEmpty) noexcept
{
  if (!m_target || !m_pipelines || !m_commandPool || !m_completion || !m_target->Image())
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  if (m_state != VulkanGuiFrameExecutorState::READY || m_target->State() != VulkanOffscreenTargetState::READY)
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (m_target->ExecutionContext() != m_identity || m_pipelines->ExecutionContext() != m_identity ||
      m_completion->ExecutionContext() != m_identity ||
      (m_target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    return VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN;
  if (!m_api.beginRendering || !m_api.endRendering)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin) !=
      VulkanCommandBeginStatus::SUCCESS)
    return VulkanGuiFrameStatus::COMMAND_BEGIN_FAILED;
  m_initialLayout = m_target->Image()->Layout();
  if (m_initialLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      !m_target->RecordLayoutBarrier(m_recording.commandBuffer, m_initialLayout,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    Contain();
    return VulkanGuiFrameStatus::LAYOUT_TRANSITION_FAILED;
  }

  VkRenderingAttachmentInfo attachment{};
  attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  attachment.imageView = m_target->Image()->View();
  attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  m_loadExisting = m_contentValid && m_initialLayout != VK_IMAGE_LAYOUT_UNDEFINED;
  attachment.loadOp = m_loadExisting ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.clearValue.color = VulkanGuiWorkingTargetContract::CLEAR;
  VkRenderingInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  rendering.renderArea.extent = m_target->Image()->Extent();
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  m_api.beginRendering(m_recording.commandBuffer, &rendering);
  m_leases.clear();
  m_geometryDrawCount = 0;
  m_allowEmptyFrame = allowEmpty;
  for (auto& arena : m_geometryArenas)
    arena->CancelUnsubmitted();
  m_state = VulkanGuiFrameExecutorState::RECORDING;
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTextureBindingLease lease) noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_target || !m_pipelines || !lease.IsValid())
    return VulkanGuiFrameStatus::INVALID_STATE;
  if (lease.ExecutionContext() != m_identity)
    return VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN;
  if (request.blendPolicy == GUITextureBlendPolicy::HDR_SOURCE_OVER)
    return VulkanGuiFrameStatus::UNSUPPORTED_BLEND_POLICY;

  VulkanGuiGeometryRequest geometryRequest{m_identity};
  for (std::size_t i = 0; i < request.vertices.size(); ++i)
    geometryRequest.vertices[i] = {request.vertices[i].x, request.vertices[i].y,
                                   request.vertices[i].u, request.vertices[i].v};
  VulkanGuiGeometryAllocation geometry;
  const auto allocation = ReserveGeometry(geometryRequest, geometry);
  if (allocation != VulkanGuiGeometryArenaStatus::SUCCESS)
    return allocation == VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED
               ? VulkanGuiFrameStatus::GEOMETRY_CAPACITY_EXHAUSTED
               : VulkanGuiFrameStatus::DRAW_FAILED;
  const auto status = RecordVulkanGuiDraw(m_recording.commandBuffer,
                                          m_target->Image()->Extent(), request, lease, *m_pipelines,
                                          geometry, m_api);
  if (status != VulkanGuiDrawRecordStatus::SUCCESS)
    return status == VulkanGuiDrawRecordStatus::GEOMETRY_CREATION_FAILED
                      ? VulkanGuiFrameStatus::DRAW_FAILED
                      : status == VulkanGuiDrawRecordStatus::EMPTY_CLIP ? VulkanGuiFrameStatus::DRAW_FAILED
                                                                        : VulkanGuiFrameStatus::INVALID_EXECUTOR;
  ++m_geometryDrawCount;
  m_leases.push_back(std::move(lease));
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::EndFrame(VulkanGuiFrameTransaction& transaction) noexcept
{
  transaction = {};
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_target)
    return VulkanGuiFrameStatus::INVALID_STATE;
  const bool allowEmpty = m_allowEmptyFrame;
  m_allowEmptyFrame = false;
  if (m_abortEmptyFrame && !allowEmpty && m_geometryDrawCount == 0)
  {
    if (!CancelFrame())
      return VulkanGuiFrameStatus::COMMAND_END_FAILED;
    return VulkanGuiFrameStatus::NO_WORK;
  }
  if (!m_api.endRendering)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  m_api.endRendering(m_recording.commandBuffer);
  if (!m_target->RecordLayoutBarrier(m_recording.commandBuffer,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    Contain();
    return VulkanGuiFrameStatus::LAYOUT_TRANSITION_FAILED;
  }
  if (m_commandPool->End(m_recording, m_identity) != VulkanCommandEndStatus::SUCCESS)
    return VulkanGuiFrameStatus::COMMAND_END_FAILED;
  VulkanCompletionToken completionToken;
  if (m_commandPool->Submit(m_recording, m_identity, *m_completion, completionToken) !=
      VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain();
    return VulkanGuiFrameStatus::SUBMISSION_FAILED;
  }
  m_pending = {m_recording, m_identity, m_target->ImageGeneration(), m_initialLayout, ++m_sequence,
               completionToken};
  for (auto& arena : m_geometryArenas)
    arena->CommitSubmission(completionToken);
  transaction = m_pending;
  m_state = VulkanGuiFrameExecutorState::FRAME_PENDING;
  return VulkanGuiFrameStatus::SUCCESS;
}

bool VulkanGuiFrameExecutor::CancelFrame() noexcept
{
  if (m_state == VulkanGuiFrameExecutorState::READY)
    return true;
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_recording.IsValid() ||
      !m_commandPool ||
      m_commandPool->Abort(m_recording, m_identity) != VulkanCommandAbortStatus::SUCCESS)
    return false;

  m_recording = {};
  m_allowEmptyFrame = false;
  m_initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  m_leases.clear();
  for (auto& arena : m_geometryArenas)
    arena->CancelUnsubmitted();
  m_geometryDrawCount = 0;
  m_pending = {};
  m_contentValid = false;
  m_state = VulkanGuiFrameExecutorState::READY;
  return true;
}

std::unique_ptr<VulkanOffscreenTarget> VulkanGuiFrameExecutor::TakeReadyTarget() noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::READY || !m_target)
    return nullptr;
  auto target = std::move(m_target);
  m_state = VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE;
  return target;
}

VulkanGuiOffscreenPollStatus VulkanGuiFrameExecutor::Poll(
    const VulkanGuiFrameTransaction& transaction) noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::FRAME_PENDING || transaction.sequence != m_pending.sequence ||
      transaction.targetGeneration != m_pending.targetGeneration ||
      transaction.executionContext != m_pending.executionContext ||
      transaction.recording.commandBuffer != m_pending.recording.commandBuffer)
    return VulkanGuiOffscreenPollStatus::INVALID_TRANSACTION;
  const auto status = m_commandPool->Poll(m_pending.recording, m_identity);
  if (status == VulkanCommandPollStatus::PENDING)
    return VulkanGuiOffscreenPollStatus::PENDING;
  if (status == VulkanCommandPollStatus::COMPLETE)
  {
    if (!m_target || !m_target->CommitRecordedLayout(m_pending.initialLayout,
                                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    {
      Contain();
      return VulkanGuiOffscreenPollStatus::CONTAINED;
    }
    m_leases.clear();
    for (auto& arena : m_geometryArenas)
    {
      if (arena->HasFrameAllocations() && !arena->Complete(m_pending.completionToken))
      {
        Contain();
        return VulkanGuiOffscreenPollStatus::CONTAINED;
      }
    }
    if (m_geometryArenas.size() > 1)
    {
      auto newest = std::move(m_geometryArenas.back());
      m_geometryArenas.clear();
      m_geometryArenas.emplace_back(std::move(newest));
    }
    m_geometryDrawCount = 0;
    m_state = VulkanGuiFrameExecutorState::COMPLETED;
    return VulkanGuiOffscreenPollStatus::COMPLETE;
  }
  Contain();
  return VulkanGuiOffscreenPollStatus::CONTAINED;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiFrameExecutor::TakeCompletedTarget() noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::COMPLETED || !m_target || !m_target->Image() ||
      m_target->State() != VulkanOffscreenTargetState::READY || m_target->ExecutionContext() != m_identity ||
      m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    return std::nullopt;
  auto result = VulkanCompletedDrawTarget{std::move(m_target), m_identity, m_pending.targetGeneration, m_sequence};
  m_pending = {};
  m_state = VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE;
  return result;
}

bool VulkanGuiFrameExecutor::InstallTarget(std::unique_ptr<VulkanOffscreenTarget>& target,
                                            bool contentValid, uint64_t frameGeneration) noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE || m_target || !target ||
      !m_pipelines || !m_pipelines->IsValid() ||
      target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
      target->ExecutionContext() != m_identity ||
      (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      !VulkanGuiWorkingTargetContract::Matches(*target) ||
      target->Image()->Format() != m_pipelines->Opaque().ColorFormat())
    return false;
  m_target = std::move(target);
  m_target->SetCommandOrigin(m_commandOrigin);
  m_contentValid = contentValid;
  m_frameGeneration = frameGeneration;
  m_state = VulkanGuiFrameExecutorState::READY;
  return true;
}

void VulkanGuiFrameExecutor::Contain() noexcept
{
  if (m_state == VulkanGuiFrameExecutorState::CONTAINED)
    return;
  m_allowEmptyFrame = false;

  if (m_state == VulkanGuiFrameExecutorState::COMPLETED)
  {
    m_recording = {};
    m_target.reset();
    m_pipelines.reset();
    m_geometryArenas.clear();
    m_geometryDrawCount = 0;
    m_leases.clear();
    m_pending = {};
    m_state = VulkanGuiFrameExecutorState::CONTAINED;
    return;
  }

  if (m_state == VulkanGuiFrameExecutorState::RECORDING && m_recording.IsValid() && m_commandPool)
  {
    if (m_commandPool->Abort(m_recording, m_identity) == VulkanCommandAbortStatus::SUCCESS)
    {
      m_recording = {};
      m_target.reset();
      m_pipelines.reset();
      for (auto& arena : m_geometryArenas)
        arena->CancelUnsubmitted();
      m_geometryDrawCount = 0;
      m_leases.clear();
      m_state = VulkanGuiFrameExecutorState::CONTAINED;
      return;
    }
  }

  auto retirement = MakeVulkanGuiFrameRetirement(std::move(m_target), std::move(m_pipelines),
                                                 std::move(m_geometryArenas));
  bool retained = false;
  if (retirement && m_retirement)
  {
    if (m_pending.completionToken.IsValid())
      retained = m_retirement->Retire(m_pending.completionToken, std::move(retirement));
    else
      retained = m_retirement->RetainWithoutCompletion(std::move(retirement));
  }
  if (!retained && retirement)
    retirement->AbandonForDeviceTeardown();
  m_leases.clear();
  m_state = VulkanGuiFrameExecutorState::CONTAINED;
}

VulkanGuiGeometryArenaStatus VulkanGuiFrameExecutor::ReserveGeometry(
    const VulkanGuiGeometryRequest& request,
    VulkanGuiGeometryAllocation& allocation) noexcept
{
  if (m_geometryArenas.empty())
  {
    std::unique_ptr<VulkanGuiGeometryArena> arena;
    const auto status = VulkanGuiGeometryArena::Create(
        m_physicalDevice, m_device, m_identity, m_nextGeometryArenaGeneration,
        INITIAL_GEOMETRY_ARENA_CAPACITY, m_geometryApi, arena);
    if (status != VulkanGuiGeometryArenaStatus::SUCCESS)
      return status;
    ++m_nextGeometryArenaGeneration;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-GUI-GEOMETRY phase=ARENA_CREATE generation={} capacity={} bytes",
              arena->Generation(), arena->Capacity());
    try
    {
      m_geometryArenas.emplace_back(std::move(arena));
    }
    catch (...)
    {
      return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
    }
  }

  auto status = m_geometryArenas.back()->Reserve(request, allocation);
  if (status != VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED)
    return status;

  const auto currentCapacity = m_geometryArenas.back()->Capacity();
  if (currentCapacity >= MAX_GEOMETRY_ARENA_CAPACITY ||
      m_nextGeometryArenaGeneration == std::numeric_limits<uint64_t>::max())
    return VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED;
  const VkDeviceSize nextCapacity =
      std::min(MAX_GEOMETRY_ARENA_CAPACITY, currentCapacity * 2);
  std::unique_ptr<VulkanGuiGeometryArena> successor;
  status = VulkanGuiGeometryArena::Create(m_physicalDevice, m_device, m_identity,
                                          m_nextGeometryArenaGeneration, nextCapacity,
                                          m_geometryApi, successor);
  if (status != VulkanGuiGeometryArenaStatus::SUCCESS)
    return status;
  ++m_nextGeometryArenaGeneration;
  KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO,
            "VULKAN-GUI-GEOMETRY phase=ARENA_GROW oldGeneration={} newGeneration={} capacity={} bytes",
            m_geometryArenas.back()->Generation(), successor->Generation(), successor->Capacity());
  try
  {
    m_geometryArenas.emplace_back(std::move(successor));
  }
  catch (...)
  {
    return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
  }
  return m_geometryArenas.back()->Reserve(request, allocation);
}
} // namespace KODI::RENDERING::VULKAN
