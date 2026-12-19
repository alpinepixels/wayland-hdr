/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecFFmpeg.h"

#include "DVDCodecs/DVDCodecs.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDStreamInfo.h"
#include "FFmpegVideoPacket.h"
#include "FFmpegVideoPacketProvenance.h"
#include "VaapiSettingsPolicy.h"
#if defined(HAVE_LIBVA)
#include "VAAPI.h"
#endif
#include "VideoColorStateFFmpeg.h"
#include "VideoDecodeOverride.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "utils/VideoDiagnosticControl.h"
#ifdef HAVE_LIBPOSTPROC
#include "DVDVideoPPFFmpeg.h"
#endif
#include "ServiceBroker.h"
#include "cores/FFmpeg.h"
#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "rendering/vulkan/VulkanBackendLease.h"
#include "rendering/vulkan/decode/VulkanDecodeBridge.h"
#include "rendering/vulkan/decode/VulkanDecodeCapability.h"
#include "rendering/vulkan/decode/VulkanDecodedPicture.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoSettings.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/CPUInfo.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#ifdef HAVE_LIBPLACEBO
#include <libplacebo/colorspace.h>
#include <libplacebo/utils/dolbyvision.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <sstream>
#include <tuple>

extern "C"
{
#include <libavcodec/defs.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/video_enc_params.h>
}

#ifndef TARGET_POSIX
#define RINT(x) ((x) >= 0 ? ((int)((x) + 0.5)) : ((int)((x) - 0.5)))
#else
#include <math.h>
#define RINT lrint
#endif

enum DecoderState
{
  STATE_NONE,
  STATE_SW_SINGLE,
  STATE_HW_SINGLE,
  STATE_HW_FAILED,
  STATE_SW_MULTI
};

enum EFilterFlags
{
  FILTER_NONE = 0x0,
  FILTER_DEINTERLACE_BWDIF = 0x1, //< use first deinterlace mode
  FILTER_DEINTERLACE_ANY = 0xf, //< use any deinterlace mode
  FILTER_DEINTERLACE_FLAGGED = 0x10, //< only deinterlace flagged frames
  FILTER_DEINTERLACE_HALFED = 0x20, //< do half rate deinterlacing
  FILTER_ROTATE = 0x40, //< rotate image according to the codec hints
};

struct VulkanDecodeSession
{
  ~VulkanDecodeSession() { av_buffer_unref(&deviceRef); }

  std::optional<KODI::RENDERING::VULKAN::VulkanBackendLease> lease;
  std::unique_ptr<KODI::RENDERING::VULKAN::DECODE::VulkanDecodeBridge> bridge;
  KODI::RENDERING::VULKAN::DECODE::VulkanVideoCodec codec{
      KODI::RENDERING::VULKAN::DECODE::VulkanVideoCodec::UNKNOWN};
  // Retained owner used to identify the VD3 ref even if another hwaccel
  // replaces AVCodecContext::hw_device_ctx during format negotiation.
  AVBufferRef* deviceRef{};
  bool eligible{};
  bool selected{};
  bool selectedFormatLogged{};
  std::string lastVd5SourceConfiguration;
  // Controlled evidence injection for GetFormat integration tests. Production sessions leave
  // this unset and query the Vulkan device retained by lease.
  std::optional<KODI::RENDERING::VULKAN::DECODE::VulkanH264ProfileStatus>
      h264ProfileStatusForTesting;
};

namespace
{
const char* Vd5SourceLayoutName(KODI::VIDEO::VideoSourceLayoutKind kind)
{
  using enum KODI::VIDEO::VideoSourceLayoutKind;
  switch (kind)
  {
    case UNKNOWN: return "UNKNOWN";
    case SOFTWARE_PLANES: return "SOFTWARE_PLANES";
    case HARDWARE_PLANES: return "HARDWARE_PLANES";
    case PLATFORM_OPAQUE: return "PLATFORM_OPAQUE";
  }
  return "UNKNOWN";
}

const char* Vd5ScanName(KODI::VIDEO::VideoSourceScanType scan)
{
  using enum KODI::VIDEO::VideoSourceScanType;
  switch (scan)
  {
    case UNKNOWN: return "UNKNOWN";
    case PROGRESSIVE: return "PROGRESSIVE";
    case INTERLACED: return "INTERLACED";
  }
  return "UNKNOWN";
}

void RetireVulkanDecodeSessionForFallback(AVCodecContext* avctx,
                                          std::unique_ptr<VulkanDecodeSession>& session) noexcept
{
  if (!session)
    return;
  if (avctx)
  {
    (void)KODI::RENDERING::VULKAN::DECODE::ReleaseVulkanDeviceRefIfOwned(&avctx->hw_device_ctx,
                                                                         session->deviceRef);
  }
  session.reset();
}
} // namespace

namespace
{
[[nodiscard]] std::optional<KODI::RENDERING::VULKAN::VulkanBackendLease>
AcquireCanonicalVulkanLease(std::string& error)
{
  auto* renderSystem = dynamic_cast<KODI::RENDERING::VULKAN::CRenderSystemVulkan*>(
      CServiceBroker::GetRenderSystem());
  if (!renderSystem || !renderSystem->RuntimeBundle())
  {
    error = "canonical Vulkan runtime is unavailable";
    return std::nullopt;
  }
  return KODI::RENDERING::VULKAN::VulkanBackendLease::Acquire(*renderSystem->RuntimeBundle(),
                                                              error);
}

[[nodiscard]] bool PackedP7PacketDiagnosticsEnabled()
{
  return false;
}

[[nodiscard]] int HvccNalLengthSize(const AVCodecParameters* parameters)
{
  if (!parameters || !parameters->extradata || parameters->extradata_size < 22 ||
      parameters->extradata[0] != 1)
  {
    return 0;
  }
  return (parameters->extradata[21] & 0x03) + 1;
}

[[nodiscard]] std::string DescribeHevcPacketNals(const AVPacket& packet, int nalLengthSize)
{
  std::ostringstream vcl;
  std::ostringstream wrappedElVcl;
  bool firstVcl = true;
  bool firstWrappedVcl = true;
  int nalCount = 0;
  int rpuCount = 0;

  auto appendNal = [](std::ostringstream& stream, bool& first, const uint8_t* data,
                      int size) {
    if (!data || size < 2)
      return;
    const int type = (data[0] >> 1) & 0x3f;
    if (type > 31)
      return;
    const int layerId = ((data[0] & 0x01) << 5) | ((data[1] >> 3) & 0x1f);
    if (!first)
      stream << ',';
    stream << type << ':' << layerId;
    first = false;
  };

  const uint8_t* cursor = packet.data;
  const uint8_t* const end = packet.data + packet.size;
  while (cursor && cursor < end)
  {
    int payloadSize = 0;
    if (nalLengthSize > 0)
    {
      if (end - cursor < nalLengthSize)
        break;
      for (int index = 0; index < nalLengthSize; ++index)
        payloadSize = (payloadSize << 8) | cursor[index];
      cursor += nalLengthSize;
      if (payloadSize < 0 || end - cursor < payloadSize)
        break;
    }
    else
    {
      const uint8_t* start = cursor;
      while (start + 3 < end &&
             !(start[0] == 0 && start[1] == 0 && (start[2] == 1 ||
                                                   (start + 3 < end && start[2] == 0 &&
                                                    start[3] == 1))))
        ++start;
      if (start + 3 >= end)
        break;
      cursor = start + (start[2] == 1 ? 3 : 4);
      const uint8_t* next = cursor;
      while (next + 3 < end &&
             !(next[0] == 0 && next[1] == 0 && (next[2] == 1 ||
                                                (next + 3 < end && next[2] == 0 &&
                                                 next[3] == 1))))
        ++next;
      payloadSize = static_cast<int>(next - cursor);
    }

    if (payloadSize >= 2)
    {
      ++nalCount;
      appendNal(vcl, firstVcl, cursor, payloadSize);
      const int type = (cursor[0] >> 1) & 0x3f;
      if (type == 62)
        ++rpuCount;
      // dovi_split identifies UNSPEC63 as the packed outer wrapper and
      // removes these two bytes before feeding the EL branch.
      if (type == 63 && payloadSize >= 4)
        appendNal(wrappedElVcl, firstWrappedVcl, cursor + 2, payloadSize - 2);
    }
    cursor += payloadSize;
  }

  std::ostringstream result;
  result << "size=" << packet.size << " nals=" << nalCount << " rpuNals=" << rpuCount
         << " vcl=[" << vcl.str() << "] wrappedElVcl=[" << wrappedElVcl.str() << ']';
  return result.str();
}

void LogPackedP7PacketNals(const char* branch,
                           const SourceContributorIdentity& identity,
                           const AVPacket& packet,
                           int nalLengthSize)
{
  if (!PackedP7PacketDiagnosticsEnabled())
    return;
  KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG, "PLAYBACK-P7 {}-au identity={}:{} {}", branch,
                            identity.packetSequence, identity.timelineGeneration,
                            DescribeHevcPacketNals(packet, nalLengthSize));
}
} // unnamed namespace

//------------------------------------------------------------------------------
// Video Buffers
//------------------------------------------------------------------------------

class CVideoBufferFFmpeg : public CVideoBuffer
{
public:
  CVideoBufferFFmpeg(IVideoBufferPool& pool, int id);
  ~CVideoBufferFFmpeg() override;
  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override;
  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override;

  void SetRef(AVFrame* frame);
  void Unref();

protected:
  AVFrame* m_pFrame;
};

CVideoBufferFFmpeg::CVideoBufferFFmpeg(IVideoBufferPool& pool, int id) : CVideoBuffer(id)
{
  m_pFrame = av_frame_alloc();
}

CVideoBufferFFmpeg::~CVideoBufferFFmpeg()
{
  av_frame_free(&m_pFrame);
}

void CVideoBufferFFmpeg::GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES])
{
  planes[0] = m_pFrame->data[0];
  planes[1] = m_pFrame->data[1];
  planes[2] = m_pFrame->data[2];
}

void CVideoBufferFFmpeg::GetStrides(int (&strides)[YuvImage::MAX_PLANES])
{
  strides[0] = m_pFrame->linesize[0];
  strides[1] = m_pFrame->linesize[1];
  strides[2] = m_pFrame->linesize[2];
}

void CVideoBufferFFmpeg::SetRef(AVFrame* frame)
{
  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, frame);
  m_pixFormat = (AVPixelFormat)m_pFrame->format;
}

void CVideoBufferFFmpeg::Unref()
{
  av_frame_unref(m_pFrame);
}

//------------------------------------------------------------------------------

class CVideoBufferPoolFFmpeg : public IVideoBufferPool
{
public:
  ~CVideoBufferPoolFFmpeg() override;
  void Return(int id) override;
  CVideoBuffer* Get() override;

protected:
  CCriticalSection m_critSection;
  std::vector<CVideoBufferFFmpeg*> m_all;
  std::deque<int> m_used;
  std::deque<int> m_free;
};

CVideoBufferPoolFFmpeg::~CVideoBufferPoolFFmpeg()
{
  for (auto buf : m_all)
  {
    delete buf;
  }
}

CVideoBuffer* CVideoBufferPoolFFmpeg::Get()
{
  std::unique_lock lock(m_critSection);

  CVideoBufferFFmpeg* buf = nullptr;
  if (!m_free.empty())
  {
    int idx = m_free.front();
    m_free.pop_front();
    m_used.push_back(idx);
    buf = m_all[idx];
  }
  else
  {
    int id = m_all.size();
    buf = new CVideoBufferFFmpeg(*this, id);
    m_all.push_back(buf);
    m_used.push_back(id);
  }

  buf->Acquire(GetPtr());
  return buf;
}

void CVideoBufferPoolFFmpeg::Return(int id)
{
  std::unique_lock lock(m_critSection);

  m_all[id]->Unref();
  auto it = m_used.begin();
  while (it != m_used.end())
  {
    if (*it == id)
    {
      m_used.erase(it);
      break;
    }
    else
      ++it;
  }
  m_free.push_back(id);
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

CDVDVideoCodecFFmpeg::CDropControl::CDropControl()
{
  Reset(true);
}

void CDVDVideoCodecFFmpeg::CDropControl::Reset(bool init)
{
  m_lastPTS = AV_NOPTS_VALUE;

  if (init || m_state != VALID)
  {
    m_count = 0;
    m_diffPTS = 0;
    m_state = INIT;
  }
}

void CDVDVideoCodecFFmpeg::CDropControl::Process(int64_t pts, bool drop)
{
  if (m_state == INIT)
  {
    if (pts != AV_NOPTS_VALUE && m_lastPTS != AV_NOPTS_VALUE)
    {
      m_diffPTS += pts - m_lastPTS;
      m_count++;
    }
    if (m_count > 10)
    {
      m_diffPTS = m_diffPTS / m_count;
      if (m_diffPTS > 0)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: calculated diff time: {}",
                  m_diffPTS);
        m_state = CDropControl::VALID;
        m_count = 0;
      }
    }
  }
  else if (m_state == VALID && !drop)
  {
    if (std::abs(pts - m_lastPTS - m_diffPTS) > m_diffPTS * 0.2)
    {
      m_count++;
      if (m_count > 5)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: lost diff");
        Reset(true);
      }
    }
    else
      m_count = 0;
  }
  m_lastPTS = pts;
}

