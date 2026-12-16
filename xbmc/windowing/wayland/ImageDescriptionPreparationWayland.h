/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ImageDescriptionPreparation.h"
#include "WinEventsWayland.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include <wayland-extra-protocols.hpp>

namespace KODI::WINDOWING::WAYLAND
{

class CWaylandColorCapabilityCallbackState;

struct WaylandImageDescriptionMasteringPrimaries
{
  int32_t redX{0};
  int32_t redY{0};
  int32_t greenX{0};
  int32_t greenY{0};
  int32_t blueX{0};
  int32_t blueY{0};
  int32_t whiteX{0};
  int32_t whiteY{0};
};

struct WaylandImageDescriptionMasteringLuminance
{
  uint32_t minimum{0};
  uint32_t maximum{0};
};

struct WaylandImageDescriptionProtocolParameters
{
  wayland::color_manager_v1_transfer_function transfer{
      wayland::color_manager_v1_transfer_function::bt1886};
  wayland::color_manager_v1_primaries primaries{
      wayland::color_manager_v1_primaries::srgb};
  // Linear SDR is normalized to [0,1]; reference and primary-volume maximum
  // are the same. Minimum is zero. All three are explicit protocol parameters.
  std::optional<uint32_t> linearSdrReferenceWhiteNits{};
  bool linearHdrBt2020{false};
  std::optional<WaylandImageDescriptionMasteringPrimaries> masteringPrimaries;
  std::optional<WaylandImageDescriptionMasteringLuminance> masteringLuminance;
  std::optional<uint32_t> maxCll;
  std::optional<uint32_t> maxFall;
};

[[nodiscard]] std::optional<WaylandImageDescriptionProtocolParameters>
BuildWaylandImageDescriptionProtocolParameters(
    const KODI::VIDEO::OutputImageDescriptionContract& contract);

//! Declare the conservative peak of a source-less SDR GUI encoded into a PQ container.
//! The GUI producer contract bounds each linear component to [0, 1] before white mapping.
//! Never replace source HDR metadata, change the physical encoding scale or infer MaxFALL.
[[nodiscard]] bool ApplyGuiOnlyHdrContentPeak(
    KODI::VIDEO::OutputImageDescriptionContract& contract, float guiReferenceWhiteNits) noexcept;

//! True only when the immutable publication can represent every requested field exactly.
[[nodiscard]] bool SupportsWaylandImageDescriptionContract(
    const WaylandColorCapabilityPublication& publication,
    const KODI::VIDEO::OutputImageDescriptionContract& contract);

[[nodiscard]] WaylandImageDescriptionOwnerTaskEnqueueResult
MapWaylandImageDescriptionOwnerTaskEnqueueResult(WaylandOwnerTaskEnqueueResult result);

class CWaylandImageDescriptionOwnerExecutorAdapter final
  : public IWaylandImageDescriptionOwnerExecutor
{
public:
  using Submitter = std::function<WaylandOwnerTaskEnqueueResult(WaylandOwnerTask)>;

  explicit CWaylandImageDescriptionOwnerExecutorAdapter(Submitter submitter = {});

  [[nodiscard]] WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      WaylandImageDescriptionOwnerTask task) override;

private:
  const Submitter m_submitter;
};

class IWaylandImageDescriptionProtocolObject
{
public:
  virtual ~IWaylandImageDescriptionProtocolObject() = default;
  virtual void CreateAndArmOnOwnerThread() = 0;
  [[nodiscard]] virtual bool AttachOnOwnerThread() = 0;
  [[nodiscard]] virtual WaylandCandidateImageDescriptionAttachmentExecutionResult
  AttachCandidateOnOwnerThread()
  {
    return AttachOnOwnerThread()
               ? WaylandCandidateImageDescriptionAttachmentExecutionResult::MARSHALLED
               : WaylandCandidateImageDescriptionAttachmentExecutionResult::MUTATION_UNCERTAIN;
  }
  [[nodiscard]] virtual bool RestoreOnOwnerThread() = 0;
  virtual void DestroyOnOwnerThread() = 0;
  [[nodiscard]] virtual bool ReleaseAfterTerminalFailure() = 0;
};

class IWaylandImageDescriptionProtocolObjectFactory
{
public:
  virtual ~IWaylandImageDescriptionProtocolObjectFactory() = default;

  [[nodiscard]] virtual std::unique_ptr<IWaylandImageDescriptionProtocolObject> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) = 0;
};

class CWaylandImageDescriptionPreparationBackend final
  : public IWaylandImageDescriptionPreparationBackend
{
public:
  explicit CWaylandImageDescriptionPreparationBackend(
      std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory> protocolFactory);

  [[nodiscard]] std::shared_ptr<IWaylandImageDescriptionPreparationResource> Create(
      const WaylandImageDescriptionPreparationSnapshot& preparation,
      const CWaylandImageDescriptionPreparationCallback& callback) override;

private:
  const std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory> m_protocolFactory;
};

using WaylandImageDescriptionRequestValidator =
    std::function<bool(const WaylandImageDescriptionPreparationRequest& request)>;

// The retained protocol object owns the raw image-description proxy. It exposes only an opaque
// native attachment callable, so CColorManager can qualify the current surface without gaining
// access to the raw image-description handle.
using WaylandImageDescriptionNativeAttachment =
    std::function<bool(wayland::color_management_surface_v1_t surface,
                       wayland::color_manager_v1_render_intent renderIntent)>;
using WaylandImageDescriptionAttachmentHandler =
    std::function<bool(const WaylandImageDescriptionPreparationSnapshot& preparation,
                       WaylandImageDescriptionNativeAttachment nativeAttachment)>;
using WaylandCandidateImageDescriptionAttachmentHandler =
    std::function<WaylandCandidateImageDescriptionAttachmentExecutionResult(
        const WaylandImageDescriptionPreparationSnapshot& preparation,
        WaylandImageDescriptionNativeAttachment nativeAttachment)>;
// Restoration has no preparation-owner transition. It may only invoke the same opaque native
// attachment operation retained by a promoted physical lifetime.
using WaylandImageDescriptionRestorationAttachmentHandler =
    std::function<bool(WaylandImageDescriptionNativeAttachment nativeAttachment)>;

// This creates the real protocol-object factory but does not bind it to CColorManager,
// register PREPARING_RESOURCE_OWNER, attach a surface or perform activation.
[[nodiscard]] std::shared_ptr<IWaylandImageDescriptionProtocolObjectFactory>
CreateWaylandImageDescriptionProtocolObjectFactory(
    wayland::color_manager_v1_t colorManager,
    std::shared_ptr<CWaylandColorCapabilityCallbackState> callbackState,
    WaylandImageDescriptionRequestValidator validator,
    WaylandImageDescriptionAttachmentHandler attachmentHandler,
    WaylandImageDescriptionRestorationAttachmentHandler restorationAttachmentHandler,
    WaylandCandidateImageDescriptionAttachmentHandler candidateAttachmentHandler = {});

} // namespace KODI::WINDOWING::WAYLAND
