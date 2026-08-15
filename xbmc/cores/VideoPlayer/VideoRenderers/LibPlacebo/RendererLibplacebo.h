/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboRenderCore.h"
#include "RendererSlots.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

#include <memory>

/*!\brief Non-selected, fail-closed shell for the standalone libplacebo renderer. */
class CRendererLibplacebo final : public CBaseRenderer
{
public:
  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static bool Register();

  explicit CRendererLibplacebo(std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend> backend,
                               KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi rendererApi = {});
  ~CRendererLibplacebo() override;

  CRendererLibplacebo(const CRendererLibplacebo&) = delete;
  CRendererLibplacebo& operator=(const CRendererLibplacebo&) = delete;

  [[nodiscard]] bool InitializeLibplacebo();
  [[nodiscard]] bool IsLibplaceboInitialized() const { return m_initialized; }
  [[nodiscard]] bool IsRendererSlotOwnershipInitialized() const { return m_slots != nullptr; }
  [[nodiscard]] uint64_t BoundRendererExecutionGenerationForFutureComposition() const
  {
    return m_boundRendererExecutionGeneration;
  }

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override;
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void AddVideoPicture(const VideoPicture& picture, const RenderFrameHandle& handle) override;
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture& picture,
                                              const RenderFrameHandle& handle) override;
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) override;
  KODI::VIDEO::RendererQualifiedExecutionCapability GetQualifiedExecutionCapability()
      const override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const override;
  RendererSubmissionCapacity GetSubmissionCapacity() const override;
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override;
  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  bool IsPictureIdentityCurrent(int index, const VideoPictureIdentity& identity) const override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  RendererFlushResult FlushWithDisposition(const RenderFlushRequest& request) override;
  void ReleaseBuffer(int index) override;
  bool ReleaseBuffer(int index, uint64_t generation) override;
  bool ReleaseBuffer(const RenderFrameHandle& handle) override;
  bool NeedBuffer(int index) override;
  bool HasBufferOwnership(int index) override;
  bool HasBufferOwnership(int index, uint64_t generation) override;
  bool HasBufferOwnership(const RenderFrameHandle& handle) override;
  void RetireFrame(const RenderFrameHandle& handle, RendererRetirementReason reason) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
  bool IsGuiLayer() override;
  bool HasVideoPlane() override;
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
  bool RenderCapture(const RenderFrameHandle& handle, CRenderCapture* capture) override;
  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

private:
  [[nodiscard]] RendererExecutionBindStatus OnRendererExecutionGenerationBound(
      uint64_t generation) noexcept override;

  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend> m_backend;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore> m_core;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots> m_slots;
  KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi m_rendererApi;
  bool m_initialized{false};
  bool m_backendShutdown{false};
  uint64_t m_boundRendererExecutionGeneration{};
};
