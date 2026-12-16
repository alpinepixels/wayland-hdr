/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparationWayland.h"

#include "ColorManagementCapabilities.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
constexpr double COLOR_FACTOR{1000000.0};
constexpr double MIN_LUMINANCE_FACTOR{10000.0};

template<typename Rational>
double RationalValue(const Rational& value)
{
  if (value.denominator == 0)
    throw std::invalid_argument("Wayland image-description rational has zero denominator");
  return static_cast<double>(value.numerator) / static_cast<double>(value.denominator);
}

template<typename Rational>
int32_t ConvertChromaticity(const Rational& value)
{
  return static_cast<int32_t>(std::lround(RationalValue(value) * COLOR_FACTOR));
}

template<typename Rational>
uint32_t ConvertMinimumLuminance(const Rational& value)
{
  return static_cast<uint32_t>(
      std::lround(RationalValue(value) * MIN_LUMINANCE_FACTOR));
}

template<typename Rational>
uint32_t ConvertMaximumLuminance(const Rational& value)
{
  return static_cast<uint32_t>(std::lround(RationalValue(value)));
}

class CWaylandImageDescriptionPreparationResource final
  : public IWaylandImageDescriptionPreparationResource
{
public:
  explicit CWaylandImageDescriptionPreparationResource(
      std::unique_ptr<IWaylandImageDescriptionProtocolObject> protocolObject)
    : m_protocolObject(std::move(protocolObject))
  {
  }

  void ArmCallbacks() override
  {
    if (!m_protocolObject)
      throw std::runtime_error("Wayland image-description protocol object is unavailable");
    m_protocolObject->CreateAndArmOnOwnerThread();
  }

  bool AttachOnOwnerThread() override
  {
    return m_protocolObject && m_protocolObject->AttachOnOwnerThread();
  }

  WaylandCandidateImageDescriptionAttachmentExecutionResult AttachCandidateOnOwnerThread() override
  {
    return m_protocolObject ? m_protocolObject->AttachCandidateOnOwnerThread()
                            : WaylandCandidateImageDescriptionAttachmentExecutionResult::
                                  REJECTED_BEFORE_MARSHAL;
  }

  bool RestoreOnOwnerThread() override
  {
    return m_protocolObject && m_protocolObject->RestoreOnOwnerThread();
  }

  void DestroyOnOwnerThread() override
  {
    if (m_protocolObject)
      m_protocolObject->DestroyOnOwnerThread();
  }

  bool ReleaseAfterTerminalFailure() override
  {
    return !m_protocolObject || m_protocolObject->ReleaseAfterTerminalFailure();
  }

private:
  std::unique_ptr<IWaylandImageDescriptionProtocolObject> m_protocolObject;
};

