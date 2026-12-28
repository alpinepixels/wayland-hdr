/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/PresentationPhase.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <limits>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class PresentationMscState
{
  FIRST,
  ADVANCED,
  DUPLICATE,
  REGRESSED,
};

struct PresentationMscUpdate
{
  PresentationMscState state;
  uint64_t vblanks;
};

// MSC is a monotonically increasing presentation sequence for a sync output.
// Zero is also the protocol's unsupported/unknown value, so the first sample
// establishes a baseline and contributes one observed presentation.
constexpr PresentationMscUpdate EvaluatePresentationMsc(uint64_t current, uint64_t previous)
{
  if (previous == 0)
    return {PresentationMscState::FIRST, 1};
  if (current == previous)
    return {PresentationMscState::DUPLICATE, 0};
  if (current < previous)
    return {PresentationMscState::REGRESSED, 0};
  return {PresentationMscState::ADVANCED, current - previous};
}

// Map a timestamp in the compositor's declared clock domain to Kodi's host
// counter domain using a bracketed simultaneous sample. Wayland timestamps
// and host counters must not be compared by their absolute values.
inline std::optional<int64_t> MapPresentationTimestampToHostCounter(
    const timespec& presentationTime,
    const timespec& sampledPresentationClock,
    int64_t hostBeforeSample,
    int64_t hostAfterSample)
{
  const auto toNanoseconds = [](const timespec& value) -> std::optional<int64_t>
  {
    constexpr int64_t nsPerSecond = 1'000'000'000;
    if (value.tv_sec < 0 || value.tv_nsec < 0 || value.tv_nsec >= nsPerSecond ||
        static_cast<uint64_t>(value.tv_sec) >
            static_cast<uint64_t>((std::numeric_limits<int64_t>::max() - value.tv_nsec) /
                                  nsPerSecond))
    {
      return std::nullopt;
    }
    return static_cast<int64_t>(value.tv_sec) * nsPerSecond + value.tv_nsec;
  };

  if (hostAfterSample < hostBeforeSample)
    return std::nullopt;

  const auto presentationNs = toNanoseconds(presentationTime);
  const auto sampledNs = toNanoseconds(sampledPresentationClock);
  if (!presentationNs || !sampledNs)
    return std::nullopt;

  const int64_t hostMidpoint = hostBeforeSample + (hostAfterSample - hostBeforeSample) / 2;
  const int64_t delta = *presentationNs - *sampledNs;
  if ((delta > 0 && hostMidpoint > std::numeric_limits<int64_t>::max() - delta) ||
      (delta < 0 && hostMidpoint < std::numeric_limits<int64_t>::min() - delta))
  {
    return std::nullopt;
  }
  return hostMidpoint + delta;
}

// One presented vblank reported by presentation feedback, in the compositor's declared clock.
struct PresentedVblankSample
{
  int64_t presentedNs{0};
  int64_t refreshNs{0};
};

// Display latency, in nanoseconds from nowNs, to the middle of the refresh in which a submission
// made now is expected to be shown.
//
// A render owner that runs several passes per refresh must not let the instant of a pass decide
// which frame is shown: the frame is shown at a vblank, not when the pass ran. The expected vblank
// is the one on the presented grid nearest to now plus the measured submission-to-display
// latency, so every pass within the same refresh yields the same target. Targeting the middle of
// that refresh keeps content whose timestamps fall exactly on vblanks half a refresh away from the
// selection boundary, instead of on it.
//
// Returns nullopt when the sample cannot anchor: no refresh interval, no presented time, or a
// sample older than maximumSampleAgeNs (presentation stopped, so the grid is no longer observed).
inline std::optional<int64_t> ComputeVblankAnchoredDisplayLatencyNs(
    const PresentedVblankSample& sample,
    int64_t nowNs,
    int64_t measuredLatencyNs,
    int64_t maximumSampleAgeNs)
{
  if (sample.refreshNs <= 0 || sample.presentedNs <= 0 || maximumSampleAgeNs <= 0)
    return std::nullopt;
  if (nowNs - sample.presentedNs > maximumSampleAgeNs)
    return std::nullopt;

  const int64_t latencyNs = measuredLatencyNs > 0 ? measuredLatencyNs : 0;
  const int64_t offset = nowNs + latencyNs - sample.presentedNs;
  // Nearest vblank: floor((offset + refresh / 2) / refresh), correct for negative offsets.
  const int64_t shifted = offset + sample.refreshNs / 2;
  int64_t vblanks = shifted / sample.refreshNs;
  if (shifted % sample.refreshNs != 0 && shifted < 0)
    --vblanks;
  const int64_t targetNs =
      sample.presentedNs + vblanks * sample.refreshNs + sample.refreshNs / 2;
  return targetNs - nowNs;
}

