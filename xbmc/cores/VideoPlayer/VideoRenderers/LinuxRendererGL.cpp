/*
 *  Copyright (c) 2007 Frodo/jcmarshall/vulkanr/d4rk
 *      Based on XBoxRenderer by Frodo/jcmarshall
 *      Portions Copyright (c) by the authors of ffmpeg / xvid /mplayer
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LinuxRendererGL.h"

#ifdef HAVE_LIBPLACEBO
#include "LibPlacebo/LibplaceboHdr10PlusCapability.h"
#include "LibPlacebo/LibplaceboPeakDetectionCapability.h"
#endif
#include "LibPlacebo/LibPlaceboUtils.h"
#include "LinuxRendererGLColorTranslation.h"
#include "RenderCapture.h"
#include "RenderCaptureGL.h"
#include "RenderFactory.h"
#include "ServiceBroker.h"
#include "VideoShaders/VideoFilterShaderGL.h"
#include "VideoShaders/YUV2RGBShaderGL.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "rendering/GLExtensions.h"
#include "rendering/MatrixGL.h"
#include "rendering/gl/RenderSystemGL.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/GLUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
extern "C"
{
#include <libavutil/dovi_meta.h>
}
#include <libplacebo/utils/dolbyvision.h>
#include <array>

#ifdef HAVE_WAYLAND
#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"
#endif

#ifdef HAVE_LIBPLACEBO
#include <libplacebo/opengl.h>
#endif

#include <libavutil/pixdesc.h>

#ifdef TARGET_DARWIN_OSX
#include "platform/darwin/osx/CocoaInterface.h"
#endif

#include <locale.h>
#include <memory>
#include <mutex>

#if defined(TARGET_DARWIN_OSX)
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/CGLIOSurface.h>
#endif

//! @bug
//! due to a bug on osx nvidia, using gltexsubimage2d with a pbo bound and a null pointer
//! screws up the alpha, an offset fixes this, there might still be a problem if stride + PBO_OFFSET
//! is a multiple of 128 and deinterlacing is on
#define PBO_OFFSET 16

using namespace Shaders;
using namespace Shaders::GL;

static const GLubyte stipple_weave[] = {
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
  0xFF, 0xFF, 0xFF, 0xFF,
  0x00, 0x00, 0x00, 0x00,
};

CLinuxRendererGL::CPictureBuffer::CPictureBuffer()
{
  memset(&fields, 0, sizeof(fields));
  memset(&image , 0, sizeof(image));
  memset(&pbo   , 0, sizeof(pbo));
  videoBuffer = nullptr;
  loaded = false;
}

void CLinuxRendererGL::CopyFrameMetadata(CPictureBuffer& buffer,
                                         const VideoPicture& picture)
{
  buffer.m_srcPrimaries = picture.color_primaries;
  buffer.m_srcColSpace = picture.color_space;
  buffer.m_srcColTransfer = picture.color_transfer;
  buffer.m_srcFullRange = picture.color_range == 1;
  buffer.m_srcBits = picture.colorBits;
  buffer.hasDoviMetadata = picture.hasDoviMetadata;
  buffer.doviMaxPqY = picture.doviMaxPqY;
  buffer.doviRpuData = picture.doviRpuData;
  buffer.doviMetadataBlob = picture.doviMetadataBlob;
  buffer.hasDisplayMetadata = picture.hasDisplayMetadata;
  buffer.displayMetadata = picture.displayMetadata;
  buffer.hasLightMetadata = picture.hasLightMetadata;
  buffer.lightMetadata = picture.lightMetadata;
}

CBaseRenderer* CLinuxRendererGL::Create(CVideoBuffer *buffer)
{
  return new CLinuxRendererGL();
}

bool CLinuxRendererGL::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CLinuxRendererGL::Create);
  return true;
}

CLinuxRendererGL::CLinuxRendererGL()
{
  m_iFlags = 0;
  m_format = AV_PIX_FMT_NONE;

  std::tie(m_useDithering, m_ditherDepth) = CServiceBroker::GetWinSystem()->GetDitherSettings();
  // TODO: GL does not support Auto dithering yet; treat as 8-bit (previous default)
  if (m_ditherDepth == 0)
    m_ditherDepth = 8;

  m_fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();

  m_fbo.width = 0.0;
  m_fbo.height = 0.0;

  m_ColorManager = std::make_unique<CColorManager>();
  m_tCLUTTex = 0;
  m_CLUT = NULL;
  m_CLUTsize = 0;
  m_cmsToken = -1;
  m_cmsOn = false;

  m_renderSystem = dynamic_cast<CRenderSystemGL*>(CServiceBroker::GetRenderSystem());

  int32_t intermediatePrecision = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERPRECISION);
  if (intermediatePrecision == 16)
  {
    m_intermediateFormat = GL_RGBA16;
    m_intermediateType = GL_SHORT;
    m_intermediateGammaCorrection = true;
  }
  else if (intermediatePrecision == 10)
  {
    m_intermediateFormat = GL_RGB10_A2;
    m_intermediateType = GL_UNSIGNED_INT_2_10_10_10_REV;
    m_intermediateGammaCorrection = true;
  }
  CLog::Log(LOGDEBUG, "GL: HQ scaler precision={}, intermediate format={:#x}",
            intermediatePrecision, static_cast<unsigned>(m_intermediateFormat));
}

CLinuxRendererGL::~CLinuxRendererGL()
{
  UnInit();

  if (m_pYUVShader)
  {
    delete m_pYUVShader;
    m_pYUVShader = nullptr;
  }

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }
}

bool CLinuxRendererGL::ValidateRenderer()
{
  if (!m_bConfigured)
    return false;

  // if its first pass, just init textures and return
  if (ValidateRenderTarget())
    return false;

  int index = m_iYUVRenderBuffer;
  const CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
    return false;

  return true;
}

bool CLinuxRendererGL::ValidateRenderTarget()
{
  if (!m_bValidated)
  {
#ifdef HAVE_LIBPLACEBO
    RetireOutputPreparationRenderTargetLifetime();
    ++m_plExecutionContextGeneration;
    if (m_plExecutionContextGeneration == 0)
      m_plExecutionContextGeneration = 1;
#endif
    // function pointer for texture might change in
    // call to LoadShaders
    glFinish();
    for (int i = 0; i < NUM_BUFFERS; i++)
    {
      DeleteTexture(i);
    }

    // trigger update of video filters
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;

    // create the yuv textures
    UpdateVideoFilter();
    LoadShaders();
    if (m_renderMethod < 0)
      return false;

    if (m_textureTarget == GL_TEXTURE_RECTANGLE)
      CLog::Log(LOGINFO, "Using GL_TEXTURE_RECTANGLE");
    else
      CLog::Log(LOGINFO, "Using GL_TEXTURE_2D");

    for (int i = 0; i < m_NumYUVBuffers; i++)
      CreateTexture(i);

    m_bValidated = true;
    return true;
  }
  return false;
}

bool CLinuxRendererGL::Configure(const VideoPicture &picture, float fps, unsigned int orientation)
{
#if defined(HAVE_LIBPLACEBO) && defined(HAVE_WAYLAND)
  if (auto* winSystem =
          dynamic_cast<KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL*>(
              CServiceBroker::GetWinSystem()))
  {
    const pl_gpu gpu = winSystem->GetPlaceboGpu();
    const pl_renderer renderer = winSystem->GetPlaceboRenderer();
    if (gpu != m_plQualifiedGpu || renderer != m_plQualifiedRenderer)
    {
      RetireOutputPreparationRenderTargetLifetime();
      ++m_plExecutionContextGeneration;
      if (m_plExecutionContextGeneration == 0)
        m_plExecutionContextGeneration = 1;
      m_plQualifiedGpu = gpu;
      m_plQualifiedRenderer = renderer;
      m_plPeakDetectionEnabled.reset();
      m_plPeakDetectionSource.reset();
      m_plPeakDetectionSettingsGeneration = 0;
    }
  }
#endif
  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;
  m_fps = fps;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsStereoMode(picture.stereoMode);

  m_srcPrimaries = picture.color_primaries;
  m_toneMap = false;

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  m_bConfigured = true;
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  m_scalingMethod = m_videoSettings.m_ScalingMethod;

  // Ensure that textures are recreated and rendering starts only after the 1st
  // frame is loaded after every call to Configure().
  m_bValidated = false;

  m_nonLinStretch = false;
  m_nonLinStretchGui = false;
  m_pixelRatio = 1.0;

  m_pboSupported = CGLExtensions::IsExtensionSupported(CGLExtensions::ARB_pixel_buffer_object);

  if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
    CLog::Log(LOGWARNING, "LinuxRendererGL::Configure: SetVideoOutput failed");

  // SetVideoOutput owns surface format and output-role preparation only.
  // Output colour signalling remains neutral until RenderManager submits a
  // validated VideoOutputColorState through SubmitColorOutputSignal.
  KODI::VIDEO::VideoOutputColorState neutralOutput;
  neutralOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  neutralOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  const auto neutralStatus = SubmitColorOutputSignal(neutralOutput);
  if (neutralStatus != KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED)
  {
    CLog::Log(LOGWARNING,
              "LinuxRendererGL::Configure: failed to establish neutral SDR output state");
    m_passthroughHDR = false;
    m_hdrFboActive = false;
    CServiceBroker::GetWinSystem()->SetGuiCompositing(false);
  }

  // load 3DLUT
  if (m_ColorManager->IsEnabled())
  {
    if (!m_ColorManager->CheckConfiguration(m_cmsToken, m_srcPrimaries))
    {
      CLog::Log(LOGDEBUG, "CMS configuration changed, reload LUT");
      if (!LoadCLUT())
        return false;
    }
    m_cmsOn = true;
  }
  else
  {
    m_cmsOn = false;
  }

  return true;
}

bool CLinuxRendererGL::ConfigChanged(const VideoPicture &picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
    return true;

  return false;
}

KODI::VIDEO::RendererColorCapabilities CLinuxRendererGL::GetColorCapabilities() const
{
  // Hardware-import renderers may inherit the progressive GL source-import
  // path while explicitly remaining direct-only executors. Never advertise
  // libplacebo processing to policy when the concrete renderer cannot admit
  // the matching qualified request: policy must select a direct compatible
  // path or fail closed before submission.
  if (GetQualifiedExecutionClass() ==
      KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY)
    return GetDirectOnlyColorCapabilities();

  auto capabilities = GetProgressiveColorCapabilities();
#ifdef HAVE_LIBPLACEBO
  // The static progressive contract cannot truthfully promise temporal peak
  // detection before a libplacebo GPU exists. Publish it only from the exact
  // active backend selected during Configure().
  capabilities.peakDetection =
      KODI::VIDEO::LIBPLACEBO::CanExecuteLibplaceboPeakDetection(m_plQualifiedGpu);
#endif
  return capabilities;
}

KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
CLinuxRendererGL::GetOutputPreparationRenderTargetSnapshot() const
{
#ifdef HAVE_LIBPLACEBO
  return m_outputPreparationRenderTargetProducer.GetSnapshot();
#else
  return {};
#endif
}

void CLinuxRendererGL::PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle)
{
#ifdef HAVE_LIBPLACEBO
  // This path deliberately owns no presentation admission. It only executes
  // the already-qualified current frame into the renderer-owned off-screen
  // target so the native image-description transaction can be prepared.
  if (!handle.QueueIndexValid(m_NumYUVBuffers) || handle.generation == 0 ||
      m_buffers[handle.index].generation != handle.generation)
  {
    return;
  }

  m_currentField = FIELD_FULL;
  if (!ShouldExecuteQualifiedColorRequest(m_buffers[handle.index]))
    return;

  const bool previousPreparationState = m_preparingQualifiedOutputTarget;
  m_preparingQualifiedOutputTarget = true;
  RenderUpdate(handle, RenderFrameHandle::ReservedPresentation(), false, RENDER_FLAG_NOOSD, 255);
  m_preparingQualifiedOutputTarget = previousPreparationState;

  // A failed preparation must not leave a previously available target
  // publishable for this newer exact frame.
  if (!m_plTargetValid[handle.index])
    RetireOutputPreparationRenderTargetLifetime();
#else
  static_cast<void>(handle);
#endif
}

KODI::VIDEO::RendererColorCapabilities CLinuxRendererGL::GetProgressiveColorCapabilities()
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
#ifdef HAVE_LIBPLACEBO
  // These are processing capabilities of the existing progressive GL import
  // path. Native output signaling and interlaced processing remain unsupported.
  capabilities.sourceImport = KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  capabilities.dolbyVision =
      KODI::VIDEO::DolbyVisionProcessingCapability::RESHAPE_ONLY;
  capabilities.hlg = KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  capabilities.hdr10Plus = KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability();
  capabilities.pqToneMapping = true;
  // No active pl_gpu is available from this static discovery seam. The
  // instance accessor upgrades this only after Configure binds one.
  capabilities.peakDetection = false;
#endif
  return capabilities;
}

KODI::VIDEO::RendererColorCapabilities CLinuxRendererGL::GetDirectOnlyColorCapabilities()
{
  auto capabilities = GetProgressiveColorCapabilities();
  capabilities.dolbyVision = KODI::VIDEO::DolbyVisionProcessingCapability::NONE;
  capabilities.hlg = KODI::VIDEO::HlgProcessingCapability::NONE;
  capabilities.hdr10Plus = KODI::VIDEO::Hdr10PlusCapability::NONE;
  capabilities.pqToneMapping = false;
  capabilities.peakDetection = false;
  return capabilities;
}

void CLinuxRendererGL::AddVideoPicture(const VideoPicture& picture, int index)
{
  AddVideoPicture(picture, index, 0);
}

void CLinuxRendererGL::AddVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle)
{
  AddVideoPicture(picture, handle.index, handle.generation);
}

RendererSubmissionResult CLinuxRendererGL::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) ||
      !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing invalid submission handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::INVALID_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!picture.videoBuffer)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing submission without video buffer handle={}",
               handle.ToString());
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  const CPictureBuffer& buf = m_buffers[handle.index];
  if (buf.videoBuffer || buf.generation != 0)
  {
    CLog::LogF(
        LOGERROR,
        "FRAMEOWNER refusing submission into occupied slot handle={} "
        "currentGeneration={} hasVideoBuffer={}",
        handle.ToString(),
        buf.generation,
        buf.videoBuffer != nullptr);
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }

  AddVideoPicture(picture, handle);
  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

RendererSubmissionResult CLinuxRendererGL::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest)
{
  if (GetQualifiedExecutionClass() !=
      KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR)
  {
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }

  if (!HasExactQualifiedExecutionBinding(colorRequest, handle, picture.identity,
                                         GetRendererExecutionGeneration()))
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};

  KODI::VIDEO::VideoColorRenderRequest qualifiedRequest = colorRequest;
  qualifiedRequest.importedLayout = GetColorImportedLayout(picture);
  if (!KODI::VIDEO::ValidateVideoColorRenderRequest(
          qualifiedRequest, handle, picture.identity))
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE, RendererSubmissionDisposition::CALLER_RETAINED};

  const RendererSubmissionResult result = SubmitVideoPicture(picture, handle);
  if (result.status == RendererSubmissionStatus::ACCEPTED)
    m_buffers[handle.index].colorRequest = std::move(qualifiedRequest);
  return result;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CLinuxRendererGL::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
{
  if (GetQualifiedExecutionClass() !=
      KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR)
  {
    return KODI::VIDEO::RejectRendererQualifiedExecution(
        colorRequest,
        KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }
  return EvaluateQualifiedExecutionAdmission(colorRequest, GetRendererExecutionGeneration());
}

KODI::VIDEO::RendererQualifiedExecutionAdmission
CLinuxRendererGL::EvaluateQualifiedExecutionAdmission(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
    uint64_t rendererExecutionGeneration)
{
  using namespace KODI::VIDEO;

  if (!colorRequest.IsGenerationQualified())
    return RejectRendererQualifiedExecution(colorRequest,
                                            RendererQualifiedExecutionRejection::INVALID_REQUEST);
  if (rendererExecutionGeneration == 0 ||
      colorRequest.rendererExecutionGeneration != rendererExecutionGeneration)
  {
    return RejectRendererQualifiedExecution(
        colorRequest, RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  }

  if (colorRequest.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
      (colorRequest.disposition != PolicyDisposition::SAFE_FALLBACK ||
       colorRequest.safeFallbackExecution != SafeFallbackExecution::QUALIFIED_PROCESSING))
  {
    return RejectRendererQualifiedExecution(
        colorRequest, RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
  }

  if (!ValidateVideoColorRenderRequestTransport(colorRequest, colorRequest.handle,
                                                colorRequest.identity))
  {
    return RejectRendererQualifiedExecution(colorRequest,
                                            colorRequest.scanMode != SourceScanMode::PROGRESSIVE
                                                ? RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING
                                                : RendererQualifiedExecutionRejection::INVALID_REQUEST);
  }
#ifndef HAVE_LIBPLACEBO
  return RejectRendererQualifiedExecution(
      colorRequest, RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
#else
  return {colorRequest.execution == ColorExecutionDisposition::SAFE_FALLBACK
              ? RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK
              : RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, colorRequest.identity, colorRequest.handle,
          colorRequest.rendererGeneration, colorRequest.rendererExecutionGeneration,
          std::nullopt, std::nullopt};
#endif
}

bool CLinuxRendererGL::HasExactQualifiedExecutionBinding(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
    const RenderFrameHandle& handle,
    const VideoPictureIdentity& identity,
    uint64_t rendererExecutionGeneration)
{
  return colorRequest.IsGenerationQualified() && rendererExecutionGeneration != 0 &&
         colorRequest.rendererExecutionGeneration == rendererExecutionGeneration &&
         colorRequest.handle == handle && colorRequest.identity.epoch == identity.epoch &&
         colorRequest.identity.sequence == identity.sequence &&
         colorRequest.identity.timelineGeneration == identity.timelineGeneration;
}

bool CLinuxRendererGL::CanExecuteRetainedQualifiedRequest(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest,
    const RenderFrameHandle& handle,
    const VideoPictureIdentity& identity,
    uint64_t rendererExecutionGeneration)
{
  return HasExactQualifiedExecutionBinding(colorRequest, handle, identity,
                                           rendererExecutionGeneration) &&
         KODI::VIDEO::ValidateVideoColorRenderRequest(colorRequest, handle, identity);
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus CLinuxRendererGL::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  if (!KODI::VIDEO::IsVideoColorOutputStateValid(output))
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  const auto status = CServiceBroker::GetWinSystem()->SetColorOutputSignal(output);
  if (status != KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED)
    return status;

  int transfer = 0;
  if (output.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020)
    transfer = AVCOL_TRC_SMPTE2084;
  else if (output.encoding == KODI::VIDEO::OutputEncoding::HLG_BT2020)
    transfer = AVCOL_TRC_ARIB_STD_B67;
  m_passthroughHDR = output.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709;
  m_hdrFboActive =
      m_passthroughHDR && CServiceBroker::GetWinSystem()->SetGuiCompositing(transfer);
  if (!m_passthroughHDR)
    CServiceBroker::GetWinSystem()->SetGuiCompositing(0);
  return status;
}

KODI::VIDEO::VideoColorImportedLayout CLinuxRendererGL::GetColorImportedLayout(
    const VideoPicture& picture) const
{
  KODI::VIDEO::VideoColorImportedLayout imported;
  const AVPixFmtDescriptor* descriptor =
      av_pix_fmt_desc_get(picture.sourceColorState.layout.pixelFormat);
  if (!descriptor || descriptor->nb_components <= 0)
    return imported;

  int highestPlane = -1;
  for (int component = 0; component < descriptor->nb_components; ++component)
  {
    const int plane = descriptor->comp[component].plane;
    if (plane < 0 || plane >= static_cast<int>(imported.planes.size()))
      return {};
    highestPlane = std::max(highestPlane, plane);
    ++imported.planes[plane].componentCount;
    if (plane > 0 && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB))
    {
      imported.planes[plane].widthShift = descriptor->log2_chroma_w;
      imported.planes[plane].heightShift = descriptor->log2_chroma_h;
    }
  }
  imported.importedTextureCount = static_cast<uint8_t>(highestPlane + 1);
  imported.libplaceboPlaneCount = imported.importedTextureCount;
  imported.packing = picture.sourceColorState.layout.packing;
  return imported;
}

bool CLinuxRendererGL::IsColorRenderRequestCurrent(const RenderFrameHandle& handle,
                                                   const VideoPictureIdentity& identity) const
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) || !handle.HasGeneration())
    return false;

  const CPictureBuffer& buffer = m_buffers[handle.index];
  if (buffer.generation != handle.generation || buffer.identity.epoch != identity.epoch ||
      buffer.identity.sequence != identity.sequence ||
      buffer.identity.timelineGeneration != identity.timelineGeneration ||
      !buffer.colorRequest.has_value())
    return false;

  const auto& request = *buffer.colorRequest;
  return request.IsGenerationQualified() && request.handle == handle &&
         request.rendererExecutionGeneration == GetRendererExecutionGeneration() &&
         request.identity.epoch == identity.epoch &&
         request.identity.sequence == identity.sequence &&
         request.identity.timelineGeneration == identity.timelineGeneration;
}

std::optional<KODI::VIDEO::VideoColorRenderResult> CLinuxRendererGL::GetColorRenderResult(
    const RenderFrameHandle& handle, const VideoPictureIdentity& identity) const
{
  if (!IsColorRenderRequestCurrent(handle, identity))
    return std::nullopt;
  return m_buffers[handle.index].colorRenderResult;
}

void CLinuxRendererGL::AddVideoPicture(const VideoPicture& picture, int index, uint64_t generation)
{
  CPictureBuffer& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();
  buf.identity = picture.identity;
  buf.sourcePacketSequence = picture.sourcePacketSequence;
  buf.generation = generation;
  buf.loaded = false;
  buf.colorRenderResult.reset();
  buf.colorDiagnostics = {};

#ifdef HAVE_LIBPLACEBO
  m_plTargetGeneration[index] = 0;
  m_plTargetValid[index] = false;
  m_plTargetCacheKey[index].reset();
#endif

  CopyFrameMetadata(buf, picture);
}

void CLinuxRendererGL::ReleaseBuffer(int idx)
{
  CPictureBuffer& buf = m_buffers[idx];
#ifdef HAVE_LIBPLACEBO
  if (m_plTargetCacheKey[idx])
    LogColorCache(buf, KODI::VIDEO::RENDERER::ColorCacheEvent::INVALIDATE, "terminal-release");
#endif
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }

  buf.generation = 0;
  buf.identity.Reset();
  buf.sourcePacketSequence = 0;
  buf.colorRequest.reset();
  buf.colorRenderResult.reset();
  buf.colorDiagnostics = {};
#ifdef HAVE_LIBPLACEBO
  m_plTargetCacheKey[idx].reset();
#endif
}

bool CLinuxRendererGL::ReleaseBuffer(
    const RenderFrameHandle& handle)
{
  return ReleaseBuffer(handle.index, handle.generation);
}

bool CLinuxRendererGL::ReleaseBuffer(int idx, uint64_t generation)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
  {
    CLog::LogF(LOGERROR,
               "refusing invalid buffer release index={} generation={}",
               idx,
               generation);
    return false;
  }

  const CPictureBuffer& buf = m_buffers[idx];
  if (buf.generation != generation)
  {
    CLog::LogF(LOGERROR,
               "refusing stale buffer release index={} generation={} currentGeneration={}",
               idx,
               generation,
               buf.generation);
    return false;
  }

  ReleaseBuffer(idx);
  return true;
}

RendererReleaseStatus CLinuxRendererGL::TryReleaseBuffer(
    const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER invalid GL terminal-release handle={}",
               handle.ToString());
    return RendererReleaseStatus::INVALID_HANDLE;
  }

  const CPictureBuffer& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER stale GL terminal-release handle={} currentGeneration={}",
               handle.ToString(), buf.generation);
    return RendererReleaseStatus::STALE_HANDLE;
  }

  // Derived GL backends may retain GPU or decoder references through NeedBuffer().
  if (NeedBuffer(handle.index))
    return RendererReleaseStatus::PENDING;

  return ReleaseBuffer(handle) ? RendererReleaseStatus::RELEASED
                               : RendererReleaseStatus::BACKEND_ERROR;
}

bool CLinuxRendererGL::IsPictureIdentityCurrent(
    int idx,
    const VideoPictureIdentity& identity) const
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return false;

  const CPictureBuffer& buf = m_buffers[idx];

  return buf.identity.epoch == identity.epoch &&
         buf.identity.sequence == identity.sequence &&
         buf.identity.timelineGeneration == identity.timelineGeneration;
}

bool CLinuxRendererGL::IsPictureIdentityCurrent(
    const RenderFrameHandle& handle,
    const VideoPictureIdentity& identity) const
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) ||
      !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing invalid identity handle={}",
               handle.ToString());
    return false;
  }

  const CPictureBuffer& buf = m_buffers[handle.index];
  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale identity handle={} currentGeneration={}",
               handle.ToString(),
               buf.generation);
    return false;
  }

  return IsPictureIdentityCurrent(handle.index, identity);
}

void CLinuxRendererGL::GetPlaneTextureSize(CYuvPlane& plane)
{
  /* texture is assumed to be bound */
  GLint width  = 0
      , height = 0
      , border = 0;
  glGetTexLevelParameteriv(m_textureTarget, 0, GL_TEXTURE_WIDTH , &width);
  glGetTexLevelParameteriv(m_textureTarget, 0, GL_TEXTURE_HEIGHT, &height);
  glGetTexLevelParameteriv(m_textureTarget, 0, GL_TEXTURE_BORDER, &border);
  plane.texwidth  = width  - 2 * border;
  plane.texheight = height - 2 * border;
  if(plane.texwidth <= 0 || plane.texheight <= 0)
  {
    CLog::Log(LOGDEBUG, "CLinuxRendererGL::GetPlaneTextureSize - invalid size {}x{} - {}", width,
              height, border);
    /* to something that avoid division by zero */
    plane.texwidth  = 1;
    plane.texheight = 1;
  }
}