enum AVPixelFormat CDVDVideoCodecFFmpeg::GetFormat(struct AVCodecContext* avctx,
                                                   const AVPixelFormat* fmt)
{
  ICallbackHWAccel* cb = static_cast<ICallbackHWAccel*>(avctx->opaque);
  CDVDVideoCodecFFmpeg* ctx = dynamic_cast<CDVDVideoCodecFFmpeg*>(cb);
  const auto appParams = CServiceBroker::GetAppParams();
  const auto decodeOverride =
      ctx ? ctx->GetPlaybackDecodePreference()
          : (appParams ? appParams->GetDecodeOverride() : StartupDecodeOverride::AUTO);
  const bool forcedHardwareDecode =
      KODI::VIDEO::DECODE::RequiresExactHardwareCandidate(decodeOverride);

  const auto defaultGetFormatWithoutVulkan = [avctx, fmt]()
  {
    if (!fmt)
      return AV_PIX_FMT_NONE;
    bool hasVulkan = false;
    for (auto format = fmt; *format != AV_PIX_FMT_NONE; ++format)
      hasVulkan = hasVulkan || *format == AV_PIX_FMT_VULKAN;
    if (!hasVulkan)
      return avcodec_default_get_format(avctx, fmt);
    std::vector<AVPixelFormat> fallbackFormats;
    for (auto format = fmt; *format != AV_PIX_FMT_NONE; ++format)
    {
      if (*format != AV_PIX_FMT_VULKAN)
        fallbackFormats.emplace_back(*format);
    }
    fallbackFormats.emplace_back(AV_PIX_FMT_NONE);
    return avcodec_default_get_format(avctx, fallbackFormats.data());
  };
  const auto defaultSoftwareFormat = [avctx, fmt]()
  {
    if (!fmt)
      return AV_PIX_FMT_NONE;
    std::vector<AVPixelFormat> formats;
    for (auto format = fmt; *format != AV_PIX_FMT_NONE; ++format)
    {
      const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(*format);
      if (descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0)
        formats.emplace_back(*format);
    }
    if (formats.empty())
      return AV_PIX_FMT_NONE;
    formats.emplace_back(AV_PIX_FMT_NONE);
    return avcodec_default_get_format(avctx, formats.data());
  };

  if (!ctx)
    return defaultGetFormatWithoutVulkan();

  const auto retireVulkanSession = [&]()
  { RetireVulkanDecodeSessionForFallback(avctx, ctx->m_vulkanDecodeSession); };

  if (!fmt || *fmt == AV_PIX_FMT_NONE)
  {
    retireVulkanSession();
    return AV_PIX_FMT_NONE;
  }

  const char* pixFmtName = av_get_pix_fmt_name(*fmt);

  ctx->m_processInfo.SetVideoDimensions(avctx->coded_width, avctx->coded_height);

  // Integrated playback uses C1's renderer-bound provisional resolver over the formats
  // FFmpeg actually offered. The returned order is independent of this array's order. This
  // admission attempt does not certify renderer import compatibility; the existing per-picture
  // renderer importer remains authoritative.
  if (ctx->m_integratedPlaybackSelection)
  {
    if (!ctx->m_graphicsSessionAuthority || !ctx->m_graphicsSession ||
        !ctx->m_graphicsSessionAuthority->IsCurrent(*ctx->m_graphicsSession))
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE renderer-session result=REJECTED reason=GRAPHICS_SESSION_STALE "
                "codec={}",
                avctx->codec_id);
      retireVulkanSession();
      return AV_PIX_FMT_NONE;
    }

    const auto containsFormat = [fmt](AVPixelFormat wanted)
    {
      for (auto offered = fmt; *offered != AV_PIX_FMT_NONE; ++offered)
        if (*offered == wanted)
          return true;
      return false;
    };
    const auto decoderName = [](StartupDecodeOverride backend)
    {
      switch (backend)
      {
        case StartupDecodeOverride::AUTO: return "AUTO";
        case StartupDecodeOverride::VULKAN: return "VULKAN_VIDEO";
        case StartupDecodeOverride::VAAPI: return "VAAPI";
        case StartupDecodeOverride::SOFTWARE: return "SOFTWARE";
      }
      return "INVALID";
    };

    if (ctx->m_selectedDecoderBackend)
    {
      if (containsFormat(ctx->m_selectedDecoderPixelFormat))
        return ctx->m_selectedDecoderPixelFormat;
      CLog::Log(LOGERROR,
                "VIDEO-DECODE renegotiation result=REJECTED reason=SELECTED_FORMAT_CHANGED "
                "selected={} codec={}",
                decoderName(*ctx->m_selectedDecoderBackend), avctx->codec_id);
      return AV_PIX_FMT_NONE;
    }

    const auto hwaccels = ctx->GetHardwareAccelIdsForFormat();
    // The dedicated registration path omits legacy saved-setting gates. The platform route and
    // committed session have already admitted this integrated-only callback.
    constexpr const char* integratedVaapiAccelId = "vaapi-integrated";
    const bool vaapiRegistered =
        std::find(hwaccels.begin(), hwaccels.end(), integratedVaapiAccelId) != hwaccels.end();
    const bool vaapiOffered = containsFormat(AV_PIX_FMT_VAAPI);
    std::vector<AVPixelFormat> softwareFormats;
    for (auto offered = fmt; *offered != AV_PIX_FMT_NONE; ++offered)
    {
      const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(*offered);
      if (descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0)
        softwareFormats.emplace_back(*offered);
    }
    const bool softwareOffered = !softwareFormats.empty();
    const bool vulkanOffered = containsFormat(AV_PIX_FMT_VULKAN);
    const bool vulkanReady =
        ctx->m_graphicsSession->Backend() == RenderBackend::VULKAN &&
                             ctx->m_vulkanDecodeSession &&
                             ctx->m_vulkanDecodeSession->eligible;
    bool vulkanStreamRequirementsQualified = vulkanOffered;
    if (avctx->codec_id == AV_CODEC_ID_H264 && vulkanReady && vulkanOffered &&
        (ctx->m_playbackDecodePreference == StartupDecodeOverride::AUTO ||
         ctx->m_playbackDecodePreference == StartupDecodeOverride::VULKAN))
    {
      using KODI::RENDERING::VULKAN::DECODE::VulkanDecodeBackend;
      using KODI::RENDERING::VULKAN::DECODE::VulkanH264ProfileStatus;
      using KODI::RENDERING::VULKAN::DECODE::VulkanH264StreamRequirements;

      AVPixelFormat streamSoftwareFormat = avctx->sw_pix_fmt;
      const AVPixFmtDescriptor* streamFormatDescriptor =
          streamSoftwareFormat == AV_PIX_FMT_NONE ? nullptr
                                                  : av_pix_fmt_desc_get(streamSoftwareFormat);
      if (!streamFormatDescriptor || (streamFormatDescriptor->flags & AV_PIX_FMT_FLAG_HWACCEL) != 0)
      {
        // The offered-format array is not a ranking source. If FFmpeg has not published sw_pix_fmt
        // yet, accept a representative only when every software format has the same depth/chroma
        // layout; otherwise the stream facts are ambiguous and Vulkan fails closed.
        std::optional<std::tuple<int, uint8_t, uint8_t, uint8_t>> layout;
        AVPixelFormat representative = AV_PIX_FMT_NONE;
        bool ambiguousLayout = false;
        for (const auto candidate : softwareFormats)
        {
          const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(candidate);
          if (!descriptor || (descriptor->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB |
                                                   AV_PIX_FMT_FLAG_PAL)) != 0)
            continue;
          const auto candidateLayout =
              std::make_tuple(descriptor->comp[0].depth, descriptor->nb_components,
                              descriptor->log2_chroma_w, descriptor->log2_chroma_h);
          if (!layout)
          {
            layout = candidateLayout;
            representative = candidate;
          }
          else if (*layout != candidateLayout)
            ambiguousLayout = true;
          else if (candidate < representative)
            representative = candidate;
        }
        streamSoftwareFormat = ambiguousLayout ? AV_PIX_FMT_NONE : representative;
      }

      const int streamProfile =
          avctx->profile != AV_PROFILE_UNKNOWN ? avctx->profile : ctx->m_hints.profile;
      VulkanH264StreamRequirements requirements{
          streamProfile,
          streamSoftwareFormat,
          avctx->bits_per_raw_sample > 0 ? avctx->bits_per_raw_sample
                                         : static_cast<int>(ctx->m_hints.bitdepth),
          static_cast<uint32_t>(avctx->coded_width > 0 ? avctx->coded_width : ctx->m_hints.width),
          static_cast<uint32_t>(avctx->coded_height > 0 ? avctx->coded_height
                                                        : ctx->m_hints.height),
          ctx->m_hints.interlaced};
      VulkanDecodeBackend backend;
      if (vulkanReady && ctx->m_vulkanDecodeSession->lease)
        backend = KODI::RENDERING::VULKAN::DECODE::VulkanDecodeBridge::DescribeBackend(
            *ctx->m_vulkanDecodeSession->lease);
      auto profileCapability = KODI::RENDERING::VULKAN::DECODE::ResolveVulkanH264ProfileCapability(
          requirements, backend);
      // The test override replaces only the unavailable device-query result. Stream profile,
      // pixel layout and extent validation still run through the production qualification code;
      // unsupported profiles such as High 10 cannot be overridden.
      if (profileCapability.status == VulkanH264ProfileStatus::PROFILE_QUERY_UNAVAILABLE &&
          ctx->m_vulkanDecodeSession && ctx->m_vulkanDecodeSession->h264ProfileStatusForTesting)
        profileCapability.status = *ctx->m_vulkanDecodeSession->h264ProfileStatusForTesting;
      vulkanStreamRequirementsQualified =
          vulkanStreamRequirementsQualified && profileCapability.IsQualified();
      CLog::Log(
          LOGDEBUG,
          "VIDEO-DECODE candidate=VULKAN_VIDEO profileQualification={} profile={} "
          "bitDepth={} chroma={} size={}x{}",
          KODI::RENDERING::VULKAN::DECODE::VulkanH264ProfileStatusName(profileCapability.status),
          streamProfile, profileCapability.bitDepth, profileCapability.chromaSubsampling,
          requirements.codedWidth, requirements.codedHeight);
    }
    using KODI::VIDEO::SELECTION::CapabilityState;
    const auto qualifiedOr = [](bool qualified, CapabilityState failure)
    { return qualified ? CapabilityState::QUALIFIED : failure; };
    const bool staticColourMetadataRequired =
        ctx->m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
        ctx->m_hints.masteringMetadata || ctx->m_hints.contentLightMetadata ||
        avctx->color_trc == AVCOL_TRC_SMPTE2084;
    const bool dynamicHdrMetadataRequired = ctx->m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
    const bool dolbyVisionRpuRequired = ctx->m_hints.dovi.rpu_present_flag != 0 ||
                                       ctx->m_hints.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
    const auto dolbyVisionFelFacts = KODI::VIDEO::DECODE::ClassifyFfmpegDolbyVisionFelFacts(
        ctx->m_hints.codec == AV_CODEC_ID_HEVC && ctx->m_hints.dovi.dv_profile == 7,
        ctx->m_hints.dovi.el_present_flag != 0, ctx->m_hints.dovi.rpu_present_flag != 0,
        ctx->m_hints.containerAssociation.has_value(),
        IsPrimaryOnlyDecodeIntent(ctx->m_hints));
    const bool interlacedProcessingRequired = ctx->m_hints.interlaced;
    // GetPictureCommon owns the existing AVFrame metadata extraction. This records that shared
    // consumer path separately from decoder availability; it does not claim that metadata is
    // present on every future frame or that resource import has been qualified. Mandatory FEL
    // preparation is kept as an explicit pending primary-decoder state until picture metadata
    // establishes whether FEL residual processing is mandatory. The mutable packed-contributor
    // production flag is deliberately not used as capability evidence here.
    const auto processingFacts = KODI::VIDEO::DECODE::MakeFfmpegProcessingFacts(
        staticColourMetadataRequired, dynamicHdrMetadataRequired, dolbyVisionRpuRequired,
        dolbyVisionFelFacts, interlacedProcessingRequired, true, true);
    const std::vector<KODI::VIDEO::DECODE::FfmpegBackendFormatEvidence> evidence{
        {StartupDecodeOverride::VULKAN,
         CapabilityState::QUALIFIED,
         qualifiedOr(vulkanReady, CapabilityState::UNAVAILABLE),
         qualifiedOr(vulkanStreamRequirementsQualified,
                     CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED),
         processingFacts},
        {StartupDecodeOverride::VAAPI,
         qualifiedOr(vaapiRegistered, CapabilityState::UNAVAILABLE),
         qualifiedOr(vaapiRegistered && vaapiOffered, CapabilityState::UNAVAILABLE),
         qualifiedOr(vaapiOffered, CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED),
         processingFacts},
        {StartupDecodeOverride::SOFTWARE,
         qualifiedOr(avctx->codec != nullptr, CapabilityState::UNAVAILABLE),
         qualifiedOr(softwareOffered, CapabilityState::UNAVAILABLE),
         qualifiedOr(softwareOffered, CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED),
         processingFacts},
    };
    const auto selection = KODI::VIDEO::DECODE::ResolveFfmpegDecoderAttemptOrder(
        *ctx->m_graphicsSessionAuthority, ctx->m_playbackDecodePreference, evidence);
    if (!selection.IsCurrent(*ctx->m_graphicsSessionAuthority) ||
        selection.renderer != ctx->m_graphicsSession->Backend())
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE renderer-session result=REJECTED reason={} codec={}",
                KODI::VIDEO::SELECTION::RejectionReasonName(selection.requestRejection),
                avctx->codec_id);
      retireVulkanSession();
      return AV_PIX_FMT_NONE;
    }

    for (const auto& decision : selection.decisions)
      CLog::Log(LOGDEBUG,
                "VIDEO-DECODE candidate={} provisionalEligible={} processingPending={} "
                "reason={} renderer={} codec={}",
                decoderName(decision.backend),
                decision.eligibility ==
                    KODI::VIDEO::SELECTION::DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE,
                decision.mandatoryProcessingEvidencePending,
                KODI::VIDEO::SELECTION::RejectionReasonName(decision.reason),
                static_cast<int>(selection.renderer), avctx->codec_id);

    for (const auto candidate : selection.orderedProvisionalCandidates)
    {
      if (std::find(ctx->m_decoderBackendOrder.begin(), ctx->m_decoderBackendOrder.end(),
                    candidate) == ctx->m_decoderBackendOrder.end())
      {
        CLog::Log(LOGERROR,
                  "VIDEO-DECODE candidate={} result=REJECTED reason=FACTORY_ORDER_MISMATCH "
                  "codec={}",
                  decoderName(candidate), avctx->codec_id);
        retireVulkanSession();
        return AV_PIX_FMT_NONE;
      }
    }

    auto lastAttemptRejection = selection.requestRejection;
    const auto tryCandidate = [&](StartupDecodeOverride candidate)
        -> std::optional<AVPixelFormat>
    {
      if (!ctx->m_graphicsSessionAuthority || !ctx->m_graphicsSession ||
          !ctx->m_graphicsSessionAuthority->IsCurrent(*ctx->m_graphicsSession))
      {
        lastAttemptRejection = KODI::VIDEO::SELECTION::RejectionReason::GRAPHICS_SESSION_STALE;
        return std::nullopt;
      }

      if (candidate == StartupDecodeOverride::VULKAN)
      {
        if (!vulkanReady || !vulkanOffered)
        {
          lastAttemptRejection = vulkanOffered
                                     ? KODI::VIDEO::SELECTION::RejectionReason::BACKEND_UNAVAILABLE
                                     : KODI::VIDEO::SELECTION::RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED;
          return std::nullopt;
        }
        auto& session = *ctx->m_vulkanDecodeSession;
        session.selected = true;
        if (!session.selectedFormatLogged)
        {
          CLog::Log(LOGINFO,
                    "VIDEO-DECODE requested={} effective={} preferenceSource={} renderer=VULKAN "
                    "formatSelected=VULKAN_VIDEO codec={} profile={}",
                    decoderName(ctx->m_requestedPlaybackDecodePreference),
                    decoderName(ctx->m_playbackDecodePreference),
                    static_cast<int>(ctx->m_decodePreferenceSource), avctx->codec_id,
                    avctx->profile);
          session.selectedFormatLogged = true;
        }
        ctx->m_selectedDecoderBackend = candidate;
        ctx->m_selectedDecoderPixelFormat = AV_PIX_FMT_VULKAN;
        ctx->m_processInfo.SetVideoPixelFormat("vulkan");
        ctx->m_processInfo.SetSwDeinterlacingMethods();
        return AV_PIX_FMT_VULKAN;
      }

      if (candidate == StartupDecodeOverride::VAAPI)
      {
        if (!vaapiOffered || !vaapiRegistered)
        {
          lastAttemptRejection = vaapiOffered
                                     ? KODI::VIDEO::SELECTION::RejectionReason::BACKEND_UNAVAILABLE
                                     : KODI::VIDEO::SELECTION::RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED;
          return std::nullopt;
        }
        IHardwareDecoder* decoder =
            ctx->CreateHardwareAccelForFormat(integratedVaapiAccelId, AV_PIX_FMT_VAAPI);
        if (!decoder)
        {
          lastAttemptRejection = KODI::VIDEO::SELECTION::RejectionReason::BACKEND_UNAVAILABLE;
          CLog::Log(LOGDEBUG,
                    "VIDEO-DECODE candidate=VAAPI outcome=REJECTED reason=DECODER_UNAVAILABLE "
                    "codec={}",
                    avctx->codec_id);
          return std::nullopt;
        }
        if (!decoder->Open(avctx, ctx->m_pCodecContext, AV_PIX_FMT_VAAPI))
        {
          decoder->Release();
          lastAttemptRejection = KODI::VIDEO::SELECTION::RejectionReason::QUALIFICATION_FAILED;
          CLog::Log(LOGDEBUG,
                    "VIDEO-DECODE candidate=VAAPI outcome=REJECTED "
                    "reason=INITIALIZATION_FAILED codec={}",
                    avctx->codec_id);
          return std::nullopt;
        }
        retireVulkanSession();
        ctx->SetHardware(decoder);
        ctx->m_selectedDecoderBackend = candidate;
        ctx->m_selectedDecoderPixelFormat = AV_PIX_FMT_VAAPI;
        ctx->m_processInfo.SetVideoPixelFormat("vaapi");
        CLog::Log(LOGINFO,
                  "VIDEO-DECODE requested={} effective={} preferenceSource={} renderer={} "
                  "formatSelected=VAAPI codec={} profile={}",
                  decoderName(ctx->m_requestedPlaybackDecodePreference),
                  decoderName(ctx->m_playbackDecodePreference),
                  static_cast<int>(ctx->m_decodePreferenceSource),
                  static_cast<int>(selection.renderer), avctx->codec_id, avctx->profile);
        return AV_PIX_FMT_VAAPI;
      }

      if (candidate == StartupDecodeOverride::SOFTWARE && softwareOffered)
      {
        softwareFormats.emplace_back(AV_PIX_FMT_NONE);
        const AVPixelFormat softwareFormat =
            avcodec_default_get_format(avctx, softwareFormats.data());
        if (softwareFormat == AV_PIX_FMT_NONE)
        {
          lastAttemptRejection = KODI::VIDEO::SELECTION::RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED;
          return std::nullopt;
        }
        retireVulkanSession();
        // Software has been selected successfully. Preserve an existing
        // multithreaded software state, and turn the initial provisional
        // hardware attempt into the established single-threaded software
        // state. STATE_HW_FAILED is reserved for an actual hardware failure;
        // GetPicture() uses it to request a decoder reopen.
        if (ctx->m_decoderState == STATE_HW_SINGLE)
          ctx->m_decoderState = STATE_SW_SINGLE;
        ctx->m_selectedDecoderBackend = candidate;
        ctx->m_selectedDecoderPixelFormat = softwareFormat;
        const char* softwareName = av_get_pix_fmt_name(softwareFormat);
        ctx->m_processInfo.SetVideoPixelFormat(softwareName ? softwareName : "");
        ctx->m_processInfo.SetSwDeinterlacingMethods();
        CLog::Log(LOGINFO,
                  "VIDEO-DECODE requested={} effective={} preferenceSource={} renderer={} "
                  "formatSelected=SOFTWARE format={} codec={} profile={}",
                  decoderName(ctx->m_requestedPlaybackDecodePreference),
                  decoderName(ctx->m_playbackDecodePreference),
                  static_cast<int>(ctx->m_decodePreferenceSource),
                  static_cast<int>(selection.renderer), softwareName ? softwareName : "unknown",
                  avctx->codec_id, avctx->profile);
        return softwareFormat;
      }
      lastAttemptRejection = KODI::VIDEO::SELECTION::RejectionReason::INVALID_BACKEND;
      return std::nullopt;
    };
    const auto attempt = KODI::VIDEO::DECODE::TryDecoderCandidatesInPolicyOrder<AVPixelFormat>(
        selection.orderedProvisionalCandidates, tryCandidate);
    if (attempt)
      return attempt->result;

    ctx->m_processInfo.SetVideoPixelFormat("");
    ctx->m_decoderState = STATE_HW_FAILED;
    retireVulkanSession();
    CLog::Log(ctx->m_playbackDecodePreference == StartupDecodeOverride::AUTO ? LOGDEBUG : LOGERROR,
              "VIDEO-DECODE requested={} effective={} preferenceSource={} renderer={} "
              "result=UNAVAILABLE reason={} codec={} profile={}",
              decoderName(ctx->m_requestedPlaybackDecodePreference),
              decoderName(ctx->m_playbackDecodePreference),
              static_cast<int>(ctx->m_decodePreferenceSource), static_cast<int>(selection.renderer),
              KODI::VIDEO::SELECTION::RejectionReasonName(lastAttemptRejection), avctx->codec_id,
              avctx->profile);
    return AV_PIX_FMT_NONE;
  }

  const bool vulkanEligible = ctx->m_decoderState == STATE_HW_SINGLE &&
                              ctx->m_vulkanDecodeSession && ctx->m_vulkanDecodeSession->eligible;
  bool vulkanFormatListed = false;
  for (auto format = fmt; *format != AV_PIX_FMT_NONE; ++format)
    vulkanFormatListed = vulkanFormatListed || *format == AV_PIX_FMT_VULKAN;
  if (avctx->codec_id == AV_CODEC_ID_H264)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO, "VULKAN-DECODE-FORMAT-OFFER codec=H264 vulkanOffered={} vulkanEligible={}",
        vulkanFormatListed, vulkanEligible);
  }
  // A Vulkan session which cannot win this list is retired before Kodi tries
  // any of its existing non-Vulkan candidates.
  const bool allowVulkan = KODI::VIDEO::DECODE::AllowsVulkanCandidate(decodeOverride);
  const bool vulkanOffered = allowVulkan &&
      KODI::RENDERING::VULKAN::DECODE::ShouldSelectVulkanFormat(fmt, vulkanEligible);
  if (ctx->m_vulkanDecodeSession && !vulkanOffered)
    retireVulkanSession();

  // if frame threading is enabled hw accel is not allowed
  // 2nd condition:
  // fix an ffmpeg issue here, it calls us with an invalid profile
  // then a 2nd call with a valid one
  if (ctx->m_decoderState != STATE_HW_SINGLE ||
      (avctx->codec_id == AV_CODEC_ID_VC1 && avctx->profile == AV_PROFILE_UNKNOWN))
  {
    if (forcedHardwareDecode)
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE requested={} forced=true result=UNAVAILABLE reason=HARDWARE_ROUTE_NOT_ARMED codec={}",
                decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "VULKAN",
                avctx->codec_id);
      retireVulkanSession();
      return AV_PIX_FMT_NONE;
    }
    const bool softwareOnly = KODI::VIDEO::DECODE::RequiresSoftwareOnly(decodeOverride);
    AVPixelFormat defaultFmt = softwareOnly ? defaultSoftwareFormat()
                                            : defaultGetFormatWithoutVulkan();
    retireVulkanSession();
    pixFmtName = av_get_pix_fmt_name(defaultFmt);
    ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
    ctx->m_processInfo.SetSwDeinterlacingMethods();
    if (softwareOnly)
      CLog::Log(defaultFmt == AV_PIX_FMT_NONE ? LOGERROR : LOGINFO,
                "VIDEO-DECODE requested=SOFTWARE forced=true selected={} format={} codec={}",
                defaultFmt == AV_PIX_FMT_NONE ? "UNAVAILABLE" : "SOFTWARE",
                pixFmtName ? pixFmtName : "unknown",
                avctx->codec_id);
    return defaultFmt;
  }

  if (decodeOverride == StartupDecodeOverride::VULKAN && !vulkanOffered)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE requested=VULKAN forced=true result=UNAVAILABLE codec={} offered={} eligible={}",
              avctx->codec_id, vulkanFormatListed, vulkanEligible);
    return AV_PIX_FMT_NONE;
  }

  // hardware decoder de-selected, restore standard ffmpeg
  if (ctx->HasHardware())
  {
    ctx->SetHardware(nullptr);
    avctx->get_buffer2 = avcodec_default_get_buffer2;
    avctx->slice_flags = 0;
    av_buffer_unref(&avctx->hw_frames_ctx);
  }

  const AVPixelFormat* cur = fmt;
  while (*cur != AV_PIX_FMT_NONE)
  {
    if ((decodeOverride == StartupDecodeOverride::VULKAN && *cur != AV_PIX_FMT_VULKAN) ||
        (decodeOverride == StartupDecodeOverride::VAAPI && *cur != AV_PIX_FMT_VAAPI))
    {
      ++cur;
      continue;
    }
    pixFmtName = av_get_pix_fmt_name(*cur);

    if (*cur == AV_PIX_FMT_VULKAN)
    {
      if (vulkanEligible)
      {
        auto& session = *ctx->m_vulkanDecodeSession;
        session.selected = true;
        if (!session.selectedFormatLogged)
        {
          CLog::Log(LOGINFO, "VulkanDecode codec={} selected FFmpeg pixel format=AV_PIX_FMT_VULKAN",
                    avctx->codec_id);
          if (avctx->codec_id == AV_CODEC_ID_H264)
            KODI_VIDEO_DIAGNOSTIC_LOG(LOGINFO,
                                      "VULKAN-DECODE-FORMAT-SELECT format=AV_PIX_FMT_VULKAN");
          session.selectedFormatLogged = true;
        }
        ctx->m_processInfo.SetVideoPixelFormat("vulkan");
        ctx->m_processInfo.SetSwDeinterlacingMethods();
        CLog::Log(LOGINFO,
                  "VIDEO-DECODE requested={} forced={} selected=VULKAN format=AV_PIX_FMT_VULKAN codec={}",
                  decodeOverride == StartupDecodeOverride::AUTO ? "AUTO" : "VULKAN",
                  decodeOverride != StartupDecodeOverride::AUTO, avctx->codec_id);
        return AV_PIX_FMT_VULKAN;
      }
      ++cur;
      continue;
    }

    auto hwaccels = CDVDFactoryCodec::GetHWAccels();
    for (auto& hwaccel : hwaccels)
    {
      if (!KODI::VIDEO::DECODE::AllowsHardwareCandidate(decodeOverride, hwaccel))
        continue;
      IHardwareDecoder* pDecoder(CDVDFactoryCodec::CreateVideoCodecHWAccel(
          hwaccel, ctx->m_hints, ctx->m_processInfo, *cur));
      if (pDecoder)
      {
        if (pDecoder->Open(avctx, ctx->m_pCodecContext, *cur))
        {
          retireVulkanSession();
          ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
          ctx->SetHardware(pDecoder);
          CLog::Log(LOGINFO,
                    "VIDEO-DECODE requested={} forced={} selected={} format={} codec={}",
                    decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "AUTO",
                    decodeOverride != StartupDecodeOverride::AUTO, hwaccel,
                    pixFmtName ? pixFmtName : "unknown", avctx->codec_id);
          return *cur;
        }
        pDecoder->Release();
      }
    }
    cur++;
  }

  ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
  if (forcedHardwareDecode)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE requested={} forced=true result=UNAVAILABLE reason=NO_EXACT_HARDWARE_FORMAT codec={}",
              decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "VULKAN",
              avctx->codec_id);
    ctx->m_decoderState = STATE_HW_FAILED;
    retireVulkanSession();
    return AV_PIX_FMT_NONE;
  }
  ctx->m_decoderState = STATE_HW_FAILED;
  const AVPixelFormat defaultFmt = defaultGetFormatWithoutVulkan();
  retireVulkanSession();
  return defaultFmt;
}

CDVDVideoCodecFFmpeg::CDVDVideoCodecFFmpeg(CProcessInfo& processInfo)
  : CDVDVideoCodec(processInfo),
    m_videoBufferPool(std::make_shared<CVideoBufferPoolFFmpeg>())
#ifdef HAVE_LIBPOSTPROC
    ,
    m_postProc(std::make_unique<CDVDVideoPPFFmpeg>(processInfo))
#endif
{
  m_decoderState = STATE_NONE;
}

bool CDVDVideoCodecFFmpeg::SetPlaybackDecoderSelection(
    std::shared_ptr<const KODI::RENDERING::CGraphicsSessionAuthority> authority,
    const KODI::RENDERING::GraphicsSessionIdentity& session,
    StartupDecodeOverride requested,
    StartupDecodeOverride effective,
    KODI::VIDEO::SELECTION::PreferenceSource preferenceSource,
    std::vector<StartupDecodeOverride> orderedBackends)
{
  if (!authority || !authority->IsCurrent(session))
    return false;

  const auto expected = KODI::VIDEO::SELECTION::ResolveDecoderBackendAttemptOrder(
      session.Backend(), effective);
  if (!expected.requestValid || !expected.requestCompatible ||
      expected.orderedBackends != orderedBackends)
    return false;

  m_graphicsSessionAuthority = std::move(authority);
  m_graphicsSession = session;
  m_requestedPlaybackDecodePreference = requested;
  m_playbackDecodePreference = effective;
  m_decodePreferenceSource = preferenceSource;
  m_decoderBackendOrder = std::move(orderedBackends);
  m_integratedPlaybackSelection = true;
  return true;
}

