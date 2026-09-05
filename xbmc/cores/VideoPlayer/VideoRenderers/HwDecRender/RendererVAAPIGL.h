/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VaapiEGL.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"

#include <memory>

namespace VAAPI
{
class IVaapiWinSystem;
}

class CRendererVAAPIGL : public CLinuxRendererGL
{
public:
  CRendererVAAPIGL();
  ~CRendererVAAPIGL() override;

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static void Register(VAAPI::IVaapiWinSystem *winSystem, VADisplay vaDpy, EGLDisplay eglDisplay, bool &general, bool &deepColor);

  bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
  }

  // Player functions
  bool ConfigChanged(const VideoPicture &picture) override;
  void ReleaseBuffer(int idx) override;
  bool ReleaseBuffer(int idx, uint64_t generation) override;
  bool HasBufferOwnership(int idx) override;
  bool HasBufferOwnership(int idx, uint64_t generation) override;
  RendererReleaseStatus TryReleaseBuffer(
      const RenderFrameHandle& handle) override;
  RendererFlushResult FlushWithDisposition(bool saveBuffers) override;

  // Feature support
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

protected:
  KODI::VIDEO::VideoColorImportedLayout GetColorImportedLayout(
      const VideoPicture& picture) const override;
#ifdef HAVE_LIBPLACEBO
  bool UseLibplaceboVUChroma() const override { return false; }
  int GetLibplaceboSourcePlanes() const override { return 2; }
  int GetLibplaceboBitShift(const CPictureBuffer& /*buf*/) const override
  {
    switch (m_vaapiFourcc)
    {
      case VA_FOURCC_P010:
        return 6;
      case VA_FOURCC_P012:
        return 4;
      default:
        return 0;
    }
  }
#endif

  bool LoadShadersHook() override;
  bool RenderHook(int idx) override;
  void AfterRenderHook(int idx, uint64_t generation) override;

  // textures
  bool UploadTexture(int index) override;
  void DeleteTexture(int index) override;
  bool CreateTexture(int index) override;

  EShaderFormat GetShaderFormat() override;

  bool m_isVAAPIBuffer = true;
  VAAPI::CVaapiTexturePool m_texturePool;
  VAAPI::CVaapiTexture* m_vaapiTextures[NUM_BUFFERS]{};
  unsigned int m_vaapiFourcc = 0;
  GLsync m_fences[NUM_BUFFERS];
  uint64_t m_fenceGenerations[NUM_BUFFERS]{};
  static VAAPI::IVaapiWinSystem *m_pWinSystem;
};