// With FIFO presentation and no commit-time request, a presentation is shown on the first vblank
// whose compositor latch comes after its submission; the latch precedes each vblank by a lead the
// compositor chooses. Returns the first vblank on the presented grid that a submission made
// submitMarginNs from now can still reach. Nullopt under the same rules as the anchored latency.
inline std::optional<int64_t> ComputeLatchTargetedVblankNs(const PresentedVblankSample& sample,
                                                           int64_t nowNs,
                                                           int64_t requiredLeadNs,
                                                           int64_t submitMarginNs,
                                                           int64_t maximumSampleAgeNs)
{
  if (sample.refreshNs <= 0 || sample.presentedNs <= 0 || maximumSampleAgeNs <= 0)
    return std::nullopt;
  if (nowNs - sample.presentedNs > maximumSampleAgeNs)
    return std::nullopt;

  const int64_t earliest =
      nowNs + std::max<int64_t>(submitMarginNs, 0) + std::max<int64_t>(requiredLeadNs, 0);
  const int64_t offset = earliest - sample.presentedNs;
  // Smallest k with presentedNs + k * refreshNs >= earliest (ceiling, correct for negatives).
  int64_t vblanks = offset / sample.refreshNs;
  if (offset > 0 && offset % sample.refreshNs != 0)
    ++vblanks;
  return sample.presentedNs + vblanks * sample.refreshNs;
}

// Release the selected output no later than the learned latch minus the
// submission reserve. Keep the existing post-vblank phase when it fits, or
// when no lead has been learned. This is a dispatch deadline, not evidence
// of GPU completion or a promise that the compositor will hit the target.
// Preparation is a prediction, not presentation or resource authority. An unlearned
// adoption path never shortens the existing conservative estimate.
constexpr int64_t SelectPreparationEstimateNs(int64_t conservativeNs,
                                              int64_t adoptedNs,
                                              bool exactPreparedHead)
{
  return exactPreparedHead && adoptedNs > 0 ? adoptedNs : conservativeNs;
}

constexpr int64_t UpdatePreparationEstimateNs(int64_t learnedNs, int64_t sampleNs)
{
  return sampleNs >= learnedNs ? sampleNs : learnedNs - (learnedNs - sampleNs) / 32;
}

// Preparation time of the direct write route, learned from its own samples only. A direct write
// starts at selection, so a one-off GPU cost (a scene cut after black, a decode burst) is paid by
// the frame that incurs it. Planning every later frame with that cost would hold each of them a
// refresh longer than the source allows. Plan with the second-highest of the last four samples:
// a single spike is ignored, a sustained rise is adopted within two samples, and alternating
// slow and fast writes still raise the estimate. With one sample, that sample.
class DirectPreparationWindow
{
public:
  static constexpr std::size_t SIZE = 4;

  constexpr void Observe(int64_t sampleNs)
  {
    if (sampleNs <= 0)
      return;
    m_samples[m_next] = sampleNs;
    m_next = (m_next + 1) % SIZE;
    if (m_count < SIZE)
      ++m_count;
  }

  [[nodiscard]] constexpr int64_t EstimateNs() const
  {
    int64_t highest = 0;
    int64_t second = 0;
    for (std::size_t i = 0; i < m_count; ++i)
    {
      const int64_t value = m_samples[i];
      if (value > highest)
      {
        second = highest;
        highest = value;
      }
      else if (value > second)
        second = value;
    }
    return m_count < 2 ? highest : second;
  }

private:
  std::array<int64_t, SIZE> m_samples{};
  std::size_t m_next{0};
  std::size_t m_count{0};
};

