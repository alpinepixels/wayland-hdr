/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererLibplacebo.h"
#include "utils/VulkanDiagnosticControl.h"
#include "StandaloneTerminalOwnershipTransfer.h"
#include "system_gl.h"

#include "LibplaceboQualifiedColorOperation.h"
#include "LibplaceboRenderExecutor.h"
#include "LibplaceboScalerPresets.h"
#include "LibplaceboGpuStageFences.h"
#include "LibplaceboIsolatedTargetPool.h"
#include "StandaloneVideoRenderExtent.h"
#include "LibplaceboStablePresentation.h"
#include "LibplaceboFELCapability.h"
#include "LibplaceboHdr10PlusCapability.h"
#include "LibplaceboPeakDetectionCapability.h"
#include "LibplaceboPresentationLayout.h"
#include "PresentationTransaction.h"
#include "QualifiedLayeredPresentationResources.h"
#include "OpenGLLibplaceboBackendFactory.h"
#include "OpenGLLibplaceboRenderExecution.h"
#include "SoftwareFrameImporter.h"
#include "VaapiDmaBufExportAdapter.h"
#include "WaylandOpenGLLibplaceboContextAdapter.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/QualifiedLayeredSourceInputs.h"
#include "cores/VideoPlayer/VideoRenderers/PresentationCadenceTrace.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "utils/log.h"
#include "utils/GpuTelemetryStore.h"
#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <utility>

using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots;
using KODI::VIDEO::LIBPLACEBO::ILibplaceboBackend;
using KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi;
using KODI::VIDEO::LIBPLACEBO::RendererSlotShutdownStatus;

namespace
{
// FS4-B3F runtime qualification only.
//
// Default-off, process-lifetime one-shot diagnostic. It does not alter
// source truth, qualification policy, ownership, decoder state or the
// renderer's normal failure transport. It only asks the real primary
// external-resource realization boundary to report one exact import
// failure through its existing pre-GPU retirement path.
constexpr char B3F_PRIMARY_EXTERNAL_IMPORT_FAILURE_ENV[] =
    "KODI_STAGE5_DIAGNOSTIC_FS4_B3F_FAIL_PRIMARY_EXTERNAL_IMPORT_ONCE";

bool ConsumeB3FPrimaryExternalImportFailureDiagnostic() noexcept
{
  if (std::getenv(B3F_PRIMARY_EXTERNAL_IMPORT_FAILURE_ENV) == nullptr)
    return false;

  static std::atomic_bool consumed{false};
  return !consumed.exchange(true, std::memory_order_relaxed);
}

bool PeakDetectionDiagnosticsEnabled()
{
  static const bool enabled = std::getenv("KODI_STAGE5_DIAGNOSTIC_PEAK_DETECTION") != nullptr;
  return enabled;
}

bool RequiresPeakDetectionTemporalReset(RendererRetirementReason reason)
{
  return reason == RendererRetirementReason::TIMELINE_INVALIDATION ||
         reason == RendererRetirementReason::PRESENTATION_RESET ||
         reason == RendererRetirementReason::RENDERER_RECONFIGURE ||
         reason == RendererRetirementReason::SHUTDOWN;
}

constexpr uint32_t COMPLETION_CAPACITY{NUM_BUFFERS + 3};
// The bounded RenderManager slot count covers live candidates. One additional
// allocation preserves the independently drawable stable image while an old
// slot has begun retirement and a replacement is being prepared.
constexpr uint32_t STANDALONE_TARGET_POOL_CAPACITY{NUM_BUFFERS + 1};
using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;
using KODI::WINDOWING::WAYLAND::IOpenGLContextRetirementObserver;
using KODI::WINDOWING::WAYLAND::OpenGLContextLifetimeLease;
using KODI::WINDOWING::WAYLAND::OpenGLContextRetirementDisposition;
using KODI::WINDOWING::WAYLAND::OpenGLContextRetirementResult;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboPresentationCoordinator;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderExecutor;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboGpuStageFenceTrace;
using KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufExportAdapter;
using KODI::VIDEO::LIBPLACEBO::CWaylandOpenGLLibplaceboContextAdapter;
using KODI::VIDEO::LIBPLACEBO::CreateOpenGLLibplaceboBackendBundle;
using KODI::VIDEO::LIBPLACEBO::CreateOpenGLLibplaceboFelQ1ExecutionApi;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetRequest;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetStatus;
using KODI::VIDEO::LIBPLACEBO::CLibplaceboPresentationLayoutOwner;
using KODI::VIDEO::LIBPLACEBO::ILibplaceboPresentationAuthorizationValidator;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationAuthorization;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationLayoutSnapshot;
using KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationPoint;
using KODI::VIDEO::LIBPLACEBO::LibplaceboRenderSurfaceIdentity;
using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus;
using KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult;
using KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity;
using KODI::VIDEO::LIBPLACEBO::ResolveStandaloneTargetSynchronization;
using KODI::VIDEO::LIBPLACEBO::ResolveStandaloneVideoRenderExtent;
using KODI::VIDEO::LIBPLACEBO::StandaloneTargetSynchronizationRequirement;
using KODI::VIDEO::LIBPLACEBO::StandaloneTargetSynchronizationRequest;
using KODI::VIDEO::LIBPLACEBO::StandaloneVideoRenderExtent;
}

namespace
{
bool SamePresentation(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

// Standalone libplacebo performs foreign OpenGL work inside Kodi's render
// context. The whole invocation is one GL-state transaction: import/render
// code may bind private textures/FBOs/programs, but presentation must begin
// from the exact state Kodi supplied at RenderUpdate entry.
//
// Keep this guard outside the presenter. A presenter-local guard created after
// pl_render_image() would merely preserve libplacebo's final GL state and can
// therefore turn a private libplacebo target FBO into the presenter's draw
// destination. RestoreBeforePresentation() re-establishes Kodi's framebuffer
// and other caller state before the presenter snapshots anything.
class CStandaloneOpenGLInvocationStateGuard
{
public:
  CStandaloneOpenGLInvocationStateGuard()
  {
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_arrayBuffer);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &m_elementBuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_readFramebuffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_drawFramebuffer);
    glGetIntegerv(GL_VIEWPORT, m_viewport.data());
    glGetIntegerv(GL_SCISSOR_BOX, m_scissorBox.data());
    glGetIntegerv(GL_ACTIVE_TEXTURE, &m_activeTexture);

    for (std::size_t unit = 0; unit < m_texture2D.size(); ++unit)
    {
      glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture2D[unit]);
    }
    glActiveTexture(m_activeTexture);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_activeTexture2D);

    glGetIntegerv(GL_BLEND_SRC_RGB, &m_blendSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &m_blendDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &m_blendSrcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &m_blendDstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &m_blendEquationRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &m_blendEquationAlpha);
    glGetBooleanv(GL_COLOR_WRITEMASK, m_colorMask.data());
    glGetBooleanv(GL_DEPTH_WRITEMASK, &m_depthMask);
    glGetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
    m_scissor = glIsEnabled(GL_SCISSOR_TEST);
    m_blend = glIsEnabled(GL_BLEND);
    m_depth = glIsEnabled(GL_DEPTH_TEST);
    m_cull = glIsEnabled(GL_CULL_FACE);
    m_framebufferSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
  }

  ~CStandaloneOpenGLInvocationStateGuard() { Restore(); }

  void RestoreBeforePresentation() const { Restore(); }

private:
  static void SetEnabled(GLenum capability, GLboolean enabled)
  {
    if (enabled)
      glEnable(capability);
    else
      glDisable(capability);
  }

  void Restore() const
  {
    glUseProgram(m_program);
    glBindVertexArray(static_cast<GLuint>(m_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(m_arrayBuffer));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(m_elementBuffer));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(m_readFramebuffer));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(m_drawFramebuffer));
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
    glScissor(m_scissorBox[0], m_scissorBox[1], m_scissorBox[2], m_scissorBox[3]);
    SetEnabled(GL_SCISSOR_TEST, m_scissor);

    for (std::size_t unit = 0; unit < m_texture2D.size(); ++unit)
    {
      glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(unit));
      glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_texture2D[unit]));
    }
    glActiveTexture(static_cast<GLenum>(m_activeTexture));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_activeTexture2D));

    glBlendFuncSeparate(m_blendSrcRgb, m_blendDstRgb, m_blendSrcAlpha, m_blendDstAlpha);
    glBlendEquationSeparate(m_blendEquationRgb, m_blendEquationAlpha);
    SetEnabled(GL_BLEND, m_blend);
    glColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
    glDepthMask(m_depthMask);
    glDepthFunc(m_depthFunc);
    SetEnabled(GL_DEPTH_TEST, m_depth);
    SetEnabled(GL_CULL_FACE, m_cull);
    SetEnabled(GL_FRAMEBUFFER_SRGB, m_framebufferSrgb);

  }

  GLint m_program{};
  GLint m_vao{};
  GLint m_arrayBuffer{};
  GLint m_elementBuffer{};
  GLint m_readFramebuffer{};
  GLint m_drawFramebuffer{};
  GLint m_activeTexture{};
  GLint m_activeTexture2D{};
  std::array<GLint, 3> m_texture2D{};
  GLint m_blendSrcRgb{};
  GLint m_blendDstRgb{};
  GLint m_blendSrcAlpha{};
  GLint m_blendDstAlpha{};
  GLint m_blendEquationRgb{};
  GLint m_blendEquationAlpha{};
  GLint m_depthFunc{};
  std::array<GLint, 4> m_viewport{};
  std::array<GLint, 4> m_scissorBox{};
  std::array<GLboolean, 4> m_colorMask{};
  GLboolean m_depthMask{};
  GLboolean m_scissor{};
  GLboolean m_blend{};
  GLboolean m_depth{};
  GLboolean m_cull{};
  GLboolean m_framebufferSrgb{};
};

void LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason reason,
                      const RenderFrameHandle& current,
                      const RenderFrameHandle& past,
                      const VideoPictureIdentity& identity,
                      const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity* work = nullptr)
{
  if (!KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
    return;

  KODI::VIDEO::CPresentationCadenceTrace::RecordNoDraw(reason);
  const auto serials = KODI::VIDEO::CPresentationCadenceTrace::CurrentSerials();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-CADENCE video-no-draw loop={} swap={} current={} past={} work={} "
             "identity={}:{}:{} reason={}",
             serials.renderLoopSerial, serials.swapSerial, current.ToString(), past.ToString(),
             work && work->IsValid() ? work->workGeneration : 0, identity.epoch, identity.sequence,
             identity.timelineGeneration,
             KODI::VIDEO::PresentationCadenceNoDrawReasonName(reason));
}

std::optional<KODI::VIDEO::VideoImportedRepresentation> ToImportedRepresentation(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceBundle& bundle)
{
  using Kind = KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
  using ImportedKind = KODI::VIDEO::VideoImportedRepresentationKind;
  using Mapping = KODI::VIDEO::VideoImportedComponentMapping;

  ImportedKind kind = ImportedKind::UNKNOWN;
  switch (bundle.importer)
  {
    case Kind::SOFTWARE:
      kind = ImportedKind::SOFTWARE;
      break;
    case Kind::VAAPI:
      kind = ImportedKind::VAAPI;
      break;
    case Kind::EXTERNAL_IMAGE:
      kind = ImportedKind::EXTERNAL_IMAGE;
      break;
    case Kind::VULKAN_FRAME:
      return std::nullopt;
    case Kind::UNKNOWN:
      break;
  }

  KODI::VIDEO::VideoImportedRepresentation result;
  result.kind = kind;
  result.sourceLayoutKind = bundle.layout.sourceLayoutKind;
  result.decodedWidth = bundle.layout.decodedWidth;
  result.decodedHeight = bundle.layout.decodedHeight;
  result.sampleDepth = bundle.layout.sampleDepth;
  result.storageDepth = bundle.layout.storageDepth;
  result.bitShift = bundle.layout.bitShift;
  result.planes.reserve(bundle.layout.planes.size());
  for (const auto& source : bundle.layout.planes)
  {
    KODI::VIDEO::VideoImportedPlane plane{source.planeIndex, source.width, source.height,
                                          source.componentCount};
    plane.componentMapping.fill(Mapping::NONE);
    for (uint8_t index = 0; index < source.componentCount; ++index)
    {
      const int channel = source.componentMapping[index];
      if (channel == PL_CHANNEL_Y)
        plane.componentMapping[index] = Mapping::COMPONENT_0;
      else if (channel == PL_CHANNEL_CB)
        plane.componentMapping[index] = Mapping::COMPONENT_1;
      else if (channel == PL_CHANNEL_CR)
        plane.componentMapping[index] = Mapping::COMPONENT_2;
      else if (channel == PL_CHANNEL_A)
        plane.componentMapping[index] = Mapping::COMPONENT_3;
      else
        return std::nullopt;
    }
    result.planes.push_back(plane);
  }
  return result.IsStructurallyValid() ? std::optional{std::move(result)} : std::nullopt;
}

bool SamePresentationResources(
    const KODI::VIDEO::LIBPLACEBO::PresentationResourceSet& left,
    const KODI::VIDEO::LIBPLACEBO::PresentationResourceSet& right)
{
  return SamePresentation(left.presentationIdentity, right.presentationIdentity) &&
         left.primary == right.primary && left.auxiliaryResources == right.auxiliaryResources;
}

bool IsPackedProfile7EnhancementImportAdmitted(
    const VideoPicture& picture, const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  using namespace KODI::VIDEO;
  const auto* request = execution.ProcessRequest();
  if (request == nullptr || picture.enhancementContributor == nullptr ||
      execution.resources.auxiliary.requirement != QualifiedVideoResourceRequirement::REQUIRED ||
      !execution.contributors.enhancement ||
      execution.contributors.primary != picture.sourceContributorIdentity)
  {
    return false;
  }

  const auto& contributor = picture.enhancementContributor->GetFacts();
  const bool fel = KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionCapability() ==
                       DolbyVisionProcessingCapability::RESIDUAL_FEL &&
                   KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(*request);
  return fel && contributor.identity == execution.contributors.enhancement->identity &&
         contributor.decoderEpoch != 0 &&
         contributor.decoderEpoch == execution.contributors.enhancement->decoderEpoch;
}

} // namespace

