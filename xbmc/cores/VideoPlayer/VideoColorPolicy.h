/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/QualifiedColorOperation.h"
#include "VideoExecutionScanState.h"

#include "VideoColorState.h"
#include "utils/HDRCapabilities.h"
#include "windowing/RuntimeOutputRequest.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace KODI::VIDEO
{

enum class SourceImportCapability
{
  UNSUPPORTED,
  OPAQUE_NATIVE_ONLY,
  PROGRESSIVE_IMPORTABLE,
  FIELD_AWARE_IMPORTABLE,
};

enum class DolbyVisionProcessingCapability
{
  NONE,
  // Parses and applies the base-layer Dolby Vision reshape only. It cannot
  // consume a residual enhancement layer.
  RESHAPE_ONLY,
  // Can execute an exact, separately retained enhancement-layer residual.
  // This is not a statement that a particular source has qualified one.
  RESIDUAL_FEL,
  NATIVE_PLATFORM,
};

enum class HlgProcessingCapability
{
  NONE,
  CONVERT_TO_PQ,
  CONVERT_TO_SDR,
  CONVERT_TO_PQ_OR_SDR,
};

enum class HlgOutputCapability
{
  NONE,
  NATIVE_END_TO_END,
};

// This is a resolved output-policy fact, not a raw display capability.  It is
// kept with the immutable output-environment snapshot so GUI and video cannot
// independently reinterpret the setting after policy admission.
enum class OutputColorRange
{
  LIMITED,
  FULL,
};

enum class OutputEnvironmentFactStatus
{
  AVAILABLE,
  ABSENT,
  UNKNOWN,
  UNAVAILABLE,
};

enum class GuiReferenceWhiteProvenance
{
  NONE,
  SYSTEM_POLICY,
  USER_POLICY,
  POLICY_FALLBACK,
};

struct OutputEnvironmentIdentity
{
  uint64_t displayGeneration{0};
  // Generation of effective settings-derived output-environment facts, not
  // VideoColorPolicySettings::generation.
  uint64_t settingsGeneration{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return displayGeneration != 0 && settingsGeneration != 0;
  }
  friend bool operator==(const OutputEnvironmentIdentity&,
                         const OutputEnvironmentIdentity&) = default;
};

struct OutputEnvironmentSnapshot
{
  // The one raw display query sampled for this output decision.  Range and
  // reference white below are separately resolved policy facts, never fields
  // fabricated into DisplayCapabilityQuery.
  DisplayCapabilityQuery displayQuery;
  OutputEnvironmentFactStatus rangeStatus{OutputEnvironmentFactStatus::UNKNOWN};
  std::optional<OutputColorRange> range;
  OutputEnvironmentFactStatus guiReferenceWhiteStatus{OutputEnvironmentFactStatus::UNKNOWN};
  std::optional<float> guiReferenceWhiteNits;
  GuiReferenceWhiteProvenance guiReferenceWhiteProvenance{GuiReferenceWhiteProvenance::NONE};
  // Display capabilities and settings-derived output-environment facts have
  // independent semantic generations. This is intentionally not the broader
  // video-policy settings generation.
  uint64_t displayGeneration{0};
  // Generation of effective settings-derived output-environment facts, not
  // the broader video-policy settings generation.
  uint64_t settingsGeneration{0};
  // Canonical effective HDR output route captured with these environment facts. The raw
  // display query can advertise PQ while policy disables the route, so capability facts alone
  // cannot qualify reuse of this immutable environment snapshot.
  bool hdrOutputRouteEnabled{false};
  [[nodiscard]] OutputEnvironmentIdentity Identity() const noexcept
  {
    return {displayGeneration, settingsGeneration};
  }

  [[nodiscard]] bool IsValidForDisplay(uint64_t display) const noexcept
  {
    return displayGeneration != 0 && settingsGeneration != 0 && displayGeneration == display;
  }

  [[nodiscard]] bool HasAuthoritativeGuiFacts() const
  {
    return rangeStatus == OutputEnvironmentFactStatus::AVAILABLE && range &&
           guiReferenceWhiteStatus == OutputEnvironmentFactStatus::AVAILABLE &&
           guiReferenceWhiteNits && *guiReferenceWhiteNits > 0.0F;
  }
};

//! Exact application/source/preparation binding for an SDR source participating in a
//! generation-qualified PQ VIDEO_GUI output. This is processing provenance only; it grants no
//! runtime, output, or presentation authority.
struct VideoOutputProcessingIntent
{
  KODI::WINDOWING::RuntimeOutputRequest applicationRequest;
  KODI::WINDOWING::RuntimeContentRequirementPublication sourceRequirement;
  OutputEnvironmentIdentity outputEnvironment;
  OutputColorRange outputRange{OutputColorRange::LIMITED};
  float guiReferenceWhiteNits{};
  GuiReferenceWhiteProvenance guiReferenceWhiteProvenance{GuiReferenceWhiteProvenance::NONE};
  uint64_t preparationIntentGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return applicationRequest.IsValid() &&
           applicationRequest.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
           applicationRequest.participants ==
               KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI &&
           sourceRequirement.IsValid() &&
           sourceRequirement.requirement == KODI::WINDOWING::RuntimeContentRequirement::SDR &&
           outputEnvironment.IsValid() &&
           outputEnvironment.displayGeneration == sourceRequirement.displayPolicyGeneration &&
           std::isfinite(guiReferenceWhiteNits) && guiReferenceWhiteNits > 0.0F &&
           (outputRange == OutputColorRange::LIMITED || outputRange == OutputColorRange::FULL) &&
           guiReferenceWhiteProvenance != GuiReferenceWhiteProvenance::NONE &&
           preparationIntentGeneration != 0;
  }

  friend bool operator==(const VideoOutputProcessingIntent&,
                         const VideoOutputProcessingIntent&) = default;
};

