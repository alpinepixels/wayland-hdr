/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayerInfoVideoViewModel.h"

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

extern "C"
{
#include <libavutil/pixdesc.h>
}

#include <sstream>
#include <string_view>
#include <utility>

namespace
{
using namespace KODI::VIDEO;

std::string KnownValue(const VideoSourceCodedFact& fact)
{
  return fact.availability == VideoSourceFactAvailability::KNOWN ? fact.value : std::string{};
}

std::string HumanizeVideoCodec(std::string_view codec)
{
  if (codec == "hevc" || codec == "h265")
    return "H.265 (HEVC)";
  if (codec == "h264" || codec == "avc")
    return "H.264 (AVC)";
  if (codec == "av1")
    return "AV1";
  if (codec == "vp9")
    return "VP9";
  if (codec == "mpeg2video")
    return "MPEG-2";
  if (codec == "vc1")
    return "VC-1";
  return std::string{codec};
}

std::string HumanizeVideoProfile(std::string_view profile)
{
  if (profile == "main")
    return "Main";
  if (profile == "main-10")
    return "Main 10";
  if (profile == "high")
    return "High";
  if (profile.starts_with("profile-"))
    return "Profile " + std::string{profile.substr(8)};
  return std::string{profile};
}

std::string NormalVideoCodec(std::string_view codec, std::string_view profile)
{
  const auto friendlyCodec = HumanizeVideoCodec(codec);
  const auto friendlyProfile = HumanizeVideoProfile(profile);
  if (friendlyCodec.empty())
    return friendlyProfile;
  return friendlyProfile.empty() ? friendlyCodec : friendlyCodec + " " + friendlyProfile;
}

std::string SourceFormat(const VideoSourceColorState& source)
{
  switch (source.classification)
  {
    case VideoSourceClassification::SDR:
      return "SDR";
    case VideoSourceClassification::HDR10:
      return "HDR10";
    case VideoSourceClassification::HLG:
      return "HLG";
    case VideoSourceClassification::HDR10_PLUS:
      if (source.dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata())
        return "HDR10+";
      return source.encoding.transfer == AVCOL_TRC_SMPTE2084 ? "HDR10" : std::string{};
    case VideoSourceClassification::DOLBY_VISION_PROFILE_5:
      return "Dolby Vision P5";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_7:
      if (!source.dolbyVision)
        return "Dolby Vision P7";
      if (source.dolbyVision->enhancementLayerPresent &&
          source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED)
        return "Dolby Vision P7 FEL";
      if (source.dolbyVision->enhancementLayerPresent &&
          source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE)
        return "Dolby Vision P7 MEL";
      return "Dolby Vision P7";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
      return "Dolby Vision P8.1";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
      return "Dolby Vision P8.4";
    case VideoSourceClassification::DOLBY_VISION_PROFILE_10:
      return "Dolby Vision P10";
    case VideoSourceClassification::UNKNOWN:
    case VideoSourceClassification::CONTRADICTORY:
    case VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      return {};
  }
  return {};
}

std::string Rational(const VideoColorRational& value)
{
  if (!value.IsStructurallyValid())
    return {};
  return std::to_string(value.numerator) + "/" + std::to_string(value.denominator);
}

bool IsHdr(VideoSourceClassification classification)
{
  return classification != VideoSourceClassification::UNKNOWN &&
         classification != VideoSourceClassification::CONTRADICTORY &&
         classification != VideoSourceClassification::SDR;
}

std::string Primaries(AVColorPrimaries primaries)
{
  switch (primaries)
  {
    case AVCOL_PRI_BT2020:
      return "BT.2020";
    case AVCOL_PRI_BT709:
      return "BT.709";
    default:
      return {};
  }
}

std::string Transfer(AVColorTransferCharacteristic transfer)
{
  switch (transfer)
  {
    case AVCOL_TRC_SMPTE2084:
      return "PQ";
    case AVCOL_TRC_ARIB_STD_B67:
      return "HLG";
    case AVCOL_TRC_BT709:
      return "BT.709";
    default:
      return {};
  }
}

std::string Matrix(AVColorSpace matrix)
{
  switch (matrix)
  {
    case AVCOL_SPC_BT2020_NCL:
      return "BT.2020 NCL";
    case AVCOL_SPC_BT709:
      return "BT.709";
    default:
      return {};
  }
}

std::string Range(VideoColorRange range)
{
  switch (range)
  {
    case VideoColorRange::LIMITED:
      return "Limited";
    case VideoColorRange::FULL:
      return "Full";
    case VideoColorRange::UNKNOWN:
      return {};
  }
  return {};
}

std::string ChromaLocation(AVChromaLocation location)
{
  switch (location)
  {
    case AVCHROMA_LOC_LEFT:
      return "Left";
    case AVCHROMA_LOC_CENTER:
      return "Center";
    case AVCHROMA_LOC_TOPLEFT:
      return "Top-left";
    case AVCHROMA_LOC_TOP:
      return "Top";
    case AVCHROMA_LOC_BOTTOMLEFT:
      return "Bottom-left";
    case AVCHROMA_LOC_BOTTOM:
      return "Bottom";
    case AVCHROMA_LOC_UNSPECIFIED:
    case AVCHROMA_LOC_NB:
      return {};
  }
  return {};
}

std::string Size(uint32_t width, uint32_t height)
{
  if (width == 0 || height == 0)
    return {};
  return std::to_string(width) + "×" + std::to_string(height);
}

std::string FrameRateNumber(const VideoSourceTemporalState& temporal)
{
  if (!temporal.HasStableCadence())
    return {};

  std::ostringstream value;
  value.precision(3);
  value << std::fixed
        << static_cast<double>(temporal.nominalRate.rate) / temporal.nominalRate.scale;
  return value.str();
}

std::string FrameRate(const VideoSourceTemporalState& temporal)
{
  const auto rate = FrameRateNumber(temporal);
  return rate.empty() ? rate : rate + " fps";
}

std::string Scan(const VideoSourceScanState& scan)
{
  if (!scan.IsScanQualified())
    return {};
  return scan.scan == VideoSourceScanType::PROGRESSIVE ? "Progressive" : "Interlaced";
}

std::string ImportKind(VideoImportedRepresentationKind kind)
{
  switch (kind)
  {
    case VideoImportedRepresentationKind::SOFTWARE:
      return "Software import";
    case VideoImportedRepresentationKind::VAAPI:
      return "VAAPI import";
    case VideoImportedRepresentationKind::EXTERNAL_IMAGE:
      return "External image import";
    case VideoImportedRepresentationKind::UNKNOWN:
      return {};
  }
  return {};
}

std::string Renderer(int method)
{
  switch (method)
  {
    case RENDER_METHOD_GLSL:
      return "GLSL";
    case RENDER_METHOD_SOFTWARE:
      return "Software";
    case RENDER_METHOD_LIBPLACEBO:
      return "Embedded libplacebo";
    case RENDER_METHOD_STANDALONE_LIBPLACEBO:
      return "libplacebo";
    default:
      return {};
  }
}

std::string DecoderRoute(KODI::VIDEO::VideoDecoderRoute route)
{
  switch (route)
  {
    case KODI::VIDEO::VideoDecoderRoute::VULKAN_VIDEO:
      return "Vulkan Video";
    case KODI::VIDEO::VideoDecoderRoute::VAAPI:
      return "VAAPI";
    case KODI::VIDEO::VideoDecoderRoute::SOFTWARE:
      return "Software";
    case KODI::VIDEO::VideoDecoderRoute::OTHER_HARDWARE:
      return "Other hardware";
    case KODI::VIDEO::VideoDecoderRoute::UNKNOWN:
      return {};
  }
  return {};
}

// Factory identity is published only after successful renderer configuration.
// This table intentionally omits unqualified or platform-dependent factory IDs.
std::string GraphicsBackend(std::string_view rendererId)
{
  if (rendererId == "vulkan-native")
    return "Vulkan";
  if (rendererId == "standalone-libplacebo")
    return "OpenGL";
  return {};
}

bool HasExactRendererAuthority(const VideoPresentationInfo& presentation)
{
  const auto& capabilities = presentation.rendererCapabilities;
  const auto generation = capabilities.rendererExecutionGeneration;
  if (generation == 0 || !capabilities.selectedRendererId)
    return false;

  // A work ticket authorizes output work; it is not evidence that the renderer
  // graph accepted or processed this frame.
  const bool matchingGraphExecution =
      presentation.rendererGraphExecution &&
      presentation.rendererGraphExecution->Matches(presentation.identity, presentation.handle,
                                                   generation) &&
      *presentation.rendererCapabilities.selectedRendererId == "vulkan-native";
  const bool matchingResult = presentation.rendererExecution &&
                              presentation.rendererExecution->HasImportedRepresentation() &&
                              presentation.rendererExecution->rendererExecutionGeneration == generation &&
                              presentation.rendererExecution->identity == presentation.identity &&
                              presentation.rendererExecution->handle == presentation.handle;
  return matchingGraphExecution || matchingResult;
}

// Configuration is a separate observation from exact-frame execution.
// Without a frame witness, show independently labelled facts rather than
// claiming that the configured renderer executed the current picture.
bool HasConfiguredRendererWithoutFrameWitness(const VideoPresentationInfo& presentation)
{
  const auto& capabilities = presentation.rendererCapabilities;
  return capabilities.rendererExecutionGeneration != 0 &&
         capabilities.selectedRendererId.has_value() &&
         !GraphicsBackend(*capabilities.selectedRendererId).empty() &&
         !presentation.rendererGraphExecution && !presentation.rendererExecution;
}

std::string VideoPipeline(const VideoPresentationInfo& presentation)
{
  const bool exact = HasExactRendererAuthority(presentation);
  const bool configuredOnly = HasConfiguredRendererWithoutFrameWitness(presentation);
  if (!exact && !configuredOnly)
    return {};

  const auto graphics = GraphicsBackend(*presentation.rendererCapabilities.selectedRendererId);
  const auto decoder = DecoderRoute(presentation.decoderRoute);
  if (graphics.empty() || decoder.empty())
    return {};

  if (exact)
    return graphics + " / " + decoder;

  // Keep the renderer/decoder presentation concise, but distinguish a renderer
  // configuration from an exact current-frame graph/import observation.
  return graphics + " / " + decoder + " · configured";
}

std::string ProcessingEngine(const VideoPresentationInfo& presentation)
{
  const bool exact = HasExactRendererAuthority(presentation);
  const bool configuredOnly = HasConfiguredRendererWithoutFrameWitness(presentation);
  if (!exact && !configuredOnly)
    return {};

  const auto& id = *presentation.rendererCapabilities.selectedRendererId;
  if (id != "vulkan-native" && id != "standalone-libplacebo")
    return {};

  // Engine identity does not establish which processing operations ran.
  return exact ? "libplacebo" : "libplacebo · configured";
}

std::string Scaling(VideoScaleRelationship relationship)
{
  switch (relationship)
  {
    case VideoScaleRelationship::ONE_TO_ONE:
      return "1:1";
    case VideoScaleRelationship::UPSCALE:
      return "Upscale";
    case VideoScaleRelationship::DOWNSCALE:
      return "Downscale";
    case VideoScaleRelationship::MIXED:
      return "Mixed scaling";
    case VideoScaleRelationship::UNKNOWN:
      return {};
  }
  return {};
}

std::string PixelFormat(AVPixelFormat format)
{
  const char* name = av_get_pix_fmt_name(format);
  return name ? name : std::string{};
}

std::string ChromaSubsampling(const VideoSourceChromaSubsampling& subsampling)
{
  if (!subsampling.applicable)
    return {};

  if (subsampling.widthShift == 0 && subsampling.heightShift == 0)
    return "4:4:4";
  if (subsampling.widthShift == 1 && subsampling.heightShift == 0)
    return "4:2:2";
  if (subsampling.widthShift == 1 && subsampling.heightShift == 1)
    return "4:2:0";

  return {};
}

std::string Output(OutputSurfaceEncoding encoding)
{
  switch (encoding)
  {
    case OutputSurfaceEncoding::SDR:
      return "SDR";
    case OutputSurfaceEncoding::PQ:
      return "PQ";
    case OutputSurfaceEncoding::HLG:
      return "HLG";
  }
  return {};
}

std::string NormalOutput(OutputSurfaceEncoding encoding)
{
  switch (encoding)
  {
    case OutputSurfaceEncoding::SDR:
      return "SDR • BT.709";
    case OutputSurfaceEncoding::PQ:
      return "PQ • BT.2020";
    case OutputSurfaceEncoding::HLG:
      return "HLG • BT.2020";
  }
  return {};
}

std::string NativeOutputStorage(const VideoPresentationInfo& presentation)
{
  if (!presentation.realizedOutput || !presentation.realizedOutput->IsActive() ||
      !presentation.realizedOutput->encoding || !presentation.realizedOutput->nativeStorage)
    return {};
  switch (*presentation.realizedOutput->nativeStorage)
  {
    case VideoNativeOutputStorage::BGRA8_UNORM: return "BGRA8 UNORM";
    case VideoNativeOutputStorage::RGBA8_UNORM: return "RGBA8 UNORM";
    case VideoNativeOutputStorage::A2B10G10R10_UNORM: return "A2B10G10R10 UNORM";
    case VideoNativeOutputStorage::A2R10G10B10_UNORM: return "A2R10G10B10 UNORM";
    case VideoNativeOutputStorage::RGBA16_UNORM: return "RGBA16 UNORM";
    case VideoNativeOutputStorage::RGBA16_FLOAT:
      // The logical PQ output stored natively as absolute extended-linear BT.2020.
      return *presentation.realizedOutput->encoding == OutputSurfaceEncoding::PQ
                 ? "RGBA16 FP16 • linear"
                 : "RGBA16 FP16";
  }
  return {};
}

std::string RenderTargetFormat(VideoRenderTargetFormat format)
{
  switch (format)
  {
    case VideoRenderTargetFormat::RGBA8:
      return "RGBA8";
    case VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER:
      return "RGBA16F+";
    case VideoRenderTargetFormat::RGBA16_FLOAT:
      return {};
  }
  return {};
}

std::optional<OutputSurfaceEncoding> RealizedOutputEncoding(
    const VideoPresentationInfo& presentation)
{
  if (!presentation.realizedOutput || !presentation.realizedOutput->IsActive())
    return std::nullopt;

  return presentation.realizedOutput->encoding;
}

void Add(std::vector<PlayerInfoVideoRow>& rows,
         PlayerInfoVideoField field,
         std::string value,
         PlayerInfoVideoValueState state = PlayerInfoVideoValueState::VALUE)
{
  if (!value.empty() || state != PlayerInfoVideoValueState::VALUE)
    rows.push_back({field, state, std::move(value)});
}

void AddSection(std::vector<PlayerInfoVideoSectionModel>& sections,
                PlayerInfoVideoSection section,
                std::vector<PlayerInfoVideoRow> rows)
{
  if (!rows.empty())
    sections.push_back({section, std::move(rows)});
}
} // unnamed namespace

