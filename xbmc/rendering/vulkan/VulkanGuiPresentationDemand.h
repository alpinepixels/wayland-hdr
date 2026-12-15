/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "VulkanGuiTargetPool.h"
#include "VulkanOutputTransformContract.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanWaylandPresentationTarget.h"

#include <optional>

namespace KODI::RENDERING::VULKAN
{
//! Value-only GUI work identity. Slot and reader generations keep their existing ownership
//! meaning; neither is a reason to materialize or present unchanged content again.
struct VulkanGuiPresentationDemandIdentity
{
  VulkanGuiCurrentContentIdentity content;
  VulkanWaylandPresentationTargetIdentity target;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return content.IsValid() && target.IsValid() &&
           content.target.executionContext == target.executionContext &&
           outputTransformGeneration != 0 && realizationGeneration != 0;
  }

  [[nodiscard]] bool SameDemand(const VulkanGuiPresentationDemandIdentity& other) const noexcept
  {
    return target == other.target && outputTransformGeneration == other.outputTransformGeneration &&
           realizationGeneration == other.realizationGeneration &&
           content.target.poolGeneration == other.content.target.poolGeneration &&
           content.target.slot == other.content.target.slot &&
           content.target.targetGeneration == other.content.target.targetGeneration &&
           content.target.executionContext == other.content.target.executionContext &&
           content.contentGeneration == other.content.contentGeneration &&
           content.imageGeneration == other.content.imageGeneration;
  }
};

//! One latest relevant GUI obligation in this runtime. Superseding an obligation does not
//! cancel its existing graph work, feedback, leases or WSI ownership. Older completions
//! cannot settle newer content. This is exclusively ordinary GUI work admission authority,
//! never first-presentation promotion authority or RenderManager video authority.
class VulkanGuiPresentationDemand final
{
public:
  enum class State
  {
    NONE,
    CLAIMED,
    ISSUING,
    AWAITING_FEEDBACK,
    PRESENTED,
    NATIVE_ACCEPTED, // feedback-less transport, not proof of physical presentation
  };

  [[nodiscard]] State CurrentState() const noexcept
  {
    return m_claim ? m_claim->state : State::NONE;
  }

  [[nodiscard]] uint64_t ClaimedContentGenerationForDiagnostics() const noexcept
  {
    return m_claim ? m_claim->demand.content.contentGeneration : 0;
  }

  [[nodiscard]] uint64_t FeedbackIdentityForDiagnostics() const noexcept
  {
    return m_claim && m_claim->attempt ? m_claim->attempt->feedbackId : 0;
  }

  [[nodiscard]] bool Covers(const VulkanGuiPresentationDemandIdentity& demand) const noexcept
  {
    return demand.IsValid() && m_claim && m_claim->demand.SameDemand(demand);
  }

  //! Settlement is meaningful only for the exact current content and output contract.
  [[nodiscard]] bool IsSettled(const VulkanGuiPresentationDemandIdentity& demand) const noexcept
  {
    return Covers(demand) && (CurrentState() == State::PRESENTED ||
                              CurrentState() == State::NATIVE_ACCEPTED);
  }

  [[nodiscard]] bool Accept(const VulkanGuiPresentationDemandIdentity& demand,
                            const VulkanLogicalCompositionContract& composition) noexcept
  {
    if (!demand.IsValid() || !composition.IsValid() ||
        composition.executionContext != demand.target.executionContext || Covers(demand))
      return false;
    m_claim = Claim{demand, composition};
    return true;
  }

  [[nodiscard]] bool MatchesClaim(const VulkanGuiPresentationDemandIdentity& demand,
                                  const VulkanLogicalCompositionContract& composition) const noexcept
  {
    return m_claim && m_claim->state == State::CLAIMED && Covers(demand) &&
           m_claim->demand.content == demand.content && m_claim->composition == composition;
  }

