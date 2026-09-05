/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVAAPIGL.h"

#include "../RenderFactory.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "utils/GLUtils.h"
#include "utils/log.h"

#include <memory>

using namespace VAAPI;

IVaapiWinSystem* CRendererVAAPIGL::m_pWinSystem = nullptr;

CBaseRenderer* CRendererVAAPIGL::Create(CVideoBuffer* buffer)
{
  CVaapiRenderPicture *vb = dynamic_cast<CVaapiRenderPicture*>(buffer);
  if (vb)
    return new CRendererVAAPIGL();

  return nullptr;
}

void CRendererVAAPIGL::Register(IVaapiWinSystem* winSystem,
                                VADisplay vaDpy,
                                EGLDisplay eglDisplay,
                                bool& general,
                                bool& deepColor)
{
  general = deepColor = false;

  int major_version, minor_version;
  if (vaInitialize(vaDpy, &major_version, &minor_version) != VA_STATUS_SUCCESS)
  {
    vaTerminate(vaDpy);
    return;
  }

  // Probe importable surface formats via vaExportSurfaceHandle.
  CCapabilities& caps = CDecoder::GetCaps();
  CVaapi2Texture::TestInteropFormats(vaDpy, eglDisplay, caps);

  CLog::Log(LOGDEBUG, "VAAPI EGL interop: {}", caps.ToString());

  // Bool out-params are views over caps for the OptionalsReg / WinSystem
  // boundary that still expresses capability as the general/deepColor pair.
  general = caps.Supports(AV_PIX_FMT_NV12);
  deepColor = caps.Supports(AV_PIX_FMT_P010);

  vaTerminate(vaDpy);

  if (general)
  {
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("vaapi", CRendererVAAPIGL::Create);
    m_pWinSystem = winSystem;
  }
}

CRendererVAAPIGL::CRendererVAAPIGL() = default;

CRendererVAAPIGL::~CRendererVAAPIGL()
{
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    ReleaseBuffer(i);
    DeleteTexture(i);
  }
  // renderer destruction runs on the render thread with the GL context current
  m_texturePool.ReleaseAll();
}

KODI::VIDEO::VideoColorImportedLayout CRendererVAAPIGL::GetColorImportedLayout(
    const VideoPicture& picture) const
{
  if (!m_isVAAPIBuffer)
    return CLinuxRendererGL::GetColorImportedLayout(picture);

  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12:
      return {2,
              2,
              {{{1, 0, 0}, {2, 1, 1}, {}}},
              {8, 8, 0, KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED}};
    case VA_FOURCC_P010:
      return {2,
              2,
              {{{1, 0, 0}, {2, 1, 1}, {}}},
              {10, 16, 6, KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED}};
    case VA_FOURCC_P012:
      return {2,
              2,
              {{{1, 0, 0}, {2, 1, 1}, {}}},
              {12, 16, 4, KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED}};
    case VA_FOURCC_P016:
      return {2,
              2,
              {{{1, 0, 0}, {2, 1, 1}, {}}},
              {16, 16, 0, KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED}};
    default:
      return {};
  }
}

bool CRendererVAAPIGL::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  CVaapiRenderPicture *pic = dynamic_cast<CVaapiRenderPicture*>(picture.videoBuffer);
  m_vaapiFourcc = pic->procPic.fourcc;

  if (pic->procPic.videoSurface == VA_INVALID_ID)
  {
    m_isVAAPIBuffer = false;
  }
  else
  {
    m_isVAAPIBuffer = true;

    InteropInfo interop;
    interop.textureTarget = GL_TEXTURE_2D;
    interop.eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    interop.eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    interop.glEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    interop.eglDisplay = CRendererVAAPIGL::m_pWinSystem->GetEGLDisplay();

    m_texturePool.ReleaseAll();
    m_texturePool.Init(interop);
    for (auto &tex : m_vaapiTextures)
      tex = nullptr;
  }

  for (auto &fence : m_fences)
  {
    fence = {};
  }

  return CLinuxRendererGL::Configure(picture, fps, orientation);
}

RendererFlushResult CRendererVAAPIGL::FlushWithDisposition(bool /*saveBuffers*/)
{
  // A VAAPI import is tied to the submitted picture and slot generation, so it
  // cannot be carried into a new logical lifetime. The base flush calls
  // glFinish() before dispatching ReleaseBuffer/DeleteTexture virtually.
  return CLinuxRendererGL::FlushWithDisposition(false);
}

bool CRendererVAAPIGL::ConfigChanged(const VideoPicture& picture)
{
  CVaapiRenderPicture *pic = dynamic_cast<CVaapiRenderPicture*>(picture.videoBuffer);
  if ((pic->procPic.videoSurface != VA_INVALID_ID && !m_isVAAPIBuffer) ||
      (pic->procPic.videoSurface == VA_INVALID_ID && m_isVAAPIBuffer))
    return true;

  return false;
}

bool CRendererVAAPIGL::Supports(ERENDERFEATURE feature) const
{
  return CLinuxRendererGL::Supports(feature);
}

