/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WindowsColorExecution.h"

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
    return Reject(WindowsColorExecutionStatus::UNSUPPORTED_PROCESSING);

  return Accept({WindowsColorExecutionMode::HDR_TO_SDR, request.desiredOutput,
                 processing.colorMap.toneMapMethod, processing.colorMap.toneMapParameter});
}

} // namespace KODI::VIDEO