std::vector<std::string> CDVDVideoCodecFFmpeg::GetHardwareAccelIdsForFormat() const
{
  const auto selectionPath = m_integratedPlaybackSelection
                                 ? VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_PLAYBACK
                                 : VAAPI::DecoderSelectionPath::INTEGRATED_WAYLAND_INSPECTION;
  return VAAPI::FilterHardwareAccelIdsForSelectionPath(CDVDFactoryCodec::GetHWAccels(),
                                                       selectionPath);
}

IHardwareDecoder* CDVDVideoCodecFFmpeg::CreateHardwareAccelForFormat(const std::string& id,
                                                                     AVPixelFormat fmt)
{
  return CDVDFactoryCodec::CreateVideoCodecHWAccel(id, m_hints, m_processInfo, fmt);
}

AVPixelFormat CDVDVideoCodecFFmpegTestAccess::GetFormat(AVCodecContext* avctx,
                                                        const AVPixelFormat* formats)
{
  return CDVDVideoCodecFFmpeg::GetFormat(avctx, formats);
}

void CDVDVideoCodecFFmpegTestAccess::SetVulkanDecodeSessionEligible(
    CDVDVideoCodecFFmpeg& codec, bool eligible)
{
  if (!eligible)
  {
    codec.m_vulkanDecodeSession.reset();
    return;
  }
  codec.m_vulkanDecodeSession = std::make_unique<VulkanDecodeSession>();
  codec.m_vulkanDecodeSession->eligible = true;
  codec.m_vulkanDecodeSession->h264ProfileStatusForTesting =
      KODI::RENDERING::VULKAN::DECODE::VulkanH264ProfileStatus::QUALIFIED;
}

void CDVDVideoCodecFFmpegTestAccess::SetHints(CDVDVideoCodecFFmpeg& codec,
                                             const CDVDStreamInfo& hints)
{
  codec.m_hints = hints;
}

void CDVDVideoCodecFFmpegTestAccess::SetPackedFelContributorReady(
    CDVDVideoCodecFFmpeg& codec, bool ready)
{
  codec.m_secondaryContributorProductionEnabled = ready;
}

bool CDVDVideoCodecFFmpegTestAccess::AllocateOwnedCodecContext(CDVDVideoCodecFFmpeg& codec,
                                                               const AVCodec* decoder)
{
  codec.m_pCodecContext = avcodec_alloc_context3(decoder);
  return codec.m_pCodecContext != nullptr;
}

void CDVDVideoCodecFFmpegTestAccess::InstallCallback(AVCodecContext* avctx,
                                                    CDVDVideoCodecFFmpeg& codec)
{
  avctx->opaque = static_cast<ICallbackHWAccel*>(&codec);
  avctx->get_format = CDVDVideoCodecFFmpeg::GetFormat;
}

std::optional<StartupDecodeOverride> CDVDVideoCodecFFmpegTestAccess::SelectedBackend(
    const CDVDVideoCodecFFmpeg& codec)
{
  return codec.m_selectedDecoderBackend;
}

AVPixelFormat CDVDVideoCodecFFmpegTestAccess::SelectedPixelFormat(
    const CDVDVideoCodecFFmpeg& codec)
{
  return codec.m_selectedDecoderPixelFormat;
}

void CDVDVideoCodecFFmpegTestAccess::SetDecoderState(
    CDVDVideoCodecFFmpeg& codec, DecoderStateForTesting state)
{
  switch (state)
  {
    case DecoderStateForTesting::NONE: codec.m_decoderState = STATE_NONE; break;
    case DecoderStateForTesting::SW_SINGLE: codec.m_decoderState = STATE_SW_SINGLE; break;
    case DecoderStateForTesting::HW_SINGLE: codec.m_decoderState = STATE_HW_SINGLE; break;
    case DecoderStateForTesting::HW_FAILED: codec.m_decoderState = STATE_HW_FAILED; break;
    case DecoderStateForTesting::SW_MULTI: codec.m_decoderState = STATE_SW_MULTI; break;
  }
}

CDVDVideoCodecFFmpegTestAccess::DecoderStateForTesting
CDVDVideoCodecFFmpegTestAccess::GetDecoderState(const CDVDVideoCodecFFmpeg& codec)
{
  switch (codec.m_decoderState)
  {
    case STATE_NONE: return DecoderStateForTesting::NONE;
    case STATE_SW_SINGLE: return DecoderStateForTesting::SW_SINGLE;
    case STATE_HW_SINGLE: return DecoderStateForTesting::HW_SINGLE;
    case STATE_HW_FAILED: return DecoderStateForTesting::HW_FAILED;
    case STATE_SW_MULTI: return DecoderStateForTesting::SW_MULTI;
  }
  return DecoderStateForTesting::NONE;
}

int CDVDVideoCodecFFmpegTestAccess::PrepareReceive(CDVDVideoCodecFFmpeg& codec, AVCodecID codecId)
{
  if (!codec.m_pCodecContext)
    return AVERROR(EINVAL);
  if (!codec.m_pDecodedFrame)
    codec.m_pDecodedFrame = av_frame_alloc();
  if (!codec.m_pDecodedFrame)
    return AVERROR(ENOMEM);
  const AVCodec* decoder = avcodec_find_decoder(codecId);
  if (!decoder)
    return AVERROR_DECODER_NOT_FOUND;
  codec.m_pCodecContext->codec_id = codecId;
  codec.m_pCodecContext->width = 1920;
  codec.m_pCodecContext->height = 1080;
  const int status = avcodec_open2(codec.m_pCodecContext, decoder, nullptr);
  if (status < 0)
    return status;
  codec.m_startedInput = true;
  return 0;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpegTestAccess::Receive(CDVDVideoCodecFFmpeg& codec)
{
  VideoPicture picture;
  return codec.GetPicture(&picture);
}

bool CDVDVideoCodecFFmpegTestAccess::HasVulkanDecodeSession(
    const CDVDVideoCodecFFmpeg& codec)
{
  return static_cast<bool>(codec.m_vulkanDecodeSession);
}

bool CDVDVideoCodecFFmpegTestAccess::VulkanDecodeSessionSelected(
    const CDVDVideoCodecFFmpeg& codec)
{
  return codec.m_vulkanDecodeSession && codec.m_vulkanDecodeSession->selected;
}

CDVDVideoCodecFFmpeg::~CDVDVideoCodecFFmpeg()
{
  Dispose();
}

bool CDVDVideoCodecFFmpeg::ShouldForcePackedP7SoftwarePrimary(
    const CDVDStreamInfo& hints,
    bool diagnosticEnabled) noexcept
{
  // This probe is deliberately limited to the exact packed-P7 path whose
  // primary packet is split through dovi_split(mode=bl_rpu). It must not
  // silently alter a container-associated layered stream.
  return diagnosticEnabled && hints.codec == AV_CODEC_ID_HEVC && hints.dovi.dv_profile == 7 &&
         !hints.containerAssociation;
}

bool CDVDVideoCodecFFmpeg::IsPrimaryOnlyDecodeIntent(const CDVDStreamInfo& hints) noexcept
{
  return (hints.codecOptions & CODEC_PRIMARY_ONLY) != 0;
}

bool CDVDVideoCodecFFmpeg::AllowsPrimaryOnlyPicturePublication(
    const CDVDStreamInfo& hints) noexcept
{
  return IsPrimaryOnlyDecodeIntent(hints);
}

CDVDVideoCodecFFmpeg::PackedP7SecondaryProductionDecision
CDVDVideoCodecFFmpeg::ResolvePackedP7SecondaryProductionDecision(
    const KODI::VIDEO::VideoSourceColorState& source) noexcept
{
  if (source.classification != KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7 ||
      !source.dolbyVision)
    return PackedP7SecondaryProductionDecision::UNKNOWN;

  return source.dolbyVision->residualRequirement ==
                 KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED
             ? PackedP7SecondaryProductionDecision::ENABLED
             : PackedP7SecondaryProductionDecision::DISABLED;
}

bool CDVDVideoCodecFFmpeg::Open(CDVDStreamInfo& hints, CDVDCodecOptions& options)
{
  const bool disableVulkanForThisOpen = std::exchange(m_disableVulkanForOpen, false);
  m_selectedDecoderBackend.reset();
  m_selectedDecoderPixelFormat = AV_PIX_FMT_NONE;
  m_vulkanDecodeSession.reset();
  if (hints.cryptoSession)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::Open() CryptoSessions unsupported!");
    return false;
  }

  m_hints = hints;
  m_options = options;
  const auto appParams = CServiceBroker::GetAppParams();
  const auto decodeOverride = m_integratedPlaybackSelection
                                  ? m_playbackDecodePreference
                                  : (appParams ? appParams->GetDecodeOverride()
                                               : StartupDecodeOverride::AUTO);
  if (m_integratedPlaybackSelection &&
      (!m_graphicsSessionAuthority || !m_graphicsSession ||
       !m_graphicsSessionAuthority->IsCurrent(*m_graphicsSession)))
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE open=result=REJECTED reason=GRAPHICS_SESSION_STALE codec={}",
              hints.codec);
    return false;
  }
  if (m_integratedPlaybackSelection &&
      m_graphicsSession->Backend() == RenderBackend::OPENGL &&
      decodeOverride == StartupDecodeOverride::VULKAN)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE open=result=REJECTED renderer=OPENGL decoder=VULKAN_VIDEO "
              "reason=RENDERER_DECODER_INCOMPATIBLE codec={}",
              hints.codec);
    return false;
  }
  m_secondaryContributorProductionEnabled = false;
  const bool primaryOnly = IsPrimaryOnlyDecodeIntent(hints);
  m_diagnosticP7SoftwarePrimary = false;
  const bool codecRequiresSoftware = (hints.codecOptions & CODEC_FORCE_SOFTWARE) != 0 ||
                                     m_diagnosticP7SoftwarePrimary;
  // Format negotiation and decode-failure handling read the same per-instance answer.
  m_softwareOnlyConsumer = !m_integratedPlaybackSelection && codecRequiresSoftware;
  // The process-wide decode override governs playback. A non-playback consumer that always
  // decodes in software (library thumbnail and stream-detail extraction) keeps doing so; only
  // integrated playback treats a software-only codec under a forced hardware override as
  // unavailable rather than silently falling back.
  if (m_integratedPlaybackSelection &&
      KODI::VIDEO::DECODE::RequiresExactHardwareCandidate(decodeOverride) &&
      codecRequiresSoftware)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE requested={} forced=true result=UNAVAILABLE reason=CODEC_REQUIRES_SOFTWARE codec={}",
              decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "VULKAN",
              hints.codec);
    return false;
  }
  const bool forceSoftware = codecRequiresSoftware ||
                             KODI::VIDEO::DECODE::RequiresSoftwareOnly(decodeOverride);
  CLog::Log(LOGINFO, "VIDEO-DECODE requested={} forced={} codec={}",
            decodeOverride == StartupDecodeOverride::AUTO ? "AUTO" :
            decodeOverride == StartupDecodeOverride::SOFTWARE ? "SOFTWARE" :
            decodeOverride == StartupDecodeOverride::VAAPI ? "VAAPI" : "VULKAN",
            decodeOverride != StartupDecodeOverride::AUTO, hints.codec);
  if (m_diagnosticP7SoftwarePrimary)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                              "PLAYBACK-P7 software-primary-probe enabled=true codec-open=software "
                              "profile={}",
                              hints.dovi.dv_profile);
  }

  const AVCodec* pCodec = nullptr;

  m_iOrientation = hints.orientation;

  m_formats.clear();
  m_formats = m_processInfo.GetPixFormats();
#if LIBAVFILTER_BUILD < AV_VERSION_INT(10, 6, 100)
  m_formats.push_back(
      AV_PIX_FMT_NONE); /* always add none to get a terminated list in ffmpeg world */
#endif
  m_processInfo.SetSwDeinterlacingMethods();
  m_processInfo.SetVideoInterlaced(false);

  // libdav1d av1 sw decoding is implemented as a separate decoder
  // in ffmpeg which is always found first when calling `avcodec_find_decoder`.
  // To get hwaccels we look for decoders registered for `av1` (unless sw decoding is enforced).
  // The decoder state check is needed to successfully fallback to sw decoding if
  // necessary (on retry).
  if (hints.codec == AV_CODEC_ID_AV1 && m_decoderState != STATE_HW_FAILED && !forceSoftware)
    pCodec = avcodec_find_decoder_by_name("av1");

  if (!pCodec)
    pCodec = avcodec_find_decoder(hints.codec);

  if (pCodec == NULL)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::Open() Unable to find codec {}", hints.codec);
    return false;
  }

  CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::Open() Using codec: {}",
            pCodec->long_name ? pCodec->long_name : pCodec->name);

  m_pCodecContext = avcodec_alloc_context3(pCodec);
  if (!m_pCodecContext)
    return false;

  m_pCodecContext->opaque = static_cast<ICallbackHWAccel*>(this);
  m_pCodecContext->debug = 0;
  m_pCodecContext->workaround_bugs = FF_BUG_AUTODETECT;
  m_pCodecContext->get_format = GetFormat;
  m_pCodecContext->codec_tag = hints.codec_tag;

#if LIBAVCODEC_VERSION_MAJOR >= 60
  m_pCodecContext->flags = AV_CODEC_FLAG_COPY_OPAQUE;
