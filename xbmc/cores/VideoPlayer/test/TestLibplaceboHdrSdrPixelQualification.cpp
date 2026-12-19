/*
 * Copyright (C) 2026 Team Kodi
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Offline Q3 qualification. This test uses a real libplacebo Vulkan GPU
 * (Mesa lavapipe is suitable), Kodi's production source/target/parameter
 * builders and render executor, and an isolated host-readable target.
 */

#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoColorState.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderParamsBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboTargetFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.h"
#include "rendering/vulkan/VulkanCommandPool.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanCompositionTargetPool.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanGuiWorkingTargetContract.h"
#include "rendering/vulkan/VulkanOutputTargetPool.h"
#include "rendering/vulkan/VulkanRuntimeSdrOutputDescriptor.h"
#include "rendering/vulkan/VulkanSdrOutputExecutor.h"
#include "rendering/vulkan/VulkanSdrOutputPipeline.h"

#include <array>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <libplacebo/gpu.h>
#include <libplacebo/shaders/colorspace.h>
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>
#include <libplacebo/utils/upload.h>
#include <libplacebo/vulkan.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
constexpr uint32_t WIDTH = 64;
constexpr uint32_t HEIGHT = 32;
constexpr uint32_t PATCH = 8;
constexpr float SDR_WHITE_NITS = 203.0F;
constexpr double PIXEL_ABS_TOLERANCE = 0.001; // 0.203 nits in the linear SDR target
struct Patch
{
  const char* name;
  std::array<float, 3> nits;
};

const std::array<Patch, 32> PATCHES{{
    {"black", {0.0F, 0.0F, 0.0F}},
    {"near_black_001", {0.01F, 0.01F, 0.01F}},
    {"near_black_01", {0.1F, 0.1F, 0.1F}},
    {"shadow_1", {1.0F, 1.0F, 1.0F}},
    {"shadow_5", {5.0F, 5.0F, 5.0F}},
    {"midtone_18", {18.0F, 18.0F, 18.0F}},
    {"midtone_50", {50.0F, 50.0F, 50.0F}},
    {"reference_white_203", {203.0F, 203.0F, 203.0F}},
    {"highlight_400", {400.0F, 400.0F, 400.0F}},
    {"highlight_600", {600.0F, 600.0F, 600.0F}},
    {"highlight_800", {800.0F, 800.0F, 800.0F}},
    {"mastering_900", {900.0F, 900.0F, 900.0F}},
    {"mastering_950", {950.0F, 950.0F, 950.0F}},
    {"mastering_1000", {1000.0F, 1000.0F, 1000.0F}},
    {"low_mid_100", {100.0F, 100.0F, 100.0F}},
    {"high_mid_300", {300.0F, 300.0F, 300.0F}},
    {"bt2020_red", {800.0F, 10.0F, 10.0F}},
    {"bt2020_green", {10.0F, 800.0F, 10.0F}},
    {"bt2020_blue", {10.0F, 10.0F, 800.0F}},
    {"bt2020_cyan", {100.0F, 700.0F, 700.0F}},
    {"bt2020_magenta", {700.0F, 100.0F, 700.0F}},
    {"bt2020_yellow", {700.0F, 700.0F, 100.0F}},
    {"skin_like", {350.0F, 160.0F, 90.0F}},
    {"warm_skin_shadow", {80.0F, 35.0F, 20.0F}},
    {"neutral_400", {400.0F, 400.0F, 400.0F}},
    {"neutral_500", {500.0F, 500.0F, 500.0F}},
    {"neutral_700", {700.0F, 700.0F, 700.0F}},
    {"neutral_850", {850.0F, 850.0F, 850.0F}},
    {"red_highlight", {950.0F, 90.0F, 30.0F}},
    {"green_highlight", {90.0F, 950.0F, 80.0F}},
    {"blue_highlight", {60.0F, 100.0F, 950.0F}},
    {"pastel_skin", {220.0F, 140.0F, 105.0F}},
}};

float EncodePq(float nits)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 32.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 128.0;
  constexpr double c3 = 2392.0 / 128.0;
  const double l = std::clamp(static_cast<double>(nits) / 10000.0, 0.0, 1.0);
  const double lm = std::pow(l, m1);
  return static_cast<float>(std::pow((c1 + c2 * lm) / (1.0 + c3 * lm), m2));
}

struct Yuv10
{
  uint16_t y{};
  uint16_t cb{};
  uint16_t cr{};
};

Yuv10 EncodeBt2020Limited(const std::array<float, 3>& rgbNits)
{
  const double r = EncodePq(rgbNits[0]);
  const double g = EncodePq(rgbNits[1]);
  const double b = EncodePq(rgbNits[2]);
  constexpr double kr = 0.2627;
  constexpr double kb = 0.0593;
  constexpr double kg = 1.0 - kr - kb;
  const double y = kr * r + kg * g + kb * b;
  const double cb = (b - y) / (2.0 * (1.0 - kb));
  const double cr = (r - y) / (2.0 * (1.0 - kr));
  const auto quantize = [](double value, double offset, double span)
  { return static_cast<uint16_t>(std::clamp(std::lround(offset + span * value), 0L, 1023L)); };
  return {quantize(y, 64.0, 876.0), quantize(cb, 512.0, 896.0),
          quantize(cr, 512.0, 896.0)};
}

VideoColorRenderRequest MakeRequest()
{
  VideoColorRenderRequest request;
  request.identity = {1, 1, 1};
  request.handle = {0, 1};
  request.rendererGeneration = 1;
  request.rendererExecutionGeneration = 1;
  request.displayGeneration = 1;
  request.settingsGeneration = 1;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.source.classification = VideoSourceClassification::HDR10;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.encodingProvenance = {VideoColorFactOrigin::STREAM,
                                       VideoColorFactOrigin::STREAM,
                                       VideoColorFactOrigin::STREAM,
                                       VideoColorFactOrigin::STREAM,
                                       VideoColorFactOrigin::STREAM};
  auto& layout = request.source.layout;
  layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = WIDTH;
  layout.decodedHeight = HEIGHT;
  layout.visibleWidth = WIDTH;
  layout.visibleHeight = HEIGHT;
  layout.codedWidth = WIDTH;
  layout.codedHeight = HEIGHT;
  layout.pixelFormat = AV_PIX_FMT_P010LE;
  layout.planeCount = 2;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  if (const auto structure = DescribeVideoSourcePixelStructure(AV_PIX_FMT_P010LE))
    layout.pixelStructure = *structure;

  VideoMasteringDisplayMetadata mastering;
  mastering.primaries = VideoMasteringDisplayPrimaries{
      {{708, 1000}, {292, 1000}}, {{170, 1000}, {797, 1000}},
      {{131, 1000}, {46, 1000}}, {{3127, 10000}, {329, 1000}}};
  mastering.luminance = VideoMasteringDisplayLuminance{{5, 1000}, {1000, 1}};
  request.source.staticMetadata.masteringDisplay = mastering;
  request.source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};

  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::NONE;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  request.processing.colorMap.toneMapParameter = VIDEO_REINHARD_CONTRAST_DEFAULT;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;

  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = SDR_WHITE_NITS;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = request.displayGeneration;
  environment.settingsGeneration = request.settingsGeneration;
  request.outputEnvironment = environment;

  request.importedLayout.importedTextureCount = 2;
  request.importedLayout.libplaceboPlaneCount = 2;
  request.importedLayout.packing = layout.packing;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {2, 1, 1};
  return request;
}

struct OfflineBackend final : ILibplaceboBackend
{
  pl_log log{};
  pl_vulkan vulkan{};
  GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                             GraphicsPhysicalDeviceIdentity{77}, 1};
  LibplaceboExecutionDomain domain{LibplaceboExecutionDomainKind::CONTEXT_AFFINE, 1};

  OfflineBackend(pl_log log_, pl_vulkan vulkan_) : log(log_), vulkan(vulkan_) {}

  LibplaceboBackendSnapshot Snapshot() const override
  {
    return {log, vulkan ? vulkan->gpu : nullptr, context, {}, vulkan != nullptr, domain};
  }

  LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& wantedContext,
      const LibplaceboExecutionDomain& wantedDomain) const override
  {
    if (wantedContext != context || wantedDomain != domain)
      return {context, domain, LibplaceboExecutionLeaseStatus::STALE_CONTEXT};
    return {context, domain, LibplaceboExecutionLeaseStatus::ACCEPTED};
  }

  void Shutdown() override {}
};

class SynchronousReadbackCompletion final : public IRendererCompletionProvider
{
public:
  explicit SynchronousReadbackCompletion(pl_gpu gpu) : m_gpu(gpu) {}

  RendererCompletionReservationResult Reserve(const RendererCompletionKey& key,
                                               const GraphicsExecutionContextIdentity& context,
                                               const LibplaceboExecutionDomain& domain) override
  {
    if (!key.IsValid() || !context.IsValid() || !domain.IsValid())
      return {RendererCompletionProviderStatus::INVALID_RESERVATION, {}};
    RendererCompletionReservation reservation{key, context, domain, ++m_generation};
    m_records.emplace(reservation.reservationGeneration, Record{reservation, false});
    return {RendererCompletionProviderStatus::SUCCESS, reservation};
  }

  RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) override
  {
    const auto found = m_records.find(reservation.reservationGeneration);
    if (found == m_records.end() || found->second.reservation != reservation || found->second.issued)
      return RendererCompletionProviderStatus::INVALID_STATE;
    m_records.erase(found);
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) override
  {
    const auto found = m_records.find(reservation.reservationGeneration);
    if (found == m_records.end() || found->second.reservation != reservation || found->second.issued)
      return RendererCompletionProviderStatus::INVALID_STATE;
    pl_gpu_finish(m_gpu); // bounded offline qualification wait, never production scheduling
    found->second.issued = true;
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                   const LibplaceboExecutionDomain& domain) override
  {
    RendererCompletionPollBatch batch;
    for (const auto& [generation, record] : m_records)
    {
      (void)generation;
      if (record.reservation.executionContext != context || record.reservation.executionDomain != domain)
      {
        batch.status = RendererCompletionProviderStatus::STALE_CONTEXT;
        return batch;
      }
      if (record.issued)
        batch.results.push_back(
            {record.reservation, RendererCompletionPollDisposition::COMPLETE});
    }
    return batch;
  }

  RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) override
  {
    const auto found = m_records.find(reservation.reservationGeneration);
    if (found == m_records.end() || found->second.reservation != reservation || !found->second.issued)
      return RendererCompletionProviderStatus::INVALID_STATE;
    m_records.erase(found);
    return RendererCompletionProviderStatus::SUCCESS;
  }

  RendererCompletionRegistrySnapshot Snapshot() const override
  {
    return {32, static_cast<uint32_t>(m_records.size()),
            static_cast<uint32_t>(std::count_if(m_records.begin(), m_records.end(),
                                                [](const auto& item) { return item.second.issued; })),
            0};
  }

private:
  struct Record
  {
    RendererCompletionReservation reservation;
    bool issued{};
  };
  pl_gpu m_gpu{};
  uint64_t m_generation{};
  std::map<uint64_t, Record> m_records;
};

class QualificationImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override { return LibplaceboFrameImporterKind::SOFTWARE; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::ACCEPTED;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot& backend) override
  {
    for (auto& plane : imported.planes)
      if (plane.texture)
        pl_tex_destroy(backend.gpu, &plane.texture);
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }
};

// The OpenGL target provider admits only FP16 RGBA targets, so the request names that format
// and the readback hook keeps the provider's own format query. Pixels are compared at the
// precision production actually renders.
constexpr auto kTargetFormat = LibplaceboRenderTargetFormat::FLOAT_RGBA_16;

pl_fmt FindReadbackFormat(pl_gpu gpu, pl_fmt_type type, int components, int minDepth,
                          int hostBits, pl_fmt_caps caps)
{
  return pl_find_fmt(gpu, type, components, minDepth, hostBits, caps);
}

float HalfToFloat(uint16_t half)
{
  const uint32_t sign = static_cast<uint32_t>(half & 0x8000U) << 16U;
  const uint32_t exponent = (half >> 10U) & 0x1fU;
  uint32_t mantissa = half & 0x3ffU;
  uint32_t bits{};
  if (exponent == 0)
  {
    if (mantissa == 0)
      bits = sign;
    else
    {
      int shift = 0;
      while ((mantissa & 0x400U) == 0)
      {
        mantissa <<= 1U;
        ++shift;
      }
      mantissa &= 0x3ffU;
      bits = sign | (static_cast<uint32_t>(113 - shift) << 23U) | (mantissa << 13U);
    }
  }
  else if (exponent == 0x1fU)
    bits = sign | 0x7f800000U | (mantissa << 13U);
  else
    bits = sign | ((exponent + 112U) << 23U) | (mantissa << 13U);
  return std::bit_cast<float>(bits);
}

pl_tex CreateHostReadableTexture(pl_gpu gpu, const pl_tex_params* requested)
{
  pl_tex_params params = *requested;
  params.host_readable = true;
  return pl_tex_create(gpu, &params);
}

void DestroyTexture(pl_gpu gpu, pl_tex* texture)
{
  pl_tex_destroy(gpu, texture);
}

struct TargetOwner
{
  std::unique_ptr<LibplaceboRenderTargetResource> resource;
};