  [[nodiscard]] bool BeginIssue(const VulkanGuiPresentationDemandIdentity& demand,
                                const VulkanLogicalCompositionContract& composition,
                                const VulkanOutputTargetHandle& output,
                                uint64_t publicationGeneration,
                                uint64_t feedbackId,
                                const VulkanWaylandPresentOperationIdentity& operation) noexcept
  {
    if (!MatchesClaim(demand, composition) || !output.IsValid() || !operation.IsValid() ||
        output.executionContext != demand.target.executionContext ||
        operation.executionContext != demand.target.executionContext ||
        operation.surfaceGeneration != demand.target.surface.generation ||
        operation.swapchainGeneration != demand.target.swapchainGeneration)
      return false;
    m_claim->attempt = Attempt{output, publicationGeneration, feedbackId, operation, {}};
    m_claim->state = State::ISSUING;
    return true;
  }

  [[nodiscard]] bool FinishIssue(const VulkanGuiPresentationDemandIdentity& demand,
                                 const VulkanLogicalCompositionContract& composition,
                                 const VulkanOutputTargetHandle& output,
                                 uint64_t publicationGeneration,
                                 const VulkanWaylandPresentOperationIdentity& attempted,
                                 const VulkanWaylandPresentOperation& receipt) noexcept
  {
    if (!m_claim || m_claim->state != State::ISSUING || !m_claim->attempt ||
        !Covers(demand) || m_claim->demand.content != demand.content ||
        m_claim->composition != composition || m_claim->attempt->nativeImage ||
        m_claim->attempt->output != output ||
        m_claim->attempt->publicationGeneration != publicationGeneration ||
        m_claim->attempt->operation != attempted ||
        (receipt.identity.IsValid() && receipt.identity != attempted))
      return false;

    SettleAttempt(attempted, receipt);
    return true;
  }

  //! Direct GUI work has an exact WSI acquisition, not an output-pool publication.
  //! Keep the same logical claim and feedback settlement; never synthesize an output handle.
  [[nodiscard]] bool BeginNativeIssue(const VulkanGuiPresentationDemandIdentity& demand,
                                      const VulkanLogicalCompositionContract& composition,
                                      const VulkanWaylandAcquiredImage& acquired,
                                      uint64_t feedbackId,
                                      const VulkanWaylandPresentOperationIdentity& operation) noexcept
  {
    if (!MatchesClaim(demand, composition) || !acquired.IsValid() || !acquired.acquireSerial ||
        !operation.IsValid() || operation.executionContext != demand.target.executionContext ||
        operation.surfaceGeneration != demand.target.surface.generation ||
        operation.swapchainGeneration != demand.target.swapchainGeneration ||
        acquired.swapchainGeneration != operation.swapchainGeneration ||
        acquired.imageGeneration != operation.imageGeneration)
      return false;
    m_claim->attempt = Attempt{{}, 0, feedbackId, operation, NativeImage{acquired.index,
        acquired.swapchainGeneration, acquired.imageGeneration, acquired.acquireSerial}};
    m_claim->state = State::ISSUING;
    return true;
  }

  [[nodiscard]] bool FinishNativeIssue(const VulkanGuiPresentationDemandIdentity& demand,
                                       const VulkanLogicalCompositionContract& composition,
                                       const VulkanWaylandAcquiredImage& acquired,
                                       const VulkanWaylandPresentOperationIdentity& attempted,
                                       const VulkanWaylandPresentOperation& receipt) noexcept
  {
    const NativeImage image{acquired.index, acquired.swapchainGeneration,
                            acquired.imageGeneration, acquired.acquireSerial};
    if (!m_claim || m_claim->state != State::ISSUING || !m_claim->attempt ||
        !Covers(demand) || m_claim->demand.content != demand.content ||
        m_claim->composition != composition || m_claim->attempt->nativeImage != std::optional{image} ||
        m_claim->attempt->operation != attempted ||
        (receipt.identity.IsValid() && receipt.identity != attempted))
      return false;
    SettleAttempt(attempted, receipt);
    return true;
  }