enum class Hdr10PlusCapability
{
  NONE,
  RETAIN_ONLY,
  PROCESS,
  NATIVE_OUTPUT,
};

enum class SourceScanMode
{
  PROGRESSIVE,
  INTERLACED,
};

/*!
 * \brief Adapt qualified execution-scan authority to the binary color-policy
 * scan transport.
 *
 * VideoExecutionScanState deliberately represents UNKNOWN while SourceScanMode
 * deliberately does not. Unresolved or structurally invalid execution scan
 * therefore fails closed instead of silently becoming progressive.
 */
[[nodiscard]] constexpr std::optional<SourceScanMode> ResolveExecutionSourceScanMode(
    const VideoExecutionScanState& executionScan) noexcept
{
  if (!executionScan.IsScanQualified())
    return std::nullopt;

  switch (executionScan.scan)
  {
    case VideoSourceScanType::PROGRESSIVE:
      return SourceScanMode::PROGRESSIVE;
    case VideoSourceScanType::INTERLACED:
      return SourceScanMode::INTERLACED;
    case VideoSourceScanType::UNKNOWN:
    default:
      return std::nullopt;
  }
}

enum class RendererPreference
{
  AUTO,
  DIRECT,
  COLOR_PROCESSOR,
  NATIVE_PLATFORM,
};

//! Integrated Wayland libplacebo owns the renderer preference; legacy render-method settings are
//! preserved for other platforms and cannot alter the committed integrated renderer path.
[[nodiscard]] constexpr RendererPreference ResolveRendererPreferenceForIntegratedLibplaceboSession(
    bool integratedWaylandSession, RendererPreference legacyPreference) noexcept
{
  return integratedWaylandSession ? RendererPreference::COLOR_PROCESSOR : legacyPreference;
}

enum class HdrOutputPreference
{
  AUTO,
  FORCE_HDR,
  FORCE_SDR,
};

enum class DolbyVisionReshapePreference
{
  AUTO,
  APPLY,
  SKIP,
  INVALID,
};

[[nodiscard]] DolbyVisionReshapePreference ParseP81RouteOverride(std::string_view value) noexcept;