void CLinuxRendererGL::CalculateTextureSourceRects(int source, int num_planes)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im  = &buf.image;

  // calculate the source rectangle
  for(int field = 0; field < 3; field++)
  {
    for(int plane = 0; plane < num_planes; plane++)
    {
      CYuvPlane& p = buf.fields[field][plane];

      p.rect = m_sourceRect;
      p.width  = im->width;
      p.height = im->height;

      if(field != FIELD_FULL)
      {
        /* correct for field offsets and chroma offsets */
        float offset_y = 0.5f;
        if(plane != 0)
          offset_y += 0.5f;
        if(field == FIELD_BOT)
          offset_y *= -1;

        p.rect.y1 += offset_y;
        p.rect.y2 += offset_y;

        /* half the height if this is a field */
        p.height  *= 0.5f;
        p.rect.y1 *= 0.5f;
        p.rect.y2 *= 0.5f;
      }

      if(plane != 0)
      {
        p.width   /= 1 << im->cshift_x;
        p.height  /= 1 << im->cshift_y;

        p.rect.x1 /= 1 << im->cshift_x;
        p.rect.x2 /= 1 << im->cshift_x;
        p.rect.y1 /= 1 << im->cshift_y;
        p.rect.y2 /= 1 << im->cshift_y;
      }

      // protect against division by zero
      if (p.texheight == 0 || p.texwidth == 0 ||
          p.pixpertex_x == 0 || p.pixpertex_y == 0)
      {
        continue;
      }

      p.height  /= p.pixpertex_y;
      p.rect.y1 /= p.pixpertex_y;
      p.rect.y2 /= p.pixpertex_y;
      p.width   /= p.pixpertex_x;
      p.rect.x1 /= p.pixpertex_x;
      p.rect.x2 /= p.pixpertex_x;

      if (m_textureTarget == GL_TEXTURE_2D)
      {
        p.height  /= p.texheight;
        p.rect.y1 /= p.texheight;
        p.rect.y2 /= p.texheight;
        p.width   /= p.texwidth;
        p.rect.x1 /= p.texwidth;
        p.rect.x2 /= p.texwidth;
      }
    }
  }
}

void CLinuxRendererGL::LoadPlane(CYuvPlane& plane, int type,
                                 unsigned width, unsigned height,
                                 int stride, int bpp, void* data)
{

  if (plane.pbo)
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, plane.pbo);

  int bps = bpp * KODI::UTILS::GL::glFormatElementByteCount(type);

  unsigned datatype;
  if (bpp == 2)
    datatype = GL_UNSIGNED_SHORT;
  else
    datatype = GL_UNSIGNED_BYTE;

  glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / bps);
  glBindTexture(m_textureTarget, plane.id);
  glTexSubImage2D(m_textureTarget, 0, 0, 0, width, height, type, datatype, data);

  /* check if we need to load any border pixels */
  if (height < plane.texheight)
    glTexSubImage2D(m_textureTarget, 0, 0, height, width, 1, type, datatype,
                    (unsigned char*)data + stride * (height - 1));

  if (width < plane.texwidth)
    glTexSubImage2D(m_textureTarget, 0, width, 0, 1, height, type, datatype,
                    (unsigned char*)data + bps * (width - 1));

  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glBindTexture(m_textureTarget, 0);
  if (plane.pbo)
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

RendererFlushResult CLinuxRendererGL::FlushWithDisposition(bool saveBuffers)
{
  const bool safe = saveBuffers && CanSaveBuffers();

  RendererFlushResult result;
  result.buffersPreserved = safe;

  /*
   * Complete outstanding GL use before relinquishing any exact frame
   * lifetime. This is GPU synchronization only; logical retirement remains
   * owned by RenderManager.
   */
  glFinish();
#ifdef HAVE_LIBPLACEBO
  RetireOutputPreparationRenderTargetLifetime();
#endif

  for (int i = 0; i < m_NumYUVBuffers; i++)
  {
    RendererFlushSlotDisposition disposition;
    disposition.index = i;
    disposition.generation = m_buffers[i].generation;
    disposition.bufferPreserved = safe;
    disposition.texturePreserved = safe;
    disposition.mappingPreserved = false;

    /*
     * Buffer reuse may preserve renderer allocation, but it must never
     * preserve the old generation-qualified frame lifetime. Release the
     * submitted VideoBuffer, identity and frame-specific state after GL use
     * has completed. Keep only reusable texture allocation when permitted.
     */
    ReleaseBuffer(i);

    if (!safe)
      DeleteTexture(i);

#ifdef HAVE_LIBPLACEBO
    m_plTargetCacheKey[i].reset();
    m_plTargetValid[i] = false;
    m_plTargetGeneration[i] = 0;
#endif

    disposition.releaseStatus = RendererReleaseStatus::RELEASED;
    result.slots.emplace_back(disposition);
  }

  delete m_pYUVShader;
  m_pYUVShader = nullptr;
  delete m_pVideoFilterShader;
  m_pVideoFilterShader = nullptr;

  glFinish();
  m_bValidated = false;
  m_fbo.fbo.Cleanup();
  m_iYUVRenderBuffer = 0;

  result.gpuIdle = true;
  return result;
}

void CLinuxRendererGL::Update()
{
  if (!m_bConfigured)
    return;

  ManageRenderArea();
  ValidateRenderTarget();
}
void CLinuxRendererGL::RenderUpdate(const RenderFrameHandle& handle,
                                    const RenderFrameHandle& handle2,
                                    bool clear,
                                    unsigned int flags,
                                    unsigned int alpha)
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) ||
      handle.generation == 0)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing invalid render handle={}",
               handle.ToString());
    return;
  }

  if (m_buffers[handle.index].generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale render handle={} currentGeneration={}",
               handle.ToString(),
               m_buffers[handle.index].generation);
    return;
  }

  if (handle2.QueueIndexValid(m_NumYUVBuffers) &&
      m_buffers[handle2.index].generation != handle2.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale past render handle={} currentGeneration={}",
               handle2.ToString(),
               m_buffers[handle2.index].generation);
    return;
  }

  RenderUpdate(handle.index,
               handle2.QueueIndexValid(m_NumYUVBuffers) ? handle2.index : -1,
               clear,
               flags,
               alpha);
}

void CLinuxRendererGL::RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  bool laterRendered = false;
  if (index2 >= 0)
    m_iYUVRenderBuffer = index2;
  else
    m_iYUVRenderBuffer = index;

  if (!ValidateRenderer())
  {
    if (clear) //if clear is set, we're expected to overwrite all backbuffer pixels, even if we have nothing to render
      ClearBackBuffer();

    return;
  }

  ManageRenderArea();

  if (!m_preparingQualifiedOutputTarget && clear)
  {
    //draw black bars when video is not transparent, clear the entire backbuffer when it is
    if (alpha == 255)
      DrawBlackBars();
    else
      ClearBackBuffer();
  }

  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  }
  else
  {
    glDisable(GL_BLEND);
  }

  if (m_pYUVShader)
    m_pYUVShader->SetAlpha(alpha/255);
  if (m_pVideoFilterShader)
    m_pVideoFilterShader->SetAlpha(alpha/255);

  const bool rendered = Render(flags, m_iYUVRenderBuffer);
  if (!rendered && !m_preparingQualifiedOutputTarget && clear)
    ClearBackBuffer();

  auto* winSystem = CServiceBroker::GetWinSystem();
  if (!m_preparingQualifiedOutputTarget && rendered && alpha == 255 && winSystem &&
      winSystem->IsHdrComposite())
  {
    GLint oldScissorBox[4] = {};
    GLfloat oldClearColor[4] = {};
    const GLboolean oldScissor = glIsEnabled(GL_SCISSOR_TEST);

    glGetIntegerv(GL_SCISSOR_BOX, oldScissorBox);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, oldClearColor);

    glEnable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    // Presentation geometry remains in GraphicsContext coordinates, but the
    // final HDR framebuffer can be larger under fractional Wayland scaling.
    // Use its attached extent for physical uncovered-region repair so a
    // transparent physical strip cannot survive below the logical surface.
    CSizeInt framebufferSize{
        CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
        CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight()};
#ifdef HAVE_WAYLAND
    if (auto* wayland = dynamic_cast<KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL*>(
            winSystem))
    {
      const CSizeInt attached = wayland->GetAttachedBufferSize();
      if (attached.Width() > 0 && attached.Height() > 0)
        framebufferSize = attached;
    }
#endif
    const int screenW = framebufferSize.Width();
    const int screenH = framebufferSize.Height();

    const int videoLeft = static_cast<int>(std::min({m_rotatedDestCoords[0].x, m_rotatedDestCoords[1].x,
                                                     m_rotatedDestCoords[2].x, m_rotatedDestCoords[3].x}));
    const int videoRight = static_cast<int>(std::max({m_rotatedDestCoords[0].x, m_rotatedDestCoords[1].x,
                                                      m_rotatedDestCoords[2].x, m_rotatedDestCoords[3].x}));
    const int videoTop = static_cast<int>(std::min({m_rotatedDestCoords[0].y, m_rotatedDestCoords[1].y,
                                                    m_rotatedDestCoords[2].y, m_rotatedDestCoords[3].y}));
    const int videoBottom = static_cast<int>(std::max({m_rotatedDestCoords[0].y, m_rotatedDestCoords[1].y,
                                                       m_rotatedDestCoords[2].y, m_rotatedDestCoords[3].y}));

    if (videoTop > 0)
    {
      glScissor(0, screenH - videoTop, screenW, videoTop);
      glClear(GL_COLOR_BUFFER_BIT);
    }

    if (videoBottom < screenH)
    {
      glScissor(0, 0, screenW, screenH - videoBottom);
      glClear(GL_COLOR_BUFFER_BIT);
    }

    if (videoLeft > 0)
    {
      glScissor(0, 0, videoLeft, screenH);
      glClear(GL_COLOR_BUFFER_BIT);
    }

    if (videoRight < screenW)
    {
      glScissor(videoRight, 0, screenW - videoRight, screenH);
      glClear(GL_COLOR_BUFFER_BIT);
    }

    glClearColor(oldClearColor[0], oldClearColor[1], oldClearColor[2], oldClearColor[3]);

    if (oldScissor)
      glEnable(GL_SCISSOR_TEST);
    else
      glDisable(GL_SCISSOR_TEST);

    glScissor(oldScissorBox[0], oldScissorBox[1], oldScissorBox[2], oldScissorBox[3]);
  }

  if (index2 >= 0)
  {
    m_iYUVRenderBuffer = index;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    if (m_pYUVShader)
      m_pYUVShader->SetAlpha(alpha/255/2);
    if (m_pVideoFilterShader)
      m_pVideoFilterShader->SetAlpha(alpha/255/2);

    laterRendered = Render(flags, m_iYUVRenderBuffer);
  }

  VerifyGLState();
  glEnable(GL_BLEND);
  glFlush();

#ifdef HAVE_LIBPLACEBO
  CPictureBuffer& diagnosticBuffer = m_buffers[index];
  if (diagnosticBuffer.colorRequest &&
      KODI::VIDEO::RENDERER::RecordColorCompositeDiagnostic(
          diagnosticBuffer.colorDiagnostics, *diagnosticBuffer.colorRequest,
          KODI::VIDEO::RENDERER::ColorCompositeStage::RENDER_UPDATE_COMPLETE))
  {
    const auto& request = *diagnosticBuffer.colorRequest;
    CLog::Log(LOGDEBUG,
              "COLOR-COMPOSITE stage=render-update-complete rendered={} clear={} alpha={} "
              "flags={:#x} guiLayer={} hdrComposite={} laterPastDraw={} identity={}:{}:{} "
              "handle={} generations={}/{}/{}",
              index2 >= 0 ? laterRendered : rendered, clear, alpha, flags, IsGuiLayer(),
              winSystem && winSystem->IsHdrComposite(), index2 >= 0, request.identity.epoch,
              request.identity.sequence, request.identity.timelineGeneration,
              request.handle.ToString(), request.rendererGeneration, request.displayGeneration,
              request.settingsGeneration);
  }
#endif
}

void CLinuxRendererGL::ClearBackBuffer()
{
  //set the entire backbuffer to black
  //if we do a two pass render, we have to draw a quad. else we might occlude OSD elements.
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_ALL_BACK_TO_FRONT)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0xff000000);
  }
  else
  {
    ClearBackBufferQuad();
  }
}

void CLinuxRendererGL::ClearBackBufferQuad()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());
  struct Svertex
  {
    float x, y;
  };

  std::vector<Svertex> vertices{
      {windowRect.x1, windowRect.y2 * 2},
      {windowRect.x1, windowRect.y1},
      {windowRect.x2 * 2, windowRect.y1},
  };

  glDisable(GL_BLEND);

  m_renderSystem->EnableShader(ShaderMethodGL::SM_DEFAULT);
  GLint posLoc = m_renderSystem->ShaderGetPos();
  GLint uniCol = m_renderSystem->ShaderGetUniCol();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);

  GLuint vertexVBO;
  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, vertices.size());

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  m_renderSystem->DisableShader();
}

//draw black bars around the video quad, this is more efficient than glClear()
//since it only sets pixels to black that aren't going to be overwritten by the video
void CLinuxRendererGL::DrawBlackBars()
{
  glDisable(GL_BLEND);

  struct Svertex
  {
    float x,y,z;
  };
  Svertex vertices[24];
  GLubyte count = 0;

  m_renderSystem->EnableShader(ShaderMethodGL::SM_DEFAULT);
  GLint posLoc = m_renderSystem->ShaderGetPos();
  GLint uniCol = m_renderSystem->ShaderGetUniCol();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);

  int osWindowWidth = CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth();
  int osWindowHeight = CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight();

  //top quad
  if (m_destRect.y1 > 0.0f)
  {
    GLubyte quad = count;
    vertices[quad].x = 0.0;
    vertices[quad].y = 0.0;
    vertices[quad].z = 0;
    vertices[quad+1].x = osWindowWidth;
    vertices[quad+1].y = 0;
    vertices[quad+1].z = 0;
    vertices[quad+2].x = osWindowWidth;
    vertices[quad+2].y = m_destRect.y1;
    vertices[quad+2].z = 0;
    vertices[quad+3] = vertices[quad+2];
    vertices[quad+4].x = 0;
    vertices[quad+4].y = m_destRect.y1;
    vertices[quad+4].z = 0;
    vertices[quad+5] = vertices[quad];
    count += 6;
  }

  // bottom quad
  if (m_destRect.y2 < osWindowHeight)
  {
    GLubyte quad = count;
    vertices[quad].x = 0.0;
    vertices[quad].y = m_destRect.y2;
    vertices[quad].z = 0;
    vertices[quad+1].x = osWindowWidth;
    vertices[quad+1].y = m_destRect.y2;
    vertices[quad+1].z = 0;
    vertices[quad+2].x = osWindowWidth;
    vertices[quad+2].y = osWindowHeight;
    vertices[quad+2].z = 0;
    vertices[quad+3] = vertices[quad+2];
    vertices[quad+4].x = 0;
    vertices[quad+4].y = osWindowHeight;
    vertices[quad+4].z = 0;
    vertices[quad+5] = vertices[quad];
    count += 6;
  }

  // left quad
  if (m_destRect.x1 > 0.0f)
  {
    GLubyte quad = count;
    vertices[quad].x = 0.0;
    vertices[quad].y = m_destRect.y1;
    vertices[quad].z = 0;
    vertices[quad+1].x = m_destRect.x1;
    vertices[quad+1].y = m_destRect.y1;
    vertices[quad+1].z = 0;
    vertices[quad+2].x = m_destRect.x1;
    vertices[quad+2].y = m_destRect.y2;
    vertices[quad+2].z = 0;
    vertices[quad+3] = vertices[quad+2];
    vertices[quad+4].x = 0;
    vertices[quad+4].y = m_destRect.y2;
    vertices[quad+4].z = 0;
    vertices[quad+5] = vertices[quad];
    count += 6;
  }

  // right quad
  if (m_destRect.x2 < osWindowWidth)
  {
    GLubyte quad = count;
    vertices[quad].x = m_destRect.x2;
    vertices[quad].y = m_destRect.y1;
    vertices[quad].z = 0;
    vertices[quad+1].x = osWindowWidth;
    vertices[quad+1].y = m_destRect.y1;
    vertices[quad+1].z = 0;
    vertices[quad+2].x = osWindowWidth;
    vertices[quad+2].y = m_destRect.y2;
    vertices[quad+2].z = 0;
    vertices[quad+3] = vertices[quad+2];
    vertices[quad+4].x = m_destRect.x2;
    vertices[quad+4].y = m_destRect.y2;
    vertices[quad+4].z = 0;
    vertices[quad+5] = vertices[quad];
    count += 6;
  }

  GLuint vertexVBO;

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex)*count, &vertices[0], GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 3, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, count);

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  m_renderSystem->DisableShader();
}