  //! Bind the exact native acquisition to the existing feedback owner. The callbacks
  //! run synchronously at native issue; they never grant WSI or video authority.
  [[nodiscard]] VulkanWaylandNativeFeedbackOwner BindNativeFeedbackOwner(
      const VulkanWaylandNativeFeedbackOwner& prior,
      const VulkanGuiPresentationDemandIdentity& demand,
      const VulkanLogicalCompositionContract& composition,
      const VulkanWaylandAcquiredImage& acquired, uint64_t feedbackId)
  {
    auto owner = prior;
    owner.beginIssue = [this, prior, demand, composition, acquired, feedbackId](
                           const VulkanWaylandPresentOperationIdentity& operation,
                           bool& feedbackCreated) {
      if (!MatchesClaim(demand, composition) ||
          (prior.beginIssue && !prior.beginIssue(operation, feedbackCreated)))
        return false;
      return (feedbackId == 0 || feedbackCreated) &&
             BeginNativeIssue(demand, composition, acquired, feedbackId, operation);
    };
    owner.finishAttempt = [this, prior, demand, composition, acquired](
                              const VulkanWaylandPresentOperationIdentity& attempted,
                              const VulkanWaylandPresentOperation& receipt) {
      static_cast<void>(FinishNativeIssue(demand, composition, acquired, attempted, receipt));
      if (prior.finishAttempt)
        prior.finishAttempt(attempted, receipt);
    };
    return owner;
  }

  [[nodiscard]] bool ObserveFeedback(
      uint64_t feedbackId,
      const KODI::WINDOWING::PresentationSurfaceIdentity& surface,
      bool presented) noexcept
  {
    if (!m_claim || m_claim->state != State::AWAITING_FEEDBACK || !m_claim->attempt ||
        feedbackId == 0 || m_claim->attempt->feedbackId != feedbackId ||
        m_claim->demand.target.surface != surface)
      return false;
    if (presented)
      m_claim->state = State::PRESENTED;
    else
      m_claim.reset();
    return true;
  }

  //! Called only after the runtime owner has reconciled the graph and established that no
  //! accepted composition, output or native request remains. Never cancel a feedback wait
  //! merely because GPU resources have retired.
  void ReleaseUnissued() noexcept
  {
    if (CurrentState() == State::CLAIMED)
      m_claim.reset();
  }

  void Reset() noexcept { m_claim.reset(); }

private:
  struct NativeImage
  {
    uint32_t index{};
    uint64_t swapchainGeneration{};
    uint64_t imageGeneration{};
    uint64_t acquireSerial{};
    friend bool operator==(const NativeImage&, const NativeImage&) = default;
  };

  void SettleAttempt(const VulkanWaylandPresentOperationIdentity& attempted,
                     const VulkanWaylandPresentOperation& receipt) noexcept
  {
    using Enqueue = VulkanWaylandPresentEnqueueDisposition;
    if (receipt.enqueue == Enqueue::NOT_ENQUEUED)
      m_claim.reset();
    else if (m_claim->attempt->feedbackId != 0)
      m_claim->state = State::AWAITING_FEEDBACK;
    else if (receipt.enqueue == Enqueue::ENQUEUED && receipt.identity == attempted &&
             (receipt.result == VK_SUCCESS || receipt.result == VK_SUBOPTIMAL_KHR))
      m_claim->state = State::NATIVE_ACCEPTED;
    else
      m_claim.reset(); // no protocol result can settle an uncertain/failed feedback-less issue
  }

  struct Attempt
  {
    VulkanOutputTargetHandle output;
    uint64_t publicationGeneration{};
    uint64_t feedbackId{};
    VulkanWaylandPresentOperationIdentity operation;
    std::optional<NativeImage> nativeImage;
  };
  struct Claim
  {
    VulkanGuiPresentationDemandIdentity demand;
    VulkanLogicalCompositionContract composition;
    State state{State::CLAIMED};
    std::optional<Attempt> attempt{};
  };
  std::optional<Claim> m_claim;
};
} // namespace KODI::RENDERING::VULKAN
