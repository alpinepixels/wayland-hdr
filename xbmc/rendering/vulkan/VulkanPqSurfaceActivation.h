#pragma once

#include "VulkanWaylandPresentationTarget.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "utils/FlightRecorder.h"

#include <algorithm>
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

  [[nodiscard]] bool MarkDescriptionMarshalled(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
        !m_transition || *m_transition != identity)
      return false;
    m_phase = VulkanPqSurfaceActivationPhase::DESCRIPTION_MARSHALLED;
    RecordTransition(KODI::UTILS::FlightEvent::STATE, identity, oldPhase, m_phase);
    return true;
  }

  [[nodiscard]] bool CancelBeforeMarshal(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (m_phase != VulkanPqSurfaceActivationPhase::ATTACHMENT_QUEUED ||
        !m_transition || *m_transition != identity)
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

  [[nodiscard]] bool MarkFirstPresentationSubmitted(
      const VulkanPqSurfaceActivationIdentity& identity) noexcept
  {
    const auto oldPhase = m_phase;
    if (!CanPresentFirst(identity, true))
      return false;
    m_firstPresentSubmitted = identity;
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
      m_transition.reset();
    if (m_firstPresentSubmitted && m_firstPresentSubmitted->target.surface == surface)
      m_firstPresentSubmitted.reset();
    if (!m_transition)
      m_phase = !m_poisonedSurfaces.empty()
                    ? VulkanPqSurfaceActivationPhase::POISONED
                    : (m_firstPresentSubmitted
                           ? VulkanPqSurfaceActivationPhase::FIRST_PRESENT_SUBMITTED
                           : VulkanPqSurfaceActivationPhase::IDLE);
  }

  [[nodiscard]] bool HasTransition() const noexcept { return m_transition.has_value(); }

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
  std::vector<KODI::WINDOWING::PresentationSurfaceIdentity> m_poisonedSurfaces;
  bool m_globalCommitPoisoned{false};
};
} // namespace KODI::RENDERING::VULKAN