std::vector<float> ReadTarget(LibplaceboRenderTargetResource& target, pl_gpu gpu)
{
  auto borrow = target.Borrow();
  if (!borrow)
    return {};
  pl_tex texture = borrow->View().texture;
  const auto& params = texture->params;
  if (!params.host_readable || params.format->num_components != 4 ||
      params.format->type != PL_FMT_FLOAT || params.format->component_depth[0] != 16)
    return {};
  std::vector<uint16_t> halfPixels(static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
  pl_tex_transfer_params transfer{};
  transfer.tex = texture;
  transfer.rc = {0, 0, 0, static_cast<int>(WIDTH), static_cast<int>(HEIGHT), 1};
  transfer.row_pitch = static_cast<std::size_t>(WIDTH) * 4 * sizeof(uint16_t);
  transfer.ptr = halfPixels.data();
  if (!pl_tex_download(gpu, &transfer))
    return {};
  std::vector<float> pixels(halfPixels.size());
  std::transform(halfPixels.begin(), halfPixels.end(), pixels.begin(), HalfToFloat);
  return pixels;
}

struct PixelMetrics
{
  double mae{};
  double rms{};
  double maximum{};
  double aboveTolerancePercent{};
  uint64_t outOfRangeComponents{};
  uint64_t pixelsWithOutOfRangeRgb{};
  uint64_t nonFiniteComponents{};
  std::array<double, 4> channelMae{};
};

PixelMetrics Compare(const std::vector<float>& left, const std::vector<float>& right)
{
  PixelMetrics result;
  if (left.size() != right.size() || left.empty())
  {
    result.maximum = std::numeric_limits<double>::infinity();
    return result;
  }
  double sum{};
  double squares{};
  uint64_t above{};
  std::array<double, 4> channelSums{};
  for (std::size_t i = 0; i < left.size(); ++i)
  {
    const float a = left[i];
    const float b = right[i];
    if (!std::isfinite(a) || !std::isfinite(b))
    {
      ++result.nonFiniteComponents;
      continue;
    }
    if (i % 4 == 0)
    {
      bool anyOutOfRange = false;
      for (std::size_t channel = 0; channel < 3; ++channel)
        anyOutOfRange = anyOutOfRange || left[i + channel] < 0.0F || left[i + channel] > 1.0F;
      if (anyOutOfRange)
        ++result.pixelsWithOutOfRangeRgb;
    }
    if (i % 4 != 3 && (a < 0.0F || a > 1.0F))
      ++result.outOfRangeComponents;
    const double difference = std::abs(static_cast<double>(a) - static_cast<double>(b));
    sum += difference;
    squares += difference * difference;
    result.maximum = std::max(result.maximum, difference);
    if (difference > PIXEL_ABS_TOLERANCE)
      ++above;
    channelSums[i % 4] += difference;
  }
  const auto count = left.size();
  result.mae = sum / count;
  result.rms = std::sqrt(squares / count);
  result.aboveTolerancePercent = 100.0 * above / count;
  for (std::size_t c = 0; c < result.channelMae.size(); ++c)
    result.channelMae[c] = channelSums[c] / (count / 4);
  return result;
}

struct SourceFixture
{
  VideoColorRenderRequest request{MakeRequest()};
  PresentationResourceSet resources{PresentationResourceSet::SinglePrimary(request.identity,
                                                                              request.handle)};
  CLibplaceboRendererSlots slots{1};
  QualificationImporter importer;
  RendererSlotHandle slot;
  std::vector<uint16_t> y = std::vector<uint16_t>(static_cast<std::size_t>(WIDTH) * HEIGHT);
  std::vector<uint16_t> uv =
      std::vector<uint16_t>(static_cast<std::size_t>(WIDTH / 2) * (HEIGHT / 2) * 2);

  bool Initialize(const LibplaceboBackendSnapshot& backend,
                  std::optional<float> solidNeutralNits = std::nullopt)
  {
    for (uint32_t row = 0; row < HEIGHT; ++row)
    {
      for (uint32_t col = 0; col < WIDTH; ++col)
      {
        const Patch& patch = PATCHES[(row / PATCH) * 8 + col / PATCH];
        const std::array<float, 3> nits = solidNeutralNits
                                              ? std::array<float, 3>{*solidNeutralNits,
                                                                     *solidNeutralNits,
                                                                     *solidNeutralNits}
                                              : patch.nits;
        y[row * WIDTH + col] = EncodeBt2020Limited(nits).y << 6;
      }
    }
    for (uint32_t row = 0; row < HEIGHT / 2; ++row)
    {
      for (uint32_t col = 0; col < WIDTH / 2; ++col)
      {
        const Patch& patch = PATCHES[(row / (PATCH / 2)) * 8 + col / (PATCH / 2)];
        const std::array<float, 3> nits = solidNeutralNits
                                              ? std::array<float, 3>{*solidNeutralNits,
                                                                     *solidNeutralNits,
                                                                     *solidNeutralNits}
                                              : patch.nits;
        const auto value = EncodeBt2020Limited(nits);
        const std::size_t index = (row * (WIDTH / 2) + col) * 2;
        uv[index] = value.cb << 6;
        uv[index + 1] = value.cr << 6;
      }
    }

    std::array<pl_plane_data, 4> planeData{};
    pl_bit_encoding bitEncoding{};
    if (pl_plane_data_from_pixfmt(planeData.data(), &bitEncoding, AV_PIX_FMT_P010LE) != 2 ||
        bitEncoding.sample_depth != 16 || bitEncoding.color_depth != 10 ||
        bitEncoding.bit_shift != 6)
      return false;
    planeData[0].width = WIDTH;
    planeData[0].height = HEIGHT;
    planeData[0].pixels = y.data();
    planeData[0].row_stride = WIDTH * sizeof(uint16_t);
    planeData[1].width = WIDTH / 2;
    planeData[1].height = HEIGHT / 2;
    planeData[1].pixels = uv.data();
    planeData[1].row_stride = WIDTH * sizeof(uint16_t);

    std::vector<LibplaceboImportedImageDescriptor> images{{0, WIDTH, HEIGHT},
                                                          {1, WIDTH / 2, HEIGHT / 2}};
    LibplaceboImportedResourceLayout importedLayout;
    importedLayout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
    importedLayout.decodedWidth = WIDTH;
    importedLayout.decodedHeight = HEIGHT;
    importedLayout.sampleDepth = 10;
    importedLayout.storageDepth = 16;
    importedLayout.bitShift = 6;
    std::vector<LibplaceboImportedPlane> importedPlanes;
    std::array<pl_tex, 2> textures{};
    for (uint32_t index = 0; index < 2; ++index)
    {
      pl_plane plane{};
      if (!pl_upload_plane(backend.gpu, &plane, &textures[index], &planeData[index]))
      {
        for (auto& texture : textures)
          if (texture)
            pl_tex_destroy(backend.gpu, &texture);
        return false;
      }
      plane.shift_x = 0.0F;
      plane.shift_y = 0.0F;
      plane.flipped = false;
      LibplaceboImportedImageDescriptor descriptor = images[index];
      std::array<int, 4> mapping{PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE,
                                 PL_CHANNEL_NONE};
      for (int component = 0; component < plane.components; ++component)
        mapping[component] = plane.component_mapping[component];
      importedLayout.planes.push_back({index, descriptor.width, descriptor.height,
                                       static_cast<uint8_t>(plane.components), mapping});
      importedPlanes.emplace_back(descriptor, plane, textures[index]);
    }

    auto reserved = slots.ReserveCurrentExecution(resources, backend.executionContext);
    if (!reserved.IsAccepted())
      return false;
    slot = reserved.handle;
    LibplaceboImportedResourceBundle bundle{
        resources.primary, backend.executionContext, LibplaceboFrameImporterKind::SOFTWARE,
        std::move(images), LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
        std::move(importedLayout)};
    bundle.planes = std::move(importedPlanes);
    if (slots.AttachImportedResource(slot, resources.primary, backend.executionContext, bundle,
                                     importer, backend) != RendererSlotImportStatus::ACCEPTED)
      return false;
    return true;
  }

  bool Retire(const LibplaceboBackendSnapshot& backend)
  {
    const auto retired = slots.Retire(slot, backend.executionContext);
    if (retired != RendererSlotTransitionStatus::ACCEPTED)
      return false;
    return slots.RetireImportedResource(slot, resources.primary, backend, importer) ==
           RendererSlotTransitionStatus::ACCEPTED;
  }
};

void WriteRaw(const std::filesystem::path& path, const std::vector<float>& pixels)
{
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(pixels.data()),
            static_cast<std::streamsize>(pixels.size() * sizeof(float)));
}

template<typename T>
void WriteRaw(const std::filesystem::path& path, const std::vector<T>& values)
{
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(values.data()),
            static_cast<std::streamsize>(values.size() * sizeof(T)));
}

} // namespace