#endif

  // setup threading model
  // A directly selected HEVC software decoder has no hardware attempt to fail,
  // so it cannot reach the normal STATE_HW_FAILED -> STATE_SW_MULTI reopen path.
  // Configure the existing software-thread budget before avcodec_open2() instead.
  // Keep codec-enforced software and other codecs on their established route;
  // this correction only covers explicit HEVC software selection.
  int requestedSoftwareThreads = 0;
  if (KODI::VIDEO::DECODE::RequiresExactHardwareCandidate(decodeOverride))
    m_decoderState = STATE_HW_SINGLE;
  else if (!forceSoftware)
  {
    if (m_decoderState == STATE_NONE)
    {
      m_decoderState = STATE_HW_SINGLE;
    }
    else
    {
      int num_threads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
      num_threads = std::max(1, std::min(num_threads, 16));
      m_pCodecContext->thread_count = num_threads;
      m_decoderState = STATE_SW_MULTI;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - open frame threaded with {} threads",
                num_threads);
    }
  }
  else if (decodeOverride == StartupDecodeOverride::SOFTWARE &&
           hints.codec == AV_CODEC_ID_HEVC && !codecRequiresSoftware)
  {
    requestedSoftwareThreads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
    requestedSoftwareThreads = std::clamp(requestedSoftwareThreads, 1, 16);
    m_pCodecContext->thread_count = requestedSoftwareThreads;
    m_decoderState = STATE_SW_MULTI;
  }
  else
    m_decoderState = STATE_SW_SINGLE;

  // if we don't do this, then some codecs seem to fail.
  m_pCodecContext->coded_height = hints.height;
  m_pCodecContext->coded_width = hints.width;
  m_pCodecContext->bits_per_coded_sample = hints.bitsperpixel;
  m_pCodecContext->bits_per_raw_sample = hints.bitdepth;

  if (hints.extradata)
  {
    m_pCodecContext->extradata =
        (uint8_t*)av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (m_pCodecContext->extradata)
    {
      m_pCodecContext->extradata_size = hints.extradata.GetSize();
      memcpy(m_pCodecContext->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
    }
  }

  // advanced setting override for skip loop filter (see avcodec.h for valid options)
  //! @todo allow per video setting?
  int iSkipLoopFilter =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iSkipLoopFilter;
  if (iSkipLoopFilter != 0)
  {
    m_pCodecContext->skip_loop_filter = static_cast<AVDiscard>(iSkipLoopFilter);
  }

  // set any special options
  for (std::vector<CDVDCodecOption>::iterator it = options.m_keys.begin();
       it != options.m_keys.end(); ++it)
  {
    av_opt_set(m_pCodecContext, it->m_name.c_str(), it->m_value.c_str(), 0);
  }

  if (!forceSoftware && KODI::VIDEO::DECODE::AllowsVulkanCandidate(decodeOverride) &&
      (!m_integratedPlaybackSelection ||
       m_graphicsSession->Backend() == RenderBackend::VULKAN) &&
      !disableVulkanForThisOpen && m_decoderState == STATE_HW_SINGLE)
  {
    using namespace KODI::RENDERING::VULKAN;
    using namespace KODI::RENDERING::VULKAN::DECODE;
    VulkanVideoCodec videoCodec = VulkanVideoCodec::UNKNOWN;
    if (VulkanDecodeBridge::MapCodec(hints.codec, videoCodec))
    {
      const bool ffmpegHwConfig = HasVulkanDecodeHwConfig(pCodec);
      const auto logEligibility = [&](bool nativeVulkanRuntime, bool backendEligible,
                                      bool sessionArmed,
                                      std::optional<uint32_t> queueFamily,
                                      uint64_t deviceIdentity)
      {
        if (hints.codec != AV_CODEC_ID_H264)
          return;
        const std::string queue = queueFamily ? std::to_string(*queueFamily) : "none";
        const std::string device = deviceIdentity ? std::to_string(deviceIdentity) : "none";
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGINFO,
            "VULKAN-DECODE-DECODE-ELIGIBILITY codec=H264 nativeVulkanRuntime={} ffmpegHwConfig={} "
            "backendEligible={} queueFamily={} device={} sessionArmed={}",
            nativeVulkanRuntime, ffmpegHwConfig, backendEligible, queue, device, sessionArmed);
      };
      if (!ffmpegHwConfig)
      {
        logEligibility(false, false, false, std::nullopt, 0);
        CLog::Log(LOGDEBUG,
                  "VulkanDecode codec={} ineligible: FFmpeg decoder has no Vulkan device-context hwconfig",
                  hints.codec);
      }
      else
      {
        std::string leaseError;
        auto lease = AcquireCanonicalVulkanLease(leaseError);
        if (!lease)
        {
          logEligibility(false, false, false, std::nullopt, 0);
          CLog::Log(LOGDEBUG, "VulkanDecode codec={} ineligible: {}", hints.codec, leaseError);
        }
        else
        {
          const uint64_t deviceIdentity = lease->FoundationIdentity().physicalDevice.value;
          const auto backend = VulkanDecodeBridge::DescribeBackend(*lease);
          const auto eligibility = ResolveVulkanDecodeEligibility(videoCodec, true, backend);
          if (!eligibility.IsEligible())
          {
            logEligibility(true, false, false, eligibility.capability.queueFamily,
                           deviceIdentity);
            const auto& capability = eligibility.capability;
            CLog::Log(LOGDEBUG,
                      "VulkanDecode codec={} ineligible: capability-status={} missing-extension={}",
                      hints.codec, static_cast<int>(capability.status),
                      capability.missingExtension ? capability.missingExtension : "none");
          }
          else
          {
            std::string bridgeError;
            auto bridge = VulkanDecodeBridge::Create(*lease, bridgeError);
            AVBufferRef* deviceRef = bridge ? bridge->AcquireDeviceRef() : nullptr;
            AVBufferRef* codecDeviceRef = deviceRef ? av_buffer_ref(deviceRef) : nullptr;
            if (!deviceRef || !codecDeviceRef)
            {
              logEligibility(true, true, false, eligibility.capability.queueFamily,
                             deviceIdentity);
              av_buffer_unref(&deviceRef);
              av_buffer_unref(&codecDeviceRef);
              CLog::Log(LOGWARNING,
                        "VulkanDecode codec={} external hwdevice initialization failed: {}",
                        hints.codec, bridgeError.empty() ? "device reference allocation failed"
                                                         : bridgeError);
            }
            else
            {
              m_pCodecContext->hw_device_ctx = codecDeviceRef;
              m_vulkanDecodeSession = std::make_unique<VulkanDecodeSession>();
              m_vulkanDecodeSession->lease.emplace(std::move(*lease));
              m_vulkanDecodeSession->bridge = std::move(bridge);
              m_vulkanDecodeSession->codec = videoCodec;
              m_vulkanDecodeSession->deviceRef = deviceRef;
              m_vulkanDecodeSession->eligible = true;
              logEligibility(true, true, true, eligibility.capability.queueFamily,
                             deviceIdentity);
              CLog::Log(LOGINFO,
                        "VulkanDecode codec={} eligible=true queue-family={} canonical-device={:#x}",
                        hints.codec, eligibility.capability.queueFamily.value_or(0),
                        reinterpret_cast<uintptr_t>(m_vulkanDecodeSession->lease->Device()));
            }
          }
        }
      }
    }
  }

  // A forced Vulkan decode has no other route. When no Vulkan decode session could be armed
  // for this codec (Vulkan Video has no decoder for it, or this device lacks one), refuse the
  // open here, once and with the reason, instead of opening FFmpeg and failing every packet in
  // get_format while the player shows nothing.
  if (decodeOverride == StartupDecodeOverride::VULKAN && !m_vulkanDecodeSession)
  {
    CLog::Log(LOGERROR,
              "VIDEO-DECODE requested=VULKAN forced=true result=UNAVAILABLE "
              "reason=NO_VULKAN_DECODER codec={}",
              hints.codec);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  if (avcodec_open2(m_pCodecContext, pCodec, nullptr) < 0)
  {
    if (m_vulkanDecodeSession)
    {
      if (decodeOverride == StartupDecodeOverride::VULKAN)
      {
        CLog::Log(LOGERROR,
                  "VIDEO-DECODE requested=VULKAN forced=true result=UNAVAILABLE reason=FFMPEG_OPEN_FAILED codec={}",
                  hints.codec);
        Dispose();
        return false;
      }
      CLog::Log(LOGDEBUG,
                "VulkanDecode codec={} decoder open failed with Vulkan hwdevice; retrying existing "
                "fallback path",
                hints.codec);
      Dispose();
      m_disableVulkanForOpen = true;
      return Open(hints, options);
    }
    CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::Open() Unable to open codec");
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  if (requestedSoftwareThreads > 0)
    CLog::Log(LOGINFO,
              "VIDEO-DECODE software-threading codec=HEVC configuredThreads={} "
              "ffmpegThreadCount={} activeThreadType={} decoderState=SW_MULTI",
              requestedSoftwareThreads, m_pCodecContext->thread_count,
              m_pCodecContext->active_thread_type);

  m_pFrame = av_frame_alloc();
  if (!m_pFrame)
  {
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pDecodedFrame = av_frame_alloc();
  if (!m_pDecodedFrame)
  {
    av_frame_free(&m_pFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFilterFrame = av_frame_alloc();
  if (!m_pFilterFrame)
  {
    av_frame_free(&m_pFrame);
    av_frame_free(&m_pDecodedFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  UpdateName();
  const char* pixFmtName = av_get_pix_fmt_name(m_pCodecContext->pix_fmt);
  m_processInfo.SetVideoDimensions(m_pCodecContext->coded_width, m_pCodecContext->coded_height);
  m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");

  m_dropCtrl.Reset(true);
  m_eof = false;

  // A packed Profile-7 stream may expose an EL only through dovi_split. This
  // branch is intentionally contributor-only: primary decode and presentation
  // remain independent of whether the optional capability is present.
  const bool isProfile7Hevc = hints.codec == AV_CODEC_ID_HEVC && hints.dovi.dv_profile == 7;
  if (isProfile7Hevc)
  {
    CLog::Log(LOGDEBUG,
              "ENHANCED-CONTRIBUTOR qualification source=profile-7 baseLayer={} enhancementLayer={} "
              "rpu={} topology={}",
              hints.dovi.bl_present_flag != 0, hints.dovi.el_present_flag != 0,
              hints.dovi.rpu_present_flag != 0,
              hints.containerAssociation ? "container-associated" : "not-container-associated");

    if (primaryOnly)
    {
      CLog::Log(LOGDEBUG,
                "ENHANCED-CONTRIBUTOR qualification source=packed-profile-7 "
                "outcome=primary-only reason=explicit-codec-intent");
    }
    else if (hints.containerAssociation)
    {
      CLog::Log(LOGDEBUG,
                "ENHANCED-CONTRIBUTOR qualification source=profile-7 outcome=primary-only "
                "reason=container-topology-without-access-unit-association");
    }
    else
    {
      AVCodecParameters* parameters = avcodec_parameters_alloc();
      if (parameters && avcodec_parameters_from_context(parameters, m_pCodecContext) >= 0)
      {
        if (!InitializePackedP7PrimarySplitter(*parameters))
        {
          CLog::Log(LOGDEBUG,
                    "ENHANCED-CONTRIBUTOR qualification source=packed-profile-7 outcome=disabled "
                    "reason=primary-bl-rpu-splitter-unavailable");
        }
        else
        {
          m_secondaryContributorMailbox = std::make_unique<SecondaryVideoContributorMailbox>(0);
          m_secondaryContributorDecoder =
              std::make_unique<FFmpegSecondaryContributorDecoder>(*m_secondaryContributorMailbox);
          // The primary Vulkan session is armed before either layer negotiates its
          // pixel format. Retain the same adopted device, not a second device.
          AVBufferRef* secondaryDevice = m_vulkanDecodeSession && m_vulkanDecodeSession->eligible
                                             ? m_vulkanDecodeSession->deviceRef
                                             : nullptr;
          AVBufferRef* ownedVaapiDevice = nullptr;
#if defined(HAVE_LIBVA)
          // VAAPI primary format negotiation occurs later. Use the registered
          // renderer's exact node rather than borrowing a future primary surface pool.
          if (!secondaryDevice && m_integratedPlaybackSelection && !forceSoftware &&
              KODI::VIDEO::DECODE::AllowsHardwareCandidate(decodeOverride, "vaapi"))
          {
            const auto accelerators = CDVDFactoryCodec::GetHWAccels();
            if (std::find(accelerators.begin(), accelerators.end(), "vaapi-integrated") !=
                accelerators.end())
              ownedVaapiDevice = VAAPI::CDecoder::CreateSecondaryDecodeDevice();
            secondaryDevice = ownedVaapiDevice;
          }
#endif
          const bool hardwareRequested = secondaryDevice != nullptr;
          auto secondaryStatus = m_secondaryContributorDecoder->Initialize(
              *parameters, {1, AV_TIME_BASE}, secondaryDevice);
          av_buffer_unref(&ownedVaapiDevice);
          if (hardwareRequested && secondaryStatus != FFmpegSecondaryContributorDecoderStatus::READY)
          {
            CLog::Log(LOGWARNING,
                      "ENHANCED-CONTRIBUTOR hardware decoder open failed; retaining software EL");
            m_secondaryContributorDecoder.reset();
            m_secondaryContributorDecoder =
                std::make_unique<FFmpegSecondaryContributorDecoder>(*m_secondaryContributorMailbox);
            secondaryStatus =
                m_secondaryContributorDecoder->Initialize(*parameters, {1, AV_TIME_BASE});
          }
          if (secondaryStatus != FFmpegSecondaryContributorDecoderStatus::READY)
          {
            CLog::Log(LOGDEBUG,
                      "ENHANCED-CONTRIBUTOR qualification source=packed-profile-7 outcome=disabled "
                      "reason={}",
                      FFmpegSecondaryContributorDecoderStatusName(secondaryStatus));
            m_secondaryContributorDecoder.reset();
            m_secondaryContributorMailbox.reset();
            av_bsf_free(&m_primaryP7Splitter);
          }
          else
          {
            ConfigurePendingPrimaryCapacity();
            ConfigurePackedP7InputAdmissionCapacity();
            m_secondaryContributorProductionEnabled = true;
            ConfigureSecondaryContributorMailboxCapacity();
            LogPackedP7DecoderCapacity(KODI::VIDEO::VideoLifecycleTransitionReason::OPEN);
            CLog::Log(LOGDEBUG, "ENHANCED-CONTRIBUTOR detected packed Profile-7 source; "
                                "primary BL+RPU and secondary EL decoding enabled");
          }
        }
      }
      avcodec_parameters_free(&parameters);
    }
  }
  return true;
}

StartupDecodeOverride CDVDVideoCodecFFmpeg::GetPlaybackDecodePreference() const
{
  if (m_integratedPlaybackSelection)
    return m_playbackDecodePreference;
  // A non-playback consumer that requires software decode is not governed by the
  // process-wide playback override.
  if (m_softwareOnlyConsumer)
    return StartupDecodeOverride::SOFTWARE;

  const auto appParams = CServiceBroker::GetAppParams();
  return appParams ? appParams->GetDecodeOverride() : StartupDecodeOverride::AUTO;
}

void CDVDVideoCodecFFmpeg::Dispose()
{
  InvalidatePackedP7InputAdmissions(KODI::VIDEO::VideoLifecycleTransitionReason::SHUTDOWN);
  InvalidatePendingPrimaryContributors(0,
                                       KODI::VIDEO::VideoLifecycleTransitionReason::SHUTDOWN);
  if (m_secondaryContributorMailbox)
  {
    CLog::Log(
        LOGDEBUG,
        "ENHANCED-CONTRIBUTOR mailbox-invalidation oldTimeline={} newTimeline={} "
        "oldEpoch={} newEpoch={} pending={} reason={}",
        m_secondaryContributorMailbox->GetActiveTimelineGeneration(), 0, m_pictureEpoch, 0,
        m_secondaryContributorMailbox->HasPendingContributor(),
        KODI::VIDEO::VideoLifecycleTransitionReasonName(m_secondaryContributorTransitionReason));
  }
  m_secondaryContributorDecoder.reset();
  m_secondaryContributorMailbox.reset();
  av_bsf_free(&m_primaryP7Splitter);
  m_secondaryContributorFailure.reset();
  m_secondaryContributorAssociationLogged = false;
  av_frame_free(&m_pFrame);
  av_frame_free(&m_pDecodedFrame);
  av_frame_free(&m_pFilterFrame);
  avcodec_free_context(&m_pCodecContext);
  // Drop the bridge only after the codec context has released its device ref.
  m_vulkanDecodeSession.reset();

  if (m_pHardware)
  {
    m_pHardware->Release();
    m_pHardware = nullptr;
  }

  FilterClose();
}

void CDVDVideoCodecFFmpeg::SetFilters()
{
  // ask codec to do deinterlacing if possible
  EINTERLACEMETHOD mInt = m_processInfo.GetVideoSettings().m_InterlaceMethod;

  if (!m_processInfo.Supports(mInt))
    mInt = m_processInfo.GetFallbackDeintMethod();

  unsigned int filters = 0;

  if (mInt != VS_INTERLACEMETHOD_NONE && m_interlaced)
  {
    if (mInt == VS_INTERLACEMETHOD_DEINTERLACE)
      filters = FILTER_DEINTERLACE_ANY;
    else if (mInt == VS_INTERLACEMETHOD_DEINTERLACE_HALF)
      filters = FILTER_DEINTERLACE_ANY | FILTER_DEINTERLACE_HALFED;

    if (filters)
      filters |= FILTER_DEINTERLACE_FLAGGED;
  }

  if (m_codecControlFlags & DVD_CODEC_CTRL_ROTATE)
    filters |= FILTER_ROTATE;

  m_filters_next.clear();

  if (filters & FILTER_ROTATE)
  {
    switch (m_iOrientation)
    {
      case 90:
        m_filters_next += "transpose=1";
        break;
      case 180:
        m_filters_next += "vflip,hflip";
        break;
      case 270:
        m_filters_next += "transpose=2";
        break;
      default:
        break;
    }
  }

  if (filters & FILTER_DEINTERLACE_BWDIF)
  {
    if (filters & FILTER_DEINTERLACE_HALFED)
      m_filters_next = "bwdif=0:-1";
    else
      m_filters_next = "bwdif=1:-1";

    if (filters & FILTER_DEINTERLACE_FLAGGED)
      m_filters_next += ":1";
  }
}

void CDVDVideoCodecFFmpeg::UpdateName()
{
  if (m_pCodecContext->codec->name)
    m_name = std::string("ff-") + m_pCodecContext->codec->name;
  else
    m_name = "ffmpeg";

  if (m_pHardware)
    m_name += "-" + m_pHardware->Name();

  m_processInfo.SetVideoDecoderName(m_name, m_pHardware ? true : false);

  CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - Updated codec: {}", m_name);
}

#if LIBAVCODEC_VERSION_MAJOR < 60
union pts_union
{
  double pts_d;
  int64_t pts_i;
};

static int64_t pts_dtoi(double pts)
{
  pts_union u;
  u.pts_d = pts;
  return u.pts_i;
}
#endif

bool CDVDVideoCodecFFmpeg::AddData(const DemuxPacket& packet)
{
  if (!m_pCodecContext)
    return true;

  if (!packet.pData)
    return true;

  // Input after the end of a stream starts a new one. Enhancement input ends
  // at the same drain point as primary input.
  if (m_eof || (m_secondaryContributorDecoder && m_secondaryContributorDecoder->HasInputEnded()))
  {
    Reset();
  }

  MakeOwnedFFmpegVideoPacketResult ownedPacket =
      MakeOwnedFFmpegVideoPacket(packet, m_pictureEpoch);
  if (!ownedPacket.IsSuccess())
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - owned packet creation failed status={}",
              __FUNCTION__, static_cast<int>(ownedPacket.status));
    return false;
  }

  if (m_secondaryContributorDecoder)
  {
    if (const auto* provenance = GetFFmpegVideoPacketProvenance(ownedPacket.packet->opaque_ref))
    {
      KODI::VIDEO::FelVideoCapture::GetInstance().ObservePacket(
          packet.iStreamId, *ownedPacket.packet, provenance->contributor,
          provenance->decoderEpoch, KODI::VIDEO::FelCapturePacketStage::PACKED_ACCESS_UNIT);
    }
    ConfigurePackedP7InputAdmissionCapacity();
    m_packedP7InputAdmissions.PruneCompleted();

    // A primary-consumed admission may still be waiting for its exact
    // secondary contributor. Retry that source identity opportunistically
    // once the decoder no longer holds an undeliverable decoded output.
    if (!m_secondaryContributorDecoder->HasPendingDecodedContributor())
    {
      if (auto* pendingSecondary = m_packedP7InputAdmissions.OldestSecondary();
          pendingSecondary && !SubmitPackedP7Secondary(*pendingSecondary) &&
          !m_secondaryContributorDecoder->HasPendingDecodedContributor())
      {
        return false;
      }
      m_packedP7InputAdmissions.PruneCompleted();
    }

    const auto admissionResult = m_packedP7InputAdmissions.Admit(
        std::move(ownedPacket.packet), {packet.pts, packet.dts, packet.recoveryPoint});
    const SourceContributorIdentity identity{packet.m_packetSequence, packet.m_timelineGeneration};

    if (admissionResult == PackedP7InputAdmissionQueue::AdmitResult::INVALID_PACKET)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "PLAYBACK-FEL packet admission identity={}:{} result=INVALID_PACKET pendingDepth={}",
          identity.packetSequence, identity.timelineGeneration, m_packedP7InputAdmissions.Size());
      return false;
    }
    if (admissionResult == PackedP7InputAdmissionQueue::AdmitResult::CAPACITY_EXHAUSTED)
    {
      // Neither branch has received this packet. The caller may retry without
      // duplicating a secondary source submission.
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "PLAYBACK-FEL packet admission identity={}:{} primaryConsumed=false "
          "secondaryConsumed=false result=RETRY pendingDepth={}",
          identity.packetSequence, identity.timelineGeneration, m_packedP7InputAdmissions.Size());
      return false;
    }
    if (admissionResult == PackedP7InputAdmissionQueue::AdmitResult::PRIMARY_ALREADY_CONSUMED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGWARNING,
                                "PLAYBACK-FEL packet admission identity={}:{} primaryConsumed=true "
                                "secondaryConsumed=true result=RETRY pendingDepth={}",
                                identity.packetSequence, identity.timelineGeneration,
                                m_packedP7InputAdmissions.Size());
      return true;
    }

    auto* admission = m_packedP7InputAdmissions.Find(identity);
    if (!admission)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "PLAYBACK-FEL packet admission identity={}:{} result=INTERNAL_MISSING_ADMISSION",
          identity.packetSequence, identity.timelineGeneration);
      return false;
    }

    // Secondary source ownership is ordered independently of primary decode.
    // A newly admitted AU must never acquire secondary-decoder ownership ahead
    // of an older admission whose exact enhancement branch is still unsent.
    // OldestSecondary() is the sole scheduling authority for secondary input.
    // A failure can surface on any decoder call, including mailbox retries.
    static_cast<void>(ObserveSecondaryContributorFailure());
    if (m_secondaryContributorProductionEnabled && !IsEnhancementDecodeUnavailable() &&
        !m_secondaryContributorDecoder->HasPendingDecodedContributor())
    {
      if (auto* pendingSecondary = m_packedP7InputAdmissions.OldestSecondary();
          pendingSecondary)
      {
        if (pendingSecondary->identity != admission->identity)
        {
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                                    "PLAYBACK-FEL secondary ordering current={}:{} selected={}:{} "
                                    "action=OLDER_SECONDARY_FIRST",
                                    admission->identity.packetSequence,
                                    admission->identity.timelineGeneration,
                                    pendingSecondary->identity.packetSequence,
                                    pendingSecondary->identity.timelineGeneration);
        }

        if (!SubmitPackedP7Secondary(*pendingSecondary) &&
            !m_secondaryContributorDecoder->HasPendingDecodedContributor() &&
            !ObserveSecondaryContributorFailure())
        {
          return false;
        }
      }
    }

    if (!admission->secondaryConsumed &&
        (!m_secondaryContributorProductionEnabled || IsEnhancementDecodeUnavailable()))
      admission->secondaryConsumed = true;

    const bool secondaryConsumed = admission->secondaryConsumed;
    const bool primaryPumpAdvanced = PumpPackedP7PrimaryInputAdmissions();
    if (m_primaryP7FilterFailed)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR, "PLAYBACK-P7 packet admission identity={}:{} result=PRIMARY_FILTER_FAILED",
          identity.packetSequence, identity.timelineGeneration);
      return false;
    }
    const bool primaryConsumed = m_packedP7InputAdmissions.IsPrimaryConsumed(identity);
    m_startedInput = true;

    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-FEL packet admission identity={}:{} primaryConsumed={} "
        "secondaryConsumed={} primaryPumpAdvanced={} result={} pendingDepth={}",
        identity.packetSequence, identity.timelineGeneration, primaryConsumed, secondaryConsumed,
        primaryPumpAdvanced,
        admissionResult == PackedP7InputAdmissionQueue::AdmitResult::RETRY_EXISTING
            ? "RETRY"
            : (primaryConsumed ? "FULLY_CONSUMED" : "PARTIALLY_CONSUMED"),
        m_packedP7InputAdmissions.Size());
    LogPackedP7PendingProgress();

    // The source packet is now codec-owned even when the primary decoder has
    // back-pressured. Returning true permits later AUs to feed the independent
    // secondary decoder; their primary packets remain ordered in this queue.
    return true;
  }

  if (packet.recoveryPoint)
    m_started = true;

  m_dts = packet.dts;

#if LIBAVCODEC_VERSION_MAJOR < 60
  m_pCodecContext->reordered_opaque = pts_dtoi(packet.pts);
#endif

  CLog::Log(LOGDEBUG,
            "VIDEOPACKET codec-send sequence={} generation={} pictureEpoch={} "
            "sourcePts={:f} sourceDts={:f} pts={:f} dts={:f} correction={:f} "
            "boundary={} replay={}",
            packet.m_packetSequence, packet.m_timelineGeneration, m_pictureEpoch,
            packet.m_sourcePts, packet.m_sourceDts, packet.pts, packet.dts,
            packet.m_ptsOffsetCorrection, packet.m_recoveryBoundary, packet.m_recoveryReplay);

  int ret = avcodec_send_packet(m_pCodecContext, ownedPacket.packet.get());

  CLog::Log(LOGDEBUG,
            "VIDEOPACKET codec-send-result sequence={} generation={} pictureEpoch={} result={}",
            packet.m_packetSequence, packet.m_timelineGeneration, m_pictureEpoch, ret);

  // try again
  if (ret == AVERROR(EAGAIN))
  {
    return false;
  }
  // error
  else if (ret)
  {
    // handle VC_NOBUFFER error for hw accel
    if (m_pHardware)
    {
      int result = m_pHardware->Check(m_pCodecContext);
      if (result == VC_NOBUFFER)
      {
        return false;
      }
    }
  }

  m_iLastKeyframe++;
  // put a limit on convergence count to avoid huge mem usage on streams without keyframes
  if (m_iLastKeyframe > 300)
    m_iLastKeyframe = 300;

  m_startedInput = true;

  return true;
}