enum class VideoToneMapMethod
{
  OFF,
  REINHARD,
  ACES,
  HABLE,
  // libplacebo's piecewise-polynomial curve and the ITU-R BT.2390 EETF.
  SPLINE,
  BT2390,
};

// libplacebo v7.387.0's Reinhard control descriptor is [.001, .99], with .50
// as its default. Keep the float32 descriptor values so persisted CVideoSettings
// values compare against the same representable boundaries.
inline constexpr double VIDEO_REINHARD_CONTRAST_MIN = 0.001F;
inline constexpr double VIDEO_REINHARD_CONTRAST_DEFAULT = 0.5F;
inline constexpr double VIDEO_REINHARD_CONTRAST_MAX = 0.99F;

[[nodiscard]] bool IsVideoToneMapParameterValid(VideoToneMapMethod method,
                                                double parameter) noexcept;
[[nodiscard]] double GetDefaultVideoToneMapParameter(VideoToneMapMethod method) noexcept;

// Optional backend refinement for the shared tone-mapping capability. When present, this
// advertises the algorithms the active processor can execute for the qualified HDR10 route.
enum class VideoToneMapMethodCapability : uint8_t
{
  NONE = 0,
  REINHARD = 1U << 0,
  HABLE = 1U << 1,
  SPLINE = 1U << 2,
  BT2390 = 1U << 3,
};

[[nodiscard]] constexpr VideoToneMapMethodCapability operator|(
    VideoToneMapMethodCapability left, VideoToneMapMethodCapability right) noexcept
{
  return static_cast<VideoToneMapMethodCapability>(static_cast<uint8_t>(left) |
                                                   static_cast<uint8_t>(right));
}

[[nodiscard]] constexpr bool HasToneMapMethodCapability(
    VideoToneMapMethodCapability capabilities, VideoToneMapMethodCapability method) noexcept
{
  return (static_cast<uint8_t>(capabilities) & static_cast<uint8_t>(method)) != 0;
}

enum class ProcessingPath
{
  DIRECT,
  COLOR_PROCESSOR,
  NATIVE_PLATFORM,
  NONE,
};

enum class DolbyVisionReshapeMode
{
  NONE,
  REQUIRED,
  OPTIONAL_APPLY,
  OPTIONAL_SKIP,
};

enum class ToneMapMode
{
  NONE,
  HDR_TO_SDR,
  HLG_TO_PQ,
  HLG_TO_SDR,
};

enum class DynamicMetadataMode
{
  NONE,
  RETAIN_ONLY,
  PROCESS,
  NATIVE_OUTPUT,
};

enum class VideoColorFallbackMode
{
  NONE,
  LEGACY_DIRECT,
  COMPATIBLE_DV_BASE,
  STATIC_HDR10,
};

enum class VideoColorFallbackTrigger : uint32_t
{
  NONE = 0,
  SOURCE_IMPORT_FAILURE = 1U << 0,
  METADATA_MAPPING_FAILURE = 1U << 1,
  RENDER_FAILURE = 1U << 2,
  TARGET_RESOURCE_FAILURE = 1U << 3,
};

constexpr VideoColorFallbackTrigger operator|(VideoColorFallbackTrigger left,
                                              VideoColorFallbackTrigger right)
{
  return static_cast<VideoColorFallbackTrigger>(static_cast<uint32_t>(left) |
                                                static_cast<uint32_t>(right));
}

constexpr bool HasFallbackTrigger(VideoColorFallbackTrigger value,
                                  VideoColorFallbackTrigger trigger)
{
  return (static_cast<uint32_t>(value) & static_cast<uint32_t>(trigger)) != 0;
}

struct VideoColorFallbackPolicy
{
  VideoColorFallbackMode mode{VideoColorFallbackMode::NONE};
  VideoColorFallbackTrigger allowedTriggers{VideoColorFallbackTrigger::NONE};
};

enum class OutputEncoding
{
  SDR_BT709,
  PQ_BT2020,
  HLG_BT2020,
  NATIVE_DOLBY_VISION,
  INVALID,
};