struct CRendererLibplacebo::StandaloneGraph
  : public KODI::VIDEO::LIBPLACEBO::LibplaceboBackendBundle
{
  CWinSystemWaylandEGLContextGL* windowSystem{};
  uint64_t contextGeneration{};
  KODI::RENDERING::GraphicsExecutionContextIdentity telemetryExecutionContext;
  uint64_t telemetryOwnerIdentity{};
  uint64_t telemetryExecutionGeneration{};
  std::unique_ptr<CLibplaceboRenderCore> core;
  std::unique_ptr<CLibplaceboRendererSlots> slots;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource> target;
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding> realizationBinding;
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
      retiringRealizationBinding;
  std::optional<KODI::VIDEO::PresentationTargetRealizationRetirementObservation>
      retiredRealizationObservation;
  std::vector<KODI::RENDERING::GraphicsRenderTargetIdentity>
      retiringPoolResourceIdentities;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool> isolatedTargets;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboStablePresentationOwner> stablePresentation;
  KODI::VIDEO::VideoRenderTargetPreparationProducerOwner outputPreparationRenderTargetProducer;
  std::unique_ptr<CLibplaceboGpuStageFenceTrace> gpuStageFences;
  std::unique_ptr<CLibplaceboRenderExecutor> executor;
  KODI::VIDEO::LIBPLACEBO::PresentationTransactionFactory presentationTransactions;
  std::unique_ptr<CLibplaceboPresentationCoordinator> presentationCoordinator;
  std::unique_ptr<CLibplaceboPresentationLayoutOwner> presentationLayoutOwner;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboResourcePreparationOwner>
      preparationOwner;
  std::optional<LibplaceboRenderSurfaceIdentity> renderSurface;
  // Sticky only for an exceptional physical target-set replacement failure.
  // Ordinary outstanding GPU/presenter work returns RETRY_LATER instead.
  bool targetExtentSyncFailed{};
  std::unique_ptr<CVaapiDmaBufExportAdapter> vaapiExporter;
  KODI::WINDOWING::WAYLAND::OpenGLContextRetirementObserverRegistration observerRegistration;
  bool admissionClosed{true};
  bool presentationTargetRetirementRequested{};
  bool executionQualified{};
  bool nativeResourcesRetired{};
  std::optional<KODI::VIDEO::VideoOutputColorState> acknowledgedOutput;
  // Diagnostic-only, per context-bound graph milestones. These fields do not
  // participate in submission, transaction, resource, or completion state.
  bool firstAssociatedSubmissionLogged{};
  bool firstAssociatedPresentationIssuedLogged{};
  bool firstColorSignalAcknowledgedLogged{};
  // Control-plane source discontinuities can arrive away from the native GL
  // context. They are consumed only at the next RenderUpdate after the exact
  // context lease has been acquired.
  std::atomic_bool peakDetectionTemporalResetPending{false};

  void WithdrawTelemetryAuthority() noexcept
  {
    if (!telemetryExecutionContext.IsValid() || telemetryOwnerIdentity == 0 ||
        telemetryExecutionGeneration == 0)
      return;

    static_cast<void>(KODI::UTILS::GpuTelemetryStore::GetInstance().WithdrawDeviceAuthority(
        telemetryExecutionContext, telemetryOwnerIdentity, telemetryExecutionGeneration));
  }

  void BindPresentationTargetRealization(
      const KODI::VIDEO::PresentationTargetRealizationBinding& binding)
  {
    if (!binding.IsStructurallyValid())
      return;
    if (presentationTargetRetirementRequested && realizationBinding &&
        realizationBinding->targetGeneration == binding.targetGeneration &&
        realizationBinding->targetIdentity == binding.targetIdentity)
    {
      return;
    }
    if ((!realizationBinding || realizationBinding->targetGeneration != binding.targetGeneration ||
         realizationBinding->targetIdentity != binding.targetIdentity) &&
        !presentationTargetRetirementRequested)
    {
      presentationTargetRetirementRequested = false;
    }
    realizationBinding = binding;
    ResumeAdmissionForQualifiedSuccessor();
  }

  void ResumeAdmissionForQualifiedSuccessor()
  {
    if (!retiringRealizationBinding || !retiredRealizationObservation ||
        !realizationBinding || !target ||
        !KODI::VIDEO::LIBPLACEBO::CanResumeStandaloneTargetAdmission(
            *retiringRealizationBinding, *retiredRealizationObservation, *realizationBinding,
            target->Descriptor().identity,
            target->Lifecycle() ==
                KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::ACTIVE))
    {
      return;
    }

    presentationTargetRetirementRequested = false;
    admissionClosed = false;
  }

  [[nodiscard]] KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
  RequestPresentationTargetRealizationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity)
  {
    using Result = KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult;
    if (!targetGeneration.IsValid() || !targetIdentity.IsValid())
      return Result::INVALID_REQUEST;
    if (!realizationBinding)
      return Result::STALE_TARGET;
    if (retiringRealizationBinding)
    {
      if (retiringRealizationBinding->targetGeneration == targetGeneration &&
          retiringRealizationBinding->targetIdentity == targetIdentity)
      {
        return Result::ALREADY_REQUESTED;
      }
      if (!retiredRealizationObservation ||
          !KODI::VIDEO::QualifyPresentationTargetRealizationRetirement(
              *retiredRealizationObservation))
      {
        return Result::STALE_TARGET;
      }
      retiringRealizationBinding.reset();
      retiredRealizationObservation.reset();
      retiringPoolResourceIdentities.clear();
    }
    if (realizationBinding->targetGeneration != targetGeneration ||
        realizationBinding->targetIdentity != targetIdentity)
    {
      return Result::STALE_TARGET;
    }
    if (presentationTargetRetirementRequested)
      return Result::ALREADY_REQUESTED;

    retiringRealizationBinding = realizationBinding;
    retiredRealizationObservation.reset();
    retiringPoolResourceIdentities.clear();
    presentationTargetRetirementRequested = true;
    admissionClosed = true;
    if (isolatedTargets)
    {
      isolatedTargets->RequestReleaseAll();
      for (const auto& observation : isolatedTargets->ObserveRealizations(*realizationBinding))
      {
        if (observation.IsStructurallyValid())
          retiringPoolResourceIdentities.push_back(observation.binding.realizationIdentity);
      }
    }
    if (target)
      static_cast<void>(target->RequestRetirement());
    return Result::REQUESTED;
  }

  [[nodiscard]] KODI::VIDEO::PresentationTargetRealizationObservation
  ObservePresentationTargetRealization() const
  {
    if (!realizationBinding)
      return {};

    auto observationBinding = *realizationBinding;
    if (!target)
      return {observationBinding, KODI::VIDEO::PresentationTargetRealizationLifecycle::UNKNOWN,
              false};

    const auto& targetIdentity = target->Descriptor().identity;
    KODI::VIDEO::PresentationTargetRealizationLifecycle lifecycle{
        KODI::VIDEO::PresentationTargetRealizationLifecycle::UNKNOWN};
    switch (target->Lifecycle())
    {
      case KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::EMPTY:
        lifecycle = KODI::VIDEO::PresentationTargetRealizationLifecycle::PREPARING;
        break;
      case KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::ACTIVE:
        lifecycle = KODI::VIDEO::PresentationTargetRealizationLifecycle::READY;
        break;
      case KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::RETIRING:
        lifecycle = KODI::VIDEO::PresentationTargetRealizationLifecycle::RETIRING;
        break;
      case KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::TERMINAL:
        lifecycle = KODI::VIDEO::PresentationTargetRealizationLifecycle::TERMINAL;
        break;
    }

    return {observationBinding, lifecycle,
            targetIdentity == realizationBinding->realizationIdentity && IsExactCurrent() &&
                lifecycle == KODI::VIDEO::PresentationTargetRealizationLifecycle::READY};
  }

  [[nodiscard]] std::optional<KODI::RENDERING::GraphicsRenderTargetIdentity>
  ObserveCurrentPresentationTargetRealizationIdentity() const
  {
    if (!target)
      return std::nullopt;
    const auto identity = target->Descriptor().identity;
    return identity.IsValid() ? std::optional{identity} : std::nullopt;
  }

  [[nodiscard]] KODI::VIDEO::PresentationTargetActivationEvidence
  PublishRealizationReadiness(
      KODI::VIDEO::PresentationTargetActivationEvidence evidence) const
  {
    const auto observation = ObservePresentationTargetRealization();
    const auto qualification = KODI::VIDEO::QualifyPresentationTargetRealization(
        evidence.generation, evidence.identity, realizationBinding, observation);
    evidence.realization = qualification ==
                                   KODI::VIDEO::PresentationTargetRealizationQualification::READY
                               ? KODI::VIDEO::PresentationTargetReadiness::READY
                           : qualification == KODI::VIDEO::PresentationTargetRealizationQualification::NOT_READY
                               ? KODI::VIDEO::PresentationTargetReadiness::NOT_READY
                               : KODI::VIDEO::PresentationTargetReadiness::UNKNOWN;
    return evidence;
  }

  [[nodiscard]] KODI::VIDEO::PresentationTargetRealizationRetirementObservation
  ObservePresentationTargetRealizationRetirement() const
  {
    const auto& observationBinding = retiringRealizationBinding
                                         ? retiringRealizationBinding
                                         : realizationBinding;
    if (!observationBinding)
      return {};

    if (retiredRealizationObservation)
      return *retiredRealizationObservation;

    KODI::VIDEO::PresentationTargetRealizationRetirementObservation observation{
        observationBinding->targetGeneration, observationBinding->targetIdentity, {}};
    if (target && target->Descriptor().identity == observationBinding->realizationIdentity)
    {
      auto realization = ObservePresentationTargetRealization();
      realization.binding = *observationBinding;
      realization.current = !retiringRealizationBinding && realization.current;
      observation.realizations.push_back(std::move(realization));
    }
    if (isolatedTargets)
    {
      auto poolObservations = isolatedTargets->ObserveRealizations(*observationBinding);
      observation.realizations.insert(observation.realizations.end(), poolObservations.begin(),
                                      poolObservations.end());
    }
    return observation;
  }

  [[nodiscard]] KODI::VIDEO::PresentationTargetRetirementEvidence
  PublishRealizationTerminality(
      KODI::VIDEO::PresentationTargetRetirementEvidence evidence) const
  {
    if (!realizationBinding || evidence.generation != realizationBinding->targetGeneration ||
        (evidence.identity && *evidence.identity != realizationBinding->targetIdentity))
    {
      evidence.realization =
          KODI::VIDEO::PresentationTargetRetirementEvidenceState::UNKNOWN;
      return evidence;
    }

    const auto observation = ObservePresentationTargetRealizationRetirement();
    evidence.realization =
        KODI::VIDEO::QualifyPresentationTargetRealizationRetirement(observation)
            ? KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE
            : KODI::VIDEO::PresentationTargetRetirementEvidenceState::UNKNOWN;
    return evidence;
  }

  [[nodiscard]] bool IsExactCurrent() const
  {
    return windowSystem != nullptr && contextGeneration != 0 && backend != nullptr &&
           backend->Snapshot().IsReady() &&
           backend->Snapshot().executionContext.contextGeneration == contextGeneration &&
           contextObserver &&
           contextObserver->Observe().IsCurrentFor(backend->Snapshot().executionContext);
  }

  // Control-plane staging runs on decoder/output threads. It validates the
  // authoritative context lifetime, but never acquires a native GL lease.
  [[nodiscard]] bool IsLifetimeCurrent() const
  {
    const auto context = windowSystem ? windowSystem->GetOpenGLContextLifetimeSnapshot()
                                      : KODI::WINDOWING::WAYLAND::OpenGLContextLifetimeSnapshot{};
    return context.IsCurrent() && context.generation == contextGeneration && backend != nullptr &&
           backend->Snapshot().IsReady() && contextObserver &&
           contextObserver->Observe().IsCurrentFor(backend->Snapshot().executionContext);
  }

  [[nodiscard]] RendererCompletionReconcileResult MaintainCompletions()
  {
    if (!backend || !completionProvider || !slots || !target || !executor || !isolatedTargets)
      return {RendererCompletionReconcileStatus::STALE_CONTEXT, 0, 0, 0};
    RendererCompletionReconcileResult result;
    result = executor->MaintainCompletions(
        *backend, *completionProvider, *slots,
        [this](const RendererWorkIdentity& work) { return isolatedTargets->Find(work); });
    isolatedTargets->Reclaim(backend->Snapshot().executionContext);
    if (gpuStageFences)
      gpuStageFences->Poll(backend->Snapshot());
    if (gpuStageFences && result.status != RendererCompletionReconcileStatus::SUCCESS)
      gpuStageFences->Snapshot("RENDERER_COMPLETION_FAILURE");
    return result;
  }

  void RequestPeakDetectionTemporalReset() noexcept
  {
    peakDetectionTemporalResetPending.store(true, std::memory_order_release);
  }

  void ConsumePeakDetectionTemporalReset()
  {
    if (!peakDetectionTemporalResetPending.exchange(false, std::memory_order_acq_rel) ||
        core == nullptr)
      return;

    core->ResetTemporalState();
    if (PeakDetectionDiagnosticsEnabled())
      KODI_VULKAN_DIAGNOSTIC_LOG(LOGDEBUG, "STAGE5-COLOR-PEAK cache-reset scope=SOURCE_LIFECYCLE");
  }

  [[nodiscard]] OpenGLContextRetirementDisposition Retire(
      const OpenGLContextLifetimeLease& lease)
  {
    admissionClosed = true;
    if (!lease.IsValid() || lease.Generation() != contextGeneration)
      return OpenGLContextRetirementDisposition::STALE;

    if (preparationOwner)
    {
      preparationOwner->Close();
      if (preparationOwner->Retire() !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      preparationOwner.reset();
    }

    if (backend != nullptr)
    {
      const auto snapshot = backend->Snapshot();
      const auto backendLease = backend->AcquireExecutionLease(snapshot.executionContext,
                                                                snapshot.executionDomain);
      if (!snapshot.IsReady() || snapshot.executionContext.contextGeneration != contextGeneration ||
          !backendLease.IsAccepted())
      {
        return OpenGLContextRetirementDisposition::STALE;
      }

      if (executor != nullptr && completionProvider != nullptr && slots != nullptr && target != nullptr)
      {
        isolatedTargets->RequestReleaseAll();
        if (stablePresentation)
        {
          const auto previous = stablePresentation->Invalidate();
          if (previous)
          {
            KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
                       "STAGE5-PRESENTATION stable-retire work={} identity={}:{}:{} handle={} "
                       "targetGeneration={} contextGeneration={} reason=GRAPH_RETIREMENT",
                       previous->work.workGeneration, previous->presentation.epoch,
                       previous->presentation.sequence, previous->presentation.timelineGeneration,
                       previous->work.resource.primaryHandle
                           ? previous->work.resource.primaryHandle->ToString()
                           : "none",
                       previous->targetIdentity.targetGeneration,
                       previous->targetIdentity.executionContext.contextGeneration);
          }
        }
        const auto completion = MaintainCompletions();
        if (completion.status == RendererCompletionReconcileStatus::CONTAINED)
          return OpenGLContextRetirementDisposition::CONTAINED;
        if (completion.status != RendererCompletionReconcileStatus::SUCCESS ||
            completionProvider->Snapshot().HasUnresolved())
        {
          return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
        }
      }

      // The diagnostic owns only GLsync observations. It must release them
      // while this exact context is current, but never waits for them or
      // influences the production completion graph.
      if (gpuStageFences)
        gpuStageFences->Reset();

      if (slots != nullptr && slots->Shutdown() != RendererSlotShutdownStatus::QUIESCENT)
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      if (softwareImporter != nullptr &&
          softwareImporter->DrainReusableTextures(snapshot) !=
              KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
      {
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      }
      if (isolatedTargets &&
          !isolatedTargets->RetireAll(
              [this, &snapshot](KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target)
              { return targetRealizer->Retire(target, snapshot); }))
      {
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      }
      if (targetRealizer != nullptr && target != nullptr &&
          targetRealizer->Retire(*target, snapshot) != LibplaceboRenderTargetStatus::SUCCESS)
      {
        return OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION;
      }
    }

    presenter.reset();
    executor.reset();
    completionProvider.reset();
    gpuStageFences.reset();
    vaapiImporter.reset();
    vaapiExporter.reset();
    softwareImporter.reset();
    isolatedTargets.reset();
    stablePresentation.reset();
    target.reset();
    presentationLayoutOwner.reset();
    presentationCoordinator.reset();
    targetRealizer.reset();
    slots.reset();
    if (core != nullptr)
    {
      core->Shutdown();
      core.reset();
    }
    if (backend != nullptr)
    {
      backend->Shutdown();
      backend.reset();
    }
    executionQualified = false;
    nativeResourcesRetired = true;
    return OpenGLContextRetirementDisposition::QUIESCENT;
  }
};

bool KODI::VIDEO::LIBPLACEBO::ProveStandaloneGraphConstruction(
    LibplaceboBackendBundle bundle)
{
  if (!bundle.IsComplete())
    return false;

  auto graph = std::make_shared<CRendererLibplacebo::StandaloneGraph>();
  static_cast<LibplaceboBackendBundle&>(*graph) = std::move(bundle);
  return graph->IsComplete();
}

class CRenderManagerPresentationAuthorizationAdapter final
  : public ILibplaceboPresentationAuthorizationValidator
{
public:
  explicit CRenderManagerPresentationAuthorizationAdapter(
      const IRendererPresentationAuthorizationValidator& validator)
    : m_validator(validator)
  {
  }

  bool IsCurrent(const LibplaceboPresentationAuthorization& authorization) const override
  {
    return m_validator.IsCurrent({authorization.presentation, authorization.frame,
                                  authorization.schedulerExecutionGeneration, authorization.targetUse});
  }

private:
  const IRendererPresentationAuthorizationValidator& m_validator;
};

std::optional<KODI::VIDEO::LIBPLACEBO::PresentationTransaction>
PrepareAuthorizedPresentationTransaction(
    CRendererLibplacebo::StandaloneGraph& graph,
    const LibplaceboBackendSnapshot& backend,
    const RendererPresentationAuthorization& authorization,
    const IRendererPresentationAuthorizationValidator& validator,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity fieldRealization)
{
  KODI::VIDEO::LIBPLACEBO::RendererSlotHandle slot;
  const KODI::VIDEO::QualifiedVideoExecution* execution{};
  std::optional<KODI::VIDEO::QualifiedVideoExecution> retainedExecution;
  const auto staged =
      graph.slots->FindStagedSubmission(authorization.handle, backend.executionContext, &slot);
  if (staged)
  {
    if (!staged->picture || !SamePresentation(staged->picture->identity, authorization.identity))
      return std::nullopt;
    execution = &staged->execution;
  }
  else
  {
    retainedExecution =
        graph.slots->FindRetainedExecution(authorization.handle, backend.executionContext, &slot);
    if (retainedExecution)
      execution = &*retainedExecution;
  }

  const auto snapshot = execution ? graph.slots->Snapshot(slot) : std::nullopt;
  if (!snapshot || !execution->IsGenerationQualified() || execution->Identity() == nullptr ||
      execution->Handle() == nullptr || !SamePresentation(*execution->Identity(), authorization.identity) ||
      *execution->Handle() != authorization.handle ||
      snapshot->resources.primary.primaryHandle != authorization.handle ||
      !SamePresentation(snapshot->presentationIdentity, authorization.identity))
  {
    return std::nullopt;
  }

  KODI::VIDEO::LIBPLACEBO::PresentationTransactionPreparation preparation;
  preparation.presentation = authorization.identity;
  preparation.frame = authorization.handle;
  preparation.rendererSlot = slot;
  preparation.pts = snapshot->pts;
  preparation.fieldRealization = fieldRealization;
  preparation.execution = *execution;
  preparation.resources = snapshot->resources;
  preparation.executionContext = backend.executionContext;
  preparation.executionDomain = backend.executionDomain;
  const auto prepared = graph.presentationTransactions.Prepare(preparation);
  if (!prepared.IsAccepted())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO transaction preparation rejected handle={} status={}",
               authorization.handle.ToString(), static_cast<int>(prepared.status));
    return std::nullopt;
  }

  const auto authorized =
      graph.presentationTransactions.Authorize(prepared.transaction, authorization, validator);
  if (!authorized.IsAccepted())
  {
    static_cast<void>(graph.presentationTransactions.CancelPreExecution(
        prepared.transaction,
        KODI::VIDEO::LIBPLACEBO::PresentationTransactionInvalidation::
            PRESENTATION_AUTHORIZATION_REVOKED));
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STANDALONE-LIBPLACEBO transaction authorization rejected "
               "handle={} transactionGeneration={} status={}",
               authorization.handle.ToString(), prepared.transaction.identity.transactionGeneration,
               static_cast<int>(authorized.status));
    return std::nullopt;
  }

  return authorized.transaction;
}

namespace
{
class CStandaloneGraphRetirementObserver final : public IOpenGLContextRetirementObserver
{
public:
  explicit CStandaloneGraphRetirementObserver(
      std::shared_ptr<CRendererLibplacebo::StandaloneGraph> graph)
    : m_graph(std::move(graph))
  {
  }

  OpenGLContextRetirementResult OnOpenGLContextRetiring(
      const OpenGLContextLifetimeLease& lease) override
  {
    if (!m_graph)
      return {lease.Generation(), OpenGLContextRetirementDisposition::STALE};
    m_graph->WithdrawTelemetryAuthority();
    return {lease.Generation(), m_graph->Retire(lease)};
  }

private:
  std::shared_ptr<CRendererLibplacebo::StandaloneGraph> m_graph;
};

// Temporary Stage-5 runtime evidence. Remove once the exact contributor
// readiness and failed-realization presentation lifetimes are proven on the
// packed Profile-7 corpus. This observes existing target/producer state only;
// it neither borrows nor changes ownership.
void LogStage5VisibleTarget(const CRendererLibplacebo::StandaloneGraph& graph,
                            const char* phase,
                            const RenderFrameHandle& requestedHandle)
{
  const auto& content = graph.target->CurrentContent();
  const auto producer = graph.outputPreparationRenderTargetProducer.GetSnapshot();
  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGDEBUG,
      "STAGE5-PRESENT visible-target phase={} requestedHandle={} valid={} "
      "presentation={}:{}:{} visibleHandle={} workSlot={}:{} work={} "
      "contentGeneration={} lifecycle={} targetGeneration={} publicationGeneration={} "
      "producerAvailability={}",
      phase, requestedHandle.ToString(), content && content->IsPresentable(),
      content ? content->presentation.epoch : 0, content ? content->presentation.sequence : 0,
      content ? content->presentation.timelineGeneration : 0,
      content && content->identity.renderedWork.resource.primaryHandle
          ? content->identity.renderedWork.resource.primaryHandle->ToString()
          : "none",
      content ? content->identity.renderedWork.slot.index : -1,
      content ? content->identity.renderedWork.slot.generation : 0,
      content ? content->identity.renderedWork.workGeneration : 0,
      content ? content->identity.contentGeneration : 0,
      content ? static_cast<int>(content->lifecycle) : 0,
      content ? content->identity.target.targetGeneration : 0, producer.publicationGeneration,
      producer.IsValid() ? static_cast<int>(producer.facts.availability) : -1);
}

struct StandaloneTargetRealizationResult
{
  RendererFrameRealizationResult realization;
  bool exactContentReady{false};
  bool completionBindingReady{false};
  bool producerReady{false};
};

static constexpr RendererRouteFailureReason ClassifyLibplaceboRouteFailure(
    KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus status)
{
  using Status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;

  switch (status)
  {
    case Status::SUCCESS:
      return RendererRouteFailureReason::NONE;

    case Status::RETRY_LATER:
    case Status::CPU_BUSY:
      return RendererRouteFailureReason::TRANSIENT_UNAVAILABLE;

    // UNSUPPORTED is intentionally generic inside libplacebo. At this point
    // an importer was already admitted, so do not reinterpret it as decoded
    // image semantic unsupported.
    case Status::UNSUPPORTED:
      return RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED;

    case Status::INVALID_REQUEST:
      return RendererRouteFailureReason::INTERNAL_ERROR;

    case Status::STALE_CONTEXT:
    case Status::STALE_RESOURCE:
    case Status::STALE_TARGET:
    case Status::STALE_LAYOUT:
    case Status::STALE_SURFACE:
    case Status::PRESENTATION_REVOKED:
      return RendererRouteFailureReason::EXECUTION_REVOKED;

    case Status::BACKEND_OR_DEVICE_LOST:
      return RendererRouteFailureReason::BACKEND_UNAVAILABLE;

    case Status::BACKEND_ERROR:
      return RendererRouteFailureReason::BACKEND_REALIZATION_FAILED;

    case Status::UNSUPPORTED_SOURCE_RESOURCE:
      return RendererRouteFailureReason::PRODUCER_RESOURCE_UNSUPPORTED;

    case Status::MALFORMED_EXTERNAL_DESCRIPTOR:
    case Status::EXTERNAL_EXPORT_FAILED:
      return RendererRouteFailureReason::TRANSPORT_FAILED;

    case Status::UNSUPPORTED_EXTERNAL_FOURCC:
    case Status::UNSUPPORTED_EXTERNAL_MODIFIER:
    case Status::UNSUPPORTED_EXTERNAL_TOPOLOGY:
      return RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED;

    case Status::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN:
      return RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE;

    case Status::EXTERNAL_IMPORT_UNAVAILABLE:
      return RendererRouteFailureReason::BACKEND_UNAVAILABLE;

    case Status::EXTERNAL_SYNC_FAILED:
      return RendererRouteFailureReason::PRODUCER_READINESS_FAILED;

    case Status::EXTERNAL_TEXTURE_IMPORT_FAILED:
      return RendererRouteFailureReason::BACKEND_REALIZATION_FAILED;
  }

  return RendererRouteFailureReason::INTERNAL_ERROR;
}

using LibplaceboRouteStatus =
    KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus;

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::UNSUPPORTED) ==
    RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::UNSUPPORTED_SOURCE_RESOURCE) ==
    RendererRouteFailureReason::PRODUCER_RESOURCE_UNSUPPORTED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::EXTERNAL_SYNC_FAILED) ==
    RendererRouteFailureReason::PRODUCER_READINESS_FAILED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN) ==
    RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::UNSUPPORTED_EXTERNAL_FOURCC) ==
    RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::UNSUPPORTED_EXTERNAL_MODIFIER) ==
    RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY) ==
    RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::EXTERNAL_EXPORT_FAILED) ==
    RendererRouteFailureReason::TRANSPORT_FAILED);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::EXTERNAL_IMPORT_UNAVAILABLE) ==
    RendererRouteFailureReason::BACKEND_UNAVAILABLE);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::BACKEND_OR_DEVICE_LOST) ==
    RendererRouteFailureReason::BACKEND_UNAVAILABLE);

static_assert(
    ClassifyLibplaceboRouteFailure(
        LibplaceboRouteStatus::EXTERNAL_TEXTURE_IMPORT_FAILED) ==
    RendererRouteFailureReason::BACKEND_REALIZATION_FAILED);

static constexpr RendererRealizationRouteKind ClassifyLibplaceboImporterRoute(
    KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind kind)
{
  using Kind = KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;

  switch (kind)
  {
    case Kind::SOFTWARE:
      return RendererRealizationRouteKind::HOST_PLANES;

    case Kind::VAAPI:
    case Kind::EXTERNAL_IMAGE:
    case Kind::VULKAN_FRAME:
      return RendererRealizationRouteKind::EXTERNAL_RESOURCE;

    case Kind::UNKNOWN:
      return RendererRealizationRouteKind::NONE;
  }

  return RendererRealizationRouteKind::NONE;
}

static constexpr RendererRouteFailureReason ClassifyRendererSlotImportFailure(
    KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus status)
{
  using Status = KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus;

  switch (status)
  {
    case Status::ACCEPTED:
      return RendererRouteFailureReason::NONE;

    case Status::STALE_SLOT:
    case Status::STALE_CONTEXT:
    case Status::STALE_RESOURCE:
      return RendererRouteFailureReason::EXECUTION_REVOKED;

    case Status::INVALID_STATE:
    case Status::INVALID_IMPORTED_RESOURCE:
      return RendererRouteFailureReason::INTERNAL_ERROR;

    case Status::BACKEND_ERROR:
      return RendererRouteFailureReason::BACKEND_REALIZATION_FAILED;
  }

  return RendererRouteFailureReason::INTERNAL_ERROR;
}

static_assert(
    ClassifyLibplaceboImporterRoute(
        KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE) ==
    RendererRealizationRouteKind::HOST_PLANES);

static_assert(
    ClassifyLibplaceboImporterRoute(
        KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VAAPI) ==
    RendererRealizationRouteKind::EXTERNAL_RESOURCE);

static_assert(
    ClassifyLibplaceboImporterRoute(
        KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::EXTERNAL_IMAGE) ==
    RendererRealizationRouteKind::EXTERNAL_RESOURCE);

static_assert(
    ClassifyRendererSlotImportFailure(
        KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::STALE_CONTEXT) ==
    RendererRouteFailureReason::EXECUTION_REVOKED);

