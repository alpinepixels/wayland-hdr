/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WindowsColorExecution.h"

#include <cmath>
#include <tuple>

namespace KODI::VIDEO
{
namespace
{

bool IsPqBt2020(const VideoSourceColorState& source)
{
  return source.encoding.primaries == AVCOL_PRI_BT2020 &&
         source.encoding.transfer == AVCOL_TRC_SMPTE2084;
}

bool IsHlgBt2020(const VideoSourceColorState& source)
{
  return source.encoding.primaries == AVCOL_PRI_BT2020 &&
         source.encoding.transfer == AVCOL_TRC_ARIB_STD_B67;
}

WindowsColorExecutionResult Reject(WindowsColorExecutionStatus status)
{
  return {status, std::nullopt};
}

WindowsColorExecutionResult Accept(WindowsColorExecutionPlan plan)
{
  return {WindowsColorExecutionStatus::ACCEPTED, std::move(plan)};
}

WindowsColorExecutionIntentResult RejectIntent(WindowsColorExecutionIntentStatus status)
{
  return {status, std::nullopt};
}

WindowsColorExecutionIntentResult AcceptIntent(WindowsColorExecutionIntent intent)
{
  return {WindowsColorExecutionIntentStatus::ACCEPTED, std::move(intent)};
}

bool HasSupportedDirectMetadataSemantics(const VideoSourceColorState& source,
                                         const VideoOutputColorState& output)
{
  const auto& signal = output.outputSignal;

  if (signal.decision == OutputStaticMetadataDecision::OMIT)
    return true;

  if (signal.decision != OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE ||
      !HasSameStaticHdrMetadata(signal.staticMetadata, source.staticMetadata))
  {
    return false;
  }

  if (signal.equivalence == OutputMetadataEquivalence::PROVEN_SOURCE)
    return source.classification == VideoSourceClassification::HDR10;

  if (signal.equivalence == OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE)
    return source.classification == VideoSourceClassification::HDR10_PLUS;

  return false;
}

bool HasSameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return std::tie(left.epoch, left.sequence, left.timelineGeneration) ==
         std::tie(right.epoch, right.sequence, right.timelineGeneration);
}

bool IsBindingPlanValid(const WindowsColorExecutionPlan& plan)
{
  return IsWindowsColorOutputSignalSupported(plan.output) &&
         std::isfinite(plan.toneMapParameter) && plan.toneMapParameter > 0.0;
}

} // namespace

bool HasSameWindowsColorOutputState(const VideoOutputColorState& left,
                                    const VideoOutputColorState& right)
{
  return std::tie(left.encoding, left.mode, left.renderTarget.minimumLuminanceNits,
                  left.renderTarget.peakLuminanceNits, left.renderTarget.luminanceSource,
                  left.outputSignal.decision, left.outputSignal.equivalence) ==
             std::tie(right.encoding, right.mode, right.renderTarget.minimumLuminanceNits,
                      right.renderTarget.peakLuminanceNits, right.renderTarget.luminanceSource,
                      right.outputSignal.decision, right.outputSignal.equivalence) &&
         HasSameStaticHdrMetadata(left.outputSignal.staticMetadata,
                                  right.outputSignal.staticMetadata);
}

bool IsWindowsColorOutputSignalSupported(const VideoOutputColorState& output)
{
  if (!IsVideoColorOutputStateValid(output))
    return false;

  const bool sdr =
      output.encoding == OutputEncoding::SDR_BT709 && output.mode == VideoOutputMode::SDR;
  const bool hdr10 =
      output.encoding == OutputEncoding::PQ_BT2020 && output.mode == VideoOutputMode::HDR_PQ;

  return sdr || hdr10;
}

WindowsColorExecutionResult ResolveWindowsDirectColorExecution(const VideoSourceColorState& source,
                                                               const VideoOutputColorState& output)
{
  if (!IsWindowsColorOutputSignalSupported(output))
    return Reject(WindowsColorExecutionStatus::INVALID_OUTPUT);

  if (!source.IsStructurallyValid() ||
      source.classification == VideoSourceClassification::CONTRADICTORY)
  {
    return Reject(WindowsColorExecutionStatus::UNSUPPORTED_DIRECT_SOURCE);
  }

  if (output.encoding == OutputEncoding::SDR_BT709)
  {
    if (IsPqBt2020(source) || IsHlgBt2020(source))
      return Reject(WindowsColorExecutionStatus::UNSUPPORTED_DIRECT_SOURCE);

    return Accept({WindowsColorExecutionMode::DIRECT_SDR, output, VideoToneMapMethod::OFF, 1.0});
  }

  if (!IsPqBt2020(source) || !HasSupportedDirectMetadataSemantics(source, output))
    return Reject(WindowsColorExecutionStatus::UNSUPPORTED_DIRECT_SOURCE);

  return Accept({WindowsColorExecutionMode::DIRECT_HDR10, output, VideoToneMapMethod::OFF, 1.0});
}

