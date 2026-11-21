#pragma once

namespace KODI::WINDOWING::WAYLAND
{
// This is *policy preparation* eligibility only. It cannot claim a PRESENTED
// receipt, change PTA::active, select an execution route or commit a swapchain.
// The caller must still prove the exact accepted native PRESENTED surface.
struct GamescopePresentedPredecessorLifetime
{
  bool active{};
  bool quiescing{};
  bool quiescent{};
  bool locallyQuiescent{};
  // An exact PTA::active predecessor exists alongside a preparing target
  // for that same native surface and drawable, not an unrelated drain.
  bool exactPreparingSuccessor{};
};

[[nodiscard]] constexpr bool CanReuseGamescopePresentedSurfaceForPqPreparation(
    const GamescopePresentedPredecessorLifetime& facts) noexcept
{
  return facts.active || (facts.quiescent && facts.locallyQuiescent) ||
         (facts.quiescing && facts.exactPreparingSuccessor);
}

// Native HDR/registry/colour-manager evidence must be current as well; a
// quiescing predecessor never overrides actual Wayland authority revocation.
[[nodiscard]] constexpr bool CanPublishGamescopePresentedPqPolicy(
    bool nativeReportQualified,
    bool exactPresentedOwner,
    const GamescopePresentedPredecessorLifetime& facts) noexcept
{
  return nativeReportQualified && exactPresentedOwner &&
         CanReuseGamescopePresentedSurfaceForPqPreparation(facts);
}
} // namespace KODI::WINDOWING::WAYLAND
