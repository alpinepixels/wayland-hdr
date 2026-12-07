/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboBackendBundle.h"
#include "LibplaceboRenderCore.h"
#include "LibplaceboRendererCapability.h"
#include "LibplaceboResourcePreparationOwner.h"
#include "LibplaceboResourceQualification.h"
#include "RendererSlots.h"
#include "StandaloneVideoRenderExtent.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"

#include <cstdint>
#include <memory>

namespace KODI::WINDOWING::WAYLAND
{
class IOpenGLContextRetirementObserver;
}

enum class StandaloneLibplaceboLifecycle
{
  UNCONFIGURED,
  PREPARED_CONTEXT,
  EXECUTION_QUALIFIED,
  RETIRING,
  CONTAINED,
};

/*!\brief Non-selected, fail-closed shell for the standalone libplacebo renderer. */
class CRendererLibplacebo final : public CBaseRenderer
{
public:
  // Defined privately in the implementation; exposed only for the typed
  // Wayland retirement observer's weak lifetime reference.
  struct StandaloneGraph;

  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static bool Register();

  explicit CRendererLibplacebo(std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend> backend,
                               KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi rendererApi = {});
  ~CRendererLibplacebo() override;

  CRendererLibplacebo(const CRendererLibplacebo&) = delete;
  CRendererLibplacebo& operator=(const CRendererLibplacebo&) = delete;

  [[nodiscard]] bool InitializeLibplacebo();
  [[nodiscard]] bool IsLibplaceboInitialized() const { return m_initialized; }
  [[nodiscard]] std::optional<KODI::VIDEO::RendererCapabilitySnapshot>
  GetRendererCapabilitySnapshot() const;
  [[nodiscard]] std::optional<KODI::VIDEO::RendererOperationQualification>
  QualifyRendererOperation(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboResourceQualificationRequest& request) const;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence
  PrepareResourceForQualification(
      std::shared_ptr<const VideoPicture> picture,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity);
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus CommitPreparedResource(
      const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity);
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus RetirePreparedResource();
  [[nodiscard]] bool IsRendererSlotOwnershipInitialized() const { return m_slots != nullptr; }
  [[nodiscard]] uint64_t BoundRendererExecutionGenerationForFutureComposition() const
  {
    return m_boundRendererExecutionGeneration;
  }
  [[nodiscard]] StandaloneLibplaceboLifecycle Lifecycle() const { return m_lifecycle; }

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
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution) override;
  KODI::VIDEO::RendererQualifiedExecutionCapability GetQualifiedExecutionCapability()
      const override;
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const override;
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::QualifiedVideoExecution& execution) const override;
  RendererSubmissionCapacity GetSubmissionCapacity() const override;
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override;
  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override
  {
    PrepareQualifiedOutputRenderTarget(handle, 0);
  }
  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle,
                                          uint32_t fieldFlags) override;
  KODI::VIDEO::PresentationTargetRealizationParticipantObservation
  GetPresentationTargetRealizationObservation() const override;
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
  GetPresentationTargetRealizationBinding() const override;
  std::vector<KODI::VIDEO::PresentationTargetRealizationBinding>
  GetPresentationTargetRealizationBindings() const override;
  KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
  RequestPresentationTargetRealizationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity) override;
  KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult
  RetirePresentationTargetRealizationForReplacement(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity) override;
  void BindPresentationTargetRealization(
      const KODI::VIDEO::PresentationTargetRealizationBinding& binding) override;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override;
  bool IsPictureIdentityCurrent(int index, const VideoPictureIdentity& identity) const override;
  bool IsPictureIdentityCurrent(const RenderFrameHandle& handle,
                                const VideoPictureIdentity& identity) const override;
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
  RendererRetirementNotificationStatus RetireFrame(
      const RenderFrameHandle& handle, RendererRetirementReason reason) override;
  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override;
  RendererPhysicalOwnershipCensus GetPhysicalOwnershipCensus() const override;
  RendererTerminalPhysicalOwnershipTransferStatus TransferTerminalPhysicalOwnership() override;
  bool IsGuiLayer() override;
  bool VideoBypassesFramebuffer() override;
  bool SupportsIndependentPlayerGuiReuse() const override;
  CRenderInfo GetRenderInfo() override;
  void Update() override;
  void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void RenderUpdate(const RenderFrameHandle& handle,
                    const RenderFrameHandle& handle2,
                    bool clear,
                    unsigned int flags,
                    unsigned int alpha) override;
  RendererFrameRealizationResult RenderUpdate(
      const RenderFrameHandle& handle,
      const RenderFrameHandle& handle2,
      bool clear,
      unsigned int flags,
      unsigned int alpha,
      const RendererPresentationAuthorization& authorization,
      const IRendererPresentationAuthorizationValidator& validator) override;
  bool RenderCapture(int index, CRenderCapture* capture) override;
  bool RenderCapture(const RenderFrameHandle& handle, CRenderCapture* capture) override;
  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

private:
  [[nodiscard]] RendererExecutionBindStatus OnRendererExecutionGenerationBound(
      uint64_t generation) noexcept override;
  void OnRendererExecutionGenerationPublished() noexcept override;
  [[nodiscard]] bool PrepareStandaloneGraph(
      const KODI::VIDEO::LIBPLACEBO::StandaloneVideoRenderExtent& videoRenderExtent);
  [[nodiscard]] RendererExecutionBindStatus PromotePreparedGraph(uint64_t generation) noexcept;
  void RetireStandaloneGraph() noexcept;

  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend> m_backend;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore> m_core;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots> m_slots;
  KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi m_rendererApi;
  bool m_initialized{false};
  bool m_backendShutdown{false};
  uint64_t m_boundRendererExecutionGeneration{};
  std::vector<KODI::VIDEO::PresentationTargetRealizationParticipantIdentity>
      m_displacedPresentationTargetTerminalities;
  std::shared_ptr<StandaloneGraph> m_graph;
  std::shared_ptr<KODI::WINDOWING::WAYLAND::IOpenGLContextRetirementObserver> m_retirementObserver;
  bool m_terminalPhysicalOwnershipTransferred{false};
  StandaloneLibplaceboLifecycle m_lifecycle{StandaloneLibplaceboLifecycle::UNCONFIGURED};
};

namespace KODI::VIDEO::LIBPLACEBO
{
[[nodiscard]] bool ProveStandaloneGraphConstruction(LibplaceboBackendBundle bundle);
}