enum class VideoOutputMode
{
  SDR,
  HDR_PQ,
  HDR_HLG,
  NATIVE_DOLBY_VISION,
  INVALID,
};

enum class HdrOutputLuminanceSource
{
  NONE,
  ACTIVE_DISPLAY,
  USER_SETTING,
  PLATFORM_FALLBACK,
};

enum class PolicyDisposition
{
  SUPPORTED,
  SAFE_FALLBACK,
  UNSUPPORTED,
  INVALID_INPUT,
};

enum class ColorExecutionDisposition
{
  DIRECT,
  QUALIFIED,
  SAFE_FALLBACK,
  REJECT,
};

enum class SafeFallbackExecution
{
  NONE,
  DIRECT_PRESENTATION,
  QUALIFIED_PROCESSING,
};

enum class ColorPolicyTransportStatus
{
  VALID_DIRECT,
  VALID_QUALIFIED,
  VALID_SAFE_FALLBACK_DIRECT,
  VALID_SAFE_FALLBACK_QUALIFIED,
  VALID_REJECT,
  INVALID_SEMANTIC_DISPOSITION,
  INVALID_PROCESSING_PATH,
  INVALID_FALLBACK_ROUTE,
  MANDATORY_PROCESSING_UNSATISFIED,
  INVALID_OUTPUT_EQUIVALENCE,
};

enum class PolicyReason
{
  NONE,
  INVALID_SOURCE,
  INVALID_CAPABILITY_GENERATION,
  INVALID_SETTINGS_GENERATION,
  UNKNOWN_SOURCE,
  CONTRADICTORY_SOURCE,
  SOURCE_IMPORT_UNAVAILABLE,
  MANDATORY_DV_RESHAPE_UNAVAILABLE,
  DV_RPU_ABSENT,
  DV_RPU_UNVALIDATED,
  DV_RPU_MALFORMED,
  DV_RPU_UNSUPPORTED,
  DV_RESIDUAL_REQUIRED,
  DV_BASE_LAYER_NOT_PROVEN,
  DV_BASE_LAYER_FALLBACK,
  DV_OPTIONAL_RESHAPE_SKIPPED,
  INVALID_DV81_ROUTE_OVERRIDE,
  DISPLAY_CAPABILITY_UNKNOWN,
  HDR_DISPLAY_UNAVAILABLE,
  HDR_TARGET_LUMINANCE_UNAVAILABLE,
  TONE_MAPPING_UNAVAILABLE,
  HLG_NATIVE_OUTPUT_UNAVAILABLE,
  HDR10_PLUS_PROCESSING_UNAVAILABLE,
  HDR10_PLUS_OUTPUT_UNAVAILABLE,
  NATIVE_PLATFORM_REQUIRED,
  INTERLACED_PROCESSING_UNAVAILABLE,
  TONE_MAPPING_METHOD_UNSUPPORTED,
  // PQ handed to a compositor-managed SDR output, which maps it to SDR itself, because Kodi will
  // not tone-map this source (method Off, or a source the HDR-to-SDR route does not admit).
  COMPOSITOR_TONE_MAPPING,
};

struct VideoRenderTargetColorState
{
  enum class TargetMode
  {
    LEGACY_ENCODED_OUTPUT,
    LINEAR_COMPOSITION_OUTPUT,
  };

  TargetMode mode{TargetMode::LEGACY_ENCODED_OUTPUT};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  HdrOutputLuminanceSource luminanceSource{HdrOutputLuminanceSource::NONE};
};