void CLinuxRendererGL::UpdateVideoFilter()
{
  if (!m_pVideoFilterShader)
  {
    m_pVideoFilterShader = new DefaultFilterShader();
    if (!m_pVideoFilterShader->CompileAndLink())
    {
      CLog::Log(LOGERROR, "CLinuxRendererGL::UpdateVideoFilter: Error compiling and linking video filter shader");
      return;
    }
  }

  bool pixelRatioChanged = (CDisplaySettings::GetInstance().GetPixelRatio() > 1.001f ||
                            CDisplaySettings::GetInstance().GetPixelRatio() < 0.999f) !=
                            (m_pixelRatio > 1.001f || m_pixelRatio < 0.999f);
  bool nonLinStretchChanged = false;
  bool cmsChanged = (m_cmsOn != m_ColorManager->IsEnabled()) ||
                    (m_cmsOn && !m_ColorManager->CheckConfiguration(m_cmsToken, m_srcPrimaries));
  if (m_nonLinStretchGui != CDisplaySettings::GetInstance().IsNonLinearStretched() || pixelRatioChanged)
  {
    m_nonLinStretchGui = CDisplaySettings::GetInstance().IsNonLinearStretched();
    m_pixelRatio = CDisplaySettings::GetInstance().GetPixelRatio();
    m_reloadShaders = true;
    nonLinStretchChanged = true;

    if (m_nonLinStretchGui && (m_pixelRatio < 0.999f || m_pixelRatio > 1.001f) && Supports(RENDERFEATURE_NONLINSTRETCH))
    {
      m_nonLinStretch = true;
      CLog::Log(LOGDEBUG, "GL: Enabling non-linear stretch");
    }
    else
    {
      m_nonLinStretch = false;
      CLog::Log(LOGDEBUG, "GL: Disabling non-linear stretch");
    }
  }

  CRect srcRect, dstRect, viewRect;
  GetVideoRect(srcRect, dstRect, viewRect);

  // TODO: UpdateVideoFilter may be called with a 0x0 viewport before the
  // display resolution is established (the WHITELIST/resolution ADJUST happens
  // ~500ms after the first RenderUpdate). The root-cause fix is in PR #28161
  // (viewport-0x0-fix). Remove this bail-out once #28161 lands on master.
  if (viewRect.Height() == 0 || viewRect.Width() == 0)
    return;

  if (m_scalingMethodGui == m_videoSettings.m_ScalingMethod &&
      viewRect.Height() == m_lastViewRect.Height() && viewRect.Width() == m_lastViewRect.Width() &&
      srcRect.Height() == m_lastSourceRect.Height() &&
      srcRect.Width() == m_lastSourceRect.Width() && !nonLinStretchChanged && !cmsChanged)
    return;

  // Reload shader when the scaling method, non-linear stretch state, or CMS
  // configuration changes. Also reload when non-linear stretch is currently
  // active, because its shader bakes in viewport-dependent stretch parameters
  // and we may be here due to a viewport change.
  if (m_scalingMethod != m_videoSettings.m_ScalingMethod || nonLinStretchChanged || cmsChanged ||
      m_nonLinStretch)
    m_reloadShaders = true;

  if (cmsChanged)
  {
    if (m_ColorManager->IsEnabled())
    {
      if (!m_ColorManager->CheckConfiguration(m_cmsToken, m_srcPrimaries))
      {
        CLog::Log(LOGDEBUG, "CMS configuration changed, reload LUT");
        LoadCLUT();
      }
      m_cmsOn = true;
    }
    else
    {
      m_cmsOn = false;
    }
  }

  const ESCALINGMETHOD previousMethod = m_scalingMethod;
  m_scalingMethodGui = m_videoSettings.m_ScalingMethod;
  m_scalingMethod = m_scalingMethodGui;
  m_lastViewRect = viewRect;
  m_lastSourceRect = srcRect;

  if (!Supports(m_scalingMethod))
  {
    CLog::Log(LOGWARNING,
              "CLinuxRendererGL::UpdateVideoFilter - chosen scaling method {}, is not supported by "
              "renderer",
              m_scalingMethod);
    m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }
  m_fbo.fbo.Cleanup();

  VerifyGLState();

  if (m_scalingMethod == VS_SCALINGMETHOD_AUTO)
  {
    bool scaleSD = m_sourceHeight < 720 && m_sourceWidth < 1280;
    bool scaleUp = (int)m_sourceHeight < m_viewRect.Height() && (int)m_sourceWidth < m_viewRect.Width();
    bool scaleFps = m_fps < CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAutoScaleMaxFps + 0.01f;

    if (Supports(VS_SCALINGMETHOD_LANCZOS3_FAST) && scaleSD && scaleUp && scaleFps)
      m_scalingMethod = VS_SCALINGMETHOD_LANCZOS3_FAST;
    else
      m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_scalingMethod != previousMethod)
    m_reloadShaders = true;

  switch (m_scalingMethod)
  {
  case VS_SCALINGMETHOD_NEAREST:
  case VS_SCALINGMETHOD_LINEAR:
    SetTextureFilter(m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR);
    m_renderQuality = RQ_SINGLEPASS;
    if (m_nonLinStretch)
    {
      m_pVideoFilterShader = new StretchFilterShader();
      if (!m_pVideoFilterShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "GL: Error compiling and linking video filter shader");
        break;
      }
    }
    else
    {
      m_pVideoFilterShader = new DefaultFilterShader();
      if (!m_pVideoFilterShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "GL: Error compiling and linking video filter shader");
        break;
      }
    }
    return;

  case VS_SCALINGMETHOD_LANCZOS3_FAST:
  case VS_SCALINGMETHOD_SPLINE36_FAST:
    {
      EShaderFormat fmt = GetShaderFormat();
      if (fmt == SHADER_NV12 || (fmt >= SHADER_YV12 && fmt <= SHADER_YV12_16))
      {
        unsigned int major, minor;
        m_renderSystem->GetRenderVersion(major, minor);
        if (major >= 4)
        {
          SetTextureFilter(GL_LINEAR);
          m_renderQuality = RQ_SINGLEPASS;
          return;
        }
      }

      [[fallthrough]];
    }

  case VS_SCALINGMETHOD_LANCZOS2:
  case VS_SCALINGMETHOD_SPLINE36:
  case VS_SCALINGMETHOD_LANCZOS3:
  case VS_SCALINGMETHOD_CUBIC_B_SPLINE:
  case VS_SCALINGMETHOD_CUBIC_MITCHELL:
  case VS_SCALINGMETHOD_CUBIC_CATMULL:
  case VS_SCALINGMETHOD_CUBIC_0_075:
  case VS_SCALINGMETHOD_CUBIC_0_1:
    if (m_renderMethod & RENDER_GLSL)
    {
      if (!m_fbo.fbo.Initialize())
      {
        CLog::Log(LOGERROR, "GL: Error initializing FBO");
        break;
      }

      // TODO: consider falling back to GL_RGBA8 if requested format fails,
      // as GLES does for GL_RGB10_A2 / GL_RGBA16F on GLES 2.0 contexts.
      if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                            m_intermediateFormat, m_intermediateType, GL_NEAREST))
      {
        CLog::Log(LOGERROR, "GL: Error creating texture and binding to FBO");
        break;
      }
    }

    GLSLOutput *out;
    out = new GLSLOutput(3,
        m_useDithering,
        m_ditherDepth,
        m_cmsOn ? m_fullRange : false,
        m_cmsOn ? m_tCLUTTex : 0,
        m_CLUTsize);
    m_pVideoFilterShader = new ConvolutionFilterShader(m_scalingMethod, m_nonLinStretch,
                                                       m_intermediateGammaCorrection, out);
    if (!m_pVideoFilterShader->CompileAndLink())
    {
      CLog::Log(LOGERROR, "GL: Error compiling and linking video filter shader");
      break;
    }

    CLog::Log(LOGINFO, "GL: FBO intermediate format {:#x}",
              static_cast<unsigned>(m_intermediateFormat));
    CLog::Log(LOGINFO, "GL: Selecting multi pass rendering");
    m_renderQuality = RQ_MULTIPASS;
    return;

  case VS_SCALINGMETHOD_BICUBIC_SOFTWARE:
  case VS_SCALINGMETHOD_LANCZOS_SOFTWARE:
  case VS_SCALINGMETHOD_SINC_SOFTWARE:
  case VS_SCALINGMETHOD_SINC8:
    CLog::Log(LOGERROR, "GL: TODO: This scaler has not yet been implemented");
    break;

  default:
    break;
  }

  CLog::Log(LOGERROR, "GL: Falling back to bilinear due to failure to init scaler");
  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }
  m_fbo.fbo.Cleanup();

  m_pVideoFilterShader = new DefaultFilterShader();
  if (!m_pVideoFilterShader->CompileAndLink())
  {
    CLog::Log(LOGERROR, "CLinuxRendererGL::UpdateVideoFilter: Error compiling and linking default "
                        "video filter shader");
  }

  SetTextureFilter(GL_LINEAR);
  m_renderQuality = RQ_SINGLEPASS;
}

void CLinuxRendererGL::LoadShaders(int field)
{
  m_reloadShaders = false;

  if (!LoadShadersHook())
  {
    int requestedMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
    CLog::Log(LOGDEBUG, "GL: Requested render method: {}", requestedMethod);

    if (m_pYUVShader)
    {
      delete m_pYUVShader;
      m_pYUVShader = NULL;
    }

    // create regular progressive scan shader
    // if single pass, create GLSLOutput helper and pass it to YUV2RGB shader
    EShaderFormat shaderFormat = GetShaderFormat();
    std::shared_ptr<GLSLOutput> out;
    m_toneMapMethod = m_videoSettings.m_ToneMapMethod;
    if (m_renderQuality == RQ_SINGLEPASS)
    {
      out = std::make_shared<GLSLOutput>(GLSLOutput(4, m_useDithering, m_ditherDepth,
                                                    m_cmsOn ? m_fullRange : false,
                                                    m_cmsOn ? m_tCLUTTex : 0,
                                                    m_CLUTsize));

      if (m_scalingMethod == VS_SCALINGMETHOD_LANCZOS3_FAST || m_scalingMethod == VS_SCALINGMETHOD_SPLINE36_FAST)
      {
        m_pYUVShader = new YUV2RGBFilterShader4(
            m_textureTarget == GL_TEXTURE_RECTANGLE, shaderFormat, m_nonLinStretch,
            m_passthroughHDR ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709, m_srcPrimaries,
            m_toneMap, m_toneMapMethod, m_scalingMethod, out);
        if (!m_cmsOn)
          m_pYUVShader->SetConvertFullColorRange(m_fullRange);

        CLog::Log(LOGINFO, "GL: Selecting YUV 2 RGB shader with filter");

        if (m_pYUVShader && m_pYUVShader->CompileAndLink())
        {
          m_renderMethod = RENDER_GLSL;
          UpdateVideoFilter();
        }
        else
        {
          CLog::Log(LOGERROR, "GL: Error enabling YUV2RGB GLSL shader");
          delete m_pYUVShader;
          m_pYUVShader = nullptr;
        }
      }
    }

    if (!m_pYUVShader)
    {
      m_pYUVShader = new YUV2RGBProgressiveShader(
          m_textureTarget == GL_TEXTURE_RECTANGLE, shaderFormat,
          m_nonLinStretch && m_renderQuality == RQ_SINGLEPASS,
          m_passthroughHDR ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709, m_srcPrimaries,
          m_toneMap, m_toneMapMethod, out,
          m_intermediateGammaCorrection && m_renderQuality == RQ_MULTIPASS);

      if (!m_cmsOn)
        m_pYUVShader->SetConvertFullColorRange(m_fullRange);

      CLog::Log(LOGINFO, "GL: Selecting YUV 2 RGB shader");

      if (m_pYUVShader && m_pYUVShader->CompileAndLink())
      {
        m_renderMethod = RENDER_GLSL;
        UpdateVideoFilter();
      }
      else
      {
        CLog::Log(LOGERROR, "GL: Error enabling YUV2RGB GLSL shader");
      }
    }
  }

  if (m_pboSupported)
  {
    CLog::Log(LOGINFO, "GL: Using GL_ARB_pixel_buffer_object");
    m_pboUsed = true;
  }
  else
    m_pboUsed = false;
}

void CLinuxRendererGL::UnInit()
{
  CLog::Log(LOGDEBUG, "LinuxRendererGL: Cleaning up GL resources");
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  glFinish();
#ifdef HAVE_LIBPLACEBO
  RetireOutputPreparationRenderTargetLifetime();
#endif

  // YUV textures
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    ReleaseBuffer(i);
    DeleteTexture(i);
  }

  DeleteCLUT();

  if (m_bConfigured)
  {
    KODI::VIDEO::VideoOutputColorState neutralOutput;
    neutralOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
    neutralOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
    const auto neutralStatus = SubmitColorOutputSignal(neutralOutput);
    if (neutralStatus != KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED)
    {
      CLog::Log(LOGWARNING,
                "LinuxRendererGL::UnInit: failed to clear output through explicit SDR state");
      m_passthroughHDR = false;
      m_hdrFboActive = false;
      CServiceBroker::GetWinSystem()->SetGuiCompositing(false);
    }

    // CVideoPlayer publishes the non-presentation canonical SDR successor
    // after renderer ownership has reconciled. Wayland's existing
    // coordinator-owned SDR transition then performs the single native unset;
    // do not retain a competing direct SetHDR(nullptr) writer here.
    CServiceBroker::GetWinSystem()->SetVideoOutput(nullptr);
  }

  // cleanup framebuffer object if it was in use
  m_fbo.fbo.Cleanup();
#ifdef HAVE_LIBPLACEBO
  m_plQualifiedGpu = nullptr;
  m_plQualifiedRenderer = nullptr;
  m_plPeakDetectionEnabled.reset();
  m_plPeakDetectionSource.reset();
  m_plPeakDetectionSettingsGeneration = 0;
#endif
  m_bValidated = false;
  m_bConfigured = false;
}

bool CLinuxRendererGL::IsGuiLayer()
{
  return !m_hdrFboActive;
}

bool CLinuxRendererGL::Render(unsigned int flags, int renderBuffer)
{
#ifdef HAVE_LIBPLACEBO
  m_sourceTextureReadThisRender[renderBuffer] = false;
#endif

  // obtain current field, if interlaced
  if( flags & RENDER_FLAG_TOP)
    m_currentField = FIELD_TOP;

  else if (flags & RENDER_FLAG_BOT)
    m_currentField = FIELD_BOT;

  else
    m_currentField = FIELD_FULL;

  // call texture load function
  if (!UploadTexture(renderBuffer))
  {
    return false;
  }

  if (RenderHook(renderBuffer))
    ;
  else if (m_renderMethod & RENDER_GLSL)
  {
    UpdateVideoFilter();
    switch (m_renderQuality)
    {
      case RQ_LOW:
      case RQ_SINGLEPASS:
        RenderSinglePass(renderBuffer, m_currentField);
        VerifyGLState();
        break;

      case RQ_MULTIPASS:
        RenderToFBO(renderBuffer, m_currentField);
        RenderFromFBO();
        VerifyGLState();
        break;
    }
  }
  else
  {
    return false;
  }

  AfterRenderHook(renderBuffer, m_buffers[renderBuffer].generation);
  return true;
}