static_assert(
    ClassifyRendererSlotImportFailure(
        KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::STALE_RESOURCE) ==
    RendererRouteFailureReason::EXECUTION_REVOKED);

static_assert(
    ClassifyRendererSlotImportFailure(
        KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::INVALID_IMPORTED_RESOURCE) ==
    RendererRouteFailureReason::INTERNAL_ERROR);

static_assert(
    ClassifyRendererSlotImportFailure(
        KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::BACKEND_ERROR) ==
    RendererRouteFailureReason::BACKEND_REALIZATION_FAILED);

struct StandaloneTargetSelection
{
  KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* target{};
  std::optional<KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservation> reservation;
  std::optional<KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity> retainedWork;
};

StandaloneTargetSelection SelectStandaloneTarget(
    CRendererLibplacebo::StandaloneGraph& graph,
    const LibplaceboBackendSnapshot& backend,
    const KODI::VIDEO::LIBPLACEBO::PresentationTransaction& transaction,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field)
{
  // A VideoPictureIdentity is not sufficient physical-target authority.
  // Retained reuse requires the exact renderer slot, primary frame handle,
  // presentation identity and field.
  if (const auto retained = graph.isolatedTargets->FindRepeatable(
          transaction.identity.rendererSlot,
          transaction.identity.frame,
          transaction.identity.presentation,
          field))
  {
    return {retained->target, std::nullopt, retained->work};
  }
  const auto& descriptor = graph.target->Descriptor();
  const auto reservation = graph.isolatedTargets->Reserve(
      transaction.identity.rendererSlot, transaction.identity.presentation, field,
      [&graph, &backend, &descriptor]
      {
        auto created = graph.targetRealizer->Create(
            backend, {backend.executionContext, descriptor.width, descriptor.height});
        return created.status == LibplaceboRenderTargetStatus::SUCCESS ? std::move(created.target)
                                                                       : nullptr;
      });
  if (!reservation.IsAccepted())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING, "STAGE5-TARGET reserve rejected handle={} status={}",
               transaction.identity.frame.ToString(), static_cast<int>(reservation.status));
    return {};
  }
  return {reservation.target, reservation, std::nullopt};
}

KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationResult RedrawStablePresentation(
    CRendererLibplacebo::StandaloneGraph& graph,
    const LibplaceboBackendSnapshot& backend,
    const RendererPresentationAuthorization& authorization,
    const RenderFrameHandle& past,
    const KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationLayoutSnapshot& layout,
    const KODI::VIDEO::LIBPLACEBO::ILibplaceboPresentationAuthorizationValidator& validator)
{
  if (!graph.stablePresentation || !graph.isolatedTargets || !graph.presenter ||
      !graph.presentationLayoutOwner)
  {
    return {{}, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::INVALID_REQUEST};
  }
  const auto& stable = graph.stablePresentation->Current();
  if (!stable || !stable->IsStructurallyValid())
    return {{}, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER};
  if (layout.surface != stable->surface)
    return {stable->work, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_SURFACE};
  if (!validator.IsCurrent(layout.authorization))
    return {stable->work, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::PRESENTATION_REVOKED};

  auto* target = graph.isolatedTargets->Find(stable->work);
  const auto targetIdentity = graph.isolatedTargets->TargetIdentity(stable->work);
  if (!target || !targetIdentity || *targetIdentity != stable->targetIdentity ||
      !target->CurrentContent() ||
      target->CurrentContent()->identity != stable->content ||
      !SamePresentation(target->CurrentContent()->presentation, stable->presentation))
  {
    return {stable->work, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_TARGET};
  }
  auto targetBorrow = target->Borrow();
  const auto executionLease =
      graph.backend->AcquireExecutionLease(backend.executionContext, backend.executionDomain);
  if (!targetBorrow || !executionLease.IsAccepted())
    return {stable->work, KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER};

  KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationRequest request{
      stable->work, target->Descriptor().identity, backend.executionDomain, stable->presentation,
      stable->content, &*targetBorrow, &executionLease, &layout, graph.presentationLayoutOwner.get(),
      &validator};
  request.outputAuthorizationOverride = layout.authorization;
  request.useKind = KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationUseKind::STABLE_REDRAW;
  request.diagnosticPastHandle = past;
  const auto result = graph.presenter->Present(request);
  if (result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    graph.isolatedTargets->MarkPresentationUse(stable->work);
    if (const auto damage =
            KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPresentationDamageRegion(layout))
    {
      graph.windowSystem->SetVideoPresentationDamage(
          {damage->drawableGeneration, damage->x, damage->y, damage->width, damage->height});
    }
  }
  return result;
}

bool PromoteStablePresentation(CRendererLibplacebo::StandaloneGraph& graph,
                               const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
                               const RendererPresentationAuthorization& authorization,
                               KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
                               const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderSurfaceIdentity& surface)
{
  if (!graph.stablePresentation || !graph.isolatedTargets || !target.CurrentContent())
    return false;
  const auto& content = *target.CurrentContent();
  const auto targetIdentity = graph.isolatedTargets->TargetIdentity(content.identity.renderedWork);
  if (!targetIdentity || !content.IsPresentable() ||
      !SamePresentation(content.presentation, authorization.identity) ||
      content.identity.renderedWork.fieldRealization != field ||
      !graph.isolatedTargets->PromoteStable(content.identity.renderedWork))
  {
    return false;
  }
  const auto previous = graph.stablePresentation->Current();
  if (!graph.stablePresentation->Promote(
          {content.identity.renderedWork, content.presentation, content.identity, field, *targetIdentity,
           surface}))
  {
    return false;
  }
  if (previous)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-PRESENTATION stable-retire work={} identity={}:{}:{} handle={} "
               "targetGeneration={} contextGeneration={} reason=REPLACED_BY_NEWER_STABLE",
               previous->work.workGeneration, previous->presentation.epoch,
               previous->presentation.sequence, previous->presentation.timelineGeneration,
               previous->work.resource.primaryHandle
                   ? previous->work.resource.primaryHandle->ToString()
                   : "none",
               previous->targetIdentity.targetGeneration,
               previous->targetIdentity.executionContext.contextGeneration);
  }
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-PRESENTATION stable-promote work={} identity={}:{}:{} handle={} "
             "targetGeneration={} contextGeneration={} replacedWork={}",
             content.identity.renderedWork.workGeneration, content.presentation.epoch,
             content.presentation.sequence, content.presentation.timelineGeneration,
             content.identity.renderedWork.resource.primaryHandle
                 ? content.identity.renderedWork.resource.primaryHandle->ToString()
                 : "none",
             targetIdentity->targetGeneration, targetIdentity->executionContext.contextGeneration,
             previous ? previous->work.workGeneration : 0);
  return true;
}

void InvalidateStablePresentation(CRendererLibplacebo::StandaloneGraph& graph, const char* reason)
{
  if (!graph.stablePresentation || !graph.isolatedTargets)
    return;
  const auto previous = graph.stablePresentation->Invalidate();
  if (!previous)
    return;
  graph.isolatedTargets->InvalidateStable(previous->work);
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-PRESENTATION stable-retire work={} identity={}:{}:{} handle={} "
             "targetGeneration={} contextGeneration={} reason={}",
             previous->work.workGeneration, previous->presentation.epoch,
             previous->presentation.sequence, previous->presentation.timelineGeneration,
             previous->work.resource.primaryHandle
                 ? previous->work.resource.primaryHandle->ToString()
                 : "none",
             previous->targetIdentity.targetGeneration,
             previous->targetIdentity.executionContext.contextGeneration, reason);
}


enum class StandaloneTargetExtentSyncStatus
{
  READY,
  RETRY_LATER,
  FAILED,
};

StandaloneTargetExtentSyncStatus SynchronizeStandaloneTargetExtent(
    CRendererLibplacebo::StandaloneGraph& graph,
    const StandaloneVideoRenderExtent& videoRenderExtent,
    const KODI::WINDOWING::WAYLAND::OpenGLRenderSurfaceLifetimeSnapshot& windowSurface,
    const LibplaceboBackendSnapshot& backend)
{
  if (graph.targetExtentSyncFailed)
    return StandaloneTargetExtentSyncStatus::FAILED;

  if (!windowSurface.IsCurrent() || windowSurface.contextGeneration != graph.contextGeneration ||
      backend.executionContext.contextGeneration != windowSurface.contextGeneration ||
      windowSurface.pixelWidth == 0 || windowSurface.pixelHeight == 0 ||
      !graph.targetRealizer || !graph.target || !graph.isolatedTargets ||
      !graph.completionProvider)
  {
    return StandaloneTargetExtentSyncStatus::FAILED;
  }

  const auto& currentDescriptor = graph.target->Descriptor();

  const StandaloneTargetSynchronizationRequest request{
      videoRenderExtent,
      windowSurface.pixelWidth,
      windowSurface.pixelHeight,
      backend.executionContext,
      graph.target->Lifecycle() ==
          KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::RETIRING ||
          graph.target->Lifecycle() ==
              KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetLifecycle::TERMINAL};
  const auto requirement = ResolveStandaloneTargetSynchronization(currentDescriptor, request);

  if (requirement == StandaloneTargetSynchronizationRequirement::INVALID)
  {
    graph.targetExtentSyncFailed = true;
    static_cast<void>(graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STANDALONE-LIBPLACEBO target-extent synchronization contained "
               "reason=INVALID_SEED_TARGET");
    return StandaloneTargetExtentSyncStatus::FAILED;
  }

  if (requirement == StandaloneTargetSynchronizationRequirement::NONE)
  {
    return StandaloneTargetExtentSyncStatus::READY;
  }

  if (requirement == StandaloneTargetSynchronizationRequirement::EXECUTION_CONTEXT_REPLACEMENT)
  {
    graph.targetExtentSyncFailed = true;
    static_cast<void>(graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STANDALONE-LIBPLACEBO target-extent synchronization contained "
               "reason=EXECUTION_CONTEXT_REPLACEMENT");
    return StandaloneTargetExtentSyncStatus::FAILED;
  }

  const uint32_t requestedWidth = videoRenderExtent.width;
  const uint32_t requestedHeight = videoRenderExtent.height;

  // The old physical target facts cannot remain authoritative while its exact
  // replacement is pending.
  static_cast<void>(graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime());

  // Stable presentation belongs to the old physical target/surface pairing.
  InvalidateStablePresentation(graph, "OUTPUT_SURFACE_EXTENT_RECONFIGURE");

  // Stop every old-size target from being reserved again. Reconciliation uses
  // only exact producer/presenter completion already owned by the renderer.
  graph.isolatedTargets->RequestReleaseAll();

  const auto completion = graph.MaintainCompletions();
  const bool completionPending = graph.completionProvider->Snapshot().HasUnresolved();
  const bool poolPending = graph.isolatedTargets->HasUnresolved();

  if (completion.status !=
          KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS ||
      completionPending || poolPending)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "STANDALONE-LIBPLACEBO target-extent successor pending "
        "old={}x{} new={}x{} surfaceGeneration={} completionStatus={} "
        "completionPending={} poolPending={}",
        currentDescriptor.width, currentDescriptor.height, requestedWidth, requestedHeight,
        windowSurface.surfaceGeneration, static_cast<int>(completion.status),
        completionPending, poolPending);
    return StandaloneTargetExtentSyncStatus::RETRY_LATER;
  }

  // Allocate the successor first. No old physical object is destroyed unless
  // a complete replacement already exists.
  auto replacement = graph.targetRealizer->Create(
      backend, {backend.executionContext, requestedWidth, requestedHeight});

  if (replacement.status != LibplaceboRenderTargetStatus::SUCCESS || !replacement.target)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO target-extent successor allocation deferred "
               "old={}x{} new={}x{} surfaceGeneration={} status={}",
               currentDescriptor.width, currentDescriptor.height,
               requestedWidth, requestedHeight, windowSurface.surfaceGeneration,
               static_cast<int>(replacement.status));
    return StandaloneTargetExtentSyncStatus::RETRY_LATER;
  }

  const uint32_t oldWidth = currentDescriptor.width;
  const uint32_t oldHeight = currentDescriptor.height;
  const auto oldTargetIdentity = currentDescriptor.identity;
  const uint64_t oldTargetGeneration = currentDescriptor.identity.targetGeneration;
  const uint64_t newTargetGeneration =
      replacement.target->Descriptor().identity.targetGeneration;

  // Every pool entry is already FREE and has no outstanding use at this point.
  // Retire the old physical allocations explicitly before replacing the pool:
  // a fresh pool is required because FREE entries retain their target objects.
  const bool oldPoolRetired = graph.isolatedTargets->RetireAll(
      [&graph, &backend](KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target)
      { return graph.targetRealizer->Retire(target, backend); });

  if (!oldPoolRetired)
  {
    const auto replacementCleanup =
        graph.targetRealizer->Retire(*replacement.target, backend);
    graph.targetExtentSyncFailed = true;

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGERROR,
        "STANDALONE-LIBPLACEBO target-extent synchronization contained "
        "reason=OLD_POOL_RETIRE_FAILED old={}x{} new={}x{} "
        "surfaceGeneration={} replacementCleanup={}",
        oldWidth, oldHeight, requestedWidth, requestedHeight,
        windowSurface.surfaceGeneration, static_cast<int>(replacementCleanup));

    return StandaloneTargetExtentSyncStatus::FAILED;
  }

  // Old pool resources were explicitly retired, so destroying the bookkeeping
  // object is now safe and prevents old-size FREE targets from being reused.
  graph.isolatedTargets =
      std::make_unique<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool>(
          STANDALONE_TARGET_POOL_CAPACITY);

  const auto seedRetirement = graph.targetRealizer->Retire(*graph.target, backend);
  if (seedRetirement != LibplaceboRenderTargetStatus::SUCCESS)
  {
    const auto replacementCleanup =
        graph.targetRealizer->Retire(*replacement.target, backend);
    graph.targetExtentSyncFailed = true;

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGERROR,
        "STANDALONE-LIBPLACEBO target-extent synchronization contained "
        "reason=SEED_TARGET_RETIRE_FAILED old={}x{} new={}x{} "
        "surfaceGeneration={} seedRetirement={} replacementCleanup={}",
        oldWidth, oldHeight, requestedWidth, requestedHeight,
        windowSurface.surfaceGeneration, static_cast<int>(seedRetirement),
        static_cast<int>(replacementCleanup));

    return StandaloneTargetExtentSyncStatus::FAILED;
  }

  if (graph.retiringRealizationBinding)
  {
    if (graph.retiringRealizationBinding->realizationIdentity == oldTargetIdentity)
    {
      std::vector<KODI::RENDERING::GraphicsRenderTargetIdentity> retiredResources{
          oldTargetIdentity};
      retiredResources.insert(retiredResources.end(),
                              graph.retiringPoolResourceIdentities.begin(),
                              graph.retiringPoolResourceIdentities.end());
      graph.retiredRealizationObservation =
          KODI::VIDEO::LIBPLACEBO::BuildTerminalStandaloneTargetRetirementObservation(
              *graph.retiringRealizationBinding, retiredResources);
    }
    else
    {
      // The exact binding did not identify this target. Keep the graph closed
      // and leave retirement evidence unavailable; identity mismatch is not
      // terminality.
      graph.retiredRealizationObservation.reset();
    }
  }

  // The old seed has now been explicitly retired. Move ownership to the exact
  // physical successor; source/crop/destination semantics are unchanged.
  graph.target = std::move(replacement.target);

  if (graph.retiringRealizationBinding && graph.realizationBinding &&
      (graph.realizationBinding->targetGeneration !=
           graph.retiringRealizationBinding->targetGeneration ||
       graph.realizationBinding->targetIdentity !=
           graph.retiringRealizationBinding->targetIdentity) &&
      graph.realizationBinding->realizationIdentity == oldTargetIdentity)
  {
    graph.realizationBinding->realizationIdentity = graph.target->Descriptor().identity;
  }
  graph.ResumeAdmissionForQualifiedSuccessor();

  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGINFO,
      "STANDALONE-LIBPLACEBO target-extent successor committed "
      "old={}x{} new={}x{} surfaceGeneration={} "
      "oldTargetGeneration={} newTargetGeneration={}",
      oldWidth, oldHeight, requestedWidth, requestedHeight,
      windowSurface.surfaceGeneration, oldTargetGeneration, newTargetGeneration);

  return StandaloneTargetExtentSyncStatus::READY;
}