WindowsColorExecutionResult ResolveWindowsQualifiedColorExecution(
    const VideoColorRenderRequest& request,
    const VideoOutputColorState& submittedOutput,
    const RenderFrameHandle& slotHandle,
    const VideoPictureIdentity& slotIdentity)
{
  if (!IsWindowsColorOutputSignalSupported(submittedOutput))
    return Reject(WindowsColorExecutionStatus::INVALID_OUTPUT);

  if (!ValidateVideoColorRenderRequestTransport(request, slotHandle, slotIdentity))
    return Reject(WindowsColorExecutionStatus::INVALID_REQUEST);

  if (!HasSameWindowsColorOutputState(submittedOutput, request.desiredOutput))
    return Reject(WindowsColorExecutionStatus::SIGNAL_REQUEST_MISMATCH);

  const auto& processing = request.processing;

  const bool supportedHdrToSdr =
      request.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
      request.desiredOutput.mode == VideoOutputMode::SDR && IsPqBt2020(request.source) &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      processing.toneMap == ToneMapMode::HDR_TO_SDR &&
      processing.dolbyVisionReshape != DolbyVisionReshapeMode::REQUIRED &&
      processing.dolbyVisionReshape != DolbyVisionReshapeMode::OPTIONAL_APPLY &&
      processing.dynamicMetadata == DynamicMetadataMode::NONE &&
      processing.colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
      processing.colorMap.toneMapMethod != VideoToneMapMethod::OFF;

  if (!supportedHdrToSdr)
  {
    const bool supportedHlgToPq =
        request.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
        request.desiredOutput.mode == VideoOutputMode::HDR_PQ && IsHlgBt2020(request.source) &&
        processing.path == ProcessingPath::COLOR_PROCESSOR &&
        processing.toneMap == ToneMapMode::HLG_TO_PQ &&
        processing.dolbyVisionReshape == DolbyVisionReshapeMode::NONE &&
        processing.dynamicMetadata == DynamicMetadataMode::NONE &&
        processing.colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
    if (!supportedHlgToPq)
      return Reject(WindowsColorExecutionStatus::UNSUPPORTED_PROCESSING);

    return Accept({WindowsColorExecutionMode::HLG_TO_PQ, request.desiredOutput,
                   processing.colorMap.toneMapMethod, processing.colorMap.toneMapParameter});
  }

  return Accept({WindowsColorExecutionMode::HDR_TO_SDR, request.desiredOutput,
                 processing.colorMap.toneMapMethod, processing.colorMap.toneMapParameter});
}

RendererQualifiedExecutionAdmission AdmitWindowsQualifiedExecution(
    const VideoColorRenderRequest& request,
    const VideoOutputColorState& submittedOutput,
    uint64_t rendererExecutionGeneration)
{
  if (!request.IsGenerationQualified())
    return RejectRendererQualifiedExecution(request,
                                            RendererQualifiedExecutionRejection::INVALID_REQUEST);

  if (rendererExecutionGeneration == 0 ||
      request.rendererExecutionGeneration != rendererExecutionGeneration)
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  }

  if (request.execution == ColorExecutionDisposition::SAFE_FALLBACK)
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
  }
  if (request.execution != ColorExecutionDisposition::QUALIFIED)
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }

  const auto execution = ResolveWindowsQualifiedColorExecution(
      request, submittedOutput, request.handle, request.identity);
  if (!execution.IsAccepted())
  {
    return RejectRendererQualifiedExecution(
        request,
        execution.status == WindowsColorExecutionStatus::INVALID_REQUEST ||
                execution.status == WindowsColorExecutionStatus::INVALID_OUTPUT ||
                execution.status == WindowsColorExecutionStatus::SIGNAL_REQUEST_MISMATCH
            ? RendererQualifiedExecutionRejection::INVALID_REQUEST
            : RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }

  if (!ResolveWindowsColorExecutionIntent(*execution.plan).IsAccepted())
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }

  return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
          request.rendererGeneration, request.rendererExecutionGeneration, std::nullopt,
          std::nullopt};
}

WindowsColorExecutionIntentResult ResolveWindowsColorExecutionIntent(
    const WindowsColorExecutionPlan& plan)
{
  if (!IsBindingPlanValid(plan))
    return RejectIntent(WindowsColorExecutionIntentStatus::INVALID_PLAN);

  switch (plan.mode)
  {
    case WindowsColorExecutionMode::DIRECT_SDR:
      if (plan.output.encoding != OutputEncoding::SDR_BT709 ||
          plan.toneMapMethod != VideoToneMapMethod::OFF || plan.toneMapParameter != 1.0)
      {
        return RejectIntent(WindowsColorExecutionIntentStatus::INVALID_PLAN);
      }
      return AcceptIntent({plan.output, false, false, false, VideoToneMapMethod::OFF, 1.0,
                           WindowsColorExecutionMetadataAuthority::NONE, std::nullopt});

    case WindowsColorExecutionMode::DIRECT_HDR10:
    {
      if (plan.output.encoding != OutputEncoding::PQ_BT2020 ||
          plan.toneMapMethod != VideoToneMapMethod::OFF || plan.toneMapParameter != 1.0)
      {
        return RejectIntent(WindowsColorExecutionIntentStatus::INVALID_PLAN);
      }

      const auto& signal = plan.output.outputSignal;
      const bool preservesEquivalentSource =
          signal.decision == OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE &&
          (signal.equivalence == OutputMetadataEquivalence::PROVEN_SOURCE ||
           signal.equivalence == OutputMetadataEquivalence::PROVEN_COMPATIBLE_BASE);
      if (signal.decision != OutputStaticMetadataDecision::OMIT && !preservesEquivalentSource)
        return RejectIntent(WindowsColorExecutionIntentStatus::INVALID_PLAN);

      return AcceptIntent(
          {plan.output, true, false, false, VideoToneMapMethod::OFF, 1.0,
           preservesEquivalentSource
               ? WindowsColorExecutionMetadataAuthority::DIRECT_SOURCE_EQUIVALENT
               : WindowsColorExecutionMetadataAuthority::NONE,
           preservesEquivalentSource ? std::optional<VideoStaticHdrMetadata>{signal.staticMetadata}
                                     : std::nullopt});
    }

    case WindowsColorExecutionMode::HDR_TO_SDR:
      if (plan.output.encoding != OutputEncoding::SDR_BT709 ||
          plan.toneMapMethod == VideoToneMapMethod::OFF)
      {
        return RejectIntent(WindowsColorExecutionIntentStatus::INVALID_PLAN);
      }
      return AcceptIntent({plan.output, false, true, false, plan.toneMapMethod,
                           plan.toneMapParameter,
                           WindowsColorExecutionMetadataAuthority::NONE, std::nullopt});

    case WindowsColorExecutionMode::HLG_TO_PQ:
      // Static HDR10 metadata may be deliberately absent for a PQ output, but
      // the legacy HLG shader has a fixed 1000-nit transform rather than the
      // plan's exact output target. Windows therefore does not advertise or
      // execute this modern processing mode yet.
      return RejectIntent(WindowsColorExecutionIntentStatus::UNSUPPORTED_EXECUTION);
  }

  return RejectIntent(WindowsColorExecutionIntentStatus::UNSUPPORTED_EXECUTION);
}

WindowsColorExecutionBindings::WindowsColorExecutionBindings(size_t slotCount)
  : m_bindings(slotCount)
{
}

WindowsColorExecutionBindingStatus WindowsColorExecutionBindings::Bind(
    WindowsColorExecutionBinding binding)
{
  if (!binding.handle.QueueIndexValid(static_cast<int>(m_bindings.size())) ||
      !binding.handle.HasGeneration())
  {
    return WindowsColorExecutionBindingStatus::INVALID_HANDLE;
  }
  if (!binding.identity.IsPresentationAdmissible())
    return WindowsColorExecutionBindingStatus::INVALID_IDENTITY;
  if ((binding.rendererGeneration == 0) != (binding.rendererExecutionGeneration == 0))
    return WindowsColorExecutionBindingStatus::INVALID_PLAN;
  if (!IsBindingPlanValid(binding.plan))
    return WindowsColorExecutionBindingStatus::INVALID_PLAN;

  auto& current = m_bindings[binding.handle.index];
  if (current)
    return WindowsColorExecutionBindingStatus::OCCUPIED;

  current = std::move(binding);
  return WindowsColorExecutionBindingStatus::BOUND;
}

std::optional<WindowsColorExecutionPlan> WindowsColorExecutionBindings::Lookup(
    const RenderFrameHandle& handle,
    const VideoPictureIdentity& identity,
    uint64_t rendererExecutionGeneration) const
{
  if (!handle.QueueIndexValid(static_cast<int>(m_bindings.size())) || !handle.HasGeneration() ||
      !identity.IsPresentationAdmissible())
  {
    return std::nullopt;
  }

  const auto& current = m_bindings[handle.index];
  if (!current || current->handle != handle || !HasSameIdentity(current->identity, identity))
    return std::nullopt;
  if (current->rendererExecutionGeneration != 0 &&
      current->rendererExecutionGeneration != rendererExecutionGeneration)
  {
    return std::nullopt;
  }

  return current->plan;
}

WindowsColorExecutionBindingStatus WindowsColorExecutionBindings::Clear(
    const RenderFrameHandle& handle, const VideoPictureIdentity& identity)
{
  if (!handle.QueueIndexValid(static_cast<int>(m_bindings.size())) || !handle.HasGeneration())
    return WindowsColorExecutionBindingStatus::INVALID_HANDLE;
  if (!identity.IsPresentationAdmissible())
    return WindowsColorExecutionBindingStatus::INVALID_IDENTITY;

  auto& current = m_bindings[handle.index];
  if (!current || current->handle != handle || !HasSameIdentity(current->identity, identity))
    return WindowsColorExecutionBindingStatus::STALE_BINDING;

  current.reset();
  return WindowsColorExecutionBindingStatus::CLEARED;
}

void WindowsColorExecutionBindings::ClearAll()
{
  for (auto& binding : m_bindings)
    binding.reset();
}

} // namespace KODI::VIDEO