void CLinuxRendererGL::RenderSinglePass(int index, int field)
{
#ifdef HAVE_LIBPLACEBO
  CPictureBuffer& buf = m_buffers[index];
  CYuvPlane(&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  if (ShouldExecuteQualifiedColorRequest(buf) && field == FIELD_FULL)
  {
    const auto request = *buf.colorRequest;
    LogColorRequest(buf);
    const RenderFrameHandle slotHandle{index, buf.generation};
    if (!CanExecuteRetainedQualifiedRequest(request, slotHandle, buf.identity,
                                            GetRendererExecutionGeneration()))
    {
      using namespace KODI::VIDEO::RENDERER;
      ColorExecutionReason reason = ColorExecutionReason::REQUEST_NOT_CURRENT;
      auto status = KODI::VIDEO::VideoColorRenderStatus::STALE_PRESENTATION;
      if (request.scanMode != KODI::VIDEO::SourceScanMode::PROGRESSIVE)
      {
        reason = ColorExecutionReason::NON_PROGRESSIVE;
        status = KODI::VIDEO::VideoColorRenderStatus::INVALID_REQUEST;
      }
      else if (!request.source.IsStructurallyValid())
      {
        reason = ColorExecutionReason::INVALID_SOURCE_STATE;
        status = KODI::VIDEO::VideoColorRenderStatus::INVALID_REQUEST;
      }
      else if (!KODI::VIDEO::IsVideoColorProcessingStateValid(request.processing))
      {
        reason = ColorExecutionReason::INVALID_PROCESSING_STATE;
        status = KODI::VIDEO::VideoColorRenderStatus::INVALID_REQUEST;
      }
      else if (!KODI::VIDEO::IsVideoColorOutputStateValid(request.desiredOutput))
      {
        reason = ColorExecutionReason::INVALID_OUTPUT_STATE;
        status = KODI::VIDEO::VideoColorRenderStatus::INVALID_REQUEST;
      }
      buf.colorRenderResult = KODI::VIDEO::MakeVideoColorRenderResult(request, status);
      LogColorExecution(buf, buf.colorRenderResult->status, reason,
                        ColorExecutionStage::REQUEST_VALIDATION);
      return;
    }

    buf.colorRenderResult = ExecuteColorRenderRequest(index, buf, planes);
    LogColorExecution(buf, buf.colorRenderResult->status,
                      buf.colorRenderResult->status == KODI::VIDEO::VideoColorRenderStatus::SUCCESS
                          ? KODI::VIDEO::RENDERER::ColorExecutionReason::NONE
                          : m_lastColorExecutionReason,
                      buf.colorRenderResult->status == KODI::VIDEO::VideoColorRenderStatus::SUCCESS
                          ? KODI::VIDEO::RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER
                          : m_lastColorExecutionStage);
    if (buf.colorRenderResult->status != KODI::VIDEO::VideoColorRenderStatus::SUCCESS &&
        buf.colorRenderResult->status != KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED &&
        request.processing.fallback.mode == KODI::VIDEO::VideoColorFallbackMode::LEGACY_DIRECT &&
        KODI::VIDEO::IsVideoColorFallbackAllowed(request, buf.colorRenderResult->status))
    {
      if (m_preparingQualifiedOutputTarget)
      {
        RetireOutputPreparationRenderTargetLifetime();
        return;
      }
      RenderSinglePassLegacy(index, field);
      buf.colorRenderResult = KODI::VIDEO::MakeVideoColorRenderResult(
          request, KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED);
      if (KODI::VIDEO::RENDERER::RecordColorFallbackDiagnostic(buf.colorDiagnostics, request, true,
                                                               true))
        CLog::Log(LOGDEBUG,
                  "COLOR-FALLBACK originalStatus={} reason={} mode={} trigger={} authorised=yes "
                  "attempted=yes succeeded=yes identity={}:{}:{} handle={} generations={}/{}/{}",
                  KODI::VIDEO::RENDERER::ToString(m_lastColorRenderFailure),
                  KODI::VIDEO::RENDERER::ToString(m_lastColorExecutionReason),
                  static_cast<int>(request.processing.fallback.mode),
                  static_cast<unsigned int>(request.processing.fallback.allowedTriggers),
                  request.identity.epoch, request.identity.sequence,
                  request.identity.timelineGeneration, request.handle.ToString(),
                  request.rendererGeneration, request.displayGeneration,
                  request.settingsGeneration);
      LogColorExecution(buf, buf.colorRenderResult->status,
                        KODI::VIDEO::RENDERER::ColorExecutionReason::NONE,
                        KODI::VIDEO::RENDERER::ColorExecutionStage::FALLBACK_EXECUTION);
      ReportRenderMethodChanged(RENDER_METHOD_GLSL);
      return;
    }
    if (buf.colorRenderResult->status == KODI::VIDEO::VideoColorRenderStatus::SUCCESS ||
        buf.colorRenderResult->status == KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED)
    {
      if (m_plTargetTex[index] && m_plTargetValid[index])
      {
        LogColorComposite(buf, KODI::VIDEO::RENDERER::ColorCompositeStage::TARGET_SELECTED);
        if (!m_preparingQualifiedOutputTarget && !RenderLibplaceboTarget(index))
          LogColorExecution(buf, KODI::VIDEO::VideoColorRenderStatus::RENDER_FAILURE,
                            KODI::VIDEO::RENDERER::ColorExecutionReason::FINAL_TARGET_DRAW_FAILED,
                            KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_DRAW);
        ReportRenderMethodChanged(RENDER_METHOD_LIBPLACEBO);
      }
      else
      {
        LogColorExecution(buf, KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE,
                          KODI::VIDEO::RENDERER::ColorExecutionReason::TARGET_NOT_VALID,
                          KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_SELECTION);
        ReportRenderMethodChanged(RENDER_METHOD_GLSL);
      }
    }
    return;
  }

  if (ShouldRenderWithLibplacebo(buf))
  {

    if (m_plTargetValid[index] && m_plTargetTex[index] &&
        m_plTargetGeneration[index] == buf.generation)
    {
      if (!m_preparingQualifiedOutputTarget)
        RenderLibplaceboTarget(index);
      ReportRenderMethodChanged(RENDER_METHOD_LIBPLACEBO);
      return;
    }

    if (RenderWithLibplacebo(index, buf, planes) && m_plTargetTex[index])
    {
      m_plTargetGeneration[index] = buf.generation;
      m_plTargetValid[index] = true;
      m_sourceTextureReadThisRender[index] = true;
      if (!m_preparingQualifiedOutputTarget)
        RenderLibplaceboTarget(index);
      ReportRenderMethodChanged(RENDER_METHOD_LIBPLACEBO);
      return;
    }

    m_plTargetGeneration[index] = 0;
    m_plTargetValid[index] = false;
  }
#endif

#ifdef HAVE_LIBPLACEBO
  m_sourceTextureReadThisRender[index] = true;
#endif

  RenderSinglePassLegacy(index, field);
  ReportRenderMethodChanged(RENDER_METHOD_GLSL);
}

#ifdef HAVE_LIBPLACEBO
bool CLinuxRendererGL::ShouldExecuteQualifiedColorRequest(const CPictureBuffer& buf) const
{
  const bool executionAuthorized =
      buf.colorRequest &&
      ((buf.colorRequest->execution == KODI::VIDEO::ColorExecutionDisposition::QUALIFIED &&
        buf.colorRequest->disposition == KODI::VIDEO::PolicyDisposition::SUPPORTED &&
        buf.colorRequest->safeFallbackExecution == KODI::VIDEO::SafeFallbackExecution::NONE) ||
       (buf.colorRequest->execution == KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK &&
        buf.colorRequest->disposition == KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK &&
        buf.colorRequest->safeFallbackExecution ==
            KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING));
  return executionAuthorized &&
         buf.colorRequest->scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE &&
         m_currentField == FIELD_FULL;
}
#endif

void CLinuxRendererGL::RenderSinglePassLegacy(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(field);
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  m_pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  m_pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  m_pYUVShader->SetWidth(planes[0].texwidth);
  m_pYUVShader->SetHeight(planes[0].texheight);
  m_pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  m_pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                   buf.hasLightMetadata, buf.lightMetadata);
  m_pYUVShader->SetToneMapParam(m_toneMapMethod, m_videoSettings.m_ToneMapParam);
  m_pYUVShader->SetDoviMaxPqY(buf.doviMaxPqY);

 //disable non-linear stretch when a dvd menu is shown, parts of the menu are rendered through the overlay renderer
  //having non-linear stretch on breaks the alignment
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsInMenu())
    m_pYUVShader->SetNonLinStretch(1.0);
  else
    m_pYUVShader->SetNonLinStretch(pow(CDisplaySettings::GetInstance().GetPixelRatio(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoNonLinStretchRatio));

  if (field == FIELD_TOP)
    m_pYUVShader->SetField(1);
  else if(field == FIELD_BOT)
    m_pYUVShader->SetField(0);

  m_pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  m_pYUVShader->Enable();

  GLubyte idx[4] = {0, 1, 3, 2};  //determines order of the vertices
  GLuint vertexVBO;
  GLuint indexVBO;

  struct PackedVertex
  {
    float x, y, z;
    float u1, v1;
    float u2, v2;
    float u3, v3;
  }vertex[4];

  GLint vertLoc = m_pYUVShader->GetVertexLoc();
  GLint Yloc = m_pYUVShader->GetYcoordLoc();
  GLint Uloc = m_pYUVShader->GetUcoordLoc();
  GLint Vloc = m_pYUVShader->GetVcoordLoc();

  // Setup vertex position values
  for(int i = 0; i < 4; i++)
  {
    vertex[i].x = m_rotatedDestCoords[i].x;
    vertex[i].y = m_rotatedDestCoords[i].y;
    vertex[i].z = 0.0f;// set z to 0
  }

  // bottom left
  vertex[0].u1 = planes[0].rect.x1;
  vertex[0].v1 = planes[0].rect.y1;
  vertex[0].u2 = planes[1].rect.x1;
  vertex[0].v2 = planes[1].rect.y1;
  vertex[0].u3 = planes[2].rect.x1;
  vertex[0].v3 = planes[2].rect.y1;

  // bottom right
  vertex[1].u1 = planes[0].rect.x2;
  vertex[1].v1 = planes[0].rect.y1;
  vertex[1].u2 = planes[1].rect.x2;
  vertex[1].v2 = planes[1].rect.y1;
  vertex[1].u3 = planes[2].rect.x2;
  vertex[1].v3 = planes[2].rect.y1;

  // top right
  vertex[2].u1 = planes[0].rect.x2;
  vertex[2].v1 = planes[0].rect.y2;
  vertex[2].u2 = planes[1].rect.x2;
  vertex[2].v2 = planes[1].rect.y2;
  vertex[2].u3 = planes[2].rect.x2;
  vertex[2].v3 = planes[2].rect.y2;

  // top left
  vertex[3].u1 = planes[0].rect.x1;
  vertex[3].v1 = planes[0].rect.y2;
  vertex[3].u2 = planes[1].rect.x1;
  vertex[3].v2 = planes[1].rect.y2;
  vertex[3].u3 = planes[2].rect.x1;
  vertex[3].v3 = planes[2].rect.y2;

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(PackedVertex)*4, &vertex[0], GL_STATIC_DRAW);

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, x)));
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u1)));
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u2)));
  if (Vloc != -1)
    glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                          reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u3)));

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  if (Vloc != -1)
    glEnableVertexAttribArray(Vloc);

  glGenBuffers(1, &indexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLubyte)*4, idx, GL_STATIC_DRAW);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  if (Vloc != -1)
    glDisableVertexAttribArray(Vloc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &indexVBO);

  m_pYUVShader->Disable();
  VerifyGLState();
}

void CLinuxRendererGL::RenderToFBO(int index, int field, bool weave /*= false*/)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(m_currentField);
  }

  //! @todo Believed dead: every FBO invalidation clears m_bValidated, and
  //! ValidateRenderTarget resets the filter cache so UpdateVideoFilter
  //! recreates the FBO before any multipass render. Kept as a failsafe
  //! against unenumerated invalidation paths.
  if (!m_fbo.fbo.IsValid())
  {
    CLog::Log(LOGWARNING, "GL: multipass FBO invalid at render time, recreating");

    if (!m_fbo.fbo.Initialize())
    {
      CLog::Log(LOGERROR, "GL: Error initializing FBO");
      return;
    }

    // Recreate with the format/type UpdateVideoFilter settled on, so the
    // intermediate FBO keeps the bit depth configured by hqscalerprecision.
    if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                          m_intermediateFormat, m_intermediateType, GL_NEAREST))
    {
      CLog::Log(LOGERROR, "GL: Error creating texture and binding to FBO");
      return;
    }
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);
  VerifyGLState();

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);
  VerifyGLState();

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);
  VerifyGLState();

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  // make sure the yuv shader is loaded and ready to go
  if (!m_pYUVShader || (!m_pYUVShader->OK()))
  {
    CLog::Log(LOGERROR, "GL: YUV shader not active, cannot do multipass render");
    return;
  }

  m_fbo.fbo.BeginRender();
  VerifyGLState();

  m_pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  m_pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  m_pYUVShader->SetWidth(planes[0].texwidth);
  m_pYUVShader->SetHeight(planes[0].texheight);
  m_pYUVShader->SetNonLinStretch(1.0);
  m_pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  m_pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                   buf.hasLightMetadata, buf.lightMetadata);
  m_pYUVShader->SetToneMapParam(m_toneMapMethod, m_videoSettings.m_ToneMapParam);
  m_pYUVShader->SetDoviMaxPqY(buf.doviMaxPqY);

  if (field == FIELD_TOP)
    m_pYUVShader->SetField(1);
  else if (field == FIELD_BOT)
    m_pYUVShader->SetField(0);

  VerifyGLState();

  glMatrixModview.Push();
  glMatrixModview->LoadIdentity();
  glMatrixModview.Load();

  glMatrixProject.Push();
  glMatrixProject->LoadIdentity();
  glMatrixProject->Ortho2D(0, m_sourceWidth, 0, m_sourceHeight);
  glMatrixProject.Load();

  CRect viewport;
  m_renderSystem->GetViewPort(viewport);
  glViewport(0, 0, m_sourceWidth, m_sourceHeight);
  glScissor (0, 0, m_sourceWidth, m_sourceHeight);

  m_pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  if (!m_pYUVShader->Enable())
  {
    CLog::Log(LOGERROR, "GL: Error enabling YUV shader");
  }

  m_fbo.width = planes[0].rect.x2 - planes[0].rect.x1;
  m_fbo.height = planes[0].rect.y2 - planes[0].rect.y1;

  if (m_textureTarget == GL_TEXTURE_2D)
  {
    m_fbo.width  *= planes[0].texwidth;
    m_fbo.height *= planes[0].texheight;
  }
  m_fbo.width  *= planes[0].pixpertex_x;
  m_fbo.height *= planes[0].pixpertex_y;
  if (weave)
    m_fbo.height *= 2;

  // 1st Pass to video frame size
  GLubyte idx[4] = {0, 1, 3, 2};  //determines order of the vertices
  GLuint vertexVBO;
  GLuint indexVBO;
  struct PackedVertex
  {
    float x, y, z;
    float u1, v1;
    float u2, v2;
    float u3, v3;
  } vertex[4];

  GLint vertLoc = m_pYUVShader->GetVertexLoc();
  GLint Yloc = m_pYUVShader->GetYcoordLoc();
  GLint Uloc = m_pYUVShader->GetUcoordLoc();
  GLint Vloc = m_pYUVShader->GetVcoordLoc();

  // top left
  vertex[0].x = 0.0f;
  vertex[0].y = 0.0f;
  vertex[0].z = 0.0f;
  vertex[0].u1 = planes[0].rect.x1;
  vertex[0].v1 = planes[0].rect.y1;
  vertex[0].u2 = planes[1].rect.x1;
  vertex[0].v2 = planes[1].rect.y1;
  vertex[0].u3 = planes[2].rect.x1;
  vertex[0].v3 = planes[2].rect.y1;

  // top right
  vertex[1].x = m_fbo.width;
  vertex[1].y = 0.0f;
  vertex[1].z = 0.0f;
  vertex[1].u1 = planes[0].rect.x2;
  vertex[1].v1 = planes[0].rect.y1;
  vertex[1].u2 = planes[1].rect.x2;
  vertex[1].v2 = planes[1].rect.y1;
  vertex[1].u3 = planes[2].rect.x2;
  vertex[1].v3 = planes[2].rect.y1;

  // bottom right
  vertex[2].x = m_fbo.width;
  vertex[2].y = m_fbo.height;
  vertex[2].z = 0.0f;
  vertex[2].u1 = planes[0].rect.x2;
  vertex[2].v1 = planes[0].rect.y2;
  vertex[2].u2 = planes[1].rect.x2;
  vertex[2].v2 = planes[1].rect.y2;
  vertex[2].u3 = planes[2].rect.x2;
  vertex[2].v3 = planes[2].rect.y2;

  // bottom left
  vertex[3].x = 0.0f;
  vertex[3].y = m_fbo.height;
  vertex[3].z = 0.0f;
  vertex[3].u1 = planes[0].rect.x1;
  vertex[3].v1 = planes[0].rect.y2;
  vertex[3].u2 = planes[1].rect.x1;
  vertex[3].v2 = planes[1].rect.y2;
  vertex[3].u3 = planes[2].rect.x1;
  vertex[3].v3 = planes[2].rect.y2;

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(PackedVertex)*4, &vertex[0], GL_STATIC_DRAW);

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, x)));
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u1)));
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u2)));
  if (Vloc != -1)
    glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                          reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u3)));

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  if (Vloc != -1)
    glEnableVertexAttribArray(Vloc);

  glGenBuffers(1, &indexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLubyte)*4, idx, GL_STATIC_DRAW);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  if (Vloc != -1)
    glDisableVertexAttribArray(Vloc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &indexVBO);

  m_pYUVShader->Disable();

  glMatrixModview.PopLoad();
  glMatrixProject.PopLoad();

  m_renderSystem->SetViewPort(viewport);

  m_fbo.fbo.EndRender();

  VerifyGLState();
}

void CLinuxRendererGL::RenderFromFBO()
{
  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  // Use regular normalized texture coordinates
  // 2nd Pass to screen size with optional video filter

  if (!m_pVideoFilterShader)
  {
    CLog::Log(LOGERROR, "CLinuxRendererGL::RenderFromFBO - no videofilter shader");
    return;
  }

  GLint filter;
  if (!m_pVideoFilterShader->GetTextureFilter(filter))
    filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;

  m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);

  m_pVideoFilterShader->SetSourceTexture(0);
  m_pVideoFilterShader->SetWidth(m_sourceWidth);
  m_pVideoFilterShader->SetHeight(m_sourceHeight);

  //disable non-linear stretch when a dvd menu is shown, parts of the menu are rendered through the overlay renderer
  //having non-linear stretch on breaks the alignment
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsInMenu())
    m_pVideoFilterShader->SetNonLinStretch(1.0);
  else
    m_pVideoFilterShader->SetNonLinStretch(pow(CDisplaySettings::GetInstance().GetPixelRatio(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoNonLinStretchRatio));

  m_pVideoFilterShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  m_pVideoFilterShader->Enable();

  VerifyGLState();

  float imgwidth = m_fbo.width / m_sourceWidth;
  float imgheight = m_fbo.height / m_sourceHeight;

  GLubyte idx[4] = {0, 1, 3, 2};  //determines order of the vertices
  GLuint vertexVBO;
  GLuint indexVBO;
  struct PackedVertex
  {
    float x, y, z;
    float u1, v1;
  } vertex[4];

  GLint vertLoc = m_pVideoFilterShader->GetVertexLoc();
  GLint loc = m_pVideoFilterShader->GetCoordLoc();

  // Setup vertex position values
  // top left
  vertex[0].x = m_rotatedDestCoords[0].x;
  vertex[0].y = m_rotatedDestCoords[0].y;
  vertex[0].z = 0.0f;
  vertex[0].u1 = 0.0;
  vertex[0].v1 = 0.0;

  // top right
  vertex[1].x = m_rotatedDestCoords[1].x;
  vertex[1].y = m_rotatedDestCoords[1].y;
  vertex[1].z = 0.0f;
  vertex[1].u1 = imgwidth;
  vertex[1].v1 = 0.0f;

  // bottom right
  vertex[2].x = m_rotatedDestCoords[2].x;
  vertex[2].y = m_rotatedDestCoords[2].y;
  vertex[2].z = 0.0f;
  vertex[2].u1 = imgwidth;
  vertex[2].v1 = imgheight;

  // bottom left
  vertex[3].x = m_rotatedDestCoords[3].x;
  vertex[3].y = m_rotatedDestCoords[3].y;
  vertex[3].z = 0.0f;
  vertex[3].u1 = 0.0f;
  vertex[3].v1 = imgheight;

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(PackedVertex)*4, &vertex[0], GL_STATIC_DRAW);

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, x)));
  glVertexAttribPointer(loc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u1)));

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(loc);

  glGenBuffers(1, &indexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLubyte)*4, idx, GL_STATIC_DRAW);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  VerifyGLState();

  glDisableVertexAttribArray(loc);
  glDisableVertexAttribArray(vertLoc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &indexVBO);

  m_pVideoFilterShader->Disable();

  VerifyGLState();

  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();
}

#ifdef HAVE_LIBPLACEBO
bool CLinuxRendererGL::RenderLibplaceboTarget(int index)
{
  static bool loggedTargetDrawError = false;

  if (!m_plTargetTex[index] || !m_pVideoFilterShader)
  {
    if (!loggedTargetDrawError)
    {
      CLog::Log(LOGERROR,
                "LIBPLACEBO: RenderLibplaceboTarget missing index={} targetTex={} shader={}",
                index, m_plTargetTex[index], m_pVideoFilterShader != nullptr);
      loggedTargetDrawError = true;
    }
    if (m_buffers[index].colorRequest)
      LogColorExecution(m_buffers[index], KODI::VIDEO::VideoColorRenderStatus::RENDER_FAILURE,
                        KODI::VIDEO::RENDERER::ColorExecutionReason::FINAL_TARGET_DRAW_SKIPPED,
                        KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_SELECTION);
    return false;
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_plTargetTex[index]);
  if (m_buffers[index].colorRequest)
    LogColorComposite(m_buffers[index], KODI::VIDEO::RENDERER::ColorCompositeStage::TARGET_BOUND);

  GLint filter = GL_LINEAR;

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);

  m_pVideoFilterShader->SetSourceTexture(0);
  m_pVideoFilterShader->SetWidth(m_plTargetWidth[index]);
  m_pVideoFilterShader->SetHeight(m_plTargetHeight[index]);
  m_pVideoFilterShader->SetNonLinStretch(1.0);
  m_pVideoFilterShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());

  while (glGetError() != GL_NO_ERROR)
  {
  }

  const bool shaderEnabled = m_pVideoFilterShader->Enable();

  if (!shaderEnabled)
  {
    if (!loggedTargetDrawError)
    {
      CLog::Log(LOGERROR, "LIBPLACEBO: RenderLibplaceboTarget shader enable FAILED");
      loggedTargetDrawError = true;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    if (m_buffers[index].colorRequest)
      LogColorExecution(m_buffers[index], KODI::VIDEO::VideoColorRenderStatus::RENDER_FAILURE,
                        KODI::VIDEO::RENDERER::ColorExecutionReason::FINAL_TARGET_DRAW_FAILED,
                        KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_BIND);
    return false;
  }

  GLubyte idx[4] = {0, 1, 3, 2};

  GLuint vertexVBO;
  GLuint indexVBO;

  struct PackedVertex
  {
    float x, y, z;
    float u1, v1;
  } vertex[4];

  GLint vertLoc = m_pVideoFilterShader->GetVertexLoc();
  GLint loc = m_pVideoFilterShader->GetCoordLoc();

  // Top left
  vertex[0] = { m_rotatedDestCoords[0].x, m_rotatedDestCoords[0].y, 0.0f, 0.0f, 0.0f };

  // Top right
  vertex[1] = { m_rotatedDestCoords[1].x, m_rotatedDestCoords[1].y, 0.0f, 1.0f, 0.0f };

  // Bottom right
  vertex[2] = { m_rotatedDestCoords[2].x, m_rotatedDestCoords[2].y, 0.0f, 1.0f, 1.0f };

  // Bottom left
  vertex[3] = { m_rotatedDestCoords[3].x, m_rotatedDestCoords[3].y, 0.0f, 0.0f, 1.0f };

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(vertex), vertex, GL_STATIC_DRAW);

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, GL_FALSE,
                        sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, x)));

  glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE,
                        sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u1)));

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(loc);

  glGenBuffers(1, &indexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  if (m_buffers[index].colorRequest)
    LogColorComposite(m_buffers[index],
                      KODI::VIDEO::RENDERER::ColorCompositeStage::QUAD_DRAW_EXECUTED);

  const GLenum drawError = glGetError();

  if (drawError != GL_NO_ERROR && !loggedTargetDrawError)
  {
    CLog::Log(LOGERROR, "LIBPLACEBO: RenderLibplaceboTarget draw GL error={:#x}", drawError);
    loggedTargetDrawError = true;
  }

  glDisableVertexAttribArray(loc);
  glDisableVertexAttribArray(vertLoc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &indexVBO);

  m_pVideoFilterShader->Disable();

  glBindTexture(GL_TEXTURE_2D, 0);
  if (drawError == GL_NO_ERROR && m_buffers[index].colorRequest)
    LogColorComposite(m_buffers[index],
                      KODI::VIDEO::RENDERER::ColorCompositeStage::TARGET_DRAW_SUCCEEDED);
  return drawError == GL_NO_ERROR;
}
#endif

void CLinuxRendererGL::RenderProgressiveWeave(int index, int field)
{
  bool scale = (int)m_sourceHeight != m_destRect.Height() ||
               (int)m_sourceWidth != m_destRect.Width();

  if (m_fbo.fbo.IsSupported() && (scale || m_renderQuality == RQ_MULTIPASS))
  {
    glEnable(GL_POLYGON_STIPPLE);
    glPolygonStipple(stipple_weave);
    RenderToFBO(index, FIELD_TOP, true);
    glPolygonStipple(stipple_weave+4);
    RenderToFBO(index, FIELD_BOT, true);
    glDisable(GL_POLYGON_STIPPLE);
    RenderFromFBO();
  }
  else
  {
    glEnable(GL_POLYGON_STIPPLE);
    glPolygonStipple(stipple_weave);
    RenderSinglePass(index, FIELD_TOP);
    glPolygonStipple(stipple_weave+4);
    RenderSinglePass(index, FIELD_BOT);
    glDisable(GL_POLYGON_STIPPLE);
  }
}