bool CDVDVideoCodecFFmpeg::SubmitPackedP7Secondary(
    PackedP7InputAdmissionQueue::Admission& admission)
{
  OwnedFFmpegVideoPacket secondaryPacket{av_packet_clone(admission.primaryPacket.get())};
  auto status = FFmpegSecondaryContributorDecoderStatus::DECODER_ERROR;
  if (secondaryPacket)
    status = m_secondaryContributorDecoder->Submit(std::move(secondaryPacket));

  // The secondary submission guard is the branch authority. A failed clone or
  // BSF rejection does not reserve the source identity and is retryable. Once
  // the guard holds the identity, an outer AddData retry must never clone and
  // submit this exact AU again; a later decoder failure then remains
  // fail-closed until lifecycle reset.
  admission.secondaryConsumed =
      m_secondaryContributorDecoder->HasReservedSubmission(admission.identity);
  if (admission.secondaryConsumed && m_pendingPrimaryContributors.HasPending())
    ++m_secondaryInputsSincePending;

  if (status == FFmpegSecondaryContributorDecoderStatus::READY)
  {
    m_secondaryContributorFailure.reset();
    return admission.secondaryConsumed;
  }

  if (status == FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
  {
    // Mailbox occupancy is expected downstream flow control. Keep the source
    // admission retryable without turning it into qualification failure noise.
    m_secondaryContributorFailure.reset();
    return admission.secondaryConsumed;
  }

  if (m_secondaryContributorFailure != status)
  {
    CLog::Log(LOGDEBUG,
              "ENHANCED-CONTRIBUTOR qualification source=packed-profile-7 outcome=rejected "
              "reason={}",
              FFmpegSecondaryContributorDecoderStatusName(status));
    m_secondaryContributorFailure = status;
  }
  return admission.secondaryConsumed;
}

bool CDVDVideoCodecFFmpeg::InitializePackedP7PrimarySplitter(const AVCodecParameters& input)
{
  const AVBitStreamFilter* filter = av_bsf_get_by_name("dovi_split");
  if (!filter || av_bsf_alloc(filter, &m_primaryP7Splitter) < 0)
    return false;

  // Use the named FFmpeg mode rather than duplicating the private numeric
  // option value. The primary decoder must see the BL plus RPU, never the
  // UNSPEC63-wrapped enhancement-layer payload of a packed Profile-7 AU.
  if (avcodec_parameters_copy(m_primaryP7Splitter->par_in, &input) < 0 ||
      av_opt_set(m_primaryP7Splitter->priv_data, "mode", "bl_rpu", AV_OPT_SEARCH_CHILDREN) < 0)
  {
    av_bsf_free(&m_primaryP7Splitter);
    return false;
  }
  m_primaryP7Splitter->time_base_in = {1, AV_TIME_BASE};
  if (av_bsf_init(m_primaryP7Splitter) < 0)
  {
    av_bsf_free(&m_primaryP7Splitter);
    return false;
  }
  return true;
}

void CDVDVideoCodecFFmpeg::ResetPackedP7PrimarySplitter() noexcept
{
  if (m_primaryP7Splitter)
    av_bsf_flush(m_primaryP7Splitter);
  m_primaryP7FilterFailed = false;
}

CDVDVideoCodecFFmpeg::PackedP7PrimaryFilterStatus
CDVDVideoCodecFFmpeg::FilterPackedP7Primary(PackedP7InputAdmissionQueue::Admission& admission)
{
  using FilterState = PackedP7InputAdmissionQueue::Admission::PrimaryFilterState;

  if (!m_primaryP7Splitter || !admission.primaryPacket)
    return PackedP7PrimaryFilterStatus::FAILED;

  if (admission.primaryFilterState == FilterState::FILTERED &&
      admission.primaryFilteredPacket)
  {
    return PackedP7PrimaryFilterStatus::READY;
  }

  if (admission.primaryFilterState == FilterState::RAW_PENDING)
  {
    if (!admission.primaryFilterInputPacket)
      admission.primaryFilterInputPacket.reset(av_packet_clone(admission.primaryPacket.get()));
    if (!admission.primaryFilterInputPacket)
      return PackedP7PrimaryFilterStatus::FAILED;

    LogPackedP7PacketNals("packed", admission.identity, *admission.primaryFilterInputPacket,
                          HvccNalLengthSize(m_primaryP7Splitter->par_in));

    const int sendResult =
        av_bsf_send_packet(m_primaryP7Splitter, admission.primaryFilterInputPacket.get());
    if (sendResult == AVERROR(EAGAIN))
    {
      // The queue only ever filters its FIFO primary head. Therefore an
      // unread predecessor output is an ownership violation, not permission
      // to submit another source AU or replay this one under a new identity.
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "PLAYBACK-P7 primary filter rejected predicate=UNEXPECTED_BSF_BACKPRESSURE "
          "identity={}:{}",
          admission.identity.packetSequence, admission.identity.timelineGeneration);
      return PackedP7PrimaryFilterStatus::FAILED;
    }
    if (sendResult < 0)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR,
          "PLAYBACK-P7 primary filter rejected predicate=BSF_SEND_FAILED identity={}:{} "
          "result={}",
          admission.identity.packetSequence, admission.identity.timelineGeneration, sendResult);
      return PackedP7PrimaryFilterStatus::FAILED;
    }

    // av_bsf_send_packet consumes packet references on success. Retain only
    // the empty AVPacket structure for RAII destruction; do not ever replay
    // the packed packet after this transition.
    admission.primaryFilterInputPacket.reset();
    admission.primaryFilterState = FilterState::FILTER_INPUT_ACCEPTED;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG, "PLAYBACK-P7 primary-filter accepted identity={}:{} mode=bl_rpu",
        admission.identity.packetSequence, admission.identity.timelineGeneration);
  }

  OwnedFFmpegVideoPacket filteredPacket{av_packet_alloc()};
  if (!filteredPacket)
    return PackedP7PrimaryFilterStatus::FAILED;

  const int receiveResult = av_bsf_receive_packet(m_primaryP7Splitter, filteredPacket.get());
  if (receiveResult == AVERROR(EAGAIN) || receiveResult == AVERROR_EOF)
  {
    // dovi_split is packet-local. An accepted packed P7 packet which did not
    // yield a BL+RPU packet is ambiguous/malformed for the primary branch and
    // must never fall through to the raw hardware decoder.
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "PLAYBACK-P7 primary filter rejected predicate=MISSING_BL_RPU_OUTPUT identity={}:{}",
        admission.identity.packetSequence, admission.identity.timelineGeneration);
    return PackedP7PrimaryFilterStatus::FAILED;
  }
  if (receiveResult < 0)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "PLAYBACK-P7 primary filter rejected predicate=BSF_RECEIVE_FAILED identity={}:{} "
        "result={}",
        admission.identity.packetSequence, admission.identity.timelineGeneration, receiveResult);
    return PackedP7PrimaryFilterStatus::FAILED;
  }

  const auto* provenance = GetFFmpegVideoPacketProvenance(filteredPacket->opaque_ref);
  if (!provenance || provenance->contributor != admission.identity ||
      provenance->decoderEpoch != m_pictureEpoch)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR,
        "PLAYBACK-P7 primary filter rejected predicate=PROVENANCE_MISMATCH identity={}:{}",
        admission.identity.packetSequence, admission.identity.timelineGeneration);
    return PackedP7PrimaryFilterStatus::FAILED;
  }

  admission.primaryFilteredPacket = std::move(filteredPacket);
  admission.primaryFilterState = FilterState::FILTERED;
  KODI::VIDEO::FelVideoCapture::GetInstance().ObservePacket(
      -1, *admission.primaryFilteredPacket, admission.identity, m_pictureEpoch,
      KODI::VIDEO::FelCapturePacketStage::BL_RPU_ACCESS_UNIT);
  LogPackedP7PacketNals("primary", admission.identity, *admission.primaryFilteredPacket,
                        HvccNalLengthSize(m_primaryP7Splitter->par_out));
  return PackedP7PrimaryFilterStatus::READY;
}

bool CDVDVideoCodecFFmpeg::PumpPackedP7PrimaryInputAdmissions()
{
  while (auto* admission = m_packedP7InputAdmissions.OldestPrimary())
  {
    if (admission->facts.recoveryPoint)
      m_started = true;

    m_dts = admission->facts.dts;

#if LIBAVCODEC_VERSION_MAJOR < 60
    m_pCodecContext->reordered_opaque = pts_dtoi(admission->facts.pts);
#endif

    const PackedP7PrimaryFilterStatus filterStatus = FilterPackedP7Primary(*admission);
    if (filterStatus != PackedP7PrimaryFilterStatus::READY)
    {
      m_primaryP7FilterFailed = filterStatus == PackedP7PrimaryFilterStatus::FAILED;
      return false;
    }

    CLog::Log(LOGDEBUG,
              "VIDEOPACKET codec-send sequence={} generation={} pictureEpoch={} "
              "sourcePts={:f} sourceDts={:f}",
              admission->identity.packetSequence, admission->identity.timelineGeneration,
              m_pictureEpoch, admission->facts.pts, admission->facts.dts);

    const int ret = avcodec_send_packet(m_pCodecContext, admission->primaryFilteredPacket.get());
    CLog::Log(LOGDEBUG,
              "VIDEOPACKET codec-send-result sequence={} generation={} pictureEpoch={} result={}",
              admission->identity.packetSequence, admission->identity.timelineGeneration,
              m_pictureEpoch, ret);

    if (ret == AVERROR(EAGAIN))
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "PLAYBACK-FEL primary decoder backpressure "
          "predicate=AVCODEC_SEND_EAGAIN_RECEIVE_REQUIRED inputSequence={} timeline={} "
          "primaryPendingDepth={} packedInputDepth={} primaryFilteredRetained=true",
          admission->identity.packetSequence, admission->identity.timelineGeneration,
          m_pendingPrimaryContributors.Size(), m_packedP7InputAdmissions.Size());
      return false;
    }

    if (ret && m_pHardware && m_pHardware->Check(m_pCodecContext) == VC_NOBUFFER)
      return false;

    const SourceContributorIdentity identity = admission->identity;
    if (m_packedP7InputAdmissions.CommitOldestPrimary(identity) !=
        PackedP7InputAdmissionQueue::CommitPrimaryResult::COMMITTED)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR, "PLAYBACK-FEL packet admission identity={}:{} result=PRIMARY_COMMIT_REJECTED",
          identity.packetSequence, identity.timelineGeneration);
      return false;
    }
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                              "PLAYBACK-P7 primary-au accepted identity={}:{} branch=primary "
                              "filteredPacketAccepted=true",
                              identity.packetSequence, identity.timelineGeneration);

    ++m_iLastKeyframe;
    // Put a limit on convergence count to avoid huge memory usage on streams
    // without keyframes. This is the same accounting point as the ordinary
    // primary avcodec_send_packet path.
    if (m_iLastKeyframe > 300)
      m_iLastKeyframe = 300;
    m_startedInput = true;
  }

  return true;
}

void CDVDVideoCodecFFmpeg::LogPackedP7PendingProgress() const
{
  if (!m_secondaryContributorMailbox)
    return;

  const auto pending = m_pendingPrimaryContributors.OldestIdentity();
  if (!pending)
    return;

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL pending progress primarySequence={} timeline={} "
      "exactEnhancementAvailable={} secondaryInputsSincePending={} completed=false",
      pending->packetSequence, pending->timelineGeneration,
      m_secondaryContributorMailbox->HasExact(*pending), m_secondaryInputsSincePending);
}

void CDVDVideoCodecFFmpeg::SetPictureEpoch(
    uint32_t epoch,
    KODI::VIDEO::VideoLifecycleTransitionReason reason)
{
  const uint32_t previousEpoch = m_pictureEpoch;
  m_pictureEpoch = epoch;
  m_secondaryContributorTransitionReason = reason;
  if (previousEpoch != epoch)
  {
    const uint64_t timeline = m_secondaryContributorMailbox
                                  ? m_secondaryContributorMailbox->GetActiveTimelineGeneration()
                                  : 0;
    KODI::VIDEO::FelVideoCapture::GetInstance().Invalidate(epoch, timeline,
                                                           "DECODER_EPOCH_CHANGED");
    InvalidatePackedP7InputAdmissions(reason);
    InvalidatePendingPrimaryContributors(m_pendingPrimaryContributors.GetActiveTimelineGeneration(),
                                         reason);
  }
  if (!m_secondaryContributorDecoder)
    return;

  m_secondaryContributorDecoder->SetActiveDecoderEpoch(epoch);
  if (previousEpoch != epoch)
  {
    const uint64_t timeline = m_secondaryContributorMailbox
                                  ? m_secondaryContributorMailbox->GetActiveTimelineGeneration()
                                  : 0;
    CLog::Log(LOGDEBUG,
              "ENHANCED-CONTRIBUTOR decoder-epoch transition oldTimeline={} newTimeline={} "
              "oldEpoch={} newEpoch={} reason={}",
              timeline, timeline, previousEpoch, epoch,
              KODI::VIDEO::VideoLifecycleTransitionReasonName(reason));
    LogPackedP7DecoderCapacity(reason);
  }
}

void CDVDVideoCodecFFmpeg::SetSourceContributorTimeline(
    uint64_t timelineGeneration,
    KODI::VIDEO::VideoLifecycleTransitionReason reason)
{
  const bool timelineChanged =
      m_pendingPrimaryContributors.GetActiveTimelineGeneration() != timelineGeneration;
  if (timelineChanged)
  {
    KODI::VIDEO::FelVideoCapture::GetInstance().Invalidate(
        m_pictureEpoch, timelineGeneration, "PLAYBACK_TIMELINE_CHANGED");
    InvalidatePackedP7InputAdmissions(reason);
    InvalidatePendingPrimaryContributors(timelineGeneration, reason);
  }

  if (m_secondaryContributorDecoder)
  {
    const uint64_t previousTimeline = m_secondaryContributorMailbox->GetActiveTimelineGeneration();
    m_secondaryContributorTransitionReason = reason;
    if (previousTimeline != timelineGeneration)
    {
      CLog::Log(LOGDEBUG,
                "ENHANCED-CONTRIBUTOR mailbox-invalidation oldTimeline={} newTimeline={} "
                "oldEpoch={} newEpoch={} pending={} reason={}",
                previousTimeline, timelineGeneration, m_pictureEpoch, m_pictureEpoch,
                m_secondaryContributorMailbox->HasPendingContributor(),
                KODI::VIDEO::VideoLifecycleTransitionReasonName(reason));
    }
    m_secondaryContributorDecoder->SetActiveTimeline(timelineGeneration);
    LogPackedP7DecoderCapacity(reason);
    m_secondaryContributorFailure.reset();
    m_secondaryContributorAssociationLogged = false;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPicture(VideoPicture* pVideoPicture)
{
  if (!m_startedInput)
  {
    return VC_BUFFER;
  }

  if (m_secondaryContributorDecoder)
  {
    ConfigurePendingPrimaryCapacity();
    ConfigurePackedP7InputAdmissionCapacity();
    // A failure can surface on any decoder call, including mailbox retries.
    static_cast<void>(ObserveSecondaryContributorFailure());
  }

  VCReturn pendingResult = ReleaseCompletedPendingPrimary(pVideoPicture);
  if (pendingResult == VC_PICTURE)
    return VC_PICTURE;

  // Exact enhancement progress must remain runnable even when decoded-primary
  // retention has reached its bound. A fast hardware primary can otherwise
  // fill the retained-primary FIFO while waiting for its exact software EL,
  // then prevent the only branch capable of satisfying that dependency from
  // advancing.
  if (m_secondaryContributorDecoder && !IsEnhancementDecodeUnavailable() &&
      !m_secondaryContributorDecoder->HasPendingDecodedContributor())
  {
    if (auto* pendingSecondary = m_packedP7InputAdmissions.OldestSecondary();
        pendingSecondary && !SubmitPackedP7Secondary(*pendingSecondary) &&
        !m_secondaryContributorDecoder->HasPendingDecodedContributor() &&
        !ObserveSecondaryContributorFailure())
    {
      return VC_ERROR;
    }
    m_packedP7InputAdmissions.PruneCompleted();
  }

  // A drain with every packed source AU consumed is the end of enhancement
  // input, the same point at which the primary decoder is sent its end. The
  // retained FIFO is then resolved here: the player's drain stops at the
  // first VC_BUFFER, so waiting would strand every retained primary.
  if (m_secondaryContributorDecoder && (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) &&
      m_packedP7InputAdmissions.Size() == 0)
  {
    if (ReleasePendingPrimariesAtEnd(pVideoPicture, false) == VC_PICTURE)
      return VC_PICTURE;
  }

  // Secondary progress above may have materialized the exact contributor for
  // the retained FIFO head. Reconcile that dependency before containing
  // further primary receive/output work.
  pendingResult = ReleaseCompletedPendingPrimary(pVideoPicture);
  if (pendingResult == VC_PICTURE)
    return VC_PICTURE;

  if (m_pendingPrimaryContributors.HasPending() &&
      m_pendingPrimaryContributors.IsAtCapacity())
  {
    // This is containment, not a publication decision. A decoded primary is
    // never discarded merely because the FIFO head awaits its exact EL. The
    // HEVC DPB-derived bound protects CVideoBuffer ownership once libavcodec
    // requires receive-side progress; the packed-input queue remains bounded.
    // Secondary progress has already been given one bounded opportunity above.
    if (!m_primaryDrainDeferredLogged)
    {
      const auto head = m_pendingPrimaryContributors.OldestIdentity();
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGDEBUG,
          "PLAYBACK-FEL decoded primary containment "
          "predicate=DECODED_PRIMARY_FIFO_AT_CAPACITY headSequence={} headTimeline={} "
          "fifoDepth={} fifoCapacity={} packedInputDepth={} primaryReceiveDeferred=true",
          head ? head->packetSequence : 0, head ? head->timelineGeneration : 0,
          m_pendingPrimaryContributors.Size(), m_pendingPrimaryContributors.MaximumDepth(),
          m_packedP7InputAdmissions.Size());
      m_primaryDrainDeferredLogged = true;
    }
    return VC_BUFFER;
  }
  m_primaryDrainDeferredLogged = false;

  // A source packet may already be owned by this codec even when the primary
  // decoder previously returned EAGAIN. Retrying it here is primary-only;
  // the secondary branch has already consumed its exact source identity.
  const bool primaryInputAdvanced =
      !m_secondaryContributorDecoder || PumpPackedP7PrimaryInputAdmissions();
  if (m_primaryP7FilterFailed)
    return VC_ERROR;
  if (m_eof)
    return ReturnEndOfStream(pVideoPicture);

  // handle hw accelerators first, they may have frames ready
  if (m_pHardware)
  {
    int flags = m_codecControlFlags;
    flags &= ~DVD_CODEC_CTRL_DRAIN;
    m_pHardware->SetCodecControl(flags);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, nullptr);
    if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        // Only a completed hardware picture supplies decoder-route evidence.
        pVideoPicture->decoderRoute = m_pHardware->Name() == "vaapi"
                                          ? KODI::VIDEO::VideoDecoderRoute::VAAPI
                                          : KODI::VIDEO::VideoDecoderRoute::OTHER_HARDWARE;
        return FinalizePictureForOutput(pVideoPicture);
      }
      else
        return VC_ERROR;
    }
    else if (ret == VC_REOPEN)
    {
      m_decoderState = STATE_NONE;
      return ret;
    }
    else if (ret == VC_BUFFER)
      ;
    else if (ret == VC_FATAL)
      return HandleHwFatal();
    else
      return ret;
  }
  else if (m_pFilterGraph && !m_filterEof)
  {
    CDVDVideoCodec::VCReturn ret = FilterProcess(nullptr);
    if (ret == VC_PICTURE)
    {
      if (!SetPictureParams(pVideoPicture))
        return VC_ERROR;
      return FinalizePictureForOutput(pVideoPicture);
    }
    else if (ret == VC_BUFFER)
      ;
    else
      return ret;
  }

  // process ffmpeg
  if ((m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) &&
      (!m_secondaryContributorDecoder ||
       (primaryInputAdvanced && m_packedP7InputAdmissions.Size() == 0)))
  {
    AVPacket* avpkt = av_packet_alloc();
    if (!avpkt)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
                strerror(errno));
      return VC_ERROR;
    }
    avpkt->data = nullptr;
    avpkt->size = 0;
    avpkt->dts = AV_NOPTS_VALUE;
    avpkt->pts = AV_NOPTS_VALUE;
    avcodec_send_packet(m_pCodecContext, avpkt);

    av_packet_free(&avpkt);
  }

  int ret = avcodec_receive_frame(m_pCodecContext, m_pDecodedFrame);

  if (m_decoderState == STATE_HW_FAILED && !m_pHardware)
  {
    const auto decodeOverride = GetPlaybackDecodePreference();
    if (KODI::VIDEO::DECODE::ResolveHardwareNegotiationFailure(decodeOverride) ==
        KODI::VIDEO::DECODE::HardwareNegotiationFailureAction::TERMINAL)
    {
      KODI_VIDEO_DIAGNOSTIC_LOG(
          LOGERROR, "VIDEO-DECODE failure=FORCED_HARDWARE_UNAVAILABLE action=TERMINAL codec={}",
          m_pCodecContext ? m_pCodecContext->codec_id : AV_CODEC_ID_NONE);
      return VC_FATAL;
    }
    return VC_REOPEN;
  }

  if (m_iLastKeyframe < m_pCodecContext->has_b_frames + 2)
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;

  if (ret == AVERROR_EOF)
  {
    // next drain hw accel or filter
    if (m_pHardware)
    {
      int flags = m_codecControlFlags;
      flags |= DVD_CODEC_CTRL_DRAIN;
      m_pHardware->SetCodecControl(flags);
      int ret = m_pHardware->Decode(m_pCodecContext, nullptr);
      if (ret == VC_PICTURE)
      {
        if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
        {
          m_hwFailedCount = 0;
          // Only a completed hardware picture supplies decoder-route evidence.
          pVideoPicture->decoderRoute = m_pHardware->Name() == "vaapi"
                                            ? KODI::VIDEO::VideoDecoderRoute::VAAPI
                                            : KODI::VIDEO::VideoDecoderRoute::OTHER_HARDWARE;
          return FinalizePictureForOutput(pVideoPicture);
        }
        else
          return VC_ERROR;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof hw accel");
        // Retained primaries are released before the end is reported: the
        // player's drain stops at VC_EOF.
        return ReturnEndOfStream(pVideoPicture);
      }
    }
    else if (m_pFilterGraph && !m_filterEof)
    {
      int ret = FilterProcess(nullptr);
      if (ret == VC_PICTURE)
      {
        if (!SetPictureParams(pVideoPicture))
          return VC_ERROR;
        else
          return FinalizePictureForOutput(pVideoPicture);
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof filter");
        // Retained primaries are released before the end is reported: the
        // player's drain stops at VC_EOF.
        return ReturnEndOfStream(pVideoPicture);
      }
    }
    else
    {
      m_eof = true;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof");
      // Retained primaries are released before the end is reported: the
      // player's drain stops at VC_EOF.
      return ReturnEndOfStream(pVideoPicture);
    }
  }
  else if (ret == AVERROR(EAGAIN))
  {
    return VC_BUFFER;
  }
  else if (ret)
  {
    CLog::Log(LOGERROR, "{} - avcodec_receive_frame returned failure", __FUNCTION__);
    if (m_vulkanDecodeSession && m_vulkanDecodeSession->selected)
    {
      if (GetPlaybackDecodePreference() == StartupDecodeOverride::VULKAN)
      {
        CLog::Log(LOGERROR,
                  "VIDEO-DECODE requested=VULKAN forced=true result=FAILED reason=DECODED_FRAME_RECEIVE_FAILED codec={}",
                  m_hints.codec);
        return VC_ERROR;
      }
      CLog::Log(LOGWARNING,
                "VulkanDecode codec={} receive failed after Vulkan format selection; reopening "
                "through existing fallback",
                m_hints.codec);
      RetireVulkanDecodeSessionForFallback(m_pCodecContext, m_vulkanDecodeSession);
      m_decoderState = STATE_HW_FAILED;
      return VC_REOPEN;
    }
    return VC_ERROR;
  }

  if (m_vulkanDecodeSession &&
      KODI::RENDERING::VULKAN::DECODE::ResolveVulkanDecodedFrameAction(
          m_vulkanDecodeSession->selected, static_cast<AVPixelFormat>(m_pDecodedFrame->format)) ==
          KODI::RENDERING::VULKAN::DECODE::VulkanDecodedFrameAction::REOPEN_WITH_FALLBACK)
  {
    if (GetPlaybackDecodePreference() == StartupDecodeOverride::VULKAN)
    {
      CLog::Log(LOGERROR,
                "VIDEO-DECODE requested=VULKAN forced=true result=FAILED reason=WRONG_DECODED_FORMAT codec={} format={}",
                m_hints.codec, m_pDecodedFrame->format);
      return VC_ERROR;
    }
    CLog::Log(LOGWARNING,
              "VulkanDecode codec={} selected Vulkan format but decoder returned format={}; "
              "reopening through existing fallback",
              m_hints.codec, m_pDecodedFrame->format);
    pVideoPicture->vulkanDecodedPicture.reset();
    RetireVulkanDecodeSessionForFallback(m_pCodecContext, m_vulkanDecodeSession);
    m_decoderState = STATE_HW_FAILED;
    return VC_REOPEN;
  }

