/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{
struct IsolatedTargetPhysicalIdentity
{
  uint32_t physicalTargetId{};
  uint64_t allocationGeneration{};

  [[nodiscard]] bool IsValid() const { return physicalTargetId != 0 && allocationGeneration != 0; }
  [[nodiscard]] bool operator==(const IsolatedTargetPhysicalIdentity& other) const
  {
    return physicalTargetId == other.physicalTargetId &&
           allocationGeneration == other.allocationGeneration;
  }
  [[nodiscard]] bool operator!=(const IsolatedTargetPhysicalIdentity& other) const
  {
    return !(*this == other);
  }
};

enum class IsolatedTargetReservationStatus
{
  ACCEPTED,
  CAPACITY_EXHAUSTED,
  ALLOCATION_FAILED,
  INVALID_REQUEST,
};

struct IsolatedTargetReservation
{
  IsolatedTargetReservationStatus status{IsolatedTargetReservationStatus::INVALID_REQUEST};
  IsolatedTargetPhysicalIdentity physical;
  LibplaceboRenderTargetResource* target{};
  RendererSlotHandle slot;
  VideoPictureIdentity presentation;
  RendererFieldRealizationIdentity field;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == IsolatedTargetReservationStatus::ACCEPTED && physical.IsValid() &&
           target != nullptr && slot.IsValid() && presentation.IsPresentationAdmissible() &&
           field.IsValid();
  }
};

struct IsolatedTargetRepeatView
{
  LibplaceboRenderTargetResource* target{};
  RendererWorkIdentity work;
  IsolatedTargetPhysicalIdentity physical;

  [[nodiscard]] bool IsValid() const
  {
    return target != nullptr && work.IsValid() && physical.IsValid();
  }
};

/*! \brief Bounded physical target owner for standalone candidate and stable output.
 *
 * A target allocation is exclusive to one exact work. A promoted stable target
 * is read-repeatable but cannot be reserved for a newer render until it has
 * been demoted and all exact producer/presenter completions are terminal.
 */
class CLibplaceboIsolatedTargetPool
{
public:
  using TargetFactory = std::function<std::unique_ptr<LibplaceboRenderTargetResource>()>;
  using TargetRetirer =
      std::function<LibplaceboRenderTargetStatus(LibplaceboRenderTargetResource&)>;

  explicit CLibplaceboIsolatedTargetPool(uint32_t capacity) : m_capacity(capacity) {}

  [[nodiscard]] IsolatedTargetReservation Reserve(const RendererSlotHandle& slot,
                                                   const VideoPictureIdentity& presentation,
                                                   RendererFieldRealizationIdentity field,
                                                   const TargetFactory& factory);
  [[nodiscard]] bool Commit(const IsolatedTargetReservation& reservation,
                            const RendererWorkIdentity& work);
  [[nodiscard]] bool PromoteStable(const RendererWorkIdentity& work);
  void InvalidateStable(const RendererWorkIdentity& work);
  void MarkPresentationUse(const RendererWorkIdentity& work);
  void Cancel(const IsolatedTargetReservation& reservation);
  void RequestRelease(const RendererSlotHandle& slot);
  void RequestReleaseAll();
  void Reclaim(const GraphicsExecutionContextIdentity& context);
  [[nodiscard]] LibplaceboRenderTargetResource* Find(const RendererWorkIdentity& work) const;
  [[nodiscard]] std::optional<IsolatedTargetPhysicalIdentity> Physical(
      const RendererWorkIdentity& work) const;
  [[nodiscard]] std::optional<IsolatedTargetRepeatView> FindRepeatable(
      const RendererSlotHandle& slot,
      const RenderFrameHandle& frame,
      const VideoPictureIdentity& presentation,
      RendererFieldRealizationIdentity field) const;
  [[nodiscard]] bool HasUnresolved() const;
  [[nodiscard]] bool RetireAll(const TargetRetirer& retire);
  [[nodiscard]] std::vector<PresentationTargetRealizationObservation>
  ObserveRealizations(const PresentationTargetRealizationBinding& binding) const;
  [[nodiscard]] uint32_t Capacity() const { return m_capacity; }

private:
  enum class State { FREE, RESERVED, CANDIDATE, STABLE, RELEASE_REQUESTED };
  struct Entry
  {
    IsolatedTargetPhysicalIdentity physical;
    std::unique_ptr<LibplaceboRenderTargetResource> target;
    State state{State::FREE};
    RendererSlotHandle slot;
    VideoPictureIdentity presentation;
    RendererFieldRealizationIdentity field;
    std::optional<RendererWorkIdentity> work;
    bool presentationSubmitted{};
    bool releaseRequested{};
    bool producerCompletionLogged{};
    bool presentationCompletionLogged{};
  };

  [[nodiscard]] Entry* FindReservation(const IsolatedTargetReservation& reservation);
  std::vector<Entry> m_entries;
  uint32_t m_capacity{};
  uint32_t m_nextPhysicalTargetId{};
};
} // namespace KODI::VIDEO::LIBPLACEBO