void CLinuxRendererGL::RenderRGB(int index, int field)
{
  CYuvPlane &plane = m_buffers[index].fields[FIELD_FULL][0];

  glActiveTexture(GL_TEXTURE0);

  glBindTexture(m_textureTarget, plane.id);

  // make sure we know the correct texture size
  GetPlaneTextureSize(plane);

  if (!m_pVideoFilterShader)
  {
    CLog::Log(LOGERROR, "CLinuxRendererGL::RenderRGB - no videofilter shader");
    return;
  }

  GLint filter;
  if (!m_pVideoFilterShader->GetTextureFilter(filter))
    filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;

  glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, filter);
  m_pVideoFilterShader->SetSourceTexture(0);
  m_pVideoFilterShader->SetWidth(m_sourceWidth);
  m_pVideoFilterShader->SetHeight(m_sourceHeight);

  //disable non-linear stretch when a dvd menu is shown, parts of the menu are rendered through the overlay renderer
  //having non-linear stretch on breaks the alignment
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsInMenu())
    m_pVideoFilterShader->SetNonLinStretch(1.0);
  else
    m_pVideoFilterShader->SetNonLinStretch(pow(CDisplaySettings::GetInstance().GetPixelRatio(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoNonLinStretchRatio));

  m_pVideoFilterShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  m_pVideoFilterShader->Enable();

  GLubyte idx[4] = {0, 1, 3, 2};  //determines order of the vertices
  GLuint vertexVBO;
  GLuint indexVBO;
  struct PackedVertex
  {
    float x, y, z;
    float u1, v1;
  } vertex[4];

  GLint vertLoc = m_pVideoFilterShader->GetVertexLoc();
  GLint loc = m_pVideoFilterShader->GetCoordLoc();

  // Setup vertex position values
  // top left
  vertex[0].x = m_rotatedDestCoords[0].x;
  vertex[0].y = m_rotatedDestCoords[0].y;
  vertex[0].z = 0.0f;
  vertex[0].u1 = plane.rect.x1;
  vertex[0].v1 = plane.rect.y1;

  // top right
  vertex[1].x = m_rotatedDestCoords[1].x;
  vertex[1].y = m_rotatedDestCoords[1].y;
  vertex[1].z = 0.0f;
  vertex[1].u1 = plane.rect.x2;
  vertex[1].v1 = plane.rect.y1;

  // bottom right
  vertex[2].x = m_rotatedDestCoords[2].x;
  vertex[2].y = m_rotatedDestCoords[2].y;
  vertex[2].z = 0.0f;
  vertex[2].u1 = plane.rect.x2;
  vertex[2].v1 = plane.rect.y2;

  // bottom left
  vertex[3].x = m_rotatedDestCoords[3].x;
  vertex[3].y = m_rotatedDestCoords[3].y;
  vertex[3].z = 0.0f;
  vertex[3].u1 = plane.rect.x1;
  vertex[3].v1 = plane.rect.y2;

  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(PackedVertex)*4, &vertex[0], GL_STATIC_DRAW);

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, x)));
  glVertexAttribPointer(loc, 2, GL_FLOAT, 0, sizeof(PackedVertex),
                        reinterpret_cast<const GLvoid*>(offsetof(PackedVertex, u1)));

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(loc);

  glGenBuffers(1, &indexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexVBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLubyte)*4, idx, GL_STATIC_DRAW);

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);

  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &indexVBO);

  VerifyGLState();

  m_pVideoFilterShader->Disable();

  glBindTexture(m_textureTarget, 0);
}

bool CLinuxRendererGL::RenderCapture(
    const RenderFrameHandle& handle,
    CRenderCapture* capture)
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) ||
      !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing invalid capture handle={}",
               handle.ToString());
    return false;
  }

  if (m_buffers[handle.index].generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale capture handle={} currentGeneration={}",
               handle.ToString(),
               m_buffers[handle.index].generation);
    return false;
  }

  return RenderCapture(handle.index, capture);
}

bool CLinuxRendererGL::RenderCapture(int index, CRenderCapture* capture)
{
  if (!m_bValidated)
    return false;

  // save current video rect
  CRect saveSize = m_destRect;

  saveRotatedCoords();//backup current m_rotatedDestCoords

  // new video rect is capture size
  m_destRect.SetRect(0, 0, (float)capture->GetWidth(), (float)capture->GetHeight());
  MarkDirty();
  syncDestRectToRotatedPoints();//syncs the changed destRect to m_rotatedDestCoords

  //invert Y axis to get non-inverted image
  glDisable(GL_BLEND);
  glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

  glMatrixModview.Push();
  glMatrixModview->Translatef(0.0f, capture->GetHeight(), 0.0f);
  glMatrixModview->Scalef(1.0f, -1.0f, 1.0f);
  glMatrixModview.Load();

  capture->BeginRender();

  Render(RENDER_FLAG_NOOSD, index);
  // read pixels
  glReadPixels(0, CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight() - capture->GetHeight(), capture->GetWidth(), capture->GetHeight(),
               GL_BGRA, GL_UNSIGNED_BYTE, capture->GetRenderBuffer());

  capture->EndRender();

  // revert model view matrix
  glMatrixModview.PopLoad();

  // restore original video rect
  m_destRect = saveSize;
  restoreRotatedCoords();//restores the previous state of the rotated dest coords

  return true;
}

GLint CLinuxRendererGL::GetInternalFormat(GLint format, int bpp)
{
  unsigned int major, minor;
  m_renderSystem->GetRenderVersion(major, minor);
  if (bpp == 2)
  {
    if (format == GL_RED)
    {
      if (major > 2)
        return GL_R16;
      else
        return GL_LUMINANCE16;
    }
  }
  else
  {
    if (format == GL_RED)
    {
      if (major > 2)
        return GL_RED;
      else
        return GL_LUMINANCE;
    }
  }

  return format;
}

//-----------------------------------------------------------------------------
// Textures
//-----------------------------------------------------------------------------

bool CLinuxRendererGL::CreateTexture(int index)
{
  if (m_format == AV_PIX_FMT_NV12)
    return CreateNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 ||
           m_format == AV_PIX_FMT_UYVY422)
    return CreatePackedYUVTexture(index);
  else
    return CreatePlanarYUVTexture(index);
}

#ifdef HAVE_LIBPLACEBO
bool CLinuxRendererGL::BeginOutputPreparationRenderTargetLifetime(
    KODI::VIDEO::OutputEncoding encoding)
{
  const auto result = m_outputPreparationRenderTargetProducer.BeginPhysicalLifetime(
      m_plExecutionContextGeneration, encoding);
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED ||
      result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
  {
    return true;
  }

  CLog::Log(LOGERROR,
            "LIBPLACEBO: render-target producer begin failed status={} "
            "publicationGeneration={} executionContextGeneration={} encoding={}",
            static_cast<int>(result.status), result.publicationGeneration,
            m_plExecutionContextGeneration, static_cast<int>(encoding));
  return false;
}

bool CLinuxRendererGL::PublishOutputPreparationRenderTargetAvailable(
    KODI::VIDEO::OutputEncoding encoding,
    uint32_t allocationWidth,
    uint32_t allocationHeight)
{
  const auto result = m_outputPreparationRenderTargetProducer.PublishAvailable(
      m_plExecutionContextGeneration, encoding, KODI::VIDEO::OutputColorRange::FULL,
      allocationWidth, allocationHeight, KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT,
      KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED);
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED ||
      result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
  {
    return true;
  }

  CLog::Log(LOGERROR,
            "LIBPLACEBO: render-target producer commit failed status={} "
            "publicationGeneration={} executionContextGeneration={} encoding={} allocation={}x{}",
            static_cast<int>(result.status), result.publicationGeneration,
            m_plExecutionContextGeneration, static_cast<int>(encoding),
            allocationWidth, allocationHeight);
  return false;
}

void CLinuxRendererGL::RetireOutputPreparationRenderTargetLifetime()
{
  const auto result = m_outputPreparationRenderTargetProducer.RetirePhysicalLifetime();
  if (result.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
      result.status ==
          KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
  {
    CLog::Log(LOGERROR,
              "LIBPLACEBO: render-target producer retirement failed status={} "
              "publicationGeneration={}",
              static_cast<int>(result.status), result.publicationGeneration);
  }
}

void CLinuxRendererGL::DeleteLibplaceboTarget(int index)
{
  const bool hadPhysicalTarget =
      m_plTargetFbo[index] != 0 || m_plTargetTex[index] != 0;
  if (hadPhysicalTarget)
    RetireOutputPreparationRenderTargetLifetime();
  if (m_plTargetCacheKey[index])
    LogColorCache(m_buffers[index], KODI::VIDEO::RENDERER::ColorCacheEvent::INVALIDATE,
                  "target-delete");
  if (m_plTargetFbo[index])
  {
    glDeleteFramebuffers(1, &m_plTargetFbo[index]);
    m_plTargetFbo[index] = 0;
  }

  if (m_plTargetTex[index])
  {
    glDeleteTextures(1, &m_plTargetTex[index]);
    m_plTargetTex[index] = 0;
  }

  m_plTargetWidth[index] = 0;
  m_plTargetHeight[index] = 0;
  m_plTargetGeneration[index] = 0;
  m_plTargetValid[index] = false;
  m_plTargetSourceTex[index][0] = 0;
  m_plTargetSourceTex[index][1] = 0;
  m_plTargetSourceTex[index][2] = 0;
  m_plTargetSourcePlanes[index] = 0;
}
#endif

void CLinuxRendererGL::DeleteTexture(int index)
{
#ifdef HAVE_LIBPLACEBO
  DeleteLibplaceboTarget(index);
#endif

  CPictureBuffer& buf = m_buffers[index];
  buf.loaded = false;

  if (m_format == AV_PIX_FMT_NV12)
    DeleteNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 ||
           m_format == AV_PIX_FMT_UYVY422)
    DeletePackedYUVTexture(index);
  else
    DeletePlanarYUVTexture(index);
}

bool CLinuxRendererGL::UploadTexture(int index)
{
  if (!m_buffers[index].videoBuffer)
    return false;

  bool ret = true;

  if (!m_buffers[index].loaded)
  {
    YuvImage &dst = m_buffers[index].image;
    YuvImage src;
    m_buffers[index].videoBuffer->GetPlanes(src.plane);
    m_buffers[index].videoBuffer->GetStrides(src.stride);

    UnBindPbo(m_buffers[index]);

    if (m_format == AV_PIX_FMT_NV12)
    {
      CVideoBuffer::CopyNV12Picture(&dst, &src);
      BindPbo(m_buffers[index]);
      ret = UploadNV12Texture(index);
    }
    else if (m_format == AV_PIX_FMT_YUYV422 ||
             m_format == AV_PIX_FMT_UYVY422)
    {
      CVideoBuffer::CopyYUV422PackedPicture(&dst, &src);
      BindPbo(m_buffers[index]);
      ret = UploadPackedYUVTexture(index);
    }
    else
    {
      CVideoBuffer::CopyPicture(&dst, &src);
      BindPbo(m_buffers[index]);
      ret = UploadPlanarYUVTexture(index);
    }

    if (ret)
      m_buffers[index].loaded = true;
  }

  if (ret)
    CalculateTextureSourceRects(index, 3);

  return ret;
}

//********************************************************************************************************
// YUV texture creation, deletion, copying + clearing
//********************************************************************************************************

bool CLinuxRendererGL::CreatePlanarYUVTexture(int index)
{
  /* since we also want the field textures, pitch must be texture aligned */
  unsigned p;

  CPictureBuffer &buf = m_buffers[index];
  YuvImage &im = m_buffers[index].image;
  GLuint *pbo = m_buffers[index].pbo;

  DeletePlanarYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  // Chroma subsampling and bit depth derived from libavutil's pixdesc API,
  // avoiding a parallel per-pix_fmt switch. Works for any planar YUV pix_fmt
  // (4:2:0 / 4:2:2 / 4:4:4 at any supported bit depth).
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);

  im.cshift_x = desc ? desc->log2_chroma_w : 1;
  im.cshift_y = desc ? desc->log2_chroma_h : 1;
  buf.m_srcTextureBits = desc ? desc->comp[0].depth : 8;
  im.bpp = (buf.m_srcTextureBits > 8) ? 2 : 1;

  im.stride[0] = im.bpp * im.width;
  im.stride[1] = im.bpp * (im.width >> im.cshift_x);
  im.stride[2] = im.bpp * (im.width >> im.cshift_x);

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = im.stride[1] * (im.height >> im.cshift_y);
  im.planesize[2] = im.stride[2] * (im.height >> im.cshift_y);

  bool pboSetup = false;
  if (m_pboUsed)
  {
    pboSetup = true;
    glGenBuffers(3, pbo);

    for (int i = 0; i < 3; i++)
    {
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[i]);
      glBufferData(GL_PIXEL_UNPACK_BUFFER, im.planesize[i] + PBO_OFFSET, 0, GL_STREAM_DRAW);
      void* pboPtr = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
      if (pboPtr)
      {
        im.plane[i] = (uint8_t*) pboPtr + PBO_OFFSET;
        memset(im.plane[i], 0, im.planesize[i]);
      }
      else
      {
        CLog::Log(LOGWARNING,"GL: failed to set up pixel buffer object");
        pboSetup = false;
        break;
      }
    }

    if (!pboSetup)
    {
      for (int i = 0; i < 3; i++)
      {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[i]);
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      }
      glDeleteBuffers(3, pbo);
      memset(m_buffers[index].pbo, 0, sizeof(m_buffers[index].pbo));
    }

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }

  if (!pboSetup)
  {
    for (int i = 0; i < 3; i++)
      im.plane[i] = new uint8_t[im.planesize[i]];
  }

  for(int f = 0;f<MAX_FIELDS;f++)
  {
    for(p = 0;p<YuvImage::MAX_PLANES;p++)
    {
      if (!glIsTexture(m_buffers[index].fields[f][p].id))
      {
        glGenTextures(1, &m_buffers[index].fields[f][p].id);
        VerifyGLState();
      }
      m_buffers[index].fields[f][p].pbo = pbo[p];
    }
  }

  // YUV
  for (int f = FIELD_FULL; f<=FIELD_BOT ; f++)
  {
    int fieldshift = (f==FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[2].texheight = planes[0].texheight >> im.cshift_y;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for (int p = 0; p < 3; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
        continue;

      glBindTexture(m_textureTarget, plane.id);
      GLint internalformat;
      internalformat = GetInternalFormat(GL_RED, im.bpp);
      if (im.bpp == 2)
        glTexImage2D(m_textureTarget, 0, internalformat, plane.texwidth, plane.texheight, 0, GL_RED, GL_UNSIGNED_SHORT, NULL);
      else
        glTexImage2D(m_textureTarget, 0, internalformat, plane.texwidth, plane.texheight, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }
  return true;
}

bool CLinuxRendererGL::UploadPlanarYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
    deinterlacing = false;
  else
    deinterlacing = true;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT,1);

  if (deinterlacing)
  {
    // Load Even Y Field
    LoadPlane(buf.fields[FIELD_TOP][0] , GL_RED,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] );

    //load Odd Y Field
    LoadPlane(buf.fields[FIELD_BOT][0], GL_RED,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] + im->stride[0]);

    // Load Even U & V Fields
    LoadPlane(buf.fields[FIELD_TOP][1], GL_RED,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_TOP][2], GL_RED,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[2]*2, im->bpp, im->plane[2]);

    // Load Odd U & V Fields
    LoadPlane(buf.fields[FIELD_BOT][1], GL_RED,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1] + im->stride[1]);

    LoadPlane(buf.fields[FIELD_BOT][2], GL_RED,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[2]*2, im->bpp, im->plane[2] + im->stride[2]);
  }
  else
  {
    //Load Y plane
    LoadPlane(buf.fields[FIELD_FULL][0], GL_RED,
              im->width, im->height,
              im->stride[0], im->bpp, im->plane[0]);

    //load U plane
    LoadPlane(buf.fields[FIELD_FULL][1], GL_RED,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[1], im->bpp, im->plane[1]);

    //load V plane
    LoadPlane(buf.fields[FIELD_FULL][2], GL_RED,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[2], im->bpp, im->plane[2]);
  }

  VerifyGLState();

  return true;
}

void CLinuxRendererGL::DeletePlanarYUVTexture(int index)
{
  YuvImage &im = m_buffers[index].image;
  GLuint *pbo = m_buffers[index].pbo;

  if (m_buffers[index].fields[FIELD_FULL][0].id == 0)
    return;

  /* finish up all textures, and delete them */
  for(int f = 0;f<MAX_FIELDS;f++)
  {
    for(int p = 0;p<YuvImage::MAX_PLANES;p++)
    {
      if (m_buffers[index].fields[f][p].id)
      {
        if (glIsTexture(m_buffers[index].fields[f][p].id))
          glDeleteTextures(1, &m_buffers[index].fields[f][p].id);
        m_buffers[index].fields[f][p].id = 0;
      }
    }
  }

  for(int p = 0;p<YuvImage::MAX_PLANES;p++)
  {
    if (pbo[p])
    {
      if (im.plane[p])
      {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[p]);
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
        im.plane[p] = NULL;
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
      }
      glDeleteBuffers(1, pbo + p);
      pbo[p] = 0;
    }
    else
    {
      if (im.plane[p])
      {
        delete[] im.plane[p];
        im.plane[p] = NULL;
      }
    }
  }
}

//********************************************************************************************************
// NV12 Texture loading, creation and deletion
//********************************************************************************************************
bool CLinuxRendererGL::UploadNV12Texture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
    deinterlacing = false;
  else
    deinterlacing = true;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, im->bpp);

  if (deinterlacing)
  {
    // Load Odd Y field
    LoadPlane(buf.fields[FIELD_TOP][0] , GL_RED,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0]);

    // Load Even Y field
    LoadPlane(buf.fields[FIELD_BOT][0], GL_RED,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] + im->stride[0]) ;

    // Load Odd UV Fields
    LoadPlane(buf.fields[FIELD_TOP][1], GL_RG,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1]);

    // Load Even UV Fields
    LoadPlane(buf.fields[FIELD_BOT][1], GL_RG,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1] + im->stride[1]);

  }
  else
  {
    // Load Y plane
    LoadPlane(buf. fields[FIELD_FULL][0], GL_RED,
              im->width, im->height,
              im->stride[0], im->bpp, im->plane[0]);

    // Load UV plane
    LoadPlane(buf.fields[FIELD_FULL][1], GL_RG,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[1], im->bpp, im->plane[1]);
  }

  VerifyGLState();

  return true;
}

bool CLinuxRendererGL::CreateNV12Texture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;
  GLuint *pbo = buf.pbo;

  // Delete any old texture
  DeleteNV12Texture(index);

  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;
  im.bpp = 1;

  im.stride[0] = im.width;
  im.stride[1] = im.width;
  im.stride[2] = 0;

  im.plane[0] = NULL;
  im.plane[1] = NULL;
  im.plane[2] = NULL;

  // Y plane
  im.planesize[0] = im.stride[0] * im.height;
  // packed UV plane
  im.planesize[1] = im.stride[1] * im.height / 2;
  // third plane is not used
  im.planesize[2] = 0;

  bool pboSetup = false;
  if (m_pboUsed)
  {
    pboSetup = true;
    glGenBuffers(2, pbo);

    for (int i = 0; i < 2; i++)
    {
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[i]);
      glBufferData(GL_PIXEL_UNPACK_BUFFER, im.planesize[i] + PBO_OFFSET, 0, GL_STREAM_DRAW);
      void* pboPtr = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
      if (pboPtr)
      {
        im.plane[i] = (uint8_t*)pboPtr + PBO_OFFSET;
        memset(im.plane[i], 0, im.planesize[i]);
      }
      else
      {
        CLog::Log(LOGWARNING,"GL: failed to set up pixel buffer object");
        pboSetup = false;
        break;
      }
    }

    if (!pboSetup)
    {
      for (int i = 0; i < 2; i++)
      {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[i]);
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      }
      glDeleteBuffers(2, pbo);
      memset(m_buffers[index].pbo, 0, sizeof(m_buffers[index].pbo));
    }

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }

  if (!pboSetup)
  {
    for (int i = 0; i < 2; i++)
      im.plane[i] = new uint8_t[im.planesize[i]];
  }

  for(int f = 0;f<MAX_FIELDS;f++)
  {
    for(int p = 0;p<2;p++)
    {
      if (!glIsTexture(buf.fields[f][p].id))
      {
        glGenTextures(1, &buf.fields[f][p].id);
        VerifyGLState();
      }
      buf.fields[f][p].pbo = pbo[p];
    }
    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f<=FIELD_BOT ; f++)
  {
    int fieldshift = (f==FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 2; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
        continue;

      glBindTexture(m_textureTarget, plane.id);
      if (p == 1)
        glTexImage2D(m_textureTarget, 0, GL_RG, plane.texwidth, plane.texheight, 0, GL_RG, GL_UNSIGNED_BYTE, NULL);
      else
        glTexImage2D(m_textureTarget, 0, GL_RED, plane.texwidth, plane.texheight, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }

  return true;
}

void CLinuxRendererGL::DeleteNV12Texture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;
  GLuint *pbo = buf.pbo;

  if (buf.fields[FIELD_FULL][0].id == 0)
    return;

  // finish up all textures, and delete them
  for(int f = 0;f<MAX_FIELDS;f++)
  {
    for(int p = 0;p<2;p++)
    {
      if (buf.fields[f][p].id)
      {
        if (glIsTexture(buf.fields[f][p].id))
        {
          glDeleteTextures(1, &buf.fields[f][p].id);
        }
        buf.fields[f][p].id = 0;
      }
    }
    buf.fields[f][2].id = 0;
  }

  for(int p = 0;p<2;p++)
  {
    if (pbo[p])
    {
      if (im.plane[p])
      {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[p]);
        glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
        im.plane[p] = NULL;
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
      }
      glDeleteBuffers(1, pbo + p);
      pbo[p] = 0;
    }
    else
    {
      if (im.plane[p])
      {
        delete[] im.plane[p];
        im.plane[p] = NULL;
      }
    }
  }
}