class CWaylandImageDescriptionProtocolObject final
  : public IWaylandImageDescriptionProtocolObject
{
public:
  CWaylandImageDescriptionProtocolObject(
      wayland::color_manager_v1_t colorManager,
      std::shared_ptr<CWaylandColorCapabilityCallbackState> callbackState,
      WaylandImageDescriptionRequestValidator validator,
      WaylandImageDescriptionAttachmentHandler attachmentHandler,
      WaylandImageDescriptionRestorationAttachmentHandler restorationAttachmentHandler,
      WaylandCandidateImageDescriptionAttachmentHandler candidateAttachmentHandler,
      WaylandImageDescriptionPreparationSnapshot preparation,
      CWaylandImageDescriptionPreparationCallback callback)
    : m_colorManager(std::move(colorManager)),
      m_callbackState(std::move(callbackState)),
      m_validator(std::move(validator)),
      m_attachmentHandler(std::move(attachmentHandler)),
      m_restorationAttachmentHandler(std::move(restorationAttachmentHandler)),
      m_candidateAttachmentHandler(std::move(candidateAttachmentHandler)),
      m_preparation(std::move(preparation)),
      m_callback(std::move(callback))
  {
  }

  void CreateAndArmOnOwnerThread() override
  {
    if (m_imageDescription)
      throw std::logic_error("Wayland image description is already created");
    if (!m_colorManager || !m_callbackState || !m_validator)
      throw std::runtime_error("Wayland image-description protocol owner is unavailable");
    if (!m_validator(m_preparation.request))
      throw std::runtime_error("Wayland image-description request is no longer current");

    std::optional<WaylandColorCapabilityPublication> candidatePublication;
    if (m_preparation.request.candidateIdentity)
    {
      const auto& identity = *m_preparation.request.candidateIdentity;
      candidatePublication = m_callbackState->GetPublication();
      if (!SupportsWaylandImageDescriptionContract(*candidatePublication,
                                                   m_preparation.request.parameters) ||
          candidatePublication->activeGlobalName != identity.capabilityGlobalName ||
          candidatePublication->activeBindingGeneration != identity.capabilityBindingGeneration ||
          candidatePublication->snapshot.generation != identity.capabilityGeneration)
      {
        throw std::runtime_error("Wayland candidate image-description authority is stale");
      }
    }

    const auto parameters =
        BuildWaylandImageDescriptionProtocolParameters(m_preparation.request.parameters);
    if (!parameters)
      throw std::invalid_argument("Unsupported Wayland image-description contract");

    const bool candidateScoped = m_preparation.request.candidateIdentity.has_value();
    if (candidateScoped)
    {
      if (!candidatePublication ||
          !SupportsWaylandImageDescriptionContract(*candidatePublication,
                                                   m_preparation.request.parameters))
        throw std::runtime_error(
            "Wayland candidate image-description contract is unsupported");
    }
    else if (!m_callbackState->IsFeatureSupported(
                 static_cast<uint32_t>(wayland::color_manager_v1_feature::parametric)))
    {
      throw std::runtime_error("Wayland parametric image descriptions are unsupported");
    }

    constexpr auto renderIntent = wayland::color_manager_v1_render_intent::perceptual;
    if (candidateScoped
            ? !candidatePublication->snapshot.supportsPerceptualRenderingIntent
            : !m_callbackState->IsIntentSupported(static_cast<uint32_t>(renderIntent)))
      throw std::runtime_error("Wayland perceptual render intent is unsupported");

    const bool transferSupported =
        candidateScoped
            ? ((parameters->linearSdrReferenceWhiteNits || parameters->linearHdrBt2020)
                   ? parameters->transfer == wayland::color_manager_v1_transfer_function::ext_linear &&
                         candidatePublication->snapshot.supportsLinearTransfer
                   : parameters->transfer == wayland::color_manager_v1_transfer_function::st2084_pq &&
                         candidatePublication->snapshot.supportsPqTransfer)
            : m_callbackState->IsTransferSupported(static_cast<uint32_t>(parameters->transfer));
    if (!transferSupported)
    {
      throw std::runtime_error("Wayland transfer function is unsupported");
    }

    const bool primariesSupported =
        candidateScoped
            ? (parameters->linearSdrReferenceWhiteNits
                   ? parameters->primaries == wayland::color_manager_v1_primaries::srgb &&
                         candidatePublication->snapshot.supportsBt709Primaries
                   : parameters->primaries == wayland::color_manager_v1_primaries::bt2020 &&
                         candidatePublication->snapshot.supportsBt2020Primaries)
            : m_callbackState->IsPrimariesSupported(static_cast<uint32_t>(parameters->primaries));
    if (!primariesSupported)
    {
      throw std::runtime_error("Wayland color primaries are unsupported");
    }

    if ((parameters->masteringPrimaries || parameters->masteringLuminance) &&
        (candidateScoped
             ? !candidatePublication ||
                   (parameters->masteringPrimaries &&
                    !candidatePublication->snapshot.supportsMasteringDisplayPrimaries) ||
                   (parameters->masteringLuminance &&
                    !candidatePublication->snapshot.supportsMasteringLuminance)
             : !m_callbackState->IsFeatureSupported(static_cast<uint32_t>(
                   wayland::color_manager_v1_feature::set_mastering_display_primaries))))
    {
      throw std::runtime_error("Wayland mastering-display metadata is unsupported");
    }

    auto creator = m_colorManager.create_parametric_creator();
    creator.set_tf_named(parameters->transfer);
    creator.set_primaries_named(parameters->primaries);
    if (parameters->linearSdrReferenceWhiteNits)
    {
      const auto white = *parameters->linearSdrReferenceWhiteNits;
      creator.set_luminances(0, white, white);
    }
    else if (parameters->linearHdrBt2020)
    {
      using KODI::VIDEO::HdrLinearOutputScale;
      creator.set_luminances(0, HdrLinearOutputScale::MAXIMUM_NITS,
                             HdrLinearOutputScale::REFERENCE_WHITE_NITS);
    }

    if (parameters->masteringPrimaries)
    {
      const auto& value = *parameters->masteringPrimaries;
      creator.set_mastering_display_primaries(
          value.redX, value.redY, value.greenX, value.greenY, value.blueX, value.blueY,
          value.whiteX, value.whiteY);
    }

    if (parameters->masteringLuminance)
    {
      creator.set_mastering_luminance(parameters->masteringLuminance->minimum,
                                      parameters->masteringLuminance->maximum);
    }

    if (parameters->maxCll)
      creator.set_max_cll(*parameters->maxCll);
    if (parameters->maxFall)
      creator.set_max_fall(*parameters->maxFall);

    auto imageDescription = creator.create();

    const auto callback = m_callback;
    imageDescription.on_ready() = [callback](uint32_t)
    {
      static_cast<void>(callback.Ready());
    };
    imageDescription.on_failed() =
        [callback](wayland::image_description_v1_cause cause, std::string message)
    {
      CLog::Log(LOGERROR,
                "Failed to prepare Wayland image description: cause={} message={}",
                static_cast<uint32_t>(cause), message);
      static_cast<void>(
          callback.Failed(WaylandImageDescriptionFailureDisposition::CLEANUP_REQUIRED));
    };

    // The proxy and its callback storage remain owned by this exact physical lifetime.
    m_imageDescription = std::move(imageDescription);
  }

  bool AttachOnOwnerThread() override
  {
    if (!m_imageDescription || !m_attachmentHandler)
      return false;

    // The raw image-description handle never leaves this retained protocol object. The receiver
    // gets only a one-shot opaque operation that can attach this exact retained object.
    WaylandImageDescriptionNativeAttachment nativeAttachment =
        [this](wayland::color_management_surface_v1_t surface,
               wayland::color_manager_v1_render_intent renderIntent)
        {
          if (!surface || !m_imageDescription)
            return false;
          surface.set_image_description(m_imageDescription, renderIntent);
          return true;
        };

    return m_attachmentHandler(m_preparation, std::move(nativeAttachment));
  }

  WaylandCandidateImageDescriptionAttachmentExecutionResult AttachCandidateOnOwnerThread() override
  {
    using Result = WaylandCandidateImageDescriptionAttachmentExecutionResult;
    if (!m_imageDescription || !m_preparation.request.candidateIdentity ||
        !m_candidateAttachmentHandler)
      return Result::REJECTED_BEFORE_MARSHAL;

    WaylandImageDescriptionNativeAttachment nativeAttachment =
        [this](wayland::color_management_surface_v1_t surface,
               wayland::color_manager_v1_render_intent renderIntent)
        {
          if (!surface || !m_imageDescription)
            return false;
          surface.set_image_description(m_imageDescription, renderIntent);
          return true;
        };
    try
    {
      return m_candidateAttachmentHandler(m_preparation, std::move(nativeAttachment));
    }
    catch (...)
    {
      return Result::MUTATION_UNCERTAIN;
    }
  }

  bool RestoreOnOwnerThread() override
  {
    if (m_preparation.request.candidateIdentity || !m_imageDescription ||
        !m_restorationAttachmentHandler)
      return false;

    // The raw image-description handle stays inside this protocol object. The restoration
    // coordinator receives only this opaque operation for the already-promoted object.
    WaylandImageDescriptionNativeAttachment nativeAttachment =
        [this](wayland::color_management_surface_v1_t surface,
               wayland::color_manager_v1_render_intent renderIntent)
        {
          if (!surface || !m_imageDescription)
            return false;
          surface.set_image_description(m_imageDescription, renderIntent);
          return true;
        };

    return m_restorationAttachmentHandler(std::move(nativeAttachment));
  }

  void DestroyOnOwnerThread() override
  {
    m_imageDescription = {};
  }

  bool ReleaseAfterTerminalFailure() override
  {
    // Production failed callbacks are cleanup-required. Do not claim terminal physical
    // completion while a retained protocol proxy still exists.
    return !m_imageDescription;
  }

private:
  wayland::color_manager_v1_t m_colorManager;
  std::shared_ptr<CWaylandColorCapabilityCallbackState> m_callbackState;
  WaylandImageDescriptionRequestValidator m_validator;
  WaylandImageDescriptionAttachmentHandler m_attachmentHandler;
  WaylandImageDescriptionRestorationAttachmentHandler m_restorationAttachmentHandler;
  WaylandCandidateImageDescriptionAttachmentHandler m_candidateAttachmentHandler;
  const WaylandImageDescriptionPreparationSnapshot m_preparation;
  const CWaylandImageDescriptionPreparationCallback m_callback;
  wayland::image_description_v1_t m_imageDescription;
};