struct RendererColorCapabilities
{
  uint64_t generation{0};
  SourceImportCapability sourceImport{SourceImportCapability::UNSUPPORTED};
  VideoRenderTargetColorState::TargetMode renderTargetMode{
      VideoRenderTargetColorState::TargetMode::LEGACY_ENCODED_OUTPUT};
  DolbyVisionProcessingCapability dolbyVision{DolbyVisionProcessingCapability::NONE};
  HlgProcessingCapability hlg{HlgProcessingCapability::NONE};
  Hdr10PlusCapability hdr10Plus{Hdr10PlusCapability::NONE};
  bool pqToneMapping{false};
  // The renderer can run the narrowly qualified HDR10-to-linear producer
  // route with explicit pre-transfer and linear-target containment. This is
  // distinct from both general PQ tone mapping and temporal peak detection.
  bool hdr10SignalContainment{false};
  // The active renderer/backend supports libplacebo's immediate temporal
  // source-peak detection prerequisites. This is intentionally distinct from
  // general PQ tone mapping.
  bool peakDetection{false};
  // The renderer executes Kodi's qualified scaler presets (VideoScalerPreset)
  // through libplacebo and can prove their reconstruction gain.
  bool scalerPresets{false};
  // The renderer executes Kodi's brightness and contrast as libplacebo's colour adjustment.
  bool pictureAdjustments{false};
  // The renderer executes Kodi's debanding presets as grain-free libplacebo debanding.
  bool debanding{false};
  bool nativePlatformPresentation{false};
  std::optional<VideoToneMapMethodCapability> toneMapMethods;
  // The catalogue operations this renderer's executor admits. When present it is authoritative:
  // policy grants a colour feature only if the operation it produces is in this set. Absent for
  // legacy renderers, whose flags above keep their established meaning.
  std::optional<QualifiedColorOperationSet> qualifiedOperations;
};

// The executor admits some operation that tone maps to SDR.
[[nodiscard]] constexpr bool AdmitsSdrToneMap(const QualifiedColorOperationSet& operations) noexcept
{
  using Kind = QualifiedColorOperationKind;
  return operations.ContainsKind(Kind::HDR10_TO_SDR) ||
         operations.ContainsKind(Kind::HDR10_COMPATIBLE_BASE_TO_SDR) ||
         operations.ContainsKind(Kind::HDR10_PLUS_TO_SDR) ||
         operations.ContainsKind(Kind::HLG_TO_SDR) ||
         operations.ContainsKind(Kind::DOLBY_VISION_RESHAPE_TO_SDR) ||
         operations.ContainsKind(Kind::DOLBY_VISION_FEL_TO_SDR);
}

// A declared executor admits exactly operation; a legacy renderer (no set) is not constrained here.
[[nodiscard]] constexpr bool RendererAdmitsOperation(const RendererColorCapabilities& renderer,
                                                     QualifiedColorOperation operation) noexcept
{
  return !renderer.qualifiedOperations || renderer.qualifiedOperations->Contains(operation);
}

[[nodiscard]] bool IsVideoToneMapSelectionSupported(
    const RendererColorCapabilities& renderer,
    VideoToneMapMethod method,
    float parameter) noexcept;
[[nodiscard]] bool IsVideoToneMapMethodSupported(const RendererColorCapabilities& renderer,
                                                 VideoToneMapMethod method) noexcept;
[[nodiscard]] bool HasSupportedVideoToneMapMethod(
    const RendererColorCapabilities& renderer) noexcept;

struct VideoColorPolicyInput
{
  const VideoSourceColorState& source;
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  //! False when the decoder could not decode a required enhancement layer for
  //! this picture. The source still declares it; the route cannot use it.
  bool enhancementLayerDecodable{true};
};

struct DisplayColorCapabilities
{
  uint64_t generation{0};
  DisplayCapabilityQueryStatus capabilityQueryStatus{DisplayCapabilityQueryStatus::NOT_QUERIED};
  // Effective policy gate for HDR output, separate from display capability and physical state.
  bool hdrOutputRouteEnabled{false};
  // Advertised PQ/BT.2020 output capability. Selecting PQ also requires the route gate and
  // source/processing prerequisites.
  bool pqBt2020{false};
  // Independently observed physical output state for compositor-managed backends. Unknown is
  // nullopt; observed HDR is true and observed SDR is false. This observation grants no output
  // contract or presentation authority by itself.
  std::optional<bool> compositorOutputHdrState;
  HlgOutputCapability hlg{HlgOutputCapability::NONE};
  bool hdr10Plus{false};
  bool nativeDolbyVision{false};
  std::optional<float> minimumLuminanceNits;
  std::optional<float> peakLuminanceNits;
  HdrOutputLuminanceSource luminanceSource{HdrOutputLuminanceSource::NONE};
};

