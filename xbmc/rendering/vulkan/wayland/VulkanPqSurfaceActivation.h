#pragma once

#include "rendering/vulkan/VulkanWaylandPresentationTarget.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
//! Exact immutable identity for the candidate description and presentation destination which
//! must be paired at the first PQ surface commit.
struct VulkanPqSurfaceActivationIdentity
{
  KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity description;
  VulkanWaylandPresentationTargetIdentity target;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return description.IsValid() && target.IsValid() &&
           description.surface == target.surface && description.drawable == target.drawable;
  }
  friend bool operator==(const VulkanPqSurfaceActivationIdentity&,
                         const VulkanPqSurfaceActivationIdentity&) = default;
};

enum class VulkanPqSurfaceActivationPhase
{
  IDLE,
  ATTACHMENT_QUEUED,
  DESCRIPTION_MARSHALLED,
  FIRST_PRESENT_SUBMITTED,
  POISONED,
};

struct VulkanSdrDescriptionSettlementIdentity
{
  KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{0};
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  uint64_t targetGeneration{0};
  uint64_t swapchainGeneration{0};
  uint64_t feedbackId{0};
  uint64_t imageGeneration{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return runtimeOwner.value != 0 && runtimeGeneration != 0 && surface.IsValid() &&
           drawable.IsValid() && targetGeneration != 0 && swapchainGeneration != 0 &&
           feedbackId != 0 && imageGeneration != 0;
  }
  friend bool operator==(const VulkanSdrDescriptionSettlementIdentity&,
                         const VulkanSdrDescriptionSettlementIdentity&) = default;
};