class CWaylandImageDescriptionProtocolObjectFactory final
  : public IWaylandImageDescriptionProtocolObjectFactory
{
public:
  CWaylandImageDescriptionProtocolObjectFactory(
      wayland::color_manager_v1_t colorManager,
      std::shared_ptr<CWaylandColorCapabilityCallbackState> callbackState,
      WaylandImageDescriptionRequestValidator validator,
      WaylandImageDescriptionAttachmentHandler attachmentHandler,
      WaylandImageDescriptionRestorationAttachmentHandler restorationAttachmentHandler,
      WaylandCandidateImageDescriptionAttachmentHandler candidateAttachmentHandler)
    : m_colorManager(std::move(colorManager)),
      m_callbackState(std::move(callbackState)),
      m_validator(std::move(validator)),
      m_attachmentHandler(std::move(attachmentHandler)),
      m_restorationAttachmentHandler(std::move(restorationAttachmentHandler)),
      m_candidateAttachmentHandler(std::move(candidateAttachmentHandler))
  {
  }

  std::unique_ptr<IWaylandImageDescriptionProtocolObject> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) override
  {
    const bool candidateScoped = preparation.request.candidateIdentity.has_value();
    const bool hasAttachmentHandlers = m_attachmentHandler && m_restorationAttachmentHandler;
    const bool handlersMatchScope = candidateScoped
                                        ? !m_attachmentHandler &&
                                              !m_restorationAttachmentHandler &&
                                              static_cast<bool>(m_candidateAttachmentHandler)
                                        : hasAttachmentHandlers && !m_candidateAttachmentHandler;
    if (!m_colorManager || !m_callbackState || !m_validator || !handlersMatchScope ||
        preparation.state != WaylandImageDescriptionPreparationState::PREPARING ||
        preparation.preparedResourceGeneration == 0 || !preparation.request.IsValid())
    {
      return {};
    }

    return std::make_unique<CWaylandImageDescriptionProtocolObject>(
        m_colorManager, m_callbackState, m_validator, m_attachmentHandler,
        m_restorationAttachmentHandler, m_candidateAttachmentHandler, preparation, callback);
  }

