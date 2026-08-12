/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"
#include "WindowsColorExecution.h"
#include "windows/RendererBase.h"

#include <optional>

struct VideoPicture;
class CRenderCapture;

class CWinRenderer : public CBaseRenderer
{
public:
  CWinRenderer();
  ~CWinRenderer();

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  void Update() override;
  bool RenderCapture(int index, CRenderCapture* capture) override;

  // Player functions
  bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) override;
  void AddVideoPicture(const VideoPicture &picture, int index) override;
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture& picture,
                                              const RenderFrameHandle& handle) override;
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR;
  }
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  void UnInit() override;
  bool IsConfigured() override { return m_bConfigured; }
  RendererFlushResult FlushWithDisposition(bool saveBuffers) override;
  CRenderInfo GetRenderInfo() override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void RenderUpdate(const RenderFrameHandle& handle,
                    const RenderFrameHandle& handle2,
                    bool clear,
                    unsigned int flags,
                    unsigned int alpha) override;
  void SetBufferSize(int numBuffers) override;
  void ReleaseBuffer(int idx) override;
  bool ReleaseBuffer(const RenderFrameHandle& handle) override;
  bool NeedBuffer(int idx) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
  bool IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                const VideoPictureIdentity& identity) const override;

  // Feature support
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

  bool WantsDoublePass() override;
  bool ConfigChanged(const VideoPicture& picture) override;

  // Debug info video
  DEBUG_INFO_VIDEO GetDebugInfo(int idx) override;

  CRenderCapture* GetRenderCapture() override;

protected:
  void PreInit();
  int NextBuffer() const;
  CRendererBase* SelectRenderer(const VideoPicture &picture);
  CRect GetScreenRect() const;
  void ClearBackBuffer() const;
  void ClearBackBufferQuad() const;
  RendererSubmissionResult SubmitVideoPictureWithColorExecution(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest* colorRequest);
  void ClearWindowsColorExecution(const RenderFrameHandle& handle,
                                  const VideoPictureIdentity& identity);

  bool m_bConfigured = false;
  std::unique_ptr<CRendererBase> m_renderer;
  KODI::VIDEO::WindowsColorExecutionBindings m_colorExecutionBindings{NUM_BUFFERS};

  // RenderManager serializes SubmitColorOutputSignal() and the matching
  // SubmitVideoPicture() under m_rendererLifecycleMutex. This handoff is
  // intentionally one-shot and must never survive a submission attempt.
  std::optional<KODI::VIDEO::VideoOutputColorState> m_pendingColorOutput;

  struct BUFFER
  {
    VideoPictureIdentity identity;
    uint64_t sourcePacketSequence{0};
    uint64_t generation{0};

    // D3D work issued while rendering this exact slot generation.
    // A non-zero gpuUseGeneration requires exact query completion before
    // the renderer-owned VideoPicture reference may be released.
    uint64_t gpuUseGeneration{0};
    Microsoft::WRL::ComPtr<ID3D11Query> gpuCompletionQuery;
  } m_buffers[NUM_BUFFERS];
};