StandaloneTargetRealizationResult RealizeStandaloneTarget(
    CRendererLibplacebo::StandaloneGraph& graph,
    const LibplaceboBackendSnapshot& backend,
    const RenderFrameHandle& handle,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity fieldRealization,
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource& target,
    const KODI::VIDEO::LIBPLACEBO::PresentationTransaction& transaction)
{
  StandaloneTargetRealizationResult outcome;
  std::optional<KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionInputEvidence> renderedDolbyInput;
  if (!backend.IsReady() || !graph.slots || !graph.executor || !graph.core ||
      !graph.completionProvider || !graph.softwareImporter || !graph.vaapiImporter ||
      backend.executionContext.contextGeneration != graph.contextGeneration ||
      !transaction.IsAuthorizedForNativeIssue() || transaction.identity.frame != handle ||
      transaction.fieldRealization != fieldRealization ||
      transaction.executionContext != backend.executionContext ||
      transaction.executionDomain != backend.executionDomain)
  {
    return outcome;
  }

  KODI::VIDEO::LIBPLACEBO::RendererSlotHandle slot;
  if (const auto staged =
          graph.slots->FindStagedSubmission(handle, backend.executionContext, &slot))
  {
    if (!staged->picture || slot != transaction.identity.rendererSlot ||
        !SamePresentation(staged->picture->identity, transaction.identity.presentation) ||
        staged->primary != transaction.resources.primary ||
        (staged->layeredResources &&
         !SamePresentationResources(staged->layeredResources->Resources(), transaction.resources)) ||
        (!staged->layeredResources && !transaction.resources.IsSinglePrimary()))
      return outcome;
    const VideoPictureIdentity stagedIdentity = staged->picture->identity;
    KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportRequest importRequest{
        staged->picture.get(), staged->primary, backend.executionContext, backend, {}};
    KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* importer{};
    const auto selectedImporter =
        KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPrimaryFrameRoute(
            staged->picture->sourceColorState.layout.kind);
    if (selectedImporter)
    {
      importer = *selectedImporter ==
                         KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE
                     ? graph.softwareImporter.get()
                     : *selectedImporter ==
                               KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VAAPI
                         ? graph.vaapiImporter.get()
                         : nullptr;
    }

    if (selectedImporter &&
        *selectedImporter == KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE)
    {
      importRequest.readiness =
          KODI::VIDEO::LIBPLACEBO::ProducerReadinessEvidence::ContextOrdered(
              staged->primary, backend.executionContext);
    }

    const bool preparedResource = graph.preparationOwner &&
                                  graph.preparationOwner->HasPreparationFor(stagedIdentity);
    const auto admission = importer != nullptr && !preparedResource
                               ? importer->CanImport(importRequest)
                           : importer != nullptr
                               ? KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED
                               : KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::
                                     UNSUPPORTED_SOURCE;

    const RendererRealizationRouteKind selectedRoute =
        importer != nullptr
            ? ClassifyLibplaceboImporterRoute(importer->Kind())
            : RendererRealizationRouteKind::NONE;

    const auto retirePreGpuFailure =
        [&](RendererFrameRealizationFailureReason failureReason,
            RendererRouteFailureReason routeFailure,
            RendererRealizationRouteKind routeKind,
            RendererRealizationResourceRole resourceRole)
        {
          if (graph.preparationOwner &&
              graph.preparationOwner->HasPreparationFor(stagedIdentity))
          {
            const auto preparationRetirement = graph.preparationOwner->Retire();
            if (preparationRetirement !=
                KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
            {
              KODI_VULKAN_DIAGNOSTIC_LOGF(
                  LOGERROR,
                  "STANDALONE-LIBPLACEBO provisional resource retirement remains pending "
                  "picture={}:{}:{} status={}",
                  stagedIdentity.epoch, stagedIdentity.sequence,
                  stagedIdentity.timelineGeneration, static_cast<int>(preparationRetirement));
            }
          }

          // No GPU render work was issued. Remove the decoder CopyRef so this
          // picture cannot be re-imported every RenderUpdate(), then revoke this
          // renderer-local generation. Physical terminal release remains owned by
          // RenderManager through TryReleaseBuffer().
          graph.slots->ClearStagedSubmission(slot, backend.executionContext);
          const auto producerRetirement =
              graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime();
          if (producerRetirement.status ==
                  KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
              producerRetirement.status ==
                  KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
          {
            KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                       "STANDALONE-LIBPLACEBO render-target producer invalidation failed "
                       "handle={} status={} publicationGeneration={}",
                       handle.ToString(), static_cast<int>(producerRetirement.status),
                       producerRetirement.publicationGeneration);
          }

          const auto retired =
              graph.slots->Retire(slot, backend.executionContext);

          KODI_VULKAN_DIAGNOSTIC_LOGF(
              LOGDEBUG,
              "STANDALONE-LIBPLACEBO pre-GPU retirement handle={} retireStatus={} reason={}",
              handle.ToString(), static_cast<int>(retired), static_cast<int>(failureReason));

          outcome.realization = RendererFrameRealizationResult::PreGpuFailure(
              handle, stagedIdentity, failureReason, routeFailure, routeKind,
              resourceRole);
          return outcome;
        };

    if (importer == nullptr)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO unsupported source handle={} layout={} planes={} "
                 "selectedRoutePresent={} selectedImporterAdmission={}",
                 handle.ToString(), static_cast<int>(staged->picture->sourceColorState.layout.kind),
                 staged->picture->sourceColorState.layout.planeCount,
                 selectedImporter.has_value(), static_cast<int>(admission));

      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::UNSUPPORTED_SOURCE,
          RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE,
          RendererRealizationRouteKind::NONE,
          RendererRealizationResourceRole::PRIMARY);
    }

    const auto diagnosticSourceLayout =
        staged->picture->sourceColorState.layout.kind;

    const bool diagnosticHardwareLikeSource =
        diagnosticSourceLayout ==
            KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES ||
        diagnosticSourceLayout ==
            KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE;

    if (diagnosticHardwareLikeSource &&
        selectedRoute == RendererRealizationRouteKind::EXTERNAL_RESOURCE &&
        ConsumeB3FPrimaryExternalImportFailureDiagnostic())
    {
      constexpr auto diagnosticStatus =
          KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::
              EXTERNAL_TEXTURE_IMPORT_FAILED;

      CLog::LogF(
          LOGWARNING,
          "FS4-B3F diagnostic injected primary external import failure "
          "handle={} identity={}:{}:{} sourceLayout={} "
          "route=EXTERNAL_RESOURCE role=PRIMARY "
          "status=EXTERNAL_TEXTURE_IMPORT_FAILED",
          handle.ToString(),
          stagedIdentity.epoch,
          stagedIdentity.sequence,
          stagedIdentity.timelineGeneration,
          static_cast<int>(diagnosticSourceLayout));

      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::IMPORT_FAILED,
          ClassifyLibplaceboRouteFailure(diagnosticStatus),
          selectedRoute,
          RendererRealizationResourceRole::PRIMARY);
    }

    std::optional<KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportResult> importedResult;
    std::optional<KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity>
        preparedIdentity;
    if (preparedResource)
    {
      if (!graph.preparationOwner->IsCommittedFor(stagedIdentity) ||
          !graph.preparationOwner->Identity())
      {
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_FAILED,
            RendererRouteFailureReason::INTERNAL_ERROR, selectedRoute,
            RendererRealizationResourceRole::PRIMARY);
      }
      preparedIdentity = *graph.preparationOwner->Identity();
      auto handoff = graph.preparationOwner->TransferToPresentation(
          *preparedIdentity, stagedIdentity, staged->primary);
      if (handoff.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS ||
          !handoff.handoff)
      {
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_FAILED,
            ClassifyLibplaceboRouteFailure(handoff.status), selectedRoute,
            RendererRealizationResourceRole::PRIMARY);
      }
      if (handoff.handoff->imported.importer != importer->Kind())
      {
        const auto restore = graph.preparationOwner->RestoreRejectedHandoff(
            *preparedIdentity, stagedIdentity, staged->primary, handoff.handoff->imported);
        const auto retirement = restore ==
                                        KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                                    ? graph.preparationOwner->Retire()
                                    : restore;
        KODI_VULKAN_DIAGNOSTIC_LOGF(
            retirement == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                ? LOGDEBUG
                : LOGERROR,
            "STANDALONE-LIBPLACEBO rejected provisional importer kind; retirementStatus={}",
            static_cast<int>(retirement));
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_FAILED,
            RendererRouteFailureReason::INTERNAL_ERROR, selectedRoute,
            RendererRealizationResourceRole::PRIMARY);
      }
      importedResult.emplace();
      importedResult->status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
      importedResult->imported.emplace(std::move(handoff.handoff->imported));
    }
    else
      importedResult.emplace(importer->Import(importRequest));
    auto& imported = *importedResult;


    if (imported.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS ||
        !imported.imported)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO import failed handle={} status={}",
                 handle.ToString(), static_cast<int>(imported.status));

      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::IMPORT_FAILED,
          ClassifyLibplaceboRouteFailure(imported.status),
          selectedRoute,
          RendererRealizationResourceRole::PRIMARY);
    }

    const auto importedLayout =
        ToQualifiedImportedLayout(imported.imported->layout);

    if (!importedLayout)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STANDALONE-LIBPLACEBO imported layout qualification failed "
          "handle={} sampleDepth={} storageDepth={} bitShift={} planes={}",
          handle.ToString(),
          imported.imported->layout.sampleDepth,
          imported.imported->layout.storageDepth,
          imported.imported->layout.bitShift,
          imported.imported->layout.planes.size());

      // The candidate was never published to RendererSlots. Retire it through
      // the exact importer/backend pair that created it.
      const auto containment = preparedIdentity
                                   ? graph.preparationOwner->RestoreRejectedHandoff(
                                         *preparedIdentity, stagedIdentity, staged->primary,
                                         *imported.imported)
                                   : KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
      const auto retired = preparedIdentity && containment ==
                                                    KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                               ? graph.preparationOwner->Retire()
                           : preparedIdentity ? containment
                                              : importer->Retire(*imported.imported, backend);

      if (retired !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(
            LOGERROR,
            "STANDALONE-LIBPLACEBO unpublished import containment failed "
            "handle={} status={}",
            handle.ToString(), static_cast<int>(retired));
      }

      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::IMPORTED_LAYOUT_INVALID,
          RendererRouteFailureReason::INTERNAL_ERROR,
          selectedRoute,
          RendererRealizationResourceRole::PRIMARY);
    }

    const auto importedRepresentation = ToImportedRepresentation(*imported.imported);
    if (!importedRepresentation)
    {
      const auto restore = preparedIdentity
                               ? graph.preparationOwner->RestoreRejectedHandoff(
                                     *preparedIdentity, stagedIdentity, staged->primary,
                                     *imported.imported)
                               : KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
      const auto containment = preparedIdentity && restore ==
                                                       KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                                   ? graph.preparationOwner->Retire()
                               : preparedIdentity ? restore
                                                  : importer->Retire(*imported.imported, backend);
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO imported representation qualification failed "
                 "handle={} containmentStatus={}",
                 handle.ToString(), static_cast<int>(containment));
      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::IMPORTED_LAYOUT_INVALID,
          RendererRouteFailureReason::INTERNAL_ERROR,
          selectedRoute,
          RendererRealizationResourceRole::PRIMARY);
    }

    // This is deliberately a renderer-observation marker only. The codec
    // selects software decoding for the probe; importer selection remains the
    // ordinary production admission decision and the rest of the standalone
    // presentation path is unchanged.
    if (std::getenv("KODI_STAGE5_DIAGNOSTIC_P7_SOFTWARE_PRIMARY") != nullptr &&
        staged->picture->sourceColorState.classification ==
            KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGDEBUG,
          "STAGE5-P7 software-primary-import identity={}:{}:{} status=SUCCESS textures={} "
          "planes={} sampleDepth={} storageBits={} bitShift={} importer={} vaapi=false",
          stagedIdentity.epoch, stagedIdentity.sequence, stagedIdentity.timelineGeneration,
          importedLayout->importedTextureCount, importedLayout->libplaceboPlaneCount,
          importedLayout->packing.sampleDepth, importedLayout->packing.storageDepth,
          importedLayout->packing.bitShift,
          importer == graph.softwareImporter.get() ? "software" : "unexpected");
    }

    const bool candidateStructurallyValid =
        imported.imported->IsStructurallyValid();

    const bool candidateHasOwnedPlanes =
        imported.imported->HasValidPlanes();

    const bool candidateResourceMatches =
        imported.imported->resource == staged->primary;

    const bool candidateContextMatches =
        imported.imported->executionContext ==
        backend.executionContext;

    const auto attachStatus = preparedIdentity
                                  ? graph.slots->TryAttachImportedResource(
                                        slot, staged->primary, backend.executionContext,
                                        *imported.imported, *importer, backend)
                                  : graph.slots->AttachImportedResource(
                                        slot, staged->primary, backend.executionContext,
                                        *imported.imported, *importer, backend);

    if (attachStatus ==
            KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::ACCEPTED &&
        preparedIdentity)
    {
      const auto handoffAccepted =
          graph.preparationOwner->ConfirmPresentationHandoff(*preparedIdentity);
      if (handoffAccepted !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(
            LOGERROR,
            "STANDALONE-LIBPLACEBO presentation handoff confirmation failed status={}",
            static_cast<int>(handoffAccepted));
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED,
            RendererRouteFailureReason::INTERNAL_ERROR, selectedRoute,
            RendererRealizationResourceRole::PRIMARY);
      }
    }


    if (attachStatus !=
        KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::ACCEPTED)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STANDALONE-LIBPLACEBO import publication failed "
          "handle={} status={} structural={} ownedPlanes={} "
          "resourceMatch={} contextMatch={}",
          handle.ToString(),
          static_cast<int>(attachStatus),
          candidateStructurallyValid,
          candidateHasOwnedPlanes,
          candidateResourceMatches,
          candidateContextMatches);

      // A provisional handoff retains graph ownership until the presentation slot accepts it.
      // Return it to the exact preparation transaction before attempting retirement.
      if (preparedIdentity)
      {
        const auto restore = graph.preparationOwner->RestoreRejectedHandoff(
            *preparedIdentity, stagedIdentity, staged->primary, *imported.imported);
        const auto containment = restore ==
                                         KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                                     ? graph.preparationOwner->Retire()
                                     : restore;
        if (containment !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
        {
          KODI_VULKAN_DIAGNOSTIC_LOGF(
              LOGERROR,
              "STANDALONE-LIBPLACEBO rejected import containment failed "
              "handle={} status={}",
              handle.ToString(),
              static_cast<int>(containment));
        }
      }
      return retirePreGpuFailure(
          RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED,
          ClassifyRendererSlotImportFailure(attachStatus),
          selectedRoute,
          RendererRealizationResourceRole::PRIMARY);
    }

    outcome.realization = RendererFrameRealizationResult::ImportedRepresentationPublished(
        {stagedIdentity, handle,
         transaction.authorization ? transaction.authorization->rendererExecutionGeneration : 0,
         *importedRepresentation});
    outcome.realization.routeKind = selectedRoute;
    outcome.realization.resourceRole = RendererRealizationResourceRole::PRIMARY;

    const auto* stagedRequest = staged->execution.ProcessRequest();
    const bool residualFel = stagedRequest &&
                             KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(
                                 *stagedRequest);
    if (residualFel)
    {
      const auto& contributors = staged->execution.contributors;
      const bool enhancementPresent = contributors.enhancement.has_value();
      const bool exactAssociation =
          enhancementPresent && contributors.primary == contributors.enhancement->identity;
      const bool auxiliaryLeasePresent =
          staged->layeredResources &&
          staged->layeredResources->Resources().auxiliaryResources.size() == 1 &&
          staged->layeredResources->Resources().auxiliaryResources.front().role ==
              KODI::VIDEO::LIBPLACEBO::PresentationResourceRole::ENHANCEMENT_LAYER;
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGDEBUG,
          "STAGE5-FEL association readiness stage=realization handle={} identity={}:{}:{} "
          "primarySequence={} primaryTimeline={} expectedEnhancementSequence={} "
          "enhancementPresent={} enhancementSequence={} enhancementTimeline={} decoderEpoch={} "
          "nlqActive={} exactAssociation={} auxiliaryLeasePresent={} "
          "rendererSlotAuxiliaryPresent={} enhancementImportAttempted={} result={}",
          handle.ToString(), stagedIdentity.epoch, stagedIdentity.sequence,
          stagedIdentity.timelineGeneration, contributors.primary.packetSequence,
          contributors.primary.timelineGeneration, contributors.primary.packetSequence,
          enhancementPresent,
          enhancementPresent ? contributors.enhancement->identity.packetSequence : 0,
          enhancementPresent ? contributors.enhancement->identity.timelineGeneration : 0,
          enhancementPresent ? contributors.enhancement->decoderEpoch : 0,
          KODI::VIDEO::RequiresDolbyVisionResidualReconstruction(
              stagedRequest->source.dolbyVisionReshape),
          exactAssociation, auxiliaryLeasePresent, auxiliaryLeasePresent, auxiliaryLeasePresent,
          auxiliaryLeasePresent ? "READY_FOR_ENHANCEMENT_IMPORT" : "MISSING_EXACT_AUXILIARY");
    }

    if (staged->layeredResources)
    {
      const auto& layered = *staged->layeredResources;
      const auto& sourceInputs = layered.SourceInputs();
      const auto& resources = layered.Resources();
      if (!sourceInputs.IsStructurallyValid() || !sourceInputs.HasEnhancement() ||
          !sourceInputs.EnhancementImportOwner() || resources.auxiliaryResources.size() != 1 ||
          resources.auxiliaryResources.front().role !=
              KODI::VIDEO::LIBPLACEBO::PresentationResourceRole::ENHANCEMENT_LAYER ||
          transaction.resources.auxiliaryResources != resources.auxiliaryResources)
      {
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED,
            RendererRouteFailureReason::INTERNAL_ERROR,
            RendererRealizationRouteKind::NONE,
            RendererRealizationResourceRole::AUXILIARY);
      }

      const auto& enhancementLease = resources.auxiliaryResources.front();
      const KODI::VIDEO::LIBPLACEBO::LibplaceboSecondaryContributorImportRequest enhancementRequest{
          sourceInputs.EnhancementImportOwner(), enhancementLease, backend.executionContext, backend};
      if (graph.softwareImporter->CanImportSecondary(enhancementRequest) !=
          KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImportAdmission::ACCEPTED)
      {
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::UNSUPPORTED_SOURCE,
            RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE,
            RendererRealizationRouteKind::HOST_PLANES,
            RendererRealizationResourceRole::AUXILIARY);
      }

      auto enhancement = graph.softwareImporter->ImportSecondary(enhancementRequest);
      if (enhancement.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS ||
          !enhancement.imported)
      {
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_FAILED,
            ClassifyLibplaceboRouteFailure(enhancement.status),
            RendererRealizationRouteKind::HOST_PLANES,
            RendererRealizationResourceRole::AUXILIARY);
      }

      const auto enhancementAttach = graph.slots->AttachImportedResource(
          slot, enhancementLease, backend.executionContext, *enhancement.imported,
          *graph.softwareImporter, backend);
      if (enhancementAttach != KODI::VIDEO::LIBPLACEBO::RendererSlotImportStatus::ACCEPTED)
      {
        if (enhancement.imported->HasValidPlanes())
          static_cast<void>(graph.softwareImporter->Retire(*enhancement.imported, backend));
        return retirePreGpuFailure(
            RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED,
            ClassifyRendererSlotImportFailure(enhancementAttach),
            RendererRealizationRouteKind::HOST_PLANES,
            RendererRealizationResourceRole::AUXILIARY);
      }

      if (const auto enhancementRepresentation = ToImportedRepresentation(*enhancement.imported))
      {
        outcome.realization.enhancementImportedRepresentation =
            RendererDolbyEnhancementObservation{
                staged->execution.contributors.enhancement->identity,
                handle,
                transaction.authorization
                    ? transaction.authorization->rendererExecutionGeneration
                    : 0,
                *enhancementRepresentation};
      }
    }

    KODI::VIDEO::QualifiedVideoExecution execution = staged->execution;
    if (auto* request = std::get_if<KODI::VIDEO::VideoColorRenderRequest>(&execution.value))
    {
      request->importedLayout = *importedLayout;
    }

    const KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity previousVisibleContent =
        residualFel && target.CurrentContent()
            ? target.CurrentContent()->identity
            : KODI::VIDEO::LIBPLACEBO::RenderTargetContentIdentity{};
    const uint64_t previousProducerPublicationGeneration =
        residualFel
            ? graph.outputPreparationRenderTargetProducer.GetSnapshot().publicationGeneration
            : 0;
    if (residualFel)
      LogStage5VisibleTarget(graph, "before-realization", handle);

    static const auto felQ1ExecutionApi = CreateOpenGLLibplaceboFelQ1ExecutionApi();

    const auto render = graph.executor->ExecutePrimary(
        *graph.backend, *graph.core, *graph.completionProvider, *graph.slots,
        target, slot, staged->picture->identity, staged->primary, execution,
        fieldRealization, graph.gpuStageFences.get(), &felQ1ExecutionApi);

    KODI::VIDEO::FelVideoCapture::GetInstance().ObserveRenderResult(
        staged->picture->identity, target.Descriptor().identity.targetGeneration,
        render.work.workGeneration, "production-target",
        render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
            render.completion.has_value(),
        render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
            ? nullptr
            : std::to_string(static_cast<int>(render.status)).c_str());

    if (const auto* process = execution.ProcessRequest())
    {
      outcome.realization.dolbyExecution = RendererDolbyExecutionObservation{
          process->source.dolbyVision.has_value(),
          true,
          outcome.realization.enhancementImportedRepresentation.has_value(),
          process->source.dolbyVisionReshape.hasNlq,
          render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS,
          std::nullopt};
    }


    // The importer owns the source lifetime after AttachImportedResource; the
    // staged CopyRef is now redundant even if render issued/failed and is
    // never used to retry a possibly-issued operation.
    graph.slots->ClearStagedSubmission(slot, backend.executionContext);

    if (render.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    {
      const auto producerRetirement =
          graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime();
      if (producerRetirement.status ==
              KODI::VIDEO::OutputPreparationProducerPublicationStatus::INVALID ||
          producerRetirement.status ==
              KODI::VIDEO::OutputPreparationProducerPublicationStatus::GENERATION_EXHAUSTED)
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                   "STANDALONE-LIBPLACEBO render-target producer invalidation failed "
                   "handle={} status={} publicationGeneration={}",
                   handle.ToString(), static_cast<int>(producerRetirement.status),
                   producerRetirement.publicationGeneration);
      }
      if (residualFel)
      {
        const auto& visibleAfterFailure = target.CurrentContent();
        const bool preservedPrevious = previousVisibleContent.IsValid() && visibleAfterFailure &&
                                       visibleAfterFailure->identity == previousVisibleContent;
        KODI_VULKAN_DIAGNOSTIC_LOGF(
            LOGDEBUG,
            "STAGE5-PRESENT realization failure handle={} status={} work={} targetMutated={} "
            "previousVisibleHandle={} previousPublicationGeneration={} "
            "retiredPublicationGeneration={} preservedPrevious={}",
            handle.ToString(), static_cast<int>(render.status), render.work.workGeneration,
            !preservedPrevious,
            previousVisibleContent.IsValid() &&
                    previousVisibleContent.renderedWork.resource.primaryHandle
                ? previousVisibleContent.renderedWork.resource.primaryHandle->ToString()
                : "none",
            previousProducerPublicationGeneration,
            producerRetirement.publicationGeneration, preservedPrevious);
        LogStage5VisibleTarget(graph, "after-realization-failure", handle);
      }
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR, "STANDALONE-LIBPLACEBO render failed handle={} work={} status={}",
                 handle.ToString(), render.work.workGeneration, static_cast<int>(render.status));
      return {};
    }

    if (!render.completion ||
        !KODI::VIDEO::LIBPLACEBO::PresentationTransactionFactory::BindIssuedCompletion(
             transaction, render.work, *render.completion)
             .IsAccepted())
    {
      // Rendering has already issued. Do not reclassify this as pre-GPU
      // failure or release a newer slot; the existing exact work/completion
      // records remain authoritative for later retirement.
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO issued work missing transaction completion binding "
                 "handle={} transactionGeneration={} work={}",
                 handle.ToString(), transaction.identity.transactionGeneration,
                 render.work.workGeneration);
      return outcome;
    }
    renderedDolbyInput = render.dolbyVisionInput;

    const KODI::VIDEO::VideoOutputColorState* desiredOutput = nullptr;
    if (const auto* process = execution.ProcessRequest())
      desiredOutput = &process->desiredOutput;
    else if (const auto* direct = execution.DirectAuthorization())
      desiredOutput = &direct->desiredOutput;

    const auto& descriptor = target.Descriptor();
    if (desiredOutput == nullptr ||
        !KODI::VIDEO::IsVideoColorOutputStateValid(*desiredOutput) ||
        !descriptor.IsStructurallyValid())
    {
      const auto producerRetirement =
          graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime();
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO render-target producer publication rejected "
                 "handle={} desiredOutput={} targetValid={} retirementStatus={}",
                 handle.ToString(), desiredOutput != nullptr, descriptor.IsStructurallyValid(),
                 static_cast<int>(producerRetirement.status));
      return {};
    }

    const auto producerPublication =
        graph.outputPreparationRenderTargetProducer.PublishAvailable(
            backend.executionContext.contextGeneration, desiredOutput->encoding,
            KODI::VIDEO::OutputColorRange::FULL, descriptor.width, descriptor.height,
            KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
            KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED);
    if (producerPublication.status !=
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED &&
        producerPublication.status !=
            KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED)
    {
      const auto producerRetirement =
          graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime();
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STANDALONE-LIBPLACEBO render-target producer publication failed "
                 "handle={} status={} publicationGeneration={} retirementStatus={}",
                 handle.ToString(), static_cast<int>(producerPublication.status),
                 producerPublication.publicationGeneration,
                 static_cast<int>(producerRetirement.status));
      return {};
    }

  }


  // Q2C.5C retained field realization:
  //
  // Decoder staging is intentionally shorter-lived than renderer ownership.
  // If a different exact field/pass is requested after staging has been
  // cleared, rebuild only the call-scoped execution evidence from the exact
  // retained execution and imported resource.  Never re-import the picture and
  // never recover policy from VideoPicture after its staging lifetime ended.
  {
    const auto& currentContent = target.CurrentContent();
    const bool requestedFieldAlreadyReady =
        currentContent && currentContent->IsPresentable() &&
        currentContent->identity.renderedWork.fieldRealization == fieldRealization;

    if (!requestedFieldAlreadyReady)
    {
      KODI::VIDEO::LIBPLACEBO::RendererSlotHandle retainedSlot;
      const auto retainedExecution =
          graph.slots->FindRetainedExecution(
              handle, backend.executionContext, &retainedSlot);

      if (retainedExecution)
      {
        if (retainedSlot != transaction.identity.rendererSlot)
          return outcome;
        const auto retainedSnapshot = graph.slots->Snapshot(retainedSlot);
        const auto* retainedIdentity = retainedExecution->Identity();
        const auto* retainedHandle = retainedExecution->Handle();

        if (!retainedSnapshot || retainedIdentity == nullptr ||
            retainedHandle == nullptr ||
            *retainedHandle != handle ||
            retainedSnapshot->resources.primary.primaryHandle != handle ||
            !SamePresentation(*retainedIdentity, retainedSnapshot->presentationIdentity) ||
            !SamePresentation(*retainedIdentity, transaction.identity.presentation) ||
            retainedSnapshot->resources.primary != transaction.resources.primary)
        {
          return outcome;
        }

        // The slot retains policy/execution authority while resourceStates
        // retain the imported storage lifetime.  Copy the authority for this
        // call and bind it to immutable evidence from that same exact import.
        KODI::VIDEO::QualifiedVideoExecution execution = *retainedExecution;

        {
          auto importedBorrow =
              graph.slots->AcquireImportedResourceBorrow(
                  retainedSlot,
                  *retainedIdentity,
                  retainedSnapshot->resources.primary,
                  backend.executionContext);

          if (!importedBorrow.IsAccepted() || !importedBorrow.borrow)
            return outcome;

          const auto importedLayout =
              ToQualifiedImportedLayout(importedBorrow.borrow->Bundle().layout);

          if (!importedLayout)
            return outcome;

          if (auto* process =
                  std::get_if<KODI::VIDEO::VideoColorRenderRequest>(
                      &execution.value))
          {
            process->importedLayout = *importedLayout;
          }

          // The temporary borrow ends here. ExecutePrimary acquires its own
          // exact lifetime borrow for the GPU issue below.
        }

        static const auto felQ1ExecutionApi = CreateOpenGLLibplaceboFelQ1ExecutionApi();
        const auto render =
            graph.executor->ExecutePrimary(
                *graph.backend,
                *graph.core,
                *graph.completionProvider,
                *graph.slots,
                target,
                retainedSlot,
                *retainedIdentity,
                retainedSnapshot->resources.primary,
                execution,
                fieldRealization,
                graph.gpuStageFences.get(),
                &felQ1ExecutionApi);

        KODI::VIDEO::FelVideoCapture::GetInstance().ObserveRenderResult(
            *retainedIdentity, target.Descriptor().identity.targetGeneration,
            render.work.workGeneration, "production-target",
            render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
                render.completion.has_value(),
            render.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS
                ? nullptr
                : std::to_string(static_cast<int>(render.status)).c_str());

        if (render.status !=
            KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
        {
          // Preserve the existing ExecutePrimary failure semantics.  This
          // operation may already have issued GPU work, so it must not be
          // forged into RendererFrameRealizationResult::PRE_GPU_FAILURE.
          const auto producerRetirement =
              graph.outputPreparationRenderTargetProducer.RetirePhysicalLifetime();

          if (producerRetirement.status ==
                  KODI::VIDEO::
                      OutputPreparationProducerPublicationStatus::INVALID ||
              producerRetirement.status ==
                  KODI::VIDEO::
                      OutputPreparationProducerPublicationStatus::
                          GENERATION_EXHAUSTED)
          {
            KODI_VULKAN_DIAGNOSTIC_LOGF(
                LOGERROR,
                "STANDALONE-LIBPLACEBO retained-field producer "
                "invalidation failed handle={} status={} "
                "publicationGeneration={}",
                handle.ToString(),
                static_cast<int>(producerRetirement.status),
                producerRetirement.publicationGeneration);
          }

          KODI_VULKAN_DIAGNOSTIC_LOGF(
              LOGERROR,
              "STANDALONE-LIBPLACEBO retained-field render failed "
              "handle={} work={} field={} pass={} status={}",
              handle.ToString(),
              render.work.workGeneration,
              static_cast<int>(fieldRealization.field),
              static_cast<int>(fieldRealization.pass),
              static_cast<int>(render.status));

          return outcome;
        }

        if (!render.completion ||
            !KODI::VIDEO::LIBPLACEBO::PresentationTransactionFactory::BindIssuedCompletion(
                 transaction, render.work, *render.completion)
                 .IsAccepted())
        {
          KODI_VULKAN_DIAGNOSTIC_LOGF(
              LOGERROR,
              "STANDALONE-LIBPLACEBO issued retained-field work missing transaction "
              "completion binding handle={} transactionGeneration={} work={}",
              handle.ToString(), transaction.identity.transactionGeneration,
              render.work.workGeneration);
          return outcome;
        }
        renderedDolbyInput = render.dolbyVisionInput;
      }
    }
  }

  const auto exactSlot = graph.slots->FindSlotForPresentation(handle, backend.executionContext);
  const auto slotSnapshot = exactSlot ? graph.slots->Snapshot(*exactSlot) : std::nullopt;
  const auto& current = target.CurrentContent();
  outcome.exactContentReady =
      slotSnapshot && current && current->IsPresentable() &&
      SamePresentation(current->presentation, slotSnapshot->presentationIdentity) &&
      slotSnapshot->resources.primary.primaryHandle == handle &&
      current->identity.renderedWork.fieldRealization == fieldRealization &&
      current->identity.renderedWork.slot == transaction.identity.rendererSlot &&
      current->identity.renderedWork.resource == transaction.resources.primary;

  if (outcome.exactContentReady && !slotSnapshot->resourceStates.empty())
  {
    const auto& work = current->identity.renderedWork;
    const auto& records = slotSnapshot->resourceStates.front().renderWork;
    outcome.completionBindingReady = std::any_of(
        records.cbegin(), records.cend(),
        [&](const auto& record)
        {
          return record.content == current->identity &&
                 record.completion.IsExactFor(transaction.executionContext, work);
        });
  }

  const auto producer = graph.outputPreparationRenderTargetProducer.GetSnapshot();
  const auto& descriptor = graph.target->Descriptor();
  outcome.producerReady =
      outcome.exactContentReady && outcome.completionBindingReady && producer.IsValid() &&
      producer.facts.availability == KODI::VIDEO::OutputPreparationAvailability::AVAILABLE &&
      producer.facts.executionContextGeneration == backend.executionContext.contextGeneration &&
      producer.facts.allocationWidth == descriptor.width &&
      producer.facts.allocationHeight == descriptor.height &&
      producer.facts.format ==
          KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  if (outcome.producerReady)
  {
    outcome.realization.processingTarget = producer.facts.format;

    // Only the render issued by this realization call can provide the witness.
    // Existing already-presentable content has no freshly qualified RPU result.
    if (outcome.realization.dolbyExecution && renderedDolbyInput)
    {
      switch (*renderedDolbyInput)
      {
        case KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionInputEvidence::ATTACHED:
          outcome.realization.dolbyExecution->qualifiedRpuRenderInputAttached = true;
          break;
        case KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionInputEvidence::ABSENT:
          outcome.realization.dolbyExecution->qualifiedRpuRenderInputAttached = false;
          break;
        case KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionInputEvidence::UNOBSERVED:
          break;
      }
    }
  }
  return outcome;
}
} // namespace

