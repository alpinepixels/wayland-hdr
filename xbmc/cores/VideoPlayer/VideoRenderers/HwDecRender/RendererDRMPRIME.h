/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

class CVideoBuffer;
class CVideoLayerBridgeDRMPRIME;

class CRendererDRMPRIME : public CBaseRenderer
{
public:
  CRendererDRMPRIME() = default;
  ~CRendererDRMPRIME() override;

  // Registration
  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static void Register();

  // Player functions
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture& picture,
                                              const RenderFrameHandle& handle) override;
  void UnInit() override {}
  RendererFlushResult FlushWithDisposition(const RenderFlushRequest& request) override;
  RendererFlushResult FlushWithDisposition(bool saveBuffers) override;
  void ReleaseBuffer(int idx) override;
  bool ReleaseBuffer(const RenderFrameHandle& handle) override;
  bool NeedBuffer(int idx) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
  bool IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                const VideoPictureIdentity& identity) const override;
  bool IsGuiLayer() override { return false; }
  bool CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                         KODI::RENDERING::CAPTURE::CaptureResult& result) override;
  CRenderInfo GetRenderInfo() override;
  void Update() override;
  void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void RenderUpdate(const RenderFrameHandle& handle,
                    const RenderFrameHandle& handle2,
                    bool clear,
                    unsigned int flags,
                    unsigned int alpha) override;
  bool RenderCapture(int index, CRenderCapture* capture) override;
  bool ConfigChanged(const VideoPicture& picture) override;

  // Feature support
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

protected:
  void ManageRenderArea() override;

private:
  bool m_bConfigured = false;
  RenderFrameHandle m_lastRenderBuffer;
  CRect m_planeDestRect;

  std::shared_ptr<CVideoLayerBridgeDRMPRIME> m_videoLayerBridge;

  struct BUFFER
  {
    CVideoBuffer* videoBuffer = nullptr;
    VideoPictureIdentity identity;
    uint64_t sourcePacketSequence{0};
    uint64_t generation{0};
  } m_buffers[NUM_BUFFERS];
};