enum class VideoPeakDetectionPreference
{
  OFF,
  AUTO,
  ON,
};

// Upscaling filter used for the main image and for chroma reconstruction.
// DEFAULT is the qualified libplacebo default (lanczos); downscaling stays
// hermite for every preset. Only separable (orthogonal) filters are listed:
// their reconstruction gain is derived from generated filter weights.
enum class VideoScalerPreset
{
  DEFAULT,
  BILINEAR,
  MITCHELL,
  CATMULL_ROM,
  SPLINE36,
  LANCZOS,
};

[[nodiscard]] constexpr bool IsVideoScalerPresetValid(VideoScalerPreset preset) noexcept
{
  return preset == VideoScalerPreset::DEFAULT || preset == VideoScalerPreset::BILINEAR ||
         preset == VideoScalerPreset::MITCHELL || preset == VideoScalerPreset::CATMULL_ROM ||
         preset == VideoScalerPreset::SPLINE36 || preset == VideoScalerPreset::LANCZOS;
}

// Debanding strength. Executed without grain: the smoothing is a weighted average of real source
// samples, so it stays inside the source signal envelope; added grain would not.
enum class VideoDebandPreset
{
  OFF,
  LOW,
  MEDIUM,
  HIGH,
};

[[nodiscard]] constexpr bool IsVideoDebandPresetValid(VideoDebandPreset preset) noexcept
{
  return preset == VideoDebandPreset::OFF || preset == VideoDebandPreset::LOW ||
         preset == VideoDebandPreset::MEDIUM || preset == VideoDebandPreset::HIGH;
}

// Kodi's per-file brightness and contrast sliders (0..100, 50 is neutral), as the user set them.
struct VideoPictureAdjustmentPreference
{
  float brightness{50.0F};
  float contrast{50.0F};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    // NaN fails every comparison, so this also rejects non-finite values.
    return brightness >= 0.0F && brightness <= 100.0F && contrast >= 0.0F && contrast <= 100.0F;
  }
  [[nodiscard]] constexpr bool IsNeutral() const noexcept
  {
    return brightness == 50.0F && contrast == 50.0F;
  }
  constexpr bool operator==(const VideoPictureAdjustmentPreference&) const = default;
};

// A granted picture adjustment in libplacebo's pl_color_adjustment units. libplacebo applies it
// in the decode matrix, to the source-encoded signal before linearization:
// rgb' = contrast * rgb + brightness.
struct VideoPictureAdjustmentState
{
  float brightness{0.0F};
  float contrast{1.0F};

  [[nodiscard]] constexpr bool IsNeutral() const noexcept
  {
    return brightness == 0.0F && contrast == 1.0F;
  }
  constexpr bool operator==(const VideoPictureAdjustmentState&) const = default;
};

[[nodiscard]] constexpr bool IsVideoPictureAdjustmentStateValid(
    const VideoPictureAdjustmentState& state) noexcept
{
  return state.brightness >= -0.5F && state.brightness <= 0.5F && state.contrast >= 0.0F &&
         state.contrast <= 2.0F;
}

// Maps the sliders to the granted adjustment. On an SDR-encoded source this is the legacy Kodi
// renderers' mapping: black offset (b - 50) / 100 and gain c / 50. A PQ or HLG code value spans
// far more luminance per step (+0.5 in PQ lifts black to about 90 nits), so the same slider
// travel is a fifth as wide there: offset (b - 50) / 500 and gain 1 + (c - 50) / 250.
[[nodiscard]] constexpr VideoPictureAdjustmentState ResolveVideoPictureAdjustment(
    const VideoPictureAdjustmentPreference& preference, bool hdrEncodedSource) noexcept
{
  if (hdrEncodedSource)
    return {(preference.brightness - 50.0F) / 500.0F,
            1.0F + (preference.contrast - 50.0F) / 250.0F};
  return {(preference.brightness - 50.0F) / 100.0F, preference.contrast / 50.0F};
}