PlayerInfoVideoViewModel BuildPlayerInfoVideoViewModel(const PlayerInfoVideoSnapshot& snapshot)
{
  PlayerInfoVideoViewModel view;
  if (!snapshot.IsCurrent())
    return view;

  const auto& presentation = snapshot.Presentation();
  const auto& source = presentation.source;
  const auto& color = source.color;
  const auto& layout = color.layout;
  const auto sourceFormat = SourceFormat(color);
  const auto codec = KnownValue(source.coded.codec);
  const auto profile = KnownValue(source.coded.profile);

  Add(view.normalSource, PlayerInfoVideoField::FORMAT, sourceFormat);

  std::string metadata;
  if (color.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata())
    metadata = "RPU";
  if (color.staticMetadata.masteringDisplay || color.staticMetadata.contentLight)
    metadata += (metadata.empty() ? "" : " • ") + std::string{"HDR static metadata"};
  if (color.dynamicMetadata.hdr10Plus.HasUsableDynamicMetadata())
    metadata += (metadata.empty() ? "" : " • ") + std::string{"HDR10+"};
  Add(view.normalSource, PlayerInfoVideoField::METADATA, metadata);

  Add(view.normalSource, PlayerInfoVideoField::CODEC, NormalVideoCodec(codec, profile));
  const auto picture = Size(layout.visibleWidth, layout.visibleHeight);
  const auto frameRate = FrameRate(source.temporal);
  Add(view.normalSource, PlayerInfoVideoField::PICTURE,
      picture.empty()     ? frameRate
      : frameRate.empty() ? picture
                          : picture + " • " + frameRate);
  Add(view.normalSource, PlayerInfoVideoField::COLOUR,
      [&]()
      {
        std::string result = Primaries(color.encoding.primaries);
        const auto transfer = Transfer(color.encoding.transfer);
        if (!transfer.empty())
          result += (result.empty() ? "" : " • ") + transfer;
        return result;
      }());
  Add(view.normalSource, PlayerInfoVideoField::BIT_DEPTH,
      color.layout.sampleDepth != 0 ? std::to_string(color.layout.sampleDepth) + "-bit"
                                    : std::string{});

  // Only join exact-picture decoder provenance with this frame's configured
  // renderer lifetime. Imported surface representation is not a decoder ID.
  Add(view.normalOutput, PlayerInfoVideoField::VIDEO_PIPELINE, VideoPipeline(presentation));
  Add(view.normalOutput, PlayerInfoVideoField::PROCESSING, ProcessingEngine(presentation));

  const auto& policy = presentation.colorPolicy;
  const auto& processing = policy.processing;
  const auto& colorMap = processing.colorMap;
  const auto outputEncoding = RealizedOutputEncoding(presentation);

  const bool pqOutput =
      policy.desiredOutput.mode == VideoOutputMode::HDR_PQ &&
      policy.desiredOutput.encoding == OutputEncoding::PQ_BT2020 &&
      outputEncoding == OutputSurfaceEncoding::PQ;

  const bool sdrOutput =
      policy.desiredOutput.mode == VideoOutputMode::SDR &&
      policy.desiredOutput.encoding == OutputEncoding::SDR_BT709 &&
      outputEncoding == OutputSurfaceEncoding::SDR;

  const bool qualifiedProcessing =
      ((policy.disposition == PolicyDisposition::SUPPORTED &&
        policy.execution == ColorExecutionDisposition::QUALIFIED &&
        policy.safeFallbackExecution == SafeFallbackExecution::NONE) ||
       (policy.disposition == PolicyDisposition::SAFE_FALLBACK &&
        policy.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
        policy.safeFallbackExecution == SafeFallbackExecution::QUALIFIED_PROCESSING)) &&
      processing.path == ProcessingPath::COLOR_PROCESSOR &&
      !ProcessingEngine(presentation).empty();

  std::string toneMapping;

  // Report configured processing independently of the source HDR format.
  // Configuration does not establish measured shader execution.
  if (qualifiedProcessing && pqOutput &&
      colorMap.mode == VideoColorMapMode::DISPLAY_PEAK_ADAPTATION)
  {
    if (IsHdr(color.classification) &&
        processing.toneMap == ToneMapMode::NONE)
      toneMapping = "Spline";
    else if (processing.toneMap == ToneMapMode::HLG_TO_PQ)
      toneMapping = "Spline";
  }
  else if (qualifiedProcessing && sdrOutput &&
           colorMap.mode == VideoColorMapMode::EXPLICIT_TONE_MAP &&
           (processing.toneMap == ToneMapMode::HDR_TO_SDR ||
            processing.toneMap == ToneMapMode::HLG_TO_SDR) &&
           IsVideoToneMapParameterValid(colorMap.toneMapMethod,
                                       colorMap.toneMapParameter))
  {
    switch (colorMap.toneMapMethod)
    {
      case VideoToneMapMethod::REINHARD:
        toneMapping = "Reinhard";
        break;
      case VideoToneMapMethod::HABLE:
        toneMapping = "Hable";
        break;
      case VideoToneMapMethod::SPLINE:
        toneMapping = "Spline";
        break;
      case VideoToneMapMethod::BT2390:
        toneMapping = "BT.2390";
        break;
      default:
        break;
    }
  }

  const bool toneMappingNotRequired =
      processing.toneMap == ToneMapMode::NONE &&
      policy.disposition == PolicyDisposition::SUPPORTED &&
      policy.execution == ColorExecutionDisposition::DIRECT &&
      policy.reason != PolicyReason::COMPOSITOR_TONE_MAPPING &&
      ((color.classification == VideoSourceClassification::SDR &&
        policy.desiredOutput.mode == VideoOutputMode::SDR) ||
       (color.classification == VideoSourceClassification::HDR10 &&
        policy.desiredOutput.mode == VideoOutputMode::HDR_PQ) ||
       (color.classification == VideoSourceClassification::HLG &&
        policy.desiredOutput.mode == VideoOutputMode::HDR_HLG &&
        outputEncoding == OutputSurfaceEncoding::HLG));

  const bool systemManagedToneMapping =
      pqOutput &&
      policy.disposition == PolicyDisposition::SUPPORTED &&
      policy.execution == ColorExecutionDisposition::DIRECT &&
      policy.reason == PolicyReason::COMPOSITOR_TONE_MAPPING;

  if (!toneMapping.empty())
    Add(view.normalOutput, PlayerInfoVideoField::TONE_MAPPING, {},
        PlayerInfoVideoValueState::ACTIVE);
  else if (systemManagedToneMapping)
    Add(view.normalOutput, PlayerInfoVideoField::TONE_MAPPING, {},
        PlayerInfoVideoValueState::SYSTEM_MANAGED);
  else if (toneMappingNotRequired)
    Add(view.normalOutput, PlayerInfoVideoField::TONE_MAPPING, {},
        PlayerInfoVideoValueState::NOT_REQUIRED);

  Add(view.normalOutput, PlayerInfoVideoField::VIDEO_OUTPUT,
      outputEncoding ? NormalOutput(*outputEncoding) : std::string{});
  Add(view.normalOutput, PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE,
      NativeOutputStorage(presentation));
  Add(view.normalOutput, PlayerInfoVideoField::SCALING, Scaling(presentation.scale.relationship));

  std::vector<PlayerInfoVideoRow> sourceRows;
  Add(sourceRows, PlayerInfoVideoField::CONTAINER, KnownValue(source.coded.container));
  Add(sourceRows, PlayerInfoVideoField::CODEC, codec);
  Add(sourceRows, PlayerInfoVideoField::PROFILE, profile);
  Add(sourceRows, PlayerInfoVideoField::LEVEL, KnownValue(source.coded.level));
  Add(sourceRows, PlayerInfoVideoField::CODED_SIZE, Size(layout.codedWidth, layout.codedHeight));
  Add(sourceRows, PlayerInfoVideoField::DISPLAY_SIZE,
      Size(layout.visibleWidth, layout.visibleHeight));
  Add(sourceRows, PlayerInfoVideoField::FRAME_RATE, FrameRate(source.temporal));
  Add(sourceRows, PlayerInfoVideoField::SCAN, Scan(source.scan));
  Add(sourceRows, PlayerInfoVideoField::PIXEL_FORMAT, PixelFormat(layout.pixelFormat));
  Add(sourceRows, PlayerInfoVideoField::CHROMA_SUBSAMPLING,
      ChromaSubsampling(layout.pixelStructure.chromaSubsampling));
  Add(sourceRows, PlayerInfoVideoField::PRIMARIES, Primaries(color.encoding.primaries));
  Add(sourceRows, PlayerInfoVideoField::TRANSFER, Transfer(color.encoding.transfer));
  Add(sourceRows, PlayerInfoVideoField::MATRIX, Matrix(color.encoding.matrix));
  Add(sourceRows, PlayerInfoVideoField::RANGE, Range(color.encoding.range));
  if (color.encoding.chromaLocation != AVCHROMA_LOC_UNSPECIFIED &&
      color.encodingProvenance.chromaLocation != VideoColorFactOrigin::UNRESOLVED)
  {
    Add(sourceRows, PlayerInfoVideoField::CHROMA_LOCATION,
        ChromaLocation(color.encoding.chromaLocation));
  }
  AddSection(view.technical, PlayerInfoVideoSection::SOURCE, std::move(sourceRows));

  if (IsHdr(color.classification))
  {
    std::vector<PlayerInfoVideoRow> hdrRows;
    Add(hdrRows, PlayerInfoVideoField::FORMAT, sourceFormat);
    if (color.dolbyVision)
    {
      // Summarize only component facts known for this Dolby Vision source.
      // FEL/MEL identifies the EL type, not verified output processing.
      std::string structure;
      if (color.dolbyVision->baseLayerPresent)
        structure = "BL";
      if (color.dolbyVision->enhancementLayerPresent)
      {
        std::string enhancement = "EL";
        if (color.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED)
          enhancement += " (FEL)";
        else if (color.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::NONE)
          enhancement += " (MEL)";
        structure += (structure.empty() ? "" : " + ") + enhancement;
      }
      if (color.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata())
        structure += (structure.empty() ? "" : " + ") + std::string{"RPU"};
      Add(hdrRows, PlayerInfoVideoField::STRUCTURE, structure);

      Add(hdrRows, PlayerInfoVideoField::HDR_PROFILE,
          "P" + std::to_string(color.dolbyVision->profile));
      if (color.dolbyVision->level != 0)
        Add(hdrRows, PlayerInfoVideoField::HDR_LEVEL, std::to_string(color.dolbyVision->level));
      if (color.dolbyVision->versionMajor != 0 || color.dolbyVision->versionMinor != 0)
      {
        Add(hdrRows, PlayerInfoVideoField::DV_VERSION,
            std::to_string(color.dolbyVision->versionMajor) + "." +
                std::to_string(color.dolbyVision->versionMinor));
      }
      if (color.dolbyVision->baseLayerPresent)
        Add(hdrRows, PlayerInfoVideoField::BASE_LAYER, {}, PlayerInfoVideoValueState::PRESENT);
      if (color.dolbyVision->enhancementLayerPresent)
      {
        const auto requirement = color.dolbyVision->residualRequirement;
        Add(hdrRows, PlayerInfoVideoField::ENHANCEMENT_LAYER,
            requirement == DolbyVisionResidualRequirement::REQUIRED ? "FEL"
            : requirement == DolbyVisionResidualRequirement::NONE   ? "MEL"
                                                                    : std::string{},
            requirement == DolbyVisionResidualRequirement::REQUIRED ||
                    requirement == DolbyVisionResidualRequirement::NONE
                ? PlayerInfoVideoValueState::VALUE
                : PlayerInfoVideoValueState::PRESENT);
      }
      if (color.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata())
        Add(hdrRows, PlayerInfoVideoField::RPU, {}, PlayerInfoVideoValueState::PRESENT);
      if (color.dolbyVision->baseLayerPresent)
      {
        Add(hdrRows, PlayerInfoVideoField::BL_COMPATIBILITY_ID,
            std::to_string(color.dolbyVision->compatibilityId));
      }
    }
    AddSection(view.technical, PlayerInfoVideoSection::HDR, std::move(hdrRows));
  }

  std::vector<PlayerInfoVideoRow> staticHdrRows;
  if (color.staticMetadata.masteringDisplay)
  {
    const auto& mastering = *color.staticMetadata.masteringDisplay;
    Add(staticHdrRows, PlayerInfoVideoField::MASTERING_DISPLAY, {},
        PlayerInfoVideoValueState::PRESENT);
    if (mastering.primaries)
    {
      const auto whitePointX = Rational(mastering.primaries->whitePoint.x);
      const auto whitePointY = Rational(mastering.primaries->whitePoint.y);
      if (!whitePointX.empty() && !whitePointY.empty())
        Add(staticHdrRows, PlayerInfoVideoField::WHITE_POINT, whitePointX + "," + whitePointY);
    }
    if (mastering.luminance)
    {
      Add(staticHdrRows, PlayerInfoVideoField::MASTERING_MAXIMUM,
          Rational(mastering.luminance->maximum));
      Add(staticHdrRows, PlayerInfoVideoField::MASTERING_MINIMUM,
          Rational(mastering.luminance->minimum));
    }
  }
  if (color.staticMetadata.contentLight)
  {
    const auto& light = *color.staticMetadata.contentLight;
    if (light.maxCll != 0)
      Add(staticHdrRows, PlayerInfoVideoField::MAX_CLL, std::to_string(light.maxCll));
    if (light.maxFall != 0)
      Add(staticHdrRows, PlayerInfoVideoField::MAX_FALL, std::to_string(light.maxFall));
  }
  AddSection(view.technical, PlayerInfoVideoSection::STATIC_HDR_METADATA, std::move(staticHdrRows));

  if (presentation.importedRepresentation &&
      presentation.importedRepresentation->representation.IsStructurallyValid())
  {
    const auto& imported = presentation.importedRepresentation->representation;
    std::vector<PlayerInfoVideoRow> decodeRows;
    Add(decodeRows, PlayerInfoVideoField::DECODED_SIZE,
        Size(imported.decodedWidth, imported.decodedHeight));
    if (imported.sampleDepth != 0 && imported.storageDepth != 0)
      Add(decodeRows, PlayerInfoVideoField::SURFACE_DEPTH,
          std::to_string(imported.sampleDepth) + "-bit / " + std::to_string(imported.storageDepth) +
              "-bit storage");
    Add(decodeRows, PlayerInfoVideoField::IMPORT, ImportKind(imported.kind));
    AddSection(view.technical, PlayerInfoVideoSection::DECODE, std::move(decodeRows));
  }

  std::vector<PlayerInfoVideoRow> processingRows;

  if (!toneMapping.empty())
  {
    Add(processingRows, PlayerInfoVideoField::TONE_MAPPING,
        toneMapping + " · configured");

    const std::string route =
        processing.toneMap == ToneMapMode::HLG_TO_PQ ? "HLG to PQ"
        : processing.toneMap == ToneMapMode::HLG_TO_SDR ? "HLG to SDR"
        : sdrOutput ? "HDR to SDR"
                    : "HDR to HDR";

    Add(processingRows, PlayerInfoVideoField::TONE_MAPPING_ROUTE, route);
  }
  else if (systemManagedToneMapping)
  {
    Add(processingRows, PlayerInfoVideoField::TONE_MAPPING,
        "Compositor · requested");
    Add(processingRows, PlayerInfoVideoField::TONE_MAPPING_ROUTE,
        "HDR to SDR");
  }
  else if (toneMappingNotRequired)
  {
    Add(processingRows, PlayerInfoVideoField::TONE_MAPPING, {},
        PlayerInfoVideoValueState::NOT_REQUIRED);
  }

  Add(processingRows, PlayerInfoVideoField::RENDERER,
      presentation.rendererCapabilities.activeRenderMethod
          ? Renderer(*presentation.rendererCapabilities.activeRenderMethod)
          : std::string{});
  if (presentation.rendererExecution && presentation.rendererExecution->processingTarget)
  {
    Add(processingRows, PlayerInfoVideoField::RENDER_TARGET,
        RenderTargetFormat(*presentation.rendererExecution->processingTarget));
  }
  // Source RPU presence is shown under HDR. This is the last qualified
  // compositor-presented frame in the active playback timeline, not scheduler-current.
  if (presentation.source.color.dolbyVision)
  {
    const auto attached = presentation.realizedOutput
                              ? ExactPresentedRpuInputForMediaInfo(*presentation.realizedOutput,
                                                                    presentation.identity,
                                                                    presentation.workTicket)
                              : std::nullopt;
    Add(processingRows, PlayerInfoVideoField::RPU_PROCESSING,
        !attached ? "Unknown" : *attached ? "Verified" : "Not applied");
  }
  Add(processingRows, PlayerInfoVideoField::SCALING, Scaling(presentation.scale.relationship));
  AddSection(view.technical, PlayerInfoVideoSection::VIDEO_PROCESSING, std::move(processingRows));

  std::vector<PlayerInfoVideoRow> presentationRows;
  if (outputEncoding)
  {
    switch (*outputEncoding)
    {
      case OutputSurfaceEncoding::PQ:
        Add(presentationRows, PlayerInfoVideoField::TARGET_TRANSFER, "PQ");
        break;
      case OutputSurfaceEncoding::HLG:
        Add(presentationRows, PlayerInfoVideoField::TARGET_TRANSFER, "HLG");
        break;
      case OutputSurfaceEncoding::SDR:
        break;
    }
  }
  Add(presentationRows, PlayerInfoVideoField::VIDEO_OUTPUT,
      outputEncoding ? Output(*outputEncoding) : std::string{});
  Add(presentationRows, PlayerInfoVideoField::NATIVE_OUTPUT_STORAGE,
      NativeOutputStorage(presentation));
  AddSection(view.technical, PlayerInfoVideoSection::PRESENTATION, std::move(presentationRows));

  return view;
}
