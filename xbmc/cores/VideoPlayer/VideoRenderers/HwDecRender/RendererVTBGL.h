/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"


class CRendererVTB : public CLinuxRendererGL
{
public:
  CRendererVTB() = default;
  ~CRendererVTB() override;

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
  }

  // Player functions
  void ReleaseBuffer(int idx) override;
  bool NeedBuffer(int idx) override;

  RendererReleaseStatus TryReleaseBuffer(
      const RenderFrameHandle& handle) override;
protected:
  bool LoadShadersHook() override;
  void AfterRenderHook(int idx, uint64_t generation) override;
  EShaderFormat GetShaderFormat() override;

  // textures
  bool UploadTexture(int index) override;
  void DeleteTexture(int index) override;
  bool CreateTexture(int index) override;

  // VTB texture storage is rebound to the submitted frame's IOSurface and is
  // therefore generation-bound rather than reusable allocation.
  bool CanSaveBuffers() override { return false; }

  uint64_t m_fenceGenerations[NUM_BUFFERS]{};

};