#if LIBAVCODEC_VERSION_MAJOR >= 60
  if (const auto* provenance = GetFFmpegVideoPacketProvenance(m_pDecodedFrame->opaque_ref))
  {
    CLog::Log(LOGDEBUG,
              "VIDEOPACKET codec-frame sequence={} generation={} pictureEpoch={} "
              "opaqueSize={} recovered=true",
              provenance->contributor.packetSequence, provenance->contributor.timelineGeneration,
              provenance->decoderEpoch, m_pDecodedFrame->opaque_ref->size);
  }
  else
  {
    CLog::Log(LOGDEBUG,
              "VIDEOPACKET codec-frame sequence=0 generation=0 pictureEpoch=0 "
              "opaqueSize={} recovered=false",
              m_pDecodedFrame->opaque_ref ? m_pDecodedFrame->opaque_ref->size : 0);
  }
#endif

  // here we got a frame
  int64_t framePTS = m_pDecodedFrame->best_effort_timestamp;

  if (m_pCodecContext->skip_frame > AVDISCARD_DEFAULT)
  {
    if (m_dropCtrl.m_state == CDropControl::VALID && m_dropCtrl.m_lastPTS != AV_NOPTS_VALUE &&
        framePTS != AV_NOPTS_VALUE &&
        framePTS > (m_dropCtrl.m_lastPTS + m_dropCtrl.m_diffPTS * 1.5))
    {
      m_droppedFrames++;
      if (m_interlaced)
        m_droppedFrames++;
    }
  }
  m_dropCtrl.Process(framePTS, m_pCodecContext->skip_frame > AVDISCARD_DEFAULT);

  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_KEY)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  // AV1 with keyframe-filtering=2 encodes hidden keyframes (show_frame=0) that
  // are decoded but never output. The first visible frame is INTER, not KEY.
  // The decoder only outputs frames with valid references, so trust it.
  else if (m_pCodecContext->codec_id == AV_CODEC_ID_AV1 && !m_started)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_INTERLACED)
    m_interlaced = true;
  else
    m_interlaced = false;

  if (!m_processInfo.GetVideoInterlaced() && m_interlaced)
    m_processInfo.SetVideoInterlaced(m_interlaced);

  if (!m_started)
  {
    int frames = 300;
    if (m_dropCtrl.m_state == CDropControl::VALID)
      frames = static_cast<int>(6000000 / m_dropCtrl.m_diffPTS);
    if (m_iLastKeyframe >= frames && m_pDecodedFrame->pict_type == AV_PICTURE_TYPE_I)
    {
      m_started = true;
    }
    else
    {
      // This primary never reaches the retained FIFO, so the enhancement picture
      // decoded for it can never pair. Withdraw it rather than let it occupy the
      // bounded mailbox ahead of pictures that will be presented.
      if (m_secondaryContributorMailbox && m_secondaryContributorProductionEnabled)
      {
        if (const auto* provenance = GetFFmpegVideoPacketProvenance(m_pDecodedFrame->opaque_ref))
          m_secondaryContributorMailbox->Withdraw(provenance->contributor);
      }
      av_frame_unref(m_pDecodedFrame);
      return VC_BUFFER;
    }
  }

  // push the frame to hw decoder for further processing
  if (m_pHardware)
  {
    av_frame_unref(m_pFrame);
    av_frame_move_ref(m_pFrame, m_pDecodedFrame);

    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::VIDEO, LOGDEBUG,
        "Q2A3-SCAN RAW-FFMPEG pts={} flags=0x{:x} interlaced={} topFirst={} repeatPict={}",
        m_pFrame->best_effort_timestamp, static_cast<unsigned int>(m_pFrame->flags),
        (m_pFrame->flags & AV_FRAME_FLAG_INTERLACED) != 0,
        (m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) != 0, m_pFrame->repeat_pict);

    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, m_pFrame);
    if (ret == VC_FLUSHED)
    {
      Reset();
      return ret;
    }
    else if (ret == VC_FATAL)
    {
      return HandleHwFatal();
    }
    else if (ret == VC_REOPEN)
    {
      m_decoderState = STATE_NONE;
      return ret;
    }
    else if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        // Only a completed hardware picture supplies decoder-route evidence.
        pVideoPicture->decoderRoute = m_pHardware->Name() == "vaapi"
                                          ? KODI::VIDEO::VideoDecoderRoute::VAAPI
                                          : KODI::VIDEO::VideoDecoderRoute::OTHER_HARDWARE;
        return FinalizePictureForOutput(pVideoPicture);
      }
      else
        return VC_ERROR;
    }

    return ret;
  }
  // process filters for sw decoding
  else
  {
    if (m_pDecodedFrame->format == AV_PIX_FMT_VULKAN)
    {
      // Vulkan frames are opaque. Do not pass them through CPU filters or
      // software scaling; retain the FFmpeg frame and leave rendering unwired.
      av_frame_unref(m_pFrame);
      av_frame_move_ref(m_pFrame, m_pDecodedFrame);
      if (!SetPictureParams(pVideoPicture))
        return VC_ERROR;
      return FinalizePictureForOutput(pVideoPicture);
    }

    SetFilters();

    bool need_scale = std::ranges::find(m_formats, m_pCodecContext->pix_fmt) == m_formats.end();

    bool need_reopen = false;
    if (m_filters != m_filters_next)
      need_reopen = true;

    if (!m_filters_next.empty() && m_filterEof)
      need_reopen = true;

    if (m_pFilterIn)
    {
      if (m_pFilterIn->outputs[0]->format != m_pCodecContext->pix_fmt ||
          m_pFilterIn->outputs[0]->w != m_pCodecContext->width ||
          m_pFilterIn->outputs[0]->h != m_pCodecContext->height)
        need_reopen = true;
    }

    // try to setup new filters
    if (need_reopen || (need_scale && m_pFilterGraph == nullptr))
    {
      m_filters = m_filters_next;

      if (FilterOpen(m_filters, need_scale) < 0)
        FilterClose();
    }

    if (m_pFilterGraph && !m_filterEof)
    {
      CDVDVideoCodec::VCReturn ret = FilterProcess(m_pDecodedFrame);
      if (ret != VC_PICTURE)
        return VC_NONE;
    }
    else
    {
      av_frame_unref(m_pFrame);
      av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    }

    if (!SetPictureParams(pVideoPicture))
      return VC_ERROR;
    else
      return FinalizePictureForOutput(pVideoPicture);
  }

  return VC_NONE;
}

bool CDVDVideoCodecFFmpeg::SetPictureParams(VideoPicture* pVideoPicture)
{
  pVideoPicture->decoderRoute = KODI::VIDEO::VideoDecoderRoute::UNKNOWN;
  pVideoPicture->vulkanDecodedPicture.reset();
  if (!GetPictureCommon(pVideoPicture))
    return false;

  if (m_pFrame->format == AV_PIX_FMT_VULKAN)
  {
    const char* retainFailure = nullptr;
    pVideoPicture->vulkanDecodedPicture =
        KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture::Retain(m_pFrame,
                                                                      &retainFailure);
    const AVHWFramesContext* frames =
        m_pFrame->hw_frames_ctx && m_pFrame->hw_frames_ctx->data
            ? reinterpret_cast<const AVHWFramesContext*>(m_pFrame->hw_frames_ctx->data)
            : nullptr;
    const char* swFormat = frames ? av_get_pix_fmt_name(frames->sw_format) : nullptr;
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-CARRIER retain={} frameFormat=AV_PIX_FMT_VULKAN hwFramesContext={} "
        "swFormat={} width={} height={} frame={}:{}:{}",
        pVideoPicture->vulkanDecodedPicture ? "success" : "failure", frames ? "present" : "absent",
        swFormat ? swFormat : "unknown", m_pFrame->width, m_pFrame->height,
        pVideoPicture->identity.epoch, pVideoPicture->identity.sequence,
        pVideoPicture->identity.timelineGeneration);
    if (!pVideoPicture->vulkanDecodedPicture)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-DECODE-CARRIER-FAIL frame={}:{}:{} reason={}",
                                 pVideoPicture->identity.epoch, pVideoPicture->identity.sequence,
                                 pVideoPicture->identity.timelineGeneration,
                                 retainFailure ? retainFailure : "unknown_retain_failure");
      CLog::Log(LOGERROR,
                "VulkanDecode codec={} returned AV_PIX_FMT_VULKAN frame that could not be retained",
                m_hints.codec);
      return false;
    }
    // Record success only after the opaque Vulkan frame was retained.
    pVideoPicture->decoderRoute = KODI::VIDEO::VideoDecoderRoute::VULKAN_VIDEO;

    if (m_vulkanDecodeSession)
    {
      const auto& layout = pVideoPicture->sourceColorState.layout;
      const char* pixelFormat = av_get_pix_fmt_name(layout.pixelFormat);
      std::ostringstream key;
      key << Vd5SourceLayoutName(layout.kind) << ':' << (pixelFormat ? pixelFormat : "unknown")
          << ':' << static_cast<unsigned int>(layout.planeCount) << ':'
          << static_cast<unsigned int>(layout.sampleDepth) << ':'
          << static_cast<unsigned int>(layout.storageDepth) << ':' << layout.codedWidth << 'x'
          << layout.codedHeight << ':' << Vd5ScanName(pVideoPicture->sourceScanState.scan);
      if (m_vulkanDecodeSession->lastVd5SourceConfiguration != key.str())
      {
        m_vulkanDecodeSession->lastVd5SourceConfiguration = key.str();
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGINFO,
            "VULKAN-DECODE-SOURCE layout={} pixelFormat={} planeCount={} sampleDepth={} "
            "storageDepth={} "
            "coded={}x{} scan={} frame={}:{}:{}",
            Vd5SourceLayoutName(layout.kind), pixelFormat ? pixelFormat : "unknown",
            static_cast<unsigned int>(layout.planeCount),
            static_cast<unsigned int>(layout.sampleDepth),
            static_cast<unsigned int>(layout.storageDepth), layout.codedWidth, layout.codedHeight,
            Vd5ScanName(pVideoPicture->sourceScanState.scan), pVideoPicture->identity.epoch,
            pVideoPicture->identity.sequence, pVideoPicture->identity.timelineGeneration);
      }
    }
  }

  pVideoPicture->iFlags |= m_pFrame->data[0] ? 0 : DVP_FLAG_DROPPED;

  if (pVideoPicture->videoBuffer)
    pVideoPicture->videoBuffer->Release();
  pVideoPicture->videoBuffer = nullptr;

  // SetRef() moves m_pFrame into the buffer and resets the source AVFrame.
  // Retain its completed format for per-picture software decoder provenance.
  const AVPixelFormat completedFrameFormat = static_cast<AVPixelFormat>(m_pFrame->format);
  CVideoBufferFFmpeg* buffer = dynamic_cast<CVideoBufferFFmpeg*>(m_videoBufferPool->Get());
  buffer->SetRef(m_pFrame);
  pVideoPicture->videoBuffer = buffer;

  if (completedFrameFormat != AV_PIX_FMT_VULKAN && m_postProc && m_processInfo.GetVideoSettings().m_PostProcess)
  {
    m_postProc->SetType(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoPPFFmpegPostProc,
        false);
    m_postProc->Process(pVideoPicture);
  }

  if (pVideoPicture->decoderRoute == KODI::VIDEO::VideoDecoderRoute::UNKNOWN)
  {
    // A plain CPU FFmpeg frame is a software-decoded primary. Opaque and
    // unrecognised hardware formats deliberately remain UNKNOWN.
    const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(completedFrameFormat);
    if (format && (format->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0)
      pVideoPicture->decoderRoute = KODI::VIDEO::VideoDecoderRoute::SOFTWARE;
  }

  return true;
}

void CDVDVideoCodecFFmpeg::Reset()
{
  KODI::VIDEO::FelVideoCapture::GetInstance().Invalidate(0, 0, "DECODER_RESET_OR_FLUSH");
  InvalidatePackedP7InputAdmissions(m_secondaryContributorTransitionReason);
  InvalidatePendingPrimaryContributors(m_pendingPrimaryContributors.GetActiveTimelineGeneration(),
                                       m_secondaryContributorTransitionReason);
  if (m_secondaryContributorDecoder)
  {
    const uint64_t timeline = m_secondaryContributorMailbox->GetActiveTimelineGeneration();
    CLog::Log(
        LOGDEBUG,
        "ENHANCED-CONTRIBUTOR mailbox-invalidation oldTimeline={} newTimeline={} "
        "oldEpoch={} newEpoch={} pending={} reason={}",
        timeline, timeline, m_pictureEpoch, m_pictureEpoch,
        m_secondaryContributorMailbox->HasPendingContributor(),
        KODI::VIDEO::VideoLifecycleTransitionReasonName(m_secondaryContributorTransitionReason));
    m_secondaryContributorDecoder->Reset(0);
    LogPackedP7DecoderCapacity(m_secondaryContributorTransitionReason);
  }
  m_secondaryContributorFailure.reset();
  m_secondaryContributorAssociationLogged = false;
  m_started = false;
  m_startedInput = false;
  m_interlaced = false;
  m_decoderPts = DVD_NOPTS_VALUE;
  m_skippedDeint = 0;
  m_droppedFrames = 0;
  m_eof = false;
  m_iLastKeyframe = m_pCodecContext->has_b_frames;
  avcodec_flush_buffers(m_pCodecContext);
  av_frame_unref(m_pFrame);

  if (m_pHardware)
    m_pHardware->Reset();

  m_filters = "";
  FilterClose();
  m_dropCtrl.Reset(false);
}

std::optional<SecondaryVideoContributorFrame> CDVDVideoCodecFFmpeg::TakeSecondaryContributor(
    const SourceContributorIdentity& primaryContributor)
{
  if (!primaryContributor.IsValid() || !m_secondaryContributorMailbox)
    return std::nullopt;
  auto contributor = m_secondaryContributorMailbox->TakeExact(primaryContributor);
  if (m_secondaryContributorDecoder)
    static_cast<void>(m_secondaryContributorDecoder->RetryPendingContributor());
  return contributor;
}

bool CDVDVideoCodecFFmpeg::RequiresExactEnhancementContributor(
    const VideoPicture& picture) const
{
  return m_secondaryContributorMailbox && !picture.enhancementDecodeUnavailable &&
         picture.sourceColorState.classification ==
             KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7 &&
         picture.sourceColorState.dolbyVision &&
         picture.sourceColorState.dolbyVision->residualRequirement ==
             KODI::VIDEO::DolbyVisionResidualRequirement::REQUIRED;
}

void CDVDVideoCodecFFmpeg::ConfigurePendingPrimaryCapacity() noexcept
{
  // This is the decoded-primary retention boundary for packed Profile-7, not
  // the primary decoder's reported display reorder depth. The secondary HEVC
  // decoder may require additional post-seek input before producing the exact
  // EL for the FIFO head, while avcodec requires the primary receive side to
  // drain. FFmpeg's HEVC implementation enforces the standard MaxDpbSize
  // limit of 16 decoded pictures (HEVC_MAX_DPB_SIZE), which is the bounded
  // amount of decoded-picture ownership this boundary may retain. It is
  // deliberately independent from the compressed-packet admission queue and
  // from AVCodecContext::has_b_frames, which was proven insufficient here.
  constexpr std::size_t HEVC_MAX_DECODED_PRIMARY_RETENTION = 16;
  m_pendingPrimaryContributors.SetMaximumDepth(HEVC_MAX_DECODED_PRIMARY_RETENTION);
}

std::size_t CDVDVideoCodecFFmpeg::PackedP7CodecInputLeadBound() const noexcept
{
  const int referenceDepth = m_pCodecContext ? std::max(m_pCodecContext->refs, 0) : 0;
  const int reorderDepth = m_pCodecContext ? std::max(m_pCodecContext->has_b_frames, 0) : 0;
  const int decoderLead = m_pCodecContext
                              ? std::max(m_pCodecContext->has_b_frames, 0) +
                                    std::max(m_pCodecContext->delay, 0)
                              : 0;

  return static_cast<std::size_t>(
      std::max(referenceDepth + reorderDepth, decoderLead) + 1);
}

void CDVDVideoCodecFFmpeg::ConfigurePackedP7InputAdmissionCapacity() noexcept
{
  // This is compressed source-AU ownership, not decoded-frame storage.
  //
  // The software codec facts describe the source/codec reorder lead, while a
  // hardware primary route may retain a deeper decoded-resource pipeline
  // before output progress is forced. The packed queue must cover whichever
  // authority has the larger bounded lead so secondary backpressure cannot
  // prevent the primary route from reaching its own drain point.
  const std::size_t codecInputLead = PackedP7CodecInputLeadBound();
  const std::size_t hardwareDecodedLead =
      m_pHardware ? static_cast<std::size_t>(m_pHardware->GetDecodedResourceLeadBound()) : 0;

  m_packedP7InputAdmissions.SetMaximumDepth(
      std::max(codecInputLead, hardwareDecodedLead));

  // The secondary mailbox follows the software codec input lead and secondary
  // decoder output lead. Hardware-primary headroom belongs only to packed-AU
  // admission capacity.
  ConfigureSecondaryContributorMailboxCapacity();
}

void CDVDVideoCodecFFmpeg::ConfigureSecondaryContributorMailboxCapacity() noexcept
{
  if (!m_secondaryContributorMailbox || !m_secondaryContributorDecoder)
    return;

  // Decoded EL capacity follows the codec/secondary decode lead, not hardware
  // primary surface depth. Hardware-primary headroom belongs in the compressed
  // packed-AU ownership queue above; propagating it into this mailbox would
  // unnecessarily retain decoded enhancement frames.
  const std::size_t inputLead = std::max<std::size_t>(PackedP7CodecInputLeadBound(), 1);
  const std::size_t decoderLead = m_secondaryContributorDecoder->GetOutputLeadBound();
  const std::size_t mailboxCapacity = inputLead + decoderLead;
  m_secondaryContributorMailbox->SetMaximumDepth(mailboxCapacity);

  KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                            "PLAYBACK-FEL layered flow capacity "
                            "codecInputLead={} secondaryDecoderLead={} mailboxCapacity={}",
                            inputLead, decoderLead, mailboxCapacity);
}

void CDVDVideoCodecFFmpeg::UpdateSecondaryContributorProduction(
    const KODI::VIDEO::VideoSourceColorState& source) noexcept
{
  if (!m_secondaryContributorDecoder || !m_secondaryContributorMailbox)
    return;

  const auto decision = ResolvePackedP7SecondaryProductionDecision(source);
  if (decision == PackedP7SecondaryProductionDecision::UNKNOWN)
    return;

  const bool shouldProduce = decision == PackedP7SecondaryProductionDecision::ENABLED;
  if (shouldProduce == m_secondaryContributorProductionEnabled)
    return;

  m_secondaryContributorProductionEnabled = shouldProduce;
  if (!shouldProduce)
  {
    // Preserve primary packet ownership while making every already-admitted
    // source AU explicitly primary-only. Resetting the secondary decoder then
    // releases its in-flight and mailbox-owned decoded frames at this exact
    // semantic decision point.
    m_packedP7InputAdmissions.MarkAllSecondaryConsumed();
    m_secondaryContributorDecoder->Reset(0);
    m_secondaryContributorFailure.reset();
  }

  CLog::Log(LOGDEBUG,
            "ENHANCED-CONTRIBUTOR production source=packed-profile-7 enabled={} "
            "reason=authoritative-residual-requirement residualRequired={}",
            m_secondaryContributorProductionEnabled, shouldProduce);
}

void CDVDVideoCodecFFmpeg::LogPackedP7DecoderCapacity(
    KODI::VIDEO::VideoLifecycleTransitionReason reason) const
{
  if (!m_pCodecContext)
    return;

  const int refs = std::max(m_pCodecContext->refs, 0);
  const int hasBFrames = std::max(m_pCodecContext->has_b_frames, 0);
  const int delay = std::max(m_pCodecContext->delay, 0);
  const int threadCount = std::max(m_pCodecContext->thread_count, 0);
  const int codecCapabilities =
      m_pCodecContext->codec ? m_pCodecContext->codec->capabilities : 0;
  const std::size_t codecInputLead = PackedP7CodecInputLeadBound();
  const std::size_t hardwareDecodedLead =
      m_pHardware ? static_cast<std::size_t>(m_pHardware->GetDecodedResourceLeadBound()) : 0;

  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL primary decoder capacity reason={} codec={} refs={} hasBFrames={} "
      "delay={} threadCount={} activeThreadType={} codecCapabilities={} "
      "codecInputLeadBound={} hardwareDecodedLeadBound={} "
      "packedInputCapacity={} decodedPrimaryFifoCapacity={}",
      KODI::VIDEO::VideoLifecycleTransitionReasonName(reason),
      m_pCodecContext->codec && m_pCodecContext->codec->name ? m_pCodecContext->codec->name
                                                             : "unknown",
      refs, hasBFrames, delay, threadCount, m_pCodecContext->active_thread_type, codecCapabilities,
      codecInputLead, hardwareDecodedLead, m_packedP7InputAdmissions.MaximumDepth(),
      m_pendingPrimaryContributors.MaximumDepth());
  if (m_secondaryContributorDecoder)
    m_secondaryContributorDecoder->LogDecoderCapacity(reason);
}