bool CLinuxRendererGL::UploadPackedYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
    deinterlacing = false;
  else
    deinterlacing = true;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT,1);

  if (deinterlacing)
  {
    // Load YUYV fields
    LoadPlane(buf.fields[FIELD_TOP][0], GL_BGRA,
              im->width / 2, im->height >> 1,
              im->stride[0] * 2, im->bpp, im->plane[0]);

    LoadPlane(buf.fields[FIELD_BOT][0], GL_BGRA,
              im->width / 2, im->height >> 1,
              im->stride[0] * 2, im->bpp, im->plane[0] + im->stride[0]);
  }
  else
  {
    // Load YUYV plane
    LoadPlane(buf.fields[FIELD_FULL][0], GL_BGRA,
              im->width / 2, im->height,
              im->stride[0], im->bpp, im->plane[0]);
  }

  VerifyGLState();

  return true;
}

void CLinuxRendererGL::DeletePackedYUVTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;
  GLuint *pbo = buf.pbo;

  if (buf.fields[FIELD_FULL][0].id == 0)
    return;

  // finish up all textures, and delete them
  for (int f = 0;f<MAX_FIELDS;f++)
  {
    if (buf.fields[f][0].id)
    {
      if (glIsTexture(buf.fields[f][0].id))
      {
        glDeleteTextures(1, &buf.fields[f][0].id);
      }
      buf.fields[f][0].id = 0;
    }
    buf.fields[f][1].id = 0;
    buf.fields[f][2].id = 0;
  }

  if (pbo[0])
  {
    if (im.plane[0])
    {
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[0]);
      glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      im.plane[0] = NULL;
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    glDeleteBuffers(1, pbo);
    pbo[0] = 0;
  }
  else
  {
    if (im.plane[0])
    {
      delete[] im.plane[0];
      im.plane[0] = NULL;
    }
  }
}

bool CLinuxRendererGL::CreatePackedYUVTexture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;
  GLuint *pbo = buf.pbo;

  // Delete any old texture
  DeletePackedYUVTexture(index);

  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 0;
  im.cshift_y = 0;
  im.bpp = 1;

  im.stride[0] = im.width * 2;
  im.stride[1] = 0;
  im.stride[2] = 0;

  im.plane[0] = NULL;
  im.plane[1] = NULL;
  im.plane[2] = NULL;

  // packed YUYV plane
  im.planesize[0] = im.stride[0] * im.height;
  // second plane is not used
  im.planesize[1] = 0;
  // third plane is not used
  im.planesize[2] = 0;

  bool pboSetup = false;
  if (m_pboUsed)
  {
    pboSetup = true;
    glGenBuffers(1, pbo);

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[0]);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, im.planesize[0] + PBO_OFFSET, 0, GL_STREAM_DRAW);
    void* pboPtr = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
    if (pboPtr)
    {
      im.plane[0] = (uint8_t*)pboPtr + PBO_OFFSET;
      memset(im.plane[0], 0, im.planesize[0]);
    }
    else
    {
      CLog::Log(LOGWARNING,"GL: failed to set up pixel buffer object");
      pboSetup = false;
    }

    if (!pboSetup)
    {
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, *pbo);
      glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
      glDeleteBuffers(1, pbo);
      memset(m_buffers[index].pbo, 0, sizeof(m_buffers[index].pbo));
    }

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }

  if (!pboSetup)
  {
    im.plane[0] = new uint8_t[im.planesize[0]];
  }

  for(int f = 0;f<MAX_FIELDS;f++)
  {
    if (!glIsTexture(buf.fields[f][0].id))
    {
      glGenTextures(1, &buf.fields[f][0].id);
      VerifyGLState();
    }
    buf.fields[f][0].pbo = pbo[0];
    buf.fields[f][1].id = buf.fields[f][0].id;
    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f<=FIELD_BOT ; f++)
  {
    int fieldshift = (f==FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth  = im.width / 2;
    planes[0].texheight = im.height >> fieldshift;
    planes[1].texwidth  = planes[0].texwidth;
    planes[1].texheight = planes[0].texheight;
    planes[2].texwidth  = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 2;
      planes[p].pixpertex_y = 1;
    }

    CYuvPlane &plane = planes[0];
    if (plane.texwidth * plane.texheight == 0)
      continue;

    glBindTexture(m_textureTarget, plane.id);

    glTexImage2D(m_textureTarget, 0, GL_RGBA, plane.texwidth, plane.texheight, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);

    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    VerifyGLState();
  }

  return true;
}

void CLinuxRendererGL::SetTextureFilter(GLenum method)
{
  for (int i = 0; i < m_NumYUVBuffers; i++)
  {
    CPictureBuffer& buf = m_buffers[i];

    for (int f = FIELD_FULL; f<=FIELD_BOT ; f++)
    {
      for (int p = 0; p < 3; p++)
      {
        if(glIsTexture(buf.fields[f][p].id))
        {
          glBindTexture(m_textureTarget, buf.fields[f][p].id);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, method);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, method);
          VerifyGLState();
        }
      }
    }
  }
}

bool CLinuxRendererGL::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_STRETCH ||
      feature == RENDERFEATURE_NONLINSTRETCH ||
      feature == RENDERFEATURE_ZOOM ||
      feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_PIXEL_RATIO ||
      feature == RENDERFEATURE_POSTPROCESS ||
      feature == RENDERFEATURE_ROTATION ||
      feature == RENDERFEATURE_BRIGHTNESS ||
      feature == RENDERFEATURE_CONTRAST ||
      feature == RENDERFEATURE_TONEMAP)
    return true;

  return false;
}

bool CLinuxRendererGL::SupportsMultiPassRendering()
{
  return CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_framebuffer_object);
}

bool CLinuxRendererGL::Supports(ESCALINGMETHOD method) const
{
  //nearest neighbor doesn't work on YUY2 and UYVY
  if (method == VS_SCALINGMETHOD_NEAREST &&
      m_format != AV_PIX_FMT_YUYV422 &&
      m_format != AV_PIX_FMT_UYVY422)
    return true;

  if (method == VS_SCALINGMETHOD_LINEAR ||
      method == VS_SCALINGMETHOD_AUTO)
    return true;

  if (method == VS_SCALINGMETHOD_CUBIC_B_SPLINE ||
      method == VS_SCALINGMETHOD_CUBIC_MITCHELL ||
      method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
      method == VS_SCALINGMETHOD_CUBIC_0_075 ||
      method == VS_SCALINGMETHOD_CUBIC_0_1 ||
      method == VS_SCALINGMETHOD_LANCZOS2 ||
      method == VS_SCALINGMETHOD_SPLINE36_FAST ||
      method == VS_SCALINGMETHOD_LANCZOS3_FAST ||
      method == VS_SCALINGMETHOD_SPLINE36 ||
      method == VS_SCALINGMETHOD_LANCZOS3)
  {
    // if scaling is below level, avoid hq scaling
    // Empty until ManageRenderArea has run, then the per-eye crop of a stereo source
    CRect source =
        m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
    float scaleX = fabs((source.Width() - m_destRect.Width()) / source.Width()) * 100;
    float scaleY = fabs((source.Height() - m_destRect.Height()) / source.Height()) * 100;
    int minScale = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_HQSCALERS);
    if (scaleX < minScale && scaleY < minScale)
      return false;

    bool hasFramebuffer = false;
    unsigned int major, minor;
    m_renderSystem->GetRenderVersion(major, minor);
    if (major > 3 ||
        (major == 3 && minor >= 2))
      hasFramebuffer = true;
    if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_framebuffer_object))
      hasFramebuffer = true;
    if (hasFramebuffer  && (m_renderMethod & RENDER_GLSL))
      return true;
  }

  return false;
}

void CLinuxRendererGL::BindPbo(CPictureBuffer& buff)
{
  bool pbo = false;
  for(int plane = 0; plane < YuvImage::MAX_PLANES; plane++)
  {
    if(!buff.pbo[plane] || buff.image.plane[plane] == (uint8_t*)PBO_OFFSET)
      continue;
    pbo = true;

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buff.pbo[plane]);
    glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    buff.image.plane[plane] = (uint8_t*)PBO_OFFSET;
  }
  if (pbo)
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

void CLinuxRendererGL::UnBindPbo(CPictureBuffer& buff)
{
  bool pbo = false;
  for(int plane = 0; plane < YuvImage::MAX_PLANES; plane++)
  {
    if(!buff.pbo[plane] || buff.image.plane[plane] != (uint8_t*)PBO_OFFSET)
      continue;
    pbo = true;

    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buff.pbo[plane]);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, buff.image.planesize[plane] + PBO_OFFSET, NULL, GL_STREAM_DRAW);
    buff.image.plane[plane] = (uint8_t*)glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY) + PBO_OFFSET;
  }
  if (pbo)
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

CRenderInfo CLinuxRendererGL::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;

  // RenderUpdate() may blend one retained past presentation with the
  // current frame. RenderManager currently supplies exactly one past frame.
  info.max_past_frames = 1;

  return info;
}

DEBUG_INFO_VIDEO CLinuxRendererGL::GetDebugInfo(
    const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(m_NumYUVBuffers) ||
      !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing invalid debug handle={}",
               handle.ToString());
    return {};
  }

  if (m_buffers[handle.index].generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER refusing stale debug handle={} currentGeneration={}",
               handle.ToString(),
               m_buffers[handle.index].generation);
    return {};
  }

  return GetDebugInfo(handle.index);
}

DEBUG_INFO_VIDEO CLinuxRendererGL::GetDebugInfo(int idx)
{
  DEBUG_INFO_VIDEO info;

  if (idx < 0 || idx >= NUM_BUFFERS)
    return info;

  const auto& picture = m_buffers[idx];

  return info;
}

// Color management helpers

bool CLinuxRendererGL::LoadCLUT()
{
  DeleteCLUT();

  int clutSize, dataSize;
  if (!CColorManager::Get3dLutSize(CMS_DATA_FMT_RGB, &clutSize, &dataSize))
    return false;

  // allocate buffer
  m_CLUTsize = clutSize;
  m_CLUT = static_cast<uint16_t*>(malloc(dataSize));

  // load 3DLUT
  if (!m_ColorManager->GetVideo3dLut(m_srcPrimaries, &m_cmsToken, CMS_DATA_FMT_RGB, m_CLUTsize,
                                     m_CLUT))
  {
    free(m_CLUT);
    CLog::Log(LOGERROR, "Error loading the LUT");
    return false;
  }

  // create 3DLUT texture
  CLog::Log(LOGDEBUG, "LinuxRendererGL: creating 3DLUT");
  glGenTextures(1, &m_tCLUTTex);
  glActiveTexture(GL_TEXTURE4);
  if (m_tCLUTTex <= 0)
  {
    CLog::Log(LOGERROR, "Error creating 3DLUT texture");
    return false;
  }

  // bind and set 3DLUT texture parameters
  glBindTexture(GL_TEXTURE_3D, m_tCLUTTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);

  // load 3DLUT data
  glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB16, m_CLUTsize, m_CLUTsize, m_CLUTsize, 0, GL_RGB,
               GL_UNSIGNED_SHORT, m_CLUT);
  free(m_CLUT);
  glActiveTexture(GL_TEXTURE0);
  return true;
}

void CLinuxRendererGL::DeleteCLUT()
{
  if (m_tCLUTTex)
  {
    CLog::Log(LOGDEBUG, "LinuxRendererGL: deleting 3DLUT");
    glDeleteTextures(1, &m_tCLUTTex);
    m_tCLUTTex = 0;
  }
}

void CLinuxRendererGL::CheckVideoParameters(int index)
{
  const CPictureBuffer& buf = m_buffers[index];
  if (buf.colorRequest && buf.colorRequest->scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE)
    return;
  const ETONEMAPMETHOD& toneMapMethod = m_videoSettings.m_ToneMapMethod;

  if (buf.m_srcPrimaries != m_srcPrimaries)
  {
    m_srcPrimaries = buf.m_srcPrimaries;
    m_reloadShaders = true;
  }

  bool toneMap = false;
  const bool streamIsHDRPQ =
      (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 && buf.m_srcPrimaries == AVCOL_PRI_BT2020);

  if (!m_passthroughHDR && streamIsHDRPQ && toneMapMethod != VS_TONEMAPMETHOD_OFF)
  {
    toneMap = true;
  }

  if (toneMap != m_toneMap || toneMapMethod != m_toneMapMethod)
  {
    m_reloadShaders = true;
    m_toneMap = toneMap;
    m_toneMapMethod = toneMapMethod;
  }
}
#ifdef HAVE_LIBPLACEBO
void CLinuxRendererGL::LogColorRequest(CPictureBuffer& buf)
{
  if (!buf.colorRequest ||
      !KODI::VIDEO::RENDERER::BeginColorRequestDiagnostics(buf.colorDiagnostics, *buf.colorRequest))
    return;

  const auto& request = *buf.colorRequest;
  const auto& layout = request.source.layout;
  const auto& packing = layout.packing;
  CLog::Log(LOGDEBUG,
            "COLOR-REQUEST identity={}:{}:{} handle={} source={} dvProfile={} processing={} "
            "reshape={} dynamic={} toneMap={} colorMap={}/{}/{} peakDetect={} fallback={}/{} "
            "layout={}:{}x{} "
            "semanticPlanes={} importedTextures={} libplaceboPlanes={} "
            "disposition={}/{}/{} reason={} "
            "packing={}/{}/{} alignment={} crop={},{},{},{} output={} generations={}/{}/{}",
            request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
            request.handle.ToString(), KODI::VIDEO::ToString(request.source.classification),
            request.source.dolbyVision ? request.source.dolbyVision->profile : 0,
            static_cast<int>(request.processing.path),
            static_cast<int>(request.processing.dolbyVisionReshape),
            static_cast<int>(request.processing.dynamicMetadata),
            static_cast<int>(request.processing.toneMap),
            static_cast<int>(request.processing.colorMap.mode),
            static_cast<int>(request.processing.colorMap.toneMapMethod),
            request.processing.colorMap.toneMapParameter,
            static_cast<int>(request.processing.colorMap.peakDetection),
            static_cast<int>(request.processing.fallback.mode),
            static_cast<unsigned int>(request.processing.fallback.allowedTriggers),
            KODI::VIDEO::ToString(layout.kind), layout.decodedWidth, layout.decodedHeight,
            layout.planeCount, request.importedLayout.importedTextureCount,
            request.importedLayout.libplaceboPlaneCount, static_cast<int>(request.disposition),
            static_cast<int>(request.execution),
            static_cast<int>(request.safeFallbackExecution), static_cast<int>(request.reason),
            packing.sampleDepth, packing.storageDepth, packing.bitShift,
            static_cast<int>(packing.alignment), request.visibleCrop.left, request.visibleCrop.top,
            request.visibleCrop.right, request.visibleCrop.bottom,
            static_cast<int>(request.desiredOutput.encoding), request.rendererGeneration,
            request.displayGeneration, request.settingsGeneration);
}

void CLinuxRendererGL::LogColorExecution(CPictureBuffer& buf,
                                         KODI::VIDEO::VideoColorRenderStatus status,
                                         KODI::VIDEO::RENDERER::ColorExecutionReason reason,
                                         KODI::VIDEO::RENDERER::ColorExecutionStage stage)
{
  if (!buf.colorRequest)
    return;
  const auto& request = *buf.colorRequest;
  const KODI::VIDEO::RENDERER::ColorExecutionDiagnostic diagnostic{status, reason, stage};
  if (!KODI::VIDEO::RENDERER::RecordColorExecutionDiagnostic(buf.colorDiagnostics, request,
                                                             diagnostic))
    return;
  const auto observation =
      KODI::VIDEO::RENDERER::ObserveColorExecution(m_colorExecutionRateState, request, diagnostic);
  if (observation.decision == KODI::VIDEO::RENDERER::ColorExecutionLogDecision::SUPPRESS)
    return;
  const auto level = status == KODI::VIDEO::VideoColorRenderStatus::SUCCESS ? LOGDEBUG : LOGWARNING;
  CLog::Log(
      level,
      "COLOR-EXECUTION status={} reason={} stage={} processingInvalid={} event={} suppressed={} "
      "firstIdentity={}:{}:{} firstHandle={} identity={}:{}:{} handle={} "
            "generations={}/{}/{} targetValid={}",
            KODI::VIDEO::RENDERER::ToString(status), KODI::VIDEO::RENDERER::ToString(reason),
      KODI::VIDEO::RENDERER::ToString(stage),
      KODI::VIDEO::RENDERER::ToString(
          KODI::VIDEO::GetVideoColorProcessingInvalidReason(request.processing)),
      static_cast<int>(observation.decision), observation.suppressed,
      observation.firstIdentity.epoch, observation.firstIdentity.sequence,
      observation.firstIdentity.timelineGeneration, observation.firstHandle.ToString(),
      request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
            request.handle.ToString(), request.rendererGeneration, request.displayGeneration,
            request.settingsGeneration,
            request.handle.QueueIndexValid(NUM_BUFFERS) && m_plTargetValid[request.handle.index]);

  if (reason == KODI::VIDEO::RENDERER::ColorExecutionReason::PLANE_COUNT_MISMATCH)
  {
    const auto& layout = request.source.layout;
    const auto& packing = layout.packing;
    const auto& planes = buf.fields[FIELD_FULL];
    CLog::Log(
        level,
        "COLOR-SOURCE-LAYOUT format={} packing={}/{}/{} semanticPlaneCount={} "
        "importedTextureCount={} actualTextureCount={} libplaceboPlaneCount={} "
        "formats=[{}, {}, {}] textures=[{}x{}x1,{}x{}x{},{}x{}x{}]",
        av_get_pix_fmt_name(layout.pixelFormat) ? av_get_pix_fmt_name(layout.pixelFormat) : "none",
        packing.sampleDepth, packing.storageDepth, packing.bitShift, layout.planeCount,
        request.importedLayout.importedTextureCount,
        static_cast<unsigned int>((planes[0].id != 0) + (planes[1].id != 0) +
                                  (planes[2].id != 0 && planes[2].id != planes[1].id)),
        request.importedLayout.libplaceboPlaneCount, packing.storageDepth > 8 ? "R16" : "R8",
        request.importedLayout.planes[1].componentCount == 2
            ? (packing.storageDepth > 8 ? "RG16" : "RG8")
            : (packing.storageDepth > 8 ? "R16" : "R8"),
        request.importedLayout.importedTextureCount > 2 ? (packing.storageDepth > 8 ? "R16" : "R8")
                                                        : "none",
        planes[0].texwidth, planes[0].texheight, request.importedLayout.planes[0].componentCount,
        planes[1].texwidth, planes[1].texheight, request.importedLayout.planes[1].componentCount,
        planes[2].texwidth, planes[2].texheight, request.importedLayout.planes[2].componentCount);
  }
}

void CLinuxRendererGL::LogColorCache(CPictureBuffer& buf,
                                     KODI::VIDEO::RENDERER::ColorCacheEvent event,
                                     const char* mismatch)
{
  if (!buf.colorRequest || !KODI::VIDEO::RENDERER::RecordColorCacheDiagnostic(
                               buf.colorDiagnostics, *buf.colorRequest, event))
    return;
  const auto& request = *buf.colorRequest;
  CLog::Log(LOGDEBUG,
            "COLOR-CACHE event={} mismatch={} contextGeneration={} identity={}:{}:{} handle={} "
            "generations={}/{}/{}",
            KODI::VIDEO::RENDERER::ToString(event), mismatch, m_plExecutionContextGeneration,
            request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
            request.handle.ToString(), request.rendererGeneration, request.displayGeneration,
            request.settingsGeneration);
}

void CLinuxRendererGL::LogColorComposite(CPictureBuffer& buf,
                                         KODI::VIDEO::RENDERER::ColorCompositeStage stage)
{
  if (!buf.colorRequest || !KODI::VIDEO::RENDERER::RecordColorCompositeDiagnostic(
                               buf.colorDiagnostics, *buf.colorRequest, stage))
    return;
  const auto& request = *buf.colorRequest;
  CLog::Log(LOGDEBUG,
            "COLOR-COMPOSITE stage={} configured={} validated={} targetValid={} targetTex={} "
            "identity={}:{}:{} handle={} generations={}/{}/{}",
            KODI::VIDEO::RENDERER::ToString(stage), m_bConfigured, m_bValidated,
            m_plTargetValid[request.handle.index], m_plTargetTex[request.handle.index],
            request.identity.epoch, request.identity.sequence, request.identity.timelineGeneration,
            request.handle.ToString(), request.rendererGeneration, request.displayGeneration,
            request.settingsGeneration);
}

