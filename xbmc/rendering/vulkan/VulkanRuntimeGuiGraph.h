#pragma once

#include "VulkanGuiFrameBridge.h"
#include "VulkanGuiSamplerBank.h"
#include "VulkanGuiDescriptorPool.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanGuiTextureResolver.h"
#include "VulkanRuntimeFoundation.h"

#include <memory>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeGuiGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  SAMPLER_FAILED,
  DESCRIPTOR_FAILED,
  PIPELINE_FAILED,
  TARGET_FAILED,
};

struct VulkanRuntimeGuiGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VkExtent2D extent{};
  uint64_t targetGeneration{};
  uint64_t poolGeneration{};
  std::size_t descriptorCapacity{64};
  VulkanGuiSamplerNativeApi samplerApi{};
  VulkanGuiDescriptorNativeApi descriptorApi{};
  VulkanGraphicsPipelineNativeApi pipelineApi{};
  VulkanOwnedImageNativeApi imageApi{};
  VulkanOffscreenNativeApi offscreenApi{};
  VulkanGuiOffscreenDrawNativeApi drawApi{};
  VulkanGuiGeometryNativeApi geometryApi{};
  VulkanGuiTextureUploadNativeApi textureUploadApi{};
};

class VulkanRuntimeGuiGraph final
{
public:
  VulkanRuntimeGuiGraph() = delete;
  VulkanRuntimeGuiGraph(const VulkanRuntimeGuiGraph&) = delete;
  VulkanRuntimeGuiGraph& operator=(const VulkanRuntimeGuiGraph&) = delete;
  ~VulkanRuntimeGuiGraph() = default;

  [[nodiscard]] static std::pair<VulkanRuntimeGuiGraphStatus,
                                 std::unique_ptr<VulkanRuntimeGuiGraph>>
  Create(const VulkanRuntimeGuiGraphInput& input);

  [[nodiscard]] VulkanGuiFrameBridge& Frame() noexcept { return m_frame; }
  [[nodiscard]] const VulkanGuiFrameBridge& Frame() const noexcept { return m_frame; }
  [[nodiscard]] VulkanGuiTargetPool& Targets() noexcept { return *m_targets; }
  [[nodiscard]] const VulkanGuiTargetPool& Targets() const noexcept { return *m_targets; }
  //! Move all GUI-owned asynchronous work to Foundation retirement while descriptors and
  //! target-pool owners are still alive. Called only under terminal device authority.
  void PrepareForTerminalTeardown(
      VulkanTerminalDeviceTeardownDisposition disposition) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_targets->HasOutstandingOwnership() || m_resolver->HasOutstandingWork();
  }
  void RecordOwnershipFlightEvents(uint64_t runtimeOwner,
                                  uint64_t runtimeGeneration,
                                  uint64_t presentationTargetGeneration) const noexcept
  {
    if (m_targets)
      m_targets->RecordOwnershipFlightEvents(runtimeOwner, runtimeGeneration,
                                             presentationTargetGeneration);
    if (m_resolver)
      m_resolver->RecordOutstandingFlightEvents(runtimeOwner, runtimeGeneration,
                                                presentationTargetGeneration);
  }
  void AppendOwnershipDiagnosticKey(std::vector<uint64_t>& key) const
  {
    if (m_targets)
      m_targets->AppendOwnershipDiagnosticKey(key);
    if (m_resolver)
      m_resolver->AppendOutstandingDiagnosticKey(key);
  }
  [[nodiscard]] std::optional<VulkanGuiRetainedContentLeaseIdentity>
  ObserveRetainableCurrentContent(
      VulkanGuiRetainedContentQualification* qualification = nullptr) const noexcept
  {
    if (!m_targets || !m_resolver)
      return std::nullopt;
    if (qualification)
    {
      qualification->evaluatedMask |= uint64_t{1} << 0;
      if (!m_resolver->HasOutstandingWork())
        qualification->passedMask |= uint64_t{1} << 0;
    }
    if (m_resolver->HasOutstandingWork())
      return std::nullopt;
    const auto frameState = m_frame.State();
    if (qualification)
    {
      qualification->evaluatedMask |= uint64_t{1} << 1;
      if (frameState == VulkanGuiFrameExecutorState::READY ||
          frameState == VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
        qualification->passedMask |= uint64_t{1} << 1;
    }
    if (frameState != VulkanGuiFrameExecutorState::READY &&
        frameState != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE)
      return std::nullopt;
    return m_frame.ObserveRetainableCurrentContent(qualification);
  }
  [[nodiscard]] VulkanGuiTargetPoolStatus ReleaseRetainedCurrentContent(
      const VulkanGuiRetainedContentLeaseIdentity& identity) noexcept
  {
    return m_frame.ReleaseRetainedCurrentContent(identity);
  }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_resolver)
      m_resolver->SetCommandOrigin(origin);
    if (m_consumer)
      m_consumer->SetCommandOrigin(origin);
    if (m_targets)
      m_targets->SetCommandOrigin(origin);
  }

private:
  VulkanRuntimeGuiGraph(VulkanRuntimeFoundation& foundation,
                       std::unique_ptr<VulkanGuiSamplerBank> samplers,
                       std::unique_ptr<VulkanGuiDescriptorPool> descriptors,
                       std::unique_ptr<VulkanGuiTextureResolver> resolver,
                       std::unique_ptr<VulkanGuiConsumer> consumer,
                       std::unique_ptr<VulkanGuiTargetPool> targets,
                       GraphicsExecutionContextIdentity identity) noexcept;

  VulkanRuntimeFoundation* m_foundation;
  std::unique_ptr<VulkanGuiSamplerBank> m_samplers;
  std::unique_ptr<VulkanGuiDescriptorPool> m_descriptors;
  std::unique_ptr<VulkanGuiTextureResolver> m_resolver;
  std::unique_ptr<VulkanGuiConsumer> m_consumer;
  std::unique_ptr<VulkanGuiTargetPool> m_targets;
  VulkanGuiFrameBridge m_frame;
  GraphicsExecutionContextIdentity m_identity;
};
} // namespace KODI::RENDERING::VULKAN
