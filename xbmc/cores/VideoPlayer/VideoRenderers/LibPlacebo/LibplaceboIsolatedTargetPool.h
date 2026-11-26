/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"

#include <cstdint>
#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class IsolatedTargetReservationStatus
{
  ACCEPTED,
  CAPACITY_EXHAUSTED,
  ALLOCATION_FAILED,
  INVALID_REQUEST,
};

enum class StableTargetPromotionPolicy
{
  REPLACE_PREVIOUS,
  RETAIN_PREVIOUS,
};

struct IsolatedTargetReservation
{
  IsolatedTargetReservationStatus status{IsolatedTargetReservationStatus::INVALID_REQUEST};
  LibplaceboRenderTargetIdentity targetIdentity;
  LibplaceboRenderTargetResource* target{};
  RendererSlotHandle slot;
  VideoPictureIdentity presentation;
  RendererFieldRealizationIdentity field;
  std::optional<PresentationTargetUseCorrelation> targetUse;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == IsolatedTargetReservationStatus::ACCEPTED && targetIdentity.IsValid() &&
           target != nullptr && slot.IsValid() && presentation.IsPresentationAdmissible() &&
           field.IsValid();
  }
};

struct IsolatedTargetRepeatView
{
  LibplaceboRenderTargetResource* target{};
  RendererWorkIdentity work;
  LibplaceboRenderTargetIdentity targetIdentity;

  [[nodiscard]] bool IsValid() const
  {
    return target != nullptr && work.IsValid() && targetIdentity.IsValid();
  }
};

/*! \brief Bounded physical target owner for standalone candidate and stable output.
 *
 * A target allocation is exclusive to one exact work. The default promotion
 * policy replaces the previous stable target; Vulkan may explicitly retain
 * multiple stable targets until their exact presentation lifetimes retire.
 * In either case an allocation remains unavailable until all exact
 * producer/presenter uses are terminal.
 */
class CLibplaceboIsolatedTargetPool
{
public:
  using TargetFactory = std::function<std::unique_ptr<LibplaceboRenderTargetResource>()>;
  using TargetRetirer =
      std::function<LibplaceboRenderTargetStatus(LibplaceboRenderTargetResource&)>;

  explicit CLibplaceboIsolatedTargetPool(uint32_t capacity);

  [[nodiscard]] IsolatedTargetReservation Reserve(const RendererSlotHandle& slot,
                                                   const VideoPictureIdentity& presentation,
                                                   RendererFieldRealizationIdentity field,
                                                   const TargetFactory& factory,
                                                   std::optional<PresentationTargetUseCorrelation>
                                                       targetUse = std::nullopt);
  [[nodiscard]] bool Commit(const IsolatedTargetReservation& reservation,
                            const RendererWorkIdentity& work);
  [[nodiscard]] bool PromoteStable(
      const RendererWorkIdentity& work,
      StableTargetPromotionPolicy policy = StableTargetPromotionPolicy::REPLACE_PREVIOUS);
  void InvalidateStable(const RendererWorkIdentity& work);
  void MarkPresentationUse(const RendererWorkIdentity& work);
  [[nodiscard]] bool RequestRelease(const RendererWorkIdentity& work);
  void Cancel(const IsolatedTargetReservation& reservation);
  void RequestRelease(const RendererSlotHandle& slot);
  void RequestReleaseAll();
  void RequestReleaseForTarget(const PresentationTargetUseCorrelation& target);
  [[nodiscard]] bool HasUnresolvedForTarget(const PresentationTargetUseCorrelation& target) const;
  [[nodiscard]] bool MatchesTargetUse(const RendererWorkIdentity& work,
                                      const PresentationTargetUseCorrelation& target) const;
  void Reclaim(const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetResource* Find(const RendererWorkIdentity& work) const;
  [[nodiscard]] std::optional<LibplaceboRenderTargetIdentity> TargetIdentity(
      const RendererWorkIdentity& work) const;
  [[nodiscard]] std::optional<IsolatedTargetRepeatView> FindRepeatable(
      const RendererSlotHandle& slot,
      const RenderFrameHandle& frame,
      const VideoPictureIdentity& presentation,
      RendererFieldRealizationIdentity field,
      std::optional<PresentationTargetUseCorrelation> targetUse = std::nullopt) const;
  [[nodiscard]] bool HasUnresolved() const;
  [[nodiscard]] bool RetireAll(const TargetRetirer& retire);
  [[nodiscard]] std::vector<PresentationTargetRealizationObservation>
  ObserveRealizations(const PresentationTargetRealizationBinding& binding) const;
  [[nodiscard]] uint32_t Capacity() const { return m_capacity; }
  //! Read-only bounded census used only when a reservation exhausts the pool.
  void RecordCapacitySnapshot(const std::array<uint64_t, 12>& attemptIdentity) const noexcept;
  [[nodiscard]] uint64_t DiagnosticIdentity() const noexcept { return m_diagnosticIdentity; }

private:
  enum class State { FREE, RESERVED, CANDIDATE, STABLE, RELEASE_REQUESTED };
  struct Entry
  {
    LibplaceboRenderTargetIdentity targetIdentity;
    std::unique_ptr<LibplaceboRenderTargetResource> target;
    State state{State::FREE};
    RendererSlotHandle slot;
    VideoPictureIdentity presentation;
    RendererFieldRealizationIdentity field;
    std::optional<RendererWorkIdentity> work;
    std::optional<PresentationTargetUseCorrelation> targetUse;
    bool presentationSubmitted{};
    bool releaseRequested{};
    bool producerCompletionLogged{};
    bool presentationCompletionLogged{};
  };

  [[nodiscard]] Entry* FindReservation(const IsolatedTargetReservation& reservation);
  std::vector<Entry> m_entries;
  uint32_t m_capacity{};
  uint64_t m_diagnosticIdentity{};
};
// Standalone OpenGL's common-generation participation is independent of the
// physical allocation lifetime. Native work is admitted only against the
// exact current binding; retirement requests close only that generation.
// The context owner publishes completion after the correlated pool uses drain.
class CStandalonePresentationRealizations
{
public:
  void Bind(const PresentationTargetRealizationBinding& binding,
            const PresentationTargetCoordinatorSnapshot& roles);
  [[nodiscard]] std::optional<PresentationTargetRealizationBinding> Current() const;
  [[nodiscard]] bool Admit(const PresentationTargetUseCorrelation& target,
                           const PresentationTargetCoordinatorSnapshot& roles);
  [[nodiscard]] bool IsOpen(const PresentationTargetUseCorrelation& target) const;
  [[nodiscard]] PresentationTargetRealizationRetirementRequestResult Request(
      const PresentationTargetUseCorrelation& target,
      const PresentationTargetCoordinatorSnapshot& roles);
  [[nodiscard]] std::vector<PresentationTargetUseCorrelation> Pending() const;
  void ObserveDrained(const PresentationTargetUseCorrelation& target,
                      const CLibplaceboIsolatedTargetPool& pool);
  [[nodiscard]] PresentationTargetRealizationRetirementObservation Observe(
      const PresentationTargetUseCorrelation& target) const;
  [[nodiscard]] std::vector<PresentationTargetRealizationBinding> Bindings(
      const PresentationTargetCoordinatorSnapshot& roles) const;

private:
  struct Entry
  {
    PresentationTargetRealizationBinding binding;
    bool admitted{};
    bool requested{};
    bool complete{};
  };
  mutable std::mutex m_mutex;
  std::vector<Entry> m_entries;
  std::optional<PresentationTargetUseCorrelation> m_current;
};
} // namespace KODI::VIDEO::LIBPLACEBO