void CLinuxRendererGL::LogColorSpaceContract(
    const CPictureBuffer& buf,
    const pl_frame& image,
    const pl_frame& target,
    bool reshapeAttached,
    uint64_t reshapeHash,
    KODI::VIDEO::RENDERER::ColorMapFunctionDiagnostic colorMapFunction)
{
  if (!buf.colorRequest)
    return;

  const auto& request = *buf.colorRequest;
  const auto& luminance = request.source.dolbyVisionLuminance;
  const auto rational = [](const KODI::VIDEO::VideoColorRational& value)
  { return static_cast<float>(value.numerator) / value.denominator; };
  const auto masteringLuminance = [&](const KODI::VIDEO::VideoStaticHdrMetadata& metadata,
                                      bool maximum) -> std::optional<float>
  {
    if (!metadata.masteringDisplay || !metadata.masteringDisplay->luminance)
      return std::nullopt;
    return rational(maximum ? metadata.masteringDisplay->luminance->maximum
                            : metadata.masteringDisplay->luminance->minimum);
  };

  KODI::VIDEO::RENDERER::ColorTargetPeakSource peakSource =
      KODI::VIDEO::RENDERER::ColorTargetPeakSource::ZERO;
  switch (request.desiredOutput.renderTarget.luminanceSource)
  {
    case KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY:
      peakSource = KODI::VIDEO::RENDERER::ColorTargetPeakSource::ACTIVE_DISPLAY;
      break;
    case KODI::VIDEO::HdrOutputLuminanceSource::USER_SETTING:
      peakSource = KODI::VIDEO::RENDERER::ColorTargetPeakSource::USER_SETTING;
      break;
    case KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK:
      peakSource = KODI::VIDEO::RENDERER::ColorTargetPeakSource::PLATFORM_FALLBACK;
      break;
    case KODI::VIDEO::HdrOutputLuminanceSource::NONE:
      break;
  }

  const KODI::VIDEO::RENDERER::ColorSpaceContractDiagnostic diagnostic{
      request.source.classification,
      request.source.dolbyVision ? request.source.dolbyVision->profile : uint8_t{0},
      static_cast<int>(image.repr.sys),
      static_cast<int>(image.repr.levels),
      image.repr.bits.sample_depth,
      image.repr.bits.color_depth,
      image.repr.bits.bit_shift,
      static_cast<int>(image.color.primaries),
      static_cast<int>(image.color.transfer),
      image.color.hdr.min_luma,
      image.color.hdr.max_luma,
      image.color.hdr.max_cll,
      image.color.hdr.max_fall,
      image.color.hdr.max_pq_y,
      image.color.hdr.avg_pq_y,
      luminance.sourceMinimumPq,
      luminance.sourceMaximumPq,
      luminance.maximumPqY,
      luminance.averagePqY,
      request.desiredOutput.encoding,
      request.desiredOutput.mode,
      static_cast<int>(target.repr.sys),
      static_cast<int>(target.repr.levels),
      static_cast<int>(target.color.primaries),
      static_cast<int>(target.color.transfer),
      target.color.hdr.min_luma,
      target.color.hdr.max_luma,
      target.color.hdr.max_cll,
      target.color.hdr.max_fall,
      target.color.hdr.max_pq_y,
      request.desiredOutput.renderTarget.peakLuminanceNits,
      peakSource,
      request.desiredOutput.mode == KODI::VIDEO::VideoOutputMode::HDR_PQ,
      m_passthroughHDR,
      request.displayPeakLuminanceNits,
      masteringLuminance(request.source.staticMetadata, false),
      masteringLuminance(request.source.staticMetadata, true),
      masteringLuminance(request.desiredOutput.outputSignal.staticMetadata, false),
      masteringLuminance(request.desiredOutput.outputSignal.staticMetadata, true),
      reshapeAttached,
      reshapeHash,
      request.processing.colorMap.mode,
      colorMapFunction,
      request.processing.colorMap.peakDetection};
  if (!KODI::VIDEO::RENDERER::RecordColorSpaceContractDiagnostic(m_colorSpaceContractDiagnostic,
                                                                 diagnostic))
    return;

  const auto optionalFloat = [](const std::optional<float>& value)
  { return value ? fmt::format("{:.9g}", *value) : std::string{"absent"}; };
  const char* peakSourceName = "zero";
  if (peakSource == KODI::VIDEO::RENDERER::ColorTargetPeakSource::ACTIVE_DISPLAY)
    peakSourceName = "active-display";
  else if (peakSource == KODI::VIDEO::RENDERER::ColorTargetPeakSource::USER_SETTING)
    peakSourceName = "user-setting";
  else if (peakSource == KODI::VIDEO::RENDERER::ColorTargetPeakSource::PLATFORM_FALLBACK)
    peakSourceName = "platform-fallback";

  CLog::Log(
      LOGDEBUG,
      "COLOR-SPACE-CONTRACT source={}/{} repr={}/{}/{}/{}/{} color={}/{} "
      "hdr={}/{}/{}/{}/{}/{} ownedPq={}/{}/{}/{} targetOutput={}/{} targetRepr={}/{} "
      "targetColor={}/{} targetHdr={}/{}/{}/{}/{} desiredPeak={} targetMaxSource={} "
      "passthroughHDR={} qualifiedHdrOutput={} displayPeak={} sourceMastering={}/{} "
      "outputSignalMastering={}/{} reshapeAttached={} reshapeHash={:#x} "
      "colorMap={}/{} peakDetect={} "
      "generations={}/{}/{}",
      KODI::VIDEO::ToString(diagnostic.sourceClassification), diagnostic.dolbyVisionProfile,
      diagnostic.sourceSystem, diagnostic.sourceLevels, diagnostic.sourceSampleDepth,
      diagnostic.sourceColorDepth, diagnostic.sourceBitShift, diagnostic.sourcePrimaries,
      diagnostic.sourceTransfer, diagnostic.sourceMinLuma, diagnostic.sourceMaxLuma,
      diagnostic.sourceMaxCll, diagnostic.sourceMaxFall, diagnostic.sourceMaxPqY,
      diagnostic.sourceAveragePqY, diagnostic.ownedSourceMinimumPq, diagnostic.ownedSourceMaximumPq,
      optionalFloat(diagnostic.ownedMaximumPqY), optionalFloat(diagnostic.ownedAveragePqY),
      static_cast<int>(diagnostic.desiredOutput), static_cast<int>(diagnostic.outputMode),
      diagnostic.targetSystem, diagnostic.targetLevels, diagnostic.targetPrimaries,
      diagnostic.targetTransfer, diagnostic.targetMinLuma, diagnostic.targetMaxLuma,
      diagnostic.targetMaxCll, diagnostic.targetMaxFall, diagnostic.targetMaxPqY,
      optionalFloat(diagnostic.desiredTargetPeakLuminanceNits), peakSourceName,
      diagnostic.legacyPassthroughHdr, diagnostic.qualifiedHdrOutput,
      optionalFloat(diagnostic.displayPeakLuminanceNits),
      optionalFloat(diagnostic.sourceMasteringMinimumLuminance),
      optionalFloat(diagnostic.sourceMasteringMaximumLuminance),
      optionalFloat(diagnostic.desiredMasteringMinimumLuminance),
      optionalFloat(diagnostic.desiredMasteringMaximumLuminance),
      diagnostic.dolbyVisionReshapeAttached, diagnostic.dolbyVisionReshapeHash,
      static_cast<int>(diagnostic.colorMapMode), static_cast<int>(diagnostic.colorMapFunction),
      static_cast<int>(diagnostic.peakDetectionMode), request.rendererGeneration,
      request.displayGeneration, request.settingsGeneration);
}

CLinuxRendererGL::LibplaceboRenderMode CLinuxRendererGL::GetLibplaceboRenderMode() const
{
  const int method = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);

  switch (method)
  {
    case RENDER_METHOD_LIBPLACEBO:
      return LibplaceboRenderMode::ForceLibplacebo;

    case RENDER_METHOD_GLSL:
    case RENDER_METHOD_SOFTWARE:
      return LibplaceboRenderMode::ForceLegacy;

    case RENDER_METHOD_AUTO:
    default:
      return LibplaceboRenderMode::Auto;
  }
}

bool CLinuxRendererGL::ShouldRenderWithLibplacebo(const CPictureBuffer& buf) const
{
  // The current libplacebo source-frame mapping describes a full progressive
  // frame. It does not yet preserve Kodi's selected field or field-specific
  // crop coordinates, so using it for TOP/BOT output can render the wrong
  // field. Keep all interlaced field output on the field-aware legacy path,
  // including when libplacebo is explicitly selected.
  if (m_currentField != FIELD_FULL)
    return false;

  const auto renderMode = GetLibplaceboRenderMode();

  bool result = false;

  switch (renderMode)
  {
    case LibplaceboRenderMode::ForceLegacy:
      result = false;
      break;

    case LibplaceboRenderMode::ForceLibplacebo:
      result = true;
      break;

    case LibplaceboRenderMode::Auto:
    default:
      result = buf.hasDoviMetadata || (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 &&
                                       buf.m_srcPrimaries == AVCOL_PRI_BT2020);
      break;
  }

  return result;
}

bool CLinuxRendererGL::BuildLibplaceboSourceFrame(CPictureBuffer& buf,
                                                  CYuvPlane (&planes)[YuvImage::MAX_PLANES],
                                                  pl_tex (&wrapped)[3],
                                                  pl_frame& image)
{
  image = {};
  image.num_planes = GetLibplaceboSourcePlanes();

  image.planes[0].texture = wrapped[0];
  image.planes[0].components = 1;
  image.planes[0].component_mapping[0] = PL_CHANNEL_Y;
  image.planes[1].texture = wrapped[1];

  if (image.num_planes == 2)
  {
    image.planes[1].components = 2;
    if (UseLibplaceboVUChroma())
    {
      image.planes[1].component_mapping[0] = PL_CHANNEL_CR;
      image.planes[1].component_mapping[1] = PL_CHANNEL_CB;
    }
    else
    {
      image.planes[1].component_mapping[0] = PL_CHANNEL_CB;
      image.planes[1].component_mapping[1] = PL_CHANNEL_CR;
    }
  }
  else
  {
    image.planes[1].components = 1;
    image.planes[1].component_mapping[0] = PL_CHANNEL_CB;
    image.planes[2].texture = wrapped[2];
    image.planes[2].components = 1;
    image.planes[2].component_mapping[0] = PL_CHANNEL_CR;
  }
  const auto matrix = buf.m_srcColSpace;
  const auto primaries = buf.m_srcPrimaries;
  const auto transfer = buf.m_srcColTransfer;
  image.repr.sys = KODI::VIDEO::LIBPLACEBO::AvToPlColorSystem(matrix);
  image.repr.levels = buf.m_srcFullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
  image.repr.alpha = PL_ALPHA_NONE;
  image.repr.bits.sample_depth = buf.m_srcBits > 8 ? 16 : 8;
  image.repr.bits.color_depth = buf.m_srcBits;
  image.repr.bits.bit_shift = GetLibplaceboBitShift(buf);

  image.color.primaries = KODI::VIDEO::LIBPLACEBO::AvToPlPrimaries(primaries);
  image.color.transfer = KODI::VIDEO::LIBPLACEBO::AvToPlTransfer(transfer);

  if (matrix == AVCOL_SPC_UNSPECIFIED)
    image.repr.sys = PL_COLOR_SYSTEM_BT_709;

  if (primaries == AVCOL_PRI_UNSPECIFIED)
    image.color.primaries = PL_COLOR_PRIM_BT_709;

  if (transfer == AVCOL_TRC_UNSPECIFIED)
    image.color.transfer = PL_COLOR_TRC_BT_1886;

  image.color.hdr.max_pq_y = buf.doviMaxPqY;

#ifdef PL_HAVE_LAV_DOLBY_VISION
  if (buf.hasDoviMetadata)
  {
    const auto* dovi = reinterpret_cast<const AVDOVIMetadata*>(buf.doviMetadataBlob.data());

    const auto* header = av_dovi_get_header(dovi);

    if (header && header->disable_residual_flag)
    {
      buf.plDoviMetadata = {};
      pl_map_avdovi_metadata(&image.color, &image.repr, &buf.plDoviMetadata, dovi);
    }
  }
#endif

  image.crop = {0.0f, 0.0f, static_cast<float>(planes[0].texwidth),
                static_cast<float>(planes[0].texheight)};
  return true;
}

bool CLinuxRendererGL::BuildLibplaceboTargetFrame(const CPictureBuffer& buf,
                                                  CYuvPlane (&planes)[YuvImage::MAX_PLANES],
                                                  pl_tex targetWrapped,
                                                  pl_frame& target) const
{
  target = {};
  target.num_planes = 1;
  target.planes[0].texture = targetWrapped;
  target.planes[0].components = 4;
  target.planes[0].component_mapping[0] = PL_CHANNEL_R;
  target.planes[0].component_mapping[1] = PL_CHANNEL_G;
  target.planes[0].component_mapping[2] = PL_CHANNEL_B;
  target.planes[0].component_mapping[3] = PL_CHANNEL_A;

  target.repr.sys = PL_COLOR_SYSTEM_RGB;
  target.repr.levels = PL_COLOR_LEVELS_FULL;
  target.repr.alpha = PL_ALPHA_INDEPENDENT;
  target.repr.bits.sample_depth = 16;
  target.repr.bits.color_depth = 16;

  target.color.primaries = m_passthroughHDR ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_BT_709;
  target.color.transfer = m_passthroughHDR ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_BT_1886;

  target.crop = {0.0f, 0.0f, static_cast<float>(planes[0].texwidth),
                 static_cast<float>(planes[0].texheight)};
  return true;
}

void CLinuxRendererGL::PreparePeakDetectionTemporalState(
    pl_renderer renderer,
    const std::optional<KODI::VIDEO::VideoColorRenderRequest>& request,
    const VideoPictureIdentity& identity,
    bool peakDetectionEnabled)
{
  bool resetRequired = false;
  const uint64_t settingsGeneration = request ? request->settingsGeneration : 0;
  if (m_plPeakDetectionEnabled)
  {
    resetRequired = *m_plPeakDetectionEnabled != peakDetectionEnabled;
    if (peakDetectionEnabled && m_plPeakDetectionSource)
    {
      resetRequired = resetRequired ||
                      m_plPeakDetectionSource->epoch != identity.epoch ||
                      m_plPeakDetectionSource->timelineGeneration != identity.timelineGeneration ||
                      (settingsGeneration != 0 && m_plPeakDetectionSettingsGeneration != 0 &&
                       settingsGeneration != m_plPeakDetectionSettingsGeneration);
    }
  }

  if (resetRequired && renderer != nullptr)
    pl_renderer_flush_cache(renderer);

  m_plPeakDetectionEnabled = peakDetectionEnabled;
  m_plPeakDetectionSource = peakDetectionEnabled ? std::optional{identity} : std::nullopt;
  m_plPeakDetectionSettingsGeneration = settingsGeneration;
}

