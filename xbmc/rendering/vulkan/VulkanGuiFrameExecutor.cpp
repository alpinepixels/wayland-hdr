#include "VulkanGuiFrameExecutor.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiWorkingTargetContract.h"
#include "VulkanGuiResourceRetirement.h"
#include "utils/log.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
#include <limits>
#include <new>

namespace KODI::RENDERING::VULKAN
{
namespace
{
constexpr VkDeviceSize INITIAL_GEOMETRY_ARENA_CAPACITY = 1024 * 1024;
constexpr VkDeviceSize MAX_GEOMETRY_ARENA_CAPACITY = 16 * 1024 * 1024;

void RecordGuiExecutorReturn(uint64_t site, uint64_t status,
                             VulkanGuiFrameExecutorState before,
                             VulkanGuiFrameExecutorState after, uint64_t targetGeneration,
                             uint64_t sequence, uint64_t completionToken, uint64_t predicate,
                             uint64_t expected, uint64_t observed, uint64_t nextEdge,
                             uint16_t edgeAvailability, bool asynchronous) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  // Per-primitive geometry reservation and successful draw recording are normal hot-path
  // operations, not lifecycle transitions. Keep their failures, and keep the post-growth
  // reservation (site 906) because it follows a real arena ownership/capacity transition.
  if (status == static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS) && site == 205)
    return;
  if (status == static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS) && site == 902)
    return;
  if (edgeAvailability == 0 && !asynchronous && status != 0)
    edgeAvailability = 1; // This return cannot advance itself; owner re-entry/rebuild is required.
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::GUI_OUTPUT_LIFECYCLE,
      KODI::UTILS::FlightEvent::STATE,
      static_cast<uint16_t>(edgeAvailability | (asynchronous ? 4 : 0) |
                            (asynchronous && site == 401 ? 8 : 0)), 344,
      {KODI::UTILS::CurrentFlightDiagnosticOpportunityIdentity(), site, status,
       static_cast<uint64_t>(before), static_cast<uint64_t>(after), targetGeneration,
       sequence, completionToken, predicate, expected, observed, nextEdge});
}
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
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (!m_target || !m_pipelines || !m_commandPool || !m_completion || !m_target->Image())
  {
    RecordGuiExecutorReturn(100, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 100, 1,
                            0, 1, 0, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  if (m_state != VulkanGuiFrameExecutorState::READY || m_target->State() != VulkanOffscreenTargetState::READY)
  {
    RecordGuiExecutorReturn(101, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 101,
                            static_cast<uint64_t>(VulkanGuiFrameExecutorState::READY),
                            static_cast<uint64_t>(m_state), 2, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (m_target->ExecutionContext() != m_identity || m_pipelines->ExecutionContext() != m_identity ||
      m_completion->ExecutionContext() != m_identity ||
      (m_target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    RecordGuiExecutorReturn(102, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 102,
                            m_identity.contextGeneration, 0, 2, 0, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN;
  }
  if (!m_api.beginRendering || !m_api.endRendering)
  {
    RecordGuiExecutorReturn(103, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 103, 1,
                            static_cast<uint64_t>(m_api.beginRendering != nullptr) |
                                (static_cast<uint64_t>(m_api.endRendering != nullptr) << 1),
                            1, 0, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  if (m_commandPool->Begin(m_recording, m_identity, m_commandOrigin,
                           KODI::UTILS::FlightVulkanCommandStage::GUI_FRAME_TARGET) !=
      VulkanCommandBeginStatus::SUCCESS)
  {
    RecordGuiExecutorReturn(104, static_cast<uint64_t>(VulkanGuiFrameStatus::COMMAND_BEGIN_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 104,
                            static_cast<uint64_t>(VulkanCommandBeginStatus::SUCCESS),
                            static_cast<uint64_t>(m_recording.IsValid()), 3, 0, false);
    return VulkanGuiFrameStatus::COMMAND_BEGIN_FAILED;
  }
  m_initialLayout = m_target->Image()->Layout();
  if (m_initialLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
      !m_target->RecordLayoutBarrier(m_recording.commandBuffer, m_initialLayout,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL))
  {
    Contain();
    RecordGuiExecutorReturn(105, static_cast<uint64_t>(VulkanGuiFrameStatus::LAYOUT_TRANSITION_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 105,
                            static_cast<uint64_t>(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL),
                            static_cast<uint64_t>(m_target->Image()->Layout()), 4, 1, false);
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
  m_pendingDependencyLeases.clear();
  m_geometryDrawCount = 0;
  m_clearRecorded = false;
  m_guiOnlyClearPolicy = false;
  m_subtitleContentAttempted = false;
  m_subtitleContent.reset();
  m_allowEmptyFrame = allowEmpty;
  const auto navigation = KODI::UTILS::FlightGuiNavigationSnapshotTraceEnabled()
                              ? KODI::UTILS::CurrentFlightGuiNavigationProvenance()
                              : KODI::UTILS::FlightGuiNavigationProvenance{};
  m_navigationMutationIdentity = navigation.mutationIdentity;
  m_inputIdentity = navigation.inputIdentity;
  m_applicationIteration = navigation.mutationIdentity
                               ? navigation.applicationIteration
                               : KODI::UTILS::CurrentFlightApplicationIteration();
  m_navigationCoalescedFromMutationIdentity = navigation.coalescedFromMutationIdentity;
  m_navigationCoalescedMutationCount = navigation.coalescedMutationCount;
  m_navigationEventWatermark = navigation.navigationEventWatermark;
  m_watermarkInputIdentity = navigation.watermarkInputIdentity;
  m_watermarkApplicationIteration = navigation.watermarkApplicationIteration;
  for (auto& arena : m_geometryArenas)
    arena->CancelUnsubmitted();
  m_state = VulkanGuiFrameExecutorState::RECORDING;
  RecordGuiExecutorReturn(106, static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS), stateBefore,
                          m_state, targetGeneration, m_sequence, 0, 106,
                          static_cast<uint64_t>(VulkanGuiFrameExecutorState::READY),
                          static_cast<uint64_t>(m_state), 5, 2, false);
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordClear(
    uint32_t argb, bool guiOnlyClearPolicy) noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_target ||
      !m_recording.IsValid() || !m_target->Image() || !m_api.clearAttachments)
    return VulkanGuiFrameStatus::INVALID_STATE;

  const auto extent = m_target->Image()->Extent();
  if (extent.width == 0 || extent.height == 0)
    return VulkanGuiFrameStatus::INVALID_STATE;

  VkClearAttachment attachment{};
  attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  attachment.colorAttachment = 0;
  attachment.clearValue.color.float32[0] = static_cast<float>((argb >> 16) & 0xff) / 255.0F;
  attachment.clearValue.color.float32[1] = static_cast<float>((argb >> 8) & 0xff) / 255.0F;
  attachment.clearValue.color.float32[2] = static_cast<float>(argb & 0xff) / 255.0F;
  attachment.clearValue.color.float32[3] = static_cast<float>((argb >> 24) & 0xff) / 255.0F;
  VkClearRect rect{};
  rect.rect = {{0, 0}, extent};
  rect.baseArrayLayer = 0;
  rect.layerCount = 1;
  // Executed inside the existing dynamic-rendering transaction. This preserves
  // clear/draw ordering without discarding the existing GUI target ownership.
  m_api.clearAttachments(m_recording.commandBuffer, 1, &attachment, 1, &rect);
  m_clearRecorded = true;
  m_guiOnlyClearPolicy = guiOnlyClearPolicy;
  // Any later clear erases the previously recorded subtitle content.
  m_subtitleContentAttempted = false;
  m_subtitleContent.reset();
  return VulkanGuiFrameStatus::SUCCESS;
}

bool VulkanGuiFrameExecutor::RecordSubtitleContent(VulkanGuiSubtitleContentStamp stamp) noexcept
{
  if (m_state != VulkanGuiFrameExecutorState::RECORDING)
    return false;
  if (!m_clearRecorded || m_allowEmptyFrame || m_guiOnlyClearPolicy ||
      m_subtitleContentAttempted || !stamp.IsValid())
  {
    m_subtitleContentAttempted = true;
    m_subtitleContent.reset();
    return false;
  }
  m_subtitleContentAttempted = true;
  m_subtitleContent = stamp;
  return true;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTextureBindingLease lease) noexcept
{
  if (!lease.IsValid())
    return RecordDrawImpl(request, VK_NULL_HANDLE, {}, false);
  const auto status = RecordDrawImpl(request, lease.DescriptorSet(), lease.ExecutionContext(), true);
  if (status == VulkanGuiFrameStatus::SUCCESS)
    m_leases.push_back(std::move(lease));
  return status;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTexturePendingDependencyLease lease) noexcept
{
  if (!lease.IsValid())
    return RecordDrawImpl(request, VK_NULL_HANDLE, {}, false);
  const auto status = RecordDrawImpl(request, lease.DescriptorSet(), lease.ExecutionContext(), true);
  if (status == VulkanGuiFrameStatus::SUCCESS)
    m_pendingDependencyLeases.push_back(std::move(lease));
  return status;
}

template<typename Primary, typename Diffuse>
VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDiffuseDraw(const VulkanGuiDrawRequest& request,
                                                               Primary primary,
                                                               Diffuse diffuse) noexcept
{
  if (!request.hasDiffuse || !primary.IsValid() || !diffuse.IsValid())
    return RecordDrawImpl(request, VK_NULL_HANDLE, {}, false);
  const auto& diffuseContext = diffuse.ExecutionContext();
  const auto status = RecordDrawImpl(request, primary.DescriptorSet(), primary.ExecutionContext(),
                                     true, diffuse.DescriptorSet(), &diffuseContext);
  if (status == VulkanGuiFrameStatus::SUCCESS)
  {
    Retain(std::move(primary));
    Retain(std::move(diffuse));
  }
  return status;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTextureBindingLease primary,
    VulkanGuiTextureBindingLease diffuse) noexcept
{
  return RecordDiffuseDraw(request, std::move(primary), std::move(diffuse));
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTextureBindingLease primary,
    VulkanGuiTexturePendingDependencyLease diffuse) noexcept
{
  return RecordDiffuseDraw(request, std::move(primary), std::move(diffuse));
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTexturePendingDependencyLease primary,
    VulkanGuiTextureBindingLease diffuse) noexcept
{
  return RecordDiffuseDraw(request, std::move(primary), std::move(diffuse));
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDraw(
    const VulkanGuiDrawRequest& request, VulkanGuiTexturePendingDependencyLease primary,
    VulkanGuiTexturePendingDependencyLease diffuse) noexcept
{
  return RecordDiffuseDraw(request, std::move(primary), std::move(diffuse));
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::RecordDrawImpl(
    const VulkanGuiDrawRequest& request, VkDescriptorSet descriptorSet,
    const GraphicsExecutionContextIdentity& leaseContext, bool validLease,
    VkDescriptorSet diffuseDescriptorSet,
    const GraphicsExecutionContextIdentity* diffuseContext) noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_target || !m_pipelines || !validLease)
  {
    RecordGuiExecutorReturn(200, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 200,
                            static_cast<uint64_t>(VulkanGuiFrameExecutorState::RECORDING),
                            static_cast<uint64_t>(m_state), 5, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  if (leaseContext != m_identity || (diffuseContext && *diffuseContext != m_identity))
  {
    RecordGuiExecutorReturn(201, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 201,
                            m_identity.contextGeneration,
                            leaseContext.contextGeneration, 5, 0, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTION_DOMAIN;
  }
  VulkanGuiGeometryRequest geometryRequest{m_identity};
  geometryRequest.batchVertices = request.batchVertices;
  for (std::size_t i = 0; i < request.vertices.size(); ++i)
    geometryRequest.vertices[i] = {request.vertices[i].x,        request.vertices[i].y,
                                   request.vertices[i].u,        request.vertices[i].v,
                                   request.vertices[i].diffuseU, request.vertices[i].diffuseV};
  VulkanGuiGeometryAllocation geometry;
  const auto allocation = ReserveGeometry(geometryRequest, geometry);
  if (allocation != VulkanGuiGeometryArenaStatus::SUCCESS)
  {
    const auto result = allocation == VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED
                            ? VulkanGuiFrameStatus::GEOMETRY_CAPACITY_EXHAUSTED
                            : VulkanGuiFrameStatus::DRAW_FAILED;
    RecordGuiExecutorReturn(203, static_cast<uint64_t>(result), stateBefore, m_state,
                            targetGeneration, m_sequence, 0, 203,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS),
                            static_cast<uint64_t>(allocation), 5, 0, false);
    return result;
  }
  const auto status = RecordVulkanGuiDrawDescriptor(
      m_recording.commandBuffer, m_target->Image()->Extent(), request, descriptorSet, validLease,
      *m_pipelines, geometry, m_api, diffuseDescriptorSet);
  // A clip that covers no target pixel once rounded to the scissor grid (a label scrolled off
  // the edge, a sliver clip at the boundary) draws nothing, exactly as a GL scissor would. That
  // is a complete result for this draw, not a failure: report NO_WORK so the frame stays whole.
  if (status == VulkanGuiDrawRecordStatus::EMPTY_CLIP)
  {
    RecordGuiExecutorReturn(206, static_cast<uint64_t>(VulkanGuiFrameStatus::NO_WORK),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 206,
                            static_cast<uint64_t>(VulkanGuiDrawRecordStatus::SUCCESS),
                            static_cast<uint64_t>(status), 6, 2, false);
    return VulkanGuiFrameStatus::NO_WORK;
  }
  if (status != VulkanGuiDrawRecordStatus::SUCCESS)
  {
    const auto result = status == VulkanGuiDrawRecordStatus::GEOMETRY_CREATION_FAILED
                            ? VulkanGuiFrameStatus::DRAW_FAILED
                            : VulkanGuiFrameStatus::INVALID_EXECUTOR;
    RecordGuiExecutorReturn(204, static_cast<uint64_t>(result), stateBefore, m_state,
                            targetGeneration, m_sequence, 0, 204,
                            static_cast<uint64_t>(VulkanGuiDrawRecordStatus::SUCCESS),
                            static_cast<uint64_t>(status), 5, 0, false);
    return result;
  }
  ++m_geometryDrawCount;
  RecordGuiExecutorReturn(205, static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS),
                          stateBefore, m_state, targetGeneration, m_sequence, 0, 205,
                          static_cast<uint64_t>(VulkanGuiFrameExecutorState::RECORDING),
                          static_cast<uint64_t>(m_state), 6, 2, false);
  return VulkanGuiFrameStatus::SUCCESS;
}

VulkanGuiFrameStatus VulkanGuiFrameExecutor::EndFrame(VulkanGuiFrameTransaction& transaction) noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  transaction = {};
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_target)
  {
    RecordGuiExecutorReturn(300, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_STATE),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 300,
                            static_cast<uint64_t>(VulkanGuiFrameExecutorState::RECORDING),
                            static_cast<uint64_t>(m_state), 7, 0, false);
    return VulkanGuiFrameStatus::INVALID_STATE;
  }
  const bool allowEmpty = m_allowEmptyFrame;
  m_allowEmptyFrame = false;
  if (m_abortEmptyFrame && !allowEmpty && m_geometryDrawCount == 0 && !m_clearRecorded)
  {
    if (!CancelFrame())
    {
      RecordGuiExecutorReturn(301, static_cast<uint64_t>(VulkanGuiFrameStatus::COMMAND_END_FAILED),
                              stateBefore, m_state, targetGeneration, m_sequence, 0, 301,
                              1, 0, 7, 0, false);
      return VulkanGuiFrameStatus::COMMAND_END_FAILED;
    }
    RecordGuiExecutorReturn(302, static_cast<uint64_t>(VulkanGuiFrameStatus::NO_WORK),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 302,
                            0, m_geometryDrawCount, 7, 2, false);
    return VulkanGuiFrameStatus::NO_WORK;
  }
  // A pending upload lease is revocable until this GUI submission is accepted.
  // Check it while the command buffer is still recording: once End() has been
  // called, CancelFrame() cannot use the command-pool recording-abort path. The
  // caller will return the still-unsubmitted target to its pool on this failure.
  const auto invalidDependency = std::find_if(
      m_pendingDependencyLeases.begin(), m_pendingDependencyLeases.end(),
      [](const auto& lease) { return !lease.IsValid(); });
  if (invalidDependency != m_pendingDependencyLeases.end())
  {
    const bool cancelled = CancelFrame();
    if (!cancelled)
      Contain();
    // Revoking an upload this frame read is an expected race (a texture replaced while the frame
    // records), not misuse: report it distinctly so the owner redraws instead of logging a fault.
    // A frame that could not even be cancelled is contained, and that stays a state error.
    const auto result = cancelled ? VulkanGuiFrameStatus::DEPENDENCY_REVOKED
                                  : VulkanGuiFrameStatus::INVALID_STATE;
    RecordGuiExecutorReturn(308, static_cast<uint64_t>(result),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 308,
                            static_cast<uint64_t>(true), static_cast<uint64_t>(false),
                            cancelled ? 21 : 22, cancelled ? 2 : 0, false);
    return result;
  }
  if (!m_api.endRendering)
  {
    RecordGuiExecutorReturn(303, static_cast<uint64_t>(VulkanGuiFrameStatus::INVALID_EXECUTOR),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 303,
                            1, 0, 7, 0, false);
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  }
  m_api.endRendering(m_recording.commandBuffer);
  if (!m_target->RecordLayoutBarrier(m_recording.commandBuffer,
                                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
  {
    Contain();
    RecordGuiExecutorReturn(304, static_cast<uint64_t>(VulkanGuiFrameStatus::LAYOUT_TRANSITION_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 304,
                            static_cast<uint64_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
                            static_cast<uint64_t>(m_target ? m_target->Image()->Layout()
                                                          : VK_IMAGE_LAYOUT_UNDEFINED),
                            8, 0, false);
    return VulkanGuiFrameStatus::LAYOUT_TRANSITION_FAILED;
  }
  if (m_commandPool->End(m_recording, m_identity) != VulkanCommandEndStatus::SUCCESS)
  {
    RecordGuiExecutorReturn(305, static_cast<uint64_t>(VulkanGuiFrameStatus::COMMAND_END_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 305,
                            static_cast<uint64_t>(VulkanCommandEndStatus::SUCCESS),
                            static_cast<uint64_t>(m_recording.IsValid()), 8, 0, false);
    return VulkanGuiFrameStatus::COMMAND_END_FAILED;
  }
  VulkanCompletionToken completionToken;
  VulkanCommandSubmitStatus submitStatus{VulkanCommandSubmitStatus::INVALID_COMMAND};
  if (m_pendingDependencyLeases.empty())
    submitStatus = m_commandPool->Submit(m_recording, m_identity, *m_completion, completionToken);
  else
  {
    const VulkanGpuCompletionDependency* highestDependency{};
    const VulkanCompletionToken* highestToken{};
    for (const auto& lease : m_pendingDependencyLeases)
    {
      const auto& dependency = lease.Dependency();
      const auto& token = dependency.Token();
      if (!lease.IsValid() || !dependency.IsValid() ||
          token.executionContext != m_identity || token.queue != m_completion->QueueCoordinate() ||
          token.semaphore != m_completion->Semaphore())
      {
        Contain();
        return VulkanGuiFrameStatus::SUBMISSION_FAILED;
      }
      if (!highestToken || token.timelineValue > highestToken->timelineValue)
      {
        highestDependency = &dependency;
        highestToken = &token;
      }
    }
    // All upload dependencies are values on this one monotonic completion
    // timeline. Waiting for its greatest exact value orders every sampled image
    // without duplicate semaphore entries in VkSubmitInfo.
    const VulkanTimelineSemaphoreWait wait{highestDependency,
                                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
    const VulkanCommandSubmitSynchronization synchronization{nullptr, 0, nullptr, 0, &wait, 1};
    submitStatus = m_commandPool->Submit(m_recording, m_identity, *m_completion,
                                         synchronization, completionToken);
  }
  if (submitStatus != VulkanCommandSubmitStatus::SUCCESS)
  {
    Contain();
    RecordGuiExecutorReturn(306, static_cast<uint64_t>(VulkanGuiFrameStatus::SUBMISSION_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 306,
                            static_cast<uint64_t>(VulkanCommandSubmitStatus::SUCCESS),
                            0, 8, 0, false);
    return VulkanGuiFrameStatus::SUBMISSION_FAILED;
  }
  m_pending = {m_recording, m_identity, m_target->ImageGeneration(), m_initialLayout, ++m_sequence,
               completionToken, m_navigationMutationIdentity, m_inputIdentity,
               m_applicationIteration, m_navigationCoalescedFromMutationIdentity,
               m_navigationCoalescedMutationCount, m_navigationEventWatermark,
               m_watermarkInputIdentity, m_watermarkApplicationIteration,
               m_guiOnlyClearPolicy, m_subtitleContent};
  for (auto& arena : m_geometryArenas)
    arena->CommitSubmission(completionToken);
  transaction = m_pending;
  m_state = VulkanGuiFrameExecutorState::FRAME_PENDING;
  RecordGuiExecutorReturn(307, static_cast<uint64_t>(VulkanGuiFrameStatus::SUCCESS), stateBefore,
                          m_state, targetGeneration, m_sequence,
                          completionToken.timelineValue, 307,
                          static_cast<uint64_t>(VulkanGuiFrameExecutorState::RECORDING),
                          static_cast<uint64_t>(m_state), 9, 1, true);
  return VulkanGuiFrameStatus::SUCCESS;
}

bool VulkanGuiFrameExecutor::CancelFrame() noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (m_state == VulkanGuiFrameExecutorState::READY)
  {
    RecordGuiExecutorReturn(500, 1, stateBefore, m_state, targetGeneration, m_sequence, 0,
                            500, 1, 1, 14, 2, false);
    return true;
  }
  if (m_state != VulkanGuiFrameExecutorState::RECORDING || !m_recording.IsValid() ||
      !m_commandPool ||
      m_commandPool->Abort(m_recording, m_identity) != VulkanCommandAbortStatus::SUCCESS)
  {
    RecordGuiExecutorReturn(501, 0, stateBefore, m_state, targetGeneration, m_sequence,
                            m_pending.completionToken.timelineValue, 501,
                            static_cast<uint64_t>(VulkanCommandAbortStatus::SUCCESS),
                            static_cast<uint64_t>(m_recording.IsValid()), 14, 0, false);
    return false;
  }

  m_recording = {};
  m_allowEmptyFrame = false;
  m_initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  m_leases.clear();
  m_pendingDependencyLeases.clear();
  for (auto& arena : m_geometryArenas)
    arena->CancelUnsubmitted();
  m_geometryDrawCount = 0;
  m_clearRecorded = false;
  m_guiOnlyClearPolicy = false;
  m_subtitleContentAttempted = false;
  m_subtitleContent.reset();
  m_pending = {};
  m_contentValid = false;
  m_state = VulkanGuiFrameExecutorState::READY;
  RecordGuiExecutorReturn(502, 1, stateBefore, m_state, targetGeneration, m_sequence, 0,
                          502, static_cast<uint64_t>(VulkanGuiFrameExecutorState::RECORDING),
                          static_cast<uint64_t>(m_state), 14, 2, false);
  return true;
}

std::unique_ptr<VulkanOffscreenTarget> VulkanGuiFrameExecutor::TakeReadyTarget() noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (m_state != VulkanGuiFrameExecutorState::READY || !m_target)
  {
    RecordGuiExecutorReturn(600, 0, stateBefore, m_state, targetGeneration, m_sequence, 0,
                            600, static_cast<uint64_t>(VulkanGuiFrameExecutorState::READY),
                            static_cast<uint64_t>(m_state), 15, 0, false);
    return nullptr;
  }
  auto target = std::move(m_target);
  m_state = VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE;
  RecordGuiExecutorReturn(601, 1, stateBefore, m_state, targetGeneration, m_sequence, 0,
                          601, static_cast<uint64_t>(VulkanGuiFrameExecutorState::READY),
                          static_cast<uint64_t>(m_state), 16, 2, false);
  return target;
}

VulkanGuiOffscreenPollStatus VulkanGuiFrameExecutor::Poll(
    const VulkanGuiFrameTransaction& transaction) noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_pending.targetGeneration;
  const auto sequence = m_pending.sequence;
  const auto completionToken = m_pending.completionToken.timelineValue;
  if (m_state != VulkanGuiFrameExecutorState::FRAME_PENDING || transaction.sequence != m_pending.sequence ||
      transaction.targetGeneration != m_pending.targetGeneration ||
      transaction.executionContext != m_pending.executionContext ||
      transaction.recording.commandBuffer != m_pending.recording.commandBuffer)
  {
    RecordGuiExecutorReturn(400, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::INVALID_TRANSACTION),
                            stateBefore, m_state, targetGeneration, sequence, completionToken,
                            400, static_cast<uint64_t>(m_pending.sequence),
                            static_cast<uint64_t>(transaction.sequence), 10, 0, false);
    return VulkanGuiOffscreenPollStatus::INVALID_TRANSACTION;
  }
  const auto status = m_commandPool->Poll(m_pending.recording, m_identity);
  if (status == VulkanCommandPollStatus::PENDING)
  {
    RecordGuiExecutorReturn(401, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::PENDING),
                            stateBefore, m_state, targetGeneration, sequence, completionToken,
                            401, static_cast<uint64_t>(VulkanCommandPollStatus::COMPLETE),
                            static_cast<uint64_t>(status), 11, 1, true);
    return VulkanGuiOffscreenPollStatus::PENDING;
  }
  if (status == VulkanCommandPollStatus::COMPLETE)
  {
    if (std::any_of(m_pendingDependencyLeases.begin(), m_pendingDependencyLeases.end(),
                    [](const auto& lease) { return !lease.IsValid(); }))
    {
      Contain();
      RecordGuiExecutorReturn(407, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::CONTAINED),
                              stateBefore, m_state, targetGeneration, sequence, completionToken,
                              407, 1, 0, 12, 0, false);
      return VulkanGuiOffscreenPollStatus::CONTAINED;
    }
    if (!m_target || !m_target->CommitRecordedLayout(m_pending.initialLayout,
                                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
    {
      Contain();
      RecordGuiExecutorReturn(402, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::CONTAINED),
                              stateBefore, m_state, targetGeneration, sequence, completionToken,
                              402, 1, 0, 12, 0, false);
      return VulkanGuiOffscreenPollStatus::CONTAINED;
    }
    m_leases.clear();
    m_pendingDependencyLeases.clear();
    for (auto& arena : m_geometryArenas)
    {
      if (arena->HasFrameAllocations() && !arena->Complete(m_pending.completionToken))
      {
        Contain();
        RecordGuiExecutorReturn(403, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::CONTAINED),
                                stateBefore, m_state, targetGeneration, sequence, completionToken,
                                403, 1, 0, 12, 0, false);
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
    RecordGuiExecutorReturn(404, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::COMPLETE),
                            stateBefore, m_state, targetGeneration, sequence, completionToken,
                            404, static_cast<uint64_t>(VulkanCommandPollStatus::COMPLETE),
                            static_cast<uint64_t>(status), 13, 2, false);
    return VulkanGuiOffscreenPollStatus::COMPLETE;
  }
  Contain();
  RecordGuiExecutorReturn(405, static_cast<uint64_t>(VulkanGuiOffscreenPollStatus::CONTAINED),
                          stateBefore, m_state, targetGeneration, sequence, completionToken,
                          405, static_cast<uint64_t>(VulkanCommandPollStatus::COMPLETE),
                          static_cast<uint64_t>(status), 12, 0, false);
  return VulkanGuiOffscreenPollStatus::CONTAINED;
}

std::optional<VulkanCompletedDrawTarget> VulkanGuiFrameExecutor::TakeCompletedTarget() noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (m_state != VulkanGuiFrameExecutorState::COMPLETED || !m_target || !m_target->Image() ||
      m_target->State() != VulkanOffscreenTargetState::READY || m_target->ExecutionContext() != m_identity ||
      m_target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
  {
    RecordGuiExecutorReturn(700, 0, stateBefore, m_state, targetGeneration, m_pending.sequence,
                            m_pending.completionToken.timelineValue, 700,
                            static_cast<uint64_t>(VulkanGuiFrameExecutorState::COMPLETED),
                            static_cast<uint64_t>(m_state), 17, 0, false);
    return std::nullopt;
  }
  auto result = VulkanCompletedDrawTarget{std::move(m_target), m_identity,
                                          m_pending.targetGeneration, m_sequence,
                                          m_pending.subtitleContent};
  m_pending = {};
  m_state = VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE;
  RecordGuiExecutorReturn(701, 1, stateBefore, m_state, targetGeneration, result.drawSequence,
                          result.drawSequence, 701,
                          static_cast<uint64_t>(VulkanGuiFrameExecutorState::COMPLETED),
                          static_cast<uint64_t>(m_state), 18, 2, false);
  return result;
}

bool VulkanGuiFrameExecutor::InstallTarget(std::unique_ptr<VulkanOffscreenTarget>& target,
                                            bool contentValid, uint64_t frameGeneration) noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = target ? target->ImageGeneration() : 0;
  if (m_state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE || m_target || !target ||
      !m_pipelines || !m_pipelines->IsValid() ||
      target->State() != VulkanOffscreenTargetState::READY || !target->Image() ||
      target->ExecutionContext() != m_identity ||
      (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
       target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) ||
      !VulkanGuiWorkingTargetContract::Matches(*target) ||
      target->Image()->Format() != m_pipelines->Opaque().ColorFormat())
  {
    uint64_t predicate = 800;
    uint64_t expected = static_cast<uint64_t>(VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE);
    uint64_t observed = static_cast<uint64_t>(m_state);
    if (m_state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
      predicate = 808;
    else if (m_target)
    {
      predicate = 809;
      expected = 0;
      observed = 1;
    }
    else if (!target)
    {
      predicate = 810;
      expected = 1;
      observed = 0;
    }
    else if (!m_pipelines)
    {
      predicate = 811;
      expected = 1;
      observed = 0;
    }
    else if (!m_pipelines->IsValid())
    {
      predicate = 812;
      expected = 1;
      observed = 0;
    }
    else
    {
      if (target->State() != VulkanOffscreenTargetState::READY)
      {
        predicate = 802;
        expected = static_cast<uint64_t>(VulkanOffscreenTargetState::READY);
        observed = static_cast<uint64_t>(target->State());
      }
      else if (!target->Image())
      {
        predicate = 803;
        expected = 1;
        observed = 0;
      }
      else if (target->ExecutionContext() != m_identity)
      {
        predicate = 804;
        expected = m_identity.contextGeneration;
        observed = target->ExecutionContext().contextGeneration;
      }
      else if (target->Image()->Layout() != VK_IMAGE_LAYOUT_UNDEFINED &&
               target->Image()->Layout() != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
               target->Image()->Layout() != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
      {
        predicate = 805;
        expected = static_cast<uint64_t>(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        observed = static_cast<uint64_t>(target->Image()->Layout());
      }
      else if (!VulkanGuiWorkingTargetContract::Matches(*target))
      {
        predicate = 806;
        expected = 1;
        observed = 0;
      }
      else if (target->Image()->Format() != m_pipelines->Opaque().ColorFormat())
      {
        predicate = 807;
        expected = static_cast<uint64_t>(m_pipelines->Opaque().ColorFormat());
        observed = static_cast<uint64_t>(target->Image()->Format());
      }
    }
    RecordGuiExecutorReturn(800, 0, stateBefore, m_state, targetGeneration, m_sequence, 0,
                            predicate, expected, observed, 19, 0, false);
    return false;
  }
  m_target = std::move(target);
  m_target->SetCommandOrigin(m_commandOrigin);
  m_contentValid = contentValid;
  m_frameGeneration = frameGeneration;
  m_state = VulkanGuiFrameExecutorState::READY;
  RecordGuiExecutorReturn(801, 1, stateBefore, m_state, targetGeneration, m_sequence, 0,
                          801, static_cast<uint64_t>(VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE),
                          static_cast<uint64_t>(m_state), 20, 2, false);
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
    m_pendingDependencyLeases.clear();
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
      m_pendingDependencyLeases.clear();
      m_state = VulkanGuiFrameExecutorState::CONTAINED;
      return;
    }
  }

  auto retirement = MakeVulkanGuiFrameRetirement(std::move(m_target), std::move(m_pipelines),
                                                 std::move(m_geometryArenas),
                                                 std::move(m_leases),
                                                 std::move(m_pendingDependencyLeases));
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
  m_pendingDependencyLeases.clear();
  m_state = VulkanGuiFrameExecutorState::CONTAINED;
}

VulkanGuiGeometryArenaStatus VulkanGuiFrameExecutor::ReserveGeometry(
    const VulkanGuiGeometryRequest& request,
    VulkanGuiGeometryAllocation& allocation) noexcept
{
  const auto stateBefore = m_state;
  const auto targetGeneration = m_target ? m_target->ImageGeneration() : 0;
  if (m_geometryArenas.empty())
  {
    std::unique_ptr<VulkanGuiGeometryArena> arena;
    const auto status = VulkanGuiGeometryArena::Create(
        m_physicalDevice, m_device, m_identity, m_nextGeometryArenaGeneration,
        INITIAL_GEOMETRY_ARENA_CAPACITY, m_geometryApi, arena);
    if (status != VulkanGuiGeometryArenaStatus::SUCCESS)
    {
      RecordGuiExecutorReturn(900, static_cast<uint64_t>(status), stateBefore, m_state,
                              targetGeneration, m_sequence, 0, 900,
                              static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS),
                              static_cast<uint64_t>(status), 19, 1, false);
      return status;
    }
    ++m_nextGeometryArenaGeneration;
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "VULKAN-GUI-GEOMETRY phase=ARENA_CREATE generation={} capacity={} bytes",
              arena->Generation(), arena->Capacity());
    try
    {
      m_geometryArenas.emplace_back(std::move(arena));
    }
    catch (...)
    {
      RecordGuiExecutorReturn(901,
                              static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED),
                              stateBefore, m_state, targetGeneration, m_sequence, 0, 901,
                              static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS), 0,
                              19, 1, false);
      return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
    }
  }

  auto status = m_geometryArenas.back()->Reserve(request, allocation);
  if (status != VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED)
  {
    RecordGuiExecutorReturn(902, static_cast<uint64_t>(status), stateBefore, m_state,
                            targetGeneration, m_sequence, 0, 902,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS),
                            static_cast<uint64_t>(status), 19,
                            status == VulkanGuiGeometryArenaStatus::SUCCESS ? 2 : 1, false);
    return status;
  }

  const auto currentCapacity = m_geometryArenas.back()->Capacity();
  if (currentCapacity >= MAX_GEOMETRY_ARENA_CAPACITY ||
      m_nextGeometryArenaGeneration == std::numeric_limits<uint64_t>::max())
  {
    RecordGuiExecutorReturn(903,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 903,
                            MAX_GEOMETRY_ARENA_CAPACITY, currentCapacity, 20, 1, false);
    return VulkanGuiGeometryArenaStatus::CAPACITY_EXHAUSTED;
  }
  const VkDeviceSize nextCapacity =
      std::min(MAX_GEOMETRY_ARENA_CAPACITY, currentCapacity * 2);
  std::unique_ptr<VulkanGuiGeometryArena> successor;
  status = VulkanGuiGeometryArena::Create(m_physicalDevice, m_device, m_identity,
                                          m_nextGeometryArenaGeneration, nextCapacity,
                                          m_geometryApi, successor);
  if (status != VulkanGuiGeometryArenaStatus::SUCCESS)
  {
    RecordGuiExecutorReturn(904, static_cast<uint64_t>(status), stateBefore, m_state,
                            targetGeneration, m_sequence, 0, 904,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS),
                            static_cast<uint64_t>(status), 19, 1, false);
    return status;
  }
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
    RecordGuiExecutorReturn(905,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED),
                            stateBefore, m_state, targetGeneration, m_sequence, 0, 905,
                            static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS), 0,
                            19, 1, false);
    return VulkanGuiGeometryArenaStatus::MEMORY_ALLOCATION_FAILED;
  }
  status = m_geometryArenas.back()->Reserve(request, allocation);
  RecordGuiExecutorReturn(906, static_cast<uint64_t>(status), stateBefore, m_state,
                          targetGeneration, m_sequence, 0, 906,
                          static_cast<uint64_t>(VulkanGuiGeometryArenaStatus::SUCCESS),
                          static_cast<uint64_t>(status), 19,
                          status == VulkanGuiGeometryArenaStatus::SUCCESS ? 2 : 1, false);
  return status;
}
} // namespace KODI::RENDERING::VULKAN
