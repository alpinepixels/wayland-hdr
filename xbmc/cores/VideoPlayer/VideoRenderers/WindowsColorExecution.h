/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace KODI::VIDEO
{

enum class WindowsColorExecutionMode
{
  DIRECT_SDR,
  DIRECT_HDR10,
  HDR_TO_SDR,
  HLG_TO_PQ,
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

enum class WindowsColorExecutionIntentStatus
{
  ACCEPTED,
  INVALID_PLAN,
  UNSUPPORTED_EXECUTION,
};

enum class WindowsColorExecutionMetadataAuthority
{
  NONE,
  DIRECT_SOURCE_EQUIVALENT,
  OUTPUT_OWNED,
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

//! Plan-derived executor settings. This contains no policy inputs and is only
//! a decoded view of the immutable retained plan.
struct WindowsColorExecutionIntent
{
  VideoOutputColorState output;
  bool hdrOutput{false};
  bool toneMapping{false};
  bool hlgToPq{false};
  VideoToneMapMethod toneMapMethod{VideoToneMapMethod::OFF};
  double toneMapParameter{1.0};
  WindowsColorExecutionMetadataAuthority metadataAuthority{
      WindowsColorExecutionMetadataAuthority::NONE};
  // Immutable output-signalling facts. Present only when metadataAuthority
  // authorises DXGI HDR10 metadata; never reconstructed from VideoPicture.
  std::optional<VideoStaticHdrMetadata> outputStaticMetadata;
};

struct WindowsColorExecutionIntentResult
{
  WindowsColorExecutionIntentStatus status{WindowsColorExecutionIntentStatus::INVALID_PLAN};
  std::optional<WindowsColorExecutionIntent> intent;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == WindowsColorExecutionIntentStatus::ACCEPTED && intent.has_value();
  }
};

struct WindowsColorExecutionBinding
{
  RenderFrameHandle handle;
  VideoPictureIdentity identity;
  WindowsColorExecutionPlan plan;
  // Nonzero only for a modern qualified request. Direct bindings intentionally
  // retain no qualified-execution authority.
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
};

enum class WindowsColorExecutionBindingStatus
{
  BOUND,
  CLEARED,
  INVALID_HANDLE,
  INVALID_IDENTITY,
  INVALID_PLAN,
  OCCUPIED,
  STALE_BINDING,
};

//! Exact renderer-slot storage for immutable Windows colour execution plans.
//! A slot index alone is never sufficient to read or clear a retained plan.
class WindowsColorExecutionBindings
{
public:
  explicit WindowsColorExecutionBindings(size_t slotCount);

  [[nodiscard]] WindowsColorExecutionBindingStatus Bind(
      WindowsColorExecutionBinding binding);
  [[nodiscard]] std::optional<WindowsColorExecutionPlan> Lookup(
      const RenderFrameHandle& handle,
      const VideoPictureIdentity& identity,
      uint64_t rendererExecutionGeneration = 0) const;
  [[nodiscard]] WindowsColorExecutionBindingStatus Clear(
      const RenderFrameHandle& handle, const VideoPictureIdentity& identity);
  void ClearAll();

private:
  std::vector<std::optional<WindowsColorExecutionBinding>> m_bindings;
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

// Common/source-testable adapter for Stage-2C's retained-plan executor. It
// evaluates an immutable qualified request against the exact pending output
// signal and the manager-owned renderer execution lifetime. It neither owns a
// buffer nor grants presentation authority.
[[nodiscard]] RendererQualifiedExecutionAdmission AdmitWindowsQualifiedExecution(
    const VideoColorRenderRequest& request,
    const VideoOutputColorState& submittedOutput,
    uint64_t rendererExecutionGeneration);

[[nodiscard]] WindowsColorExecutionIntentResult ResolveWindowsColorExecutionIntent(
    const WindowsColorExecutionPlan& plan);

} // namespace KODI::VIDEO