bool CLinuxRendererGL::RenderWithLibplacebo(int index,
                                            CPictureBuffer& buf,
                                            CYuvPlane (&planes)[YuvImage::MAX_PLANES])
{
  m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::SOURCE_IMPORT_FAILURE;
  m_lastColorExecutionReason =
      KODI::VIDEO::RENDERER::ColorExecutionReason::SOURCE_TEXTURE_WRAP_FAILED;
  m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::SOURCE_TEXTURE_WRAP;

  pl_gpu gpu = m_plQualifiedGpu;
  pl_renderer renderer = m_plQualifiedRenderer;
  if (!buf.colorRequest)
  {
    auto* winSystem = dynamic_cast<KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL*>(
        CServiceBroker::GetWinSystem());
    if (!winSystem)
      return false;
    gpu = winSystem->GetPlaceboGpu();
    renderer = winSystem->GetPlaceboRenderer();
  }

  if (!gpu)
  {
    CLog::Log(LOGERROR, "LIBPLACEBO: no GPU available");
    return false;
  }

  if (!renderer)
  {
    CLog::Log(LOGERROR, "LIBPLACEBO: no renderer available");
    return false;
  }

  static bool loggedMissingPlane = false;

  pl_tex wrapped[3] = {};
  bool rendered = false;
  const int sourcePlanes = buf.colorRequest ? buf.colorRequest->importedLayout.importedTextureCount
                                            : GetLibplaceboSourcePlanes();

  // Always render the current source frame. VAAPI may reuse GL texture IDs for new content.

  for (int p = 0; p < sourcePlanes; ++p)
  {
    const CYuvPlane& plane = planes[p];
    if (!plane.id || !plane.texwidth || !plane.texheight)
    {
      if (!loggedMissingPlane)
      {
        CLog::Log(LOGERROR, "LIBPLACEBO: missing plane {} id={} texwidth={} texheight={}", p,
                  plane.id, plane.texwidth, plane.texheight);
        loggedMissingPlane = true;
      }
      continue;
    }

    const bool highBitDepth = buf.m_srcBits > 8;
    const uint8_t components = buf.colorRequest
                                   ? buf.colorRequest->importedLayout.planes[p].componentCount
                                   : static_cast<uint8_t>(sourcePlanes == 2 && p == 1 ? 2 : 1);
    const GLint iformat = components >= 3   ? (highBitDepth ? GL_RGBA16 : GL_RGBA8)
                          : components == 2 ? (highBitDepth ? GL_RG16 : GL_RG8)
                                            : (highBitDepth ? GL_R16 : GL_R8);

    pl_opengl_wrap_params params = {};
    params.texture = plane.id;
    params.framebuffer = 0;
    params.width = plane.texwidth;
    params.height = plane.texheight;
    params.depth = 0;
    params.target = m_textureTarget;
    params.iformat = iformat;

    while (glGetError() != GL_NO_ERROR)
    {
    }

    wrapped[p] = pl_opengl_wrap(gpu, &params);

    if (!wrapped[p])
    {
      const GLenum sourceWrapError = glGetError();
      CLog::Log(LOGERROR,
                "LIBPLACEBO: source plane {} wrap FAILED texture={} size={}x{} target={:#x} "
                "iformat={:#x} sourcePlanes={} srcBits={} wrapError={:#x}",
                p, params.texture, params.width, params.height, params.target, params.iformat,
                sourcePlanes, buf.m_srcBits, sourceWrapError);

      while (glGetError() != GL_NO_ERROR)
      {
      }

      wrapped[p] = pl_opengl_wrap(gpu, &params);

      if (!wrapped[p])
      {
        const GLenum sourceRetryError = glGetError();
        CLog::Log(LOGERROR, "LIBPLACEBO: source plane {} retry wrap FAILED wrapError={:#x}", p,
                  sourceRetryError);
      }
    }
  }

  const bool haveSourcePlanes =
      sourcePlanes == 2 ? wrapped[0] && wrapped[1] : wrapped[0] && wrapped[1] && wrapped[2];

  if (haveSourcePlanes)
  {
    pl_frame image = {};
    KODI::VIDEO::RENDERER::CQualifiedLinuxColorTranslation qualifiedTranslation;
    if (buf.colorRequest)
    {
      const auto& request = *buf.colorRequest;
      KODI::VIDEO::VideoColorBackendLayout backend{
          request.source.layout.kind,
          static_cast<uint8_t>(sourcePlanes),
          request.importedLayout.libplaceboPlaneCount,
          {{{static_cast<uint32_t>(planes[0].texwidth), static_cast<uint32_t>(planes[0].texheight),
             request.importedLayout.planes[0].componentCount},
            {static_cast<uint32_t>(planes[1].texwidth), static_cast<uint32_t>(planes[1].texheight),
             request.importedLayout.planes[1].componentCount},
            {static_cast<uint32_t>(planes[2].texwidth), static_cast<uint32_t>(planes[2].texheight),
             request.importedLayout.planes[2].componentCount}}},
          static_cast<uint8_t>(buf.m_srcTextureBits),
          static_cast<uint8_t>(buf.m_srcTextureBits > 8 ? 16 : 8),
          static_cast<uint8_t>(GetLibplaceboBitShift(buf))};
      const KODI::VIDEO::RENDERER::LinuxColorTranslationInput input{
          request, backend, {wrapped[0], wrapped[1], wrapped[2]}, UseLibplaceboVUChroma()};
      const auto translationResult = qualifiedTranslation.Build(input);
      if (!translationResult.success)
      {
        m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::METADATA_MAPPING_FAILURE;
        m_lastColorExecutionReason = translationResult.reason;
        m_lastColorExecutionStage = translationResult.stage;
        for (pl_tex& tex : wrapped)
          if (tex)
            pl_tex_destroy(gpu, &tex);
        return false;
      }
      image = qualifiedTranslation.SourceFrame();
    }
    else if (!BuildLibplaceboSourceFrame(buf, planes, wrapped, image))
    {
      m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::METADATA_MAPPING_FAILURE;
      for (pl_tex& tex : wrapped)
        if (tex)
          pl_tex_destroy(gpu, &tex);
      return false;
    }

    if (!buf.colorRequest)
      image.crop = {0.0f, 0.0f, static_cast<float>(planes[0].texwidth),
                    static_cast<float>(planes[0].texheight)};

    GLint oldFbo = 0;
    GLint oldTexture = 0;
    GLint oldActiveTexture = 0;
    GLint oldVao = 0;
    GLint oldArrayBuffer = 0;
    GLint oldElementArrayBuffer = 0;

    GLint oldTex0 = 0;
    GLint oldTex1 = 0;
    GLint oldTex2 = 0;

    glGetIntegerv(GL_ACTIVE_TEXTURE, &oldActiveTexture);

    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex0);

    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex1);

    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTex2);

    glActiveTexture(oldActiveTexture);

    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTexture);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &oldActiveTexture);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &oldVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &oldArrayBuffer);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &oldElementArrayBuffer);

    GLuint& targetTex = m_plTargetTex[index];
    GLuint& targetFbo = m_plTargetFbo[index];

    const int targetWidth =
        buf.colorRequest ? buf.colorRequest->source.layout.visibleWidth : planes[0].texwidth;
    const int targetHeight =
        buf.colorRequest ? buf.colorRequest->source.layout.visibleHeight : planes[0].texheight;
    const bool newPhysicalLifetime =
        !targetTex || !targetFbo || m_plTargetWidth[index] != targetWidth ||
        m_plTargetHeight[index] != targetHeight;
    const bool producerLifetimeReady =
        !buf.colorRequest || !newPhysicalLifetime ||
        BeginOutputPreparationRenderTargetLifetime(buf.colorRequest->desiredOutput.encoding);

    if (!targetTex)
      glGenTextures(1, &targetTex);
    if (!targetTex)
    {
      m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
      m_lastColorExecutionReason =
          KODI::VIDEO::RENDERER::ColorExecutionReason::TARGET_TEXTURE_CREATE_FAILED;
      m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_TEXTURE;
    }

    while (glGetError() != GL_NO_ERROR)
    {
    }

    glBindTexture(GL_TEXTURE_2D, targetTex);

    if (m_plTargetWidth[index] != targetWidth || m_plTargetHeight[index] != targetHeight)
    {

      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, targetWidth, targetHeight, 0, GL_RGBA,
                   GL_HALF_FLOAT, nullptr);

      m_plTargetWidth[index] = targetWidth;
      m_plTargetHeight[index] = targetHeight;
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    if (!targetFbo)
      glGenFramebuffers(1, &targetFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, targetFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, targetTex, 0);

    const GLenum fboStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (fboStatus == GL_FRAMEBUFFER_COMPLETE)
    {
      while (glGetError() != GL_NO_ERROR)
      {
      }

      pl_opengl_wrap_params targetParams = {};
      targetParams.texture = targetTex;
      targetParams.framebuffer = targetFbo;
      targetParams.width = targetWidth;
      targetParams.height = targetHeight;
      targetParams.depth = 0;
      targetParams.target = GL_TEXTURE_2D;
      targetParams.iformat = GL_RGBA16F;

      pl_tex targetWrapped = pl_opengl_wrap(gpu, &targetParams);

      if (targetWrapped)
      {
        pl_frame target = {};
        if (buf.colorRequest)
        {
          qualifiedTranslation.BindTargetTexture(targetWrapped);
          target = qualifiedTranslation.TargetFrame();
        }
        else if (!BuildLibplaceboTargetFrame(buf, planes, targetWrapped, target))
        {
          m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::METADATA_MAPPING_FAILURE;
          m_lastColorExecutionReason =
              KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_OUTPUT_STATE;
          m_lastColorExecutionStage =
              KODI::VIDEO::RENDERER::ColorExecutionStage::SOURCE_TRANSLATION;
          pl_tex_destroy(gpu, &targetWrapped);
          goto restore;
        }

        if (buf.colorRequest && !producerLifetimeReady)
        {
          m_lastColorRenderFailure =
              KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
          m_lastColorExecutionReason =
              KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_OUTPUT_STATE;
          m_lastColorExecutionStage =
              KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_SELECTION;
          pl_tex_destroy(gpu, &targetWrapped);
          goto restore;
        }

        GLint beforeProgram = 0;
        GLint beforeVao = 0;
        GLint beforeArrayBuffer = 0;
        GLint beforeElementArrayBuffer = 0;
        GLint beforeFramebuffer = 0;
        GLint beforeViewport[4] = {};
        GLboolean beforeBlend = GL_FALSE;

        glGetIntegerv(GL_CURRENT_PROGRAM, &beforeProgram);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &beforeVao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &beforeArrayBuffer);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &beforeElementArrayBuffer);
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &beforeFramebuffer);
        glGetIntegerv(GL_VIEWPORT, beforeViewport);
        beforeBlend = glIsEnabled(GL_BLEND);

        pl_render_params params =
            buf.colorRequest ? qualifiedTranslation.RenderParameters() : pl_render_default_params;
        params.skip_target_clearing = true;
        // Compatibility rendering has no policy-qualified request. Keep its
        // defensive disablement; qualified rendering uses the translation's
        // owned parameters directly through CQualifiedLinuxColorTranslation.
        if (!buf.colorRequest)
          params.peak_detect_params = nullptr;

        // The window-system libplacebo renderer is shared across embedded
        // renderer lifetimes. Preserve temporal peak history only for exact
        // consecutive source/settings generations; reset it before a seek,
        // source replacement, or peak-mode transition reaches pl_render_image.
        PreparePeakDetectionTemporalState(renderer, buf.colorRequest, buf.identity,
                                          params.peak_detect_params != nullptr);

        LogColorSpaceContract(buf, image, target, qualifiedTranslation.DolbyVisionAttached(),
                              qualifiedTranslation.ReshapeHash(),
                              qualifiedTranslation.ColorMapFunction());
        const bool renderOk = buf.colorRequest
                                  ? qualifiedTranslation.Render(renderer)
                                  : pl_render_image(renderer, &image, &target, &params);

        if (!renderOk)
        {
          m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::RENDER_FAILURE;
          m_lastColorExecutionReason =
              KODI::VIDEO::RENDERER::ColorExecutionReason::PL_RENDER_IMAGE_FAILED;
          m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::LIBPLACEBO_RENDER;
          CLog::Log(LOGERROR, "LIBPLACEBO: pl_render_image failed");
        }

        rendered = renderOk;

        if (renderOk)
        {
          m_plTargetSourcePlanes[index] = sourcePlanes;
          m_plTargetSourceTex[index][0] = planes[0].id;
          m_plTargetSourceTex[index][1] = planes[1].id;
          m_plTargetSourceTex[index][2] = sourcePlanes >= 3 ? planes[2].id : 0;
        }

        // Restore Kodi GL state after libplacebo render
        glUseProgram(beforeProgram);
        glBindVertexArray(beforeVao);
        glBindBuffer(GL_ARRAY_BUFFER, beforeArrayBuffer);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, beforeElementArrayBuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, beforeFramebuffer);
        glViewport(beforeViewport[0], beforeViewport[1], beforeViewport[2], beforeViewport[3]);

        if (beforeBlend == GL_TRUE)
          glEnable(GL_BLEND);
        else
          glDisable(GL_BLEND);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, oldTex0);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, oldTex1);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, oldTex2);

        glActiveTexture(oldActiveTexture);

        pl_tex_destroy(gpu, &targetWrapped);
      }
      else
      {
        m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
        m_lastColorExecutionReason =
            KODI::VIDEO::RENDERER::ColorExecutionReason::TARGET_TEXTURE_WRAP_FAILED;
        m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_TEXTURE_WRAP;
        CLog::Log(LOGERROR, "LIBPLACEBO: target wrap FAILED");
      }
    }
    else
    {
      m_lastColorRenderFailure = KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
      m_lastColorExecutionReason = KODI::VIDEO::RENDERER::ColorExecutionReason::TARGET_FBO_FAILED;
      m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_FBO;
      CLog::Log(LOGERROR, "LIBPLACEBO: target FBO incomplete status={:#x}", fboStatus);
    }

  restore:
    glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);
    glBindVertexArray(oldVao);
    glBindBuffer(GL_ARRAY_BUFFER, oldArrayBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, oldElementArrayBuffer);
    glActiveTexture(oldActiveTexture);
    glBindTexture(GL_TEXTURE_2D, oldTexture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, oldTex0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, oldTex1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, oldTex2);
    glActiveTexture(oldActiveTexture);
  }

  for (pl_tex& tex : wrapped)
  {
    if (tex)
      pl_tex_destroy(gpu, &tex);
  }
  return rendered;
}

KODI::VIDEO::VideoColorRenderResult CLinuxRendererGL::ExecuteColorRenderRequest(
    int index, CPictureBuffer& buf, CYuvPlane (&planes)[YuvImage::MAX_PLANES])
{
  const auto request = *buf.colorRequest;
  const auto result = [&](KODI::VIDEO::VideoColorRenderStatus status)
  {
    if (request.processing.dolbyVisionReshape == KODI::VIDEO::DolbyVisionReshapeMode::REQUIRED &&
        status != KODI::VIDEO::VideoColorRenderStatus::SUCCESS)
      status = KODI::VIDEO::VideoColorRenderStatus::UNSUPPORTED_MANDATORY_PROCESSING;
    return KODI::VIDEO::MakeVideoColorRenderResult(request, status);
  };

  if (request.processing.path == KODI::VIDEO::ProcessingPath::NATIVE_PLATFORM ||
      request.desiredOutput.encoding == KODI::VIDEO::OutputEncoding::NATIVE_DOLBY_VISION ||
      request.desiredOutput.encoding == KODI::VIDEO::OutputEncoding::HLG_BT2020 ||
      request.processing.dynamicMetadata == KODI::VIDEO::DynamicMetadataMode::NATIVE_OUTPUT ||
      request.processing.colorMap.toneMapMethod == KODI::VIDEO::VideoToneMapMethod::ACES ||
      (request.processing.colorMap.toneMapMethod == KODI::VIDEO::VideoToneMapMethod::HABLE &&
       request.processing.colorMap.toneMapParameter != 1.0) ||
      (request.processing.colorMap.toneMapMethod == KODI::VIDEO::VideoToneMapMethod::REINHARD &&
       request.processing.colorMap.toneMapParameter >= 1.0))
  {
    m_lastColorExecutionReason =
        KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_PROCESSING_STATE;
    m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::SOURCE_VALIDATION;
    return result(KODI::VIDEO::VideoColorRenderStatus::METADATA_MAPPING_FAILURE);
  }

  const int sourcePlanes = request.importedLayout.importedTextureCount;
  KODI::VIDEO::VideoColorBackendLayout backend{
      request.source.layout.kind,
      static_cast<uint8_t>(sourcePlanes),
      request.importedLayout.libplaceboPlaneCount,
      {{{static_cast<uint32_t>(planes[0].texwidth), static_cast<uint32_t>(planes[0].texheight),
         request.importedLayout.planes[0].componentCount},
        {static_cast<uint32_t>(planes[1].texwidth), static_cast<uint32_t>(planes[1].texheight),
         request.importedLayout.planes[1].componentCount},
        {static_cast<uint32_t>(planes[2].texwidth), static_cast<uint32_t>(planes[2].texheight),
         request.importedLayout.planes[2].componentCount}}},
      static_cast<uint8_t>(buf.m_srcTextureBits),
      static_cast<uint8_t>(buf.m_srcTextureBits > 8 ? 16 : 8),
      static_cast<uint8_t>(GetLibplaceboBitShift(buf))};
  KODI::VIDEO::VideoColorCropRectangle crop;
  if (!KODI::VIDEO::ResolveVideoColorCrop(request, backend, crop))
  {
    if (backend.kind != request.source.layout.kind)
      m_lastColorExecutionReason =
          KODI::VIDEO::RENDERER::ColorExecutionReason::BACKEND_LAYOUT_MISMATCH;
    else if (backend.importedTextureCount != request.importedLayout.importedTextureCount ||
             backend.libplaceboPlaneCount != request.importedLayout.libplaceboPlaneCount)
      m_lastColorExecutionReason =
          KODI::VIDEO::RENDERER::ColorExecutionReason::PLANE_COUNT_MISMATCH;
    else if (backend.sampleDepth != request.importedLayout.packing.sampleDepth ||
             backend.storageDepth != request.importedLayout.packing.storageDepth ||
             backend.bitShift != request.importedLayout.packing.bitShift)
      m_lastColorExecutionReason = KODI::VIDEO::RENDERER::ColorExecutionReason::PACKING_MISMATCH;
    else if (backend.planes[0].width < request.source.layout.decodedWidth ||
             backend.planes[0].height < request.source.layout.decodedHeight)
      m_lastColorExecutionReason =
          KODI::VIDEO::RENDERER::ColorExecutionReason::LUMA_ALLOCATION_TOO_SMALL;
    else
      m_lastColorExecutionReason = KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_CROP;
    m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::CROP_VALIDATION;
    return result(KODI::VIDEO::VideoColorRenderStatus::SOURCE_IMPORT_FAILURE);
  }

  const KODI::VIDEO::VideoColorTargetCacheKey key{request.handle,
                                                  request.identity,
                                                  request.source.layout,
                                                  request.visibleCrop,
                                                  request.processing,
                                                  request.desiredOutput,
                                                  request.rendererGeneration,
                                                  request.rendererExecutionGeneration,
                                                  request.displayGeneration,
                                                  request.settingsGeneration,
                                                  m_plExecutionContextGeneration,
                                                  request.source.layout.visibleWidth,
                                                  request.source.layout.visibleHeight,
                                                  GL_RGBA16F};
  if (m_plTargetValid[index] && m_plTargetCacheKey[index] &&
      KODI::VIDEO::HasSameVideoColorTargetCacheKey(*m_plTargetCacheKey[index], key))
  {
    LogColorCache(buf, KODI::VIDEO::RENDERER::ColorCacheEvent::REUSE_FIRST, "none");
    return result(buf.colorRenderResult &&
                          buf.colorRenderResult->status ==
                              KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED
                      ? KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED
                      : KODI::VIDEO::VideoColorRenderStatus::SUCCESS);
  }

  const bool replacingCache = m_plTargetCacheKey[index].has_value() || m_plTargetValid[index];
  const char* cacheMismatch =
      m_plTargetCacheKey[index]
          ? KODI::VIDEO::ToString(
                KODI::VIDEO::GetVideoColorTargetCacheMismatch(*m_plTargetCacheKey[index], key))
          : "missing-key";
  if (replacingCache)
    LogColorCache(buf, KODI::VIDEO::RENDERER::ColorCacheEvent::INVALIDATE, cacheMismatch);
  m_plTargetValid[index] = false;
  m_plTargetCacheKey[index].reset();
  if (RenderWithLibplacebo(index, buf, planes))
  {
    m_plTargetValid[index] = true;
    m_plTargetGeneration[index] = request.handle.generation;
    m_plTargetCacheKey[index] = key;
    m_sourceTextureReadThisRender[index] = true;
    if (!PublishOutputPreparationRenderTargetAvailable(
            request.desiredOutput.encoding, static_cast<uint32_t>(m_plTargetWidth[index]),
            static_cast<uint32_t>(m_plTargetHeight[index])))
    {
      m_plTargetValid[index] = false;
      m_plTargetGeneration[index] = 0;
      m_plTargetCacheKey[index].reset();
      m_lastColorRenderFailure =
          KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
      m_lastColorExecutionReason =
          KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_OUTPUT_STATE;
      m_lastColorExecutionStage =
          KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_SELECTION;
      return result(m_lastColorRenderFailure);
    }
    LogColorCache(buf,
                  replacingCache ? KODI::VIDEO::RENDERER::ColorCacheEvent::REBUILD
                                 : KODI::VIDEO::RENDERER::ColorCacheEvent::CREATE,
                  replacingCache ? cacheMismatch : "none");
    return result(KODI::VIDEO::VideoColorRenderStatus::SUCCESS);
  }

  const auto failure = m_lastColorRenderFailure;
  const bool fallbackAllowed = KODI::VIDEO::IsVideoColorFallbackAllowed(request, failure);
  if (!fallbackAllowed ||
      request.processing.fallback.mode == KODI::VIDEO::VideoColorFallbackMode::LEGACY_DIRECT)
  {
    if (KODI::VIDEO::RENDERER::RecordColorFallbackDiagnostic(buf.colorDiagnostics, request, false,
                                                             false))
      CLog::Log(LOGDEBUG,
                "COLOR-FALLBACK originalStatus={} reason={} mode={} trigger={} authorised={} "
                "attempted=no succeeded=no identity={}:{}:{} handle={} generations={}/{}/{}",
                KODI::VIDEO::RENDERER::ToString(failure),
                KODI::VIDEO::RENDERER::ToString(m_lastColorExecutionReason),
                static_cast<int>(request.processing.fallback.mode),
                static_cast<unsigned int>(request.processing.fallback.allowedTriggers),
                fallbackAllowed, request.identity.epoch, request.identity.sequence,
                request.identity.timelineGeneration, request.handle.ToString(),
                request.rendererGeneration, request.displayGeneration, request.settingsGeneration);
    return result(failure);
  }

  auto fallbackRequest = request;
  if (request.processing.fallback.mode == KODI::VIDEO::VideoColorFallbackMode::COMPATIBLE_DV_BASE)
  {
    fallbackRequest.processing.dolbyVisionReshape =
        KODI::VIDEO::DolbyVisionReshapeMode::OPTIONAL_SKIP;
    fallbackRequest.processing.dynamicMetadata = KODI::VIDEO::DynamicMetadataMode::NONE;
  }
  else if (request.processing.fallback.mode == KODI::VIDEO::VideoColorFallbackMode::STATIC_HDR10)
    fallbackRequest.processing.dynamicMetadata = KODI::VIDEO::DynamicMetadataMode::NONE;
  else
  {
    m_lastColorExecutionReason =
        KODI::VIDEO::RENDERER::ColorExecutionReason::FALLBACK_NOT_AUTHORIZED;
    m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::FALLBACK_CLASSIFICATION;
    return result(failure);
  }

  buf.colorRequest = fallbackRequest;
  const bool fallbackSucceeded = RenderWithLibplacebo(index, buf, planes);
  buf.colorRequest = request;
  if (!fallbackSucceeded)
  {
    if (KODI::VIDEO::RENDERER::RecordColorFallbackDiagnostic(buf.colorDiagnostics, request, true,
                                                             false))
      CLog::Log(LOGWARNING,
                "COLOR-FALLBACK originalStatus={} reason={} mode={} trigger={} authorised=yes "
                "attempted=yes succeeded=no identity={}:{}:{} handle={} generations={}/{}/{}",
                KODI::VIDEO::RENDERER::ToString(failure),
                KODI::VIDEO::RENDERER::ToString(m_lastColorExecutionReason),
                static_cast<int>(request.processing.fallback.mode),
                static_cast<unsigned int>(request.processing.fallback.allowedTriggers),
                request.identity.epoch, request.identity.sequence,
                request.identity.timelineGeneration, request.handle.ToString(),
                request.rendererGeneration, request.displayGeneration, request.settingsGeneration);
    m_lastColorExecutionReason = KODI::VIDEO::RENDERER::ColorExecutionReason::FALLBACK_FAILED;
    m_lastColorExecutionStage = KODI::VIDEO::RENDERER::ColorExecutionStage::FALLBACK_EXECUTION;
    return result(m_lastColorRenderFailure);
  }

  m_plTargetValid[index] = true;
  m_plTargetGeneration[index] = request.handle.generation;
  m_plTargetCacheKey[index] = key;
  m_sourceTextureReadThisRender[index] = true;
  if (!PublishOutputPreparationRenderTargetAvailable(
          request.desiredOutput.encoding, static_cast<uint32_t>(m_plTargetWidth[index]),
          static_cast<uint32_t>(m_plTargetHeight[index])))
  {
    m_plTargetValid[index] = false;
    m_plTargetGeneration[index] = 0;
    m_plTargetCacheKey[index].reset();
    m_lastColorRenderFailure =
        KODI::VIDEO::VideoColorRenderStatus::TARGET_RESOURCE_FAILURE;
    m_lastColorExecutionReason =
        KODI::VIDEO::RENDERER::ColorExecutionReason::INVALID_OUTPUT_STATE;
    m_lastColorExecutionStage =
        KODI::VIDEO::RENDERER::ColorExecutionStage::TARGET_SELECTION;
    return result(m_lastColorRenderFailure);
  }
  if (KODI::VIDEO::RENDERER::RecordColorFallbackDiagnostic(buf.colorDiagnostics, request, true,
                                                           true))
    CLog::Log(LOGDEBUG,
              "COLOR-FALLBACK originalStatus={} reason={} mode={} trigger={} authorised=yes "
              "attempted=yes succeeded=yes identity={}:{}:{} handle={} generations={}/{}/{}",
              KODI::VIDEO::RENDERER::ToString(failure),
              KODI::VIDEO::RENDERER::ToString(m_lastColorExecutionReason),
              static_cast<int>(request.processing.fallback.mode),
              static_cast<unsigned int>(request.processing.fallback.allowedTriggers),
              request.identity.epoch, request.identity.sequence,
              request.identity.timelineGeneration, request.handle.ToString(),
              request.rendererGeneration, request.displayGeneration, request.settingsGeneration);
  return result(KODI::VIDEO::VideoColorRenderStatus::SAFE_FALLBACK_USED);
}
#endif

CRenderCapture* CLinuxRendererGL::GetRenderCapture()
{
  return new CRenderCaptureGL;
}
