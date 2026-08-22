/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace KODI::VIDEO
{

/*!\brief Diagnostic-only explanation for a standalone render pass with no video draw. */
enum class PresentationCadenceNoDrawReason : uint8_t
{
  NONE,
  RENDERER_NOT_READY,
  AUTHORIZATION_INVALID,
  AUTHORIZATION_REVOKED,
  SURFACE_UNAVAILABLE,
  INVALID_FIELD_REALIZATION,
  TRANSACTION_UNAVAILABLE,
  LAYOUT_UNAVAILABLE,
  TARGET_UNAVAILABLE,
  REALIZATION_PRE_GPU_FAILURE,
  RENDER_NOT_READY,
  PRESENTER_REQUEST_INVALID,
  PRESENTER_LAYOUT_STALE,
  PRESENTER_AUTHORIZATION_REVOKED,
  PRESENTER_TARGET_STALE,
  PRESENTER_RESERVATION_UNAVAILABLE,
  PRESENTER_CONTEXT_UNAVAILABLE,
  PRESENTER_COMPLETION_UNAVAILABLE,
  PRESENTER_UNWRAP_FAILED,
  PRESENTER_DRAW_DECLINED,
  PRESENTER_SUBMISSION_DECLINED,
};

inline const char* PresentationCadenceNoDrawReasonName(PresentationCadenceNoDrawReason reason)
{
  switch (reason)
  {
    case PresentationCadenceNoDrawReason::NONE:
      return "NONE";
    case PresentationCadenceNoDrawReason::RENDERER_NOT_READY:
      return "RENDERER_NOT_READY";
    case PresentationCadenceNoDrawReason::AUTHORIZATION_INVALID:
      return "AUTHORIZATION_INVALID";
    case PresentationCadenceNoDrawReason::AUTHORIZATION_REVOKED:
      return "AUTHORIZATION_REVOKED";
    case PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE:
      return "SURFACE_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::INVALID_FIELD_REALIZATION:
      return "INVALID_FIELD_REALIZATION";
    case PresentationCadenceNoDrawReason::TRANSACTION_UNAVAILABLE:
      return "TRANSACTION_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::LAYOUT_UNAVAILABLE:
      return "LAYOUT_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::TARGET_UNAVAILABLE:
      return "TARGET_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::REALIZATION_PRE_GPU_FAILURE:
      return "REALIZATION_PRE_GPU_FAILURE";
    case PresentationCadenceNoDrawReason::RENDER_NOT_READY:
      return "RENDER_NOT_READY";
    case PresentationCadenceNoDrawReason::PRESENTER_REQUEST_INVALID:
      return "PRESENTER_REQUEST_INVALID";
    case PresentationCadenceNoDrawReason::PRESENTER_LAYOUT_STALE:
      return "PRESENTER_LAYOUT_STALE";
    case PresentationCadenceNoDrawReason::PRESENTER_AUTHORIZATION_REVOKED:
      return "PRESENTER_AUTHORIZATION_REVOKED";
    case PresentationCadenceNoDrawReason::PRESENTER_TARGET_STALE:
      return "PRESENTER_TARGET_STALE";
    case PresentationCadenceNoDrawReason::PRESENTER_RESERVATION_UNAVAILABLE:
      return "PRESENTER_RESERVATION_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::PRESENTER_CONTEXT_UNAVAILABLE:
      return "PRESENTER_CONTEXT_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::PRESENTER_COMPLETION_UNAVAILABLE:
      return "PRESENTER_COMPLETION_UNAVAILABLE";
    case PresentationCadenceNoDrawReason::PRESENTER_UNWRAP_FAILED:
      return "PRESENTER_UNWRAP_FAILED";
    case PresentationCadenceNoDrawReason::PRESENTER_DRAW_DECLINED:
      return "PRESENTER_DRAW_DECLINED";
    case PresentationCadenceNoDrawReason::PRESENTER_SUBMISSION_DECLINED:
      return "PRESENTER_SUBMISSION_DECLINED";
  }
  return "UNKNOWN";
}

enum class PresentationCadenceSlotState : uint8_t
{
  NONE,
  PRESENT_CURRENT,
  PRESENT_PAST,
};

inline const char* PresentationCadenceSlotStateName(PresentationCadenceSlotState state)
{
  switch (state)
  {
    case PresentationCadenceSlotState::NONE:
      return "NONE";
    case PresentationCadenceSlotState::PRESENT_CURRENT:
      return "PRESENT_CURRENT";
    case PresentationCadenceSlotState::PRESENT_PAST:
      return "PRESENT_PAST";
  }
  return "UNKNOWN";
}

struct PresentationCadenceSerials
{
  uint64_t renderLoopSerial{};
  uint64_t swapSerial{};
};

struct PresentationCadenceOwnership
{
  int currentIndex{-1};
  uint64_t currentGeneration{};
  PresentationCadenceSlotState currentState{PresentationCadenceSlotState::NONE};
  int pastIndex{-1};
  uint64_t pastGeneration{};
  PresentationCadenceSlotState pastState{PresentationCadenceSlotState::NONE};
};

struct PresentationCadenceSnapshot
{
  PresentationCadenceSerials serials;
  PresentationCadenceOwnership ownership;
  uint64_t videoDrawCountSincePreviousSwap{};
  uint64_t lastVideoDrawSwapSerial{};
  PresentationCadenceNoDrawReason lastNoDrawReason{PresentationCadenceNoDrawReason::NONE};
  uint64_t lastNoDrawRenderLoopSerial{};
  bool renderingVideo{};
  bool renderingVideoLayer{};
  bool hasRendered{};
};

/*!\brief Process-local, opt-in ledger joining the normal video and Wayland presentation paths.
 *
 * This type is deliberately diagnostic-only. It does not own a frame, authorize
 * presentation, or observe a native completion. Application::Render enables it
 * for one render pass; all other hot paths only read an atomic flag when it is
 * disabled.
 */
class CPresentationCadenceTrace final
{
public:
  [[nodiscard]] static bool IsEnabled() noexcept
  {
    return m_enabled.load(std::memory_order_relaxed);
  }

  [[nodiscard]] static PresentationCadenceSerials BeginRenderLoop() noexcept
  {
    const bool enabled = std::getenv("KODI_STAGE5_DIAGNOSTIC_PRESENTATION_CADENCE") != nullptr;
    m_enabled.store(enabled, std::memory_order_relaxed);
    if (!enabled)
      return {};

    const PresentationCadenceSerials serials{m_nextRenderLoopSerial.fetch_add(1) + 1,
                                              m_nextSwapSerial.fetch_add(1) + 1};
    m_renderLoopSerial.store(serials.renderLoopSerial, std::memory_order_relaxed);
    m_swapSerial.store(serials.swapSerial, std::memory_order_relaxed);
    m_lastNoDrawReason.store(static_cast<uint8_t>(PresentationCadenceNoDrawReason::NONE),
                             std::memory_order_relaxed);
    m_lastNoDrawRenderLoopSerial.store(0, std::memory_order_relaxed);
    return serials;
  }

  [[nodiscard]] static PresentationCadenceSerials CurrentSerials() noexcept
  {
    if (!IsEnabled())
      return {};
    return {m_renderLoopSerial.load(std::memory_order_relaxed),
            m_swapSerial.load(std::memory_order_relaxed)};
  }

  static void RecordOwnership(PresentationCadenceOwnership ownership) noexcept
  {
    if (!IsEnabled())
      return;
    m_currentIndex.store(ownership.currentIndex, std::memory_order_relaxed);
    m_currentGeneration.store(ownership.currentGeneration, std::memory_order_relaxed);
    m_currentState.store(static_cast<uint8_t>(ownership.currentState), std::memory_order_relaxed);
    m_pastIndex.store(ownership.pastIndex, std::memory_order_relaxed);
    m_pastGeneration.store(ownership.pastGeneration, std::memory_order_relaxed);
    m_pastState.store(static_cast<uint8_t>(ownership.pastState), std::memory_order_relaxed);
  }

  static void RecordApplicationState(bool renderingVideo,
                                     bool renderingVideoLayer,
                                     bool hasRendered) noexcept
  {
    if (!IsEnabled())
      return;
    m_renderingVideo.store(renderingVideo, std::memory_order_relaxed);
    m_renderingVideoLayer.store(renderingVideoLayer, std::memory_order_relaxed);
    m_hasRendered.store(hasRendered, std::memory_order_relaxed);
  }

  static void RecordVideoDraw() noexcept
  {
    if (!IsEnabled())
      return;
    m_videoDrawCountSincePreviousSwap.fetch_add(1, std::memory_order_relaxed);
    m_lastVideoDrawSwapSerial.store(m_swapSerial.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  }

  static void RecordNoDraw(PresentationCadenceNoDrawReason reason) noexcept
  {
    if (!IsEnabled())
      return;
    m_lastNoDrawReason.store(static_cast<uint8_t>(reason), std::memory_order_relaxed);
    m_lastNoDrawRenderLoopSerial.store(m_renderLoopSerial.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
  }

  [[nodiscard]] static PresentationCadenceSnapshot Snapshot() noexcept
  {
    if (!IsEnabled())
      return {};
    PresentationCadenceSnapshot snapshot;
    snapshot.serials = CurrentSerials();
    snapshot.ownership = {m_currentIndex.load(std::memory_order_relaxed),
                          m_currentGeneration.load(std::memory_order_relaxed),
                          static_cast<PresentationCadenceSlotState>(
                              m_currentState.load(std::memory_order_relaxed)),
                          m_pastIndex.load(std::memory_order_relaxed),
                          m_pastGeneration.load(std::memory_order_relaxed),
                          static_cast<PresentationCadenceSlotState>(
                              m_pastState.load(std::memory_order_relaxed))};
    snapshot.videoDrawCountSincePreviousSwap =
        m_videoDrawCountSincePreviousSwap.load(std::memory_order_relaxed);
    snapshot.lastVideoDrawSwapSerial =
        m_lastVideoDrawSwapSerial.load(std::memory_order_relaxed);
    snapshot.lastNoDrawReason = static_cast<PresentationCadenceNoDrawReason>(
        m_lastNoDrawReason.load(std::memory_order_relaxed));
    snapshot.lastNoDrawRenderLoopSerial =
        m_lastNoDrawRenderLoopSerial.load(std::memory_order_relaxed);
    snapshot.renderingVideo = m_renderingVideo.load(std::memory_order_relaxed);
    snapshot.renderingVideoLayer = m_renderingVideoLayer.load(std::memory_order_relaxed);
    snapshot.hasRendered = m_hasRendered.load(std::memory_order_relaxed);
    return snapshot;
  }

  [[nodiscard]] static bool IsZeroVideoDrawSwap(const PresentationCadenceSnapshot& snapshot,
                                                 bool videoPresentationBlocked) noexcept
  {
    return snapshot.videoDrawCountSincePreviousSwap == 0 && snapshot.renderingVideo &&
           !snapshot.renderingVideoLayer && !videoPresentationBlocked;
  }

  static void FinishSwap() noexcept
  {
    if (!IsEnabled())
      return;
    m_videoDrawCountSincePreviousSwap.store(0, std::memory_order_relaxed);
  }

  static void ResetForTesting() noexcept
  {
    m_enabled.store(false, std::memory_order_relaxed);
    m_nextRenderLoopSerial.store(0, std::memory_order_relaxed);
    m_nextSwapSerial.store(0, std::memory_order_relaxed);
    m_renderLoopSerial.store(0, std::memory_order_relaxed);
    m_swapSerial.store(0, std::memory_order_relaxed);
    m_videoDrawCountSincePreviousSwap.store(0, std::memory_order_relaxed);
    m_lastVideoDrawSwapSerial.store(0, std::memory_order_relaxed);
    m_lastNoDrawReason.store(static_cast<uint8_t>(PresentationCadenceNoDrawReason::NONE),
                             std::memory_order_relaxed);
    m_lastNoDrawRenderLoopSerial.store(0, std::memory_order_relaxed);
    m_currentIndex.store(-1, std::memory_order_relaxed);
    m_currentGeneration.store(0, std::memory_order_relaxed);
    m_currentState.store(static_cast<uint8_t>(PresentationCadenceSlotState::NONE),
                         std::memory_order_relaxed);
    m_pastIndex.store(-1, std::memory_order_relaxed);
    m_pastGeneration.store(0, std::memory_order_relaxed);
    m_pastState.store(static_cast<uint8_t>(PresentationCadenceSlotState::NONE),
                      std::memory_order_relaxed);
    m_renderingVideo.store(false, std::memory_order_relaxed);
    m_renderingVideoLayer.store(false, std::memory_order_relaxed);
    m_hasRendered.store(false, std::memory_order_relaxed);
  }

private:
  inline static std::atomic_bool m_enabled{false};
  inline static std::atomic_uint64_t m_nextRenderLoopSerial{0};
  inline static std::atomic_uint64_t m_nextSwapSerial{0};
  inline static std::atomic_uint64_t m_renderLoopSerial{0};
  inline static std::atomic_uint64_t m_swapSerial{0};
  inline static std::atomic_uint64_t m_videoDrawCountSincePreviousSwap{0};
  inline static std::atomic_uint64_t m_lastVideoDrawSwapSerial{0};
  inline static std::atomic_uint8_t m_lastNoDrawReason{
      static_cast<uint8_t>(PresentationCadenceNoDrawReason::NONE)};
  inline static std::atomic_uint64_t m_lastNoDrawRenderLoopSerial{0};
  inline static std::atomic_int m_currentIndex{-1};
  inline static std::atomic_uint64_t m_currentGeneration{0};
  inline static std::atomic_uint8_t m_currentState{
      static_cast<uint8_t>(PresentationCadenceSlotState::NONE)};
  inline static std::atomic_int m_pastIndex{-1};
  inline static std::atomic_uint64_t m_pastGeneration{0};
  inline static std::atomic_uint8_t m_pastState{
      static_cast<uint8_t>(PresentationCadenceSlotState::NONE)};
  inline static std::atomic_bool m_renderingVideo{false};
  inline static std::atomic_bool m_renderingVideoLayer{false};
  inline static std::atomic_bool m_hasRendered{false};
};

} // namespace KODI::VIDEO