CBaseRenderer* CRendererLibplacebo::Create(CVideoBuffer*)
{
  // S11.1 registers only a fail-closed shell. S11.2 owns construction of the
  // exact current-context backend and the runtime composition.
  return new CRendererLibplacebo(nullptr);
}

bool CRendererLibplacebo::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo", CRendererLibplacebo::Create);
  return true;
}

CRendererLibplacebo::CRendererLibplacebo(std::unique_ptr<ILibplaceboBackend> backend,
                                         LibplaceboRendererApi rendererApi)
  : m_backend(std::move(backend)),
    m_rendererApi(rendererApi)
{
}

CRendererLibplacebo::~CRendererLibplacebo()
{
  UnInit();
}

std::optional<KODI::VIDEO::RendererCapabilitySnapshot>
CRendererLibplacebo::GetRendererCapabilitySnapshot() const
{
  if (!m_graph || !m_graph->backend || !m_graph->IsComplete())
    return std::nullopt;

  return m_graph->capabilitySnapshot;
}

std::optional<KODI::VIDEO::RendererOperationQualification>
CRendererLibplacebo::QualifyRendererOperation(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourceQualificationRequest& request) const
{
  if (!m_graph || !m_graph->backend)
    return std::nullopt;

  return KODI::VIDEO::LIBPLACEBO::QualifyLibplaceboResourceOperation(
      m_graph->backend->Snapshot(), request);
}

RendererExecutionBindStatus CRendererLibplacebo::OnRendererExecutionGenerationBound(
    uint64_t generation) noexcept
{
  m_boundRendererExecutionGeneration = generation;

  // RenderManager PreInit runs before Wayland has created and made current its
  // first OpenGL context.  It publishes this unconfigured shell only so the
  // manager can reserve its exact execution lifetime; no frame can be
  // admitted because IsConfigured remains false.  The later, render-thread
  // Configure transaction constructs a fresh context-bound candidate and
  // validates that candidate before publication.  A graph that already
  // exists, however, must still acknowledge the exact prepared lifetime.
  if (!m_graph && m_lifecycle == StandaloneLibplaceboLifecycle::UNCONFIGURED)
    return RendererExecutionBindStatus::ACCEPTED;

  return PromotePreparedGraph(generation);
}

bool CRendererLibplacebo::InitializeLibplacebo()
{
  if (m_backend == nullptr || m_backendShutdown)
    return false;

  if (m_core != nullptr)
  {
    m_initialized = m_slots != nullptr && m_core->IsExactFor(m_backend->Snapshot());
    return m_initialized;
  }

  const LibplaceboBackendSnapshot snapshot = m_backend->Snapshot();
  if (!snapshot.IsReady())
    return false;

  auto core = std::make_unique<CLibplaceboRenderCore>(m_rendererApi);
  if (!core->Initialize(snapshot))
    return false;

  if (!core->IsExactFor(m_backend->Snapshot()))
  {
    core->Shutdown();
    return false;
  }

  auto slots = std::make_unique<CLibplaceboRendererSlots>(NUM_BUFFERS);
  m_core = std::move(core);
  m_slots = std::move(slots);
  m_initialized = true;
  return true;
}

bool CRendererLibplacebo::PrepareStandaloneGraph(
    const StandaloneVideoRenderExtent& videoRenderExtent)
{
  if (m_boundRendererExecutionGeneration != 0 || m_graph != nullptr)
    return false;

  auto* windowSystem = dynamic_cast<CWinSystemWaylandEGLContextGL*>(CServiceBroker::GetWinSystem());
  if (windowSystem == nullptr)
    return false;
  const auto context = windowSystem->GetOpenGLContextLifetimeSnapshot();
  if (!context.IsCurrent())
    return false;
  const auto backendContext = CWaylandOpenGLLibplaceboContextAdapter::AcquireCurrent(
      *windowSystem, context.generation);
  if (!backendContext)
    return false;

  // The render surface qualifies presentation/backbuffer access only. The
  // private target is a video-processing raster and is sized independently.
  const auto renderSurface = windowSystem->GetOpenGLRenderSurfaceLifetimeSnapshot();
  if (!renderSurface.IsCurrent() || renderSurface.contextGeneration != context.generation ||
      renderSurface.pixelWidth == 0 || renderSurface.pixelHeight == 0)
  {
    return false;
  }

  auto graph = std::make_shared<StandaloneGraph>();
  graph->windowSystem = windowSystem;
  graph->contextGeneration = context.generation;
  std::shared_ptr<CStandaloneGraphRetirementObserver> retirementObserver;

  const auto discard = [&graph, windowSystem, generation = context.generation]()
  {
    if (const auto lease = windowSystem->AcquireOpenGLContextLease(generation))
      static_cast<void>(graph->Retire(*lease));
    graph->observerRegistration.Reset();
  };

  graph->presentationCoordinator = std::make_unique<CLibplaceboPresentationCoordinator>();
  if (CLibplaceboGpuStageFenceTrace::IsEnabled())
  {
    graph->gpuStageFences = std::make_unique<CLibplaceboGpuStageFenceTrace>();
    KODI_VULKAN_DIAGNOSTIC_LOG(LOGINFO, "STAGE5-GPU-STAGE enabled capacity=64");
  }
  graph->vaapiExporter = std::make_unique<CVaapiDmaBufExportAdapter>();

  auto bundle = CreateOpenGLLibplaceboBackendBundle(
      *windowSystem, *backendContext, *graph->presentationCoordinator, graph->gpuStageFences.get(),
      *graph->vaapiExporter, COMPLETION_CAPACITY, NUM_BUFFERS * PL_MAX_PLANES);
  if (!bundle)
  {
    discard();
    return false;
  }
  static_cast<KODI::VIDEO::LIBPLACEBO::LibplaceboBackendBundle&>(*graph) = std::move(*bundle);

  const auto snapshot = graph->backend->Snapshot();
  if (snapshot.executionContext.contextGeneration != context.generation)
  {
    discard();
    return false;
  }

  graph->core = std::make_unique<CLibplaceboRenderCore>(
      m_rendererApi, KODI::VIDEO::LIBPLACEBO::CreateOpenGLLibplaceboRenderExecutionApi());
  if (!graph->core->Initialize(snapshot) || !graph->core->IsExactFor(snapshot))
  {
    discard();
    return false;
  }

  graph->slots = std::make_unique<CLibplaceboRendererSlots>(NUM_BUFFERS);
  auto target = graph->targetRealizer->Create(
      snapshot, {snapshot.executionContext, videoRenderExtent.width, videoRenderExtent.height});
  if (target.status != LibplaceboRenderTargetStatus::SUCCESS || !target.target)
  {
    discard();
    return false;
  }
  graph->target = std::move(target.target);
  graph->isolatedTargets = std::make_unique<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool>(
      STANDALONE_TARGET_POOL_CAPACITY);
  graph->stablePresentation =
      std::make_unique<KODI::VIDEO::LIBPLACEBO::CLibplaceboStablePresentationOwner>();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG, "STAGE5-PRESENTATION target-pool capacity={}", STANDALONE_TARGET_POOL_CAPACITY);
  graph->executor = std::make_unique<CLibplaceboRenderExecutor>();
  graph->presentationLayoutOwner = std::make_unique<CLibplaceboPresentationLayoutOwner>();

  if (!graph->IsExactCurrent())
  {
    discard();
    return false;
  }

  retirementObserver = std::make_shared<CStandaloneGraphRetirementObserver>(graph);
  graph->observerRegistration =
      windowSystem->RegisterOpenGLContextRetirementObserver(retirementObserver);
  if (!graph->observerRegistration.IsRegistered() || !graph->IsExactCurrent())
  {
    discard();
    return false;
  }

  m_retirementObserver = std::move(retirementObserver);
  m_terminalPhysicalOwnershipTransferred = false;
  m_graph = std::move(graph);
  m_lifecycle = StandaloneLibplaceboLifecycle::PREPARED_CONTEXT;
  return true;
}

RendererExecutionBindStatus CRendererLibplacebo::PromotePreparedGraph(uint64_t generation) noexcept
{
  if (generation == 0 || !m_graph ||
      m_lifecycle != StandaloneLibplaceboLifecycle::PREPARED_CONTEXT)
  {
    return RendererExecutionBindStatus::CONTAINED;
  }
  if (!m_graph->IsExactCurrent())
    return RendererExecutionBindStatus::STALE_CONTEXT;

  const auto backendSnapshot = m_graph->backend->Snapshot();
  if (!backendSnapshot.executionContext.IsValid() ||
      backendSnapshot.executionContext.backendType !=
          KODI::RENDERING::GraphicsBackendType::OPENGL ||
      backendSnapshot.executionContext.contextGeneration != m_graph->contextGeneration)
    return RendererExecutionBindStatus::STALE_CONTEXT;

  if (!m_graph->preparationOwner)
  {
    try
    {
      m_graph->preparationOwner =
          std::make_unique<KODI::VIDEO::LIBPLACEBO::CLibplaceboResourcePreparationOwner>(generation);
    }
    catch (...)
    {
      return RendererExecutionBindStatus::CONTAINED;
    }
  }

  m_graph->executionQualified = true;
  m_graph->telemetryExecutionContext = backendSnapshot.executionContext;
  m_graph->telemetryOwnerIdentity = generation;
  m_graph->telemetryExecutionGeneration = generation;
  m_graph->admissionClosed = false;
  m_lifecycle = StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED;
  return RendererExecutionBindStatus::ACCEPTED;
}

void CRendererLibplacebo::OnRendererExecutionGenerationPublished() noexcept
{
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->executionQualified || m_boundRendererExecutionGeneration == 0 ||
      m_graph->telemetryExecutionGeneration != m_boundRendererExecutionGeneration)
  {
    return;
  }

  static_cast<void>(KODI::UTILS::GpuTelemetryStore::GetInstance().PublishDeviceAuthority(
      m_graph->telemetryExecutionContext, m_graph->telemetryOwnerIdentity,
      m_graph->telemetryExecutionGeneration));
}

KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence
CRendererLibplacebo::PrepareResourceForQualification(
    std::shared_ptr<const VideoPicture> picture,
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity)
{
  using namespace KODI::VIDEO::LIBPLACEBO;
  LibplaceboResourcePreparationEvidence result;
  result.identity = identity;
  if (!m_graph || !m_graph->preparationOwner || !m_graph->backend ||
      m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent() || identity.graphGeneration != m_boundRendererExecutionGeneration)
  {
    result.status = LibplaceboOperationStatus::STALE_CONTEXT;
    return result;
  }

  const auto backend = m_graph->backend->Snapshot();
  if (!picture || identity.executionContext != backend.executionContext ||
      identity.executionDomain != backend.executionDomain)
  {
    result.status = LibplaceboOperationStatus::INVALID_REQUEST;
    return result;
  }
  const auto route = ResolveLibplaceboPrimaryFrameRoute(
      picture->sourceColorState.layout.kind, picture->vulkanDecodedPicture != nullptr);
  ILibplaceboFrameImporter* importer = nullptr;
  if (route == LibplaceboFrameImporterKind::SOFTWARE)
    importer = m_graph->softwareImporter.get();
  else if (route == LibplaceboFrameImporterKind::VAAPI)
    importer = m_graph->vaapiImporter.get();
  if (!importer)
  {
    result.status = LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  return m_graph->preparationOwner->Prepare(*m_graph->backend, *importer, std::move(picture),
                                             identity);
}

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus CRendererLibplacebo::CommitPreparedResource(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationIdentity& identity)
{
  if (!m_graph || !m_graph->preparationOwner || !m_graph->IsExactCurrent() ||
      identity.graphGeneration != m_boundRendererExecutionGeneration)
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_CONTEXT;
  return m_graph->preparationOwner->Commit(identity);
}

KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus CRendererLibplacebo::RetirePreparedResource()
{
  if (!m_graph || !m_graph->preparationOwner)
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS;
  if (!m_graph->IsExactCurrent())
    return KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::STALE_CONTEXT;
  return m_graph->preparationOwner->Retire();
}

bool CRendererLibplacebo::Configure(const VideoPicture& picture,
                                     float fps,
                                     unsigned int orientation)
{
  if (picture.videoBuffer == nullptr)
    return false;

  // CBaseRenderer owns the authoritative source/view/destination geometry.
  // Resolve it before constructing the graph so the seed target is created
  // from the semantic video raster, not from the Wayland backing allocation.
  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;
  m_fps = fps;
  m_iFlags =
      GetFlagsChromaPosition(picture.chroma_position) | GetFlagsStereoMode(picture.stereoMode);

  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  const auto videoRenderExtent = ResolveStandaloneVideoRenderExtent(m_destRect);
  if (!videoRenderExtent)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STANDALONE-LIBPLACEBO invalid semantic video-render extent "
               "destination={:.3f},{:.3f}->{:.3f},{:.3f}",
               m_destRect.x1, m_destRect.y1, m_destRect.x2, m_destRect.y2);
    return false;
  }

  bool graphReady = false;
  if (m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED)
  {
    graphReady = m_graph && m_graph->IsExactCurrent();
  }
  else if (m_lifecycle == StandaloneLibplaceboLifecycle::PREPARED_CONTEXT && m_graph &&
           m_graph->IsExactCurrent())
  {
    graphReady = true;
  }
  else
  {
    graphReady = PrepareStandaloneGraph(*videoRenderExtent);
  }

  if (!graphReady)
    return false;

  // This concrete renderer has now selected the standalone libplacebo
  // execution method for this renderer lifetime. Publish that fact through
  // the existing RenderManager callback before capability collection.
  ReportRenderMethodChanged(RENDER_METHOD_STANDALONE_LIBPLACEBO);
  return true;
}

bool CRendererLibplacebo::IsConfigured()
{
  return m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED && m_graph &&
         m_graph->executionQualified;
}

void CRendererLibplacebo::AddVideoPicture(const VideoPicture&, int)
{
}

void CRendererLibplacebo::AddVideoPicture(const VideoPicture&, const RenderFrameHandle&)
{
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(const VideoPicture&,
                                                                 const RenderFrameHandle&)
{
  return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
          RendererSubmissionDisposition::CALLER_RETAINED};
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::VideoColorRenderRequest& color)
{
  return SubmitVideoPicture(picture, handle,
                            KODI::VIDEO::QualifiedVideoExecution::Process(color));
}

