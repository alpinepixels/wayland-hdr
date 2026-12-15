#pragma once

#include "VulkanPqPresentationRpuEvidence.h"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <deque>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
//! Owner-thread, value-only correlation of an accepted PQ submission with native feedback.
//! No target leases, WSI authority, or additional presentation ownership are retained.
class VulkanPqPresentationRpuFeedbackJoin final
{
public:
  struct Presented
  {
    VulkanPqPresentationRpuEvidence evidence;
    uint64_t surfaceGeneration{};
  };

  [[nodiscard]] bool RecordSubmitted(VulkanPqPresentationRpuEvidence evidence,
                                      uint64_t surfaceGeneration) noexcept
  {
    if (!evidence.IsValid() || surfaceGeneration == 0 ||
        (evidence.directOutput &&
         evidence.directOutput->directOutput->surfaceGeneration != surfaceGeneration) ||
        std::any_of(m_pending.begin(), m_pending.end(), [&](const Entry& entry) {
          return entry.evidence.feedbackId == evidence.feedbackId;
        }))
      return false;
    // Fail closed rather than evict an older attempt whose feedback has not arrived.
    if (m_pending.size() >= 64)
      return false;
    m_pending.push_back({std::move(evidence), surfaceGeneration});
    return true;
  }

  //! Consume a terminal callback exactly once. Only the existing permit authority can
  //! promote source execution evidence to a compositor-presented observation.
  [[nodiscard]] std::optional<Presented> Consume(uint64_t feedbackId,
                                                  uint64_t surfaceGeneration,
                                                  bool exactPermitMatched,
                                                  bool compositorPresented) noexcept
  {
    auto it = std::find_if(m_pending.begin(), m_pending.end(), [&](const Entry& entry) {
      return entry.evidence.feedbackId == feedbackId;
    });
    if (it == m_pending.end())
      return std::nullopt;
    Entry entry = std::move(*it);
    m_pending.erase(it);
    if (surfaceGeneration == 0 || entry.surfaceGeneration != surfaceGeneration)
      return std::nullopt;
    const auto admitted = entry.evidence.directOutput
        ? entry.evidence.ResolveDirectPresented(feedbackId, *entry.evidence.directOutput,
                                               exactPermitMatched, compositorPresented)
        : entry.evidence.ResolvePresented(feedbackId, entry.evidence.outputHandle,
              entry.evidence.outputPublicationGeneration, exactPermitMatched, compositorPresented);
    if (!admitted)
      return std::nullopt;
    return Presented{std::move(entry.evidence), surfaceGeneration};
  }

  void Reset() noexcept { m_pending.clear(); }
  [[nodiscard]] size_t PendingCount() const noexcept { return m_pending.size(); }

private:
  struct Entry
  {
    VulkanPqPresentationRpuEvidence evidence;
    uint64_t surfaceGeneration{};
  };
  std::deque<Entry> m_pending;
};
} // namespace KODI::RENDERING::VULKAN