//! Small state authority for the irreversible first PQ surface transition. Owner-task acceptance
//! is only ATTACHMENT_QUEUED; only exact owner-thread marshal evidence permits the first present.
class VulkanPqSurfaceActivation final
{
public:
  [[nodiscard]] bool Arm(VulkanPqSurfaceActivationIdentity identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (!CanArm(identity, true, true))
      return false;
    if (m_phase == VulkanPqSurfaceActivationPhase::POISONED)
    {
      if (IsPoisonedSurface(identity.target.surface))
        return false;
      // A new wl_surface identity is a new physical lifetime. A poison record is never
      // transferred to it; retain the old surface's commit barrier until destruction is proven.
      m_transition.reset();
      m_replacingUncommittedDescription = false;
      m_phase = m_firstPresentSubmitted ? VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED
                                        : VulkanPqSurfaceActivationPhase::IDLE;
    }
    if (m_transition)
      return false;
    m_transition = std::move(identity);
    m_phase = VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED;
    RecordTransition(KODI::UTILS::FlightEvent::ADMIT, *m_transition, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool CanArm(const VulkanPqSurfaceActivationIdentity& identity,
                            bool candidateDescriptionReady,
                            bool pqOutputAndDestinationReady) const noexcept
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
    {
      const bool replacesPoisonedSurfaceTransition =
          m_phase == VulkanPqSurfaceActivationPhase::POISONED && m_transition &&
          m_transition->target.surface != identity.target.surface;
      return candidateDescriptionReady && pqOutputAndDestinationReady && identity.IsValid() &&
             !HasFirstPresentation(identity) &&
             (!m_transition || replacesPoisonedSurfaceTransition) &&
             !IsPoisonedSurface(identity.target.surface);
    }
    const bool replacesPoisonedSurfaceTransition =
        m_phase == VulkanPqSurfaceActivationPhase::POISONED && m_transition &&
        m_transition->target.surface != identity.target.surface;
    const bool firstNotAlreadySubmitted = !HasFirstPresentation(identity);
    const bool transitionSlotAvailable = !m_transition || replacesPoisonedSurfaceTransition;
    const bool targetNotPoisoned = !IsPoisonedSurface(identity.target.surface);
    const bool accepted = candidateDescriptionReady && pqOutputAndDestinationReady &&
                          identity.IsValid() && firstNotAlreadySubmitted &&
                          transitionSlotAvailable && targetNotPoisoned;
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const uint64_t evaluated = 0x3f;
      const uint64_t passed = static_cast<uint64_t>(candidateDescriptionReady) |
          (static_cast<uint64_t>(pqOutputAndDestinationReady) << 1U) |
          (static_cast<uint64_t>(identity.IsValid()) << 2U) |
          (static_cast<uint64_t>(firstNotAlreadySubmitted) << 3U) |
          (static_cast<uint64_t>(transitionSlotAvailable) << 4U) |
          (static_cast<uint64_t>(targetNotPoisoned) << 5U);
      auto firstFailure = KODI::UTILS::FlightPqActivationGate::NONE;
      for (uint16_t gate = 0; gate < 6; ++gate)
        if ((passed & (uint64_t{1} << gate)) == 0)
        {
          firstFailure = static_cast<KODI::UTILS::FlightPqActivationGate>(gate + 1);
          break;
        }
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          accepted ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(firstFailure), 267,
          {identity.description.runtimeCandidate.value, identity.description.runtimeGeneration,
           identity.target.surface.generation, identity.target.drawable.value,
           identity.target.presentationGeneration, identity.target.swapchainGeneration,
           identity.description.outputPolicy.authorityIdentity,
           identity.description.outputPolicy.generation,
           identity.description.capabilityGeneration, evaluated, passed,
           static_cast<uint64_t>(m_phase)});
    }
    return accepted;
  }

  [[nodiscard]] bool CanReplaceUncommittedDescription(
      const VulkanPqSurfaceActivationIdentity& previous,
      const VulkanPqSurfaceActivationIdentity& successor) const noexcept
  {
    return m_phase == VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED &&
           m_transition && *m_transition == previous && successor.IsValid() &&
           previous.target.surface == successor.target.surface &&
           previous.target.drawable != successor.target.drawable &&
           previous.target.presentationGeneration != successor.target.presentationGeneration &&
           !m_firstPresentSubmitted && !m_sdrDescriptionSettlement &&
           !IsPoisonedSurface(previous.target.surface);
  }

  //! Host has revoked the old unsubmitted first-presentation authority and atomically
  //! transferred the surface write gate. The old pending protocol state still exists until
  //! the new owner marshals its own description. Do not allow cancellation to expose it.
  [[nodiscard]] bool ReplaceUncommittedDescription(
      const VulkanPqSurfaceActivationIdentity& previous,
      const VulkanPqSurfaceActivationIdentity& successor) noexcept
  {
    if (!CanReplaceUncommittedDescription(previous, successor))
      return false;
    const auto oldPhase = m_phase;
    m_transition = successor;
    m_replacingUncommittedDescription = true;
    m_phase = VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED;
    RecordTransition(KODI::UTILS::FlightEvent::ADMIT, successor, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool ReplacingUncommittedDescription() const noexcept
  {
    return m_replacingUncommittedDescription;
  }

  [[nodiscard]] bool MarkDescriptionMarshalled(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
        !m_transition || *m_transition != identity)
      return false;
    m_phase = VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED;
    m_replacingUncommittedDescription = false;
    RecordTransition(KODI::UTILS::FlightEvent::STATE, identity, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool CancelBeforeMarshal(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
        !m_transition || *m_transition != identity || m_replacingUncommittedDescription)
      return false;
    m_transition.reset();
    m_phase = m_firstPresentSubmitted ? VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED
                                      : VulkanPqSurfaceActivationPhase::IDLE;
    RecordTransition(KODI::UTILS::FlightEvent::REVOKE, identity, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool CanPresentFirst(
      const VulkanPqSurfaceActivationIdentity& identity,
      bool destinationAndOutputReady) const noexcept
  {
    return destinationAndOutputReady &&
           m_phase == VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED &&
           m_transition && *m_transition == identity;
  }

  //! Records the irreversible first commit carrying the exact candidate description. A linear
  //! SDR description records its explicit reference white so that only an equivalent linear SDR
  //! surface state can later be reused; PQ and every other description record none.
  [[nodiscard]] bool MarkFirstPresentationSubmitted(
      const VulkanPqSurfaceActivationIdentity& identity,
      std::optional<uint32_t> linearSdrReferenceWhiteNits = std::nullopt) noexcept
  {
    const auto oldPhase = m_phase;
    if (!CanPresentFirst(identity, true) ||
        (linearSdrReferenceWhiteNits && *linearSdrReferenceWhiteNits == 0))
      return false;
    m_firstPresentSubmitted = identity;
    m_committedLinearSdrReferenceWhiteNits = linearSdrReferenceWhiteNits;
    m_transition.reset();
    m_phase = VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED;
    RecordTransition(KODI::UTILS::FlightEvent::SUBMIT, identity, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool PoisonAfterMarshal(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED ||
        !m_transition || *m_transition != identity)
      return false;
    AddPoisonedSurface(identity.target.surface);
    m_phase = VulkanPqSurfaceActivationPhase::POISONED;
    RecordTransition(KODI::UTILS::FlightEvent::REJECT, identity, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool PoisonUncertainMutation(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
        !m_transition || *m_transition != identity)
      return false;
    AddPoisonedSurface(identity.target.surface);
    m_phase = VulkanPqSurfaceActivationPhase::POISONED;
    RecordTransition(KODI::UTILS::FlightEvent::REJECT, identity, oldPhase, m_phase);
    return true;
  }

  //! Fail closed for a surface when an irreversible outcome cannot be reconciled against the
  //! transition record. This deliberately accepts only the exact surface lifetime, never a
  //! drawable or runtime generation that could alias a replacement wl_surface.
  void PoisonSurface(KODI::WINDOWING::PresentationSurfaceIdentity surface) noexcept
  {
    if (!surface.IsValid())
    {
      m_globalCommitPoisoned = true;
      return;
    }
    AddPoisonedSurface(surface);
    if (m_transition && m_transition->target.surface == surface)
      m_phase = VulkanPqSurfaceActivationPhase::POISONED;
  }

  //! Records the PQ protocol's first accepted present, not physical-current authority.
  [[nodiscard]] bool HasFirstPresentation(
      const VulkanPqSurfaceActivationIdentity& identity) const noexcept
  {
    return m_firstPresentSubmitted && *m_firstPresentSubmitted == identity;
  }

  //! True only when this exact surface/drawable already carries a committed linear SDR
  //! description with the same explicit reference white, no other description transition or
  //! unset settlement owns the surface, and the surface is not poisoned. The committed
  //! description may belong to another runtime (an abandoned successor or a swapchain
  //! realization of the same runtime): Wayland interprets the pixels identically, and the
  //! original record remains the one an SDR successor must unset.
  [[nodiscard]] bool CanReuseCommittedLinearSdrDescription(
      const VulkanPqSurfaceActivationIdentity& identity,
      uint32_t linearSdrReferenceWhiteNits) const noexcept
  {
    return identity.IsValid() && linearSdrReferenceWhiteNits != 0 && !m_transition &&
           !m_sdrDescriptionSettlement && !IsPoisonedSurface(identity.target.surface) &&
           m_firstPresentSubmitted &&
           m_firstPresentSubmitted->target.surface == identity.target.surface &&
           m_firstPresentSubmitted->target.drawable == identity.target.drawable &&
           m_committedLinearSdrReferenceWhiteNits == linearSdrReferenceWhiteNits;
  }

  [[nodiscard]] std::optional<uint32_t> CommittedLinearSdrReferenceWhiteNits(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    if (!SurfaceCarriesCommittedDescription(surface))
      return std::nullopt;
    return m_committedLinearSdrReferenceWhiteNits;
  }

  [[nodiscard]] bool ShouldDeferSurfaceCommit(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    if (m_globalCommitPoisoned || IsPoisonedSurface(surface))
      return true;
    return m_transition && m_transition->target.surface == surface &&
           (m_phase == VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
            m_phase == VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED);
  }

  [[nodiscard]] bool IsPoisonedSurface(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    return m_globalCommitPoisoned ||
           std::find(m_poisonedSurfaces.begin(), m_poisonedSurfaces.end(), surface) !=
           m_poisonedSurfaces.end();
  }

  void ForgetDestroyedSurface(KODI::WINDOWING::PresentationSurfaceIdentity surface) noexcept
  {
    std::erase(m_poisonedSurfaces, surface);
    if (m_transition && m_transition->target.surface == surface)
    {
      m_transition.reset();
      m_replacingUncommittedDescription = false;
    }
    if (m_firstPresentSubmitted && m_firstPresentSubmitted->target.surface == surface)
    {
      m_firstPresentSubmitted.reset();
      m_committedLinearSdrReferenceWhiteNits.reset();
    }
    if (m_sdrDescriptionSettlement && m_sdrDescriptionSettlement->surface == surface)
    {
      m_sdrDescriptionSettlement.reset();
      m_sdrDescriptionSettlementWitnessReleased = false;
    }
    if (!m_transition)
      m_phase = !m_poisonedSurfaces.empty()
                    ? VulkanPqSurfaceActivationPhase::POISONED
                    : (m_firstPresentSubmitted
                           ? VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED
                           : VulkanPqSurfaceActivationPhase::IDLE);
  }

  //! True while the last committed first-present on this exact wl_surface attached a PQ image
  //! description that no SDR successor has unset yet. Wayland keeps surface description state
  //! until it is replaced or unset; destroying the description object does not untag the surface.
  [[nodiscard]] bool SurfaceCarriesCommittedDescription(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    return surface.IsValid() && m_firstPresentSubmitted &&
           m_firstPresentSubmitted->target.surface == surface;
  }

  //! Records the one authorized unset immediately before the exact SDR WSI submission. The
  //! committed PQ fact remains live until matching compositor PRESENTED feedback arrives.
  [[nodiscard]] bool RecordDescriptionUnsetIssued(
      const VulkanSdrDescriptionSettlementIdentity& identity) noexcept
  {
    if (!CanRecordDescriptionUnsetIssued(identity))
      return false;
    if (m_sdrDescriptionSettlement)
      return *m_sdrDescriptionSettlement == identity;
    m_sdrDescriptionSettlement = identity;
    m_sdrDescriptionSettlementWitnessReleased = false;
    return true;
  }

  [[nodiscard]] bool CanRecordDescriptionUnsetIssued(
      const VulkanSdrDescriptionSettlementIdentity& identity) const noexcept
  {
    if (!identity.IsValid() || m_transition || IsPoisonedSurface(identity.surface))
      return false;
    if (m_sdrDescriptionSettlement)
      return m_sdrDescriptionSettlement->runtimeOwner == identity.runtimeOwner &&
             m_sdrDescriptionSettlement->runtimeGeneration == identity.runtimeGeneration &&
             m_sdrDescriptionSettlement->surface == identity.surface &&
             m_sdrDescriptionSettlement->drawable == identity.drawable &&
             m_sdrDescriptionSettlement->targetGeneration == identity.targetGeneration &&
             m_sdrDescriptionSettlement->swapchainGeneration == identity.swapchainGeneration;
    return SurfaceCarriesCommittedDescription(identity.surface);
  }

  //! A discarded or failed feedback attempt can be rebound to a later exact SDR image without
  //! issuing a second unset for the same PQ-to-SDR surface transition.
  [[nodiscard]] bool RebindDescriptionUnsetFeedback(
      const VulkanSdrDescriptionSettlementIdentity& identity) noexcept
  {
    if (!identity.IsValid() || !m_sdrDescriptionSettlement ||
        m_sdrDescriptionSettlement->runtimeOwner != identity.runtimeOwner ||
        m_sdrDescriptionSettlement->runtimeGeneration != identity.runtimeGeneration ||
        m_sdrDescriptionSettlement->surface != identity.surface ||
        m_sdrDescriptionSettlement->drawable != identity.drawable ||
        m_sdrDescriptionSettlement->targetGeneration != identity.targetGeneration ||
        m_sdrDescriptionSettlement->swapchainGeneration != identity.swapchainGeneration ||
        IsPoisonedSurface(identity.surface))
      return false;
    m_sdrDescriptionSettlement = identity;
    m_sdrDescriptionSettlementWitnessReleased = false;
    return true;
  }

  //! The exact submission that carried (or followed) a runtime-owned unset was not enqueued, so
  //! no compositor feedback will settle it. The marshalled unset remains pending surface state;
  //! the next exact SDR submission of the same runtime/target rebinds the witness without a
  //! second unset. Output-authority reservations keep their own witness in ColorManager.
  [[nodiscard]] bool ReleaseDescriptionUnsetWitness(
      const VulkanSdrDescriptionSettlementIdentity& identity) noexcept
  {
    if (!m_sdrDescriptionSettlement || *m_sdrDescriptionSettlement != identity)
      return false;
    m_sdrDescriptionSettlementWitnessReleased = true;
    return true;
  }

  [[nodiscard]] bool HasReleasedDescriptionUnsetWitness(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    return m_sdrDescriptionSettlement && m_sdrDescriptionSettlement->surface == surface &&
           m_sdrDescriptionSettlementWitnessReleased;
  }

  //! Transfer a discarded settlement witness to an exact later SDR
  //! target after independent retirement of the original target.
  //! The caller must first bind the new witness in ColorManager.
  [[nodiscard]] bool CanRebindRetiredDescriptionUnsetFeedback(
      const VulkanSdrDescriptionSettlementIdentity& identity,
      const KODI::VIDEO::PresentationTargetInstance& retired) const noexcept
  {
    using namespace KODI::VIDEO;

    if (!identity.IsValid() || !m_sdrDescriptionSettlement ||
        !retired.IsStructurallyValid() || m_transition ||
        IsPoisonedSurface(identity.surface))
      return false;

    const auto& previous = *m_sdrDescriptionSettlement;

    return retired.lifecycle == PresentationTargetLifecycle::TERMINAL &&
           retired.useAdmission == PresentationTargetUseAdmission::CLOSED &&
           retired.generation.value == previous.targetGeneration &&
           retired.identity.surface == previous.surface &&
           retired.identity.drawable == previous.drawable &&
           retired.identity.output.surfaceEncoding == OutputSurfaceEncoding::SDR &&
           identity.surface == previous.surface &&
           identity.drawable == previous.drawable &&
           identity.targetGeneration > previous.targetGeneration &&
           identity.feedbackId != previous.feedbackId;
  }

  [[nodiscard]] bool RebindRetiredDescriptionUnsetFeedback(
      const VulkanSdrDescriptionSettlementIdentity& identity,
      const KODI::VIDEO::PresentationTargetInstance& retired) noexcept
  {
    if (!CanRebindRetiredDescriptionUnsetFeedback(identity, retired))
      return false;

    m_sdrDescriptionSettlement = identity;
    m_sdrDescriptionSettlementWitnessReleased = false;
    return true;
  }

  //! Records that an SDR successor marshalled unset_image_description() for this exact surface.
  //! Like an attachment, it is double-buffered state carried by that successor's next commit.
  //! A later PQ candidate on the same surface must therefore arm and attach again.
  [[nodiscard]] bool MarkDescriptionUnset(
      const VulkanSdrDescriptionSettlementIdentity& identity) noexcept
  {
    if (!identity.IsValid() || m_transition || !m_sdrDescriptionSettlement ||
        *m_sdrDescriptionSettlement != identity || IsPoisonedSurface(identity.surface) ||
        !SurfaceCarriesCommittedDescription(identity.surface))
      return false;
    const auto oldPhase = m_phase;
    const auto previous = *m_firstPresentSubmitted;
    m_firstPresentSubmitted.reset();
    m_committedLinearSdrReferenceWhiteNits.reset();
    m_sdrDescriptionSettlement.reset();
    m_sdrDescriptionSettlementWitnessReleased = false;
    m_phase = m_poisonedSurfaces.empty() ? VulkanPqSurfaceActivationPhase::IDLE
                                         : VulkanPqSurfaceActivationPhase::POISONED;
    RecordTransition(KODI::UTILS::FlightEvent::REVOKE, previous, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool HasTransition() const noexcept { return m_transition.has_value(); }

  [[nodiscard]] bool HasOpenSdrDescriptionSettlement(
      KODI::WINDOWING::PresentationSurfaceIdentity surface) const noexcept
  {
    return m_sdrDescriptionSettlement && m_sdrDescriptionSettlement->surface == surface;
  }

  [[nodiscard]] std::optional<VulkanSdrDescriptionSettlementIdentity>
  SdrDescriptionSettlement() const noexcept
  {
    return m_sdrDescriptionSettlement;
  }

  [[nodiscard]] VulkanPqSurfaceActivationPhase Phase() const noexcept { return m_phase; }
  [[nodiscard]] const std::optional<VulkanPqSurfaceActivationIdentity>& Transition() const noexcept
  {
    return m_transition;
  }
  [[nodiscard]] const std::optional<VulkanPqSurfaceActivationIdentity>&
  FirstPresentationSubmitted() const noexcept
  {
    return m_firstPresentSubmitted;
  }

private:
  static void RecordTransition(KODI::UTILS::FlightEvent event,
                               const VulkanPqSurfaceActivationIdentity& identity,
                               VulkanPqSurfaceActivationPhase oldPhase,
                               VulkanPqSurfaceActivationPhase newPhase) noexcept
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, event,
        static_cast<uint16_t>(newPhase), 266,
        {identity.description.runtimeCandidate.value,
         identity.description.runtimeGeneration,
         identity.target.surface.generation,
         identity.target.drawable.value,
         identity.target.presentationGeneration,
         identity.target.swapchainGeneration,
         identity.description.outputPolicy.authorityIdentity,
         identity.description.outputPolicy.generation,
         identity.description.capabilityGeneration,
         static_cast<uint64_t>(oldPhase), static_cast<uint64_t>(newPhase), 1});
  }

  void AddPoisonedSurface(KODI::WINDOWING::PresentationSurfaceIdentity surface) noexcept
  {
    if (std::find(m_poisonedSurfaces.begin(), m_poisonedSurfaces.end(), surface) ==
        m_poisonedSurfaces.end())
    {
      try
      {
        m_poisonedSurfaces.push_back(surface);
      }
      catch (...)
      {
        // Losing the exact barrier is less safe than conservatively blocking commits globally.
        m_globalCommitPoisoned = true;
      }
    }
  }

  VulkanPqSurfaceActivationPhase m_phase{VulkanPqSurfaceActivationPhase::IDLE};
  std::optional<VulkanPqSurfaceActivationIdentity> m_transition;
  std::optional<VulkanPqSurfaceActivationIdentity> m_firstPresentSubmitted;
  std::optional<VulkanSdrDescriptionSettlementIdentity> m_sdrDescriptionSettlement;
  // Facts of the existing committed-description and unset-settlement records, not new phases.
  std::optional<uint32_t> m_committedLinearSdrReferenceWhiteNits;
  bool m_sdrDescriptionSettlementWitnessReleased{false};
  std::vector<KODI::WINDOWING::PresentationSurfaceIdentity> m_poisonedSurfaces;
  bool m_replacingUncommittedDescription{false};
  bool m_globalCommitPoisoned{false};
};
} // namespace KODI::RENDERING::VULKAN