bool CRendererVAAPIGL::Supports(ESCALINGMETHOD method) const
{
  return CLinuxRendererGL::Supports(method);
}

EShaderFormat CRendererVAAPIGL::GetShaderFormat()
{
  if (!m_isVAAPIBuffer)
    return SHADER_NV12;

  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_NV12:
    case VA_FOURCC_P010:
    case VA_FOURCC_P012:
    case VA_FOURCC_P016:
      return SHADER_NV12_RRG;
     
    default:
      CLog::Log(LOGDEBUG,
                "CRendererVAAPIGL::GetShaderFormat - unrecognized fourcc: {:#x}",
                m_vaapiFourcc);
      return SHADER_NV12;
  }
}

bool CRendererVAAPIGL::LoadShadersHook()
{
  return false;
}

bool CRendererVAAPIGL::RenderHook(int idx)
{
  return false;
}

bool CRendererVAAPIGL::CreateTexture(int index)
{
  if (!m_isVAAPIBuffer)
  {
    return CreateNV12Texture(index);
  }

  CPictureBuffer &buf = m_buffers[index];
  YuvImage &im = buf.image;
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[0];

  DeleteTexture(index);

  memset(&im, 0, sizeof(im));
  memset(&planes, 0, sizeof(CYuvPlane[YuvImage::MAX_PLANES]));
  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;

  switch (m_vaapiFourcc)
  {
    case VA_FOURCC_P010:
      buf.m_srcTextureBits = 10;
      break;
    case VA_FOURCC_P012:
      buf.m_srcTextureBits = 12;
      break;
    case VA_FOURCC_P016:
      buf.m_srcTextureBits = 16;
      break;
    default:
      buf.m_srcTextureBits = 8;
      break;
  }

  planes[0].id = 1;

  return true;
}

void CRendererVAAPIGL::DeleteTexture(int index)
{
#ifdef HAVE_LIBPLACEBO
  DeleteLibplaceboTarget(index);
#endif

  if (!m_isVAAPIBuffer)
  {
    DeleteNV12Texture(index);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];
  buf.loaded = false;
  buf.fields[FIELD_FULL][0].id = 0;
  buf.fields[FIELD_FULL][1].id = 0;
  buf.fields[FIELD_FULL][2].id = 0;
}

bool CRendererVAAPIGL::UploadTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];

#ifdef HAVE_LIBPLACEBO
  if (m_plTargetValid[index] && m_plTargetTex[index] && ShouldRenderWithLibplacebo(buf))
    return true;
#endif

  CVaapiRenderPicture* pic = dynamic_cast<CVaapiRenderPicture*>(buf.videoBuffer);

  if (!pic || !pic->valid)
  {
    return false;
  }

  if (!m_isVAAPIBuffer)
  {
    if (!m_buffers[index].loaded)
    {
      YuvImage &dst = m_buffers[index].image;
      YuvImage src;
      pic->GetPlanes(src.plane);
      pic->GetStrides(src.stride);
      UnBindPbo(m_buffers[index]);
      CVideoBuffer::CopyNV12Picture(&dst, &src);
      BindPbo(m_buffers[index]);
    }
    CalculateTextureSourceRects(index, 3);
    return UploadNV12Texture(index);
  }

  m_vaapiTextures[index] = m_texturePool.Get(pic, m_vaapiTextures);
  if (!m_vaapiTextures[index])
    return false;

  const YuvImage& im = buf.image;
  CYuvPlane (&planes)[3] = buf.fields[0];

  auto size = m_vaapiTextures[index]->GetTextureSize();
  planes[0].texwidth  = size.Width();
  planes[0].texheight = size.Height();

  planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
  planes[1].texheight = planes[0].texheight >> im.cshift_y;
  planes[2].texwidth  = planes[1].texwidth;
  planes[2].texheight = planes[1].texheight;

  for (int p = 0; p < 3; p++)
  {
    planes[p].pixpertex_x = 1;
    planes[p].pixpertex_y = 1;
  }

  // set textures
  planes[0].id = m_vaapiTextures[index]->GetTextureY();
  planes[1].id = m_vaapiTextures[index]->GetTextureVU();
  planes[2].id = m_vaapiTextures[index]->GetTextureVU();

  for (int p=0; p<2; p++)
  {
    glBindTexture(m_textureTarget, planes[p].id);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glBindTexture(m_textureTarget, 0);
    VerifyGLState();
  }

  CalculateTextureSourceRects(index, 3);
  return true;
}

void CRendererVAAPIGL::AfterRenderHook(int idx, uint64_t generation)
{
  if (glIsSync(m_fences[idx]))
  {
    CLog::LogF(LOGDEBUG,
               "FRAMEOWNER FENCE_DELETE idx={} generation={}",
               idx,
               m_fenceGenerations[idx]);

    glDeleteSync(m_fences[idx]);
    m_fences[idx] = {};
  }

  m_fences[idx] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  m_fenceGenerations[idx] = generation;

  CLog::LogF(LOGDEBUG,
             "FRAMEOWNER FENCE_CREATE idx={} generation={} valid={}",
             idx,
             generation,
             glIsSync(m_fences[idx]));
}