RendererSubmissionResult CRendererLibplacebo::SubmitVideoPicture(
    const VideoPicture& picture,
    const RenderFrameHandle& handle,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  if (!m_graph)
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->executionQualified || m_graph->admissionClosed || !m_graph->IsLifetimeCurrent() ||
      !handle.HasGeneration() || handle.index < 0 || picture.videoBuffer == nullptr ||
      !execution.IsGenerationQualified() || execution.Identity() == nullptr ||
      execution.Handle() == nullptr || !SamePresentation(picture.identity, *execution.Identity()) ||
      *execution.Handle() != handle ||
      execution.RendererExecutionGeneration() != GetRendererExecutionGeneration())
  {
    return {RendererSubmissionStatus::STALE_HANDLE, RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (const auto* color = execution.ProcessRequest();
      color && !KODI::VIDEO::ValidateVideoColorRenderRequestTransportFieldAware(
                   *color, handle, picture.identity))
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};

  // Contributor facts in the execution contract must describe the exact
  // decoded contributor retained by this picture. This is a transport proof,
  // not an association heuristic: a malformed enhancement never reaches a
  // renderer reservation or an importer.
  if (execution.contributors.enhancement)
  {
    if (!picture.enhancementContributor ||
        execution.contributors.primary != picture.sourceContributorIdentity ||
        execution.contributors.enhancement->identity !=
            picture.enhancementContributor->GetIdentity() ||
        execution.contributors.enhancement->decoderEpoch !=
            picture.enhancementContributor->GetFacts().decoderEpoch)
    {
      return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }
  }

  const auto snapshot = m_graph->backend->Snapshot();
  KODI::VIDEO::LIBPLACEBO::PresentationResourceSet resources =
      KODI::VIDEO::LIBPLACEBO::PresentationResourceSet::SinglePrimary(picture.identity, handle);
  std::optional<KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources> layeredResources;
  if (IsPackedProfile7EnhancementImportAdmitted(picture, execution))
  {
    if (const auto* process = execution.ProcessRequest())
    {
      // This is armed only by the existing player-information window. The
      // exact decoded contributors are sampled before import; no frame is
      // retained and ordinary playback does not hash pixels.
      static_cast<void>(KODI::VIDEO::FelVideoCapture::GetInstance().ObserveQualifiedPicture(
          picture, execution, *process));
    }
    auto sourceInputs = KODI::VIDEO::QualifiedLayeredSourceInputs::Create(
        picture, picture.identity.timelineGeneration);
    if (!sourceInputs.IsCreated() || !sourceInputs.inputs ||
        !sourceInputs.inputs->HasEnhancement() || !sourceInputs.inputs->EnhancementIdentity() ||
        sourceInputs.inputs->EnhancementDecoderEpoch() == 0)
    {
      return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }

    // This is the existing auxiliary lease domain. Its resource ID is the
    // exact packed source sequence; its lifetime generation is the secondary
    // decoder epoch. Both remain distinct from VideoPictureIdentity and the
    // RenderFrameHandle slot generation.
    const KODI::VIDEO::LIBPLACEBO::PresentationResourceLeaseIdentity enhancementLease{
        sourceInputs.inputs->EnhancementIdentity()->packetSequence,
        sourceInputs.inputs->EnhancementDecoderEpoch()};
    auto prepared =
        KODI::VIDEO::LIBPLACEBO::QualifiedLayeredPresentationResources::Create(
            std::move(*sourceInputs.inputs), picture.identity, handle, enhancementLease);
    if (!prepared.IsCreated() || !prepared.prepared)
    {
      return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
              RendererSubmissionDisposition::CALLER_RETAINED};
    }
    resources = prepared.prepared->Resources();
    layeredResources.emplace(std::move(*prepared.prepared));
  }

  const auto reserve = layeredResources
                           ? m_graph->slots->ReserveCurrentLayeredExecution(resources,
                                                                              snapshot.executionContext)
                           : m_graph->slots->ReserveCurrentExecution(resources,
                                                                       snapshot.executionContext);
  if (!reserve.IsAccepted())
  {
    return {reserve.status == KODI::VIDEO::LIBPLACEBO::RendererSlotAcquireStatus::NO_FREE_SLOT
                    ? RendererSubmissionStatus::RETRY_LATER
                    : RendererSubmissionStatus::STALE_HANDLE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  const auto staged = layeredResources
                          ? m_graph->slots->StageLayeredSubmission(
                                reserve.handle, snapshot.executionContext, picture, execution,
                                std::move(*layeredResources))
                          : m_graph->slots->StageSubmission(reserve.handle, resources.primary,
                                                             snapshot.executionContext, picture, execution);
  if (staged != KODI::VIDEO::LIBPLACEBO::RendererSlotStageStatus::ACCEPTED)
  {
    static_cast<void>(m_graph->slots->Retire(reserve.handle, snapshot.executionContext));
    for (const auto& resource : resources.auxiliaryResources)
      static_cast<void>(m_graph->slots->TerminalizeResource(reserve.handle, resource,
                                                             snapshot.executionContext));
    static_cast<void>(m_graph->slots->TerminalizeResource(reserve.handle, resources.primary,
                                                           snapshot.executionContext));
    return {RendererSubmissionStatus::BACKEND_ERROR, RendererSubmissionDisposition::CALLER_RETAINED};
  }
  if (execution.contributors.enhancement)
  {
    const auto& enhancement = *execution.contributors.enhancement;
    const auto auxiliary = std::find_if(
        resources.auxiliaryResources.cbegin(), resources.auxiliaryResources.cend(),
        [](const auto& resource)
        { return resource.role == KODI::VIDEO::LIBPLACEBO::PresentationResourceRole::ENHANCEMENT_LAYER; });
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "STAGE5-FEL resource reservation primaryIdentity={}:{}:{} primarySource={}:{} "
        "enhancementSource={}:{} decoderEpoch={} handle={} slot={}:{} enhancementLease={}:{}",
        picture.identity.epoch, picture.identity.sequence, picture.identity.timelineGeneration,
        execution.contributors.primary.packetSequence,
        execution.contributors.primary.timelineGeneration, enhancement.identity.packetSequence,
        enhancement.identity.timelineGeneration, enhancement.decoderEpoch, handle.ToString(),
        reserve.handle.index, reserve.handle.generation,
        auxiliary != resources.auxiliaryResources.cend() && auxiliary->auxiliaryIdentity
            ? auxiliary->auxiliaryIdentity->resourceId
            : 0,
        auxiliary != resources.auxiliaryResources.cend() && auxiliary->auxiliaryIdentity
            ? auxiliary->auxiliaryIdentity->lifetimeGeneration
            : 0);
  }
  if (execution.contributors.enhancement && !m_graph->firstAssociatedSubmissionLogged)
  {
    const auto& enhancement = *execution.contributors.enhancement;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "STAGE5-RUNTIME milestone=FIRST_ASSOCIATED_RENDERER_SUBMISSION "
               "handle={} identity={}:{}:{} primarySequence={} enhancementSequence={} "
               "contributorTimeline={} enhancementEpoch={} rendererExecutionGeneration={}",
               handle.ToString(), picture.identity.epoch, picture.identity.sequence,
               picture.identity.timelineGeneration, execution.contributors.primary.packetSequence,
               enhancement.identity.packetSequence, enhancement.identity.timelineGeneration,
               enhancement.decoderEpoch, execution.RendererExecutionGeneration());
    m_graph->firstAssociatedSubmissionLogged = true;
  }
  return {RendererSubmissionStatus::ACCEPTED, RendererSubmissionDisposition::BACKEND_RETAINED};
}

KODI::VIDEO::RendererQualifiedExecutionCapability CRendererLibplacebo::
    GetQualifiedExecutionCapability() const
{
  return {0, m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED, false};
}

KODI::VIDEO::RendererQualifiedExecutionClass CRendererLibplacebo::GetQualifiedExecutionClass() const
{
  return m_graph ? KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR
                 : KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CRendererLibplacebo::AdmitQualifiedExecution(
    const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
{
  return AdmitQualifiedExecution(KODI::VIDEO::QualifiedVideoExecution::Process(colorRequest));
}

KODI::VIDEO::RendererQualifiedExecutionAdmission CRendererLibplacebo::AdmitQualifiedExecution(
    const KODI::VIDEO::QualifiedVideoExecution& execution) const
{
  if (!m_graph)
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  if (m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED || !m_graph ||
      !m_graph->IsLifetimeCurrent() || execution.RendererExecutionGeneration() !=
                                          GetRendererExecutionGeneration())
  {
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::EXECUTION_TARGET_UNAVAILABLE);
  }
  // S08 has already selected policy.  This admission validates transport and
  // current execution only; it does not select output behavior.
  const auto* direct = execution.DirectAuthorization();
  const auto* colorRequest = execution.ProcessRequest();
  const auto supportedScanMode =
      [](KODI::VIDEO::SourceScanMode scanMode) noexcept
      {
        return scanMode == KODI::VIDEO::SourceScanMode::PROGRESSIVE ||
               scanMode == KODI::VIDEO::SourceScanMode::INTERLACED;
      };

  if (!execution.IsGenerationQualified() || execution.Identity() == nullptr ||
      execution.Handle() == nullptr ||
      (direct && !supportedScanMode(direct->scanMode)) ||
      (colorRequest && !supportedScanMode(colorRequest->scanMode)))
  {
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
  }
  return {colorRequest && colorRequest->execution == KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK
              ? KODI::VIDEO::RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK
              : KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          KODI::VIDEO::RendererQualifiedExecutionRejection::NONE, *execution.Identity(),
          *execution.Handle(), direct ? direct->rendererGeneration : colorRequest->rendererGeneration,
          execution.RendererExecutionGeneration(), std::nullopt, std::nullopt};
}

RendererSubmissionCapacity CRendererLibplacebo::GetSubmissionCapacity() const
{
  return m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED && m_graph &&
                 !m_graph->admissionClosed
             ? RendererSubmissionCapacity::AVAILABLE
             : RendererSubmissionCapacity::BLOCKED;
}

KODI::VIDEO::RendererColorCapabilities CRendererLibplacebo::GetColorCapabilities() const
{
  KODI::VIDEO::RendererColorCapabilities capabilities;
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED)
    return capabilities;
  // These are existing S08 execution capabilities only. Output selection
  // remains in the RenderManager/window-system control plane.
  capabilities.sourceImport = KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE;
  capabilities.dolbyVision = KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionCapability();
  capabilities.hlg = KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR;
  capabilities.hdr10Plus = KODI::VIDEO::LIBPLACEBO::LibplaceboHdr10PlusCapability();
  capabilities.pqToneMapping = true;
  capabilities.toneMapMethods =
      KODI::VIDEO::VideoToneMapMethodCapability::REINHARD |
      KODI::VIDEO::VideoToneMapMethodCapability::HABLE |
      KODI::VIDEO::VideoToneMapMethodCapability::SPLINE |
      KODI::VIDEO::VideoToneMapMethodCapability::BT2390;
  capabilities.peakDetection =
      KODI::VIDEO::LIBPLACEBO::CanExecuteLibplaceboPeakDetection(
          m_graph->backend->Snapshot().gpu);
  capabilities.scalerPresets = true;
  capabilities.pictureAdjustments = true;
  capabilities.debanding = true;
  // The executor runs whatever the shared contracts admit: the whole catalogue.
  capabilities.qualifiedOperations =
      KODI::VIDEO::LIBPLACEBO::LibplaceboCatalogueOperations(capabilities.peakDetection);
  return capabilities;
}

KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot CRendererLibplacebo::
    GetOutputPreparationRenderTargetSnapshot() const
{
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsLifetimeCurrent())
  {
    return {};
  }
  return m_graph->outputPreparationRenderTargetProducer.GetSnapshot();
}

KODI::VIDEO::PresentationTargetRealizationParticipantObservation
CRendererLibplacebo::GetPresentationTargetRealizationObservation() const
{
  if (!m_graph)
    return {};

  KODI::VIDEO::PresentationTargetRealizationParticipantObservation result;
  result.participation =
      KODI::VIDEO::PresentationTargetRealizationParticipation::PARTICIPATING;
  // A fresh graph has no target binding yet. Publishing its default-constructed
  // observation as an engaged optional makes authorization classify it as a
  // stale realization instead of permitting exact-target bootstrap. Keep
  // genuinely bound (including stale or unready) observations observable.
  if (m_graph->realizationBinding)
  {
    result.realization = m_graph->ObservePresentationTargetRealization();
    result.retirement = m_graph->ObservePresentationTargetRealizationRetirement();
  }
  result.realizationIdentity = m_graph->ObserveCurrentPresentationTargetRealizationIdentity();
  return result;
}

std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
CRendererLibplacebo::GetPresentationTargetRealizationBinding() const
{
  if (!m_graph || !m_graph->realizationBinding ||
      !m_graph->realizationBinding->IsStructurallyValid())
  {
    return std::nullopt;
  }
  return m_graph->realizationBinding;
}

KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
CRendererLibplacebo::RequestPresentationTargetRealizationRetirement(
    const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity)
{
  if (!m_graph)
  {
    return KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::NOT_PARTICIPATING;
  }
  return m_graph->RequestPresentationTargetRealizationRetirement(targetGeneration,
                                                                 targetIdentity);
}

KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult
CRendererLibplacebo::RetirePresentationTargetRealizationForReplacement(
    const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
    const KODI::VIDEO::PresentationTargetIdentity& targetIdentity)
{
  using Status = KODI::VIDEO::DisplacedPresentationTargetRealizationTerminalityStatus;

  if (m_displacedPresentationTargetTerminality)
  {
    if (m_displacedPresentationTargetTerminality->targetGeneration != targetGeneration ||
        m_displacedPresentationTargetTerminality->targetIdentity != targetIdentity)
      return {Status::STALE, std::nullopt};
    return {Status::TERMINAL, m_displacedPresentationTargetTerminality};
  }

  if (!m_graph || !m_graph->realizationBinding)
    return {Status::NOT_PARTICIPATING, std::nullopt};
  if (m_graph->realizationBinding->targetGeneration != targetGeneration ||
      m_graph->realizationBinding->targetIdentity != targetIdentity)
    return {Status::STALE, std::nullopt};

  const auto terminality = KODI::VIDEO::PresentationTargetRealizationParticipantIdentity{
      targetGeneration, targetIdentity, GetRendererExecutionGeneration()};
  if (!terminality.IsStructurallyValid())
    return {Status::BACKEND_ERROR, std::nullopt};

  // This is the one native retirement authority. It publishes terminality
  // only if the exact context-bound graph reaches QUIESCENT.
  RetireStandaloneGraph();
  if (m_graph)
  {
    return {m_lifecycle == StandaloneLibplaceboLifecycle::CONTAINED
                ? Status::CONTAINED
                : Status::RETRY_LATER,
            std::nullopt};
  }

  m_displacedPresentationTargetTerminality = terminality;
  return {Status::TERMINAL, m_displacedPresentationTargetTerminality};
}

void CRendererLibplacebo::BindPresentationTargetRealization(
    const KODI::VIDEO::PresentationTargetRealizationBinding& binding)
{
  if (m_graph)
    m_graph->BindPresentationTargetRealization(binding);
}

void CRendererLibplacebo::PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle,
                                                               uint32_t fieldFlags)
{
  // Preparation owns no presentation admission. It realizes the exact staged
  // frame into the renderer-owned high-precision target only, publishes the
  // producer facts needed by output qualification, and never invokes the
  // presenter. This breaks the qualified-output bootstrap dependency without
  // manufacturing physical presentation authority.
  const bool graphPresent = m_graph != nullptr;
  const bool lifecycleQualified =
      m_lifecycle == StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED;
  const bool exactCurrent = graphPresent && m_graph->IsExactCurrent();
  const bool queueIndexValid = handle.QueueIndexValid(NUM_BUFFERS);
  const bool handleGenerationValid = handle.HasGeneration();

  if (!graphPresent || !lifecycleQualified || !exactCurrent ||
      !queueIndexValid || !handleGenerationValid)
  {
    CLog::Log(
        LOGERROR,
        "R1-LP-T-PREP gate=ENTRY result=REJECT "
        "graphPresent={} lifecycleQualified={} exactCurrent={} "
        "queueIndexValid={} handleGenerationValid={} handle={}",
        graphPresent,
        lifecycleQualified,
        exactCurrent,
        queueIndexValid,
        handleGenerationValid,
        handle.ToString());
    return;
  }

  const auto backend = m_graph->backend->Snapshot();
  if (!backend.IsReady() ||
      backend.executionContext.contextGeneration != m_graph->contextGeneration)
  {
    CLog::Log(
        LOGERROR,
        "R1-LP-T-PREP gate=BACKEND result=REJECT "
        "backendReady={} backendExecution={} graphContext={} handle={}",
        backend.IsReady(),
        backend.executionContext.contextGeneration,
        m_graph->contextGeneration,
        handle.ToString());
    return;
  }

  // Blocked preparation may inspect only the exact staged execution value.
  // It may not import the picture, reserve renderer work, or call
  // ExecutePrimary: each of those actions can issue native work and therefore
  // belongs behind the later presentation authorization boundary.
  std::optional<KODI::VIDEO::OutputEncoding> expectedEncoding;
  KODI::VIDEO::LIBPLACEBO::RendererSlotHandle stagedSlot;
  if (const auto staged =
          m_graph->slots->FindStagedSubmission(handle, backend.executionContext, &stagedSlot))
  {
    const bool picturePresent = staged->picture != nullptr;
    const bool executionQualified =
        staged->execution.IsGenerationQualified();
    const bool executionHandlePresent =
        staged->execution.Handle() != nullptr;
    const bool executionHandleMatch =
        executionHandlePresent && *staged->execution.Handle() == handle;
    const bool rendererGenerationMatch =
        staged->execution.RendererExecutionGeneration() ==
        GetRendererExecutionGeneration();

    if (!picturePresent || !executionQualified ||
        !executionHandlePresent || !executionHandleMatch ||
        !rendererGenerationMatch)
    {
      CLog::Log(
          LOGERROR,
          "R1-LP-T-PREP gate=STAGED result=REJECT "
          "picturePresent={} executionQualified={} "
          "handlePresent={} handleMatch={} rendererGenerationMatch={} "
          "stagedRenderer={} renderer={} handle={}",
          picturePresent,
          executionQualified,
          executionHandlePresent,
          executionHandleMatch,
          rendererGenerationMatch,
          staged->execution.RendererExecutionGeneration(),
          GetRendererExecutionGeneration(),
          handle.ToString());
      return;
    }

    if (const auto* process = staged->execution.ProcessRequest())
      expectedEncoding = process->desiredOutput.encoding;
    else if (const auto* direct = staged->execution.DirectAuthorization())
      expectedEncoding = direct->desiredOutput.encoding;
  }
  else
  {
    CLog::Log(
        LOGERROR,
        "R1-LP-T-PREP gate=STAGED_LOOKUP result=REJECT "
        "reason=NO_EXACT_STAGED_SUBMISSION handle={} execution={}",
        handle.ToString(),
        backend.executionContext.contextGeneration);
    return;
  }

  CLog::Log(
      LOGINFO,
      "R1-LP-T-PREP gate=STAGED_LOOKUP result=READY "
      "handle={} execution={} renderer={}",
      handle.ToString(),
      backend.executionContext.contextGeneration,
      GetRendererExecutionGeneration());

  CStandaloneOpenGLInvocationStateGuard glInvocationState;

  const auto windowSurface =
      m_graph->windowSystem->GetOpenGLRenderSurfaceLifetimeSnapshot();
  CRect source, destination, view;
  GetVideoRect(source, destination, view);
  const auto videoRenderExtent = ResolveStandaloneVideoRenderExtent(destination);
  if (!videoRenderExtent)
  {
    static_cast<void>(
        m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STANDALONE-LIBPLACEBO qualified target preparation rejected "
               "invalid semantic video-render extent "
               "destination={:.3f},{:.3f}->{:.3f},{:.3f}",
               destination.x1, destination.y1, destination.x2, destination.y2);
    return;
  }
  const auto targetExtentSync =
      SynchronizeStandaloneTargetExtent(*m_graph, *videoRenderExtent, windowSurface, backend);

  if (targetExtentSync != StandaloneTargetExtentSyncStatus::READY)
  {
    static_cast<void>(
        m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        targetExtentSync == StandaloneTargetExtentSyncStatus::RETRY_LATER
            ? LOGDEBUG
            : LOGERROR,
        "STANDALONE-LIBPLACEBO qualified target preparation blocked "
        "reason=TARGET_EXTENT_SUCCESSOR status={} handle={}",
        static_cast<int>(targetExtentSync), handle.ToString());
    return;
  }

  const auto completions = m_graph->MaintainCompletions();
  if (completions.status != KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::SUCCESS)
  {
    static_cast<void>(m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO qualified target preparation blocked "
               "handle={} completionStatus={}",
               handle.ToString(), static_cast<int>(completions.status));
    return;
  }

  // Q2C.6A field-qualified blocked preparation validates the eventual
  // physical realization, but does not realize it. Progressive preparation is
  // FULL/FRAME; for Bob, only the first FIELD0 realization is eligible to
  // qualify the native target. The exact rendering operation remains pending
  // until RenderUpdate holds current presentation authorization.
  const auto fieldRealization =
      KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationIdentity(
          (fieldFlags & RENDER_FLAG_TOP) != 0,
          (fieldFlags & RENDER_FLAG_BOT) != 0,
          (fieldFlags & RENDER_FLAG_FIELD0) != 0,
          (fieldFlags & RENDER_FLAG_FIELD1) != 0);

  if (!fieldRealization)
  {
    static_cast<void>(
        m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO qualified target preparation rejected "
        "invalid field realization handle={} flags=0x{:x}",
        handle.ToString(), fieldFlags);
    return;
  }

  // Preparation is allowed to realize only FULL/FRAME or the first exact Bob
  // field. FIELD1 belongs to normal presentation sequencing after activation.
  if (fieldRealization->pass ==
      KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FIELD1)
  {
    static_cast<void>(
        m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGWARNING,
        "STANDALONE-LIBPLACEBO qualified target preparation rejected "
        "FIELD1 handle={} flags=0x{:x}",
        handle.ToString(), fieldFlags);
    return;
  }

  const auto& descriptor = m_graph->target->Descriptor();
  if (!expectedEncoding || !descriptor.IsStructurallyValid())
  {
    static_cast<void>(m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO qualified target preparation rejected "
               "handle={} output={} targetValid={}",
               handle.ToString(), expectedEncoding.has_value(), descriptor.IsStructurallyValid());
    return;
  }

  const auto producerPublication =
      m_graph->outputPreparationRenderTargetProducer.PublishAvailable(
          backend.executionContext.contextGeneration, *expectedEncoding,
          KODI::VIDEO::OutputColorRange::FULL, descriptor.width, descriptor.height,
          KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER,
          KODI::VIDEO::OutputPreparationSupport::UNSUPPORTED);
  const bool ready =
      producerPublication.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED ||
      producerPublication.status == KODI::VIDEO::OutputPreparationProducerPublicationStatus::UNCHANGED;
  if (!ready)
    static_cast<void>(m_graph->outputPreparationRenderTargetProducer.RetirePhysicalLifetime());

  KODI_VULKAN_DIAGNOSTIC_LOGF(ready ? LOGDEBUG : LOGWARNING,
             "STANDALONE-LIBPLACEBO qualified target preparation "
             "handle={} transactionPending=true nativeIssue=false publicationStatus={} "
             "publicationGeneration={}",
             handle.ToString(), static_cast<int>(producerPublication.status),
             producerPublication.publicationGeneration);
}

