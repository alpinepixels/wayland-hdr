#include "VulkanRuntimeGenerationState.h"

#include <cassert>
#include <limits>

namespace KODI::RENDERING::VULKAN
{
bool VulkanRuntimeGenerationState::PublishInitial(uint64_t generation) noexcept
{
  const auto ticket = PrepareInitialPublication(generation);
  if (!ticket)
    return false;
  CommitPublication(*ticket);
  return true;
}

std::optional<VulkanRuntimeGenerationState::PublicationTicket>
VulkanRuntimeGenerationState::PrepareInitialPublication(uint64_t generation) noexcept
{
  return PreparePublication(generation, true);
}

std::optional<VulkanRuntimeGenerationState::PublicationTicket>
VulkanRuntimeGenerationState::PrepareReplacementPublication(uint64_t generation) noexcept
{
  return PreparePublication(generation, false);
}

std::optional<VulkanRuntimeGenerationState::PublicationTicket>
VulkanRuntimeGenerationState::PreparePublication(uint64_t generation, bool initial) noexcept
{
  const bool legalState = initial
                              ? (m_state == State::NO_RUNTIME || m_state == State::REALIZING)
                              : CandidateIsCurrent(generation);
  if (generation == 0 || !legalState || m_shutdownRequested || m_publicationTicket ||
      m_runtimeInstanceGeneration == std::numeric_limits<uint64_t>::max() ||
      m_nextPublicationTicket == std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  PublicationTicket ticket{++m_nextPublicationTicket, generation, initial};
  m_publicationTicket = ticket;
  return ticket;
}

bool VulkanRuntimeGenerationState::IsPublicationTicketCurrent(PublicationTicket ticket) const noexcept
{
  return ticket.IsValid() && m_publicationTicket && *m_publicationTicket == ticket;
}

void VulkanRuntimeGenerationState::CommitPublication(PublicationTicket ticket) noexcept
{
  assert(IsPublicationTicketCurrent(ticket));
  if (!IsPublicationTicketCurrent(ticket))
    return;

  m_admittedGeneration = ticket.drawableGeneration;
  m_latestRequestedGeneration = ticket.drawableGeneration;
  ++m_runtimeInstanceGeneration;
  m_state = State::ACTIVE;
  m_publicationTicket.reset();
}

void VulkanRuntimeGenerationState::CancelPublication(PublicationTicket ticket) noexcept
{
  if (IsPublicationTicketCurrent(ticket))
    m_publicationTicket.reset();
}

void VulkanRuntimeGenerationState::RequestShutdown() noexcept
{
  InvalidatePublicationTicket();
  m_shutdownRequested = true;
  if (m_state == State::ACTIVE)
    m_state = State::QUIESCING;
}

bool VulkanRuntimeGenerationState::BeginInitialRealization() noexcept
{
  if (m_state != State::NO_RUNTIME || m_shutdownRequested)
    return false;
  m_state = State::REALIZING;
  return true;
}

VulkanRuntimeGenerationState::Observation VulkanRuntimeGenerationState::Observe(
    uint64_t generation) noexcept
{
  InvalidatePublicationTicket();
  if (generation == 0 || m_shutdownRequested || m_state == State::UNAVAILABLE ||
      m_state == State::NO_RUNTIME)
    return Observation::REJECTED;

  m_latestRequestedGeneration = generation;
  if (m_state == State::ACTIVE)
  {
    if (generation == m_admittedGeneration)
      return Observation::CURRENT;
    m_state = State::QUIESCING;
    return Observation::QUIESCE_REQUIRED;
  }
  return Observation::PROGRESS_REQUIRED;
}

bool VulkanRuntimeGenerationState::RequestReplacement() noexcept
{
  InvalidatePublicationTicket();
  if (m_state != State::ACTIVE || m_shutdownRequested || m_admittedGeneration == 0)
    return false;
  m_latestRequestedGeneration = m_admittedGeneration;
  m_state = State::QUIESCING;
  return true;
}

bool VulkanRuntimeGenerationState::MarkQuiescent() noexcept
{
  InvalidatePublicationTicket();
  if (m_state != State::QUIESCING)
    return false;
  m_state = m_shutdownRequested ? State::NO_RUNTIME : State::REALIZING;
  return true;
}

bool VulkanRuntimeGenerationState::CandidateIsCurrent(uint64_t generation) const noexcept
{
  return generation != 0 && !m_shutdownRequested && m_state == State::REALIZING &&
         generation == m_latestRequestedGeneration;
}

void VulkanRuntimeGenerationState::CandidateBecameStale(uint64_t latestGeneration) noexcept
{
  InvalidatePublicationTicket();
  if (m_state != State::REALIZING || latestGeneration == 0)
    return;
  m_latestRequestedGeneration = latestGeneration;
}

bool VulkanRuntimeGenerationState::PublishReplacement(uint64_t generation) noexcept
{
  const auto ticket = PrepareReplacementPublication(generation);
  if (!ticket)
    return false;
  CommitPublication(*ticket);
  return true;
}

void VulkanRuntimeGenerationState::Fail() noexcept
{
  InvalidatePublicationTicket();
  if (m_state != State::NO_RUNTIME || m_runtimeInstanceGeneration != 0)
    m_state = m_shutdownRequested ? State::NO_RUNTIME : State::UNAVAILABLE;
}

bool VulkanRuntimeGenerationState::CanBeginRender(uint64_t currentGeneration) const noexcept
{
  return !m_shutdownRequested && m_state == State::ACTIVE && currentGeneration != 0 &&
         currentGeneration == m_admittedGeneration &&
         currentGeneration == m_latestRequestedGeneration;
}
} // namespace KODI::RENDERING::VULKAN