void CDVDVideoCodecFFmpeg::InvalidatePackedP7InputAdmissions(
    KODI::VIDEO::VideoLifecycleTransitionReason reason) noexcept
{
  const std::size_t invalidated = m_packedP7InputAdmissions.Size();
  m_packedP7InputAdmissions.Reset();
  ResetPackedP7PrimarySplitter();
  m_secondaryInputsSincePending = 0;
  m_primaryDrainDeferredLogged = false;
  if (invalidated != 0)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                              "PLAYBACK-FEL packet admission invalidated pendingDepth={} reason={}",
                              invalidated, KODI::VIDEO::VideoLifecycleTransitionReasonName(reason));
  }
}

void CDVDVideoCodecFFmpeg::InvalidatePendingPrimaryContributors(
    uint64_t activeTimelineGeneration,
    KODI::VIDEO::VideoLifecycleTransitionReason reason)
{
  for (const SourceContributorIdentity& identity :
       m_pendingPrimaryContributors.Invalidate(activeTimelineGeneration))
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG, "PLAYBACK-FEL decoded primary released sequence={} timeline={} reason={}",
        identity.packetSequence, identity.timelineGeneration,
        KODI::VIDEO::VideoLifecycleTransitionReasonName(reason));
  }
  m_secondaryInputsSincePending = 0;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::ReleaseCompletedPendingPrimary(
    VideoPicture* picture)
{
  if (!picture || !m_pendingPrimaryContributors.HasPending())
    return VC_NONE;
  if (!m_secondaryContributorMailbox)
    return VC_BUFFER;

  for (;;)
  {
    const auto head = m_pendingPrimaryContributors.OldestIdentity();
    const auto headEpoch = m_pendingPrimaryContributors.OldestDecoderEpoch();
    const auto recoveryFact =
        m_secondaryContributorDecoder && head && headEpoch
            ? m_secondaryContributorDecoder->GetLayeredRecoveryFact(*head, *headEpoch)
            : std::nullopt;
    const LayeredRecoveryState recoveryState =
        m_secondaryContributorDecoder ? m_secondaryContributorDecoder->GetLayeredRecoveryState()
                                      : LayeredRecoveryState::CONVERGED;
    const bool secondaryTerminal =
        m_secondaryContributorDecoder && m_secondaryContributorDecoder->IsTerminal();
    const auto mailboxDepth = m_secondaryContributorMailbox->Size();
    const auto result = m_pendingPrimaryContributors.CompleteOldest(
        *m_secondaryContributorMailbox, *picture, recoveryFact, recoveryState, secondaryTerminal);
    const bool mailboxContributorConsumed =
      m_secondaryContributorMailbox->Size() < mailboxDepth;

    if (mailboxContributorConsumed && m_secondaryContributorDecoder)
      static_cast<void>(m_secondaryContributorDecoder->RetryPendingContributor());

    switch (result)
    {
      case PendingPrimaryContributorQueue::CompleteResult::EMPTY:
        return VC_NONE;
      case PendingPrimaryContributorQueue::CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR:
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGDEBUG,
            "PLAYBACK-FEL recovery head primarySequence={} exactEnhancementAvailable=false "
            "qualification={} recoveryState={} action=WAIT",
            head ? head->packetSequence : 0,
            LayeredRecoveryQualificationName(recoveryFact ? recoveryFact->qualification
                                                          : LayeredRecoveryQualification::UNKNOWN),
            LayeredRecoveryStateName(recoveryState));
        return VC_BUFFER;
      case PendingPrimaryContributorQueue::CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE:
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING,
            "PLAYBACK-FEL recovery head primarySequence={} exactEnhancementAvailable=false "
            "qualification={} recoveryState={} "
            "action=RETIRE_SECONDARY_RECOVERY_UNAVAILABLE",
            head ? head->packetSequence : 0,
            LayeredRecoveryQualificationName(recoveryFact ? recoveryFact->qualification
                                                          : LayeredRecoveryQualification::UNKNOWN),
            LayeredRecoveryStateName(recoveryState));
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                                  "PLAYBACK-FEL decoded primary released sequence={} timeline={} "
                                  "reason=SECONDARY_RECOVERY_UNAVAILABLE",
                                  head ? head->packetSequence : 0,
                                  head ? head->timelineGeneration : 0);
        if (m_secondaryContributorDecoder && head && headEpoch)
          m_secondaryContributorDecoder->ForgetLayeredRecoveryFact(*head, *headEpoch);
        // Retiring an explicitly non-recoverable prefix preserves FIFO order:
        // evaluate the next head before returning to the player.
        continue;
      case PendingPrimaryContributorQueue::CompleteResult::STALE_PRIMARY_DISCARDED:
        if (m_secondaryContributorDecoder && head && headEpoch)
          m_secondaryContributorDecoder->ForgetLayeredRecoveryFact(*head, *headEpoch);
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGWARNING, "PLAYBACK-FEL primary pending invalidated reason=STALE_PENDING_PRIMARY");
        return VC_BUFFER;
      case PendingPrimaryContributorQueue::CompleteResult::SECONDARY_TERMINAL:
        if (m_secondaryContributorDecoder && head && headEpoch)
          m_secondaryContributorDecoder->ForgetLayeredRecoveryFact(*head, *headEpoch);
        if (IsEnhancementDecodeUnavailable())
        {
          // The enhancement decoder failed: the base layer is presented and
          // the colour policy routes it without the residual.
          picture->enhancementDecodeUnavailable = true;
          KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                                    "PLAYBACK-FEL decoded primary released sequence={} "
                                    "timeline={} reason=ENHANCEMENT_DECODE_UNAVAILABLE fifoDepth={}",
                                    head ? head->packetSequence : 0,
                                    head ? head->timelineGeneration : 0,
                                    m_pendingPrimaryContributors.Size());
          m_secondaryInputsSincePending = 0;
          return VC_PICTURE;
        }
        // The enhancement stream ended without this picture's layer. Retire
        // it and keep FIFO order by evaluating the next head.
        KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                                  "PLAYBACK-FEL decoded primary released sequence={} timeline={} "
                                  "reason=SECONDARY_STREAM_ENDED action=RETIRE",
                                  head ? head->packetSequence : 0,
                                  head ? head->timelineGeneration : 0);
        picture->Reset();
        continue;
      case PendingPrimaryContributorQueue::CompleteResult::COMPLETED:
        break;
    }

    if (m_secondaryContributorDecoder && head && headEpoch)
    {
      m_secondaryContributorDecoder->AdvanceLayeredRecoveryState(*head, *headEpoch, recoveryFact);
      m_secondaryContributorDecoder->ForgetLayeredRecoveryFact(*head, *headEpoch);
    }
    break;
  }

  const auto& enhancement = picture->enhancementContributor;
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL decoded primary released sequence={} timeline={} "
      "reason=EXACT_ASSOCIATED enhancementSequence={} decoderEpoch={} fifoDepth={}",
      picture->sourceContributorIdentity.packetSequence,
      picture->sourceContributorIdentity.timelineGeneration,
      enhancement ? enhancement->GetIdentity().packetSequence : 0,
      enhancement ? enhancement->GetFacts().decoderEpoch : 0, m_pendingPrimaryContributors.Size());
  m_secondaryInputsSincePending = 0;
  return VC_PICTURE;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::ReleasePendingPrimariesAtEnd(
    VideoPicture* picture, bool primaryEnded)
{
  while (m_pendingPrimaryContributors.HasPending())
  {
    const std::size_t pendingBefore = m_pendingPrimaryContributors.Size();
    const std::size_t mailboxBefore = m_secondaryContributorMailbox->Size();
    const uint64_t deliveredBefore = m_secondaryContributorDecoder->ContributorsDelivered();
    const bool terminalBefore = m_secondaryContributorDecoder->IsTerminal();
    if (!IsEnhancementDecodeUnavailable())
    {
      const auto finished = m_secondaryContributorDecoder->FinishStream();
      if (finished != FFmpegSecondaryContributorDecoderStatus::READY &&
          finished != FFmpegSecondaryContributorDecoderStatus::OUTPUT_BACKPRESSURED)
        static_cast<void>(ObserveSecondaryContributorFailure());
    }

    const VCReturn released = ReleaseCompletedPendingPrimary(picture);
    if (released == VC_PICTURE)
      return VC_PICTURE;
    // Progress is any FIFO resolution, association, decoder delivery or terminal
    // transition. A retry can consume one mailbox entry and deliver another, so
    // depth alone is not a progress measure. Each enhancement picture is
    // delivered and associated at most once, so this loop is finite.
    const bool progressed =
        m_pendingPrimaryContributors.Size() < pendingBefore ||
        m_secondaryContributorMailbox->Size() != mailboxBefore ||
        m_secondaryContributorDecoder->ContributorsDelivered() != deliveredBefore ||
        m_secondaryContributorDecoder->IsTerminal() != terminalBefore;
    if (progressed)
      continue;

    // Once the primary decoder has ended no further primary can be retained,
    // and the association pass just run has taken every contributor that
    // pairs with a retained primary. What remains can never pair; holding it
    // would keep the secondary decoder blocked on a full mailbox.
    if (primaryEnded && m_secondaryContributorMailbox->HasPendingContributor())
    {
      std::size_t discarded = 0;
      while (m_secondaryContributorMailbox->Take())
        ++discarded;
      CLog::Log(LOGDEBUG,
                "PLAYBACK-FEL end of stream discarded={} enhancement pictures without a base "
                "picture fifoDepth={}",
                discarded, m_pendingPrimaryContributors.Size());
      static_cast<void>(m_secondaryContributorDecoder->RetryPendingContributor());
      continue;
    }
    return VC_BUFFER;
  }

  // An empty FIFO still ends enhancement input, so the secondary decoder's
  // remaining output is released with the stream.
  if (!IsEnhancementDecodeUnavailable())
    static_cast<void>(m_secondaryContributorDecoder->FinishStream());
  return VC_NONE;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::ReturnEndOfStream(VideoPicture* picture)
{
  if (m_secondaryContributorDecoder && m_pendingPrimaryContributors.HasPending())
  {
    if (ReleasePendingPrimariesAtEnd(picture, true) == VC_PICTURE)
      return VC_PICTURE;
    if (m_pendingPrimaryContributors.HasPending())
    {
      // Both decoders have ended and unpairable output was discarded, yet the
      // head can be neither completed nor resolved by any release rule.
      CLog::Log(LOGWARNING,
                "PLAYBACK-FEL end of stream with unresolved retained primaries "
                "fifoDepth={} mailboxDepth={} secondaryEnded={}",
                m_pendingPrimaryContributors.Size(),
                m_secondaryContributorMailbox ? m_secondaryContributorMailbox->Size() : 0,
                m_secondaryContributorDecoder->HasStreamEnded());
    }
  }
  return VC_EOF;
}

bool CDVDVideoCodecFFmpeg::IsEnhancementDecodeUnavailable() const noexcept
{
  return m_secondaryContributorDecoder && m_secondaryContributorDecoder->HasFailedClosed();
}

bool CDVDVideoCodecFFmpeg::ObserveSecondaryContributorFailure()
{
  if (!IsEnhancementDecodeUnavailable())
  {
    // A lifecycle reset cleared the failure; a later one is reported again.
    m_enhancementDecodeFailureReported = false;
    return false;
  }
  if (m_enhancementDecodeFailureReported)
    return true;

  m_enhancementDecodeFailureReported = true;
  // No enhancement picture follows until the next lifecycle reset, so every
  // admitted source AU becomes primary-only rather than awaiting it.
  m_packedP7InputAdmissions.MarkAllSecondaryConsumed();
  m_packedP7InputAdmissions.PruneCompleted();
  CLog::Log(LOGWARNING,
            "PLAYBACK-FEL enhancement layer decode failed; presenting the Dolby Vision base "
            "layer until the next seek or stream change (retained primaries={})",
            m_pendingPrimaryContributors.Size());
  return true;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::FinalizePictureForOutput(
    VideoPicture* picture)
{
  if (!picture)
    return VC_ERROR;

  if (!picture->sourceContributorIdentity.IsValid())
    return AllowsPrimaryOnlyPicturePublication(m_hints) ? VC_PICTURE : VC_ERROR;

  if (RequiresExactEnhancementContributor(*picture) && IsEnhancementDecodeUnavailable())
    picture->enhancementDecodeUnavailable = true;

  const bool requiresExactEnhancement = RequiresExactEnhancementContributor(*picture);
  const auto recoveryFact =
      requiresExactEnhancement && m_secondaryContributorDecoder
          ? m_secondaryContributorDecoder->GetLayeredRecoveryFact(
                picture->sourceContributorIdentity, picture->identity.epoch)
          : std::nullopt;
  if (requiresExactEnhancement)
  {
    auto enhancement = TakeSecondaryContributor(picture->sourceContributorIdentity);
    // The epoch is part of exactness: a contributor decoded under another decoder
    // epoch is stale and is discarded rather than paired with this picture.
    const bool exactAssociation = enhancement &&
                                  enhancement->GetIdentity() == picture->sourceContributorIdentity &&
                                  enhancement->GetFacts().decoderEpoch == picture->identity.epoch;
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-FEL association readiness stage=codec-output primarySequence={} "
        "primaryTimeline={} "
        "expectedEnhancementSequence={} enhancementPresent={} enhancementSequence={} "
        "enhancementTimeline={} primaryEpoch={} enhancementEpoch={} exactAssociation={} result={}",
        picture->sourceContributorIdentity.packetSequence,
        picture->sourceContributorIdentity.timelineGeneration,
        picture->sourceContributorIdentity.packetSequence, enhancement.has_value(),
        enhancement ? enhancement->GetIdentity().packetSequence : 0,
        enhancement ? enhancement->GetIdentity().timelineGeneration : 0, picture->identity.epoch,
        enhancement ? enhancement->GetFacts().decoderEpoch : 0, exactAssociation,
        exactAssociation ? "EXACT_ASSOCIATED" : "PENDING_EXACT_ENHANCEMENT");

    if (exactAssociation)
    {
      picture->enhancementContributor =
          std::make_shared<SecondaryVideoContributorFrame>(std::move(*enhancement));
      if (!m_secondaryContributorAssociationLogged)
      {
        KODI_VIDEO_DIAGNOSTIC_LOG(
            LOGDEBUG,
            "PLAYBACK-RUNTIME milestone=FIRST_ENHANCEMENT_ASSOCIATED "
            "source=packed-profile-7 primarySequence={} enhancementSequence={} "
            "timeline={} decoderEpoch={}",
            picture->sourceContributorIdentity.packetSequence,
            picture->enhancementContributor->GetFacts().identity.packetSequence,
            picture->sourceContributorIdentity.timelineGeneration,
            picture->enhancementContributor->GetFacts().decoderEpoch);
        m_secondaryContributorAssociationLogged = true;
      }
    }
  }

  if (!m_pendingPrimaryContributors.HasPending() &&
      (!requiresExactEnhancement || picture->enhancementContributor))
  {
    if (requiresExactEnhancement && picture->enhancementContributor &&
        m_secondaryContributorDecoder)
    {
      m_secondaryContributorDecoder->AdvanceLayeredRecoveryState(
          picture->sourceContributorIdentity, picture->identity.epoch, recoveryFact);
      m_secondaryContributorDecoder->ForgetLayeredRecoveryFact(
          picture->sourceContributorIdentity, picture->identity.epoch);
    }
    return VC_PICTURE;
  }

  const auto retained = m_pendingPrimaryContributors.Retain(*picture, requiresExactEnhancement);
  if (retained != PendingPrimaryContributorQueue::RetainResult::RETAINED)
  {
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGERROR, "PLAYBACK-FEL primary pending rejected primarySequence={} timeline={} result={}",
        picture->sourceContributorIdentity.packetSequence,
        picture->sourceContributorIdentity.timelineGeneration, static_cast<int>(retained));
    return retained == PendingPrimaryContributorQueue::RetainResult::CAPACITY_EXHAUSTED ? VC_BUFFER
                                                                                          : VC_ERROR;
  }

  const auto head = m_pendingPrimaryContributors.OldestIdentity();
  KODI_VIDEO_DIAGNOSTIC_LOG(
      LOGDEBUG,
      "PLAYBACK-FEL decoded primary retained sequence={} timeline={} fifoDepth={} "
      "headSequence={}",
      picture->sourceContributorIdentity.packetSequence,
      picture->sourceContributorIdentity.timelineGeneration, m_pendingPrimaryContributors.Size(),
      head ? head->packetSequence : 0);
  picture->Reset();
  return VC_BUFFER;
}

bool CDVDVideoCodecFFmpeg::RequestLowerResourceDecodeRoute() noexcept
{
  // Prepare only the existing FFmpeg lower-resource retry state.
  // CVideoPlayerVideo remains the sole owner of recovery replay,
  // decoder reopen, decoder-generation transition and presentation
  // recovery.
  if (KODI::VIDEO::DECODE::RequiresExactHardwareCandidate(GetPlaybackDecodePreference()))
    return false;

  if (m_decoderState == STATE_HW_FAILED)
    return true;

  if (m_decoderState != STATE_HW_SINGLE)
    return false;

  m_decoderState = STATE_HW_FAILED;
  return true;
}