TEST(LibplaceboHdrSdrPixelQualification,
     ProductionVulkanExecutorMatchesIndependentlyConfiguredLibplaceboReference)
{
  const char* outputDirectory = std::getenv("KODI_Q3_OUTPUT_DIR");
  if (outputDirectory == nullptr || *outputDirectory == '\0')
    GTEST_SKIP() << "Set KODI_Q3_OUTPUT_DIR to capture Q3 output pixels and CSV evidence";

  const std::filesystem::path outDir(outputDirectory);
  std::filesystem::create_directories(outDir);
  pl_log log = pl_log_create(PL_API_VER, nullptr);
  ASSERT_NE(log, nullptr);
  auto vkParams = pl_vulkan_default_params;
  vkParams.allow_software = true;
  vkParams.async_transfer = false;
  vkParams.async_compute = false;
  pl_vulkan vulkan = pl_vulkan_create(log, &vkParams);
  if (vulkan == nullptr)
  {
    pl_log_destroy(&log);
    GTEST_SKIP() << "No Vulkan libplacebo device; run with Mesa lavapipe VK_ICD_FILENAMES";
  }

  struct VulkanLifetime
  {
    pl_log& log;
    pl_vulkan& vk;
    ~VulkanLifetime()
    {
      if (vk)
        pl_vulkan_destroy(&vk);
      if (log)
        pl_log_destroy(&log);
    }
  } vulkanLifetime{log, vulkan};
  OfflineBackend backendOwner{log, vulkan};
  const auto backend = backendOwner.Snapshot();
  const auto request = MakeRequest();
  ASSERT_TRUE(request.IsGenerationQualified());
  ASSERT_TRUE(request.source.IsStructurallyValid());

  SourceFixture source;
  ASSERT_TRUE(source.Initialize(backend));
  auto sourceBorrow = source.slots.AcquireImportedResourceBorrow(
      source.slot, request.identity, source.resources.primary, backend.executionContext);
  ASSERT_TRUE(sourceBorrow.IsAccepted());
  auto sourceBuild = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*sourceBorrow.borrow), &request});
  ASSERT_TRUE(sourceBuild.IsSuccess()) << sourceBuild.rejectionPredicate;
  ASSERT_TRUE(sourceBuild.prepared.has_value());
  const pl_frame& sourceFrame = sourceBuild.prepared->Frames().front().Frame();
  EXPECT_EQ(sourceFrame.repr.sys, PL_COLOR_SYSTEM_BT_2020_NC);
  EXPECT_EQ(sourceFrame.repr.levels, PL_COLOR_LEVELS_LIMITED);
  EXPECT_EQ(sourceFrame.repr.bits.sample_depth, 16);
  EXPECT_EQ(sourceFrame.repr.bits.color_depth, 10);
  EXPECT_EQ(sourceFrame.repr.bits.bit_shift, 6);
  EXPECT_EQ(sourceFrame.color.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(sourceFrame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_FLOAT_EQ(sourceFrame.color.hdr.max_luma, 1000.0F);
  EXPECT_FLOAT_EQ(sourceFrame.color.hdr.max_cll, 1000.0F);
  EXPECT_FLOAT_EQ(sourceFrame.color.hdr.max_fall, 400.0F);

  COpenGLLibplaceboRenderTargetProvider targetProvider{
      {FindReadbackFormat, CreateHostReadableTexture, DestroyTexture}};
  const auto& context = backend.executionContext;
  auto output1Result = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  auto output2Result = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  auto referenceResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  auto kodiParamsResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  auto decodeOnlyResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  auto reinhardControlResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
  ASSERT_EQ(output1Result.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(output2Result.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(referenceResult.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(kodiParamsResult.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(decodeOnlyResult.status, LibplaceboRenderTargetStatus::SUCCESS);
  ASSERT_EQ(reinhardControlResult.status, LibplaceboRenderTargetStatus::SUCCESS);
  auto output1 = std::move(output1Result.target);
  auto output2 = std::move(output2Result.target);
  auto reference = std::move(referenceResult.target);
  auto kodiParamsTarget = std::move(kodiParamsResult.target);
  auto decodeOnlyTarget = std::move(decodeOnlyResult.target);
  auto reinhardControlTarget = std::move(reinhardControlResult.target);

  CLibplaceboTargetFrameBuilder targetBuilder;
  auto checkBorrow = output1->Borrow();
  ASSERT_TRUE(checkBorrow.has_value());
  auto checkTarget = targetBuilder.Build(std::move(*checkBorrow), request);
  ASSERT_TRUE(checkTarget.IsSuccess());
  ASSERT_EQ(checkTarget.prepared->Frame().color.transfer, PL_COLOR_TRC_LINEAR);
  ASSERT_EQ(checkTarget.prepared->Frame().color.primaries, PL_COLOR_PRIM_BT_709);
  ASSERT_FLOAT_EQ(checkTarget.prepared->Frame().color.hdr.max_luma, PL_COLOR_SDR_WHITE);
  ASSERT_FLOAT_EQ(checkTarget.prepared->Frame().color.hdr.min_luma,
                  PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST);
  checkTarget.prepared.reset();

  auto paramsResult = CLibplaceboRenderParamsBuilder{}.Build(
      request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME});
  ASSERT_TRUE(paramsResult.IsSuccess());
  ASSERT_NE(paramsResult.prepared->Params().color_map_params, nullptr);
  const auto* kodiMap = paramsResult.prepared->Params().color_map_params;
  EXPECT_EQ(kodiMap->tone_mapping_function, &pl_tone_map_reinhard);
  EXPECT_FLOAT_EQ(kodiMap->tone_constants.reinhard_contrast,
                  static_cast<float>(VIDEO_REINHARD_CONTRAST_DEFAULT));
  EXPECT_EQ(kodiMap->gamut_mapping, pl_color_map_default_params.gamut_mapping);
  EXPECT_EQ(paramsResult.prepared->Params().peak_detect_params, nullptr);

  CLibplaceboRenderCore core;
  ASSERT_TRUE(core.Initialize(backend));
  SynchronousReadbackCompletion completion(backend.gpu);
  CLibplaceboRenderExecutor executor;

  const auto renderProduction = [&](LibplaceboRenderTargetResource& target)
      -> std::vector<float>
  {
    auto result = executor.ExecutePrimary(backendOwner, core, completion, source.slots, target,
                                          source.slot, request.identity,
                                          source.resources.primary, request);
    EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    EXPECT_TRUE(result.work.IsValid());
    if (result.status != LibplaceboOperationStatus::SUCCESS || !result.work.IsValid())
      return {};
    pl_gpu_finish(backend.gpu);
    const auto reconciled = executor.MaintainCompletions(backendOwner, completion, source.slots,
                                                          target);
    EXPECT_EQ(reconciled.status, RendererCompletionReconcileStatus::SUCCESS);
    return ReadTarget(target, backend.gpu);
  };

  const auto productionA1 = renderProduction(*output1);
  const auto productionA2 = renderProduction(*output2);
  ASSERT_EQ(productionA1.size(), static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
  ASSERT_EQ(productionA2.size(), productionA1.size());

  // Independent reference: libplacebo defaults are initialized directly, not
  // obtained from Kodi's params builder. Only the requested Reinhard curve and
  // contrast are assigned; all other 7.387.0 defaults remain visible as such.
  pl_renderer referenceRenderer = pl_renderer_create(log, backend.gpu);
  ASSERT_NE(referenceRenderer, nullptr);
  auto targetBorrow = reference->Borrow();
  ASSERT_TRUE(targetBorrow.has_value());
  auto targetBuild = targetBuilder.Build(std::move(*targetBorrow), request);
  ASSERT_TRUE(targetBuild.IsSuccess());
  auto referenceMap = pl_color_map_default_params;
  referenceMap.tone_mapping_function = &pl_tone_map_reinhard;
  referenceMap.tone_constants.reinhard_contrast =
      static_cast<float>(VIDEO_REINHARD_CONTRAST_DEFAULT);
  auto referenceParams = pl_render_default_params;
  referenceParams.color_map_params = &referenceMap;
  // Kodi's policy explicitly disables adaptive peak detection. The generic
  // libplacebo render defaults may enable its default detector; neutralize it
  // here so the independent reference uses the same declared operation.
  referenceParams.peak_detect_params = nullptr;
  ASSERT_TRUE(pl_render_image(referenceRenderer, &sourceFrame,
                              &targetBuild.prepared->Frame(), &referenceParams));
  auto kodiParamsTargetBorrow = kodiParamsTarget->Borrow();
  ASSERT_TRUE(kodiParamsTargetBorrow.has_value());
  auto kodiParamsTargetBuild = targetBuilder.Build(std::move(*kodiParamsTargetBorrow), request);
  ASSERT_TRUE(kodiParamsTargetBuild.IsSuccess());
  ASSERT_TRUE(pl_render_image(referenceRenderer, &sourceFrame,
                              &kodiParamsTargetBuild.prepared->Frame(),
                              &paramsResult.prepared->Params()));
  auto decodeOnlyBorrow = decodeOnlyTarget->Borrow();
  ASSERT_TRUE(decodeOnlyBorrow.has_value());
  auto decodeOnlyBuild = targetBuilder.Build(std::move(*decodeOnlyBorrow), request);
  ASSERT_TRUE(decodeOnlyBuild.IsSuccess());
  // Diagnostic color-conversion baseline: the clip curve is a no-op for
  // in-range values, unlike a NULL color_map_params (which libplacebo treats
  // as its default mapping policy).
  auto clipMap = pl_color_map_default_params;
  clipMap.tone_mapping_function = &pl_tone_map_clip;
  auto decodeOnlyParams = pl_render_default_params;
  decodeOnlyParams.color_map_params = &clipMap;
  decodeOnlyParams.peak_detect_params = nullptr;
  ASSERT_TRUE(pl_render_image(referenceRenderer, &sourceFrame,
                              &decodeOnlyBuild.prepared->Frame(), &decodeOnlyParams));
  auto reinhardControlBorrow = reinhardControlTarget->Borrow();
  ASSERT_TRUE(reinhardControlBorrow.has_value());
  auto reinhardControlBuild = targetBuilder.Build(std::move(*reinhardControlBorrow), request);
  ASSERT_TRUE(reinhardControlBuild.IsSuccess());
  auto reinhardControlMap = pl_color_map_default_params;
  reinhardControlMap.tone_mapping_function = &pl_tone_map_reinhard;
  reinhardControlMap.tone_constants.reinhard_contrast = 0.5F;
  auto reinhardControlParams = pl_render_default_params;
  reinhardControlParams.color_map_params = &reinhardControlMap;
  reinhardControlParams.peak_detect_params = nullptr;
  ASSERT_TRUE(pl_render_image(referenceRenderer, &sourceFrame,
                              &reinhardControlBuild.prepared->Frame(),
                              &reinhardControlParams));
  pl_gpu_finish(backend.gpu);
  const auto referencePixels = ReadTarget(*reference, backend.gpu);
  const auto kodiParamsPixels = ReadTarget(*kodiParamsTarget, backend.gpu);
  const auto decodeOnlyPixels = ReadTarget(*decodeOnlyTarget, backend.gpu);
  const auto reinhardControlPixels = ReadTarget(*reinhardControlTarget, backend.gpu);
  ASSERT_EQ(referencePixels.size(), productionA1.size());
  ASSERT_EQ(kodiParamsPixels.size(), productionA1.size());
  ASSERT_EQ(decodeOnlyPixels.size(), productionA1.size());
  ASSERT_EQ(reinhardControlPixels.size(), productionA1.size());
  pl_renderer_destroy(&referenceRenderer);

  const auto aa = Compare(productionA1, productionA2);
  const auto referenceMetrics = Compare(productionA1, referencePixels);
  const auto executorBoundaryMetrics = Compare(productionA1, kodiParamsPixels);
  EXPECT_LE(aa.maximum, PIXEL_ABS_TOLERANCE);
  EXPECT_LE(executorBoundaryMetrics.maximum, PIXEL_ABS_TOLERANCE);
  EXPECT_LE(referenceMetrics.maximum, PIXEL_ABS_TOLERANCE);
  EXPECT_EQ(aa.nonFiniteComponents, 0U);
  EXPECT_EQ(referenceMetrics.nonFiniteComponents, 0U);

  WriteRaw(outDir / "q3-production-a1-rgba32f-linear-bt709.raw", productionA1);
  WriteRaw(outDir / "q3-production-a2-rgba32f-linear-bt709.raw", productionA2);
  WriteRaw(outDir / "q3-reference-rgba32f-linear-bt709.raw", referencePixels);
  WriteRaw(outDir / "q3-kodi-params-direct-rgba32f-linear-bt709.raw", kodiParamsPixels);
  WriteRaw(outDir / "q3-clip-baseline-rgba32f-linear-bt709.raw", decodeOnlyPixels);
  WriteRaw(outDir / "q3-reinhard-contrast-0.5-control-rgba32f-linear-bt709.raw",
           reinhardControlPixels);
  WriteRaw(outDir / "q3-input-p010le-y.raw", source.y);
  WriteRaw(outDir / "q3-input-p010le-uv.raw", source.uv);
  {
    std::ofstream csv(outDir / "q3-pixel-summary.csv");
    csv << "metric,value,units\n"
        << "width," << WIDTH << ",pixels\nheight," << HEIGHT << ",pixels\n"
        << "source_format,P010LE,10-bit limited BT.2020 NCL PQ\n"
        << "target_format,RGBA32F,linear BT.709; 1.0=203 nits\n"
        << "libplacebo_runtime_version," << pl_version() << ",version\n"
        << "comparison_tolerance," << PIXEL_ABS_TOLERANCE << ",linear normalized\n"
        << "production_a1_a2_mae," << aa.mae << ",linear normalized\n"
        << "production_a1_a2_max," << aa.maximum << ",linear normalized\n"
        << "production_a1_a2_rms," << aa.rms << ",linear normalized\n"
        << "production_executor_vs_direct_kodi_params_mae," << executorBoundaryMetrics.mae
        << ",linear normalized\n"
        << "production_executor_vs_direct_kodi_params_max," << executorBoundaryMetrics.maximum
        << ",linear normalized\n"
        << "production_executor_vs_direct_kodi_params_rms," << executorBoundaryMetrics.rms
        << ",linear normalized\n"
        << "production_reference_mae," << referenceMetrics.mae << ",linear normalized\n"
        << "production_reference_max," << referenceMetrics.maximum << ",linear normalized\n"
        << "production_reference_rms," << referenceMetrics.rms << ",linear normalized\n"
        << "production_reference_over_tolerance_percent," << referenceMetrics.aboveTolerancePercent
        << ",percent\n"
        << "production_reference_out_of_range_components,"
        << referenceMetrics.outOfRangeComponents << ",components\n"
        << "production_reference_pixels_with_out_of_range_rgb,"
        << referenceMetrics.pixelsWithOutOfRangeRgb << ",pixels\n"
        << "production_reference_nonfinite_components," << referenceMetrics.nonFiniteComponents
        << ",components\n";
    for (std::size_t channel = 0; channel < 4; ++channel)
      csv << "production_reference_channel_" << channel << "_mae," << referenceMetrics.channelMae[channel]
          << ",linear normalized\n";
    csv << "patch,x,y,source_y10,source_cb10,source_cr10,prod_r,prod_g,prod_b,prod_luma_nits,"
           "design_r_nits,design_g_nits,design_b_nits,clip_r,clip_g,clip_b,clip_luma_nits,"
           "reinhard_0_5_r,reinhard_0_5_g,"
           "reinhard_0_5_b,reinhard_0_5_luma_nits,ref_r,ref_g,ref_b\n";
    for (std::size_t i = 0; i < PATCHES.size(); ++i)
    {
      const uint32_t x = static_cast<uint32_t>(i % 8) * PATCH + PATCH / 2;
      const uint32_t y = static_cast<uint32_t>(i / 8) * PATCH + PATCH / 2;
      const std::size_t p = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
      const auto encoded = EncodeBt2020Limited(PATCHES[i].nits);
      const float luma = 0.2126F * productionA1[p] + 0.7152F * productionA1[p + 1] +
                         0.0722F * productionA1[p + 2];
      const float decodedLuma = 0.2126F * decodeOnlyPixels[p] +
                                0.7152F * decodeOnlyPixels[p + 1] +
                                0.0722F * decodeOnlyPixels[p + 2];
      const float controlLuma = 0.2126F * reinhardControlPixels[p] +
                                0.7152F * reinhardControlPixels[p + 1] +
                                0.0722F * reinhardControlPixels[p + 2];
      csv << PATCHES[i].name << ',' << x << ',' << y << ',' << encoded.y << ',' << encoded.cb
          << ',' << encoded.cr << ',' << productionA1[p] << ',' << productionA1[p + 1] << ','
          << productionA1[p + 2] << ',' << luma * SDR_WHITE_NITS << ',' << PATCHES[i].nits[0]
          << ',' << PATCHES[i].nits[1] << ',' << PATCHES[i].nits[2] << ',' << decodeOnlyPixels[p]
          << ',' << decodeOnlyPixels[p + 1] << ',' << decodeOnlyPixels[p + 2] << ','
          << decodedLuma * SDR_WHITE_NITS << ',' << reinhardControlPixels[p] << ','
          << reinhardControlPixels[p + 1] << ',' << reinhardControlPixels[p + 2] << ','
          << controlLuma * SDR_WHITE_NITS << ',' << referencePixels[p] << ','
          << referencePixels[p + 1] << ',' << referencePixels[p + 2] << '\n';
    }
  }

  // Sweep libplacebo's declared Reinhard parameter range before choosing a
  // Kodi default.  The values include the library default, lower/higher
  // contrast settings, and its documented upper parameter bound.
  const std::array<float, 5> reinhardCandidates{0.10F, 0.24F, 0.50F, 0.90F, 0.99F};
  std::ofstream candidateCsv(outDir / "q3-reinhard-candidates.csv");
  ASSERT_TRUE(candidateCsv.good());
  candidateCsv
      << "row_type,contrast,patch,input_r_nits,input_g_nits,input_b_nits,production_r,production_g,"
         "production_b,production_luma_nits,reference_r,reference_g,reference_b,reference_luma_nits,"
         "aa_mae,aa_max,aa_rms,reference_mae,reference_max,reference_rms,"
         "reference_over_tolerance_percent,out_of_range_rgb_components,"
         "pixels_with_out_of_range_rgb,nonfinite_components,neutral_channel_spread_nits,"
         "neutral_curve_monotonic,minimum_adjacent_neutral_delta_nits\n";
  pl_renderer candidateRenderer = pl_renderer_create(log, backend.gpu);
  ASSERT_NE(candidateRenderer, nullptr);
  for (const float contrast : reinhardCandidates)
  {
    auto candidateRequest = request;
    candidateRequest.processing.colorMap.toneMapParameter = contrast;
    auto candidateParams = CLibplaceboRenderParamsBuilder{}.Build(
        candidateRequest, {RendererFieldSelection::FULL, RendererFieldPass::FRAME});
    ASSERT_TRUE(candidateParams.IsSuccess());
    ASSERT_FLOAT_EQ(candidateParams.prepared->Params().color_map_params->tone_constants
                        .reinhard_contrast,
                    contrast);

    auto candidateA1Result = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
    auto candidateA2Result = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
    auto candidateRefResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
    ASSERT_EQ(candidateA1Result.status, LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_EQ(candidateA2Result.status, LibplaceboRenderTargetStatus::SUCCESS);
    ASSERT_EQ(candidateRefResult.status, LibplaceboRenderTargetStatus::SUCCESS);
    auto candidateA1Target = std::move(candidateA1Result.target);
    auto candidateA2Target = std::move(candidateA2Result.target);
    auto candidateRefTarget = std::move(candidateRefResult.target);

    const auto renderCandidate = [&](LibplaceboRenderTargetResource& target)
        -> std::vector<float>
    {
      auto result = executor.ExecutePrimary(backendOwner, core, completion, source.slots, target,
                                            source.slot, candidateRequest.identity,
                                            source.resources.primary, candidateRequest);
      EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
      EXPECT_TRUE(result.work.IsValid());
      if (result.status != LibplaceboOperationStatus::SUCCESS || !result.work.IsValid())
        return {};
      pl_gpu_finish(backend.gpu);
      const auto reconciled = executor.MaintainCompletions(backendOwner, completion, source.slots,
                                                            target);
      EXPECT_EQ(reconciled.status, RendererCompletionReconcileStatus::SUCCESS);
      return ReadTarget(target, backend.gpu);
    };
    const auto candidateA1 = renderCandidate(*candidateA1Target);
    const auto candidateA2 = renderCandidate(*candidateA2Target);
    ASSERT_EQ(candidateA1.size(), static_cast<std::size_t>(WIDTH) * HEIGHT * 4);
    ASSERT_EQ(candidateA2.size(), candidateA1.size());

    auto candidateRefBorrow = candidateRefTarget->Borrow();
    ASSERT_TRUE(candidateRefBorrow.has_value());
    auto candidateRefFrame = targetBuilder.Build(std::move(*candidateRefBorrow), candidateRequest);
    ASSERT_TRUE(candidateRefFrame.IsSuccess());
    auto independentMap = pl_color_map_default_params;
    independentMap.tone_mapping_function = &pl_tone_map_reinhard;
    independentMap.tone_constants.reinhard_contrast = contrast;
    auto independentParams = pl_render_default_params;
    independentParams.color_map_params = &independentMap;
    independentParams.peak_detect_params = nullptr;
    ASSERT_TRUE(pl_render_image(candidateRenderer, &sourceFrame,
                                &candidateRefFrame.prepared->Frame(), &independentParams));
    pl_gpu_finish(backend.gpu);
    const auto candidateReference = ReadTarget(*candidateRefTarget, backend.gpu);
    ASSERT_EQ(candidateReference.size(), candidateA1.size());

    const auto candidateAa = Compare(candidateA1, candidateA2);
    const auto candidateVsReference = Compare(candidateA1, candidateReference);
    EXPECT_LE(candidateAa.maximum, PIXEL_ABS_TOLERANCE);
    EXPECT_LE(candidateVsReference.maximum, PIXEL_ABS_TOLERANCE);
    EXPECT_EQ(candidateAa.nonFiniteComponents, 0U);
    EXPECT_EQ(candidateVsReference.nonFiniteComponents, 0U);

    std::vector<std::pair<float, float>> neutralCurve;
    double maxNeutralSpreadNits{};
    uint64_t outOfRangeComponents{};
    uint64_t pixelsWithOutOfRangeRgb{};
    uint64_t nonFiniteComponents{};
    for (std::size_t i = 0; i < candidateA1.size(); i += 4)
    {
      const bool anyOutOfRange = candidateA1[i] < 0.0F || candidateA1[i] > 1.0F ||
                                 candidateA1[i + 1] < 0.0F || candidateA1[i + 1] > 1.0F ||
                                 candidateA1[i + 2] < 0.0F || candidateA1[i + 2] > 1.0F;
      pixelsWithOutOfRangeRgb += anyOutOfRange ? 1U : 0U;
      for (std::size_t c = 0; c < 3; ++c)
      {
        if (!std::isfinite(candidateA1[i + c]))
          ++nonFiniteComponents;
        if (candidateA1[i + c] < 0.0F || candidateA1[i + c] > 1.0F)
          ++outOfRangeComponents;
      }
    }
    for (std::size_t index = 0; index < PATCHES.size(); ++index)
    {
      const auto& patch = PATCHES[index];
      const uint32_t x = static_cast<uint32_t>(index % 8) * PATCH + PATCH / 2;
      const uint32_t y = static_cast<uint32_t>(index / 8) * PATCH + PATCH / 2;
      const std::size_t p = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
      const float productionLuma = 0.2126F * candidateA1[p] + 0.7152F * candidateA1[p + 1] +
                                   0.0722F * candidateA1[p + 2];
      const float referenceLuma = 0.2126F * candidateReference[p] +
                                  0.7152F * candidateReference[p + 1] +
                                  0.0722F * candidateReference[p + 2];
      if (patch.nits[0] == patch.nits[1] && patch.nits[1] == patch.nits[2])
      {
        neutralCurve.emplace_back(patch.nits[0], productionLuma * SDR_WHITE_NITS);
        const float lo = std::min({candidateA1[p], candidateA1[p + 1], candidateA1[p + 2]});
        const float hi = std::max({candidateA1[p], candidateA1[p + 1], candidateA1[p + 2]});
        maxNeutralSpreadNits = std::max(maxNeutralSpreadNits,
                                        static_cast<double>(hi - lo) *
                                            static_cast<double>(SDR_WHITE_NITS));
      }
      candidateCsv << "patch," << contrast << ',' << patch.name << ',' << patch.nits[0] << ','
                   << patch.nits[1] << ',' << patch.nits[2] << ',' << candidateA1[p] << ','
                   << candidateA1[p + 1] << ',' << candidateA1[p + 2] << ','
                   << productionLuma * SDR_WHITE_NITS << ',' << candidateReference[p] << ','
                   << candidateReference[p + 1] << ',' << candidateReference[p + 2] << ','
                   << referenceLuma * SDR_WHITE_NITS << ",,,,,,,,,,,,,\n";
    }
    std::sort(neutralCurve.begin(), neutralCurve.end());
    bool monotonic = true;
    double minimumAdjacentDelta = std::numeric_limits<double>::infinity();
    for (std::size_t index = 1; index < neutralCurve.size(); ++index)
    {
      const double delta = neutralCurve[index].second - neutralCurve[index - 1].second;
      if (neutralCurve[index].first > neutralCurve[index - 1].first)
      {
        monotonic = monotonic &&
                    delta >= -PIXEL_ABS_TOLERANCE * static_cast<double>(SDR_WHITE_NITS);
        if (neutralCurve[index].first <= 50.0F)
          minimumAdjacentDelta = std::min(minimumAdjacentDelta, delta);
      }
    }
    // The 4:2:0 spatial test image places color patches next to neutral ones;
    // chroma reconstruction makes these mixed-image samples unsuitable for a
    // scalar neutral-response assertion. The isolated solid-neutral fixture
    // below owns that qualification.
    candidateCsv << "summary," << contrast << ",,,,,,,,,,,,," << candidateAa.mae << ','
                 << candidateAa.maximum << ',' << candidateAa.rms << ','
                 << candidateVsReference.mae << ',' << candidateVsReference.maximum << ','
                 << candidateVsReference.rms << ',' << candidateVsReference.aboveTolerancePercent
                 << ',' << outOfRangeComponents << ',' << pixelsWithOutOfRangeRgb << ','
                 << nonFiniteComponents << ',' << maxNeutralSpreadNits << ',' << monotonic << ','
                 << minimumAdjacentDelta << '\n';

    const std::string prefix = "q3-reinhard-" + std::to_string(static_cast<int>(contrast * 100)) +
                               "-contrast";
    WriteRaw(outDir / (prefix + "-production-a1-rgba32f-linear-bt709.raw"), candidateA1);
    WriteRaw(outDir / (prefix + "-production-a2-rgba32f-linear-bt709.raw"), candidateA2);
    WriteRaw(outDir / (prefix + "-reference-rgba32f-linear-bt709.raw"), candidateReference);
    candidateRefFrame.prepared.reset();
    candidateParams.prepared.reset();
    EXPECT_EQ(targetProvider.Retire(*candidateA1Target, backend),
              LibplaceboRenderTargetStatus::SUCCESS);
    EXPECT_EQ(targetProvider.Retire(*candidateA2Target, backend),
              LibplaceboRenderTargetStatus::SUCCESS);
    EXPECT_EQ(targetProvider.Retire(*candidateRefTarget, backend),
              LibplaceboRenderTargetStatus::SUCCESS);
  }
  pl_renderer_destroy(&candidateRenderer);

  targetBuild.prepared.reset();
  kodiParamsTargetBuild.prepared.reset();
  sourceBuild.prepared.reset();
  paramsResult.prepared.reset();
  ASSERT_TRUE(source.Retire(backend));
  EXPECT_EQ(targetProvider.Retire(*output1, backend), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(targetProvider.Retire(*output2, backend), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(targetProvider.Retire(*reference, backend), LibplaceboRenderTargetStatus::SUCCESS);
  EXPECT_EQ(targetProvider.Retire(*kodiParamsTarget, backend),
            LibplaceboRenderTargetStatus::SUCCESS);
  decodeOnlyBuild.prepared.reset();
  EXPECT_EQ(targetProvider.Retire(*decodeOnlyTarget, backend),
            LibplaceboRenderTargetStatus::SUCCESS);
  reinhardControlBuild.prepared.reset();
  EXPECT_EQ(targetProvider.Retire(*reinhardControlTarget, backend),
            LibplaceboRenderTargetStatus::SUCCESS);
}

TEST(LibplaceboHdrSdrPixelQualification,
     ValidReinhardCandidatesHaveMonotonicNeutralResponseAndMatchIndependentLibplacebo)
{
  const char* outputDirectory = std::getenv("KODI_Q3_OUTPUT_DIR");
  if (outputDirectory == nullptr || *outputDirectory == '\0')
    GTEST_SKIP() << "Set KODI_Q3_OUTPUT_DIR to capture candidate luminance curves";

  const std::filesystem::path outDir(outputDirectory);
  std::filesystem::create_directories(outDir);
  pl_log log = pl_log_create(PL_API_VER, nullptr);
  ASSERT_NE(log, nullptr);
  auto vkParams = pl_vulkan_default_params;
  vkParams.allow_software = true;
  vkParams.async_transfer = false;
  vkParams.async_compute = false;
  pl_vulkan vulkan = pl_vulkan_create(log, &vkParams);
  if (vulkan == nullptr)
  {
    pl_log_destroy(&log);
    GTEST_SKIP() << "No Vulkan libplacebo device; run with Mesa lavapipe VK_ICD_FILENAMES";
  }
  struct VulkanLifetime
  {
    pl_log& log;
    pl_vulkan& vk;
    ~VulkanLifetime()
    {
      if (vk)
        pl_vulkan_destroy(&vk);
      if (log)
        pl_log_destroy(&log);
    }
  } vulkanLifetime{log, vulkan};
  OfflineBackend backendOwner{log, vulkan};
  const auto backend = backendOwner.Snapshot();
  const auto& context = backend.executionContext;
  COpenGLLibplaceboRenderTargetProvider targetProvider{
      {FindReadbackFormat, CreateHostReadableTexture, DestroyTexture}};
  CLibplaceboTargetFrameBuilder targetBuilder;
  CLibplaceboRenderCore core;
  ASSERT_TRUE(core.Initialize(backend));
  SynchronousReadbackCompletion completion(backend.gpu);
  CLibplaceboRenderExecutor executor;
  pl_renderer referenceRenderer = pl_renderer_create(log, backend.gpu);
  ASSERT_NE(referenceRenderer, nullptr);

  const std::array<float, 5> candidates{0.10F, 0.24F, 0.50F, 0.90F, 0.99F};
  const std::array<float, 11> neutralLevels{0.01F, 0.1F, 1.0F, 5.0F, 18.0F, 50.0F,
                                           100.0F, 203.0F, 400.0F, 700.0F, 1000.0F};
  std::ofstream csv(outDir / "q3-reinhard-neutral-response.csv");
  ASSERT_TRUE(csv.good());
  csv << "contrast,source_nits,production_luma_nits,reference_luma_nits,production_r_nits,"
         "production_g_nits,production_b_nits,neutral_spread_nits,reference_mae,reference_max,"
         "reference_rms,out_of_range_components,nonfinite_components\n";

  for (const float contrast : candidates)
  {
    auto request = MakeRequest();
    request.processing.colorMap.toneMapParameter = contrast;
    auto params = CLibplaceboRenderParamsBuilder{}.Build(
        request, {RendererFieldSelection::FULL, RendererFieldPass::FRAME});
    ASSERT_TRUE(params.IsSuccess());
    ASSERT_FLOAT_EQ(params.prepared->Params().color_map_params->tone_constants.reinhard_contrast,
                    contrast);

    std::vector<std::pair<float, double>> curve;
    double maximumNeutralSpreadNits{};
    for (const float inputNits : neutralLevels)
    {
      SourceFixture source;
      ASSERT_TRUE(source.Initialize(backend, inputNits));
      auto sourceBorrow = source.slots.AcquireImportedResourceBorrow(
          source.slot, request.identity, source.resources.primary, backend.executionContext);
      ASSERT_TRUE(sourceBorrow.IsAccepted());
      auto sourceBuild = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
          {std::move(*sourceBorrow.borrow), &request});
      ASSERT_TRUE(sourceBuild.IsSuccess()) << sourceBuild.rejectionPredicate;
      const pl_frame& sourceFrame = sourceBuild.prepared->Frames().front().Frame();

      auto productionTargetResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
      auto referenceTargetResult = targetProvider.Create(backend, {context, WIDTH, HEIGHT, kTargetFormat});
      ASSERT_EQ(productionTargetResult.status, LibplaceboRenderTargetStatus::SUCCESS);
      ASSERT_EQ(referenceTargetResult.status, LibplaceboRenderTargetStatus::SUCCESS);
      auto productionTarget = std::move(productionTargetResult.target);
      auto referenceTarget = std::move(referenceTargetResult.target);

      auto render = executor.ExecutePrimary(backendOwner, core, completion, source.slots,
                                            *productionTarget, source.slot, request.identity,
                                            source.resources.primary, request);
      ASSERT_EQ(render.status, LibplaceboOperationStatus::SUCCESS);
      ASSERT_TRUE(render.work.IsValid());
      pl_gpu_finish(backend.gpu);
      ASSERT_EQ(executor.MaintainCompletions(backendOwner, completion, source.slots,
                                             *productionTarget).status,
                RendererCompletionReconcileStatus::SUCCESS);
      const auto production = ReadTarget(*productionTarget, backend.gpu);
      ASSERT_EQ(production.size(), static_cast<std::size_t>(WIDTH) * HEIGHT * 4);

      auto referenceBorrow = referenceTarget->Borrow();
      ASSERT_TRUE(referenceBorrow.has_value());
      auto referenceFrame = targetBuilder.Build(std::move(*referenceBorrow), request);
      ASSERT_TRUE(referenceFrame.IsSuccess());
      auto colorMap = pl_color_map_default_params;
      colorMap.tone_mapping_function = &pl_tone_map_reinhard;
      colorMap.tone_constants.reinhard_contrast = contrast;
      auto renderParams = pl_render_default_params;
      renderParams.color_map_params = &colorMap;
      renderParams.peak_detect_params = nullptr;
      ASSERT_TRUE(pl_render_image(referenceRenderer, &sourceFrame,
                                  &referenceFrame.prepared->Frame(), &renderParams));
      pl_gpu_finish(backend.gpu);
      const auto reference = ReadTarget(*referenceTarget, backend.gpu);
      ASSERT_EQ(reference.size(), production.size());

      const auto differences = Compare(production, reference);
      EXPECT_LE(differences.maximum, PIXEL_ABS_TOLERANCE);
      EXPECT_EQ(differences.nonFiniteComponents, 0U);
      const std::size_t center = (static_cast<std::size_t>(HEIGHT / 2) * WIDTH + WIDTH / 2) * 4;
      const std::array<float, 3> rgb{production[center], production[center + 1],
                                     production[center + 2]};
      const float luma = 0.2126F * rgb[0] + 0.7152F * rgb[1] + 0.0722F * rgb[2];
      const float refLuma = 0.2126F * reference[center] + 0.7152F * reference[center + 1] +
                            0.0722F * reference[center + 2];
      const auto [minChannel, maxChannel] = std::minmax_element(rgb.begin(), rgb.end());
      const double spreadNits = static_cast<double>(*maxChannel - *minChannel) *
                                static_cast<double>(SDR_WHITE_NITS);
      maximumNeutralSpreadNits = std::max(maximumNeutralSpreadNits, spreadNits);
      curve.emplace_back(inputNits, static_cast<double>(luma) *
                                        static_cast<double>(SDR_WHITE_NITS));
      const std::string rawPrefix =
          "q3-neutral-c" + std::to_string(static_cast<int>(contrast * 100)) + "-" +
          std::to_string(static_cast<int>(std::lround(inputNits * 1000.0F)));
      WriteRaw(outDir / (rawPrefix + "-production-rgba32f-linear-bt709.raw"), production);
      WriteRaw(outDir / (rawPrefix + "-reference-rgba32f-linear-bt709.raw"), reference);

      uint64_t outOfRange{};
      for (std::size_t index = 0; index < production.size(); index += 4)
        for (std::size_t channel = 0; channel < 3; ++channel)
          if (production[index + channel] < 0.0F || production[index + channel] > 1.0F)
            ++outOfRange;
      csv << contrast << ',' << inputNits << ',' << luma * SDR_WHITE_NITS << ','
          << refLuma * SDR_WHITE_NITS << ',' << rgb[0] * SDR_WHITE_NITS << ','
          << rgb[1] * SDR_WHITE_NITS << ',' << rgb[2] * SDR_WHITE_NITS << ',' << spreadNits << ','
          << differences.mae << ',' << differences.maximum << ',' << differences.rms << ','
          << outOfRange << ',' << differences.nonFiniteComponents << '\n';

      referenceFrame.prepared.reset();
      sourceBuild.prepared.reset();
      EXPECT_TRUE(source.Retire(backend));
      EXPECT_EQ(targetProvider.Retire(*productionTarget, backend),
                LibplaceboRenderTargetStatus::SUCCESS);
      EXPECT_EQ(targetProvider.Retire(*referenceTarget, backend),
                LibplaceboRenderTargetStatus::SUCCESS);
    }
    for (std::size_t index = 1; index < curve.size(); ++index)
      EXPECT_GE(curve[index].second + static_cast<double>(PIXEL_ABS_TOLERANCE) *
                                          static_cast<double>(SDR_WHITE_NITS),
                curve[index - 1].second)
          << "contrast=" << contrast << " source=" << curve[index].first << " nits";
    EXPECT_LE(maximumNeutralSpreadNits, static_cast<double>(PIXEL_ABS_TOLERANCE) *
                                            static_cast<double>(SDR_WHITE_NITS))
        << "neutral input changed chromaticity at contrast=" << contrast;
    params.prepared.reset();
  }
  pl_renderer_destroy(&referenceRenderer);
}

namespace
{
using namespace KODI::RENDERING::VULKAN;

constexpr std::size_t Q4_COMPONENTS = static_cast<std::size_t>(WIDTH) * HEIGHT * 4;
constexpr std::size_t Q4_RGBA8_BYTES = static_cast<std::size_t>(WIDTH) * HEIGHT * 4;
constexpr double Q4_MAX_CODE_ERROR = 1.0; // one 8-bit output LSB, declared before comparison

struct Q4MappedBuffer
{
  VkDevice device{};
  VkDeviceMemory memory{};
  VkBuffer buffer{};
  VkDeviceSize size{};
  bool coherent{};
  void* mapped{};

  ~Q4MappedBuffer()
  {
    if (mapped)
      vkUnmapMemory(device, memory);
    if (buffer)
      vkDestroyBuffer(device, buffer, nullptr);
    if (memory)
      vkFreeMemory(device, memory, nullptr);
  }

  bool Create(VkPhysicalDevice physical,
              VkDevice logical,
              VkDeviceSize requestedSize,
              VkBufferUsageFlags usage)
  {
    device = logical;
    size = requestedSize;
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
      return false;

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    uint32_t memoryType = VK_MAX_MEMORY_TYPES;
    for (uint32_t index = 0; index < properties.memoryTypeCount; ++index)
    {
      const auto flags = properties.memoryTypes[index].propertyFlags;
      if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0 &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0)
      {
        memoryType = index;
        coherent = true;
        break;
      }
    }
    if (memoryType == VK_MAX_MEMORY_TYPES)
    {
      for (uint32_t index = 0; index < properties.memoryTypeCount; ++index)
      {
        if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
            (properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) !=
                0)
        {
          memoryType = index;
          break;
        }
      }
    }
    if (memoryType == VK_MAX_MEMORY_TYPES)
      return false;

    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;
    if (vkAllocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS ||
        vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS ||
        vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
      return false;
    return true;
  }

  bool Flush() const
  {
    if (coherent)
      return true;
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    return vkFlushMappedMemoryRanges(device, 1, &range) == VK_SUCCESS;
  }

  bool Invalidate() const
  {
    if (coherent)
      return true;
    VkMappedMemoryRange range{};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    return vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS;
  }
};

struct Q4DescriptorLayoutCleanup
{
  VkDevice device{};
  VkDescriptorSetLayout layout{};
  VulkanDescriptorNativeApi api{};

  ~Q4DescriptorLayoutCleanup()
  {
    if (device != VK_NULL_HANDLE && layout != VK_NULL_HANDLE && api.destroyDescriptorSetLayout)
      api.destroyDescriptorSetLayout(device, layout, nullptr);
  }
};

uint16_t Q4FloatToHalf(float value)
{
  const uint32_t bits = std::bit_cast<uint32_t>(value);
  const uint32_t sign = (bits >> 16) & 0x8000U;
  const uint32_t exponent = (bits >> 23) & 0xffU;
  const uint32_t mantissa = bits & 0x7fffffU;
  if (exponent == 0xffU)
    return static_cast<uint16_t>(sign | 0x7c00U | (mantissa ? 0x0200U : 0U));
  const int adjusted = static_cast<int>(exponent) - 127 + 15;
  if (adjusted >= 31)
    return static_cast<uint16_t>(sign | 0x7c00U);
  if (adjusted <= 0)
  {
    if (adjusted < -10)
      return static_cast<uint16_t>(sign);
    const uint32_t significand = mantissa | 0x800000U;
    const uint32_t shift = static_cast<uint32_t>(14 - adjusted);
    uint32_t rounded = significand >> shift;
    const uint32_t remainder = significand & ((1U << shift) - 1U);
    const uint32_t halfway = 1U << (shift - 1U);
    if (remainder > halfway || (remainder == halfway && (rounded & 1U)))
      ++rounded;
    return static_cast<uint16_t>(sign | rounded);
  }
  uint32_t roundedMantissa = mantissa >> 13;
  const uint32_t remainder = mantissa & 0x1fffU;
  if (remainder > 0x1000U || (remainder == 0x1000U && (roundedMantissa & 1U)))
  {
    ++roundedMantissa;
    if (roundedMantissa == 0x400U)
      return static_cast<uint16_t>(sign | (static_cast<uint32_t>(adjusted + 1) << 10));
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(adjusted) << 10) | roundedMantissa);
}

float Q4HalfToFloat(uint16_t value)
{
  const uint32_t sign = static_cast<uint32_t>(value & 0x8000U) << 16;
  uint32_t exponent = (value >> 10) & 0x1fU;
  uint32_t mantissa = value & 0x03ffU;
  uint32_t bits{};
  if (exponent == 0)
  {
    if (mantissa == 0)
      bits = sign;
    else
    {
      int shift = 0;
      while ((mantissa & 0x0400U) == 0)
      {
        mantissa <<= 1;
        ++shift;
      }
      mantissa &= 0x03ffU;
      const uint32_t floatExponent = static_cast<uint32_t>(127 - 15 - shift + 1);
      bits = sign | (floatExponent << 23) | (mantissa << 13);
    }
  }
  else if (exponent == 0x1fU)
    bits = sign | 0x7f800000U | (mantissa << 13);
  else
  {
    exponent += 127 - 15;
    bits = sign | (exponent << 23) | (mantissa << 13);
  }
  return std::bit_cast<float>(bits);
}

bool Q4WaitCommand(VulkanCommandPool& commands,
                   const VulkanCommandRecording& recording,
                   const GraphicsExecutionContextIdentity& context)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;)
  {
    const auto result = commands.Poll(recording, context);
    if (result == VulkanCommandPollStatus::COMPLETE)
      return true;
    if (result != VulkanCommandPollStatus::PENDING || std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool Q4WaitTransition(VulkanOffscreenTarget& target, const VulkanOffscreenTransaction& transaction)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;)
  {
    const auto result = target.Poll(transaction);
    if (result == VulkanOffscreenPollStatus::COMPLETE)
      return true;
    if (result != VulkanOffscreenPollStatus::PENDING ||
        std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

std::unique_ptr<VulkanOffscreenTarget> Q4CreateImageTarget(
    VulkanDevice& device,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    const GraphicsExecutionContextIdentity& context,
    VkFormat format,
    VkImageUsageFlags usage)
{
  auto result = CreateVulkanOwnedImage({}, device.PhysicalDevice(), device.Get(),
                                       {context, format, {WIDTH, HEIGHT}, usage});
  if (!result.image)
    return nullptr;
  return std::make_unique<VulkanOffscreenTarget>(std::move(result.image), commands, completion,
                                                 context);
}

bool Q4HasEnabledTimelineSemaphore(const VkPhysicalDeviceFeatures2* features)
{
  for (auto* next = features ? reinterpret_cast<const VkBaseInStructure*>(features->pNext)
                             : nullptr;
       next; next = next->pNext)
  {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
      return reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(next)->timelineSemaphore;
  }
  return false;
}

bool Q4HasEnabledDynamicRendering(const VkPhysicalDeviceFeatures2* features)
{
  for (auto* next = features ? reinterpret_cast<const VkBaseInStructure*>(features->pNext)
                             : nullptr;
       next; next = next->pNext)
  {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
      return reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(next)->dynamicRendering;
  }
  return false;
}

bool Q4UploadSource(VulkanOffscreenTarget& target,
                    VulkanCommandPool& commands,
                    VulkanCompletionAuthority& completion,
                    const GraphicsExecutionContextIdentity& context,
                    const std::vector<uint16_t>& halfPixels,
                    VulkanCompletionToken& producerToken,
                    VulkanGpuCompletionDependency& producerDependency)
{
  Q4MappedBuffer staging;
  const VkDeviceSize byteCount = halfPixels.size() * sizeof(uint16_t);
  if (!staging.Create(target.Image()->PhysicalDevice(), target.Image()->Device(), byteCount,
                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
    return false;
  std::memcpy(staging.mapped, halfPixels.data(), static_cast<std::size_t>(byteCount));
  if (!staging.Flush())
    return false;

  VulkanOffscreenTransaction transition;
  if (target.BeginTransition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, transition) !=
          VulkanOffscreenTransitionStatus::SUCCESS ||
      !Q4WaitTransition(target, transition))
    return false;

  VulkanCommandRecording recording;
  if (commands.Begin(recording, context) != VulkanCommandBeginStatus::SUCCESS)
    return false;
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {WIDTH, HEIGHT, 1};
  vkCmdCopyBufferToImage(recording.commandBuffer, staging.buffer, target.Image()->Image(),
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  if (commands.End(recording, context) != VulkanCommandEndStatus::SUCCESS ||
      commands.Submit(recording, context, completion, producerToken, producerDependency) !=
          VulkanCommandSubmitStatus::SUCCESS ||
      !Q4WaitCommand(commands, recording, context))
    return false;

  if (target.BeginTransition(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, transition) !=
          VulkanOffscreenTransitionStatus::SUCCESS ||
      !Q4WaitTransition(target, transition) ||
      target.BeginTransition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, transition) !=
          VulkanOffscreenTransitionStatus::SUCCESS ||
      !Q4WaitTransition(target, transition))
    return false;
  return target.Image()->Layout() == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

std::vector<float> Q4NativeSdrFixture()
{
  const std::array<float, 20> levels{0.0F,  -0.05F, 0.0001F, 0.001F,    0.005F, 0.01F, 0.02F,
                                     0.05F, 0.10F,  0.18F,   0.25F,     0.50F,  0.75F, 0.90F,
                                     0.99F, 0.999F, 1.0F,    1.000967F, 1.05F,  1.10F};
  std::vector<float> pixels(Q4_COMPONENTS);
  for (uint32_t y = 0; y < HEIGHT; ++y)
  {
    for (uint32_t x = 0; x < WIDTH; ++x)
    {
      float value{};
      if (y < 4)
        // Constant grey exposes the spatial dither phase. 0x38bb is chosen so that, in both
        // FULL and LIMITED range, every one of the four dither phases lands at least 0.124
        // code values from a rounding boundary. An exact per-phase match then checks the
        // phase pattern itself, not single-precision rounding of a near-boundary sample.
        value = 0.59130859375F;
      else if (y < 10)
        value = 0.02F * static_cast<float>(x) / static_cast<float>(WIDTH - 1);
      else if (y < 17)
        value = 0.10F + 0.70F * static_cast<float>(x) / static_cast<float>(WIDTH - 1);
      else if (y < 24)
        value = 0.90F + 0.15F * static_cast<float>(x) / static_cast<float>(WIDTH - 1);
      else
        value = levels[x % levels.size()];

      const float green = y < 4 ? value : levels[(x + 5) % levels.size()];
      const float blue = y < 4 ? value : levels[(x + 10) % levels.size()];
      float alpha = 1.0F;
      float red = value;
      float g = green;
      float b = blue;
      if (y == HEIGHT - 1 && x == 0)
        red = g = b = alpha = 0.0F;
      else if (y == HEIGHT - 1 && x == 1)
      {
        alpha = 0.5F;
        red = 0.25F;
        g = 0.10F;
        b = 0.05F;
      }
      const std::size_t offset = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
      pixels[offset] = red;
      pixels[offset + 1] = g;
      pixels[offset + 2] = b;
      pixels[offset + 3] = alpha;
    }
  }
  return pixels;
}

std::vector<uint16_t> Q4PackHalf(const std::vector<float>& pixels)
{
  std::vector<uint16_t> result;
  result.reserve(pixels.size());
  std::transform(pixels.begin(), pixels.end(), std::back_inserter(result), Q4FloatToHalf);
  return result;
}

double Q4Bt1886(double linear)
{
  // Independent double-precision inverse of BT.1886 for LB=0.001, LW=1, gamma=2.4.
  constexpr double gamma = 2.4;
  constexpr double black = 0.001;
  constexpr double white = 1.0;
  const double blackRoot = std::pow(black, 1.0 / gamma);
  const double whiteRoot = std::pow(white, 1.0 / gamma);
  const double span = whiteRoot - blackRoot;
  const double a = std::pow(span, gamma);
  const double b = blackRoot / span;
  return std::clamp(std::pow(std::max(linear, 0.0) / a, 1.0 / gamma) - b, 0.0, 1.0);
}

double Q4Dither(uint32_t sourceX, uint32_t sourceY)
{
  const uint32_t phase = ((sourceY & 1U) << 1U) | (sourceX & 1U);
  constexpr std::array<double, 4> matrix{-0.5, 0.0, 0.25, -0.25};
  return matrix[phase];
}

struct Q4EncodedCase
{
  std::string route;
  std::string formatName;
  std::string rangeName;
  std::vector<uint16_t> sourceHalf;
  std::vector<uint8_t> actual;
  VulkanOutputTargetHandle output;
  uint64_t renderTimeline{};
  uint64_t readbackTimeline{};
};

struct Q4CaseSummary
{
  std::string route;
  std::string formatName;
  std::string rangeName;
  uint64_t pixels{};
  uint64_t rgbComponents{};
  uint64_t exactCodeMatches{};
  uint64_t toleranceExceedances{};
  uint64_t clippedLow{};
  uint64_t clippedHigh{};
  uint64_t outOfRangeCodes{};
  uint64_t nonFiniteInputs{};
  VulkanOutputTargetHandle output;
  uint64_t renderTimeline{};
  uint64_t readbackTimeline{};
  bool repeatExact{};
  double meanAbsCodeError{};
  double maxAbsCodeError{};
  double rmsCodeError{};
};

std::optional<Q4EncodedCase> Q4ExecuteProductionOutput(
    const std::string& route,
    const std::vector<uint16_t>& sourceHalf,
    VkFormat outputFormat,
    KODI::VIDEO::OutputColorRange range,
    VulkanDevice& device,
    VulkanCommandPool& commands,
    VulkanCompletionAuthority& completion,
    VulkanCompositionTargetPool& sourcePool,
    VulkanCompositionTargetLease& sourceLease,
    const VulkanGpuCompletionDependency& sourceDependency,
    VulkanOutputTargetPool& outputPool,
    const VulkanGraphicsPipeline& pipeline,
    VkDescriptorSetLayout descriptorLayout,
    const GraphicsExecutionContextIdentity& context,
    std::string& failure)
{
  if (!sourceLease.IsValid() || !sourceDependency.IsValid())
  {
    failure = "completed source target lease/dependency is unavailable";
    return std::nullopt;
  }
  const auto sourceView = sourceLease.View();
  const auto targetGeneration = sourceView.identity.targetGeneration;
  const auto descriptor = VulkanRuntimeSdrOutputDescriptor::Create(
      device, descriptorLayout, sourceView.imageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      targetGeneration);
  if (!descriptor)
  {
    failure = "production SDR output descriptor creation failed";
    return std::nullopt;
  }
  VulkanCompositionTargetReadLease pendingSourceRead;
  if (!sourceLease.ReserveDependentRead(sourceDependency, pendingSourceRead))
  {
    failure = "exact completed source dependent-read reservation failed";
    return std::nullopt;
  }

  const GuiCompositionColorDomain domain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                         GuiColorTransfer::LINEAR,
                                         GuiColorDomainQualification::QUALIFIED};
  float minimum = std::numeric_limits<float>::infinity();
  float maximum = -std::numeric_limits<float>::infinity();
  for (std::size_t index = 0; index < sourceHalf.size(); index += 4)
    for (std::size_t channel = 0; channel < 3; ++channel)
    {
      const float component = Q4HalfToFloat(sourceHalf[index + channel]);
      if (!std::isfinite(component))
      {
        failure = "source half-float contains a non-finite RGB component";
        return std::nullopt;
      }
      minimum = std::min(minimum, component);
      maximum = std::max(maximum, component);
    }

  VulkanOutputTransformContract transform;
  transform.inputTarget = sourceView.identity;
  transform.inputExecutionContext = context;
  transform.inputExtent = sourceView.extent;
  transform.inputFormat = sourceView.format;
  transform.inputLayout = sourceView.layout;
  transform.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  transform.inputReferenceWhiteIsSdr = true;
  transform.inputPremultipliedAlpha = true;
  transform.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  transform.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  transform.transfer = KODI::VIDEO::OutputColorTransfer::SDR;
  transform.range = range;
  transform.channelDepth = 8;
  transform.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  transform.outputWidth = WIDTH;
  transform.outputHeight = HEIGHT;
  transform.targetFormat = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT;
  transform.sdrReferenceWhiteNits = SDR_WHITE_NITS;

  VulkanSdrOutputRequest request;
  request.pendingSourceRead = std::move(pendingSourceRead);
  request.sourceView = sourceView;
  request.sourceEnvelope = KODI::VIDEO::LinearSignalEnvelope::Proven(
      domain, minimum, maximum, SDR_WHITE_NITS,
      KODI::VIDEO::LinearSignalEnvelopeProvenance::EXPLICITLY_BOUNDED, targetGeneration);
  request.transform = transform;
  request.outputTransformGeneration = 1;
  request.realizationGeneration = 1;
  request.descriptorSet = descriptor->Set();

  VulkanSdrOutputExecutor executor(sourcePool, outputPool, commands, completion, pipeline, context);
  const auto executeStatus = executor.Execute(std::move(request));
  if (executeStatus != VulkanSdrOutputExecutorStatus::SUCCESS)
  {
    failure = "VulkanSdrOutputExecutor rejected Q4 request with status " +
              std::to_string(static_cast<int>(executeStatus));
    return std::nullopt;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (executor.State() == VulkanSdrOutputExecutorStatus::PENDING &&
         std::chrono::steady_clock::now() < deadline)
  {
    static_cast<void>(executor.Reconcile());
    if (executor.State() == VulkanSdrOutputExecutorStatus::PENDING)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (executor.State() != VulkanSdrOutputExecutorStatus::COMPLETE)
  {
    failure = "production SDR output completion did not reach COMPLETE";
    return std::nullopt;
  }
  auto completed = executor.TakeCompleted();
  if (!completed || !completed->IsValid())
  {
    failure = "production SDR output completion did not publish a valid target";
    return std::nullopt;
  }
  const auto renderTimeline = completed->completion.timelineValue;
  const auto outputView = completed->lease.View();
  Q4MappedBuffer readback;
  const VkDeviceSize byteCount = Q4_RGBA8_BYTES;
  if (!readback.Create(device.PhysicalDevice(), device.Get(), byteCount,
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT))
  {
    failure = "host-visible output readback buffer creation failed";
    return std::nullopt;
  }

  VulkanCommandRecording recording;
  if (commands.Begin(recording, context) != VulkanCommandBeginStatus::SUCCESS ||
      !completed->lease.RecordCompletedReadLayoutBarrier(recording.commandBuffer,
                                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
  {
    failure = "completed output readback layout transition could not be recorded";
    return std::nullopt;
  }
  VkBufferImageCopy region{};
  region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.imageSubresource.layerCount = 1;
  region.imageExtent = {WIDTH, HEIGHT, 1};
  vkCmdCopyImageToBuffer(recording.commandBuffer, outputView.image,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
  VkBufferMemoryBarrier hostRead{};
  hostRead.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
  hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  hostRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  hostRead.buffer = readback.buffer;
  hostRead.offset = 0;
  hostRead.size = VK_WHOLE_SIZE;
  vkCmdPipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
  if (!completed->lease.CommitCompletedReadLayout(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
      commands.End(recording, context) != VulkanCommandEndStatus::SUCCESS)
  {
    failure = "completed output readback layout commit or command end failed";
    return std::nullopt;
  }
  VulkanCompletionToken readbackToken;
  if (commands.Submit(recording, context, completion, readbackToken) !=
          VulkanCommandSubmitStatus::SUCCESS ||
      completed->lease.MarkCompletedReadSubmitted(readbackToken) !=
          VulkanOutputTargetPoolStatus::PENDING)
  {
    failure = "completed output readback submission or exact lease binding failed";
    return std::nullopt;
  }
  const auto readDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  VulkanOutputTargetPoolStatus readStatus = VulkanOutputTargetPoolStatus::PENDING;
  VulkanCommandPollStatus commandStatus = VulkanCommandPollStatus::PENDING;
  while (std::chrono::steady_clock::now() < readDeadline)
  {
    if (commandStatus == VulkanCommandPollStatus::PENDING)
      commandStatus = commands.Poll(recording, context);
    if (readStatus == VulkanOutputTargetPoolStatus::PENDING)
      readStatus = completed->lease.Poll();
    if (commandStatus != VulkanCommandPollStatus::PENDING &&
        readStatus != VulkanOutputTargetPoolStatus::PENDING)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (commandStatus != VulkanCommandPollStatus::COMPLETE ||
      readStatus != VulkanOutputTargetPoolStatus::COMPLETE || !readback.Invalidate())
  {
    failure = "readback command/lease completion or non-coherent invalidation failed";
    return std::nullopt;
  }

  Q4EncodedCase result;
  result.route = route;
  result.formatName = outputFormat == VK_FORMAT_R8G8B8A8_UNORM ? "RGBA8_UNORM" : "BGRA8_UNORM";
  result.rangeName = range == KODI::VIDEO::OutputColorRange::LIMITED ? "LIMITED" : "FULL";
  result.sourceHalf = sourceHalf;
  result.output = completed->lease.Handle();
  result.renderTimeline = renderTimeline;
  result.readbackTimeline = readbackToken.timelineValue;
  result.actual.resize(Q4_RGBA8_BYTES);
  std::memcpy(result.actual.data(), readback.mapped, result.actual.size());
  if (completed->lease.RetireComplete() != VulkanOutputTargetPoolStatus::RETIRED)
  {
    failure = "readback-complete output lease did not retire";
    return std::nullopt;
  }
  return result;
}

Q4CaseSummary Q4CompareAndWrite(const Q4EncodedCase& result,
                                std::ofstream& pixelCsv,
                                const std::filesystem::path& outputDirectory)
{
  Q4CaseSummary summary;
  summary.route = result.route;
  summary.formatName = result.formatName;
  summary.rangeName = result.rangeName;
  summary.pixels = static_cast<uint64_t>(WIDTH) * HEIGHT;
  summary.output = result.output;
  summary.renderTimeline = result.renderTimeline;
  summary.readbackTimeline = result.readbackTimeline;
  std::vector<uint8_t> reference(result.actual.size());
  double absoluteSum{};
  double squaredSum{};
  const bool limited = result.rangeName == "LIMITED";
  const double low = limited ? 16.0 : 0.0;
  const double high = limited ? 235.0 : 255.0;
  for (uint32_t y = 0; y < HEIGHT; ++y)
  {
    const uint32_t sourceY = HEIGHT - 1U - y; // production negative-height viewport maps texCoord Y
    for (uint32_t x = 0; x < WIDTH; ++x)
    {
      const std::size_t sourceOffset = (static_cast<std::size_t>(sourceY) * WIDTH + x) * 4;
      const std::size_t outputOffset = (static_cast<std::size_t>(y) * WIDTH + x) * 4;
      const double dither = Q4Dither(x, sourceY);
      for (uint32_t logicalChannel = 0; logicalChannel < 4; ++logicalChannel)
      {
        uint8_t expected{};
        double linear{};
        double unclampedCode{};
        if (logicalChannel == 3)
          expected = 255;
        else
        {
          linear =
              static_cast<double>(Q4HalfToFloat(result.sourceHalf[sourceOffset + logicalChannel]));
          const double encoded = Q4Bt1886(linear);
          const double rangeCode = low + encoded * (high - low);
          unclampedCode = rangeCode + dither;
          expected = static_cast<uint8_t>(std::lround(std::clamp(unclampedCode, low, high)));
          ++summary.rgbComponents;
          if (!std::isfinite(linear))
            ++summary.nonFiniteInputs;
          if (unclampedCode < low)
            ++summary.clippedLow;
          if (unclampedCode > high)
            ++summary.clippedHigh;
        }
        const bool bgra = result.formatName == "BGRA8_UNORM";
        const uint32_t storedChannel = bgra && logicalChannel == 0   ? 2
                                       : bgra && logicalChannel == 2 ? 0
                                                                     : logicalChannel;
        const uint8_t actual = result.actual[outputOffset + storedChannel];
        reference[outputOffset + storedChannel] = expected;
        if ((logicalChannel == 3 && actual != 255) ||
            (logicalChannel < 3 && (actual < low || actual > high)))
          ++summary.outOfRangeCodes;
        const double error = std::abs(static_cast<double>(actual) - expected);
        if (logicalChannel < 3)
        {
          absoluteSum += error;
          squaredSum += error * error;
          summary.maxAbsCodeError = std::max(summary.maxAbsCodeError, error);
          if (error == 0.0)
            ++summary.exactCodeMatches;
          if (error > Q4_MAX_CODE_ERROR)
            ++summary.toleranceExceedances;
        }
        pixelCsv << "pixel," << result.route << ',' << result.formatName << ',' << result.rangeName
                 << ',' << x << ',' << y << ','
                 << (logicalChannel == 0   ? "R"
                     : logicalChannel == 1 ? "G"
                     : logicalChannel == 2 ? "B"
                                           : "A")
                 << ',' << std::setprecision(9) << linear << ',' << static_cast<unsigned>(expected)
                 << ',' << static_cast<unsigned>(actual) << ',' << error << ','
                 << (logicalChannel < 3 && unclampedCode < low ? 1 : 0) << ','
                 << (logicalChannel < 3 && unclampedCode > high ? 1 : 0) << ','
                 << (logicalChannel == 3 ? 255 : static_cast<int>(low)) << ','
                 << (logicalChannel == 3 ? 255 : static_cast<int>(high)) << '\n';
      }
    }
  }
  if (summary.rgbComponents != 0)
  {
    summary.meanAbsCodeError = absoluteSum / static_cast<double>(summary.rgbComponents);
    summary.rmsCodeError = std::sqrt(squaredSum / static_cast<double>(summary.rgbComponents));
  }
  if (result.route == "native_sdr_direct")
  {
    const auto actualAtSource = [&](uint32_t x, uint32_t sourceY, uint32_t logicalChannel)
    {
      const uint32_t outputY = HEIGHT - 1U - sourceY;
      const std::size_t offset = (static_cast<std::size_t>(outputY) * WIDTH + x) * 4;
      const uint32_t storedChannel = result.formatName == "BGRA8_UNORM" && logicalChannel == 0 ? 2
                                     : result.formatName == "BGRA8_UNORM" && logicalChannel == 2
                                         ? 0
                                         : logicalChannel;
      return result.actual[offset + storedChannel];
    };
    const uint8_t expectedBlack = limited ? 16 : 0;
    const uint8_t expectedWhite = limited ? 235 : 255;
    for (uint32_t channel = 0; channel < 3; ++channel)
      EXPECT_EQ(actualAtSource(0, HEIGHT - 1, channel), expectedBlack)
          << result.formatName << ' ' << result.rangeName << " black code";
    EXPECT_EQ(actualAtSource(16, HEIGHT - 1, 0), expectedWhite)
        << result.formatName << ' ' << result.rangeName << " nominal white code";
    EXPECT_EQ(actualAtSource(0, HEIGHT - 1, 3), 255U);

    // The synthetic ramp samples a fixed 2x2 dither phase at each even x. Its output codes
    // must remain monotonic from near black through reference white; each adjacent sample
    // uses the same spatial dither offset.
    uint8_t previous{};
    bool first = true;
    for (uint32_t x = 2; x <= 16; x += 2)
    {
      const auto code = actualAtSource(x, HEIGHT - 8, 0);
      if (!first)
      {
        EXPECT_GE(code, previous) << result.formatName << ' ' << result.rangeName
                                  << " monotonic encoded ramp at x=" << x;
      }
      previous = code;
      first = false;
    }
    constexpr std::array<double, 4> phases{-0.5, 0.0, 0.25, -0.25};
    for (uint32_t sourceY = 0; sourceY < 2; ++sourceY)
      for (uint32_t sourceX = 0; sourceX < 2; ++sourceX)
      {
        const std::size_t phase = ((sourceY & 1U) << 1U) | (sourceX & 1U);
        EXPECT_DOUBLE_EQ(Q4Dither(sourceX, sourceY), phases[phase]);
        const uint32_t outputY = HEIGHT - 1U - sourceY;
        const std::size_t offset = (static_cast<std::size_t>(outputY) * WIDTH + sourceX) * 4;
        const uint32_t storedRed = result.formatName == "BGRA8_UNORM" ? 2 : 0;
        EXPECT_EQ(result.actual[offset + storedRed], reference[offset + storedRed]);
      }
  }
  WriteRaw(outputDirectory / ("q4-" + result.route + "-" + result.formatName + "-" +
                              result.rangeName + "-gpu-encoded.raw"),
           result.actual);
  WriteRaw(outputDirectory / ("q4-" + result.route + "-" + result.formatName + "-" +
                              result.rangeName + "-independent-reference.raw"),
           reference);
  return summary;
}

bool Q4RunRoute(const std::string& route,
                const std::vector<uint16_t>& sourceHalf,
                VulkanDevice& device,
                VulkanCommandPool& commands,
                VulkanCompletionAuthority& completion,
                const GraphicsExecutionContextIdentity& context,
                std::ofstream& pixelCsv,
                const std::filesystem::path& outputDirectory,
                std::vector<Q4CaseSummary>& summaries,
                std::string& failure)
{
  const auto sourceUsage = VulkanGuiWorkingTargetContract::USAGE | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  auto sourceTarget = Q4CreateImageTarget(device, commands, completion, context,
                                          VulkanGuiWorkingTargetContract::FORMAT, sourceUsage);
  VulkanCompletionToken sourceToken;
  VulkanGpuCompletionDependency sourceDependency;
  if (!sourceTarget || !Q4UploadSource(*sourceTarget, commands, completion, context, sourceHalf,
                                       sourceToken, sourceDependency))
  {
    failure = "could not create/upload the qualified RGBA16F linear BT.709 source target";
    return false;
  }
  std::vector<std::unique_ptr<VulkanOffscreenTarget>> sourceTargets;
  sourceTargets.emplace_back(std::move(sourceTarget));
  VulkanCompositionTargetPool sourcePool(std::move(sourceTargets), completion, context,
                                         {WIDTH, HEIGHT},
                                         VulkanCompositionWorkingMode::SDR_LINEAR_BT709, 4101);
  if (sourcePool.SlotCount() != 1 || !sourcePool.HasFreeTarget())
  {
    failure = "qualified source composition target pool is invalid";
    return false;
  }
  VulkanCompositionTargetLease sourceLease;
  if (sourcePool.Acquire(sourceLease) != VulkanCompositionTargetPoolStatus::ACQUIRED ||
      sourceLease.MarkPending(sourceToken, sourceDependency) !=
          VulkanCompositionTargetPoolStatus::PENDING)
  {
    failure = "uploaded source could not enter the production completion/publication lifecycle";
    return false;
  }
  const auto sourceDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  VulkanCompositionTargetPoolStatus sourceStatus = VulkanCompositionTargetPoolStatus::PENDING;
  while (sourceStatus == VulkanCompositionTargetPoolStatus::PENDING &&
         std::chrono::steady_clock::now() < sourceDeadline)
  {
    sourceStatus = sourcePool.Poll();
    if (sourceStatus == VulkanCompositionTargetPoolStatus::PENDING)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (sourceStatus != VulkanCompositionTargetPoolStatus::COMPLETE)
  {
    failure = "uploaded source target did not reach exact COMPLETE publication";
    return false;
  }

  for (const VkFormat format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
  {
    Q4DescriptorLayoutCleanup layoutCleanup{device.Get()};
    auto pipelineResult = CreateVulkanSdrOutputPipeline(device, format);
    layoutCleanup.layout = pipelineResult.descriptorLayout;
    if (!pipelineResult.pipeline || pipelineResult.descriptorLayout == VK_NULL_HANDLE)
    {
      failure =
          "production Vulkan SDR output pipeline creation failed for an advertised 8-bit format";
      return false;
    }
    const std::string formatName =
        format == VK_FORMAT_R8G8B8A8_UNORM ? "RGBA8_UNORM" : "BGRA8_UNORM";
    const auto sourceObservation = sourcePool.ObservePreparation();
    if (!sourceObservation || !sourceObservation->IsValid())
    {
      failure = "completed source target did not retain its exact preparation identity";
      return false;
    }
    uint64_t rangeIndex{};
    for (const auto range :
         {KODI::VIDEO::OutputColorRange::FULL, KODI::VIDEO::OutputColorRange::LIMITED})
    {
      std::optional<Q4EncodedCase> firstExecution;
      Q4CaseSummary summary;
      for (uint32_t repeat = 0; repeat < 2; ++repeat)
      {
        // Readback leaves its image in TRANSFER_SRC_OPTIMAL, so the second execution gets a
        // fresh target while using the identical input, pipeline, format and range.
        const VkImageUsageFlags outputUsage =
            VULKAN_OUTPUT_TARGET_REQUIRED_USAGE | VK_IMAGE_USAGE_SAMPLED_BIT;
        auto outputTarget =
            Q4CreateImageTarget(device, commands, completion, context, format, outputUsage);
        if (!outputTarget)
        {
          failure = "could not allocate production SDR output target";
          return false;
        }
        std::vector<std::unique_ptr<VulkanOffscreenTarget>> outputTargets;
        outputTargets.emplace_back(std::move(outputTarget));
        VulkanOutputTargetPool outputPool(
            std::move(outputTargets), completion, context, {WIDTH, HEIGHT}, format,
            5101 + static_cast<uint64_t>(format == VK_FORMAT_B8G8R8A8_UNORM) * 100 +
                rangeIndex * 2 + repeat);
        if (!outputPool.IsValid())
        {
          failure = "production SDR output target pool is invalid";
          return false;
        }
        auto encoded = Q4ExecuteProductionOutput(
            route, sourceHalf, format, range, device, commands, completion, sourcePool, sourceLease,
            sourceDependency, outputPool, *pipelineResult.pipeline, pipelineResult.descriptorLayout,
            context, failure);
        if (!encoded)
          return false;
        encoded->formatName = formatName;
        const auto sourceState = sourcePool.ObserveSlot(0);
        if (!sourceLease.IsValid() || !sourceState ||
            sourceState->state != VulkanCompositionTargetSlotState::COMPLETE ||
            !sourceState->producerComplete || sourceState->dependentReadReserved ||
            sourceState->dependentReadSubmitted)
        {
          failure = "source target did not return to COMPLETE after dependent-read completion";
          return false;
        }
        if (outputPool.HasOutstandingOwnership())
        {
          failure = "output pool retained a lease after readback completion";
          return false;
        }
        if (repeat == 0)
        {
          firstExecution = std::move(encoded);
          summary = Q4CompareAndWrite(*firstExecution, pixelCsv, outputDirectory);
        }
        else
        {
          summary.repeatExact = firstExecution && encoded->actual == firstExecution->actual;
          EXPECT_TRUE(summary.repeatExact)
              << route << ' ' << formatName << ' '
              << (range == KODI::VIDEO::OutputColorRange::FULL ? "FULL" : "LIMITED")
              << " repeated execution changed encoded pixels";
          WriteRaw(outputDirectory /
                       ("q4-" + route + "-" + formatName + "-" +
                        (range == KODI::VIDEO::OutputColorRange::FULL ? "FULL" : "LIMITED") +
                        "-repeat-2-gpu-encoded.raw"),
                   encoded->actual);
        }
      }
      summaries.emplace_back(std::move(summary));
      ++rangeIndex;
    }
  }
  if (sourceLease.ReleaseCompleted() != VulkanCompositionTargetPoolStatus::ACQUIRED)
  {
    failure = "completed source lease did not release cleanly after all output cases";
    return false;
  }
  return true;
}
} // namespace

TEST(LibplaceboHdrSdrPixelQualification,
     ProductionVulkanSdrOutputExecutorMatchesIndependentBt1886RangeDitherAndClipReference)
{
  const char* q3InputEnv = std::getenv("KODI_Q4_Q3_INPUT_RAW");
  const char* outputEnv = std::getenv("KODI_Q4_OUTPUT_DIR");
  if (q3InputEnv == nullptr || *q3InputEnv == '\0' || outputEnv == nullptr || *outputEnv == '\0')
    GTEST_SKIP()
        << "Set KODI_Q4_Q3_INPUT_RAW and KODI_Q4_OUTPUT_DIR for the production GPU qualification";

  const std::filesystem::path q3Input(q3InputEnv);
  const std::filesystem::path outputDirectory(outputEnv);
  std::filesystem::create_directories(outputDirectory);
  ASSERT_EQ(std::filesystem::file_size(q3Input), Q4_COMPONENTS * sizeof(float));
  std::vector<float> q3Pixels(Q4_COMPONENTS);
  {
    std::ifstream input(q3Input, std::ios::binary);
    ASSERT_TRUE(input.good());
    input.read(reinterpret_cast<char*>(q3Pixels.data()),
               static_cast<std::streamsize>(q3Pixels.size() * sizeof(float)));
    ASSERT_TRUE(input.good() || input.eof());
    ASSERT_EQ(input.gcount(), static_cast<std::streamsize>(q3Pixels.size() * sizeof(float)));
  }
  ASSERT_TRUE(std::all_of(q3Pixels.begin(), q3Pixels.end(),
                          [](float pixel) { return std::isfinite(pixel); }));
  const auto q3Half = Q4PackHalf(q3Pixels);
  const auto nativePixels = Q4NativeSdrFixture();
  const auto nativeHalf = Q4PackHalf(nativePixels);
  WriteRaw(outputDirectory / "q4-q3-production-input-rgba32f-linear-bt709.raw", q3Pixels);
  WriteRaw(outputDirectory / "q4-q3-production-input-rgba16f-as-submitted.raw", q3Half);
  WriteRaw(outputDirectory / "q4-native-sdr-direct-input-rgba16f-as-submitted.raw", nativeHalf);

  const auto countOverOneRgb = [](const std::vector<float>& pixels)
  {
    uint64_t count{};
    for (std::size_t offset = 0; offset < pixels.size(); offset += 4)
      for (std::size_t channel = 0; channel < 3; ++channel)
        count += pixels[offset + channel] > 1.0F ? 1U : 0U;
    return count;
  };
  float q3Max{};
  for (std::size_t offset = 0; offset < q3Pixels.size(); offset += 4)
    for (std::size_t channel = 0; channel < 3; ++channel)
      q3Max = std::max(q3Max, q3Pixels[offset + channel]);
  const float q3HalfMax = *std::max_element(q3Half.begin(), q3Half.end(), [](uint16_t a, uint16_t b)
                                            { return Q4HalfToFloat(a) < Q4HalfToFloat(b); });
  const float q3HalfMaxValue = Q4HalfToFloat(q3HalfMax);
  // Q3's production output depends on the installed libplacebo's tone and gamut mapping, so
  // it is recorded in the execution metadata rather than fingerprinted here. Clip coverage
  // is owned by Q4's own native fixture, which always carries above-white and below-black
  // components independently of Q3.
  const auto countBelowZeroRgb = [](const std::vector<float>& pixels)
  {
    uint64_t count{};
    for (std::size_t offset = 0; offset < pixels.size(); offset += 4)
      for (std::size_t channel = 0; channel < 3; ++channel)
        count += pixels[offset + channel] < 0.0F ? 1U : 0U;
    return count;
  };
  EXPECT_GT(countOverOneRgb(nativePixels), 0U)
      << "the native fixture must exercise high clipping";
  EXPECT_GT(countBelowZeroRgb(nativePixels), 0U)
      << "the native fixture must exercise low clipping";

  pl_log log = pl_log_create(PL_API_VER, nullptr);
  ASSERT_NE(log, nullptr);
  VkPhysicalDeviceVulkan12Features requested12{};
  requested12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  requested12.timelineSemaphore = VK_TRUE;
  VkPhysicalDeviceVulkan13Features requested13{};
  requested13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  requested13.dynamicRendering = VK_TRUE;
  requested12.pNext = &requested13;
  VkPhysicalDeviceFeatures2 requestedFeatures{};
  requestedFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  requestedFeatures.pNext = &requested12;
  auto vkParams = pl_vulkan_default_params;
  vkParams.allow_software = true;
  vkParams.async_transfer = false;
  vkParams.async_compute = false;
  vkParams.features = &requestedFeatures;
  pl_vulkan vulkan = pl_vulkan_create(log, &vkParams);
  if (!vulkan)
  {
    pl_log_destroy(&log);
    GTEST_SKIP() << "No usable Vulkan device; use Mesa lavapipe VK_ICD_FILENAMES";
  }

  bool q4GpuPassed = false;
  std::vector<Q4CaseSummary> summaries;
  std::ofstream pixelCsv(outputDirectory / "kodi-hdr-to-sdr-q4-output-pixels-20261117.csv");
  ASSERT_TRUE(pixelCsv.good());
  pixelCsv
      << "record_type,route,format,range,x,y,channel,linear_input_half,expected_code,actual_code,"
         "abs_error_codes,clipped_low,clipped_high,legal_min,legal_max\n";
  std::ofstream execution(outputDirectory / "q4-gpu-execution-metadata.txt");
  ASSERT_TRUE(execution.good());
  execution << "Q4 production Vulkan SDR output executor qualification\n"
            << "Q3 input: " << q3Input << "\n"
            << "Q3 input dimensions: " << WIDTH << 'x' << HEIGHT << " RGBA32F linear BT.709\n"
            << "Production source target: VK_FORMAT_R16G16B16A16_SFLOAT\n"
            << "Q3 RGB components > 1.0: " << countOverOneRgb(q3Pixels) << "\n"
            << "Q3 maximum original component: " << std::setprecision(9) << q3Max << "\n"
            << "Q3 maximum submitted half component: " << q3HalfMaxValue << "\n"
            << "Output extent: " << WIDTH << 'x' << HEIGHT << "\n"
            << "Transfer: independent BT.1886 inverse, LB=0.001, LW=1.0, gamma=2.4\n"
            << "Reference white: 203 nits per unit; metadata, does not rescale source samples\n"
            << "Declared tolerance: <= 1 integer output code value per RGB component\n";

  {
    OfflineBackend backendOwner{log, vulkan};
    const auto context = backendOwner.context;
    VkPhysicalDeviceProperties physicalProperties{};
    vkGetPhysicalDeviceProperties(vulkan->phys_device, &physicalProperties);
    execution << "Vulkan device: " << physicalProperties.deviceName << "\n"
              << "Vulkan API version: " << VK_VERSION_MAJOR(vulkan->api_version) << '.'
              << VK_VERSION_MINOR(vulkan->api_version) << '.'
              << VK_VERSION_PATCH(vulkan->api_version) << "\n"
              << "Enabled timeline semaphore: "
              << (Q4HasEnabledTimelineSemaphore(vulkan->features) ? "yes" : "no") << "\n"
              << "Enabled dynamic rendering: "
              << (Q4HasEnabledDynamicRendering(vulkan->features) ? "yes" : "no") << "\n";
    if (!Q4HasEnabledTimelineSemaphore(vulkan->features) ||
        !Q4HasEnabledDynamicRendering(vulkan->features) || vulkan->api_version < VK_API_VERSION_1_3)
    {
      execution << "GPU qualification incomplete: Vulkan timeline semaphore/dynamic rendering was "
                   "not enabled.\n";
    }
    else
    {
      VkQueue graphicsQueue{};
      vkGetDeviceQueue(vulkan->device, vulkan->queue_graphics.index, 0, &graphicsQueue);
      if (graphicsQueue == VK_NULL_HANDLE)
      {
        execution << "GPU qualification incomplete: libplacebo graphics queue unavailable.\n";
      }
      else
      {
        const VulkanDynamicRenderingCommands renderingCommands{
            reinterpret_cast<PFN_vkCmdBeginRendering>(
                vkGetDeviceProcAddr(vulkan->device, "vkCmdBeginRendering")),
            reinterpret_cast<PFN_vkCmdEndRendering>(
                vkGetDeviceProcAddr(vulkan->device, "vkCmdEndRendering"))};
        VulkanDeviceQueueFamily queueFamily;
        queueFamily.familyIndex = vulkan->queue_graphics.index;
        queueFamily.physicalQueueCount = vulkan->queue_graphics.count;
        queueFamily.createdQueueCount = 1;
        queueFamily.queueFlags = VK_QUEUE_GRAPHICS_BIT;
        queueFamily.createdQueues.push_back(graphicsQueue);
        std::vector<VulkanDeviceQueueFamily> queueFamilies;
        queueFamilies.push_back(std::move(queueFamily));
        VulkanDevice device(vulkan->instance, vulkan->phys_device, vulkan->device, nullptr,
                            vulkan->queue_graphics.index, vulkan->queue_graphics.index,
                            graphicsQueue, graphicsQueue, context, {}, UINT64_MAX,
                            renderingCommands, vulkan->api_version, vkDeviceWaitIdle, {},
                            std::move(queueFamilies));
        const VulkanQueueCoordinate queue{vulkan->queue_graphics.index, 0};
        VulkanCompletionAuthority completion(device.Get(), device.QueueAuthority(), context, queue);
        if (completion.Initialize() != VulkanCompletionCreateStatus::SUCCESS)
        {
          execution
              << "GPU qualification incomplete: Kodi completion authority initialization failed.\n";
        }
        else
        {
          VulkanCommandPool commands(device.Get(), device.QueueAuthority(), context, queue, 8, {});
          if (commands.Initialize() != VulkanCommandPoolCreateStatus::SUCCESS)
            execution << "GPU qualification incomplete: Kodi command pool initialization failed.\n";
          else
          {
            const auto unsupportedTenBit =
                CreateVulkanSdrOutputPipeline(device, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
            EXPECT_FALSE(unsupportedTenBit.pipeline)
                << "The current SDR output executor must reject unsupported 10-bit targets";

            std::string failure;
            const bool q3Passed =
                Q4RunRoute("hdr10_to_sdr_q3", q3Half, device, commands, completion, context,
                           pixelCsv, outputDirectory, summaries, failure);
            if (!q3Passed)
              execution << "Q3-input GPU run failed: " << failure << "\n";
            else
            {
              failure.clear();
              const bool nativePassed =
                  Q4RunRoute("native_sdr_direct", nativeHalf, device, commands, completion, context,
                             pixelCsv, outputDirectory, summaries, failure);
              if (!nativePassed)
                execution << "Native SDR direct GPU run failed: " << failure << "\n";
              else
              {
                q4GpuPassed = true;
                execution << "Production VulkanSdrOutputExecutor executed and completed for both "
                             "input routes.\n"
                          << "Formats: VK_FORMAT_R8G8B8A8_UNORM and VK_FORMAT_B8G8R8A8_UNORM.\n"
                          << "Ranges: FULL and LIMITED (16..235 for 8-bit limited RGB).\n"
                          << "Readback: exact completed output lease, shader-read -> transfer-src "
                             "barrier,\n"
                          << "image-to-host-buffer copy, transfer-to-host barrier, completion "
                             "token poll,\n"
                          << "non-coherent invalidation when required. No device-wide idle wait.\n"
                          << "Executor/readback timeline values and exact output target handles "
                             "are in the aggregate CSV.\n";
              }
            }
          }
        }
      }
    }
  }
  pl_vulkan_destroy(&vulkan);
  pl_log_destroy(&log);
  pixelCsv.flush();
  execution.flush();
  ASSERT_TRUE(q4GpuPassed)
      << "Q4 requires actual production Vulkan GPU execution and readback; see "
      << (outputDirectory / "q4-gpu-execution-metadata.txt");

  std::ofstream results(outputDirectory / "kodi-hdr-to-sdr-q4-output-results-20261117.csv");
  ASSERT_TRUE(results.good());
  results << "record_type,route,format,range,pixels,rgb_components,exact_code_matches,mean_abs_"
             "code_error,"
             "max_abs_code_error,rms_code_error,tolerance_exceedances,clipped_low,clipped_high,"
             "out_of_range_codes,non_finite_inputs,repeat_exact,render_timeline,readback_timeline,"
             "output_pool_generation,output_slot,output_slot_generation,output_target_generation,"
             "output_image_generation,execution_context_generation\n";
  for (const auto& summary : summaries)
  {
    results << "aggregate," << summary.route << ',' << summary.formatName << ','
            << summary.rangeName << ',' << summary.pixels << ',' << summary.rgbComponents << ','
            << summary.exactCodeMatches << ',' << std::setprecision(10) << summary.meanAbsCodeError
            << ',' << summary.maxAbsCodeError << ',' << summary.rmsCodeError << ','
            << summary.toleranceExceedances << ',' << summary.clippedLow << ','
            << summary.clippedHigh << ',' << summary.outOfRangeCodes << ','
            << summary.nonFiniteInputs << ',' << (summary.repeatExact ? 1 : 0) << ','
            << summary.renderTimeline << ',' << summary.readbackTimeline << ','
            << summary.output.poolGeneration << ',' << summary.output.slot << ','
            << summary.output.slotGeneration << ',' << summary.output.targetGeneration << ','
            << summary.output.imageGeneration << ','
            << summary.output.executionContext.contextGeneration << '\n';
    EXPECT_LE(summary.maxAbsCodeError, Q4_MAX_CODE_ERROR)
        << summary.route << ' ' << summary.formatName << ' ' << summary.rangeName;
    EXPECT_EQ(summary.toleranceExceedances, 0U);
    EXPECT_EQ(summary.outOfRangeCodes, 0U);
    EXPECT_EQ(summary.nonFiniteInputs, 0U);
    EXPECT_TRUE(summary.repeatExact);
    EXPECT_GT(summary.exactCodeMatches, 0U);
  }
  EXPECT_EQ(summaries.size(), 8U);
}