KODI::VIDEO::ColorOutputSignalSubmissionStatus CRendererLibplacebo::SubmitColorOutputSignal(
    const KODI::VIDEO::VideoOutputColorState& output)
{
  if (!m_graph)
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
  if (m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsLifetimeCurrent() || !KODI::VIDEO::IsVideoColorOutputStateValid(output))
  {
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  }
  // The control plane has already selected this state. Keep it only as an
  // exact compatibility acknowledgement; this renderer never activates a
  // Wayland image description, EGL colorspace, or HDR mode.
  m_graph->acknowledgedOutput = output;
  if (!m_graph->firstColorSignalAcknowledgedLogged)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "STAGE5-RUNTIME milestone=FIRST_COLOUR_STATE_ACKNOWLEDGED "
               "encoding={} mode={} contextGeneration={} "
               "note=renderer-acknowledgement-not-platform-activation",
               static_cast<int>(output.encoding), static_cast<int>(output.mode),
               m_graph->contextGeneration);
    m_graph->firstColorSignalAcknowledgedLogged = true;
  }
  return KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED;
}

bool CRendererLibplacebo::IsPictureIdentityCurrent(int, const VideoPictureIdentity&) const
{
  // The legacy index-only compatibility query lacks a lifetime generation and
  // is deliberately not allowed to authorize a reusable standalone slot.
  return false;
}

bool CRendererLibplacebo::IsPictureIdentityCurrent(
    const RenderFrameHandle& handle, const VideoPictureIdentity& identity) const
{
  if (!m_graph || !m_graph->IsExactCurrent())
    return false;
  const auto backend = m_graph->backend->Snapshot();
  const auto slot = m_graph->slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return false;
  const auto snapshot = m_graph->slots->Snapshot(*slot);
  return snapshot && SamePresentation(snapshot->presentationIdentity, identity) &&
         snapshot->resources.primary.primaryHandle == handle;
}

void CRendererLibplacebo::RetireStandaloneGraph() noexcept
{
  if (!m_graph)
    return;

  m_graph->WithdrawTelemetryAuthority();
  m_graph->admissionClosed = true;
  if (m_graph->nativeResourcesRetired)
  {
    m_graph->observerRegistration.Reset();
    m_retirementObserver.reset();
    m_graph.reset();
    m_lifecycle = StandaloneLibplaceboLifecycle::UNCONFIGURED;
    return;
  }

  auto* windowSystem = dynamic_cast<CWinSystemWaylandEGLContextGL*>(CServiceBroker::GetWinSystem());
  const auto lease =
      windowSystem != nullptr && windowSystem == m_graph->windowSystem
          ? windowSystem->AcquireOpenGLContextLease(m_graph->contextGeneration)
          : std::nullopt;
  if (!lease)
  {
    m_lifecycle = StandaloneLibplaceboLifecycle::CONTAINED;
    return;
  }

  m_lifecycle = StandaloneLibplaceboLifecycle::RETIRING;
  const auto result = m_graph->Retire(*lease);
  if (result != OpenGLContextRetirementDisposition::QUIESCENT)
  {
    // Keep the weak observer registration alive. A later exact context
    // retirement may still reconcile this graph while the renderer owns it.
    m_lifecycle = StandaloneLibplaceboLifecycle::CONTAINED;
    return;
  }

  m_graph->observerRegistration.Reset();
  m_retirementObserver.reset();
  m_graph.reset();
  m_lifecycle = StandaloneLibplaceboLifecycle::UNCONFIGURED;
}

void CRendererLibplacebo::UnInit()
{
  RetireStandaloneGraph();
  m_initialized = false;

  if (m_slots != nullptr)
  {
    if (m_slots->Shutdown() != RendererSlotShutdownStatus::QUIESCENT)
      return;
    m_slots.reset();
  }

  if (m_core != nullptr)
  {
    m_core->Shutdown();
    m_core.reset();
  }

  if (m_backend != nullptr && !m_backendShutdown)
  {
    m_backend->Shutdown();
    m_backendShutdown = true;
  }
}

bool CRendererLibplacebo::Flush(bool)
{
  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent())
  {
    return false;
  }

  const auto result = m_graph->MaintainCompletions();
  return result.status == RendererCompletionReconcileStatus::SUCCESS;
}

RendererFlushResult CRendererLibplacebo::FlushWithDisposition(
    const RenderFlushRequest& request)
{
  RendererFlushResult result;

  // Standalone imported source resources belong to one exact logical frame
  // generation. Do not claim reusable per-frame buffers across any flush.
  // The renderer-owned off-screen target is a separate lifetime and is not
  // represented by RendererFlushResult::buffersPreserved.
  result.buffersPreserved = false;

  if (!m_graph ||
      m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent())
  {
    result.backendError = true;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO flush unavailable reason={} "
               "exactCurrent=false",
               static_cast<int>(request.reason));
    return result;
  }

  // Reconcile only exact completion evidence already owned by the completion
  // provider. Do not synthesize gpuIdle or per-slot RELEASED dispositions:
  // RenderManager will continue the generation-qualified terminal-release
  // handshake through TryReleaseBuffer().
  const auto completion = m_graph->MaintainCompletions();

  if (request.reason == RenderFlushReason::TIMELINE_INVALIDATION ||
      request.reason == RenderFlushReason::RECONFIGURE)
  {
    // This callback may run on a control-plane thread. Defer the libplacebo
    // cache call itself until RenderUpdate owns the exact GL context.
    m_graph->RequestPeakDetectionTemporalReset();
  }

  result.backendError =
      KODI::VIDEO::LIBPLACEBO::IsRendererCompletionBackendFailure(completion.status);

  KODI_VULKAN_DIAGNOSTIC_LOGF(
      result.backendError ? LOGWARNING : LOGDEBUG,
      "STANDALONE-LIBPLACEBO flush reconciled reason={} status={} "
      "completionStatus={} backendError={} buffersPreserved=false gpuIdle=false "
      "slotDispositions=0",
      static_cast<int>(request.reason), static_cast<int>(completion.status),
      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatusName(completion.status),
      result.backendError);

  return result;
}

void CRendererLibplacebo::ReleaseBuffer(int)
{
}

bool CRendererLibplacebo::ReleaseBuffer(int, uint64_t)
{
  return false;
}

bool CRendererLibplacebo::ReleaseBuffer(const RenderFrameHandle&)
{
  return false;
}

bool CRendererLibplacebo::NeedBuffer(int)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(int)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(int, uint64_t)
{
  return false;
}

bool CRendererLibplacebo::HasBufferOwnership(const RenderFrameHandle& handle)
{
  // Ownership inspection is a control-plane query. It must validate the exact
  // context lifetime but must not require this calling thread to own the native
  // OpenGL context.
  if (!m_graph || !m_graph->IsLifetimeCurrent())
    return false;

  const auto backend = m_graph->backend->Snapshot();
  return m_graph->slots->FindSlotForPresentation(handle, backend.executionContext).has_value();
}

RendererRetirementNotificationStatus CRendererLibplacebo::RetireFrame(
    const RenderFrameHandle& handle,
    RendererRetirementReason reason)
{
  // RenderManager retirement notification revokes logical presentation
  // authority only. It may be delivered from a control-plane thread and must
  // therefore validate the exact OpenGL lifetime without requiring a current
  // native GL context. Physical imported-resource destruction remains in
  // TryReleaseBuffer(), where exact GL execution authority is required.
  if (handle.index < 0 || !handle.HasGeneration())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO logical retirement invalid "
               "handle={} reason={}",
               handle.ToString(), static_cast<int>(reason));
    return RendererRetirementNotificationStatus::INVALID_HANDLE;
  }

  if (!m_graph || !m_graph->IsLifetimeCurrent())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO logical retirement unavailable "
               "handle={} reason={} lifetimeCurrent=false",
               handle.ToString(), static_cast<int>(reason));
    return RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;
  }

  const auto backend = m_graph->backend->Snapshot();
  const auto slot =
      m_graph->slots->FindSlotForPresentation(handle, backend.executionContext);

  if (!slot)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STANDALONE-LIBPLACEBO logical retirement stale "
               "handle={} reason={}",
               handle.ToString(), static_cast<int>(reason));
    return RendererRetirementNotificationStatus::STALE_HANDLE;
  }

  const auto status =
      m_graph->slots->Retire(*slot, backend.executionContext);

  if (status ==
      KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ACCEPTED)
  {
    if (RequiresPeakDetectionTemporalReset(reason))
      m_graph->RequestPeakDetectionTemporalReset();
    return RendererRetirementNotificationStatus::ACCEPTED;
  }

  if (status ==
      KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ALREADY_RETIRING)
  {
    if (RequiresPeakDetectionTemporalReset(reason))
      m_graph->RequestPeakDetectionTemporalReset();
    return RendererRetirementNotificationStatus::ALREADY_RETIRING;
  }

  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
             "STANDALONE-LIBPLACEBO logical retirement rejected "
             "handle={} reason={} status={}",
             handle.ToString(), static_cast<int>(reason),
             static_cast<int>(status));
  return RendererRetirementNotificationStatus::BACKEND_ERROR;
}

RendererReleaseStatus CRendererLibplacebo::TryReleaseBuffer(const RenderFrameHandle& handle)
{
  if (!m_graph)
    return RendererReleaseStatus::BACKEND_ERROR;
  if (!m_graph->IsExactCurrent())
    return RendererReleaseStatus::SYNC_ERROR;
  const auto backend = m_graph->backend->Snapshot();
  const auto slot = m_graph->slots->FindSlotForPresentation(handle, backend.executionContext);
  if (!slot)
    return RendererReleaseStatus::STALE_HANDLE;
  const auto snapshot = m_graph->slots->Snapshot(*slot);
  if (!snapshot || snapshot->resourceStates.empty())
    return RendererReleaseStatus::BACKEND_ERROR;
  bool pending{false};
  const auto retainedExecution =
      m_graph->slots->FindRetainedExecution(handle, backend.executionContext);
  const bool fel = retainedExecution && retainedExecution->contributors.enhancement.has_value();
  for (const auto& resource : snapshot->resourceStates)
  {
    if (resource.state == KODI::VIDEO::LIBPLACEBO::RendererResourceLifecycleState::TERMINAL)
      continue;

    if (resource.state == KODI::VIDEO::LIBPLACEBO::RendererResourceLifecycleState::NOT_IMPORTED ||
        !resource.importerKind)
    {
      // No imported planes means no physical resource remains. The exact
      // slot/resource lease still must terminalize; this includes an EL whose
      // primary sibling imported successfully but whose own import failed.
      const auto terminalized = m_graph->slots->TerminalizeResource(
          *slot, resource.lease, backend.executionContext);
      if (terminalized == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ACCEPTED ||
          terminalized == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ALREADY_TERMINAL)
      {
        continue;
      }
      if (terminalized == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_COMPLETION ||
          terminalized ==
              KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
      {
        pending = true;
        continue;
      }
      return RendererReleaseStatus::SYNC_ERROR;
    }

    KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* importer =
        *resource.importerKind == KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::SOFTWARE
            ? static_cast<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter*>(
                  m_graph->softwareImporter.get())
            : static_cast<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter*>(
                  m_graph->vaapiImporter.get());
    const auto retired =
        m_graph->slots->RetireImportedResource(*slot, resource.lease, backend, *importer);
    if (fel)
    {
      const auto& enhancement = *retainedExecution->contributors.enhancement;
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGDEBUG,
          "STAGE5-FEL resource retirement handle={} slot={}:{} primaryIdentity={}:{}:{} "
          "primarySource={}:{} enhancementSource={}:{} decoderEpoch={} role={} "
          "targetGeneration={} enhancementLease={}:{} result={}",
          handle.ToString(), slot->index, slot->generation, snapshot->presentationIdentity.epoch,
          snapshot->presentationIdentity.sequence, snapshot->presentationIdentity.timelineGeneration,
          retainedExecution->contributors.primary.packetSequence,
          retainedExecution->contributors.primary.timelineGeneration,
          enhancement.identity.packetSequence, enhancement.identity.timelineGeneration,
          enhancement.decoderEpoch, static_cast<int>(resource.lease.role),
          m_graph->target->Descriptor().identity.targetGeneration,
          resource.lease.auxiliaryIdentity ? resource.lease.auxiliaryIdentity->resourceId : 0,
          resource.lease.auxiliaryIdentity ? resource.lease.auxiliaryIdentity->lifetimeGeneration : 0,
          static_cast<int>(retired));
    }
    if (retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ACCEPTED ||
        retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::ALREADY_TERMINAL)
    {
      continue;
    }
    if (retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_COMPLETION ||
        retired == KODI::VIDEO::LIBPLACEBO::RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW)
    {
      pending = true;
      continue;
    }
    return RendererReleaseStatus::SYNC_ERROR;
  }
  if (pending)
    return RendererReleaseStatus::PENDING;
  if (m_graph->isolatedTargets)
  {
    // RenderManager has now released the exact slot generation, so it no
    // longer names a current/past/pending presentation. The target remains
    // pinned until its own render and presentation completion records agree.
    m_graph->isolatedTargets->RequestRelease(*slot);
    static_cast<void>(m_graph->MaintainCompletions());
  }
  return RendererReleaseStatus::RELEASED;
}

RendererPhysicalOwnershipCensus CRendererLibplacebo::GetPhysicalOwnershipCensus() const
{
  RendererPhysicalOwnershipCensus census;
  census.supported = true;
  census.rendererExecutionGeneration = m_boundRendererExecutionGeneration;

  if (!m_graph || !m_graph->slots)
    return census;

  census.available = true;

  if (m_graph->target)
  {
    census.target.present = true;
    census.target.lifecycle = static_cast<int>(m_graph->target->Lifecycle());
    census.target.borrowCount = m_graph->target->BorrowCount();
    census.target.outstandingUseCount = m_graph->target->OutstandingUseCount();
    census.target.pendingPresenterUseCount =
        m_graph->target->PendingPresenterUseCount();
    census.target.renderUseRecordCount =
        m_graph->target->RenderUseRecordCount();

    const auto& content = m_graph->target->CurrentContent();
    if (content)
    {
      census.target.hasCurrentContent = true;
      census.target.currentContentLifecycle =
          static_cast<int>(content->lifecycle);
      census.target.currentContentPhysicalCompletion =
          static_cast<int>(content->physicalCompletion);
    }
  }

  if (m_graph->completionProvider)
  {
    const auto completion = m_graph->completionProvider->Snapshot();
    census.completion.present = true;
    census.completion.capacity = completion.capacity;
    census.completion.activeReservations = completion.activeReservations;
    census.completion.attachedPending = completion.attachedPending;
    census.completion.contained = completion.contained;
  }

  for (const auto& snapshot : m_graph->slots->Snapshots())
  {
    RendererPhysicalSlotDiagnostic slot;
    slot.slotIndex = snapshot.handle.index;
    slot.slotGeneration = snapshot.handle.generation;
    slot.state = static_cast<int>(snapshot.state);
    slot.presentationIdentity = snapshot.presentationIdentity;
    slot.contextGeneration = snapshot.executionContext.contextGeneration;
    if (snapshot.resources.primary.primaryHandle)
      slot.primaryHandle = *snapshot.resources.primary.primaryHandle;

    slot.resources.reserve(snapshot.resourceStates.size());
    for (const auto& resource : snapshot.resourceStates)
    {
      RendererPhysicalResourceDiagnostic diagnostic;
      diagnostic.role = static_cast<int>(resource.lease.role);
      diagnostic.state = static_cast<int>(resource.state);
      diagnostic.outstandingWorkCount = resource.outstandingWork.size();
      diagnostic.renderWorkCount = resource.renderWork.size();
      diagnostic.importedImageCount = resource.importedImages.size();
      diagnostic.hasImporter = resource.importerKind.has_value();
      diagnostic.importerKind =
          resource.importerKind ? static_cast<int>(*resource.importerKind) : -1;
      diagnostic.activeBorrows = resource.activeBorrows;
      diagnostic.retirementRequested = resource.retirementRequested;

      if (resource.lease.primaryHandle)
      {
        diagnostic.hasPrimaryHandle = true;
        diagnostic.primaryHandle = *resource.lease.primaryHandle;
      }
      if (resource.lease.auxiliaryIdentity)
      {
        diagnostic.auxiliaryResourceId =
            resource.lease.auxiliaryIdentity->resourceId;
        diagnostic.auxiliaryLifetimeGeneration =
            resource.lease.auxiliaryIdentity->lifetimeGeneration;
      }

      slot.resources.emplace_back(std::move(diagnostic));
    }

    census.slots.emplace_back(std::move(slot));
  }

  return census;
}

RendererTerminalPhysicalOwnershipTransferStatus
CRendererLibplacebo::TransferTerminalPhysicalOwnership()
{
  if (m_graph)
    m_graph->admissionClosed = true;

  auto* windowSystem = dynamic_cast<CWinSystemWaylandEGLContextGL*>(CServiceBroker::GetWinSystem());

  KODI::VIDEO::LIBPLACEBO::StandaloneTerminalOwnershipTransferInput input;
  input.alreadyTransferred = m_terminalPhysicalOwnershipTransferred;
  input.graphPresent = m_graph != nullptr;
  input.nativeResourcesRetired = m_graph && m_graph->nativeResourcesRetired;
  input.observerPresent = m_retirementObserver != nullptr;
  input.currentWindowSystemAvailable = windowSystem != nullptr;
  input.sameWindowSystemIdentity =
      m_graph != nullptr && windowSystem != nullptr && windowSystem == m_graph->windowSystem;
  input.contextGeneration = m_graph ? m_graph->contextGeneration : 0;

  const auto decision = KODI::VIDEO::LIBPLACEBO::EvaluateStandaloneTerminalOwnershipTransfer(
      input,
      [&](uint64_t contextGeneration)
      {
        return windowSystem->RetainOpenGLContextRetirementObserver(contextGeneration,
                                                                  m_retirementObserver);
      });

  if (!decision.releaseRendererOwners)
    return decision.status;

  // B2.1 guarantees Reset removes only the weak registration; the proactive
  // strong hold remains authoritative until exact context retirement proves
  // QUIESCENT. The helper can authorize this side effect only for RETAINED or
  // ALREADY_RETAINED.
  m_graph->observerRegistration.Reset();
  m_graph.reset();
  m_retirementObserver.reset();
  m_terminalPhysicalOwnershipTransferred = true;
  m_lifecycle = StandaloneLibplaceboLifecycle::CONTAINED;
  return decision.status;
}

bool CRendererLibplacebo::IsGuiLayer()
{
  const auto* windowSystem =
      dynamic_cast<const CWinSystemWaylandEGLContextGL*>(CServiceBroker::GetWinSystem());
  if (!windowSystem)
    return true;

  // DIRECT retains Kodi's normal GUI-layer ordering. COMPOSITED must render
  // video from RenderEx after EndGuiComposite has returned to the final
  // presentation framebuffer. BLOCKED also routes through RenderEx so
  // RenderManager can execute its fail-closed off-screen target preparation
  // path without drawing video into the unqualified output surface.
  return windowSystem->GetGuiCompositeRenderDisposition() ==
         GuiCompositeRenderDisposition::DIRECT;
}

bool CRendererLibplacebo::VideoBypassesFramebuffer()
{
  // Render-pass ordering and physical framebuffer topology are independent
  // for the standalone renderer. COMPOSITED/BLOCKED execute video through
  // RenderEx, but libplacebo still renders into Kodi's presentation
  // framebuffer rather than a separate hardware video plane.
  return false;
}

CRenderInfo CRendererLibplacebo::GetRenderInfo()
{
  CRenderInfo info;

  // Match the renderer-local slot capacity. RenderManager reserves index 0,
  // so advertising NUM_BUFFERS provides the same bounded queue model used by
  // the existing GL/GLES renderers instead of collapsing playback to one
  // usable presentation slot.
  info.max_buffer_size = NUM_BUFFERS;

  // Standalone currently consumes only the exact current presentation.
  // No past/future presentation history is required.
  info.max_past_frames = 0;
  info.max_future_frames = 0;

  // Decoder negotiation occurs before the standalone OpenGL/libplacebo GPU
  // exists. Publish only context-free mapper capability here; exact GPU plane
  // support remains a later pl_plane_find_fmt() qualification.
  info.formats = KODI::VIDEO::LIBPLACEBO::GetMapperQualifiedSoftwareFormats();

  return info;
}

