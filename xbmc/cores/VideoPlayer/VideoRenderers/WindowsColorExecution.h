/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderExecution.h"

#include <optional>

namespace KODI::VIDEO
{

enum class WindowsColorExecutionMode
{
  DIRECT_SDR,
  DIRECT_HDR10,
  HDR_TO_SDR,
};

enum class WindowsColorExecutionStatus
{
  ACCEPTED,
  INVALID_OUTPUT,
  SIGNAL_REQUEST_MISMATCH,
  INVALID_REQUEST,
  UNSUPPORTED_DIRECT_SOURCE,
  UNSUPPORTED_PROCESSING,
};

struct WindowsColorExecutionPlan
{
  WindowsColorExecutionMode mode{WindowsColorExecutionMode::DIRECT_SDR};
  VideoOutputColorState output;
  VideoToneMapMethod toneMapMethod{VideoToneMapMethod::OFF};
  double toneMapParameter{1.0};
};

struct WindowsColorExecutionResult
{
  WindowsColorExecutionStatus status{WindowsColorExecutionStatus::INVALID_REQUEST};
  std::optional<WindowsColorExecutionPlan> plan;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == WindowsColorExecutionStatus::ACCEPTED && plan.has_value();
  }
};

[[nodiscard]] bool HasSameWindowsColorOutputState(const VideoOutputColorState& left,
                                                  const VideoOutputColorState& right);

[[nodiscard]] bool IsWindowsColorOutputSignalSupported(const VideoOutputColorState& output);

[[nodiscard]] WindowsColorExecutionResult ResolveWindowsDirectColorExecution(
    const VideoSourceColorState& source, const VideoOutputColorState& output);

[[nodiscard]] WindowsColorExecutionResult ResolveWindowsQualifiedColorExecution(
    const VideoColorRenderRequest& request,
    const VideoOutputColorState& submittedOutput,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity);

} // namespace KODI::VIDEO