private:
  const wayland::color_manager_v1_t m_colorManager;
  const std::shared_ptr<CWaylandColorCapabilityCallbackState> m_callbackState;
  const WaylandImageDescriptionRequestValidator m_validator;
  const WaylandImageDescriptionAttachmentHandler m_attachmentHandler;
  const WaylandImageDescriptionRestorationAttachmentHandler m_restorationAttachmentHandler;
  const WaylandCandidateImageDescriptionAttachmentHandler m_candidateAttachmentHandler;
};
} // namespace

std::optional<WaylandImageDescriptionProtocolParameters>
BuildWaylandImageDescriptionProtocolParameters(
    const KODI::VIDEO::OutputImageDescriptionContract& contract)
{
  using namespace KODI::VIDEO;

  if (!contract.staticMetadata.IsStructurallyValid())
    return std::nullopt;

  WaylandImageDescriptionProtocolParameters result;
  if (contract.linearSdrReferenceWhiteNits)
  {
    if (!contract.IsLinearSdrDescription())
      return std::nullopt;
    result.transfer = wayland::color_manager_v1_transfer_function::ext_linear;
    result.primaries = wayland::color_manager_v1_primaries::srgb;
    result.linearSdrReferenceWhiteNits = contract.linearSdrReferenceWhiteNits;
    return result;
  }
  if (contract.linearHdrBt2020 && !contract.IsLinearHdrDescription())
    return std::nullopt;
  switch (contract.encoding)
  {
    case OutputSurfaceEncoding::SDR:
      if (contract.primaries != OutputColorPrimaries::BT709 ||
          contract.transfer != OutputColorTransfer::SDR)
      {
        return std::nullopt;
      }
      result.transfer = wayland::color_manager_v1_transfer_function::bt1886;
      result.primaries = wayland::color_manager_v1_primaries::srgb;
      break;
    case OutputSurfaceEncoding::PQ:
      if (contract.primaries != OutputColorPrimaries::BT2020 ||
          contract.transfer != OutputColorTransfer::PQ)
      {
        return std::nullopt;
      }
      result.transfer = contract.linearHdrBt2020
                            ? wayland::color_manager_v1_transfer_function::ext_linear
                            : wayland::color_manager_v1_transfer_function::st2084_pq;
      result.primaries = wayland::color_manager_v1_primaries::bt2020;
      result.linearHdrBt2020 = contract.linearHdrBt2020;
      break;
    case OutputSurfaceEncoding::HLG:
      if (contract.primaries != OutputColorPrimaries::BT2020 ||
          contract.transfer != OutputColorTransfer::HLG)
      {
        return std::nullopt;
      }
      result.transfer = wayland::color_manager_v1_transfer_function::hlg;
      result.primaries = wayland::color_manager_v1_primaries::bt2020;
      break;
    default:
      return std::nullopt;
  }

  if (contract.range != OutputColorRange::LIMITED &&
      contract.range != OutputColorRange::FULL)
  {
    return std::nullopt;
  }

  if (contract.staticMetadata.masteringDisplay)
  {
    const auto& mastering = *contract.staticMetadata.masteringDisplay;
    if (mastering.primaries)
    {
      const auto& source = *mastering.primaries;
      WaylandImageDescriptionMasteringPrimaries primaries;
      primaries.redX = ConvertChromaticity(source.red.x);
      primaries.redY = ConvertChromaticity(source.red.y);
      primaries.greenX = ConvertChromaticity(source.green.x);
      primaries.greenY = ConvertChromaticity(source.green.y);
      primaries.blueX = ConvertChromaticity(source.blue.x);
      primaries.blueY = ConvertChromaticity(source.blue.y);
      primaries.whiteX = ConvertChromaticity(source.whitePoint.x);
      primaries.whiteY = ConvertChromaticity(source.whitePoint.y);
      result.masteringPrimaries = primaries;
    }

    if (mastering.luminance)
    {
      result.masteringLuminance =
          WaylandImageDescriptionMasteringLuminance{
              ConvertMinimumLuminance(mastering.luminance->minimum),
              ConvertMaximumLuminance(mastering.luminance->maximum)};
    }
  }

  if (contract.staticMetadata.contentLight)
  {
    result.maxCll = contract.staticMetadata.contentLight->maxCll;
    result.maxFall = contract.staticMetadata.contentLight->maxFall;
  }

  return result;
}