void CDVDVideoCodecFFmpeg::Reopen()
{
  Dispose();
  if (!Open(m_hints, m_options))
  {
    Dispose();
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::HandleHwFatal()
{
  m_hwFailedCount++;
  CLog::Log(LOGWARNING,
            "CDVDVideoCodecFFmpeg::{} - hw decode failure {} (consecutive), retrying hardware",
            __FUNCTION__, m_hwFailedCount);
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

bool CDVDVideoCodecFFmpeg::GetPictureCommon(VideoPicture* pVideoPicture)
{
  if (!m_pFrame)
    return false;

  KODI::VIDEO::VideoSourceColorState sourceColorState =
      KODI::VIDEO::BuildVideoSourceColorState(*m_pFrame, *m_pCodecContext, m_hints);
  if (!sourceColorState.IsStructurallyValid())
  {
    if (m_pFrame->format == AV_PIX_FMT_VULKAN)
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGINFO,
          "VULKAN-DECODE-SOURCE status=invalid reason=source_color_state_structural_validation "
          "layoutValid={} pixelFormat={} planeCount={} sampleDepth={} storageDepth={} "
          "coded={}x{}",
          sourceColorState.layout.IsStructurallyValid(),
          av_get_pix_fmt_name(sourceColorState.layout.pixelFormat)
              ? av_get_pix_fmt_name(sourceColorState.layout.pixelFormat)
              : "unknown",
          static_cast<unsigned int>(sourceColorState.layout.planeCount),
          static_cast<unsigned int>(sourceColorState.layout.sampleDepth),
          static_cast<unsigned int>(sourceColorState.layout.storageDepth),
          sourceColorState.layout.codedWidth, sourceColorState.layout.codedHeight);
    return false;
  }

  uint32_t pictureEpoch = m_pictureEpoch;
  SourceContributorIdentity contributor;
  bool packetIdentityRecovered = false;

#if LIBAVCODEC_VERSION_MAJOR >= 60
  if (const auto* provenance = GetFFmpegVideoPacketProvenance(m_pFrame->opaque_ref))
  {
    pictureEpoch = provenance->decoderEpoch;
    contributor = provenance->contributor;
    packetIdentityRecovered = true;
  }
#endif

  UpdateSecondaryContributorProduction(sourceColorState);

  pVideoPicture->identity.Reset();
  pVideoPicture->identity.epoch = pictureEpoch;
  pVideoPicture->identity.timelineGeneration = contributor.timelineGeneration;
  pVideoPicture->sourceContributorIdentity = contributor;
  pVideoPicture->sourcePacketSequence = contributor.packetSequence;
  pVideoPicture->layeredContribution.reset();
  pVideoPicture->enhancementContributor.reset();
#if LIBAVCODEC_VERSION_MAJOR >= 60
  if (const auto* provenance = GetFFmpegVideoPacketProvenance(m_pFrame->opaque_ref);
      provenance && provenance->HasLayeredAssociation())
  {
    pVideoPicture->layeredContribution = provenance->layeredAssociation;
  }
#endif

  if (m_diagnosticP7SoftwarePrimary)
  {
    const char* pixelFormat = av_get_pix_fmt_name(sourceColorState.layout.pixelFormat);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-P7 software-primary-decoded identity={}:{} pixfmt={} width={} height={} "
        "planes={} sampleDepth={} storageBits={} bitShift={} strides=[{},{},{}] hardware=false",
        contributor.packetSequence, contributor.timelineGeneration,
        pixelFormat ? pixelFormat : "unknown", sourceColorState.layout.decodedWidth,
        sourceColorState.layout.decodedHeight, sourceColorState.layout.planeCount,
        sourceColorState.layout.packing.sampleDepth, sourceColorState.layout.packing.storageDepth,
        sourceColorState.layout.packing.bitShift, m_pFrame->linesize[0], m_pFrame->linesize[1],
        m_pFrame->linesize[2]);
  }

  if (RequiresExactEnhancementContributor(*pVideoPicture))
  {
    const bool exactAssociation =
        m_secondaryContributorMailbox && m_secondaryContributorMailbox->HasExact(contributor);
    KODI_VIDEO_DIAGNOSTIC_LOG(
        LOGDEBUG,
        "PLAYBACK-FEL association readiness stage=codec-picture primarySequence={} "
        "primaryTimeline={} "
        "expectedEnhancementSequence={} enhancementPresent={} enhancementSequence={} "
        "enhancementTimeline={} primaryEpoch={} enhancementEpoch={} exactAssociation={} result={}",
        contributor.packetSequence, contributor.timelineGeneration, contributor.packetSequence,
        exactAssociation, exactAssociation ? contributor.packetSequence : 0,
        exactAssociation ? contributor.timelineGeneration : 0, pictureEpoch, 0, exactAssociation,
        exactAssociation ? "EXACT_AVAILABLE_FOR_OUTPUT" : "PENDING_EXACT_ENHANCEMENT");
  }

  CLog::Log(LOGDEBUG,
            "VIDEOPACKET picture-output packetSequence={} generation={} "
            "pictureEpoch={} recovered={}",
            contributor.packetSequence, contributor.timelineGeneration, pictureEpoch,
            packetIdentityRecovered);

  pVideoPicture->iWidth = sourceColorState.layout.visibleWidth;
  pVideoPicture->iHeight = sourceColorState.layout.visibleHeight;

  /* crop of 10 pixels if demuxer asked it */
  if (m_pCodecContext->coded_width && m_pCodecContext->coded_width < (int)pVideoPicture->iWidth &&
      m_pCodecContext->coded_width > (int)pVideoPicture->iWidth - 10)
    pVideoPicture->iWidth = m_pCodecContext->coded_width;

  if (m_pCodecContext->coded_height &&
      m_pCodecContext->coded_height < (int)pVideoPicture->iHeight &&
      m_pCodecContext->coded_height > (int)pVideoPicture->iHeight - 10)
    pVideoPicture->iHeight = m_pCodecContext->coded_height;

  double aspect_ratio;

  /* use variable in the frame */
  AVRational pixel_aspect = m_pFrame->sample_aspect_ratio;

  if (pixel_aspect.num == 0)
    aspect_ratio = 0;
  else
    aspect_ratio = av_q2d(pixel_aspect) * pVideoPicture->iWidth / pVideoPicture->iHeight;

  if (aspect_ratio <= 0.0)
    aspect_ratio = static_cast<double>(pVideoPicture->iWidth) / pVideoPicture->iHeight;

  if (m_DAR != aspect_ratio)
  {
    m_DAR = aspect_ratio;
    m_processInfo.SetVideoDAR(static_cast<float>(m_DAR));
  }

  /* XXX: we suppose the screen has a 1.0 pixel ratio */ // CDVDVideo will compensate it.
  pVideoPicture->iDisplayHeight = pVideoPicture->iHeight;
  pVideoPicture->iDisplayWidth = ((int)RINT(pVideoPicture->iHeight * aspect_ratio)) & -3;
  if (pVideoPicture->iDisplayWidth > pVideoPicture->iWidth)
  {
    pVideoPicture->iDisplayWidth = pVideoPicture->iWidth;
    pVideoPicture->iDisplayHeight = ((int)RINT(pVideoPicture->iWidth / aspect_ratio)) & -3;
  }

  pVideoPicture->pts = DVD_NOPTS_VALUE;

  AVDictionaryEntry* entry = av_dict_get(m_pFrame->metadata, "stereo_mode", NULL, 0);
  if (entry && entry->value)
  {
    pVideoPicture->stereoMode = (const char*)entry->value;
  }
  else
    pVideoPicture->stereoMode.clear();

  pVideoPicture->iRepeatPicture = 0.5 * m_pFrame->repeat_pict;
  pVideoPicture->iFlags = 0;
  pVideoPicture->iFlags |= m_pFrame->flags & AV_FRAME_FLAG_INTERLACED ? DVP_FLAG_INTERLACED : 0;
  pVideoPicture->iFlags |=
      m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST ? DVP_FLAG_TOP_FIELD_FIRST : 0;

  pVideoPicture->sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(
      (m_pFrame->flags & AV_FRAME_FLAG_INTERLACED) != 0,
      (m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) != 0);

  pVideoPicture->executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          pVideoPicture->sourceScanState);

  pVideoPicture->sourceTemporalState = KODI::VIDEO::MakeVideoSourceTemporalState(
      m_hints.fpsrate, m_hints.fpsscale, m_hints.vfr, m_hints.stills, m_pFrame->repeat_pict);

  pVideoPicture->sourceDisplayGeometry = KODI::VIDEO::MakeVideoSourceDisplayGeometryState(
      m_pFrame->sample_aspect_ratio.num,
      m_pFrame->sample_aspect_ratio.den,
      m_pCodecContext->sample_aspect_ratio.num,
      m_pCodecContext->sample_aspect_ratio.den,
      m_hints.aspect,
      m_hints.forced_aspect,
      m_hints.orientation);

  if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
  {
    pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
  }

  pVideoPicture->pixelFormat = sourceColorState.layout.pixelFormat;
  pVideoPicture->chroma_position = sourceColorState.encoding.chromaLocation;
  pVideoPicture->color_primaries = sourceColorState.encoding.primaries;
  pVideoPicture->m_originalColorPrimaries = pVideoPicture->color_primaries;
  pVideoPicture->color_transfer = sourceColorState.encoding.transfer;
  pVideoPicture->color_space = sourceColorState.encoding.matrix;
  const AVFrameSideData* doviMeta = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_METADATA);
  if (sourceColorState.dolbyVision)
  {
    const auto& ownedRpu = sourceColorState.dynamicMetadata.dolbyVisionRpu;
    if (ownedRpu.sideDataPresent)
    {
      pVideoPicture->doviRpuData = ownedRpu.payload;
#ifdef HAVE_LIBPLACEBO
      if (!ownedRpu.payload.empty())
      {
        pl_hdr_metadata hdr = {};
        pl_hdr_metadata_from_dovi_rpu(&hdr, ownedRpu.payload.data(), ownedRpu.payload.size());
        pVideoPicture->doviMaxPqY = hdr.max_pq_y;
        if (sourceColorState.dolbyVisionLuminance.present && std::isfinite(hdr.max_pq_y) &&
            hdr.max_pq_y >= 0.0F && hdr.max_pq_y <= 1.0F)
          sourceColorState.dolbyVisionLuminance.maximumPqY = hdr.max_pq_y;
        if (sourceColorState.dolbyVisionLuminance.present && std::isfinite(hdr.avg_pq_y) &&
            hdr.avg_pq_y >= 0.0F && hdr.avg_pq_y <= 1.0F)
          sourceColorState.dolbyVisionLuminance.averagePqY = hdr.avg_pq_y;
      }
#endif
    }

    pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
    pVideoPicture->hasDoviMetadata =
        doviMeta && KODI::VIDEO::IsDoviMetadataSideDataStructurallyValid(*doviMeta);
  }
  // sw_pix_fmt always describes the actual pixel layout (pix_fmt is opaque
  // for hwaccel paths like AV_PIX_FMT_VAAPI). libavutil api covers every
  // codec, chroma layout, and bit depth without per-profile enumeration.
  pVideoPicture->colorBits = sourceColorState.layout.sampleDepth;
  pVideoPicture->color_range =
      sourceColorState.encoding.range == KODI::VIDEO::VideoColorRange::FULL;

  //! @todo: ffmpeg doesn't seem like they know how they want to handle this.
  // av_frame_get_qp_table is deprecated but there doesn't seem to be a valid
  // replacement. the following is basically what av_frame_get_qp_table does
  // internally so we can avoid the deprecation warning however it may still
  // break in the future because some definitions are guarded and may be removed.

  pVideoPicture->qp_table = nullptr;
  pVideoPicture->qstride = 0;
  pVideoPicture->qscale_type = 0;

  switch (sourceColorState.classification)
  {
    case KODI::VIDEO::VideoSourceClassification::HDR10:
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
      break;
    case KODI::VIDEO::VideoSourceClassification::HDR10_PLUS:
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
      break;
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_5:
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7:
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_1:
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_4:
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_10:
    case KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_UNSUPPORTED:
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
      break;
    default:
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_NONE;
      break;
  }
  if (sourceColorState.dynamicMetadata.hdr10Plus.sideDataPresent &&
      sourceColorState.dolbyVision)
    pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;

  AVFrameSideData* sd;

  // https://github.com/FFmpeg/FFmpeg/blob/991d417692/doc/APIchanges#L18-L20
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_VIDEO_ENC_PARAMS);
  if (sd && KODI::VIDEO::IsVideoEncParamsSideDataStructurallyValid(*sd))
  {
    unsigned int mb_h = (m_pFrame->height + 15) / 16;
    unsigned int mb_w = (m_pFrame->width + 15) / 16;
    unsigned int nb_mb = mb_h * mb_w;
    unsigned int block_idx;

    auto par = reinterpret_cast<AVVideoEncParams*>(sd->data);
    if (par->type == AV_VIDEO_ENC_PARAMS_MPEG2 && par->nb_blocks == nb_mb)
    {
      pVideoPicture->qstride = mb_w;
      pVideoPicture->qscale_type = par->type;
      pVideoPicture->qp_table = static_cast<int8_t*>(av_malloc(nb_mb));
      for (block_idx = 0; block_idx < nb_mb; block_idx++)
      {
        AVVideoBlockParams* b = av_video_enc_params_block(par, block_idx);
        pVideoPicture->qp_table[block_idx] = par->qp + b->delta_qp;
      }
    }
  }

  pVideoPicture->pict_type = m_pFrame->pict_type;

  // metadata
  pVideoPicture->hasDisplayMetadata = false;
  pVideoPicture->hasLightMetadata = false;
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
  if (sourceColorState.staticMetadata.masteringDisplay)
  {
    const auto& metadata = *sourceColorState.staticMetadata.masteringDisplay;
    pVideoPicture->displayMetadata = {};
    if (metadata.primaries)
    {
      const auto copyChromaticity = [](const KODI::VIDEO::VideoChromaticity& source,
                                      AVRational (&destination)[2])
      {
        destination[0] = {source.x.numerator, source.x.denominator};
        destination[1] = {source.y.numerator, source.y.denominator};
      };
      copyChromaticity(metadata.primaries->red,
                       pVideoPicture->displayMetadata.display_primaries[0]);
      copyChromaticity(metadata.primaries->green,
                       pVideoPicture->displayMetadata.display_primaries[1]);
      copyChromaticity(metadata.primaries->blue,
                       pVideoPicture->displayMetadata.display_primaries[2]);
      copyChromaticity(metadata.primaries->whitePoint,
                       pVideoPicture->displayMetadata.white_point);
      pVideoPicture->displayMetadata.has_primaries = 1;
    }
    if (metadata.luminance)
    {
      pVideoPicture->displayMetadata.min_luminance = {
          metadata.luminance->minimum.numerator, metadata.luminance->minimum.denominator};
      pVideoPicture->displayMetadata.max_luminance = {
          metadata.luminance->maximum.numerator, metadata.luminance->maximum.denominator};
      pVideoPicture->displayMetadata.has_luminance = 1;
    }
    pVideoPicture->hasDisplayMetadata = true;
  }
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  if (sourceColorState.staticMetadata.contentLight)
  {
    pVideoPicture->lightMetadata.MaxCLL = sourceColorState.staticMetadata.contentLight->maxCll;
    pVideoPicture->lightMetadata.MaxFALL = sourceColorState.staticMetadata.contentLight->maxFall;
    pVideoPicture->hasLightMetadata = true;
  }

  if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_METADATA);
    if (sd && KODI::VIDEO::IsDoviMetadataSideDataStructurallyValid(*sd))
    {
      AVDOVIMetadata* dovi = (AVDOVIMetadata*)sd->data;
      pVideoPicture->doviMetadataBlob.assign(sd->data, sd->data + sd->size);

      const AVDOVIRpuDataHeader* hdr = av_dovi_get_header(dovi);
      const AVDOVIDataMapping* mapping = av_dovi_get_mapping(dovi);

      if (hdr != nullptr && hdr->el_spatial_resampling_filter_flag == 1 &&
          hdr->disable_residual_flag == 0)
      {
        pVideoPicture->strDVELType = "MEL";
        for (int i = 0; i < 3; i++)
        {
          if (mapping != nullptr &&
              (mapping->nlq[i].nlq_offset != 0 || mapping->nlq[i].vdr_in_max != 8388608 ||
               mapping->nlq[i].linear_deadzone_slope != 0 ||
               mapping->nlq[i].linear_deadzone_threshold != 0))
          {
            pVideoPicture->strDVELType = "FEL";
            break;
          }
        }
      }
    }
  }

  if (pVideoPicture->iRepeatPicture)
    pVideoPicture->dts = DVD_NOPTS_VALUE;
  else
    pVideoPicture->dts = m_dts;

  m_dts = DVD_NOPTS_VALUE;

  int64_t bpts = m_pFrame->best_effort_timestamp;
  if (bpts != AV_NOPTS_VALUE)
  {
    pVideoPicture->pts = (double)bpts * DVD_TIME_BASE / AV_TIME_BASE;
    if (pVideoPicture->pts == m_decoderPts)
    {
      // A timestamp equal to the previous picture's carries no position of its own. A field
      // picture with it is the second field of the same frame and is shown half a frame later.
      // A progressive picture is a whole new frame: leave its position to the player, which
      // predicts it from the previous picture's timestamp and duration. Applying the field
      // offset to a progressive frame placed it half a frame early, a visible hitch.
      const bool fieldPicture = (m_pFrame->flags & AV_FRAME_FLAG_INTERLACED) != 0;
      if (fieldPicture)
        pVideoPicture->iRepeatPicture = -0.5;
      KODI_VIDEO_DIAGNOSTIC_LOG(LOGDEBUG,
                                "VIDEOTIMING duplicate decoder timestamp pts={:.3f} "
                                "fieldPicture={} action={}",
                                pVideoPicture->pts, fieldPicture,
                                fieldPicture ? "SECOND_FIELD_HALF_FRAME" : "PREDICT_NEXT_FRAME");
      pVideoPicture->pts = DVD_NOPTS_VALUE;
      pVideoPicture->dts = DVD_NOPTS_VALUE;
    }
  }
  else
    pVideoPicture->pts = DVD_NOPTS_VALUE;

  if (pVideoPicture->pts != DVD_NOPTS_VALUE)
    m_decoderPts = pVideoPicture->pts;

  if (m_requestSkipDeint)
  {
    pVideoPicture->iFlags |= DVD_CODEC_CTRL_SKIPDEINT;
    m_skippedDeint++;
  }

  m_requestSkipDeint = false;
  pVideoPicture->iFlags |= m_codecControlFlags;

  if (pVideoPicture->color_primaries == AVCOL_PRI_UNSPECIFIED)
  {
    if (pVideoPicture->iDisplayWidth > 1024 || pVideoPicture->iDisplayHeight >= 600)
      pVideoPicture->color_primaries = AVCOL_PRI_BT709;
    else
      pVideoPicture->color_primaries = AVCOL_PRI_BT470BG;
  }

  // Publish the complete semantic state once; no downstream consumer needs
  // mutable decoder globals to classify this exact reordered frame.
  pVideoPicture->sourceColorState = sourceColorState;

  return true;
}

int CDVDVideoCodecFFmpeg::FilterOpen(const std::string& filters, bool scale)
{
  int result;

  if (m_pFilterGraph)
    FilterClose();

  if (filters.empty() && !scale)
    return 0;

  if (m_pHardware)
  {
    CLog::Log(LOGWARNING,
              "CDVDVideoCodecFFmpeg::FilterOpen - skipped opening filters on hardware decode");
    return 0;
  }

  if (!((m_pFilterGraph = avfilter_graph_alloc())))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - unable to alloc filter graph");
    return -1;
  }

  const AVFilter* srcFilter = avfilter_get_by_name("buffer");
  const AVFilter* outFilter =
      avfilter_get_by_name("buffersink"); // should be last filter in the graph for now

  std::string args = StringUtils::Format(
      "video_size={}x{}:pix_fmt={}:time_base={}/{}:pixel_aspect={}/{}", m_pCodecContext->width,
      m_pCodecContext->height, m_pCodecContext->pix_fmt,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.num : 1,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.den : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.num : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.den : 1);

  if (!((m_pFilterOut = avfilter_graph_alloc_filter(m_pFilterGraph, outFilter, "out"))))
  {
    CLog::LogF(LOGERROR, "unable to alloc filter out");
    return -1;
  }

#if LIBAVFILTER_BUILD >= AV_VERSION_INT(10, 6, 100)
  if ((result = av_opt_set_array(m_pFilterOut, "pixel_formats", AV_OPT_SEARCH_CHILDREN, 0,
                                 m_formats.size(), AV_OPT_TYPE_PIXEL_FMT, m_formats.data())) < 0)
#else
  if ((result = av_opt_set_int_list(m_pFilterOut, "pix_fmts", m_formats.data(), AV_PIX_FMT_NONE,
                                    AV_OPT_SEARCH_CHILDREN)) < 0)
#endif
  {
    CLog::LogF(LOGERROR, "failed setting pix formats");
    return result;
  }

  if ((result = avfilter_init_str(m_pFilterOut, nullptr) < 0))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_init_str: out");
    avfilter_free(m_pFilterOut);
    return result;
  }

  if ((result = avfilter_graph_create_filter(&m_pFilterIn, srcFilter, "src", args.c_str(), NULL,
                                             m_pFilterGraph)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_create_filter: src");
    return result;
  }

  if (!filters.empty())
  {
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs = avfilter_inout_alloc();

    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_pFilterIn;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_pFilterOut;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    result = avfilter_graph_parse_ptr(m_pFilterGraph, m_filters.c_str(), &inputs, &outputs, NULL);
    avfilter_inout_free(&outputs);
    avfilter_inout_free(&inputs);

    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_parse");
      return result;
    }

    if (filters.compare(0, 5, "bwdif") == 0)
    {
      m_processInfo.SetVideoDeintMethod(filters);
    }
    else
    {
      m_processInfo.SetVideoDeintMethod("none");
    }
  }
  else
  {
    if ((result = avfilter_link(m_pFilterIn, 0, m_pFilterOut, 0)) < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_link");
      return result;
    }

    m_processInfo.SetVideoDeintMethod("none");
  }

  if ((result = avfilter_graph_config(m_pFilterGraph, nullptr)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_config");
    return result;
  }

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    char* graphDump = avfilter_graph_dump(m_pFilterGraph, nullptr);
    if (graphDump)
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::FilterOpen - Final filter graph:\n{}", graphDump);
      av_freep(&graphDump);
    }
  }

  m_filterEof = false;
  return result;
}

void CDVDVideoCodecFFmpeg::FilterClose()
{
  if (m_pFilterGraph)
  {
    CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecFFmpeg::FilterClose - Freeing filter graph");
    avfilter_graph_free(&m_pFilterGraph);

    // Disposed by above code
    m_pFilterIn = nullptr;
    m_pFilterOut = nullptr;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::FilterProcess(AVFrame* frame)
{
  int result;

  if (frame || (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN))
  {
    result = av_buffersrc_add_frame(m_pFilterIn, frame);
    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersrc_add_frame");
      return VC_ERROR;
    }
  }

  result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);

  if (result == AVERROR(EAGAIN))
    return VC_BUFFER;
  else if (result == AVERROR_EOF)
  {
    result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);
    m_filterEof = true;
    if (result < 0)
      return VC_BUFFER;
  }
  else if (result < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersink_get_frame");
    return VC_ERROR;
  }

  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, m_pFilterFrame);

  return VC_PICTURE;
}

unsigned CDVDVideoCodecFFmpeg::GetConvergeCount()
{
  return m_iLastKeyframe;
}

unsigned CDVDVideoCodecFFmpeg::GetAllowedReferences()
{
  if (m_pHardware)
    return m_pHardware->GetAllowedReferences();
  // The Vulkan decode route is owned by the session, not an IHardwareDecoder. Its frames come
  // from FFmpeg's on-demand Vulkan frame pool, so like VAAPI it can let the renderer retain
  // decoded pictures beyond the two-slot minimum. Without this the render queue is capped at
  // current + queued and has no PRESENT_PAST slot for an output that completes late.
  if (m_vulkanDecodeSession && m_vulkanDecodeSession->selected)
    return 4;
  return 0;
}

bool CDVDVideoCodecFFmpeg::GetCodecStats(double& pts, int& droppedFrames, int& skippedPics)
{
  if (m_decoderPts != DVD_NOPTS_VALUE)
    pts = m_decoderPts;
  else
    pts = m_dts;

  if (m_droppedFrames)
    droppedFrames = m_droppedFrames;
  else
    droppedFrames = -1;
  m_droppedFrames = 0;

  if (m_skippedDeint)
    skippedPics = m_skippedDeint;
  else
    skippedPics = -1;
  m_skippedDeint = 0;

  return true;
}

void CDVDVideoCodecFFmpeg::SetCodecControl(int flags)
{
  m_codecControlFlags = flags;

  if (m_pCodecContext)
  {
    bool bDrop = (flags & DVD_CODEC_CTRL_DROP_ANY) != 0;
    if (bDrop && m_pHardware && m_pHardware->CanSkipDeint())
    {
      m_requestSkipDeint = true;
      bDrop = false;
    }
    else
      m_requestSkipDeint = false;

    // A layered source decodes its enhancement independently and pairs it with
    // every primary picture. A primary discarded inside libavcodec is never seen
    // here, so its enhancement picture could never pair and would hold the bounded
    // mailbox. Late frames are still dropped after association (DVP_FLAG_DROPPED).
    if (bDrop && m_secondaryContributorDecoder && m_secondaryContributorProductionEnabled)
      bDrop = false;

    if (bDrop)
    {
      m_pCodecContext->skip_frame = AVDISCARD_NONREF;
      m_pCodecContext->skip_idct = AVDISCARD_NONREF;
      m_pCodecContext->skip_loop_filter = AVDISCARD_NONREF;
    }
    else
    {
      m_pCodecContext->skip_frame = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_idct = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_loop_filter = AVDISCARD_DEFAULT;
    }
  }

  if (m_pHardware)
    m_pHardware->SetCodecControl(flags);
}

void CDVDVideoCodecFFmpeg::SetHardware(IHardwareDecoder* hardware)
{
  if (m_pHardware)
    m_pHardware->Release();
  m_pHardware = hardware;
  UpdateName();
}

IHardwareDecoder* CDVDVideoCodecFFmpeg::GetHWAccel()
{
  return m_pHardware;
}