struct VideoColorPolicySettings
{
  uint64_t generation{0};
  RendererPreference rendererPreference{RendererPreference::AUTO};
  HdrOutputPreference hdrOutputPreference{HdrOutputPreference::AUTO};
  DolbyVisionReshapePreference p81ReshapePreference{DolbyVisionReshapePreference::AUTO};
  VideoToneMapMethod toneMapMethod{VideoToneMapMethod::OFF};
  float toneMapParameter{1.0F};
  // Raw user preference. Policy decides whether the qualified source/output
  // relationship can authorize temporal source peak detection.
  VideoPeakDetectionPreference peakDetectionPreference{VideoPeakDetectionPreference::AUTO};
  // Raw user preference. Policy grants it only to a renderer that executes
  // and qualifies scaler presets.
  VideoScalerPreset scalerPreset{VideoScalerPreset::DEFAULT};
  // Raw user preference. Policy grants it to a renderer that executes debanding, on any route
  // it executes itself, like the scaler.
  VideoDebandPreset debandPreset{VideoDebandPreset::OFF};
  // Raw user preference. Policy grants it only where the route already processes colour.
  VideoPictureAdjustmentPreference pictureAdjustment;
};

enum class VideoColorMapMode
{
  LIBPLACEBO_DEFAULTS,
  DISPLAY_PEAK_ADAPTATION,
  EXPLICIT_TONE_MAP,
  SDR_TO_PQ_REFERENCE_WHITE,
};

enum class VideoPeakDetectionMode
{
  DISABLED,
  ENABLED,
};

struct VideoColorMapState
{
  VideoColorMapMode mode{VideoColorMapMode::LIBPLACEBO_DEFAULTS};
  VideoToneMapMethod toneMapMethod{VideoToneMapMethod::OFF};
  double toneMapParameter{1.0};
  VideoPeakDetectionMode peakDetection{VideoPeakDetectionMode::DISABLED};
};

struct VideoReconstructionState
{
  VideoScalerPreset scaler{VideoScalerPreset::DEFAULT};
  VideoDebandPreset deband{VideoDebandPreset::OFF};
};

struct VideoProcessingColorState
{
  constexpr VideoProcessingColorState() = default;
  constexpr VideoProcessingColorState(
      ProcessingPath processingPath,
      DolbyVisionReshapeMode reshapeMode = DolbyVisionReshapeMode::NONE,
      ToneMapMode toneMapMode = ToneMapMode::NONE,
      DynamicMetadataMode metadataMode = DynamicMetadataMode::NONE)
    : path(processingPath),
      dolbyVisionReshape(reshapeMode),
      toneMap(toneMapMode),
      dynamicMetadata(metadataMode)
  {
  }

  ProcessingPath path{ProcessingPath::NONE};
  DolbyVisionReshapeMode dolbyVisionReshape{DolbyVisionReshapeMode::NONE};
  ToneMapMode toneMap{ToneMapMode::NONE};
  DynamicMetadataMode dynamicMetadata{DynamicMetadataMode::NONE};
  VideoColorMapState colorMap;
  VideoColorFallbackPolicy fallback;
  // Sample reconstruction, not a colour transform: valid on DIRECT and
  // processing routes alike.
  VideoReconstructionState reconstruction;
  // A colour transform: non-neutral only on COLOR_PROCESSOR routes without Dolby Vision
  // reshaping, which decodes through its own RPU matrix.
  VideoPictureAdjustmentState pictureAdjustment;
};

enum class OutputStaticMetadataDecision
{
  PRESERVE_EQUIVALENT_SOURCE,
  DERIVE,
  OMIT,
};

enum class OutputMetadataEquivalence
{
  NOT_PROVEN,
  PROVEN_SOURCE,
  PROVEN_COMPATIBLE_BASE,
};

enum class ColorOutputSignalSubmissionStatus
{
  ACCEPTED,
  UNSUPPORTED_COMPATIBILITY_PATH,
  MATCHING_RUNTIME_PENDING,
  REJECTED,
};