// The estimate a selection plans with. An exact prepared head keeps its adoption estimate; a head
// the direct route will write plans with the direct route's own estimate once learned; everything
// else keeps the conservative estimate unchanged.
constexpr int64_t SelectPlanningPreparationEstimateNs(int64_t conservativeNs,
                                                      int64_t adoptedNs,
                                                      int64_t directNs,
                                                      bool exactPreparedHead,
                                                      bool directHead)
{
  if (exactPreparedHead && adoptedNs > 0)
    return adoptedNs;
  if (directHead && directNs > 0)
    return directNs;
  return conservativeNs;
}

constexpr int64_t ComputeVideoLatchReleaseNs(int64_t targetVblankNs,
                                             int64_t refreshNs,
                                             int64_t learnedLeadNs,
                                             int64_t submitReserveNs)
{
  constexpr int64_t RELEASE_AFTER_VBLANK_NS = 200'000;
  const int64_t legacyLeadNs = refreshNs - RELEASE_AFTER_VBLANK_NS;
  const int64_t releaseLeadNs =
      learnedLeadNs > 0
          ? std::max(legacyLeadNs, learnedLeadNs +
                                       std::max<int64_t>(submitReserveNs, 0))
          : legacyLeadNs;
  return targetVblankNs - releaseLeadNs;
}

inline bool IsEarlierReadyVideoMediaDue(double mediaDueInUs, int64_t timeToTargetNs)
{
  constexpr double CLOCK_GUARD_US = 1000.0;
  return std::isfinite(mediaDueInUs) && timeToTargetNs > 0 &&
         mediaDueInUs + CLOCK_GUARD_US <= static_cast<double>(timeToTargetNs) / 1000.0;
}

// An exact, already-ready CURRENT can recover any earlier grid point that
// satisfies BOTH the existing release phase and the guarded media due time.
// No change to the lead estimator, release policy, or presentation authority.
inline std::optional<int64_t> ComputeEarliestReadyVideoTargetNs(
    const PresentedVblankSample& sample,
    int64_t nowNs,
    int64_t originalTargetNs,
    int64_t learnedLeadNs,
    int64_t submitReserveNs,
    int64_t maximumSampleAgeNs,
    double mediaDueInUs)
{
  constexpr int64_t GRID_GUARD_NS = 500'000;
  if (sample.refreshNs <= 2 * GRID_GUARD_NS || sample.presentedNs <= 0 ||
      nowNs < sample.presentedNs || nowNs - sample.presentedNs > maximumSampleAgeNs ||
      originalTargetNs <= nowNs || learnedLeadNs <= 0 ||
      submitReserveNs <= 0)
    return std::nullopt;
  const int64_t offset = originalTargetNs - sample.presentedNs;
  const int64_t gridIndex = (offset + sample.refreshNs / 2) / sample.refreshNs;
  const int64_t aligned = sample.presentedNs + gridIndex * sample.refreshNs;
  if (std::abs(aligned - originalTargetNs) > GRID_GUARD_NS || gridIndex < 2)
    return std::nullopt;
  const int64_t last = aligned - sample.refreshNs;
  // Prove a media-eligible earlier target exists before converting the media
  // duration to integer nanoseconds. This also rejects nonfinite due times.
  if (!IsEarlierReadyVideoMediaDue(mediaDueInUs, last - nowNs))
    return std::nullopt;
  const int64_t releaseLeadNs =
      -ComputeVideoLatchReleaseNs(0, sample.refreshNs, learnedLeadNs, submitReserveNs);
  const double guardedMediaNs = (mediaDueInUs + 1000.0) * 1000.0;
  const int64_t requiredNs = guardedMediaNs > static_cast<double>(releaseLeadNs)
                                 ? static_cast<int64_t>(std::ceil(guardedMediaNs))
                                 : releaseLeadNs;
  const auto candidate = ComputeLatchTargetedVblankNs(sample, nowNs, requiredNs, 0,
                                                       maximumSampleAgeNs);
  if (!candidate || *candidate > last || *candidate >= originalTargetNs ||
      ComputeVideoLatchReleaseNs(*candidate, sample.refreshNs, learnedLeadNs, submitReserveNs) < nowNs ||
      !IsEarlierReadyVideoMediaDue(mediaDueInUs, *candidate - nowNs))
    return std::nullopt;
  return candidate;
}