void CRendererLibplacebo::Update()
{
}

void CRendererLibplacebo::RenderUpdate(int, int, bool, unsigned int, unsigned int)
{
}

void CRendererLibplacebo::RenderUpdate(
    const RenderFrameHandle&, const RenderFrameHandle&, bool, unsigned int, unsigned int)
{
  // This is the normal graphics-context-serialized maintenance location. It
  // intentionally neither admits nor presents playback work before S11.3.
  static_cast<void>(Flush(false));
}

RendererFrameRealizationResult CRendererLibplacebo::RenderUpdate(
    const RenderFrameHandle& handle,
    const RenderFrameHandle& handle2,
    bool clear,
    unsigned int flags,
    unsigned int alpha,
    const RendererPresentationAuthorization& authorization,
    const IRendererPresentationAuthorizationValidator& validator)
{
  RendererFrameRealizationResult importedRepresentationPublication;

  if (!m_graph || m_lifecycle != StandaloneLibplaceboLifecycle::EXECUTION_QUALIFIED ||
      !m_graph->IsExactCurrent())
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STANDALONE-LIBPLACEBO presentation rejected before draw handle={} executionGeneration={}",
               handle.ToString(), authorization.rendererExecutionGeneration);
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::RENDERER_NOT_READY, handle,
                     handle2, authorization.identity);
    return {};
  }
  if (!authorization.IsStructurallyValid() || authorization.handle != handle ||
      authorization.rendererExecutionGeneration != GetRendererExecutionGeneration())
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::AUTHORIZATION_INVALID, handle,
                     handle2, authorization.identity);
    return {};
  }
  if (!validator.IsCurrent(authorization))
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::AUTHORIZATION_REVOKED,
                     handle, handle2, authorization.identity);
    return {};
  }

  const auto windowSurface = m_graph->windowSystem->GetOpenGLRenderSurfaceLifetimeSnapshot();
  const auto backend = m_graph->backend->Snapshot();
  if (!windowSurface.IsCurrent() || windowSurface.contextGeneration != m_graph->contextGeneration ||
      backend.executionContext.contextGeneration != windowSurface.contextGeneration ||
      !m_graph->presentationLayoutOwner)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG, "STANDALONE-LIBPLACEBO stale drawable rejected before draw handle={}",
               handle.ToString());
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }

  // Snapshot CBaseRenderer geometry once for this render transaction. The
  // destination span sizes the private video-processing target; its position
  // and the backing extent are consumed only by presentation.
  CRect source, destination, view;
  GetVideoRect(source, destination, view);
  const auto videoRenderExtent = ResolveStandaloneVideoRenderExtent(destination);
  if (!videoRenderExtent)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
               "STANDALONE-LIBPLACEBO presentation rejected invalid semantic "
               "video-render extent destination={:.3f},{:.3f}->{:.3f},{:.3f}",
               destination.x1, destination.y1, destination.x2, destination.y2);
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }

  const auto fieldRealization =
      KODI::VIDEO::LIBPLACEBO::MakeRendererFieldRealizationIdentity(
          (flags & RENDER_FLAG_TOP) != 0,
          (flags & RENDER_FLAG_BOT) != 0,
          (flags & RENDER_FLAG_FIELD0) != 0,
          (flags & RENDER_FLAG_FIELD1) != 0);

  if (!fieldRealization)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGWARNING,
               "STANDALONE-LIBPLACEBO invalid field realization "
               "handle={} flags=0x{:x}",
               handle.ToString(), flags);
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::INVALID_FIELD_REALIZATION,
                     handle, handle2, authorization.identity);
    return {};
  }

  // Capture Kodi's GL state before any standalone import/render/presentation work.
  // The current draw framebuffer at this point is the authoritative Kodi
  // destination for this render pass (GUI FBO or final Wayland backbuffer).
  CStandaloneOpenGLInvocationStateGuard glInvocationState;

  // Apply source-lifecycle cache resets only after acquiring this exact GL
  // context. The operation purges libplacebo-private temporal/FBO caches and
  // has no RenderManager slot, target-pool, or presentation authority.
  m_graph->ConsumePeakDetectionTemporalReset();

  const auto targetExtentSync =
      SynchronizeStandaloneTargetExtent(*m_graph, *videoRenderExtent, windowSurface, backend);
  if (targetExtentSync != StandaloneTargetExtentSyncStatus::READY)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        targetExtentSync == StandaloneTargetExtentSyncStatus::RETRY_LATER
            ? LOGDEBUG
            : LOGERROR,
        "STANDALONE-LIBPLACEBO presentation blocked "
        "reason=TARGET_EXTENT_SUCCESSOR status={} handle={} "
        "surfaceGeneration={} extent={}x{}",
        static_cast<int>(targetExtentSync), handle.ToString(),
        windowSurface.surfaceGeneration,
        windowSurface.pixelWidth, windowSurface.pixelHeight);

    LogCadenceNoDraw(
        KODI::VIDEO::PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE,
        handle, handle2, authorization.identity);
    return {};
  }

  const LibplaceboRenderSurfaceIdentity candidate{backend.executionContext,
                                                  windowSurface.surfaceGeneration};
  if (!candidate.IsValid())
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }
  if (!m_graph->renderSurface || *m_graph->renderSurface != candidate)
  {
    // A stable image belongs to the exact output surface/context generation
    // that first accepted its presenter submission. Never carry it across a
    // destructive output-surface successor, even if its source frame remains
    // otherwise generation-qualified.
    InvalidateStablePresentation(*m_graph, "OUTPUT_SURFACE_RECONFIGURE");
    m_graph->renderSurface = candidate;
  }
  if (!m_graph->renderSurface)
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::SURFACE_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }
  LibplaceboPresentationLayoutSnapshot layout{};
  layout.surface = *m_graph->renderSurface;
  layout.backbufferPixelWidth = windowSurface.pixelWidth;
  layout.backbufferPixelHeight = windowSurface.pixelHeight;
  layout.destination = {{{destination.x1, destination.y1}, {destination.x2, destination.y1},
                         {destination.x2, destination.y2}, {destination.x1, destination.y2}}};
  layout.compositeAlpha = 1.0F;
  layout.authorization = {authorization.identity, authorization.handle,
                          authorization.rendererExecutionGeneration, authorization.targetUse};
  if (!m_graph->presentationLayoutOwner->Publish(layout))
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::LAYOUT_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }

  const auto& publishedLayout = m_graph->presentationLayoutOwner->Current();
  // Poll before new issue. This is the only normal GL-context-serialized
  // maintenance location; it never fabricates W/P completion.
  static_cast<void>(m_graph->MaintainCompletions());

  CRenderManagerPresentationAuthorizationAdapter presentationValidator{validator};
  if (!publishedLayout)
  {
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::LAYOUT_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }

  // A completed presenter submission makes this exact target the one visual
  // image Kodi may repeat. Candidate preparation and candidate presenter
  // capacity are deliberately not prerequisites for a repeat read of that
  // stable target. The request is nevertheless checked against the current
  // output authority/layout before native issue.
  const auto redrawStable = [&](const char* reason)
  {
    if (!m_graph->stablePresentation || !m_graph->stablePresentation->Current())
      return false;
    const auto& stable = *m_graph->stablePresentation->Current();
    if (!KODI::VIDEO::LIBPLACEBO::IsStablePresentationSourceLifecycleCompatible(
            stable.presentation, authorization.identity))
    {
      InvalidateStablePresentation(*m_graph, "SOURCE_LIFECYCLE_INVALIDATED");
      return false;
    }
    glInvocationState.RestoreBeforePresentation();
    const auto result = RedrawStablePresentation(*m_graph, backend, authorization, handle2,
                                                 *publishedLayout, presentationValidator);
    if (result.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
    {
      if (result.drawIssued && stable.work.resource.primaryHandle)
        importedRepresentationPublication.presentationDraw =
            RendererPresentationDrawObservation{stable.presentation,
                                                *stable.work.resource.primaryHandle,
                                                authorization.rendererExecutionGeneration};
      return true;
    }
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-PRESENTATION stable-redraw unavailable handle={} reason={} status={}",
               handle.ToString(), reason, static_cast<int>(result.status));
    return false;
  };

  // The ordinary display refresh path must redraw the exact last successful
  // image, rather than attempt a second exclusive candidate presentation of
  // the same current frame while its first presenter use is still in flight.
  if (m_graph->stablePresentation &&
      m_graph->stablePresentation->MatchesCurrent(authorization.identity, handle) &&
      redrawStable("CURRENT_ALREADY_STABLE"))
  {
    return importedRepresentationPublication;
  }

  const auto transaction = PrepareAuthorizedPresentationTransaction(
      *m_graph, backend, authorization, validator, *fieldRealization);
  if (!transaction)
  {
    if (redrawStable("TRANSACTION_UNAVAILABLE"))
      return {};
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::TRANSACTION_UNAVAILABLE,
                     handle, handle2, authorization.identity);
    return {};
  }

  auto targetSelection = SelectStandaloneTarget(*m_graph, backend, *transaction, *fieldRealization);
  if (targetSelection.target == nullptr)
  {
    if (redrawStable("TARGET_UNAVAILABLE"))
      return {};
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::TARGET_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }
  if (!targetSelection.retainedWork)
  {
    if (!targetSelection.reservation)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STAGE5-TARGET new render missing exact reservation handle={}",
          handle.ToString());

      if (redrawStable("TARGET_RESERVATION_MISSING"))
        return {};

      return {};
    }

    const auto realized = RealizeStandaloneTarget(*m_graph, backend, handle, *fieldRealization,
                                                  *targetSelection.target, *transaction);
    if (realized.realization.HasImportedRepresentation())
      importedRepresentationPublication = realized.realization;
    if (targetSelection.reservation)
    {
      const auto& content = targetSelection.target->CurrentContent();
      if (content && content->identity.renderedWork.IsValid() &&
          SamePresentation(content->presentation, transaction->identity.presentation) &&
          content->identity.renderedWork.fieldRealization == *fieldRealization)
      {
        if (!m_graph->isolatedTargets->Commit(*targetSelection.reservation,
                                              content->identity.renderedWork))
        {
          KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR, "STAGE5-TARGET reservation commit rejected handle={}", handle.ToString());
          if (redrawStable("TARGET_COMMIT_REJECTED"))
            return {};
          return {};
        }
        KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG, "STAGE5-TARGET render work={} targetGeneration={}",
                   content->identity.renderedWork.workGeneration,
                   targetSelection.reservation->targetIdentity.targetGeneration);
      }
      else
      {
        m_graph->isolatedTargets->Cancel(*targetSelection.reservation);
      }
    }
    if (realized.realization.IsPreGpuFailure() || !realized.completionBindingReady)
    {
      if (m_graph->gpuStageFences)
        m_graph->gpuStageFences->Snapshot(
            realized.realization.IsPreGpuFailure() ? "FRAME_REALIZATION_PRE_GPU_FAILURE"
                                                   : "FRAME_REALIZATION_NOT_READY");
      if (redrawStable(realized.realization.IsPreGpuFailure() ? "REALIZATION_PRE_GPU_FAILURE"
                                                              : "RENDER_NOT_READY"))
        return {};
      LogCadenceNoDraw(
          realized.realization.IsPreGpuFailure()
              ? KODI::VIDEO::PresentationCadenceNoDrawReason::REALIZATION_PRE_GPU_FAILURE
              : KODI::VIDEO::PresentationCadenceNoDrawReason::RENDER_NOT_READY,
          handle, handle2, authorization.identity);
      if (const auto* request = transaction->execution.ProcessRequest();
          request && KODI::VIDEO::LIBPLACEBO::IsS084DolbyVisionFelProcessingAdmitted(*request))
      {
        KODI_VULKAN_DIAGNOSTIC_LOGF(
            LOGDEBUG,
            "STAGE5-PRESENT realization not-presented handle={} preGpuFailure={} "
            "exactContentReady={} completionBindingReady={} producerReady={}",
            handle.ToString(), realized.realization.IsPreGpuFailure(), realized.exactContentReady,
            realized.completionBindingReady, realized.producerReady);
        LogStage5VisibleTarget(*m_graph, "render-update-not-presented", handle);
      }
      return realized.realization;
    }
  }
  else
  {
    // This physical target already has one exact producer work. Repeating the
    // exact current presentation may read that content again, but must not
    // issue another ExecutePrimary on this target.
    const auto& retainedContent =
        targetSelection.target->CurrentContent();
    const auto& retainedWork =
        *targetSelection.retainedWork;

    if (!retainedContent ||
        retainedContent->identity.renderedWork != retainedWork ||
        retainedWork.slot != transaction->identity.rendererSlot ||
        !retainedWork.resource.primaryHandle ||
        *retainedWork.resource.primaryHandle != handle ||
        retainedWork.fieldRealization != *fieldRealization ||
        !SamePresentation(retainedContent->presentation,
                          authorization.identity))
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGERROR,
          "STAGE5-PRESENTATION repeat-target exact ownership rejected "
          "identity={}:{}:{} handle={} retainedWork={}",
          authorization.identity.epoch,
          authorization.identity.sequence,
          authorization.identity.timelineGeneration,
          handle.ToString(),
          retainedWork.workGeneration);

      if (redrawStable("RETAINED_EXACT_WORK_STALE"))
        return {};

      return {};
    }

    const auto targetIdentity = m_graph->isolatedTargets->TargetIdentity(retainedWork);

    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "STAGE5-PRESENTATION repeat-target-ready "
        "identity={}:{}:{} handle={} rendererSlot={}:{} "
        "retainedWork={} targetGeneration={} contextGeneration={}",
        authorization.identity.epoch,
        authorization.identity.sequence,
        authorization.identity.timelineGeneration,
        handle.ToString(),
        transaction->identity.rendererSlot.index,
        transaction->identity.rendererSlot.generation,
        retainedWork.workGeneration,
        targetIdentity ? targetIdentity->targetGeneration : 0,
        targetIdentity ? targetIdentity->executionContext.contextGeneration : 0);
  }

  const auto& current = targetSelection.target->CurrentContent();
  if (!current || !current->IsPresentable() || !publishedLayout ||
      !SamePresentation(current->presentation, authorization.identity) ||
      current->identity.renderedWork.fieldRealization != *fieldRealization ||
      !validator.IsCurrent(authorization))
  {
    if (redrawStable("CANDIDATE_CONTENT_UNAVAILABLE"))
      return {};
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::TARGET_UNAVAILABLE, handle,
                     handle2, authorization.identity);
    return {};
  }
  auto targetBorrow = targetSelection.target->Borrow();
  const auto executionLease =
      m_graph->backend->AcquireExecutionLease(backend.executionContext, backend.executionDomain);
  if (!targetBorrow || !executionLease.IsAccepted())
  {
    if (redrawStable("CANDIDATE_BORROW_UNAVAILABLE"))
      return {};
    LogCadenceNoDraw(KODI::VIDEO::PresentationCadenceNoDrawReason::TARGET_UNAVAILABLE, handle,
                     handle2, authorization.identity, &current->identity.renderedWork);
    return {};
  }
  KODI::VIDEO::LIBPLACEBO::LibplaceboPresentationRequest present{
      current->identity.renderedWork, targetSelection.target->Descriptor().identity, backend.executionDomain,
      authorization.identity, current->identity, &*targetBorrow, &executionLease, &*publishedLayout,
      m_graph->presentationLayoutOwner.get(), &presentationValidator};
  present.diagnosticPastHandle = handle2;
  // pl_tex_create/pl_render_image are foreign OpenGL work and are not
  // required to preserve Kodi bindings. Restore the RenderUpdate-entry state
  // before the presenter captures its own guard so it draws into Kodi's
  // authoritative framebuffer rather than a private libplacebo target FBO.
  glInvocationState.RestoreBeforePresentation();

  const auto presented = m_graph->presenter->Present(present);
  if (m_graph->isolatedTargets &&
      presented.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS)
  {
    m_graph->isolatedTargets->MarkPresentationUse(current->identity.renderedWork);
    const auto targetIdentity = m_graph->isolatedTargets->TargetIdentity(current->identity.renderedWork);
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-TARGET presentation-use work={} handle={} targetGeneration={} contextGeneration={}",
               current->identity.renderedWork.workGeneration, handle.ToString(),
               targetIdentity ? targetIdentity->targetGeneration : 0,
               targetIdentity ? targetIdentity->executionContext.contextGeneration : 0);
    if (const auto damage =
            KODI::VIDEO::LIBPLACEBO::ResolveLibplaceboPresentationDamageRegion(*publishedLayout))
    {
      m_graph->windowSystem->SetVideoPresentationDamage(
          {damage->drawableGeneration, damage->x, damage->y, damage->width, damage->height});
    }
    if (!PromoteStablePresentation(*m_graph, *targetSelection.target, authorization,
                                   *fieldRealization, publishedLayout->surface))
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR,
                 "STAGE5-PRESENTATION stable promotion rejected handle={} work={}",
                 handle.ToString(), current->identity.renderedWork.workGeneration);
    }
  }

  if (transaction->execution.contributors.enhancement)
  {
    const auto& enhancement = *transaction->execution.contributors.enhancement;
    const auto enhancementLease = std::find_if(
        transaction->resources.auxiliaryResources.cbegin(),
        transaction->resources.auxiliaryResources.cend(),
        [](const auto& resource)
        { return resource.role == KODI::VIDEO::LIBPLACEBO::PresentationResourceRole::ENHANCEMENT_LAYER; });
    KODI_VULKAN_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "STAGE5-FEL presentation handle={} work={} primaryIdentity={}:{}:{} primarySource={}:{} "
        "enhancementSource={}:{} decoderEpoch={} targetGeneration={} enhancementLease={}:{} status={}",
        handle.ToString(), current->identity.renderedWork.workGeneration,
        authorization.identity.epoch, authorization.identity.sequence,
        authorization.identity.timelineGeneration,
        transaction->execution.contributors.primary.packetSequence,
        transaction->execution.contributors.primary.timelineGeneration,
        enhancement.identity.packetSequence, enhancement.identity.timelineGeneration,
        enhancement.decoderEpoch, m_graph->target->Descriptor().identity.targetGeneration,
        enhancementLease != transaction->resources.auxiliaryResources.cend() &&
                enhancementLease->auxiliaryIdentity
            ? enhancementLease->auxiliaryIdentity->resourceId
            : 0,
        enhancementLease != transaction->resources.auxiliaryResources.cend() &&
                enhancementLease->auxiliaryIdentity
            ? enhancementLease->auxiliaryIdentity->lifetimeGeneration
            : 0,
        static_cast<int>(presented.status));
  }

  if (presented.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
      transaction->execution.contributors.enhancement &&
      !m_graph->firstAssociatedPresentationIssuedLogged)
  {
    const auto& enhancement = *transaction->execution.contributors.enhancement;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
               "STAGE5-RUNTIME milestone=FIRST_ASSOCIATED_BASE_PRESENTATION_ISSUED "
               "handle={} identity={}:{}:{} transactionGeneration={} primarySequence={} "
               "enhancementSequence={} contributorTimeline={} enhancementEpoch={}",
               handle.ToString(), authorization.identity.epoch, authorization.identity.sequence,
               authorization.identity.timelineGeneration,
               transaction->identity.transactionGeneration,
               transaction->execution.contributors.primary.packetSequence,
               enhancement.identity.packetSequence, enhancement.identity.timelineGeneration,
               enhancement.decoderEpoch);
    m_graph->firstAssociatedPresentationIssuedLogged = true;
  }


  if (presented.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
      presented.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER)
  {
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGERROR, "STANDALONE-LIBPLACEBO presentation failed handle={} status={}",
               handle.ToString(), static_cast<int>(presented.status));
  }
  if (presented.status != KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
      redrawStable(presented.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER
                       ? "PRESENTER_RESERVATION_UNAVAILABLE"
                       : "PRESENTER_FAILURE"))
  {
    return {};
  }
  if (presented.status == KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::SUCCESS &&
      presented.drawIssued)
  {
    importedRepresentationPublication.presentationDraw =
        RendererPresentationDrawObservation{authorization.identity, handle,
                                            authorization.rendererExecutionGeneration};
  }
  return importedRepresentationPublication;
}

bool CRendererLibplacebo::RenderCapture(int, CRenderCapture*)
{
  return false;
}

bool CRendererLibplacebo::RenderCapture(const RenderFrameHandle&, CRenderCapture*)
{
  return false;
}

bool CRendererLibplacebo::ConfigChanged(const VideoPicture&)
{
  return false;
}

bool CRendererLibplacebo::SupportsMultiPassRendering()
{
  return false;
}

bool CRendererLibplacebo::Supports(ERENDERFEATURE feature) const
{
  // ERENDERFEATURE is Kodi's coarse renderer/UI capability surface, not
  // exact current execution authority. Standalone libplacebo can offer
  // tone-mapping controls even before a particular frame is qualified.
  //
  // GetColorCapabilities().pqToneMapping remains authoritative for whether
  // the current renderer lifetime can actually execute PQ tone mapping.
  switch (feature)
  {
    case RENDERFEATURE_TONEMAP:
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
    case RENDERFEATURE_ROTATION:
    case RENDERFEATURE_BRIGHTNESS:
    case RENDERFEATURE_CONTRAST:
      return true;
    default:
      return false;
  }
}

bool CRendererLibplacebo::Supports(ESCALINGMETHOD method) const
{
  // Advertised only while this execution actually executes the presets.
  return KODI::VIDEO::LIBPLACEBO::IsLibplaceboScalerPresetMethod(method) &&
         GetColorCapabilities().scalerPresets;
}