struct VideoOutputSignalMetadata
{
  OutputStaticMetadataDecision decision{OutputStaticMetadataDecision::OMIT};
  OutputMetadataEquivalence equivalence{OutputMetadataEquivalence::NOT_PROVEN};
  VideoStaticHdrMetadata staticMetadata;
};

struct VideoOutputColorState
{
  OutputEncoding encoding{OutputEncoding::INVALID};
  VideoOutputMode mode{VideoOutputMode::INVALID};
  VideoRenderTargetColorState renderTarget;
  VideoOutputSignalMetadata outputSignal;
};

struct VideoColorPolicyResult
{
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  VideoProcessingColorState processing;
  // Semantic output selected by policy. This is requested output intent, not evidence that the
  // compositor or physical target has realised it; the output transaction owns that authority.
  VideoOutputColorState desiredOutput;
  // Stable source/renderer/route eligibility, independent of the current
  // peak-detection preference and resulting execution path.
  bool peakDetectionEligible{false};
  // The renderer and route can execute brightness and contrast, whatever their current values.
  bool pictureAdjustmentEligible{false};
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};
  std::optional<OutputEnvironmentSnapshot> outputEnvironment;
  std::optional<VideoOutputProcessingIntent> outputProcessingIntent;
  // Output-intent context used by the existing settings applicability resolver. These facts
  // do not grant output or presentation authority.
  bool sdrOutputRouteRequired{false};
  bool colorProcessorAllowed{false};
  // Exact inputs used by the policy decision. These are carried for bounded flight evidence;
  // they do not add output or presentation authority.
  HdrOutputPreference hdrOutputPreference{HdrOutputPreference::AUTO};
  bool hdrOutputRouteEnabled{false};
  bool canToneMapEvaluated{false};
  bool canToneMap{false};
  VideoToneMapMethod toneMapPreference{VideoToneMapMethod::OFF};
  float toneMapPreferenceParameter{1.0F};
};

//! Owned parsed mapping is an alternative to raw RPU transport, not processing authority.
[[nodiscard]] inline bool HasUsableParsedDolbyVisionMapping(const VideoSourceColorState& source)
{
  return source.dolbyVisionReshape.IsComplete() && source.dolbyVisionLuminance.present &&
         source.dolbyVisionLuminance.IsStructurallyValid();
}

[[nodiscard]] VideoColorPolicyResult ResolveVideoColorPolicy(
    const VideoColorPolicyInput& input,
    const RendererColorCapabilities& renderer,
    const DisplayColorCapabilities& display,
    const VideoColorPolicySettings& settings);

//! A route requirement only: no display, runtime, processing or presentation authority.
//! REQUIRE_HDR describes the processed PQ route, not the source's original encoding.
enum class ProspectiveNativeColourRequirement
{
  UNDETERMINED,
  PRESERVE,
  REQUIRE_SDR,
  REQUIRE_HDR,
};

//! The caller must separately establish physical native PQ support and request permission.
//! Active display luminance is not required here; it remains mandatory for actual PQ policy.
[[nodiscard]] ProspectiveNativeColourRequirement ResolveProspectiveNativeColourRequirement(
    const VideoColorPolicyInput& input,
    const RendererColorCapabilities& renderer,
    const VideoColorPolicySettings& settings,
    bool nativePqRouteSupported);

[[nodiscard]] ColorPolicyTransportStatus ValidateColorPolicyTransport(
    const VideoSourceColorState& source, const VideoColorPolicyResult& policy);

[[nodiscard]] DisplayColorCapabilities MakeDisplayColorCapabilities(
    const DisplayCapabilityQuery& query,
    uint64_t generation,
    bool hdrOutputRouteEnabled,
    HlgOutputCapability verifiedHlgOutput = HlgOutputCapability::NONE,
    std::optional<float> peakLuminanceNits = std::nullopt,
    std::optional<float> minimumLuminanceNits = std::nullopt,
    HdrOutputLuminanceSource luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY);

} // namespace KODI::VIDEO
