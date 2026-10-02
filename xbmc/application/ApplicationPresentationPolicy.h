/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/IApplicationComponent.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cstdint>
#include <optional>

enum class GuiOutputMode
{
  SDR = 0,
  HDR = 1,
};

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

  [[nodiscard]] Update SetGuiOutputMode(GuiOutputMode mode,
                                        bool hdrGuiOutputSupported) noexcept;
  [[nodiscard]] Update SetContentRequirement(
      KODI::WINDOWING::RuntimeContentRequirement content) noexcept;
  [[nodiscard]] GuiOutputMode GetGuiOutputMode() const noexcept { return m_guiMode; }
  [[nodiscard]] KODI::WINDOWING::RuntimeContentRequirement GetContentRequirement() const noexcept
  {
    return m_content;
  }
  [[nodiscard]] std::optional<KODI::WINDOWING::RuntimeOutputRequest> CurrentRequest() const noexcept
  {
    return m_currentRequest;
  }

private:
  [[nodiscard]] Update Recompute(GuiOutputMode normalizedMode,
                                 KODI::WINDOWING::RuntimeContentRequirement content) noexcept;

  GuiOutputMode m_guiMode{GuiOutputMode::SDR};
  KODI::WINDOWING::RuntimeContentRequirement m_content{
      KODI::WINDOWING::RuntimeContentRequirement::NONE};
  uint64_t m_generation{};
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> m_currentRequest;
};