// The time at which ComputeLatchTargetedVblankNs() next returns a later vblank: the target stays
// the first vblank at or after now + margin + lead until that sum passes it. Nullopt under the
// same rules.
inline std::optional<int64_t> ComputeNextLatchTargetStepNs(const PresentedVblankSample& sample,
                                                           int64_t nowNs,
                                                           int64_t requiredLeadNs,
                                                           int64_t submitMarginNs,
                                                           int64_t maximumSampleAgeNs)
{
  const auto target = ComputeLatchTargetedVblankNs(sample, nowNs, requiredLeadNs, submitMarginNs,
                                                   maximumSampleAgeNs);
  if (!target)
    return std::nullopt;
  return *target - std::max<int64_t>(submitMarginNs, 0) - std::max<int64_t>(requiredLeadNs, 0) + 1;
}

//! Why a verified early observation could not supply a safe grid deadline.
// Values are recorded as diagnostic facts, not used to authorize presentation.
enum class EarlyVideoSelectionDelayFailure : uint16_t
{
  NONE,
  INVALID_INPUT,
  REFRESH_MISMATCH,
  TARGET_CHANGED_OR_STALE,
  STEP_UNAVAILABLE,
  CADENCE_GUARD,
  FRESHNESS_EXPIRED,
};

// The normal bound reserves the entire possible positive cadence offset. A
// scheduler whose near-due threshold is itself a cadence boundary can instead
// certify that a raw time more than one hold margin below it cannot cross it.
enum class EarlyVideoSelectionCadenceBound
{
  MAXIMUM_OFFSET,
  ALIGNED_NEAR_DUE_BOUNDARY,
  ALIGNED_LATE_CADENCE_SIDE,
};

//! Select the cadence bound only for an admitted fullscreen video execution.
//! PQ requires the runtime's exact output contract and an expected video frame;
//! a separate exact HDR10 certificate is required for its late-side bound.
inline EarlyVideoSelectionCadenceBound QualifyEarlyVideoSelectionCadenceBound(
    bool fullscreenVideo,
    bool pqOutputContract,
    bool videoFrameExpected,
    bool lateCadenceSide,
    bool lateHdr10CadenceSide = false)
{
  if (!fullscreenVideo || (pqOutputContract && !videoFrameExpected))
    return EarlyVideoSelectionCadenceBound::MAXIMUM_OFFSET;
  if (pqOutputContract)
    return lateHdr10CadenceSide ? EarlyVideoSelectionCadenceBound::ALIGNED_LATE_CADENCE_SIDE
                               : EarlyVideoSelectionCadenceBound::ALIGNED_NEAR_DUE_BOUNDARY;
  return lateCadenceSide ? EarlyVideoSelectionCadenceBound::ALIGNED_LATE_CADENCE_SIDE
                          : EarlyVideoSelectionCadenceBound::ALIGNED_NEAR_DUE_BOUNDARY;
}

