/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ApplicationPresentationPolicy.h"

#include <limits>

using KODI::WINDOWING::RuntimeContentRequirement;
using KODI::WINDOWING::RuntimeOutputDomain;
using KODI::WINDOWING::RuntimeOutputParticipants;
using KODI::WINDOWING::RuntimeOutputRequest;

RuntimeOutputRequest CApplicationPresentationPolicy::Resolve(
    GuiOutputMode guiMode,
    RuntimeContentRequirement content,
    uint64_t generation) noexcept
{
  const bool video = content != RuntimeContentRequirement::NONE;
  const bool hdr = guiMode == GuiOutputMode::HDR || content == RuntimeContentRequirement::HDR;
  return {generation, hdr ? RuntimeOutputDomain::HDR : RuntimeOutputDomain::SDR,
          video ? RuntimeOutputParticipants::VIDEO_GUI : RuntimeOutputParticipants::GUI_ONLY};
}

CApplicationPresentationPolicy::Update CApplicationPresentationPolicy::SetGuiOutputMode(
    GuiOutputMode mode, bool hdrGuiOutputSupported) noexcept
{
  const auto normalized =
      mode == GuiOutputMode::HDR && !hdrGuiOutputSupported ? GuiOutputMode::SDR : mode;
  return Recompute(normalized, m_content);
}

CApplicationPresentationPolicy::Update CApplicationPresentationPolicy::SetContentRequirement(
    RuntimeContentRequirement content) noexcept
{
  return Recompute(m_guiMode, content);
}

CApplicationPresentationPolicy::Update CApplicationPresentationPolicy::Recompute(
    GuiOutputMode normalizedMode, RuntimeContentRequirement content) noexcept
{
  const auto nextGeneration = m_generation == std::numeric_limits<uint64_t>::max()
                                  ? m_generation
                                  : m_generation + 1;
  const auto next = Resolve(normalizedMode, content, nextGeneration);
  const bool changed = !m_currentRequest || m_guiMode != normalizedMode || m_content != content;
  if (changed && nextGeneration != m_generation)
  {
    m_generation = nextGeneration;
    m_guiMode = normalizedMode;
    m_content = content;
    m_currentRequest = next;
  }
  return {m_guiMode, m_currentRequest.value_or(next), changed};
}
