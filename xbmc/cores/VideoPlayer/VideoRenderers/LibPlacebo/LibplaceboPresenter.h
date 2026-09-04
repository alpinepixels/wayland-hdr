/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboOperation.h"
#include "LibplaceboPresentationLayout.h"
#include "LibplaceboRenderTarget.h"
#include "LibplaceboExecutionDomain.h"
#include "RendererCompletion.h"

#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
enum class LibplaceboPresentationUseKind
{
  CANDIDATE_PROMOTION,
  STABLE_REDRAW,
};

/*!
 * RenderManager-side scheduling proof. This is deliberately separate from
 * physical output authority and lets an isolated presenter revalidate just
 * before native issue.
 */
class ILibplaceboPresentationAuthorizationValidator
{
public:
  virtual ~ILibplaceboPresentationAuthorizationValidator() = default;
  [[nodiscard]] virtual bool IsCurrent(
      const LibplaceboPresentationAuthorization& authorization) const = 0;
};

/*!\brief Graphics presentation request, deliberately separate from output authority. */
struct LibplaceboPresentationRequest
{
  RendererWorkIdentity work;
  LibplaceboRenderTargetIdentity target;
  LibplaceboExecutionDomain executionDomain;
  VideoPictureIdentity presentation;
  RenderTargetContentIdentity content;
  const LibplaceboRenderTargetBorrow* targetBorrow{};
  const LibplaceboBackendExecutionLease* executionLease{};
  const LibplaceboPresentationLayoutSnapshot* layout{};
  const CLibplaceboPresentationLayoutOwner* layoutOwner{};
  const ILibplaceboPresentationAuthorizationValidator* authorizationValidator{};
  // Observation-only: RenderManager's retained past presentation. It is not
  // consulted for target selection, authorization, or presenter ownership.
  RenderFrameHandle diagnosticPastHandle;
  // Diagnostic-only physical allocation attribution. It is never consulted
  // for presenter admission or ownership and remains zero on the normal
  // single-target path.
  uint32_t diagnosticPhysicalTargetId{};
  // Stable image contents may be drawn under the current output authority
  // while a newer candidate remains incomplete. It never changes the stable
  // content identity or its target owner.
  std::optional<LibplaceboPresentationAuthorization> outputAuthorizationOverride;
  LibplaceboPresentationUseKind useKind{LibplaceboPresentationUseKind::CANDIDATE_PROMOTION};

  LibplaceboPresentationRequest() = default;
  LibplaceboPresentationRequest(RendererWorkIdentity work_,
                                LibplaceboRenderTargetIdentity target_,
                                LibplaceboExecutionDomain executionDomain_)
    : work(work_), target(target_), executionDomain(executionDomain_)
  {
  }
  LibplaceboPresentationRequest(
      RendererWorkIdentity work_,
      LibplaceboRenderTargetIdentity target_,
      LibplaceboExecutionDomain executionDomain_,
      VideoPictureIdentity presentation_,
      RenderTargetContentIdentity content_,
      const LibplaceboRenderTargetBorrow* targetBorrow_,
      const LibplaceboBackendExecutionLease* executionLease_,
      const LibplaceboPresentationLayoutSnapshot* layout_,
      const CLibplaceboPresentationLayoutOwner* layoutOwner_,
      const ILibplaceboPresentationAuthorizationValidator* authorizationValidator_)
    : work(work_),
      target(target_),
      executionDomain(executionDomain_),
      presentation(presentation_),
      content(content_),
      targetBorrow(targetBorrow_),
      executionLease(executionLease_),
      layout(layout_),
      layoutOwner(layoutOwner_),
      authorizationValidator(authorizationValidator_)
  {
  }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return work.IsValid() && target.IsValid() && executionDomain.IsValid();
  }

  [[nodiscard]] bool IsExact() const
  {
    return IsStructurallyValid() && presentation.IsPresentationAdmissible() && content.IsValid() &&
           content.renderedWork == work && content.target == target && targetBorrow != nullptr &&
           targetBorrow->IsValid() && targetBorrow->View().descriptor.identity == target &&
           executionLease != nullptr && executionLease->IsAccepted() &&
           executionLease->executionContext == target.executionContext &&
           executionLease->executionDomain == executionDomain && layout != nullptr &&
           layout->IsStructurallyValid() && layout->surface.executionContext == target.executionContext &&
           (outputAuthorizationOverride
                ? layout->authorization == *outputAuthorizationOverride
                : layout->authorization.presentation.epoch == presentation.epoch &&
                      layout->authorization.presentation.sequence == presentation.sequence &&
                      layout->authorization.presentation.timelineGeneration ==
                          presentation.timelineGeneration) &&
           layoutOwner != nullptr && authorizationValidator != nullptr;
  }
};

struct LibplaceboPresentationResult
{
  RendererWorkIdentity work;
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<RendererCompletionToken> completion;
  std::optional<RendererPresentationUseIdentity> use;
  bool drawIssued{false};

  LibplaceboPresentationResult() = default;
  LibplaceboPresentationResult(RendererWorkIdentity work_,
                               LibplaceboOperationStatus status_,
                               std::optional<RendererCompletionToken> completion_ = std::nullopt,
                               std::optional<RendererPresentationUseIdentity> use_ = std::nullopt,
                               bool drawIssued_ = false)
    : work(work_),
      status(status_),
      completion(std::move(completion_)),
      use(std::move(use_)),
      drawIssued(drawIssued_)
  {
  }
};

struct LibplaceboPresentationReservation
{
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  RendererPresentationUseIdentity use;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == LibplaceboOperationStatus::SUCCESS && use.IsValid();
  }
};

/*!
 * Owns only presenter-use generations and the bounded pre-S10 admission rule.
 * The bound is not a completion signal: it prevents unbounded retained pending
 * history while exact physical evidence is intentionally absent.
 */
class CLibplaceboPresentationCoordinator
{
public:
  static constexpr uint32_t MAX_PENDING_CANDIDATE_PRESENTER_USES{1};
  explicit CLibplaceboPresentationCoordinator(uint64_t lastGeneration = 0)
    : m_lastGeneration(lastGeneration)
  {
  }

  [[nodiscard]] LibplaceboPresentationReservation Reserve(
      LibplaceboRenderTargetResource& target,
      const LibplaceboPresentationRequest& request);
  [[nodiscard]] LibplaceboOperationStatus Cancel(LibplaceboRenderTargetResource& target,
                                                  const RendererPresentationUseIdentity& use);
  [[nodiscard]] LibplaceboOperationStatus Submit(LibplaceboRenderTargetResource& target,
                                                  const RendererPresentationUseIdentity& use,
                                                  bool submitted);

private:
  uint64_t m_lastGeneration{};
};

/*!\brief Backend-neutral graphics presentation boundary.
 *
 * This does not signal Wayland, choose HDR output or own active-output policy.
 */
class ILibplaceboPresenter
{
public:
  virtual ~ILibplaceboPresenter() = default;

  [[nodiscard]] virtual LibplaceboPresentationResult Present(
      const LibplaceboPresentationRequest& request) = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO
