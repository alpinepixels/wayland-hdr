/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cores/VideoPlayer/GuiCompositionAlphaBlend.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"
#include "cores/VideoPlayer/VideoPresentationGeometry.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "RendererWork.h"

#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>

#include <array>
#include <memory>
#include <optional>
#include <string>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboRenderParamsBuildStatus
{
  SUCCESS,
  INVALID_QUALIFIED_REQUEST,
  UNSUPPORTED_PROCESSING,
};

enum class LibplaceboSamplerFamilyFailure
{
  NONE,
  UPSCALER_CONFIGURATION,
  DOWNSCALER_CONFIGURATION,
  PLANE_UPSCALER_CONFIGURATION,
  PLANE_DOWNSCALER_CONFIGURATION,
  ANTIRINGING_CONFIGURATION,
  DEBANDING_ENABLED,
  SIGMOID_CONFIGURATION,
  PEAK_DETECTION_ENABLED,
  DEINTERLACE_ENABLED,
  DISTORTION_ENABLED,
  HOOKS_ENABLED,
  LUT_ENABLED,
  CONE_CONFIGURATION,
  BLEND_CONFIGURATION,
  CORNER_ROUNDING_ENABLED,
  LINEAR_SCALING_DISABLED,
  BUILTIN_SCALERS_DISABLED,
  SUBPIXEL_CORRECTION_ENABLED,
  FILTER_GENERATION_FAILED,
  GAIN_INVALID,
};

[[nodiscard]] const char* LibplaceboSamplerFamilyFailureName(
    LibplaceboSamplerFamilyFailure failure) noexcept;

struct LibplaceboSamplerFamilyQualification
{
  KODI::VIDEO::VideoReconstructionGainQualification evidence;
  LibplaceboSamplerFamilyFailure failure{LibplaceboSamplerFamilyFailure::NONE};

  [[nodiscard]] bool IsValid() const noexcept { return evidence.IsValid(); }
};

// The dormant full-canvas linear composition primitive borrows these textures.
// This is NOT a GUI lease or an admission to the playback transaction. The caller
// must establish lifetime, GPU ownership, orientation and destination identity
// before using it. No production caller is admitted in this slice.
enum class LibplaceboGuiRowOrder
{
  UNKNOWN,
  MATCH_DESTINATION,
  REVERSE_DESTINATION,
};

struct LibplaceboLinearCompositionRequest
{
  pl_gpu gpu{};
  pl_tex guiTexture{};
  pl_tex targetTexture{};
  LibplaceboRenderTargetFormat targetFormat{LibplaceboRenderTargetFormat::NONE};
  GuiCompositionColorDomain guiDomain;
  GuiCompositeAlphaSemantics guiAlpha;
  LibplaceboGuiRowOrder rowOrder{LibplaceboGuiRowOrder::UNKNOWN};
  // Actual stored transfer; independent of physical storage and display encoding.
  // UNKNOWN is not a qualified destination.
  pl_color_transfer destinationTransfer{PL_COLOR_TRC_UNKNOWN};
  // Partial canvas: absolute raster bounds of the video. Only native linear
  // SDR is admitted until encoded-border transfer/dither is qualified.
  std::optional<KODI::VIDEO::TargetPixelBounds> videoRectangle{};
};

[[nodiscard]] inline bool IsLibplaceboPartialCanvasRectangleValid(
    const KODI::VIDEO::TargetPixelBounds& rect, uint32_t width, uint32_t height) noexcept
{
  return rect.left < rect.right && rect.top < rect.bottom && rect.right <= width &&
         rect.bottom <= height && rect != KODI::VIDEO::TargetPixelBounds{0, 0, width, height};
}

enum class LibplaceboCompositionHookStatus
{
  NOT_REQUESTED,
  NOT_INVOKED,
  APPLIED,
  FAILED,
};

/*!\brief Move-only call-scoped libplacebo render parameters.
 *
 * pl_render_params stores pointers. The color-map allocation is deliberately
 * heap-backed so its address survives moves of this result and remains valid
 * until the caller's pl_render_image invocation returns.
 */
class LibplaceboPreparedRenderParams
{
public:
  struct ContainmentState
  {
    bool enabled{};
    uint32_t requiredStages{};
    uint32_t appliedStages{};
    KODI::VIDEO::VideoSignalContainmentQualification::ExecutionIdentity execution;
    // The OUTPUT-stage containment targets the linear BT.709 SDR domain rather than PQ.
    bool sdrOutputDomain{};
  };
  struct ReferenceWhiteState
  {
    float scale{};
    float maximumLinearComponent{};
    bool applied{};
    std::string shaderBody;
  };

  // Heap-backed, call-scoped immutable inputs and per-render callback evidence.
  struct LinearCompositionState
  {
    const LibplaceboLinearCompositionRequest request;
    const float guiWhiteScale;
    const pl_color_space encodedOutputColor;
    const ContainmentState* const containment;
    const ReferenceWhiteState* const referenceWhite;
    LibplaceboCompositionHookStatus status{LibplaceboCompositionHookStatus::NOT_INVOKED};
  };

  LibplaceboPreparedRenderParams(const LibplaceboPreparedRenderParams&) = delete;
  LibplaceboPreparedRenderParams& operator=(const LibplaceboPreparedRenderParams&) = delete;
  LibplaceboPreparedRenderParams(LibplaceboPreparedRenderParams&&) noexcept = default;
  LibplaceboPreparedRenderParams& operator=(LibplaceboPreparedRenderParams&&) noexcept = default;

  [[nodiscard]] const pl_render_params& Params() const { return m_params; }
  [[nodiscard]] const pl_color_space* CompositionEncodedColor() const noexcept
  {
    return m_linearComposition ? &m_linearComposition->encodedOutputColor : nullptr;
  }
  [[nodiscard]] float CompositionGuiWhiteScale() const noexcept
  {
    return m_linearComposition ? m_linearComposition->guiWhiteScale : 0.0F;
  }
  // Call-scoped input identity only; this does not grant access to either texture.
  [[nodiscard]] const LibplaceboLinearCompositionRequest* CompositionInput() const noexcept
  {
    return m_linearComposition ? &m_linearComposition->request : nullptr;
  }
  // Callback evidence only: APPLIED is not evidence of dispatch or completion.
  [[nodiscard]] LibplaceboCompositionHookStatus LinearCompositionHookStatus() const noexcept
  {
    return m_linearComposition ? m_linearComposition->status
                               : LibplaceboCompositionHookStatus::NOT_REQUESTED;
  }

  [[nodiscard]] bool Hdr10ContainmentEnabled() const noexcept
  {
    return m_containmentState && m_containmentState->enabled &&
           m_containmentState->requiredStages == (PL_HOOK_RGB | PL_HOOK_OUTPUT);
  }
  [[nodiscard]] bool OutputDomainContainmentEnabled() const noexcept
  {
    return m_containmentState && m_containmentState->enabled &&
           m_containmentState->requiredStages == PL_HOOK_OUTPUT;
  }
  [[nodiscard]] bool SdrToPqReferenceWhiteApplied() const noexcept
  {
    return m_referenceWhiteState && m_referenceWhiteState->applied;
  }
  [[nodiscard]] bool BindHdr10ContainmentExecution(
      KODI::VIDEO::VideoSignalContainmentQualification::ExecutionIdentity identity) noexcept
  {
    if (!Hdr10ContainmentEnabled() || !identity.IsValid() ||
        m_containmentState->execution.IsValid() || m_containmentState->appliedStages != 0)
      return false;
    m_containmentState->execution = identity;
    return true;
  }
  [[nodiscard]] bool BindOutputDomainContainmentExecution(
      KODI::VIDEO::VideoSignalContainmentQualification::ExecutionIdentity identity) noexcept
  {
    if (!OutputDomainContainmentEnabled() || !identity.IsValid() ||
        m_containmentState->execution.IsValid() || m_containmentState->appliedStages != 0)
      return false;
    m_containmentState->execution = identity;
    return true;
  }
  [[nodiscard]] KODI::VIDEO::VideoSignalContainmentQualification
  Hdr10ContainmentEvidence() const noexcept;
  [[nodiscard]] KODI::VIDEO::VideoSignalContainmentQualification
  OutputDomainContainmentEvidence() const noexcept;

private:
  friend class CLibplaceboRenderParamsBuilder;
  LibplaceboPreparedRenderParams(
      std::unique_ptr<pl_color_map_params> colorMap,
      std::unique_ptr<pl_peak_detect_params> peakDetect,
      std::unique_ptr<pl_deinterlace_params> deinterlace,
      std::unique_ptr<ContainmentState> containmentState,
      std::unique_ptr<ReferenceWhiteState> referenceWhiteState,
      std::unique_ptr<pl_hook> containmentHook,
      std::unique_ptr<const pl_hook*[]> hookArray,
      pl_render_params params)
    : m_colorMap(std::move(colorMap)),
      m_peakDetect(std::move(peakDetect)),
      m_deinterlace(std::move(deinterlace)),
      m_containmentState(std::move(containmentState)),
      m_referenceWhiteState(std::move(referenceWhiteState)),
      m_containmentHook(std::move(containmentHook)),
      m_hookArray(std::move(hookArray)),
      m_params(params)
  {
  }

  // pl_render_params retains this pointer across moves, so it is heap-backed like the others.
  void AttachColorAdjustment(std::unique_ptr<pl_color_adjustment> adjustment)
  {
    m_colorAdjustment = std::move(adjustment);
    m_params.color_adjustment = m_colorAdjustment.get();
  }

  void AttachDeband(std::unique_ptr<pl_deband_params> deband)
  {
    m_deband = std::move(deband);
    m_params.deband_params = m_deband.get();
  }

  std::unique_ptr<pl_color_map_params> m_colorMap;
  std::unique_ptr<pl_color_adjustment> m_colorAdjustment;
  std::unique_ptr<pl_deband_params> m_deband;
  std::unique_ptr<pl_peak_detect_params> m_peakDetect;
  std::unique_ptr<pl_deinterlace_params> m_deinterlace;
  std::unique_ptr<ContainmentState> m_containmentState;
  std::unique_ptr<ReferenceWhiteState> m_referenceWhiteState;
  std::unique_ptr<pl_hook> m_containmentHook;
  std::unique_ptr<LinearCompositionState> m_linearComposition;
  std::unique_ptr<pl_hook> m_linearCompositionHook;
  // Heap-backed because pl_render_params retains this pointer across moves.
  std::unique_ptr<const pl_hook*[]> m_hookArray;
  pl_render_params m_params{};
};

struct LibplaceboRenderParamsBuildResult
{
  LibplaceboRenderParamsBuildStatus status{
      LibplaceboRenderParamsBuildStatus::INVALID_QUALIFIED_REQUEST};
  std::optional<LibplaceboPreparedRenderParams> prepared;

  [[nodiscard]] bool IsSuccess() const
  {
    return status == LibplaceboRenderParamsBuildStatus::SUCCESS;
  }
};

class CLibplaceboRenderParamsBuilder
{
public:
  // Configuration evidence only. Additional hooks do not invalidate this lookup,
  // but do not acquire sampler-family qualification or prove execution.
  // A duplicate signature or malformed hook array is ambiguous and rejected.
  // Recognize the reserved composition signature even if the hook is malformed.
  [[nodiscard]] static bool HasLinearCompositionHook(const pl_render_params& params) noexcept;
  [[nodiscard]] static const pl_hook* FindHdr10ContainmentHook(
      const pl_render_params& params) noexcept;

  [[nodiscard]] bool CanUseHdr10Containment(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      RendererFieldRealizationIdentity fieldRealization) const noexcept;

  [[nodiscard]] LibplaceboRenderParamsBuildResult Build(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      RendererFieldRealizationIdentity fieldRealization = {},
      bool enableHdr10Containment = false) const;
  // Full-canvas, opaque-video composition in the linear working domain.
  // The destination transfer is explicit; linear output requires FP16.
  // Nonlinear output is encoded once, after composition.
  [[nodiscard]] LibplaceboRenderParamsBuildResult BuildWithLinearComposition(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      RendererFieldRealizationIdentity fieldRealization,
      bool enableHdr10Containment,
      const LibplaceboLinearCompositionRequest& composition) const;
  [[nodiscard]] LibplaceboRenderParamsBuildResult BuildWithLinearComposition(
      const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
      RendererFieldRealizationIdentity fieldRealization,
      const LibplaceboLinearCompositionRequest& composition) const;
  [[nodiscard]] LibplaceboRenderParamsBuildResult BuildDirect(
      const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
      RendererFieldRealizationIdentity fieldRealization = {}) const;

  // Qualify only the frozen full-frame, one-to-one route. The returned value
  // is generic execution evidence; filter names and mathematics stay here.
  [[nodiscard]] KODI::VIDEO::VideoReconstructionGainQualification
  QualifyOneToOneSamplerFamily(const pl_render_params& params) const noexcept;

  [[nodiscard]] LibplaceboSamplerFamilyQualification DiagnoseOneToOneSamplerFamily(
      const pl_render_params& params) const noexcept;

private:
  [[nodiscard]] LibplaceboRenderParamsBuildResult BuildWithLinearCompositionImpl(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      RendererFieldRealizationIdentity fieldRealization,
      bool enableHdr10Containment,
      const LibplaceboLinearCompositionRequest& composition,
      const KODI::VIDEO::DirectVideoExecutionAuthorization* direct) const;
};
} // namespace KODI::VIDEO::LIBPLACEBO
