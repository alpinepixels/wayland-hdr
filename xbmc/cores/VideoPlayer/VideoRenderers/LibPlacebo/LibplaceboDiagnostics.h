/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ExternalImageDescriptor.h"
#include "LibplaceboFrameImporter.h"
#include "LibplaceboOperation.h"
#include "LibplaceboRenderOperation.h"
#include "LibplaceboRenderTarget.h"
#include "RendererWork.h"
#include "PresentationResources.h"
#include "RendererCompletion.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Bounded lifecycle vocabulary for future renderer diagnostics. */
enum class LibplaceboRendererDiagnosticStage
{
  BACKEND,
  IMPORTER,
  RESOURCE,
  TARGET,
  RENDER,
  PRESENTER,
  COMPLETION,
};

enum class LibplaceboRendererDiagnosticOutcome
{
  ACCEPTED,
  PENDING,
  STALE,
  REJECTED,
  FAILED,
};

/*!\brief Passive structured facts; this type performs no logging or timing work. */
struct LibplaceboRendererDiagnosticSnapshot
{
  LibplaceboRendererDiagnosticStage stage{LibplaceboRendererDiagnosticStage::BACKEND};
  LibplaceboRendererDiagnosticOutcome outcome{LibplaceboRendererDiagnosticOutcome::REJECTED};
  GraphicsExecutionContextIdentity executionContext;
  std::optional<LibplaceboExecutionDomain> executionDomain;
  VideoPictureIdentity presentationIdentity;
  PresentationResourceRole resourceRole{PresentationResourceRole::PRIMARY};
  std::optional<RenderFrameHandle> primaryHandle;
  std::optional<PresentationResourceLeaseIdentity> auxiliaryIdentity;
  std::optional<RendererWorkIdentity> work;
  std::optional<LibplaceboFrameImporterKind> importer;
  std::optional<ExternalImageHandleClass> externalHandleClass;
  std::optional<ExternalImageFormat> sourceFormat;
  std::optional<LibplaceboRenderTargetDescriptor> target;
  std::optional<LibplaceboRenderTargetIdentity> targetIdentity;
  std::optional<RendererCompletionToken> completion;
  std::optional<LibplaceboOperationStatus> operationStatus;
};

} // namespace KODI::VIDEO::LIBPLACEBO
