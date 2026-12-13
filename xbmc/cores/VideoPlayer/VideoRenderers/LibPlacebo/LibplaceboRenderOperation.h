/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboExecutionDomain.h"
#include "LibplaceboCompletion.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"
#include "LibplaceboRenderTarget.h"
#include "RendererCompletion.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoSignalEnvelope.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

class LibplaceboPreparedRenderParams;

//! Successful render-call evidence; not publication, presentation or observed GPU completion.
enum class LibplaceboRenderedProduct : uint8_t
{
  UNQUALIFIED,
  VIDEO_ONLY,
  VIDEO_GUI_COMPOSITED,
};

/*!\brief Backend-neutral input to one future libplacebo render operation. */
struct LibplaceboRenderRequest
{
  VideoPictureIdentity presentationIdentity;
  RendererWorkIdentity work;
  std::vector<const LibplaceboImportedResourceBundle*> importedResources;
  LibplaceboRenderTargetIdentity target;
  RenderTargetContentIdentity content;
  LibplaceboExecutionDomain executionDomain;
  // Retained for existing PROCESS-only construction tests and callers. New
  // DIRECT/PROCESS transport uses qualifiedExecution; both are generic,
  // backend-neutral policy evidence.
  const KODI::VIDEO::VideoColorRenderRequest* qualifiedColor{};
  const KODI::VIDEO::QualifiedVideoExecution* qualifiedExecution{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!presentationIdentity.IsPresentationAdmissible() || !work.IsValid() || !target.IsValid() ||
        !content.IsValid() || content.target != target || content.renderedWork != work ||
        !executionDomain.IsValid() || importedResources.empty())
      return false;

    if (qualifiedExecution != nullptr)
    {
      if (!qualifiedExecution->IsGenerationQualified())
        return false;
    }
    else if (qualifiedColor == nullptr || !qualifiedColor->IsGenerationQualified())
    {
      return false;
    }

    bool containsWorkResource{false};
    for (const auto* resource : importedResources)
    {
      if (resource == nullptr || !resource->IsStructurallyValid() ||
          resource->executionContext != target.executionContext)
        return false;
      containsWorkResource = containsWorkResource || resource->resource == work.resource;
    }
    return containsWorkResource;
  }
};

// An observation of the input supplied to a completed libplacebo call, not a
// claim of physical presentation or pixel-level Dolby Vision correctness.
enum class LibplaceboDolbyVisionInputEvidence : uint8_t
{
  UNOBSERVED,
  ATTACHED,
  ABSENT,
};

/*!\brief Typed outcome for one exact render operation. */
struct LibplaceboRenderResult
{
  LibplaceboRenderResult() = default;
  LibplaceboRenderResult(RendererWorkIdentity work_,
                         LibplaceboOperationStatus status_,
                         std::optional<RendererCompletionToken> completion_,
                         std::optional<LibplaceboPostRenderReceipt> receipt_ = std::nullopt)
    : work(work_), status(status_), completion(std::move(completion_)),
      postRenderReceipt(std::move(receipt_))
  {
  }

  RendererWorkIdentity work;
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<RendererCompletionToken> completion;
  std::optional<LibplaceboPostRenderReceipt> postRenderReceipt;
  // Populated only when rendering AND execution finalisation succeed. This
  // result is bound to 'work'; downstream owners must still qualify the exact
  // presentation, renderer generation, completion and display authority.
  LibplaceboDolbyVisionInputEvidence dolbyVisionInput{LibplaceboDolbyVisionInputEvidence::UNOBSERVED};
  // Executor-side qualification may reject a render after the core accepted
  // it (for example a required HDR containment hook). Never retain a
  // positive RPU observation for rejected work.
  void ClearDolbyVisionEvidenceOnFailure() noexcept
  {
    if (status != LibplaceboOperationStatus::SUCCESS)
      dolbyVisionInput = LibplaceboDolbyVisionInputEvidence::UNOBSERVED;
  }

  LibplaceboRenderedProduct renderedProduct{LibplaceboRenderedProduct::UNQUALIFIED};
  // True only after the exact joined PQ blend and all required border writes
  // applied their explicit pre-transfer bounds and execution finalised.
  bool joinedPqDomainBounded{};
  void ClearProductEvidenceOnFailure() noexcept
  {
    if (status != LibplaceboOperationStatus::SUCCESS)
    {
      renderedProduct = LibplaceboRenderedProduct::UNQUALIFIED;
      joinedPqDomainBounded = false;
    }
  }

  KODI::VIDEO::VideoReconstructionGainQualification reconstructionGain;
  KODI::VIDEO::VideoSignalContainmentQualification hdr10Containment;
  KODI::VIDEO::VideoSignalContainmentQualification outputDomainContainment;
  bool hdr10ContainmentConfigured{};
  bool outputDomainContainmentConfigured{};
  // Diagnostic-only attribution for the first rejected execution boundary. This is a
  // string literal owned by the rejecting source path and carries no authority.
  std::string_view rejectionPredicate{};
  uint16_t rejectionBoundary{};
};

/*!
 * Call-scoped render material. The pl_frame values are non-owning transient
 * descriptions held by S04/S06 guards; their texture owners remain below the
 * imported-resource and target boundaries.
 */
struct LibplaceboRenderExecutionRequest
{
  LibplaceboRenderRequest authority;
  const pl_frame* sourceFrame{};
  const pl_frame* targetFrame{};
  const pl_render_params* renderParams{};
  LibplaceboBackendExecutionLease executionLease;
  LibplaceboPostRenderReceipt* postRenderReceipt{};
  // Exact builder-owned, single-call composition parameters. A raw hook list is not
  // sufficient proof that the transaction owns the GUI texture or requires its application.
  const LibplaceboPreparedRenderParams* compositionParams{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return authority.IsStructurallyValid() && sourceFrame != nullptr && targetFrame != nullptr &&
           renderParams != nullptr &&
           executionLease.IsAccepted() &&
           executionLease.executionContext == authority.target.executionContext &&
           executionLease.executionDomain == authority.executionDomain;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