//! A bounded wake at the first grid step that could make a verified EARLY
//! picture eligible. The caller supplies the raw (pre-cadence-hold) distance
//! to the near-due boundary in DVD clock microseconds. A stale anchor or
//! mismatched refresh period cannot qualify. This never selects a picture.
inline std::optional<uint64_t> ComputeEarlyVideoSelectionDelayNs(
    const PresentedVblankSample& sample,
    int64_t nowNs,
    int64_t observedTargetNs,
    int64_t leadNs,
    int64_t marginNs,
    int64_t maximumSampleAgeNs,
    double distanceToNearDueUs,
    double observedPeriodUs,
    EarlyVideoSelectionDelayFailure* failure = nullptr,
    EarlyVideoSelectionCadenceBound cadenceBound = EarlyVideoSelectionCadenceBound::MAXIMUM_OFFSET,
    std::optional<int64_t>* evaluatedTargetNs = nullptr)
{
  // Recovery may consume only the live target from this exact evaluation.
  if (evaluatedTargetNs)
    evaluatedTargetNs->reset();
  const auto reject = [failure](EarlyVideoSelectionDelayFailure reason)
      -> std::optional<uint64_t>
  {
    if (failure)
      *failure = reason;
    return std::nullopt;
  };
  if (failure)
    *failure = EarlyVideoSelectionDelayFailure::NONE;
  constexpr int64_t MAXIMUM_WAIT_NS = 33'000'000;
  constexpr int64_t CLOCK_GUARD_NS = 1'000'000;
  if (sample.presentedNs <= 0 || nowNs <= 0 ||
      sample.refreshNs <= 0 || sample.refreshNs > MAXIMUM_WAIT_NS ||
      maximumSampleAgeNs <= 0 || !std::isfinite(distanceToNearDueUs) ||
      !std::isfinite(observedPeriodUs) || observedPeriodUs <= 0.0 || distanceToNearDueUs <= 0.0)
    return reject(EarlyVideoSelectionDelayFailure::INVALID_INPUT);

  // Presentation feedback may arrive just before its reported vblank timestamp.
  // Selection already uses that timestamp as a grid anchor. Accept the same
  // anchor for waiting, but only inside the existing clock guard and a fraction
  // of one refresh. Do not move the grid or extend its freshness into the future.
  const int64_t sampleAgeNs = nowNs - sample.presentedNs;
  const int64_t maximumFutureSkewNs = std::min(CLOCK_GUARD_NS, sample.refreshNs / 4);
  if (sampleAgeNs < -maximumFutureSkewNs)
    return reject(EarlyVideoSelectionDelayFailure::INVALID_INPUT);
  const double periodNs = observedPeriodUs * 1000.0;
  if (std::abs(periodNs - sample.refreshNs) > sample.refreshNs * 0.01)
    return reject(EarlyVideoSelectionDelayFailure::REFRESH_MISMATCH);
  const auto target = ComputeLatchTargetedVblankNs(sample, nowNs, leadNs, marginNs,
                                                     maximumSampleAgeNs);
  if (evaluatedTargetNs)
    *evaluatedTargetNs = target;
  if (!target || *target != observedTargetNs)
    return reject(EarlyVideoSelectionDelayFailure::TARGET_CHANGED_OR_STALE);
  const auto step = ComputeNextLatchTargetStepNs(sample, nowNs, leadNs, marginNs,
                                                   maximumSampleAgeNs);
  if (!step || *step <= nowNs)
    return reject(EarlyVideoSelectionDelayFailure::STEP_UNAVAILABLE);
  // HoldCadencePhase can add at most two margins, but its positive correction
  // snaps to the positive margin of the *same* nearest cadence boundary.
  // If near-due is an integer display period before the queued frame PTS,
  // no raw time strictly more than one margin below near-due can cross it,
  // regardless of established cadence side. Earlier boundaries remain early.
  // Retain the full offset bound for callers without that certificate and keep
  // the existing clock, freshness, target and refresh qualification unchanged.
  const bool alignedBoundary =
      cadenceBound != EarlyVideoSelectionCadenceBound::MAXIMUM_OFFSET;
  const double holdMargin = KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS *
                            std::max(periodNs, static_cast<double>(sample.refreshNs));
  double safeDistance = std::min(
      distanceToNearDueUs * 1000.0 - (alignedBoundary ? holdMargin : 2.0 * holdMargin) -
          CLOCK_GUARD_NS,
      static_cast<double>(MAXIMUM_WAIT_NS + sample.refreshNs));
  // At the inclusive hold margin a positive snap is still possible; skip only
  // strictly earlier grid steps. The next grid step remains the minimum wake.
  if (alignedBoundary)
    safeDistance = std::nextafter(safeDistance, -std::numeric_limits<double>::infinity());
  auto skippedSteps = static_cast<int64_t>(std::max(0.0, safeDistance) / sample.refreshNs);
  if (cadenceBound == EarlyVideoSelectionCadenceBound::ALIGNED_LATE_CADENCE_SIDE)
  {
    // An accepted EARLY observation may also certify an established late (-1)
    // cadence side. HoldCadencePhase cannot advance raw time on that side.
    // Skipping an evaluation is only equivalent if every omitted grid step
    // would also retain that side. The projected phase drifts linearly with
    // the difference between the observed media period and the physical grid.
    // Bound the entire range, including the existing clock uncertainty. If it
    // can wrap at half a period or establish a positive side, keep the original
    // side-independent bound. No extra margin or timing estimate is invented.
    const double rawDistance = std::nextafter(
        std::min(distanceToNearDueUs * 1000.0 - CLOCK_GUARD_NS,
                 static_cast<double>(MAXIMUM_WAIT_NS + sample.refreshNs)),
        -std::numeric_limits<double>::infinity());
    const auto lateSteps =
        static_cast<int64_t>(std::max(0.0, rawDistance) / sample.refreshNs);
    if (lateSteps > skippedSteps)
    {
      const double phase = std::remainder(-distanceToNearDueUs * 1000.0, periodNs);
      const double drift = static_cast<double>(sample.refreshNs) - periodNs;
      const double firstPhase = phase + drift;
      const double lastPhase = phase + lateSteps * drift;
      const double actualHoldMargin = KODI::VIDEO::CADENCE_HOLD_MARGIN_PERIODS * periodNs;
      if (std::min(firstPhase, lastPhase) - CLOCK_GUARD_NS > -periodNs / 2.0 &&
          std::max(firstPhase, lastPhase) + CLOCK_GUARD_NS < actualHoldMargin)
        skippedSteps = lateSteps;
    }
  }
  const int64_t delay = *step - nowNs + skippedSteps * sample.refreshNs;
  const int64_t freshness = maximumSampleAgeNs - std::max<int64_t>(sampleAgeNs, 0);
  const int64_t bounded = std::min({delay, MAXIMUM_WAIT_NS, freshness});
  if (bounded <= 0)
    return reject(EarlyVideoSelectionDelayFailure::FRESHNESS_EXPIRED);
  return static_cast<uint64_t>(bounded);
}

//! Learns how long before a vblank a presentation must be submitted to be shown on it.
//!
//! A presentation shown at vblank V that was submitted before the previous vblank V - refresh was
//! ready in time for that vblank but missed its latch: the compositor's lead is longer than that
//! margin. Frames targeted correctly produce such observations continuously, so the estimate
//! follows the compositor without deliberate misses. The largest misses are kept over a window;
//! the second largest is used, so one outlier (a compositor stall) cannot set it alone.
//!
//! A presentation shown on the first vblank after its submission caught that vblank's latch: the
//! lead is shorter than that margin. Misses can be inflated by queueing behind earlier work, but a
//! catch cannot, so the smallest catches bound the lead from above with certainty.
class CPresentationLatchEstimator
{
public:
  static constexpr std::size_t WINDOW = 64;
  static constexpr int64_t GUARD_NS = 500'000;

  void Reset()
  {
    m_missedLeads.fill(0);
    m_hitLeads.fill(0);
    m_pipelineLatencies.fill(0);
    m_next = 0;
    m_observations = 0;
  }

  //! Times on the presentation clock. Returns whether the observation was usable
  //! for the single-refresh latch model, not the separate pipeline prediction.
  bool Observe(int64_t submittedNs, int64_t presentedNs, int64_t refreshNs,
               bool missAttributionQualified = true)
  {
    if (refreshNs <= 0 || submittedNs <= 0 || presentedNs <= submittedNs)
      return false;
    const int64_t latencyNs = presentedNs - submittedNs;
    // All valid feedback advances the same evidence window. An unqualified
    // observation ages earlier evidence but cannot establish a miss or floor.
    // Otherwise a short startup sample can survive indefinitely during overlap.
    const auto index = m_next;
    m_next = (m_next + 1) % WINDOW;
    m_missedLeads[index] = 0;
    m_hitLeads[index] = 0;
    m_pipelineLatencies[index] = missAttributionQualified ? latencyNs : 0;
    // The single-refresh latch inference still requires this bound.
    if (latencyNs > 2 * refreshNs)
      return false;
    const int64_t previousVblank = presentedNs - refreshNs;
    if (submittedNs < previousVblank && !missAttributionQualified)
      return false;
    ++m_observations;
    if (submittedNs < previousVblank)
      m_missedLeads[index] = previousVblank - submittedNs;
    else
      m_hitLeads[index] = latencyNs;
    return true;
  }

  //! Lead to plan for, or nullopt until at least two compatible misses establish it.
  [[nodiscard]] std::optional<int64_t> RequiredLeadNs(int64_t refreshNs) const
  {
    if (refreshNs <= 2 * GUARD_NS)
      return std::nullopt;
    const auto upper = UpperBoundLeadNs();
    std::array<int64_t, WINDOW> sorted{};
    const auto end = std::copy_if(m_missedLeads.begin(), m_missedLeads.end(),
                                  sorted.begin(), [upper](int64_t miss)
                                  { return miss > 0 && (!upper || miss < *upper); });
    if (end - sorted.begin() < 2)
      return std::nullopt;
    std::sort(sorted.begin(), end, std::greater<>());
    const int64_t limit = upper ? std::min(*upper, refreshNs - GUARD_NS)
                                : refreshNs - GUARD_NS;
    if (limit < GUARD_NS)
      return std::nullopt;
    return std::clamp<int64_t>(sorted[1] + GUARD_NS, GUARD_NS, limit);
  }

  //! A lead the latch is known to be shorter than: the second-smallest margin that still caught
  //! its vblank, so one mistimed feedback cannot set it alone. Nullopt before two catches.
  [[nodiscard]] std::optional<int64_t> UpperBoundLeadNs() const
  {
    std::array<int64_t, WINDOW> sorted{};
    const auto end = std::copy_if(m_hitLeads.begin(), m_hitLeads.end(), sorted.begin(),
                                  [](int64_t lead) { return lead > 0; });
    if (end - sorted.begin() < 2)
      return std::nullopt;
    std::sort(sorted.begin(), end);
    return sorted[1];
  }

  //! Lower-envelope prediction of submit-to-vblank latency, in time units.
  //! Four independent observations are required; the second shortest rejects
  //! one anomalously short measurement and avoids learning the queued tail.
  //! This is a prediction, not a decomposition of compositor/GPU latency.
  [[nodiscard]] std::optional<int64_t> PipelineFloorNs() const
  {
    std::array<int64_t, WINDOW> sorted{};
    const auto end = std::copy_if(m_pipelineLatencies.begin(), m_pipelineLatencies.end(),
                                  sorted.begin(), [](int64_t latency) { return latency > 0; });
    if (end - sorted.begin() < 4)
      return std::nullopt;
    std::sort(sorted.begin(), end);
    return sorted[1];
  }

  //! Use one effective planning lead, not pipeline latency PLUS latch lead.
  //! A qualified latch prediction describes the phase needed by the scheduler;
  //! the elapsed pipeline floor cannot distinguish latch from downstream work.
  //! Use the latter only when no compatible latch estimate is available. This
  //! preserves the multi-refresh fallback where latch observations are absent.
  [[nodiscard]] std::optional<int64_t> PlanningLeadNs(int64_t refreshNs,
                                                    int64_t maximumPredictionNs) const
  {
    if (const auto latch = RequiredLeadNs(refreshNs))
      return latch;
    const auto floor = PipelineFloorNs();
    if (refreshNs > 0 && floor && *floor > refreshNs && *floor <= maximumPredictionNs)
      return floor;
    return std::nullopt;
  }

  [[nodiscard]] std::size_t PipelineSamples() const { return CountEvidence(m_pipelineLatencies); }
  [[nodiscard]] uint64_t Observations() const { return m_observations; }
  [[nodiscard]] std::size_t MissedSamples() const { return CountEvidence(m_missedLeads); }
  [[nodiscard]] std::size_t HitSamples() const { return CountEvidence(m_hitLeads); }

private:
  static std::size_t CountEvidence(const std::array<int64_t, WINDOW>& samples)
  {
    return std::count_if(samples.begin(), samples.end(), [](int64_t value) { return value > 0; });
  }

  std::array<int64_t, WINDOW> m_missedLeads{};
  std::array<int64_t, WINDOW> m_hitLeads{};
  std::array<int64_t, WINDOW> m_pipelineLatencies{};
  std::size_t m_next{0};
  uint64_t m_observations{0};
};

// Time since the most recent vblank on the presented grid, in [0, refreshNs). Diagnostic only:
// the same sample and age rule as ComputeVblankAnchoredDisplayLatencyNs().
inline std::optional<int64_t> ComputeRefreshPhaseNs(const PresentedVblankSample& sample,
                                                    int64_t nowNs,
                                                    int64_t maximumSampleAgeNs)
{
  if (sample.refreshNs <= 0 || sample.presentedNs <= 0 || maximumSampleAgeNs <= 0)
    return std::nullopt;
  if (nowNs - sample.presentedNs > maximumSampleAgeNs)
    return std::nullopt;

  int64_t phase = (nowNs - sample.presentedNs) % sample.refreshNs;
  if (phase < 0)
    phase += sample.refreshNs;
  return phase;
}

} // namespace KODI::WINDOWING::WAYLAND
