/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboResourcePreparationTransaction.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"

#include <cassert>

namespace KODI::VIDEO::LIBPLACEBO
{

CLibplaceboResourcePreparationTransaction::CLibplaceboResourcePreparationTransaction(
    ILibplaceboBackend& backend, ILibplaceboFrameImporter& importer)
  : m_backend(backend), m_importer(importer)
{
}

CLibplaceboResourcePreparationTransaction::~CLibplaceboResourcePreparationTransaction()
{
  assert(CanBeDestroyed() &&
         "prepared libplacebo resources must be retired by their renderer owner before teardown");
}

LibplaceboResourcePreparationEvidence CLibplaceboResourcePreparationTransaction::Prepare(
    std::shared_ptr<const VideoPicture> picture,
    const LibplaceboResourcePreparationIdentity& identity)
{
  LibplaceboResourcePreparationEvidence result;
  result.identity = identity;
  result.importer = m_importer.Kind();

  if (m_state != LibplaceboResourcePreparationState::EMPTY || !picture || !identity.IsValid())
  {
    result.status = LibplaceboOperationStatus::INVALID_REQUEST;
    return result;
  }

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != identity.executionContext ||
      backend.executionDomain != identity.executionDomain)
  {
    result.status = LibplaceboOperationStatus::STALE_CONTEXT;
    m_state = LibplaceboResourcePreparationState::REJECTED;
    return result;
  }

  const auto lease = m_backend.AcquireExecutionLease(identity.executionContext,
                                                      identity.executionDomain);
  if (!lease.IsAccepted())
  {
    result.status = lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
                        ? LibplaceboOperationStatus::RETRY_LATER
                    : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
                        ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                        : LibplaceboOperationStatus::STALE_CONTEXT;
    m_state = LibplaceboResourcePreparationState::REJECTED;
    return result;
  }

  LibplaceboFrameImportRequest request;
  request.picture = picture.get();
  request.resource = LibplaceboResourceIdentity::ForPreparation(identity);
  request.expectedExecutionContext = identity.executionContext;
  request.backend = backend;
  if (m_importer.Kind() == LibplaceboFrameImporterKind::SOFTWARE)
  {
    request.readiness = ProducerReadinessEvidence::ContextOrdered(request.resource,
                                                                   identity.executionContext);
  }

  const auto admission = m_importer.CanImport(request);
  if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
  {
    result.status = admission == LibplaceboFrameImportAdmission::STALE_CONTEXT
                        ? LibplaceboOperationStatus::STALE_CONTEXT
                    : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE
                        ? LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE
                    : admission == LibplaceboFrameImportAdmission::UNSUPPORTED_CONTEXT
                        ? LibplaceboOperationStatus::UNSUPPORTED
                        : LibplaceboOperationStatus::INVALID_REQUEST;
    m_state = LibplaceboResourcePreparationState::REJECTED;
    return result;
  }

  auto imported = m_importer.Import(request);
  if (imported.status != LibplaceboOperationStatus::SUCCESS || !imported.imported)
  {
    result.status = imported.status == LibplaceboOperationStatus::SUCCESS
                        ? LibplaceboOperationStatus::INVALID_REQUEST
                        : imported.status;
    if (imported.imported)
    {
      m_imported.emplace(std::move(*imported.imported));
      m_picture = std::move(picture);
      m_identity = identity;
      m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    }
    else
    {
      m_state = LibplaceboResourcePreparationState::REJECTED;
    }
    return result;
  }

  if (!imported.imported->IsStructurallyValid() || !imported.imported->HasValidPlanes() ||
      imported.imported->resource != request.resource ||
      imported.imported->executionContext != identity.executionContext)
  {
    m_imported.emplace(std::move(*imported.imported));
    m_picture = std::move(picture);
    m_identity = identity;
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    result.status = LibplaceboOperationStatus::INVALID_REQUEST;
    return result;
  }

  result.importedLayout = imported.imported->layout;
  result.externalLayout = imported.imported->externalLayout;
  result.importer = imported.imported->importer;
  m_imported.emplace(std::move(*imported.imported));
  m_picture = std::move(picture);
  m_identity = identity;
  m_state = LibplaceboResourcePreparationState::PREPARED;
  result.status = LibplaceboOperationStatus::SUCCESS;
  return result;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationTransaction::Commit() noexcept
{
  if (m_state != LibplaceboResourcePreparationState::PREPARED || !m_imported || !m_identity)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  const auto current = m_backend.Snapshot();
  if (!current.IsReady() || current.executionContext != m_identity->executionContext ||
      current.executionDomain != m_identity->executionDomain)
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }
  const auto lease =
      m_backend.AcquireExecutionLease(m_identity->executionContext, m_identity->executionDomain);
  if (!lease.IsAccepted())
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
               ? LibplaceboOperationStatus::RETRY_LATER
           : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
               ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
               : LibplaceboOperationStatus::STALE_CONTEXT;
  }

  m_state = LibplaceboResourcePreparationState::COMMITTED;
  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboPreparedResourceHandoffResult
CLibplaceboResourcePreparationTransaction::TransferToPresentation(
    const LibplaceboResourcePreparationIdentity& expectedPreparation,
    const VideoPictureIdentity& expectedPicture,
    const PresentationResourceLease& presentation)
{
  if (m_state != LibplaceboResourcePreparationState::COMMITTED || !m_imported || !m_identity ||
      *m_identity != expectedPreparation || m_identity->sourcePicture != expectedPicture ||
      !presentation.IsStructurallyValid() ||
      presentation.role != PresentationResourceRole::PRIMARY ||
      m_imported->resource != LibplaceboResourceIdentity::ForPreparation(*m_identity) ||
      m_imported->executionContext != m_identity->executionContext ||
      !m_imported->IsStructurallyValid() || !m_imported->HasValidPlanes())
  {
    return {LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  }

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != m_identity->executionContext ||
      backend.executionDomain != m_identity->executionDomain)
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return {LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  }
  const auto lease = m_backend.AcquireExecutionLease(m_identity->executionContext,
                                                      m_identity->executionDomain);
  if (!lease.IsAccepted())
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    const auto status = lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
                            ? LibplaceboOperationStatus::RETRY_LATER
                        : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
                            ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                            : LibplaceboOperationStatus::STALE_CONTEXT;
    return {status, std::nullopt};
  }

  // Identity rebinding is safe here because the exact preparation transaction, picture identity,
  // importer bundle, and current execution context have all been checked. The importing owner
  // does not import again; normal presentation retirement now owns the moved bundle.
  m_imported->resource = LibplaceboResourceIdentity{presentation};
  LibplaceboPreparedResourceHandoff handoff{*m_identity, std::move(*m_imported)};
  m_imported.reset();
  m_state = LibplaceboResourcePreparationState::TRANSFERRED;
  return {LibplaceboOperationStatus::SUCCESS, std::move(handoff)};
}

LibplaceboOperationStatus CLibplaceboResourcePreparationTransaction::RestoreRejectedHandoff(
    const LibplaceboResourcePreparationIdentity& expectedPreparation,
    const VideoPictureIdentity& expectedPicture,
    const PresentationResourceLease& presentation,
    LibplaceboImportedResourceBundle& imported)
{
  if (m_state != LibplaceboResourcePreparationState::TRANSFERRED || m_imported || !m_identity ||
      *m_identity != expectedPreparation || m_identity->sourcePicture != expectedPicture ||
      !presentation.IsStructurallyValid() ||
      imported.resource != LibplaceboResourceIdentity{presentation} ||
      imported.executionContext != m_identity->executionContext ||
      !imported.IsStructurallyValid() || !imported.HasValidPlanes())
  {
    return LibplaceboOperationStatus::INVALID_REQUEST;
  }

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != m_identity->executionContext ||
      backend.executionDomain != m_identity->executionDomain)
  {
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }

  imported.resource = LibplaceboResourceIdentity::ForPreparation(*m_identity);
  m_imported.emplace(std::move(imported));
  m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationTransaction::ConfirmPresentationHandoff(
    const LibplaceboResourcePreparationIdentity& expectedPreparation) noexcept
{
  if (m_state != LibplaceboResourcePreparationState::TRANSFERRED || m_imported || !m_identity ||
      *m_identity != expectedPreparation)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  m_picture.reset();
  return LibplaceboOperationStatus::SUCCESS;
}

LibplaceboOperationStatus CLibplaceboResourcePreparationTransaction::Abort()
{
  if (m_state == LibplaceboResourcePreparationState::ABORTED)
    return LibplaceboOperationStatus::SUCCESS;
  if (m_state == LibplaceboResourcePreparationState::TRANSFERRED)
    return LibplaceboOperationStatus::INVALID_REQUEST;
  if (m_state == LibplaceboResourcePreparationState::EMPTY ||
      m_state == LibplaceboResourcePreparationState::REJECTED)
  {
    m_state = LibplaceboResourcePreparationState::ABORTED;
    return LibplaceboOperationStatus::SUCCESS;
  }
  if (!m_imported || !m_identity)
    return LibplaceboOperationStatus::INVALID_REQUEST;

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != m_identity->executionContext ||
      backend.executionDomain != m_identity->executionDomain)
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return LibplaceboOperationStatus::STALE_CONTEXT;
  }
  const auto lease = m_backend.AcquireExecutionLease(m_identity->executionContext,
                                                      m_identity->executionDomain);
  if (!lease.IsAccepted())
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return lease.status == LibplaceboExecutionLeaseStatus::RETRY_LATER
               ? LibplaceboOperationStatus::RETRY_LATER
           : lease.status == LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST
               ? LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
               : LibplaceboOperationStatus::STALE_CONTEXT;
  }

  const auto status = m_importer.Retire(*m_imported, backend);
  if (status != LibplaceboOperationStatus::SUCCESS)
  {
    m_state = LibplaceboResourcePreparationState::RETIRE_PENDING;
    return status;
  }

  m_imported.reset();
  m_picture.reset();
  m_state = LibplaceboResourcePreparationState::ABORTED;
  return LibplaceboOperationStatus::SUCCESS;
}

const LibplaceboImportedResourceBundle*
CLibplaceboResourcePreparationTransaction::CommittedResource() const noexcept
{
  if (m_state != LibplaceboResourcePreparationState::COMMITTED || !m_imported || !m_identity)
    return nullptr;

  const auto lease =
      m_backend.AcquireExecutionLease(m_identity->executionContext, m_identity->executionDomain);
  return lease.IsAccepted() ? &*m_imported : nullptr;
}

bool CLibplaceboResourcePreparationTransaction::CanBeDestroyed() const noexcept
{
  return m_state == LibplaceboResourcePreparationState::EMPTY ||
         m_state == LibplaceboResourcePreparationState::ABORTED ||
         m_state == LibplaceboResourcePreparationState::TRANSFERRED ||
         m_state == LibplaceboResourcePreparationState::REJECTED;
}

} // namespace KODI::VIDEO::LIBPLACEBO
