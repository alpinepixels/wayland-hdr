/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/IApplicationComponent.h"
#include "application/AppParams.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cstdint>
#include <mutex>
#include <optional>

enum class GuiOutputMode
{
  SDR = 0,
  HDR = 1,
};

//! An unchanged application request still needs dispatch to a newly created renderer instance.
[[nodiscard]] constexpr bool ShouldDispatchGuiOutputRequest(bool policyChanged,
                                                            bool candidateNeedsAdoption) noexcept
{
  return policyChanged || candidateNeedsAdoption;
}

//! Application-lifetime resolver for user GUI preference plus current content requirements.
//! It publishes intent only; it owns no runtime or physical presentation state.
class CApplicationPresentationPolicy final : public IApplicationComponent
{
public:
  struct Update
  {
    GuiOutputMode normalizedGuiMode{GuiOutputMode::SDR};
    KODI::WINDOWING::RuntimeOutputRequest request;
    bool changed{};
  };

  [[nodiscard]] static KODI::WINDOWING::RuntimeOutputRequest Resolve(
      GuiOutputMode guiMode,
      KODI::WINDOWING::RuntimeContentRequirement content,
      uint64_t generation) noexcept;
  [[nodiscard]] static GuiOutputMode ResolveStartupPreference(
      StartupGuiOverride overrideMode, GuiOutputMode savedMode) noexcept;

  [[nodiscard]] Update SetGuiOutputMode(
      GuiOutputMode mode, KODI::WINDOWING::HDRGuiOutputCapability capability);
  [[nodiscard]] Update SetGuiOutputMode(GuiOutputMode mode, bool hdrGuiOutputSupported)
  {
    return SetGuiOutputMode(
        mode, hdrGuiOutputSupported ? KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED
                                    : KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED);
  }
  [[nodiscard]] Update SetContentRequirement(
      KODI::WINDOWING::RuntimeContentRequirement content);
  [[nodiscard]] GuiOutputMode GetGuiOutputMode() const;
  [[nodiscard]] KODI::WINDOWING::RuntimeContentRequirement GetContentRequirement() const;
  [[nodiscard]] std::optional<KODI::WINDOWING::RuntimeOutputRequest> CurrentRequest() const;
  [[nodiscard]] bool HasCurrentGuiOnlyRequest() const;
  //! Atomically observe an unchanged source requirement and exact active video request.
  //! A source SDR request under a PQ GUI preference is not a native SDR reaffirmation.
  [[nodiscard]] bool HasCurrentNativeVideoContentRequest(
      KODI::WINDOWING::RuntimeContentRequirement content,
      const KODI::WINDOWING::RuntimeOutputRequest& request) const;

private:
  [[nodiscard]] Update Recompute(GuiOutputMode normalizedMode,
                                 KODI::WINDOWING::RuntimeContentRequirement content) noexcept;

  mutable std::mutex m_mutex;
  GuiOutputMode m_guiMode{GuiOutputMode::SDR};
  KODI::WINDOWING::RuntimeContentRequirement m_content{
      KODI::WINDOWING::RuntimeContentRequirement::NONE};
  uint64_t m_generation{};
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> m_currentRequest;
};
