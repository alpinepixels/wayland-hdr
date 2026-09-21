#pragma once

#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{
//! Owner-thread state for replacing a native runtime after drawable changes.
//!
//! This object contains no Vulkan handles and performs no lifecycle side effects. The
//! window-system owner uses it to make the same admission/publication decisions that are
//! exercised by deterministic tests.
class VulkanRuntimeGenerationState final
{
public:
  enum class State
  {
    NO_RUNTIME,
    ACTIVE,
    QUIESCING,
    REALIZING,
    UNAVAILABLE,
  };

  enum class Observation
  {
    CURRENT,
    QUIESCE_REQUIRED,
    PROGRESS_REQUIRED,
    REJECTED,
  };

  struct PublicationTicket
  {
    uint64_t ticket{};
    uint64_t drawableGeneration{};
    bool initial{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return ticket != 0 && drawableGeneration != 0;
    }
    friend bool operator==(const PublicationTicket&, const PublicationTicket&) = default;
  };

  [[nodiscard]] bool PublishInitial(uint64_t generation) noexcept;
  [[nodiscard]] std::optional<PublicationTicket> PrepareInitialPublication(
      uint64_t generation) noexcept;
  [[nodiscard]] std::optional<PublicationTicket> PrepareReplacementPublication(
      uint64_t generation) noexcept;
  [[nodiscard]] bool IsPublicationTicketCurrent(PublicationTicket ticket) const noexcept;
  void CommitPublication(PublicationTicket ticket) noexcept;
  void CancelPublication(PublicationTicket ticket) noexcept;
  [[nodiscard]] bool BeginInitialRealization() noexcept;
  [[nodiscard]] Observation Observe(uint64_t generation) noexcept;
  [[nodiscard]] bool RequestReplacement() noexcept;
  [[nodiscard]] bool MarkQuiescent() noexcept;
  [[nodiscard]] bool CandidateIsCurrent(uint64_t generation) const noexcept;
  void CandidateBecameStale(uint64_t latestGeneration) noexcept;
  [[nodiscard]] bool PublishReplacement(uint64_t generation) noexcept;
  void Fail() noexcept;
  void RequestShutdown() noexcept;
  void FinishShutdown() noexcept
  {
    m_publicationTicket.reset();
    m_state = State::NO_RUNTIME;
  }
  void ResetShutdown() noexcept
  {
    if (m_state == State::NO_RUNTIME)
    {
      m_shutdownRequested = false;
      m_publicationTicket.reset();
    }
  }
  void BeginRealization() noexcept
  {
    if (!m_shutdownRequested)
    {
      m_publicationTicket.reset();
      m_state = State::REALIZING;
    }
  }
  [[nodiscard]] bool ShutdownRequested() const noexcept { return m_shutdownRequested; }
  [[nodiscard]] bool CanBeginRender(uint64_t currentGeneration) const noexcept;
  [[nodiscard]] State CurrentState() const noexcept { return m_state; }
  [[nodiscard]] uint64_t AdmittedGeneration() const noexcept { return m_admittedGeneration; }
  [[nodiscard]] uint64_t LatestRequestedGeneration() const noexcept
  {
    return m_latestRequestedGeneration;
  }
  [[nodiscard]] uint64_t RuntimeInstanceGeneration() const noexcept
  {
    return m_runtimeInstanceGeneration;
  }

private:
  [[nodiscard]] std::optional<PublicationTicket> PreparePublication(uint64_t generation,
                                                                    bool initial) noexcept;
  void InvalidatePublicationTicket() noexcept { m_publicationTicket.reset(); }

  State m_state{State::NO_RUNTIME};
  uint64_t m_admittedGeneration{};
  uint64_t m_latestRequestedGeneration{};
  uint64_t m_runtimeInstanceGeneration{};
  uint64_t m_nextPublicationTicket{};
  std::optional<PublicationTicket> m_publicationTicket;
  bool m_shutdownRequested{};
};
} // namespace KODI::RENDERING::VULKAN
