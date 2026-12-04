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

GuiOutputMode CApplicationPresentationPolicy::ResolveStartupPreference(
    StartupGuiOverride overrideMode, GuiOutputMode savedMode) noexcept
{
  switch (overrideMode)
  {
    case StartupGuiOverride::SDR:
      return GuiOutputMode::SDR;
    case StartupGuiOverride::HDR:
      return GuiOutputMode::HDR;
    case StartupGuiOverride::UNSPECIFIED:
    default:
      return savedMode;
  }
}

CApplicationPresentationPolicy::Update CApplicationPresentationPolicy::SetGuiOutputMode(
    GuiOutputMode mode, KODI::WINDOWING::HDRGuiOutputCapability capability)
{
  std::lock_guard lock(m_mutex);
  const auto normalized =
      mode == GuiOutputMode::HDR &&
              capability == KODI::WINDOWING::HDRGuiOutputCapability::UNSUPPORTED
          ? GuiOutputMode::SDR
          : mode;
  return Recompute(normalized, m_content);
}

CApplicationPresentationPolicy::Update CApplicationPresentationPolicy::SetContentRequirement(
    RuntimeContentRequirement content)
{
  std::lock_guard lock(m_mutex);
  return Recompute(m_guiMode, content);
}

GuiOutputMode CApplicationPresentationPolicy::GetGuiOutputMode() const
{
  std::lock_guard lock(m_mutex);
  return m_guiMode;
}

RuntimeContentRequirement CApplicationPresentationPolicy::GetContentRequirement() const
{
  std::lock_guard lock(m_mutex);
  return m_content;
}

std::optional<RuntimeOutputRequest> CApplicationPresentationPolicy::CurrentRequest() const
{
  std::lock_guard lock(m_mutex);
  return m_currentRequest;
}

bool CApplicationPresentationPolicy::HasCurrentNativeVideoContentRequest(
    RuntimeContentRequirement content, const RuntimeOutputRequest& request) const
{
  std::lock_guard lock(m_mutex);
  const bool nativeDomain =
      (content == RuntimeContentRequirement::SDR && request.domain == RuntimeOutputDomain::SDR) ||
      (content == RuntimeContentRequirement::HDR && request.domain == RuntimeOutputDomain::HDR);
  return nativeDomain && m_content == content && request.IsValid() &&
         request.participants == RuntimeOutputParticipants::VIDEO_GUI &&
         m_currentRequest == std::optional{request};
}

bool CApplicationPresentationPolicy::HasCurrentGuiOnlyRequest() const
{
  std::lock_guard lock(m_mutex);
  if (!m_currentRequest || !m_currentRequest->IsValid() ||
      m_currentRequest->participants != RuntimeOutputParticipants::GUI_ONLY)
    return false;
  const auto expectedDomain = m_guiMode == GuiOutputMode::HDR ? RuntimeOutputDomain::HDR
                                                               : RuntimeOutputDomain::SDR;
  return m_currentRequest->domain == expectedDomain;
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