bool ApplyGuiOnlyHdrContentPeak(KODI::VIDEO::OutputImageDescriptionContract& contract,
                                float guiReferenceWhiteNits) noexcept
{
  using namespace KODI::VIDEO;
  if (contract.encoding != OutputSurfaceEncoding::PQ ||
      contract.primaries != OutputColorPrimaries::BT2020 ||
      contract.transfer != OutputColorTransfer::PQ ||
      contract.range != OutputColorRange::FULL || contract.linearSdrReferenceWhiteNits ||
      contract.staticMetadata.masteringDisplay || contract.staticMetadata.contentLight ||
      !std::isfinite(guiReferenceWhiteNits) || guiReferenceWhiteNits <= 0.0F ||
      guiReferenceWhiteNits > HdrLinearOutputScale::MAXIMUM_NITS)
    return false;

  // Allow a small conservative margin for intermediate FP16 and final packed PQ rounding.
  // Zero MaxFALL represents unknown; no mastering display characteristics are fabricated.
  const double peak = std::min<double>(HdrLinearOutputScale::MAXIMUM_NITS,
                                     std::ceil(static_cast<double>(guiReferenceWhiteNits) * 1.01 + 1.0));
  contract.staticMetadata.contentLight = VideoContentLightMetadata{
      static_cast<uint32_t>(peak), 0};
  return true;
}

bool SupportsWaylandImageDescriptionContract(
    const WaylandColorCapabilityPublication& publication,
    const KODI::VIDEO::OutputImageDescriptionContract& contract)
{
  if (contract.linearSdrReferenceWhiteNits)
    return contract.IsLinearSdrDescription() && publication.SupportsLinearSdrImageDescription();
  if (contract.linearHdrBt2020
          ? !publication.SupportsLinearHdrImageDescription()
          : !publication.SupportsPqImageDescription())
    return false;

  const auto protocol = BuildWaylandImageDescriptionProtocolParameters(contract);
  if (!protocol)
    return false;

  const auto& capabilities = publication.snapshot;
  return (!protocol->masteringPrimaries || capabilities.supportsMasteringDisplayPrimaries) &&
         (!protocol->masteringLuminance || capabilities.supportsMasteringLuminance) &&
         (!protocol->maxCll || capabilities.supportsMaxCll) &&
         (!protocol->maxFall || capabilities.supportsMaxFall);
}

WaylandImageDescriptionOwnerTaskEnqueueResult
MapWaylandImageDescriptionOwnerTaskEnqueueResult(WaylandOwnerTaskEnqueueResult result)
{
  switch (result)
  {
    case WaylandOwnerTaskEnqueueResult::ACCEPTED:
      return WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
    case WaylandOwnerTaskEnqueueResult::ADMISSION_CLOSED:
      return WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED;
    case WaylandOwnerTaskEnqueueResult::OWNER_UNAVAILABLE:
      return WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE;
    case WaylandOwnerTaskEnqueueResult::INVALID_TASK:
      return WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
  }
  return WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE;
}

CWaylandImageDescriptionOwnerExecutorAdapter::
    CWaylandImageDescriptionOwnerExecutorAdapter(Submitter submitter)
  : m_submitter(
        submitter ? std::move(submitter)
                  : Submitter{
                        [](WaylandOwnerTask task)
                        {
                          return CWinEventsWayland::EnqueueOwnerTask(std::move(task));
                        }})
{
}

WaylandImageDescriptionOwnerTaskEnqueueResult
CWaylandImageDescriptionOwnerExecutorAdapter::Enqueue(
    WaylandImageDescriptionOwnerTask task)
{
  return MapWaylandImageDescriptionOwnerTaskEnqueueResult(
      m_submitter({std::move(task.execute), std::move(task.reconcile), 0,
                   static_cast<WaylandOwnerTaskPurpose>(task.diagnosticPurpose),
                   std::move(task.ownerCompletionWake)}));
}

CWaylandImageDescriptionPreparationBackend::
    CWaylandImageDescriptionPreparationBackend(
        std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory> protocolFactory)
  : m_protocolFactory(std::move(protocolFactory))
{
}

std::shared_ptr<IWaylandImageDescriptionPreparationResource>
CWaylandImageDescriptionPreparationBackend::Create(
    const WaylandImageDescriptionPreparationSnapshot& preparation,
    const CWaylandImageDescriptionPreparationCallback& callback)
{
  if (!m_protocolFactory ||
      preparation.state != WaylandImageDescriptionPreparationState::PREPARING ||
      preparation.preparedResourceGeneration == 0 || !preparation.request.IsValid())
  {
    return {};
  }

  auto protocolObject = m_protocolFactory->Create(preparation, callback);
  if (!protocolObject)
    return {};

  return std::make_shared<CWaylandImageDescriptionPreparationResource>(
      std::move(protocolObject));
}

std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory>
CreateWaylandImageDescriptionProtocolObjectFactory(
    wayland::color_manager_v1_t colorManager,
    std::shared_ptr<CWaylandColorCapabilityCallbackState> callbackState,
    WaylandImageDescriptionRequestValidator validator,
    WaylandImageDescriptionAttachmentHandler attachmentHandler,
    WaylandImageDescriptionRestorationAttachmentHandler restorationAttachmentHandler,
    WaylandCandidateImageDescriptionAttachmentHandler candidateAttachmentHandler)
{
  const bool genericAttachmentHandlers = attachmentHandler && restorationAttachmentHandler &&
                                         !candidateAttachmentHandler;
  const bool candidateAttachmentOnly = !attachmentHandler && !restorationAttachmentHandler &&
                                       candidateAttachmentHandler;
  const bool noAttachmentHandlers = !attachmentHandler && !restorationAttachmentHandler &&
                                    !candidateAttachmentHandler;
  if (!colorManager || !callbackState || !validator ||
      (!genericAttachmentHandlers && !candidateAttachmentOnly && !noAttachmentHandlers))
    return {};

  return std::make_shared<CWaylandImageDescriptionProtocolObjectFactory>(
      std::move(colorManager), std::move(callbackState), std::move(validator),
      std::move(attachmentHandler), std::move(restorationAttachmentHandler),
      std::move(candidateAttachmentHandler));
}

} // namespace KODI::WINDOWING::WAYLAND