bool CRendererVAAPIGL::HasBufferOwnership(int idx)
{
  bool busy = false;

  if (glIsSync(m_fences[idx]))
  {
    GLint state;
    GLsizei length;
    glGetSynciv(m_fences[idx], GL_SYNC_STATUS, 1, &length, &state);

    if (state == GL_SIGNALED)
    {
      glDeleteSync(m_fences[idx]);
      m_fences[idx] = {};
      m_fenceGenerations[idx] = 0;
    }
    else
    {
      busy = true;
    }
  }

  CLog::LogF(LOGDEBUG,
             "FRAMEOWNER VAAPI ownership slot={} owned={}",
             idx,
             busy);

  return busy;
}

bool CRendererVAAPIGL::HasBufferOwnership(int idx, uint64_t generation)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
  {
    CLog::LogF(LOGERROR,
               "invalid VAAPI buffer retention request index={} generation={}",
               idx,
               generation);
    return false;
  }

  const CPictureBuffer& buf = m_buffers[idx];
  if (buf.generation != generation)
  {
    CLog::LogF(LOGWARNING,
               "FRAMEOWNER VAAPI logical ownership mismatch index={} generation={} currentGeneration={}",
               idx,
               generation,
               buf.generation);
    return false;
  }

  if (!glIsSync(m_fences[idx]))
  {
    CLog::LogF(LOGDEBUG,
               "FRAMEOWNER VAAPI buffer has no GPU fence index={} generation={}",
               idx,
               generation);
    return false;
  }

  if (m_fenceGenerations[idx] != generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER VAAPI physical ownership mismatch index={} generation={} "
               "fenceGeneration={} bufferGeneration={}",
               idx, generation, m_fenceGenerations[idx], buf.generation);
    return false;
  }

  return HasBufferOwnership(idx);
}

RendererReleaseStatus CRendererVAAPIGL::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!handle.QueueIndexValid(NUM_BUFFERS) || !handle.HasGeneration())
  {
    CLog::LogF(LOGERROR, "FRAMEOWNER invalid VAAPI terminal-release handle={}", handle.ToString());
    return RendererReleaseStatus::INVALID_HANDLE;
  }

  const int idx = handle.index;
  const CPictureBuffer& buf = m_buffers[idx];

  if (buf.generation != handle.generation)
  {
    CLog::LogF(LOGERROR,
               "FRAMEOWNER stale VAAPI terminal-release handle={} currentGeneration={}",
               handle.ToString(),
               buf.generation);
    return RendererReleaseStatus::STALE_HANDLE;
  }

  if (glIsSync(m_fences[idx]))
  {
    if (m_fenceGenerations[idx] != handle.generation)
    {
      CLog::LogF(LOGERROR,
          "FRAMEOWNER VAAPI terminal-release fence mismatch handle={} "
          "fenceGeneration={} bufferGeneration={}",
                 handle.ToString(), m_fenceGenerations[idx], buf.generation);
      return RendererReleaseStatus::SYNC_ERROR;
    }

    const GLenum waitResult = glClientWaitSync(m_fences[idx], GL_SYNC_FLUSH_COMMANDS_BIT, 0);
    if (waitResult == GL_WAIT_FAILED)
      return RendererReleaseStatus::SYNC_ERROR;
    if (waitResult == GL_TIMEOUT_EXPIRED)
      return RendererReleaseStatus::PENDING;
  }
  else if (m_fenceGenerations[idx] != 0)
  {
    CLog::LogF(LOGERROR,
        "FRAMEOWNER VAAPI terminal-release missing fence handle={} "
        "fenceGeneration={}",
               handle.ToString(), m_fenceGenerations[idx]);
    return RendererReleaseStatus::SYNC_ERROR;
  }

  ReleaseBuffer(idx);
  return RendererReleaseStatus::RELEASED;
}

void CRendererVAAPIGL::ReleaseBuffer(int idx)
{
  if (glIsSync(m_fences[idx]))
  {
    glDeleteSync(m_fences[idx]);
    m_fences[idx] = {};
  }

  m_fenceGenerations[idx] = 0;

  if (m_isVAAPIBuffer)
    m_vaapiTextures[idx] = nullptr;

  CLinuxRendererGL::ReleaseBuffer(idx);
}

bool CRendererVAAPIGL::ReleaseBuffer(int idx, uint64_t generation)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
  {
    CLog::LogF(LOGERROR,
               "refusing invalid VAAPI buffer release index={} generation={}",
               idx,
               generation);
    return false;
  }

  const CPictureBuffer& buf = m_buffers[idx];
  if (buf.generation != generation)
  {
    CLog::LogF(LOGERROR,
               "refusing stale VAAPI buffer release index={} generation={} currentGeneration={}",
               idx,
               generation,
               buf.generation);
    return false;
  }

  ReleaseBuffer(idx);
  return true;
}
